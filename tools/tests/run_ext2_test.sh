#!/bin/bash
# Build an ext2 image exactly like the SD card root (tools/mksdimage.py),
# run the ext2/VFS workload on it, then require a clean e2fsck and compare a
# file written by GlyphexOS with what Linux's debugfs reads back.
set -euo pipefail
OUT="$1"
IMG="$OUT/ext2-test.img"
SRC="$OUT/ext2-src"
rm -rf "$SRC" "$IMG"
mkdir -p "$SRC/etc" "$SRC/var"
printf 'glyphex\n' > "$SRC/etc/hostname"
ln -s hostname "$SRC/etc/link"
truncate -s 256M "$IMG"
mke2fs -q -F -t ext2 -b 4096 -I 128 -O none,filetype,sparse_super -L glyphex-root \
       -E root_owner=0:0 -d "$SRC" "$IMG"

"$OUT/ext2_test" "$IMG"

echo "--- e2fsck"
e2fsck -fn "$IMG"

echo "--- debugfs content check"
debugfs -R "dump /check.bin $OUT/check.bin" "$IMG" 2>/dev/null
python3 -I - "$OUT/check.bin" <<'EOF'
import sys
data = open(sys.argv[1], 'rb').read()
seed = 1
exp = bytearray()
for _ in range(1234567):
    seed = (seed * 1103515245 + 12345) & 0xffffffff
    exp.append((seed >> 16) & 0xff)
assert data == bytes(exp), "debugfs content differs from what GlyphexOS wrote"
print("debugfs content OK (%d bytes)" % len(data))
EOF
echo "EXT2 TEST PASSED"
