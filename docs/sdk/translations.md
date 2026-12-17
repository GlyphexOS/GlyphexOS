# Translations

GlyphexOS speaks the language chosen under *Settings › Language & time*. Texts are written
in English in the code; translations are gettext files (`.po`), which any translation
editor opens and which are readable without one.

| What | Where |
|---|---|
| the system, its toolkit and the built-in packages | `rootfs/usr/share/glyphex/locale/<language>.po` |
| an app | `locale/<language>.po` in the package |
| your own corrections on the reader | `~/.config/glyphex/locale/<language>.po` (read last, wins) |

Languages: `en ar cs de el es fa fr he hi id it ja ko nl pl pt ru sv th tr uk vi zh`.
A text without a translation appears in English.

## Correcting a translation

Open the `.po` file, search for the wrong text, change the `msgstr`:

```
msgid "Remove %s?"
msgstr "%s entfernen?"
```

Keep the `%s` and `%d`: names and numbers go there. If your language needs them in another
order, number them: `"%2$s von %1$s"`. Texts that depend on a number have one line per
plural form of the language (`msgstr[0]`, `msgstr[1]`, …).

Short texts and everything since 0.13.1 were written by hand, text by text, with the screen in
mind. Many longer explanations are older machine translations. Neither was done by people who
grew up with the language. If you did, an hour of reading through it is worth a lot. Send a pull
request, or put the file on your reader first to see how it looks.

## In an app

```lua
tr("Save")                                          -- a fixed text
trf("Remove %s?", name)                             -- with something in it, like string.format
trn("%d page", "%d pages", n)                       -- depends on a number, which is the first value
trn("%d page of %s", "%d pages of %s", n, title)
```

- Write whole sentences. `trf("%d of %d found", a, b)`, never `a .. tr(" of ") .. b`: other
  languages put the parts elsewhere.
- `tr` needs the text itself, not a variable, or the tool cannot find it. For texts in
  a table write `tr()` around each one where it stands. Names that come from C or from data
  can be listed in `locale/extra.txt`, one per line.
- Do not translate what is stored or compared: ids, keys, file names.
- Leave room. German and Finnish are long; `ui.Button`, `S.text_ellipsis` and lists shorten
  by themselves.

Apps that use these functions need `api = 8` and `min_system = 0.13.0`.

In C: `T("text")` where it is shown, `N_("text")` in tables.

## The rule for this project

A text that is added or changed in the system, a built-in package or an app of GlyphexOS/apps is
translated **in the same change, by hand, into every language**. Not with a translation
service: short texts need to know where they stand ("Open" a book, or an "Open" network?). Look at
how the words around it were translated and use the same ones. Contributors are not held to this:
send the English text, we add the rest before it is released.

## The tool

```bash
tools/i18n.py template ../GlyphexOS-apps/src/notes     # collect the texts into locale/template.pot
tools/i18n.py update   ../GlyphexOS-apps/src/notes     # bring every .po in step with the code
tools/i18n.py todo de  ../GlyphexOS-apps/src/notes     # what has no German yet
tools/i18n.py fill de german.tsv ../GlyphexOS-apps/src/notes   # add "English<TAB>German" lines
tools/i18n.py stats
tools/i18n.py missing [DIR ...]                        # fails if any language lacks a text (tools/publish.sh asks it)
tools/i18n.py mark main.lua                            # wrap the texts of an old app (read the diff!)
```

Without a folder the commands work on the system itself.

## Right to left

In Arabic, Hebrew and Persian the whole screen is mirrored: the Back arrow is on the right
and points right, lists start on the right, sliders fill from the right. This
happens below the Lua code, so an app needs no changes: `x = 0` is simply the other edge.

What must not be mirrored says so: boards, keyboards, pictures with a left and a right.

```lua
local Board = ui.class(ui.View)
Board.no_mirror = true
```

`gx.i18n.mirrored` tells whether the screen is mirrored. A package is only mirrored when it has a
translation for the language. `gx.i18n.is_rtl(text)` looks at a single text.

## Dates, numbers, the week

`require("dates")` writes dates the way the language does. `dates.first_day()` is the day the
week starts with.

```lua
local dates = require("dates")
dates.text(gx.time.localtime(), "long")     -- "Thursday, 17 December 2026", "Donnerstag, 17. Dezember 2026"
```

## A new language

1. Add it to the table in `userspace/system/i18n.c` (code, its own name, plural rule, right to left).
2. If its script is new, add a Noto font in `third_party/fonts` and to the fallback list in
   `userspace/lib/ttf.c`.
3. Create `<code>.po` with `tools/i18n.py update` and fill it.
4. A keyboard layout goes into `rootfs/usr/lib/glyphex/lua/ui_layouts.lua`.
