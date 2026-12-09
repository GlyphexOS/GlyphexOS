#!/usr/bin/env python3
"""Extract the RTL8189FS firmware and init tables from the stock Kobo driver.

    tools/extract-wifi.py [stock-firmware/rootfs/drivers/mx6sll-ntx/wifi/8189fs.ko] [out.bin]

The stock module (8189fs.ko) keeps its data as ELF symbols:
  Array_MP_8188F_FW_NIC (+ ArrayLength_MP_8188F_FW_NIC), Array_MP_8188F_MAC_REG,
  Array_MP_8188F_PHY_REG, Array_MP_8188F_AGC_TAB, Array_MP_8188F_RadioA,
  Array_MP_8188F_PHY_REG_PG
Using the stock pair keeps firmware and tables at exactly the versions Kobo
ships on this board. Output (like the waveform: proprietary, never committed):
  "GXWF" u32 version=1, u32 count, then per blob: name[24] u32 length data (4-aligned)
installed by tools/mksdimage.py as /lib/firmware/rtl8189fs.bin.
"""
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
WANT = ["FW_NIC", "MAC_REG", "PHY_REG", "AGC_TAB", "RadioA", "PHY_REG_PG"]


def symbols(d):
    shoff = struct.unpack_from("<I", d, 0x20)[0]
    shentsize, shnum, _ = struct.unpack_from("<HHH", d, 0x2E)
    secs = [struct.unpack_from("<10I", d, shoff + i * shentsize) for i in range(shnum)]
    out = {}
    for s in secs:
        if s[1] != 2:                 # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        for k in range(s[5] // 16):
            nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", d, s[4] + k * 16)
            if shndx == 0 or shndx >= shnum:
                continue
            name = d[strtab[4] + nm:d.index(b"\0", strtab[4] + nm)].decode("latin-1")
            out[name] = (secs[shndx][4] + val, size)
    return out


def main():
    ko = Path(sys.argv[1]) if len(sys.argv) > 1 else REPO / "stock-firmware/rootfs/drivers/mx6sll-ntx/wifi/8189fs.ko"
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else REPO / "build/wifi/rtl8189fs.bin"
    if not ko.exists():
        print(f"extract-wifi: {ko} not found; the image will have no Wi-Fi firmware")
        return 1
    d = ko.read_bytes()
    syms = symbols(d)
    blobs = []
    for w in WANT:
        name = "Array_MP_8188F_" + w
        if name not in syms:
            sys.exit(f"extract-wifi: {name} missing in {ko}")
        off, size = syms[name]
        if w == "FW_NIC":
            loff, _ = syms["ArrayLength_MP_8188F_FW_NIC"]
            size = struct.unpack_from("<I", d, loff)[0]
        data = d[off:off + size]
        if w == "FW_NIC":
            sig, cat, fn, ver, sub = struct.unpack_from("<HBBHB", data, 0)
            if sig & 0xFFF0 != 0x88F0:
                sys.exit(f"extract-wifi: firmware signature 0x{sig:04x} is not RTL8188F")
            print(f"  firmware v{ver}.{sub}, {size} bytes")
        else:
            print(f"  {w}: {size // 4} words")
        blobs.append((w, data))
    out.parent.mkdir(parents=True, exist_ok=True)
    b = bytearray(b"GXWF" + struct.pack("<II", 1, len(blobs)))
    for name, data in blobs:
        b += name.encode().ljust(24, b"\0") + struct.pack("<I", len(data)) + data
        b += b"\0" * (-len(b) % 4)
    out.write_bytes(bytes(b))
    print(f"extract-wifi: {len(b)} bytes -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
