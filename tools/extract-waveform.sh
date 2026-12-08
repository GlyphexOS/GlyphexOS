#!/bin/bash
# Extract the panel waveform from a stock Kobo Clara HD card image.
#
# The waveform sits at sector 14336 behind a Netronix binary header (last 16
# bytes of sector 14335: magic ff f5 af ff 78 56 34 12 + 32-bit size). It is
# already in i.MX EPDC format (see docs/waveform.md).
#
# Usage: tools/extract-waveform.sh [boot-area.img|full-card.img] [out.fw]
#   defaults: stock-firmware/raw/boot-area.img -> waveforms/epdc.fw
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IN="${1:-$REPO/stock-firmware/raw/boot-area.img}"
OUT="${2:-$REPO/waveforms/epdc.fw}"
mkdir -p "$(dirname "$OUT")"
python3 -I - "$IN" "$OUT" <<'EOF'
import struct, sys, hashlib
src, dst = sys.argv[1], sys.argv[2]
with open(src, 'rb') as f:
    f.seek(14335 * 512 + 0x1F0)
    hdr = f.read(16)
    if hdr[:8] != bytes.fromhex('fff5afff78563412'):
        sys.exit('no Netronix waveform header at sector 14335')
    size = struct.unpack('<I', hdr[8:12])[0]
    f.seek(14336 * 512)
    data = f.read(size)
if len(data) != size:
    sys.exit('image truncated')
trc = data[0x26]
temps = list(data[48:48 + trc + 1])
first = struct.unpack('<I', data[48 + trc + 2:48 + trc + 6])[0]
open(dst, 'wb').write(data)
print(f'{dst}: {size} bytes, {first // 8} modes, temperature bounds {temps} C')
print(f'sha256 {hashlib.sha256(data).hexdigest()}')
EOF
