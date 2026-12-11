#!/usr/bin/env python3
"""Check that a native library (lib/<name>.so of a package) only needs symbols
the kernel exports (build/gen/ksyms.c, made by tools/mkksyms.py).

Apps are built outside this repository (GlyphexOS/apps), so the kernel's
export table is the contract between the two: a symbol missing here would
make require() fail on the device with "undefined symbol".

Usage: check-native-syms.py --nm arm-none-eabi-nm --ksyms build/gen/ksyms.c lib.so ...
"""
import argparse
import re
import subprocess
import sys

# remapped by the loader itself (userspace/runtime/native.c)
LOADER = {"__assert_func", "abort", "exit", "_exit"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nm", default="arm-none-eabi-nm")
    ap.add_argument("--ksyms", required=True)
    ap.add_argument("libs", nargs="+")
    a = ap.parse_args()
    exported = set(re.findall(r'\{ *"([A-Za-z_][A-Za-z0-9_]*)"', open(a.ksyms, encoding="utf-8").read()))
    if not exported:
        sys.exit(f"{a.ksyms}: no symbols found (build the kernel first: make)")
    bad = 0
    for lib in a.libs:
        out = subprocess.run([a.nm, "-D", "--undefined-only", lib], capture_output=True, text=True, check=True).stdout
        need = {line.split()[-1] for line in out.splitlines() if line.split()}
        missing = sorted(n for n in need - exported - LOADER if not n.startswith("__gmon"))
        if missing:
            bad += 1
            print(f"{lib}: the kernel does not export: {' '.join(missing)}", file=sys.stderr)
            print("  add them to tools/kernel-exports.txt in GlyphexOS (newlib/libgcc functions only)", file=sys.stderr)
        else:
            print(f"{lib}: {len(need)} kernel symbols, all exported")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
