#!/bin/bash
# Make a complete, bit-exact backup of the stock Kobo Clara HD (N249) microSD.
#
# Writes to stock-firmware/raw/:
#   boot-area.img          sectors 0 .. start of p1 (MBR, U-Boot, NTX "HW CONFIG"
#                          at sector 1024, kernel, device tree, E-Ink waveform)
#   rootfs.img             partition 1 (ext4), including root-only files and /dev nodes
#   ntxrecovery.img        partition 2 (ext4)
#   full-card.img          the entire card (~7.4 GB), the ultimate fallback
#   partition-table.sfdisk partition layout
#   SHA256SUMS             checksums of the above
#
# READ-ONLY: this script only reads from the card. It never writes to it.
#
# Usage: sudo /path/to/tools/dump-stock-raw.sh /dev/sdX

set -euo pipefail

DEV="${1:-}"
if [[ $EUID -ne 0 ]]; then
    echo "Run this with sudo." >&2
    exit 1
fi
if [[ -z "$DEV" || ! -b "$DEV" ]]; then
    echo "usage: sudo $0 /dev/sdX" >&2
    exit 1
fi

REPO="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
OUT="$REPO/stock-firmware/raw"
mkdir -p "$OUT"

NAME="$(basename "$DEV")"
P1_START="$(cat "/sys/block/$NAME/${NAME}1/start")"
echo "Device $DEV, partition 1 starts at sector $P1_START"

# Sanity check: the stock N249 card has the NTX "HW CONFIG" signature at sector 1024.
if ! dd if="$DEV" bs=512 skip=1024 count=1 status=none | grep -q "HW CONFIG"; then
    echo "No 'HW CONFIG' signature at sector 1024. Is $DEV really the Kobo card? Aborting." >&2
    exit 1
fi

echo "== boot area";        dd if="$DEV"      of="$OUT/boot-area.img"   bs=512 count="$P1_START" status=progress
echo "== rootfs (p1)";      dd if="${DEV}1"   of="$OUT/rootfs.img"      bs=4M status=progress
echo "== ntxrecovery (p2)"; dd if="${DEV}2"   of="$OUT/ntxrecovery.img" bs=4M status=progress
echo "== full card";        dd if="$DEV"      of="$OUT/full-card.img"   bs=4M status=progress
sfdisk -d "$DEV" > "$OUT/partition-table.sfdisk"

echo "== verifying full-card image against the card"
CARD_SUM="$(sha256sum < "$DEV" | cut -d' ' -f1)"
(cd "$OUT" && sha256sum boot-area.img rootfs.img ntxrecovery.img full-card.img > SHA256SUMS)
IMG_SUM="$(grep ' full-card.img$' "$OUT/SHA256SUMS" | cut -d' ' -f1)"
if [[ "$CARD_SUM" == "$IMG_SUM" ]]; then
    echo "full-card.img matches the card: $IMG_SUM"
else
    echo "WARNING: full-card.img does NOT match the card (card $CARD_SUM, image $IMG_SUM)" >&2
fi

# Hand ownership back to the user who ran sudo.
if [[ -n "${SUDO_UID:-}" ]]; then
    chown -R "$SUDO_UID:$SUDO_GID" "$OUT"
fi
sync
echo "Done. Files in $OUT"
