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
removable_disks() {
    lsblk -dnP -o NAME,SIZE,TRAN,RM,MODEL | while read -r line; do
        eval "$line"   # NAME="sda" SIZE="7.4G" TRAN="usb" RM="1" MODEL="..."
        if [[ "$RM" == 1 || "$TRAN" == usb || "$TRAN" == mmc ]]; then echo "  /dev/$NAME  $SIZE  $TRAN  $MODEL"; fi
    done
}
[[ -n "$DEV" ]] || die "usage: sudo $0 /dev/sdX [image]"
if [[ ! -b "$DEV" ]]; then
    list="$(removable_disks)"
    if [[ -n "$list" ]]; then
        die "there is no disk at $DEV. Removable disks now:"$'\n'"$list"
    fi
    die "there is no disk at $DEV, and no removable disk is connected: plug in the card reader with the card, wait a few seconds, check 'lsblk', then try again"
fi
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
(( IMGSIZE <= SIZE )) || die "the image ($((IMGSIZE / 1000000)) MB) is bigger than the card ($((SIZE / 1000000)) MB) - use a bigger card"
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

# Use the whole card: grow partition 1 and its ext2 filesystem to the end of
# the card. (GlyphexOS also does this itself on first boot when the image was
# written some other way, e.g. with balenaEtcher.)
if command -v sfdisk >/dev/null && command -v resize2fs >/dev/null; then
    PART="$(lsblk -lnpo NAME "$DEV" | sed -n 2p)"
    if [[ -n "$PART" ]] && [[ "$(lsblk -lnpo NAME "$DEV" | wc -l)" == 2 ]]; then
        echo "growing $PART to the whole card..."
        echo ", +" | sfdisk -q --no-reread -N 1 "$DEV"
        blockdev --rereadpt "$DEV" 2>/dev/null || partprobe "$DEV" 2>/dev/null || true
        sleep 1
        e2fsck -fy "$PART" >/dev/null || true
        resize2fs "$PART"
        e2fsck -fn "$PART" >/dev/null && echo "root filesystem: $(lsblk -no SIZE "$PART" | tr -d ' ') (checked)"
    fi
else
    echo "(sfdisk/resize2fs not found: the Kobo grows the root filesystem on first boot instead)"
fi
echo "Put the card back into the Kobo and press the power button."
