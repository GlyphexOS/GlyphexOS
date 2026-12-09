#!/usr/bin/env python3
"""Build the bundled English dictionary: WordNet 3.1 -> StarDict (dictzip).

    tools/mkdict.py [--source wn3.1.dict.tar.gz] [--out rootfs/usr/share/dict/wordnet]

Downloads WordNet 3.1 from Princeton (https://wordnetcode.princeton.edu/
wn3.1.dict.tar.gz) unless --source is given, and writes
  wordnet.ifo, wordnet.idx, wordnet.syn, wordnet.dict.dz
which GlyphexOS reads with userspace/lib/dict.c. Irregular forms from the
WordNet exception lists ("went" -> "go") go into the .syn file.

The output is cached in build/dict/ and copied into the SD image by
tools/mksdimage.py (it is not committed). WordNet licence: see
docs/dictionaries.md (free to use and redistribute with the notice).
"""
import argparse
import io
import re
import struct
import sys
import tarfile
import urllib.request
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
URL = "https://wordnetcode.princeton.edu/wn3.1.dict.tar.gz"
POS = [("noun", "n", "noun"), ("verb", "v", "verb"), ("adj", "a", "adjective"), ("adv", "r", "adverb")]
CHUNK = 58315                       # dictzip's usual chunk length

LICENSE = ("WordNet 3.1 Copyright 2011 by Princeton University. All rights reserved. "
           "Permission to use, copy, modify and distribute this software and database and its documentation "
           "for any purpose and without fee or royalty is hereby granted, provided that the copyright notice "
           "and these statements appear on all copies. WordNet is a registered trademark of Princeton University.")


def load_tar(src):
    files = {}
    with tarfile.open(fileobj=io.BytesIO(src), mode="r:gz") as t:
        for m in t.getmembers():
            if m.isfile() and m.name.startswith("dict/"):
                files[m.name[5:]] = t.extractfile(m).read().decode("latin-1")
    return files


def parse_data(text):
    """data.<pos>: offset -> (words, gloss, ss_type)"""
    syn = {}
    for line in text.splitlines():
        if line.startswith("  "):
            continue
        head, _, gloss = line.partition(" | ")
        f = head.split()
        off, ss_type, wcnt = f[0], f[2], int(f[3], 16)
        words = [f[4 + 2 * i].replace("_", " ") for i in range(wcnt)]
        words = [re.sub(r"\((a|p|ip)\)$", "", w) for w in words]
        syn[off] = (words, gloss.strip(), ss_type)
    return syn


def fmt_gloss(gloss):
    # "definition; "example one"; "example two""
    parts = re.split(r';\s*(?=")', gloss)
    definition = parts[0].strip().rstrip(";")
    examples = [p.strip().strip('"').strip() for p in parts[1:] if p.strip()]
    return definition, examples


def build(files):
    data = {pos: parse_data(files["data." + pos]) for pos, _, _ in POS}
    entries = {}                     # lemma (display form) -> {pos: [offsets]}
    for pos, _, _ in POS:
        for line in files["index." + pos].splitlines():
            if line.startswith("  "):
                continue
            f = line.split()
            lemma = f[0].replace("_", " ")
            p_cnt = int(f[3])
            synsets = f[6 + p_cnt:]
            entries.setdefault(lemma, {})[pos] = synsets
    out = {}
    for lemma, by_pos in entries.items():
        lines = []
        for pos, _, label in POS:
            if pos not in by_pos:
                continue
            lines.append(f"{label}")
            for k, off in enumerate(by_pos[pos], 1):
                words, gloss, _ = data[pos][off]
                definition, examples = fmt_gloss(gloss)
                lines.append(f"{k}. {definition}")
                for ex in examples[:2]:
                    lines.append(f"   “{ex}”")
                others = [w for w in words if w.lower() != lemma.lower()]
                if others:
                    lines.append("   Also: " + ", ".join(others[:6]))
            lines.append("")
        out[lemma] = "\n".join(lines).strip() + "\n"
    syns = {}
    for pos, _, _ in POS:
        for line in files.get(pos + ".exc", "").splitlines():
            f = line.split()
            if len(f) >= 2:
                form, base = f[0].replace("_", " "), f[1].replace("_", " ")
                if base in out and form not in out:
                    syns.setdefault(form, base)
    return out, syns


def g_ascii_casecmp_key(w):
    return (w.encode("utf-8").lower(), w.encode("utf-8"))


def write(out_dir, entries, syns, name):
    out_dir.mkdir(parents=True, exist_ok=True)
    words = sorted(entries, key=g_ascii_casecmp_key)
    dict_bytes = io.BytesIO()
    idx = io.BytesIO()
    index_of = {}
    for i, w in enumerate(words):
        b = entries[w].encode("utf-8")
        idx.write(w.encode("utf-8") + b"\0" + struct.pack(">II", dict_bytes.tell(), len(b)))
        dict_bytes.write(b)
        index_of[w] = i
    raw = dict_bytes.getvalue()
    # dictzip: gzip member with an RA extra field listing the compressed size of every chunk
    comp = zlib.compressobj(9, zlib.DEFLATED, -15)
    chunks, sizes = [], []
    for o in range(0, len(raw), CHUNK):
        c = comp.compress(raw[o:o + CHUNK]) + comp.flush(zlib.Z_FULL_FLUSH)
        chunks.append(c)
        sizes.append(len(c))
    tail = comp.flush(zlib.Z_FINISH)
    if len(sizes) > 32000:
        sys.exit("dictionary too large for one dictzip member")
    ra = struct.pack("<HHH", 1, CHUNK, len(sizes)) + b"".join(struct.pack("<H", s) for s in sizes)
    extra = b"RA" + struct.pack("<H", len(ra)) + ra
    header = b"\x1f\x8b\x08\x04" + struct.pack("<I", 0) + b"\x02\x03" + struct.pack("<H", len(extra)) + extra
    trailer = struct.pack("<II", zlib.crc32(raw) & 0xffffffff, len(raw) & 0xffffffff)
    (out_dir / f"{name}.dict.dz").write_bytes(header + b"".join(chunks) + tail + trailer)
    (out_dir / f"{name}.idx").write_bytes(idx.getvalue())
    syn = io.BytesIO()
    for form in sorted(syns, key=g_ascii_casecmp_key):
        syn.write(form.encode("utf-8") + b"\0" + struct.pack(">I", index_of[syns[form]]))
    (out_dir / f"{name}.syn").write_bytes(syn.getvalue())
    ifo = ["StarDict's dict ifo file", "version=3.0.0", f"wordcount={len(words)}", f"synwordcount={len(syns)}",
           f"idxfilesize={len(idx.getvalue())}", "bookname=WordNet English Dictionary",
           "author=Princeton University", "website=https://wordnet.princeton.edu",
           "description=" + LICENSE, "sametypesequence=m", ""]
    (out_dir / f"{name}.ifo").write_text("\n".join(ifo), encoding="utf-8")
    total = sum((out_dir / f).stat().st_size for f in (f"{name}.dict.dz", f"{name}.idx", f"{name}.syn", f"{name}.ifo"))
    print(f"mkdict: {len(words)} words, {len(syns)} irregular forms, text {len(raw) >> 10} KB, "
          f"files {total >> 10} KB -> {out_dir}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", help="wn3.1.dict.tar.gz (downloaded if missing)")
    ap.add_argument("--out", default=str(REPO / "build" / "dict" / "wordnet"))
    a = ap.parse_args()
    out = Path(a.out)
    if (out / "wordnet.ifo").exists() and not a.source:
        print(f"mkdict: {out} is up to date")
        return
    if a.source:
        src = Path(a.source).read_bytes()
    else:
        cache = REPO / "build" / "dict" / "wn3.1.dict.tar.gz"
        if not cache.exists():
            cache.parent.mkdir(parents=True, exist_ok=True)
            print(f"mkdict: downloading {URL}")
            with urllib.request.urlopen(URL, timeout=120) as r:
                cache.write_bytes(r.read())
        src = cache.read_bytes()
    entries, syns = build(load_tar(src))
    write(out, entries, syns, "wordnet")


if __name__ == "__main__":
    main()
