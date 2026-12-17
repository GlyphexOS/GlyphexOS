#!/bin/bash
# System updater test (tools/tests/update_test.c): build an old system and
# user files in an ext2 image, a .gxu update for it, run the install
# (normally, then with a power cut after the commit) and require e2fsck to
# find the file system clean.
set -euo pipefail
OUT="$1"
for mode in normal cut download chain; do
  W="$OUT/update-$mode"
  rm -rf "$W"; mkdir -p "$W/src/usr/lib/glyphex/lua" "$W/src/usr/share/glyphex" "$W/src/home/reader/Books" \
                         "$W/src/etc" "$W/src/var/lib/glyphex/update"
  printf 'old ui\n' > "$W/src/usr/lib/glyphex/lua/ui.lua"
  printf 'obsolete\n' > "$W/src/usr/share/glyphex/old.txt"
  printf '/usr/lib/glyphex/lua/ui.lua\n/usr/share/glyphex/old.txt\n/usr/share/glyphex/system-files.txt\n' \
    > "$W/src/usr/share/glyphex/system-files.txt"
  printf 'my book\n' > "$W/src/home/reader/Books/book.txt"
  printf 'my settings\n' > "$W/src/etc/glyphex.conf"
  head -c 300000 /dev/urandom > "$W/kernel.bin"
  python3 -I - "$W" <<'PY'
import hashlib, sys, zipfile, os
w = sys.argv[1]
files = {"usr/lib/glyphex/lua/ui.lua": b"new ui\n", "usr/share/glyphex/new.txt": b"added\n",
         "home/reader/Books/book.txt": b"EVIL\n", "etc/glyphex.conf": b"EVIL\n"}
kernel = open(f"{w}/kernel.bin", "rb").read()
gxu = f"{w}/src/var/lib/glyphex/update/glyphexos-0.7.0.gxu"
with zipfile.ZipFile(gxu, "w", zipfile.ZIP_DEFLATED) as z:
    man = []
    for p, d in files.items():
        man.append(f"{hashlib.sha256(d).hexdigest()} {len(d)} {p}")
        z.writestr("files/" + p, d)
    z.writestr("manifest.txt", "\n".join(man) + "\n")
    z.writestr("kernel.bin", kernel)
    z.writestr("update.ini", f"version = 0.7.0\nkernel_sha256 = {hashlib.sha256(kernel).hexdigest()}\n")
data = open(gxu, "rb").read()
open(f"{w}/src/var/lib/glyphex/update/state.ini", "w").write(
    f"latest = 0.7.0\nfile = glyphexos-0.7.0.gxu\nsha256 = {hashlib.sha256(data).hexdigest()}\nsize = {len(data)}\n")
PY
  if [ $mode = download ] || [ $mode = chain ]; then
    # nothing on the card yet: the update comes from the (fake) server
    mkdir -p "$W/served"
    mv "$W/src/var/lib/glyphex/update/glyphexos-0.7.0.gxu" "$W/served/"
    rm "$W/src/var/lib/glyphex/update/state.ini"
    python3 -I - "$W" <<'PY'
import hashlib, sys
w = sys.argv[1]
d = open(f"{w}/served/glyphexos-0.7.0.gxu", "rb").read()
open(f"{w}/served/glyphexos-update.ini", "w").write(
    "version = 0.7.0\nname = GlyphexOS 0.7.0 (test)\nfile = glyphexos-0.7.0.gxu\n"
    "url = https://github.com/GlyphexOS/GlyphexOS/releases/download/v0.7.0/glyphexos-0.7.0.gxu\n"
    f"size = {len(d)}\nsha256 = {hashlib.sha256(d).hexdigest()}\nnotes = test\nimportance = recommended\n")
PY
  fi
  if [ $mode = chain ]; then
    # several versions behind: 0.9.0 needs 0.8.0 first, and that one 0.7.0 (releases.ini)
    python3 -I - "$W" <<'PY'
import re, sys
w = sys.argv[1]
ini = open(f"{w}/served/glyphexos-update.ini").read()
g = dict(l.split(" = ", 1) for l in ini.splitlines())
new = ini.replace("0.7.0", "0.9.0") + "min_version = 0.8.0\n"
open(f"{w}/served/glyphexos-update.ini", "w").write(new)
out = "# every release\n"
for v, m in (("0.9.0", "0.8.0"), ("0.7.0", ""), ("0.8.0", "0.7.0")):
    out += f"[{v}]\n" + "".join(f"{k} = {g[k].replace('0.7.0', v)}\n" for k in ("file", "url", "size", "sha256"))
    out += f"min_version = {m}\n" if m else ""
open(f"{w}/served/releases.ini", "w").write(out)
PY
  fi
  truncate -s 64M "$W/root.img"
  mke2fs -q -F -t ext2 -b 4096 -I 128 -O none,filetype,sparse_super -E root_owner=0:0 -d "$W/src" "$W/root.img"
  truncate -s 8M "$W/disk.img"
  echo "=== update test: $mode"
  case $mode in
    cut)      extra=(cut) ;;
    download) extra=(download "$W/served/glyphexos-update.ini" "$W/served/glyphexos-0.7.0.gxu") ;;
    chain)    extra=(download "$W/served/glyphexos-update.ini" "$W/served/glyphexos-0.7.0.gxu" "$W/served/releases.ini") ;;
    *)        extra=() ;;
  esac
  "$OUT/update_test" "$W/root.img" "$W/disk.img" "$W/kernel.bin" "${extra[@]}"
  e2fsck -fn "$W/root.img" >/dev/null && echo "e2fsck: clean"
done
