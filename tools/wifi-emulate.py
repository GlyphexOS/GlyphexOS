#!/usr/bin/env python3
"""Run the stock Kobo 8189fs.ko init (rtl8188fs_hal_init) in the Unicorn CPU
emulator against a fake chip and log every register / RF write, in order.

    python3 -m venv /tmp/emu && /tmp/emu/bin/pip install unicorn
    /tmp/emu/bin/python tools/wifi-emulate.py stock-firmware/rootfs/drivers/mx6sll-ntx/wifi/8189fs.ko build/wifi/stock-init.log [channel]

Compare with our driver (tools/tests/wl_trace.c) using tools/wifi-compare.py:
    make -C tools/tests wl_trace && build/tests/wl_trace build/wifi/rtl8189fs.bin > build/wifi/ours.log
    python3 tools/wifi-compare.py build/wifi/stock-init.log build/wifi/ours.log
"""
import struct
import sys

from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_UNMAPPED
from unicorn.arm_const import *

KO, OUT = sys.argv[1], sys.argv[2]
CHANNEL = int(sys.argv[3]) if len(sys.argv) > 3 else 1
d = open(KO, "rb").read()
log = open(OUT, "w")


def L(s):
    log.write(s + "\n")


# ------------------------------------------------------------------ ELF
shoff = struct.unpack_from("<I", d, 0x20)[0]
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
secs = []
for i in range(shnum):
    nm, typ, flags, addr, off, size, link, info, align, entsz = struct.unpack_from("<10I", d, shoff + i * shentsize)
    secs.append(dict(nm=nm, type=typ, flags=flags, off=off, size=size, link=link, info=info, align=max(align, 1), entsz=entsz))
shstr = secs[shstrndx]["off"]
for s in secs:
    s["name"] = d[shstr + s["nm"]:d.index(b"\0", shstr + s["nm"])].decode()

BASE = 0x10000000
cur = BASE
for i, s in enumerate(secs):
    if s["flags"] & 2 and s["size"]:
        cur = (cur + 0xFFF) & ~0xFFF
        s["base"] = cur
        cur += s["size"]
END = (cur + 0xFFFFF) & ~0xFFFFF

symtab = next(s for s in secs if s["type"] == 2)
strtab = secs[symtab["link"]]
syms = []
for k in range(symtab["size"] // 16):
    nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", d, symtab["off"] + k * 16)
    name = d[strtab["off"] + nm:d.index(b"\0", strtab["off"] + nm)].decode("latin-1")
    syms.append((name, val, size, info, shndx))

uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
uc.mem_map(BASE, END - BASE)
for s in secs:
    if "base" in s and s["type"] != 8:
        uc.mem_write(s["base"], d[s["off"]:s["off"] + s["size"]])

STUB = 0x0F000000
uc.mem_map(STUB, 0x100000)
DATA = 0x0E100000                    # imported data objects
uc.mem_map(DATA, 0x100000)
RET = 0x0E000000
uc.mem_map(RET, 0x1000)
uc.mem_write(RET, struct.pack("<I", 0xE12FFF1E) * 16)
HEAP = 0x30000000
uc.mem_map(HEAP, 0x4000000)
heap_ptr = [HEAP]
STACK = 0x7F000000
uc.mem_map(STACK, 0x100000)

stub_names = {}
data_syms = {"arm_delay_ops", "jiffies", "system_wq", "init_net", "arp_tbl", "param_ops_int", "param_ops_uint",
             "param_ops_charp", "param_array_ops"}
sym_addr = {}
data_ptr = [DATA]
by_addr = {}
for idx, (name, val, size, info, shndx) in enumerate(syms):
    if shndx == 0 and name:
        if name in data_syms:
            a = data_ptr[0]
            data_ptr[0] += 0x1000
        else:
            a = STUB + 8 * len(stub_names)
            stub_names[a] = name
            uc.mem_write(a, struct.pack("<II", 0xE12FFF1E, 0xE12FFF1E))
        sym_addr[idx] = a
    elif 0 < shndx < shnum and "base" in secs[shndx]:
        a = secs[shndx]["base"] + val
        sym_addr[idx] = a
        if (info & 0xF) == 2:
            by_addr[a] = name
    else:
        sym_addr[idx] = val
NAME2ADDR = {}
for idx, (name, val, size, info, shndx) in enumerate(syms):
    if name and idx in sym_addr and ((info & 0xF) in (1, 2) or shndx == 0):
        NAME2ADDR.setdefault(name, sym_addr[idx])

# arm_delay_ops: { delay, const_udelay, udelay } -> a 'bx lr' stub each
nop = STUB + 0xF0000
uc.mem_write(nop, struct.pack("<I", 0xE12FFF1E))
uc.mem_write(NAME2ADDR["arm_delay_ops"], struct.pack("<4I", nop, nop, nop, nop))

# relocations
for s in secs:
    if s["type"] != 9:
        continue
    tgt = secs[s["info"]]
    if "base" not in tgt:
        continue
    for k in range(s["size"] // 8):
        off, info = struct.unpack_from("<II", d, s["off"] + k * 8)
        typ, si = info & 0xFF, info >> 8
        P = tgt["base"] + off
        S = sym_addr.get(si, 0)
        word = struct.unpack("<I", uc.mem_read(P, 4))[0]
        if typ == 2:                                   # ABS32
            word = (S + word) & 0xFFFFFFFF
        elif typ in (28, 29):                          # CALL / JUMP24
            imm = word & 0xFFFFFF
            if imm & 0x800000:
                imm -= 0x1000000
            A = imm << 2
            v = (S + A - P) >> 2
            word = (word & 0xFF000000) | (v & 0xFFFFFF)
        elif typ in (43, 44):                          # MOVW_ABS_NC / MOVT_ABS
            imm = ((word >> 4) & 0xF000) | (word & 0xFFF)
            if imm & 0x8000:
                imm -= 0x10000
            v = (S + imm) & 0xFFFFFFFF
            if typ == 44:
                v >>= 16
            v &= 0xFFFF
            word = (word & 0xFFF0F000) | ((v & 0xF000) << 4) | (v & 0xFFF)
        else:
            continue
        uc.mem_write(P, struct.pack("<I", word))


def sym_of(a):
    best = None
    for addr, n in by_addr.items():
        if addr <= a and (best is None or addr > best[0]):
            best = (addr, n)
    return "%s+0x%x" % (best[1], a - best[0]) if best else hex(a)


# ------------------------------------------------------------------ fake chip
regs = {}                     # byte-addressed MAC/BB/SDIO-local register file
rf = {}                       # RF register file (20-bit)
seq = [0]


def rd(a, n):
    v = 0
    for i in range(n):
        v |= regs.get(a + i, 0) << (8 * i)
    return v


def wr(a, n, v):
    for i in range(n):
        regs[a + i] = (v >> (8 * i)) & 0xFF


# values the chip reports on its own
wr(0xF0, 4, 0x10441523)                 # SYS_CFG as read on the device (cut B)
wr(0x100, 4, 0x000006FF)


def R(n):
    return uc.reg_read([UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3][n])


def arg(n):
    if n < 4:
        return R(n)
    sp = uc.reg_read(UC_ARM_REG_SP)
    return struct.unpack("<I", uc.mem_read(sp + 4 * (n - 4), 4))[0]


def cstr(a, n=200):
    b = bytes(uc.mem_read(a, n))
    return b.split(b"\0")[0].decode("latin-1")


def ctx():
    return ""


def shift_of(mask):
    s = 0
    while mask and not (mask >> s) & 1:
        s += 1
    return s


def h_read(n):
    def f():
        a = R(1)
        v = rd(a, n)
        return v
    return f


def h_write(n):
    def f():
        a, v = R(1), R(2) & ((1 << (8 * n)) - 1)
        wr(a, n, v)
        L("W%d %05x = %0*x" % (8 * n, a, 2 * n, v))
        return 0
    return f


def h_rf_write():
    path, reg, mask, data = R(1), R(2), R(3), arg(4)
    old = rf.get((path, reg), 0)
    if mask == 0xFFFFF:
        new = data & 0xFFFFF
    else:
        sh = shift_of(mask)
        new = (old & ~mask) | ((data << sh) & mask)
    rf[(path, reg)] = new & 0xFFFFF
    L("RF%d %02x = %05x   (mask %05x data %x)" % (path, reg, new & 0xFFFFF, mask, data))
    return 0


def h_rf_read():
    path, reg, mask = R(1), R(2), R(3)
    v = rf.get((path, reg), 0)
    return (v & mask) >> shift_of(mask) if mask else 0


LOCAL = 0x10250000


def h_local_rd(n):
    def f():
        return rd(LOCAL | R(1), n)
    return f


def h_local_wr(n):
    def f():
        a, v = LOCAL | R(1), R(2) & ((1 << (8 * n)) - 1)
        wr(a, n, v)
        L("W%d %05x = %0*x   (SDIO local, CMD52)" % (8 * n, a & 0xFFFFF, 2 * n, v))
        return 0
    return f


def h_local_read_buf():
    a, cnt, buf = LOCAL | R(1), R(2), R(3)
    uc.mem_write(buf, bytes(rd(a + i, 1) for i in range(cnt)))
    return 0


def h_local_write_buf():
    a, cnt, buf = LOCAL | R(1), R(2), R(3)
    b = bytes(uc.mem_read(buf, cnt))
    for i, x in enumerate(b):
        wr(a + i, 1, x)
    L("Wbuf %05x = %s   (SDIO local)" % (a & 0xFFFFF, b.hex()))
    return 0


def h_true():
    return 1


def h_zero():
    return 0


def h_pwrseq():
    # HalPwrSeqCmdParsing(adapter, cut, fab, intf, table): apply WRITEs, accept POLLs
    tbl = arg(4)
    out = []
    i = 0
    while True:
        e = bytes(uc.mem_read(tbl + 8 * i, 8))
        off = e[0] | e[1] << 8
        cutm, fab_if, base_cmd, msk, val = e[2], e[3], e[4], e[5], e[6]
        cmd = base_cmd >> 4
        base = base_cmd & 0xF
        intf = fab_if >> 4
        if cmd == 4:                         # END
            break
        if intf & 0x1:                       # SDIO
            a = off | (0x10250000 if base == 3 else 0)
            if cmd == 1:                     # WRITE
                v = (rd(a, 1) & ~msk) | (val & msk)
                wr(a, 1, v)
                L("PWR W8 %05x = %02x (mask %02x)" % (a, v, msk))
            elif cmd == 2:
                L("PWR POLL %05x & %02x == %02x" % (a, msk, val & msk))
                wr(a, 1, (rd(a, 1) & ~msk) | (val & msk))
            elif cmd == 3:
                L("PWR DELAY %d" % off)
        i += 1
    return 1


def h_fwdl():
    L("FWDL (firmware download)")
    wr(0x80, 1, 0xC6)
    return 1


def h_llt():
    L("LLT init")
    return 1


def mark(name):
    def f():
        L("---- " + name)
        return None
    return f


OVERRIDE = {
    "_rtw_read8": h_read(1), "_rtw_read16": h_read(2), "_rtw_read32": h_read(4),
    "_rtw_write8": h_write(1), "_rtw_write16": h_write(2), "_rtw_write32": h_write(4),
    "PHY_SetRFReg_8188F": h_rf_write, "PHY_QueryRFReg_8188F": h_rf_read,
    "HalPwrSeqCmdParsing": h_pwrseq, "rtl8188f_FirmwareDownload": h_fwdl,
    "rtl8188f_InitLLTTable": h_llt,
    "SdioLocalCmd52Read1Byte": h_local_rd(1), "SdioLocalCmd52Read2Byte": h_local_rd(2),
    "SdioLocalCmd52Read4Byte": h_local_rd(4), "SdioLocalCmd53Read4Byte": h_local_rd(4),
    "SdioLocalCmd52Write1Byte": h_local_wr(1), "SdioLocalCmd52Write2Byte": h_local_wr(2),
    "SdioLocalCmd52Write4Byte": h_local_wr(4),
    "sdio_local_read": h_local_read_buf, "sdio_local_write": h_local_write_buf,
    "rtw_fw_ps_state": h_zero, "dump_chip_info": h_zero,
    "rtw_hal_sdio_query_tx_freepage": h_true,
}
MARKS = ["PHY_MACConfig8188F", "PHY_BBConfig8188F", "PHY_RFConfig8188F", "_InitWMACSetting", "BBTurnOnBlock_8188F",
         "rtw_hal_set_chnl_bw", "phy_SwChnl8188F", "phy_PostSetBwMode8188F", "PHY_RF6052SetBandwidth8188F",
         "phy_SpurCalibration_8188F", "rtl8188f_InitAntenna_Selection", "rtl8188f_InitHalDm", "ODM_DMInit",
         "PHY_LCCalibrate_8188F", "PHY_IQCalibrate_8188F", "ODM_TXPowerTrackingCheck", "PHY_SetTxPowerLevel8188F",
         "hal_set_crystal_cap", "_InitInterrupt", "_initSdioAggregationSetting", "_InitBurstPktLen_8188FS",
         "odm_DIGInit", "Phydm_AdaptivityInit", "phydm_Init_cck_setting", "_InitPowerOn_8188FS",
         "ODM_Write_DIG", "Phydm_SearchPwdBLowerBound", "phy_IQCalibrate_8188F", "_PHY_PathADDAOn8188F"]

handlers = {}
for name, fn in OVERRIDE.items():
    if name not in NAME2ADDR:
        print("no symbol", name)
        continue
    a = NAME2ADDR[name]
    stub = STUB + 0x80000 + 8 * len(handlers)
    uc.mem_write(stub, struct.pack("<II", 0xE12FFF1E, 0xE12FFF1E))
    uc.mem_write(a, struct.pack("<II", 0xE51FF004, stub))      # ldr pc, [pc, #-4]; .word stub
    handlers[stub] = (name, fn)

mark_at = {}
for n in MARKS:
    if n in NAME2ADDR:
        mark_at[NAME2ADDR[n]] = n

unknown = set()


def libc(name):
    r = R
    if name in ("__aeabi_uidiv", "__aeabi_uidivmod"):
        a, b = r(0), r(1) or 1
        uc.reg_write(UC_ARM_REG_R1, a % b)
        return a // b
    if name in ("__aeabi_idiv", "__aeabi_idivmod"):
        def s(x): return x - (1 << 32) if x & 0x80000000 else x
        a, b = s(r(0)), s(r(1)) or 1
        q = int(a / b)
        uc.reg_write(UC_ARM_REG_R1, (a - q * b) & 0xFFFFFFFF)
        return q & 0xFFFFFFFF
    if name == "__do_div64":
        return 0
    if name in ("__kmalloc", "vmalloc", "__get_free_pages"):
        size = r(0) if name != "__get_free_pages" else (4096 << r(1))
        p = heap_ptr[0]
        heap_ptr[0] = (p + size + 63) & ~63
        uc.mem_write(p, b"\0" * size)
        return p
    if name in ("memset", "__memzero"):
        if name == "__memzero":
            uc.mem_write(r(0), b"\0" * r(1))
        else:
            uc.mem_write(r(0), bytes([r(1) & 0xFF]) * r(2))
        return r(0)
    if name in ("memcpy", "memmove"):
        if r(2):
            uc.mem_write(r(0), bytes(uc.mem_read(r(1), r(2))))
        return r(0)
    if name == "memcmp":
        a, b = bytes(uc.mem_read(r(0), r(2))), bytes(uc.mem_read(r(1), r(2)))
        return 0 if a == b else 1
    if name == "strlen":
        return len(cstr(r(0), 4096))
    if name == "printk":
        s = cstr(r(0), 300)
        if s.strip():
            L("   printk: " + s.strip().replace("\n", " ")[:160])
        return 0
    if name in ("msleep", "usleep_range", "kfree", "vfree", "free_pages", "_raw_spin_lock", "_raw_spin_unlock",
                "_raw_spin_lock_bh", "_raw_spin_unlock_bh", "mutex_unlock", "__mutex_init", "up",
                "__rcu_read_lock", "__rcu_read_unlock", "warn_slowpath_null", "init_timer_key",
                "__init_waitqueue_head", "sdio_claim_host", "sdio_release_host"):
        return 0
    if name in ("_raw_spin_lock_irqsave", "_raw_spin_unlock_irqrestore", "mutex_lock_interruptible",
                "down_interruptible"):
        return 0
    if name in ("snprintf", "sprintf"):
        return 0
    if name == "filp_open":
        return 0xFFFFFFFE                    # ERR_PTR(-ENOENT): no config files
    if name == "msecs_to_jiffies":
        return r(0)
    unknown.add(name)
    return 0


steps = [0]


def hook_code(uc_, addr, size, _):
    if addr in mark_at:
        L("---- " + mark_at[addr])
        return
    if addr in handlers:
        name, fn = handlers[addr]
        v = fn()
        uc.reg_write(UC_ARM_REG_R0, v & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        return
    if STUB <= addr < STUB + 0x80000 and addr in stub_names:
        v = libc(stub_names[addr])
        uc.reg_write(UC_ARM_REG_R0, v & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        return
    if addr == RET:
        uc.emu_stop()


uc.hook_add(UC_HOOK_CODE, hook_code, begin=STUB, end=STUB + 0x100000)
uc.hook_add(UC_HOOK_CODE, hook_code, begin=RET, end=RET + 4)
for a in mark_at:
    uc.hook_add(UC_HOOK_CODE, hook_code, begin=a, end=a)

jif = NAME2ADDR["jiffies"]


def hook_jiffies(uc_, access, addr, size, value, _):
    v = struct.unpack("<I", uc.mem_read(jif, 4))[0]
    uc.mem_write(jif, struct.pack("<I", (v + 1) & 0xFFFFFFFF))


uc.hook_add(UC_HOOK_MEM_READ, hook_jiffies, begin=jif, end=jif + 3)


def hook_unmapped(uc_, access, addr, size, value, _):
    pc = uc.reg_read(UC_ARM_REG_PC)
    print("unmapped access 0x%x at %s" % (addr, sym_of(pc)))
    return False


uc.hook_add(UC_HOOK_MEM_UNMAPPED, hook_unmapped)


def alloc(size):
    p = heap_ptr[0]
    heap_ptr[0] = (p + size + 63) & ~63
    uc.mem_write(p, b"\0" * size)
    return p


def call(name, *args):
    a = NAME2ADDR[name]
    regs_ = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
    sp = STACK + 0xF0000
    extra = list(args[4:])
    sp -= 4 * len(extra)
    for i, v in enumerate(extra):
        uc.mem_write(sp + 4 * i, struct.pack("<I", v))
    for i, v in enumerate(args[:4]):
        uc.reg_write(regs_[i], v)
    uc.reg_write(UC_ARM_REG_SP, sp)
    uc.reg_write(UC_ARM_REG_LR, RET)
    L("==== call %s" % name)
    try:
        uc.emu_start(a, RET, count=50_000_000)
    except UcError as e:
        pc = uc.reg_read(UC_ARM_REG_PC)
        print("%s: %s at %s (lr %s)" % (name, e, sym_of(pc), sym_of(uc.reg_read(UC_ARM_REG_LR))))
        L("!!!! %s failed: %s at %s" % (name, e, sym_of(pc)))
        return None
    r0 = uc.reg_read(UC_ARM_REG_R0)
    L("==== %s returned %d" % (name, r0))
    return r0


def u32(a, v=None):
    if v is None:
        return struct.unpack("<I", uc.mem_read(a, 4))[0]
    uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))


def u8(a, v=None):
    if v is None:
        return uc.mem_read(a, 1)[0]
    uc.mem_write(a, bytes([v & 0xFF]))


# ------------------------------------------------------------------ adapter
adapter = alloc(0x10000)
dvobj = alloc(0x10000)
u32(adapter + 20, dvobj)
u32(dvobj + 0x17C, adapter)                      # dvobj->padapters[IFACE_ID0]
u8(dvobj, 8)                                     # dvobj->chip_type = RTL8188F
u8(dvobj + 2, 8)                                 # dvobj->interface_type = RTW_SDIO
call("loadparam", adapter)
call("rtl8188fs_set_hal_ops", adapter)
call("rtw_hal_data_init", adapter)
hal = u32(adapter + 0x382C)
print("adapter %x hal %x" % (adapter, hal))
u8(adapter + 0x27B5, CHANNEL)                    # registrypriv.channel
call("hal_spec_init", adapter)
call("rtl8188f_read_chip_version", adapter)
call("rtw_hal_chip_configure", adapter)
call("rtw_hal_read_chip_info", adapter)
L("crystal cap from (fake) eFuse: 0x%02x" % u8(hal + 0xC278))
u8(hal + 0xC278, 0x20)                           # this board's eFuse value (device log: xtal 0x20)
call("rtl8188f_init_default_value", adapter)
call("rtw_hal_dm_init", adapter)
call("rtl8188fs_hal_init", adapter)

# --hwreg: after init, run SetHwReg8188FS for each "var:hexbytes" argument
for spec in [x for x in sys.argv[4:] if ":" in x]:
    var, data = spec.split(":")
    buf = alloc(64)
    uc.mem_write(buf, bytes.fromhex(data))
    L("######## SetHwReg %s %s" % (var, data))
    call("SetHwReg8188FS", adapter, int(var, 0), buf)
print("unknown imports called:", sorted(unknown))
log.close()
