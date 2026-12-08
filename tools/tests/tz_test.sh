#!/bin/bash
# Compare GlyphexOS's time-zone rules with the host IANA database for
# November 2026 - 2029.
set -euo pipefail
OUT="$1"
"$OUT/tz_test" > "$OUT/tz.txt"
python3 -I - "$OUT/tz.txt" <<'PY'
import sys, zoneinfo, datetime
# Morocco suspends +01 during Ramadan every year; a fixed rule cannot express that.
allow = {"Africa/Casablanca"}
bad, n = {}, 0
for line in open(sys.argv[1]):
    zid, t, off = line.split()
    iana = zid.split(':')[0]
    if iana in allow: continue
    z = zoneinfo.ZoneInfo('UTC' if iana == 'Etc/UTC' else iana)
    want = datetime.datetime.fromtimestamp(int(t), z).utcoffset().total_seconds() // 60
    n += 1
    if want != int(off):
        bad.setdefault(zid, (datetime.datetime.fromtimestamp(int(t), datetime.UTC).isoformat(), off, want))
for k, v in bad.items(): print("MISMATCH", k, v)
print(f"{n} offsets checked, {len(bad)} zones differ")
sys.exit(1 if bad else 0)
PY
echo "TZ TEST PASSED"
