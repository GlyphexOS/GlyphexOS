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


RELEASES_HEAD = """# Every GlyphexOS release (written by tools/mkrelease.py, read by readers that
# are several versions behind: docs/updates.md).
"""

META = re.compile(r"<!--(.*?)-->", re.S)
META_KEYS = ("importance", "notice", "backup")


def notes_for(ver):
    """docs/release-notes/<ver>.md: the first paragraph is the short note devices
    show. An HTML comment may carry what devices say about the release
    (invisible on GitHub):

        <!--
        importance: normal | recommended | critical
        backup: yes          (ask people to back up their files before installing)
        notice: One paragraph shown with the update notification and on the
                Updates page, e.g. why this release matters.
        -->
    """
    f = REPO / "docs" / "release-notes" / f"{ver}.md"
    if not f.exists():
        return "", "", {}
    text = f.read_text(encoding="utf-8")
    meta = {}
    for block in META.findall(text):
        key = None
        for line in block.splitlines():
            m = re.match(r"\s*([a-z_]+)\s*:\s*(.*)$", line)
            if m and m.group(1) in META_KEYS:
                key = m.group(1)
                meta[key] = m.group(2).strip()
            elif key and line.strip():
                meta[key] += " " + line.strip()
    plain = META.sub("", text)
    body = "\n".join(line for line in plain.splitlines() if not line.startswith("#")).strip()
    first = body.split("\n\n")[0].replace("\n", " ").strip()
    return first, text, meta


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--notes", default=None, help="short release note shown on the devices")
    ap.add_argument("--min-version", default="", help="oldest version that may install this update")
    ap.add_argument("--base-url", default="https://github.com/GlyphexOS/GlyphexOS/releases/download",
                    help="where releases are published: <base>/v<version>/<file>")
    a = ap.parse_args()

    ver = version()
    kernel = Path(a.kernel).read_bytes()
    if len(kernel) > 9216 * 512:
        sys.exit(f"mkrelease: the kernel is {len(kernel)} bytes; U-Boot loads only 4.5 MiB")
    short, long_notes, meta = notes_for(ver)
    if meta.get("importance", "normal") not in ("normal", "recommended", "critical"):
        sys.exit(f"mkrelease: importance must be normal, recommended or critical, not {meta['importance']}")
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
    name = f"GlyphexOS {ver}"
    # The download address, always explicit: devices must never work it out from
    # where the .ini request was redirected to (GitHub's signed per-file
    # addresses: that is why 0.7.0 could not download 0.8.0). A versioned
    # release address, so it stays right after newer releases come out.
    url = f"{a.base_url.rstrip('/')}/v{ver}/{gxu.name}"
    ini = (f"# GlyphexOS update information (read by devices; see docs/updates.md)\n"
           f"version = {ver}\nname = {name}\nfile = {gxu.name}\nurl = {url}\nsize = {len(data)}\nsha256 = {sha(data)}\n")
    if a.min_version:
        ini += f"min_version = {a.min_version}\n"
    if short:
        ini += f"notes = {short}\n"
    # read by GlyphexOS 0.8+ (older versions ignore unknown keys)
    for k in META_KEYS:
        if meta.get(k):
            ini += f"{k} = {' '.join(meta[k].split())}\n"
    (out / "glyphexos-update.ini").write_text(ini)
    # releases.ini in the repository: every release, for readers that have to
    # install versions in between (docs/updates.md "Several versions behind")
    listing = REPO / "releases.ini"
    old = listing.read_text() if listing.exists() else RELEASES_HEAD
    old = re.sub(rf"\n\[{re.escape(ver)}\]\n(?:(?!\[).*\n?)*", "\n", old)
    entry = f"\n[{ver}]\nfile = {gxu.name}\nurl = {url}\nsize = {len(data)}\nsha256 = {sha(data)}\n"
    if a.min_version:
        entry += f"min_version = {a.min_version}\n"
    if short:
        entry += f"notes = {short}\n"
    listing.write_text(re.sub(r"\n{3,}", "\n\n", old.rstrip("\n") + "\n" + entry))
    (out / "release-notes.md").write_text(long_notes or f"# {name}\n\n{short}\n")
    print(f"mkrelease: {gxu} ({len(data)} bytes, {len(manifest)} files, kernel {len(kernel)} bytes)")
    print(f"mkrelease: upload {gxu.name} and glyphexos-update.ini to the release v{ver} on GlyphexOS/GlyphexOS")


if __name__ == "__main__":
    main()
