#!/bin/bash
# Run the GlyphexOS kernel in QEMU's i.MX6 "sabrelite" machine.
#
# The sabrelite (i.MX6Q, Cortex-A9) shares the UART1, GIC, GPT/EPIT and
# uSDHC2 addresses with the i.MX6SLL, so the kernel core, SD driver, ext2 and
# logging can be exercised. Board-specific devices (EPDC, PMICs, touch) are
# absent and must fail gracefully with log messages.
#
# Usage: tools/run-qemu.sh [sd-image] [timeout-seconds]
#   default sd image: build/qemu-sd.img (created from build/glyphex-sdcard.img
#   if present, else a bare ext2 root image is made).
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
# the installed QEMU, or one unpacked into build/qemu-host (the qemu-system-arm, qemu-common and
# qemu-system-arm-firmware packages; no root needed)
QEMU="${QEMU:-$(command -v qemu-system-arm || echo "$REPO/build/qemu-host/usr/bin/qemu-system-arm")}"
QEMU_DIR="$(dirname "$(dirname "$QEMU")")"
SD="${1:-$REPO/build/qemu-sd.img}"
TIMEOUT="${2:-20}"

if [ ! -f "$SD" ]; then
    if [ -f "$REPO/build/glyphex-sdcard.img" ]; then
        cp "$REPO/build/glyphex-sdcard.img" "$SD"
    else
        echo "no SD image; run 'make image' first" >&2
        exit 1
    fi
fi

# QEMU needs a power-of-two SD card size.
size=$(stat -c %s "$SD")
p=1; while [ $p -lt "$size" ]; do p=$((p * 2)); done
[ "$p" -ne "$size" ] && truncate -s "$p" "$SD"

export LD_LIBRARY_PATH="$QEMU_DIR/lib:${LD_LIBRARY_PATH:-}"
exec timeout --foreground "$TIMEOUT" "$QEMU" -M sabrelite -m 3G -nographic \
    -L "$QEMU_DIR/share/qemu" \
    -serial mon:stdio -serial null \
    -drive file="$SD",if=none,id=rootcard,format=raw -device sd-card,drive=rootcard \
    -kernel "$REPO/build/qemu/glyphex.elf"
