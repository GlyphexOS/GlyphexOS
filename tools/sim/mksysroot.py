#!/usr/bin/env python3
"""Create a simulator sysroot: rootfs/ plus the bundled packages and books,
laid out exactly like the SD card image.  tools/sim/mksysroot.py <dir>"""
import shutil
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
import mksdimage  # noqa: E402

dest = Path(sys.argv[1] if len(sys.argv) > 1 else REPO / "build" / "sim" / "sysroot")
if dest.exists():
    shutil.rmtree(dest)
dest.mkdir(parents=True)
kernel = REPO / "build" / "glyphex.bin"
if not kernel.exists():
    kernel = dest / "glyphex.bin.placeholder"
    kernel.write_bytes(b"")
mksdimage.stage_system(dest, kernel)          # system files + built-in packages, like the card
mksdimage.install_user_files(dest, with_apps=True)   # the simulator keeps every app installed
print(f"sysroot: {dest}")
