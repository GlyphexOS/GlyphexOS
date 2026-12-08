#!/bin/bash
# Copy books, comics and documents onto the GlyphexOS SD card (in a USB card
# reader), keeping the folder structure (a numbered folder is a series).
#
#   sudo tools/copy-books.sh /dev/sdX ~/Downloads/Books ~/Downloads/Manga ...
#
# Each folder is copied into /home/reader/Books/<folder name>/ on the card
# (a folder called "Books" is merged into /home/reader/Books itself).
# Files already on the card with the same size are skipped (rsync), nothing
# is deleted. The card's root partition is mounted for the copy and
# unmounted afterwards.
set -euo pipefail

die() { echo "copy-books: $*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || die "run with sudo (the card's files belong to root)"
DEV="${1:-}"
shift || true
[[ -n "$DEV" && -b "$DEV" && $# -gt 0 ]] || die "usage: sudo $0 /dev/sdX FOLDER [FOLDER...]"
[[ "$(lsblk -dno TYPE "$DEV")" == "disk" ]] || die "$DEV is not a whole disk"
RM="$(cat /sys/block/"$(basename "$DEV")"/removable 2>/dev/null || echo 0)"
TRAN="$(lsblk -dno TRAN "$DEV" | tr -d ' ')"
[[ "$RM" == "1" || "$TRAN" == "usb" || "$TRAN" == "mmc" ]] || die "$DEV is not removable/USB - refusing"
PART="$(lsblk -lnpo NAME "$DEV" | sed -n 2p)"
[[ -n "$PART" ]] || die "no partition on $DEV"
[[ "$(blkid -o value -s LABEL "$PART" 2>/dev/null)" == "glyphex-root" ]] || die "$PART is not a GlyphexOS card (label glyphex-root)"

MNT="$(findmnt -no TARGET "$PART" || true)"
MOUNTED=0
if [[ -z "$MNT" ]]; then
    MNT="$(mktemp -d)"
    mount "$PART" "$MNT"
    MOUNTED=1
fi
trap '[[ $MOUNTED == 1 ]] && { sync; umount "$MNT"; rmdir "$MNT"; }' EXIT

DEST="$MNT/home/reader/Books"
mkdir -p "$DEST"
for src in "$@"; do
    [[ -d "$src" ]] || { echo "skipping $src (not a folder)"; continue; }
    name="$(basename "$(readlink -f "$src")")"
    target="$DEST/$name"
    # a folder named "Books" is merged into the card's Books folder itself
    [[ "${name,,}" == "books" ]] && target="$DEST"
    echo "copying $src -> ${target#$MNT/home/reader/}"
    mkdir -p "$target"
    if command -v rsync >/dev/null; then
        rsync -rt --size-only --info=progress2 "$src"/ "$target"/
    else
        cp -rn "$src"/. "$target"/
    fi
done
sync
df -h "$MNT" | tail -1 | awk '{print "card: " $4 " free of " $2}'
echo "Done. Put the card back into the Kobo; the library updates on the next start (or tap Library twice)."
