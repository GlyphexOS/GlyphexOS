#!/bin/bash
# Write the GlyphexOS image to a microSD card (in a USB card reader).
#
#   sudo /path/to/GlyphexOS/tools/flash-sd.sh /dev/sdX [image]
#
# Safety checks: the target must be a whole removable/USB disk between 2 GB
# and 128 GB that is not the system disk. Its partitions are unmounted first,
# the image is written, then read back and compared.
set -euo pipefail

REPO="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
DEV="${1:-}"
IMG="${2:-$REPO/build/glyphex-sdcard.img}"

die() { echo "flash-sd: $*" >&2; exit 1; }

[[ $EUID -eq 0 ]] || die "run with sudo"
[[ -n "$DEV" && -b "$DEV" ]] || die "usage: sudo $0 /dev/sdX [image]"
[[ -f "$IMG" ]] || die "image $IMG not found (run 'make image' first)"
[[ "$(lsblk -dno TYPE "$DEV")" == "disk" ]] || die "$DEV is not a whole disk (give /dev/sdX, not a partition)"

NAME="$(basename "$DEV")"
SIZE=$(( $(cat /sys/block/"$NAME"/size) * 512 ))
RM="$(cat /sys/block/"$NAME"/removable 2>/dev/null || echo 0)"
TRAN="$(lsblk -dno TRAN "$DEV" | tr -d ' ')"
MODEL="$(lsblk -dno MODEL "$DEV" | sed 's/ *$//')"
ROOTDEV="$(findmnt -no SOURCE / | sed 's/\[.*//')"

if [[ "$RM" != "1" && "$TRAN" != "usb" && "$TRAN" != "mmc" ]]; then
    die "$DEV is not removable/USB (transport '$TRAN') - refusing"
fi
(( SIZE >= 2000000000 && SIZE <= 128000000000 )) || die "$DEV size $((SIZE / 1000000)) MB is outside 2-128 GB - refusing"
if lsblk -no PKNAME "$ROOTDEV" 2>/dev/null | grep -qx "$NAME"; then
    die "$DEV holds the running system - refusing"
fi

IMGSIZE=$(stat -c %s "$IMG")
echo "Target : $DEV  ($MODEL, $((SIZE / 1000000)) MB, transport ${TRAN:-?})"
echo "Image  : $IMG  ($((IMGSIZE / 1048576)) MiB)"
lsblk "$DEV"
echo
echo "Everything currently on $DEV in the first $((IMGSIZE / 1048576)) MiB will be overwritten."
read -r -p "Type YES to continue: " answer
[[ "$answer" == "YES" ]] || die "aborted"

for part in $(lsblk -lno NAME "$DEV" | tail -n +2); do
    if findmnt -no TARGET "/dev/$part" >/dev/null 2>&1; then
        echo "unmounting /dev/$part"
        umount "/dev/$part"
    fi
done

dd if="$IMG" of="$DEV" bs=4M conv=fsync status=progress
sync

echo "verifying..."
WANT=$(sha256sum < "$IMG" | cut -d' ' -f1)
GOT=$(head -c "$IMGSIZE" "$DEV" | sha256sum | cut -d' ' -f1)
[[ "$WANT" == "$GOT" ]] || die "verification FAILED (image $WANT, card $GOT)"
blockdev --rereadpt "$DEV" 2>/dev/null || true
echo "Done: $DEV verified ($WANT)."
echo "Put the card back into the Kobo and press the power button."
