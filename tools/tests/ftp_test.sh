#!/bin/sh
# FTP server (userspace/net/ftp.c) on the PC against curl: listing, upload,
# download, rename, delete, passive + active mode, password.
set -e
OUT=$1
ROOT=$(mktemp -d)
mkdir -p "$ROOT/home/reader/Books" "$ROOT/dev" "$ROOT/var/log"
echo "log line" > "$ROOT/var/log/latest.log"
echo "book" > "$ROOT/b.epub"
PORT=$((20000 + $$ % 10000))
"$OUT/ftp_host" "$ROOT" $PORT "secret" & PID=$!
trap 'kill $PID 2>/dev/null; rm -rf "$ROOT"' EXIT
sleep 0.5
U="ftp://reader:secret@127.0.0.1:$PORT"
fail() { echo "FAIL $1"; exit 1; }
curl -sf "ftp://reader:wrong@127.0.0.1:$PORT/" >/dev/null 2>&1 && fail "wrong password accepted"
curl -sf "$U/" | grep -q home || fail "list"
curl -sf "$U/" | grep -q " dev" && fail "/dev visible"
curl -sf -T "$ROOT/b.epub" "$U/home/reader/Books/" || fail "upload"
[ -f "$ROOT/home/reader/Books/b.epub" ] || fail "uploaded file missing"
curl -sf "$U/var/log/latest.log" | grep -q "log line" || fail "download"
curl -sf --ftp-port - "$U/var/log/latest.log" | grep -q "log line" || fail "active mode"
curl -sf -Q "-RNFR /home/reader/Books/b.epub" -Q "-RNTO /home/reader/Books/c.epub" "$U/" >/dev/null || fail "rename"
[ -f "$ROOT/home/reader/Books/c.epub" ] || fail "renamed file missing"
curl -sf -Q "-DELE /home/reader/Books/c.epub" "$U/" >/dev/null || fail "delete"
[ ! -f "$ROOT/home/reader/Books/c.epub" ] || fail "file not deleted"
echo "all FTP tests passed"
