#!/usr/bin/env python3
"""Make packages/bible/catalog.tsv: the public-domain Bibles of eBible.org.

    tools/mkbiblecatalog.py translations.csv [packages/bible/catalog.tsv]

translations.csv: https://ebible.org/Scriptures/translations.csv. Kept: rows
whose Copyright column is "public domain" and that can be downloaded. Lines:
id, language, title, OT books, NT books, deuterocanon books, format (vpl, or
usfm for the KJV with Strong's numbers). The app can refresh the list itself.
"""
import csv, sys

src = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else "packages/bible/catalog.tsv"
rows = []
for r in csv.DictReader(open(src, encoding="utf-8")):
    if not r["Copyright"].strip().lower().startswith("public domain") or r["downloadable"] != "True":
        continue
    title = (r["shortTitle"] or r["title"]).replace("\t", " ").strip()
    lang = r["languageNameInEnglish"].replace("\t", " ").strip()
    rows.append([r["translationId"], lang, title, r["OTbooks"] or "0", r["NTbooks"] or "0", r["DCbooks"] or "0",
                 "usfm" if r["translationId"] == "eng-kjv2006" else "vpl"])
order = {"eng-kjv2006": 0, "engwebp": 1, "eng-kjv": 2, "eng-asv": 3, "engbsb": 4}
rows.sort(key=lambda r: (r[1] != "English", order.get(r[0], 99), r[1], r[2]))
with open(out, "w", encoding="utf-8") as f:
    f.write("# id\tlanguage\ttitle\tOT\tNT\tDC\tformat   (public domain, from eBible.org; tools/mkbiblecatalog.py)\n")
    for r in rows:
        f.write("\t".join(r) + "\n")
print(f"{len(rows)} public-domain translations -> {out}")
