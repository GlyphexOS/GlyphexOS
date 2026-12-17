#!/usr/bin/env python3
"""Build a GlyphexOS package (.gxa) from a directory.

    tools/gxpack.py <package-dir> [output.gxa]

The directory must contain manifest.ini (see docs/sdk/packages.md), the
entry Lua file and usually icon.png. Everything in the directory is added
(except hidden files and *.gxa). The manifest is checked the same way the
device checks it, and Lua files are syntax-checked with luac if available.

Install: copy the .gxa into /home/reader/Apps (apps), /home/reader/Readers (reading managers) or /home/reader/Homes
(home managers) on the SD card.
"""
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

def _api_level():
    """GX_API_LEVEL of include/glyphex/paths.h: the newest API this system has."""
    try:
        h = (Path(__file__).resolve().parent.parent / "include" / "glyphex" / "paths.h").read_text()
        return int(re.search(r"#define\s+GX_API_LEVEL\s+(\d+)", h).group(1))
    except (OSError, AttributeError, ValueError):
        return 3


API_LEVEL = _api_level()


def read_manifest(d):
    """Parse manifest.ini exactly like the device does (userspace/system/packages.c):
    'key = value' lines; [sections], '#' and ';' comments are ignored."""
    m = {}
    for line in (Path(d) / "manifest.ini").read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line[0] in "#;[" or "=" not in line:
            continue
        k, v = line.split("=", 1)
        m[k.strip()] = v.strip()
    return m


def check(d, m):
    errors = []
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", m.get("id", "")) or "." not in m.get("id", ""):
        errors.append("id must be reverse-DNS like com.example.myapp")
    if m.get("type", "app") not in ("app", "home", "reader", "files"):
        errors.append("type must be 'app', 'home', 'reader' or 'files'")
    if m.get("type") == "reader" and not m.get("formats"):
        errors.append("a reading manager must list the file formats it opens: formats = epub, pdf, ...")
    if not m.get("name"):
        errors.append("name is missing")
    if int(m.get("api", "1")) > API_LEVEL:
        errors.append(f"api {m['api']} is newer than this SDK ({API_LEVEL})")
    entry = m.get("entry", "main.lua")
    if not (d / entry).is_file():
        errors.append(f"entry file {entry} not found")
    icon = m.get("icon", "icon.png")
    if not (d / icon).is_file():
        print(f"gxpack: warning: icon {icon} not found (a letter will be shown instead)")
    luac = shutil.which("luac5.4") or shutil.which("luac")
    if luac:
        for f in d.rglob("*.lua"):
            r = subprocess.run([luac, "-p", str(f)], capture_output=True, text=True)
            if r.returncode:
                errors.append(r.stderr.strip())
    return errors


def slim_po(data):
    """A catalog without its comments: where a text comes from only matters to translators."""
    return b"\n".join(l for l in data.split(b"\n") if not l.startswith((b"#:", b"#.", b"# "))) + b"\n"


def pack(d, out=None):
    d = Path(d)
    m = read_manifest(d)
    errors = check(d, m)
    if errors:
        raise SystemExit("gxpack: %s:\n  " % d + "\n  ".join(errors))
    out = Path(out) if out else Path(d.name + ".gxa")
    out.parent.mkdir(parents=True, exist_ok=True)
    # native/ holds C sources of the package's native libraries (built into lib/*.so)
    files = sorted(p for p in d.rglob("*") if p.is_file() and not any(
        part.startswith(".") or part == "native" for part in p.relative_to(d).parts)
        and p.suffix not in (".gxa", ".c", ".h", ".o", ".d", ".full", ".pot") and p.name not in ("extra.txt", "CHANGELOG.md"))
    def add(z, f, rel):
        # fixed time stamps and modes: the same sources give the same bytes
        # (an App Store catalogue only changes when an app really changed)
        zi = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
        zi.external_attr = 0o644 << 16
        zi.compress_type = zipfile.ZIP_STORED if f.suffix == ".png" else zipfile.ZIP_DEFLATED
        z.writestr(zi, slim_po(f.read_bytes()) if f.suffix == ".po" else f.read_bytes(), compresslevel=9)

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        # manifest first, so it is quick to find
        add(z, d / "manifest.ini", "manifest.ini")
        for f in files:
            rel = f.relative_to(d).as_posix()
            if rel != "manifest.ini":
                add(z, f, rel)
    return m, out


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    m, out = pack(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None)
    print(f"gxpack: {m['id']} {m.get('version', '')} ({m.get('type', 'app')}) -> {out} "
          f"({out.stat().st_size} bytes)")
