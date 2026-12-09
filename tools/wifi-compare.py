"""Diff the register state left by the stock driver (tools/wifi-emulate.py log)
and by ours (build/tests/wl_trace output). See tools/wifi-emulate.py."""
import re, sys


def replay(path, start=None):
    mac, rf, order = {}, {}, []
    on = start is None
    for line in open(path):
        if not on:
            on = start in line
            continue
        m = re.match(r"(?:PWR )?W(8|16|32) ([0-9a-f]+) = ([0-9a-f]+)", line)
        if m:
            n, a, v = int(m.group(1)) // 8, int(m.group(2), 16), int(m.group(3), 16)
            a &= 0xFFFFF
            for i in range(n):
                mac[a + i] = (v >> (8 * i)) & 0xFF
            order.append(("M", a, n, v))
            continue
        m = re.match(r"Wbuf ([0-9a-f]+) = ([0-9a-f]+)", line)
        if m:
            a = int(m.group(1), 16) & 0xFFFFF
            b = bytes.fromhex(m.group(2))
            for i, x in enumerate(b):
                mac[a + i] = x
            continue
        m = re.match(r"RF0 ([0-9a-f]+) = ([0-9a-f]+)", line)
        if m:
            rf[int(m.group(1), 16)] = int(m.group(2), 16)
            order.append(("R", int(m.group(1), 16), 0, int(m.group(2), 16)))
    return mac, rf, order


stock_mac, stock_rf, _ = replay(sys.argv[1], "call rtl8188fs_hal_init")
our_mac, our_rf, _ = replay(sys.argv[2])
skip_iqk = "--all" not in sys.argv


def dword_view(mac, a):
    return sum(mac.get(a + i, -1 if False else 0) << (8 * i) for i in range(4))


words = sorted({a & ~3 for a in list(stock_mac) + list(our_mac)})
print("MAC/BB registers that differ (stock vs ours; '--' = never written):")
for w in words:
    sb = [stock_mac.get(w + i) for i in range(4)]
    ob = [our_mac.get(w + i) for i in range(4)]
    if sb == ob:
        continue
    def fmt(bs):
        return "".join("--" if b is None else "%02x" % b for b in reversed(bs))
    print("  %05x  stock %s  ours %s" % (w, fmt(sb), fmt(ob)))
print("RF registers that differ:")
for r in sorted(set(stock_rf) | set(our_rf)):
    if stock_rf.get(r) != our_rf.get(r):
        s = "%05x" % stock_rf[r] if r in stock_rf else "--"
        o = "%05x" % our_rf[r] if r in our_rf else "--"
        print("  %02x  stock %s  ours %s" % (r, s, o))
