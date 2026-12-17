#!/usr/bin/env python3
"""Make third_party/fonts/NotoSansCJK-Subset.otf: the Chinese, Japanese and
Korean characters that modern text uses (GB 2312, JIS level 1, KS X 1001
syllables, Big5 level 1, kana, punctuation), cut from Noto Sans CJK (SIL OFL).
The complete font is 19 MB; this one is loaded only when such text is shown.

Usage: tools/mkcjk.py [/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc]
"""
import sys
from pathlib import Path
from fontTools import subset
from fontTools.ttLib import TTCollection

SRC = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"
OUT = Path(__file__).resolve().parent.parent / "third_party/fonts/NotoSansCJK-Subset.otf"


def charset(codec, leads, trails):
    out = set()
    for a in leads:
        for b in trails:
            try:
                s = bytes([a, b]).decode(codec)
            except UnicodeDecodeError:
                continue
            out.update(map(ord, s))
    return out


cps = charset("gb2312", range(0xA1, 0xF8), range(0xA1, 0xFF))
cps |= charset("euc_jp", range(0xA1, 0xD0), range(0xA1, 0xFF))
cps |= charset("euc_kr", range(0xB0, 0xC9), range(0xA1, 0xFF))
cps |= charset("big5", range(0xA4, 0xC7), list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)))
cps |= set(range(0x3000, 0x3100)) | set(range(0x3130, 0x3190)) | set(range(0xFF00, 0xFFEF))
cps = {c for c in cps if c >= 0x2E80}

coll = TTCollection(SRC)
font = next(f for f in coll.fonts if f["name"].getDebugName(1) == "Noto Sans CJK SC")
opt = subset.Options()
opt.layout_features = []
opt.hinting = False
opt.desubroutinize = False
opt.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
opt.notdef_outline = True
opt.drop_tables += ["vhea", "vmtx", "VORG", "BASE", "GSUB", "GPOS", "GDEF"]
s = subset.Subsetter(opt)
s.populate(unicodes=cps)
s.subset(font)
font.save(OUT)
print(f"{OUT}: {len(cps)} characters, {OUT.stat().st_size} bytes")
