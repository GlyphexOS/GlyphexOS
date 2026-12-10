#!/usr/bin/env python3
"""Build a GlyphexOS system update for a GitHub release (docs/updates.md).

Output (in --out):
  glyphexos-<version>.gxu    zip: update.ini, kernel.bin, manifest.txt, files/<path>
  glyphexos-update.ini       what devices read first: version, notes, file, size, sha256
  release-notes.md           the text for the GitHub release page

Upload both glyphexos-* files as assets of a release tagged v<version> on
GlyphexOS/GlyphexOS and mark it "latest": devices fetch
  https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini

Only system files go in (tools/mksdimage.py stage_system): never anything
proprietary (Wi-Fi firmware, waveforms, the stock card), never the user's
home, settings (/etc/glyphex.conf) or /var.

Usage: tools/mkrelease.py --kernel build/glyphex.bin --out build/release [--notes "..."] [--min-version 0.6.0]
"""
import argparse
import hashlib
import re
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import mksdimage  # noqa: E402


def version():
    m = re.search(r'#define GLYPHEX_VERSION\s+"([^"]+)"', (REPO / "include/glyphex/kernel.h").read_text())
    if not m:
        sys.exit("mkrelease: GLYPHEX_VERSION not found in include/glyphex/kernel.h")
    return m.group(1)


def codename():
    m = re.search(r'#define GLYPHEX_CODENAME\s+"([^"]+)"', (REPO / "include/glyphex/kernel.h").read_text())
    return m.group(1) if m else ""


def notes_for(ver):
    """docs/release-notes/<ver>.md: the first paragraph is the short note devices show."""
    f = REPO / "docs" / "release-notes" / f"{ver}.md"
    if not f.exists():
        return "", ""
    text = f.read_text(encoding="utf-8")
    body = "\n".join(line for line in text.splitlines() if not line.startswith("#")).strip()
    first = body.split("\n\n")[0].replace("\n", " ").strip()
    return first, text


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--notes", default=None, help="short release note shown on the devices")
    ap.add_argument("--min-version", default="", help="oldest version that may install this update")
    a = ap.parse_args()

    ver = version()
    kernel = Path(a.kernel).read_bytes()
    if len(kernel) > 9216 * 512:
        sys.exit(f"mkrelease: the kernel is {len(kernel)} bytes; U-Boot loads only 4.5 MiB")
    short, long_notes = notes_for(ver)
    if a.notes:
        short = a.notes
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    gxu = out / f"glyphexos-{ver}.gxu"

    with tempfile.TemporaryDirectory() as tmp:
        staging = Path(tmp) / "root"
        staging.mkdir()
        files = mksdimage.stage_system(staging, a.kernel)
        manifest = []
        with zipfile.ZipFile(gxu, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for path in files:
                rel = path.lstrip("/")
                data = (staging / rel).read_bytes()
                manifest.append(f"{sha(data)} {len(data)} {rel}")
                stored = rel.endswith((".png", ".gxa", ".jpg", ".ttf", ".otf", ".dz"))
                z.writestr("files/" + rel, data, compress_type=zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED)
            z.writestr("manifest.txt", "\n".join(manifest) + "\n")
            z.writestr("kernel.bin", kernel)
            z.writestr("update.ini", f"version = {ver}\nkernel_sha256 = {sha(kernel)}\nfiles = {len(manifest)}\n")

    data = gxu.read_bytes()
    name = f"GlyphexOS {ver}" + (f" ({codename()})" if codename() else "")
    ini = (f"# GlyphexOS update information (read by devices; see docs/updates.md)\n"
           f"version = {ver}\nname = {name}\nfile = {gxu.name}\nsize = {len(data)}\nsha256 = {sha(data)}\n")
    if a.min_version:
        ini += f"min_version = {a.min_version}\n"
    if short:
        ini += f"notes = {short}\n"
    (out / "glyphexos-update.ini").write_text(ini)
    (out / "release-notes.md").write_text(long_notes or f"# {name}\n\n{short}\n")
    print(f"mkrelease: {gxu} ({len(data)} bytes, {len(manifest)} files, kernel {len(kernel)} bytes)")
    print(f"mkrelease: upload {gxu.name} and glyphexos-update.ini to the release v{ver} on GlyphexOS/GlyphexOS")


if __name__ == "__main__":
    main()
