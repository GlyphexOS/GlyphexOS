#!/bin/bash
# Encrypted homes: format core (gocryptfs vectors and example volume), the
# file system layer, and end to end on the ext2 driver, checked by e2fsck and
# by decrypting the volume with tools/glyphex-crypt.py (docs/encryption.md).
set -euo pipefail
OUT="$1"
HERE="$(cd "$(dirname "$0")" && pwd)"
EX="$HERE/data/gocryptfs-v1.3"
"$OUT/gcfs_test" "$EX" | tail -1
W="$OUT/cryptfs-work"; rm -rf "$W"
ASAN_OPTIONS=detect_leaks=0 "$OUT/cryptfs_test" "$EX" "$W" 2>/dev/null | grep -v '^ok' || true
echo 4821 > "$W/pw"
python3 -I "$HERE/../glyphex-crypt.py" extract "$W/home.crypt" "$W/plain-python" --password-file "$W/pw" >/dev/null
diff -r "$W/plain-expected" "$W/plain-python" && echo "glyphex-crypt.py decrypts the volume written by the device code: identical"
IMG="$OUT/crypt-ext2.img"; E="$OUT/crypt-ext2-expected"; rm -rf "$IMG" "$E" "$OUT/crypt-ext2-dump" "$OUT/crypt-ext2-plain"
truncate -s 64M "$IMG"
mke2fs -q -F -t ext2 -b 4096 -I 128 -O none,filetype,sparse_super "$IMG"
"$OUT/crypt_ext2_test" "$IMG" "$E" 2>/dev/null | tail -1
e2fsck -fn "$IMG" >/dev/null && echo "e2fsck: clean"
mkdir -p "$OUT/crypt-ext2-dump"
debugfs -R "rdump /home/alice.crypt $OUT/crypt-ext2-dump" "$IMG" 2>/dev/null
echo "correct horse" > "$OUT/crypt-pw"
python3 -I "$HERE/../glyphex-crypt.py" extract "$OUT/crypt-ext2-dump/alice.crypt" "$OUT/crypt-ext2-plain" --password-file "$OUT/crypt-pw" >/dev/null
rm -rf "$E/unused"
diff -r "$E" "$OUT/crypt-ext2-plain" && echo "ext2 + encrypted home: every file decrypts on a computer, identical"
IMG2="$OUT/users-conv.img"; rm -f "$IMG2"; truncate -s 64M "$IMG2"
mke2fs -q -F -t ext2 -b 4096 -I 128 -O none,filetype,sparse_super "$IMG2" 2>/dev/null
ASAN_OPTIONS=detect_leaks=0 "$OUT/users_conv_test" "$IMG2" 2>"$OUT/users-conv.log" | tail -3
e2fsck -fn "$IMG2" >/dev/null && echo "e2fsck after encrypting and decrypting a home: clean"
