# Dictionaries

Hold a word in a book and tap **Look up**, or use **Look up** in the reader
menu to type a word. Definitions come from StarDict dictionaries
(`userspace/lib/dict.c`, Lua `gx.dict`).

## Bundled: WordNet

Every GlyphexOS image includes the WordNet 3.1 English dictionary (Princeton
University; free to use and redistribute with its notice, which is in the
`.ifo` file): 147 000 words, irregular forms ("went" → "go") as synonyms,
about 10 MB in `/usr/share/dict/wordnet`. It is downloaded from
<https://wordnetcode.princeton.edu/wn3.1.dict.tar.gz> and converted when the
image is built (`tools/mkdict.py`, cached in `build/dict/`).

## Adding dictionaries

Copy any StarDict dictionary (the `.ifo`, `.idx` (or `.idx.gz`), `.dict` or
`.dict.dz` and optional `.syn` files, in a folder or loose) into
`/home/reader/Dictionaries` over USB or FTP. Sources: dictionaries made for
KOReader and GoldenDict work, e.g. Wiktionary exports or GCIDE (Webster's
1913). HTML and XDXF definitions are shown as plain text.

## Lookup rules

Case-insensitive; quotes and punctuation around the word are removed; if a
word is not found, English endings are tried (`-s`, `-es`, `-ies`, `-ed`,
`-ing`, `-ly`, `-er`, `-est`, `'s`). The index of a dictionary is loaded the
first time it is used and stays in memory (WordNet: 3 MB).
