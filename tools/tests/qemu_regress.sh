#!/bin/bash
# QEMU regression: three boots of a fresh SD image.
#   1. normal boot: root mounts, log persisted, bring-up completes
#   2. crash test (debug.crash_test=1): panic report written to panic.log
#   3. normal boot: previous crash detected and saved as crash-0002.log
# The ext2 root must pass e2fsck after every boot.
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO"
make -s QEMU=1 >/dev/null
make -s image >/dev/null
make -s -C tools/tests nativetest >/dev/null
SD=build/qemu-regress-sd.img
P1=build/qemu-regress-p1.img
cp build/glyphex-sdcard.img "$SD"
fail() { echo "QEMU REGRESSION FAILED: $*"; exit 1; }
# partition 1 as the MBR describes it now (the first boot grows it to the card's end)
p1_sectors() { python3 -I -c "import struct,sys; d=open(sys.argv[1],'rb').read(512); print(struct.unpack_from('<I', d, 446 + 12)[0])" "$SD"; }
extract() { dd if="$SD" of="$P1" bs=512 skip=49152 count="$(p1_sectors)" status=none; }
inject() { dd if="$P1" of="$SD" bs=512 seek=49152 conv=notrunc status=none; }
fsck_ok() { extract; e2fsck -fn "$P1" >/dev/null 2>&1 || fail "e2fsck after $1"; }
set_conf() {
    extract
    debugfs -R "cat /etc/glyphex.conf" "$P1" 2>/dev/null | grep -v '^debug\.' > build/regress.conf
    [ -n "${1:-}" ] && echo "$1" >> build/regress.conf
    debugfs -w -R "rm /etc/glyphex.conf" "$P1" >/dev/null 2>&1
    debugfs -w -R "write build/regress.conf /etc/glyphex.conf" "$P1" >/dev/null 2>&1
    inject
}
dcat() { debugfs -R "cat $1" "$P1" 2>/dev/null > build/regress-cat.txt || true; }
first_line_has() { dcat "$1"; head -1 build/regress-cat.txt | grep -q "$2"; }
boot() { tools/run-qemu.sh "$SD" "$1" > "build/qemu-boot$2.log" 2>&1 || true; }

# the native-loader fixture into ~/Apps (the image has no apps)
extract
debugfs -w -R "write build/tests/nativetest.gxa /home/reader/Apps/nativetest.gxa" "$P1" >/dev/null 2>&1
inject

boot 240 1
grep -q "bring-up finished" build/qemu-boot1.log || fail "boot 1 did not finish"
grep -q "root grow: filesystem grown" build/qemu-boot1.log || fail "boot 1 did not grow the root file system to the card"
grep -q "persisting kernel log to /var/log/boot-0001.log" build/qemu-boot1.log || fail "no log file on boot 1"
fsck_ok "boot 1"
dcat /var/log/boot-0001.log; grep -q "bring-up finished" build/regress-cat.txt || fail "boot log incomplete"
echo "boot 1 OK"
grep -q "runtime self-test: PASSED" build/qemu-boot1.log || {
    grep -E "runtime|E " build/qemu-boot1.log | tail -20
    fail "runtime self-test (Atrium headless on ARM) did not pass"
}
grep -q "native: loaded nativetest.so" build/qemu-boot1.log || fail "the test package's nativetest.so was not loaded"
grep -q "nativetest: add(2, 3) = 5, strlen = 7" build/qemu-boot1.log || fail "the native test library did not run"
echo "runtime self-test OK (incl. a native library)"

set_conf "debug.crash_test = 1"
boot 120 2          # on a busy computer the emulator is slow
grep -q "crash report written" build/qemu-boot2.log || fail "no crash report on boot 2"
fsck_ok "boot 2"
first_line_has /var/log/panic.log "GLYPHEXOS PANIC" || fail "panic.log empty"
echo "boot 2 (crash test) OK"

set_conf ""
boot 240 3
grep -q "previous boot crashed" build/qemu-boot3.log || fail "boot 3 did not notice the crash"
fsck_ok "boot 3"
first_line_has /var/log/crash-0002.log "GLYPHEXOS PANIC" || fail "crash-0002.log missing"
first_line_has /var/log/panic.log "no crash recorded" || fail "panic.log not reset"
echo "boot 3 OK"
echo "QEMU REGRESSION PASSED"
