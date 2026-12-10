# Reading managers

A **reading manager** is the package that shows a book, comic or document
to the user: it lays out pages, turns them, remembers where the reader
stopped, and offers fonts, a table of contents, bookmarks and so on. It is
to reading what a [home manager](home-managers.md) is to the home screen:
the system ships one (**Lectern**, see [lectern.md](lectern.md)), and
anyone can write another and install it next to it.

```
 home manager (Atrium)                     the system                       reading manager (Lectern)
 ─────────────────────                     ──────────                       ─────────────────────────
 library: gx.books.list(),           ┌─► which manager opens this file? ─►  gx.reader.book()
          gx.books.series()          │   (per book / per format /           gx.doc.open(path)  ◄── document engines
 tap a book: gx.books.open(path) ────┘    default / any that can)           ... the user reads ...
                                         starts it on top, with the path    gx.reader.save{ position, progress }
 resume event: redraw, progress  ◄──────  process ends ◄──────────────────  gx.exit()  or  gx.reader.open(next)
 changed (gx.books.list again)            reading time is counted
```

Three parts work together:

| Part | What it does | Code |
|---|---|---|
| **Document engines** | open every supported format; give reflowable books as XHTML chapters and paged documents as rendered pages | `userspace/doc/` → Lua `gx.doc` |
| **The reading service** | decides which reading manager opens a file; stores every book's reading state; knows series | `userspace/system/reading.c`, `books.c` → Lua `gx.books`, `gx.reader` |
| **Reading managers** | the user interface: layout, gestures, menus | packages of type `reader` in `~/Readers` |

Because the engines do the file-format work, a reading manager is mostly
user interface. A minimal one is about 60 lines (see the example at the end).

---

## 1. Formats

| Format id | Files | Engine kind | Notes |
|---|---|---|---|
| `epub` | `.epub` | reflow | EPUB 2 and 3: OPF metadata (incl. calibre and EPUB 3 series), NAV / NCX table of contents, cover |
| `kepub` | `.kepub.epub` | reflow | Kobo's EPUB with `koboSpan` markup; read like EPUB |
| `mobi` | `.mobi .prc .azw .pdb` | reflow | Mobipocket: PalmDOC and HUFF/CDIC compression, EXTH metadata, cover, `filepos` links, images, TOC from the book's TOC page |
| `azw3` | `.azw3` | reflow | KF8: read in a simplified mode (text and images in reading order, internal links dropped) |
| `fb2` | `.fb2 .fb2.zip` | reflow | FictionBook 2, with sequence (series), cover, notes |
| `txt` | `.txt .text .md` | reflow | UTF-8, UTF-16 or Windows-1252; paragraphs detected |
| `html` | `.html .htm .xhtml` | reflow | a single web page; images next to it are found |
| `rtf` | `.rtf` | reflow | paragraphs, bold, italic, Unicode, title / author |
| `pdf` | `.pdf` | fixed | text (embedded TrueType/OpenType/CFF fonts, stand-ins for the rest), vector graphics, JPEG / Flate / CCITT fax images, outlines, RC4/AES-128 encryption with an empty password |
| `cbz` | `.cbz` | fixed | ZIP of images; natural page order; `ComicInfo.xml` (series, number, manga direction) |
| `cbr` | `.cbr` | fixed | RAR 4/5 with stored (uncompressed) pages |
| `image` | `.jpg .jpeg .png .gif .bmp` | fixed | a single picture |

The format of a file comes from its name; comic archives are checked by
their signature (a ZIP named `.cbr` is read as CBZ and the other way round).
Lua: `gx.doc.format(path)` → `"cbz", "comic"`; `gx.doc.formats()` lists all.

**Kinds of files** (used by the library for its Books / Comics filter):
`epub kepub mobi azw3 fb2` are *books*, `cbz cbr` are *comics*, the rest are
*documents*.

## 2. How the system chooses a reading manager

When anything calls `gx.books.open(path [, reader_id])`, the system picks
the first of these that exists and declares the file's format:

1. **the manager the caller asked for** (`reader_id`): "Open with…";
2. **the manager chosen for this book** (`gx.books.set_reader(path, id)`:
   "always open this book with…");
3. **the manager chosen for the format**: setting `reading.manager.<format>`
   (Settings → Reading managers → *EPUB books*, *PDF documents*, …;
   `auto` = not set);
4. **the default reading manager**: setting `reading.manager`, if it opens
   the format;
5. **any installed manager that opens the format**: Lectern first, then the
   others in name order.

If none can open it, `gx.books.open` returns `nil, "No reading manager
installed can open … files. Install one in /home/reader/Readers."`.

So a user can, for example, keep Lectern for everything but read PDFs with
a dedicated PDF manager, and one particular comic with a third one.
Everything above is visible and changeable in **Settings → Reading
managers**, which every home manager shows automatically (it is part of the
settings registry, see [settings.md](settings.md)).

`gx.books.readers(path)` lists the managers that can open a file, marking
the one that would be used (`default`) and the per-book choice (`chosen`),
for an "Open with…" menu.

## 3. Writing a reading manager

### The manifest

```ini
[package]
id = com.example.pagesonly
name = Pages Only
type = reader                       ; a reading manager
version = 1.0.0
api = 2                             ; gx.reader, gx.doc and TrueType fonts need API level 2
formats = cbz, cbr, pdf, image      ; REQUIRED: format ids of section 1
description = A minimal comic and PDF viewer.
permissions = books
```

Install the `.gxa` in **`/home/reader/Readers`**. It is listed in Settings →
Reading managers and offered for the formats it declares. A manifest
without `formats` makes the package unusable (the reason is shown).

### Life cycle

1. The system starts your package **on top of the caller** (usually the home
   manager, which gets `pause`), with the file's path as the launch argument:
   `gx.package.arg`, the main chunk's `...`, and `gx.reader.book().path`.
2. You read the book. Save the position often (every page turn, debounced),
   because the user may press the power button, pull the battery, or the
   device may power off.
3. When the user is done, `gx.exit()`. The caller gets `resume` and redraws;
   home managers re-read `gx.books.list()` to show the new progress.
4. To continue with another book (the next chapter of a manga, the next
   book of a series) call **`gx.reader.open(path)`**: your process ends and
   the system opens that file at once, with whichever manager it chooses for
   it (usually you again). The caller is not resumed in between.

The process rules of [architecture.md](architecture.md) apply: return to
the event loop often (a page layout that takes longer than 20 s is stopped
as "not responding"; do long work in steps with timers), handle `quit`
(save!), redraw everything on `resume`. Reading managers get a larger
memory limit than apps: **112 MB** of Lua memory. Document engines allocate
outside it.

### `gx.reader` — talking to the system

| Function | Description |
|---|---|
| `gx.reader.book()` | the book you were started with: the library entry (below), or a minimal `{ path, title, format, kind }` for files outside `~/Books` |
| `gx.reader.state()` | what was saved last time: `{ position, progress (0–1), chapter, page, pages, status, last_read }`, or `nil` the first time |
| `gx.reader.save{ position =, progress =, chapter =, page =, pages =, finished = }` | save the reading state (all fields optional). `position` is **your** string: any format that lets you return to the same place. `progress` 0–1 is shown by home managers. `finished = true` marks the book as read |
| `gx.reader.next([dir = 1])` | the next (`-1`: previous) book of the same series, as a library entry, or `nil` |
| `gx.reader.open(path)` | end this process and open `path` (does not return) |

A library entry (`gx.books.list()`, `gx.reader.book()`) has:
`path, title, author, format, kind ("book"|"comic"|"document"), size,
mtime, has_cover, language, folder, year, rtl, manga` and, when it is part
of a series, `series, number ("Chapter 4.5", "Book 2", "Volume 10"), index
(sortable number)`, plus the reading state: `progress (0–1), status
("new"|"reading"|"finished"), last_read, chapter, page, pages, reader,
open_with, reading_seconds`.

**Position strings**: make them independent of font size and screen layout
where possible, so a position survives a font change and still works after
an update of your reading manager. Lectern uses `r1:<chapter>:<word number>`
for reflowable books and `p1:<page>:<scroll>` for pages. Version-prefix
them (`r1:`) so you can change the format later.

**Finished** is set when you pass `finished = true`. Lectern does this when
the reader turns past the last page; the home manager shows a check mark,
and the series' "continue" target moves on.

### `gx.doc` — the document engines

```lua
local doc, err = gx.doc.open(path)        -- nil, "this PDF is protected by a password"
local info = doc:info()
-- info.kind: "reflow" (laid out by you) or "fixed" (pages rendered for you)
```

`doc:info()` → `{ format, kind, title, author, language, publisher, date,
identifier, series, series_index, description, rtl, manga, fixed_layout,
cover, pages, path }`. (The library's title/author may differ: it prefers
a curated file name, see section 5.)

Both kinds:

| Method | Description |
|---|---|
| `doc:toc()` | table of contents: `{ {title, level (0 = top), href (reflow) or page (fixed, 1-based)}, ... }` |
| `doc:cover([max_w, max_h])` | the cover (or first page) as an image |
| `doc:close()` | free it now (otherwise the garbage collector does) |

**Reflowable** documents (`kind == "reflow"`):

| Method | Description |
|---|---|
| `doc:spine()` | reading order: `{ {href, linear, size}, ... }`. `size` (bytes) is good for a progress estimate without reading everything. Skip `linear == false` items in page turning (footnotes, covers that are also shown elsewhere) |
| `doc:read(href)` | the bytes of a chapter, stylesheet or other resource (string), or `nil` |
| `doc:image(href, [max_w, max_h])` | a decoded image (scaled down to fit, never up) |

All reflowable formats come out as **XHTML**: MOBI, FB2, TXT and RTF are
converted by the engine, so your layout engine only needs to handle HTML.
Hrefs are paths inside the book ("OEBPS/ch02.xhtml"); resolve relative links
against the chapter's href. Fragment identifiers (`#note3`) refer to `id`
attributes.

`gx.xml.parse(text)` turns (X)HTML into a tree you can walk:
`{ tag = "#root", [1] = { tag = "html", attr = {…}, [1] = …, [2] = "text" } }`.
Tags and attribute names are lower-case local names (`epub:type` →
`type`). It tolerates HTML: void elements, unclosed `<p>` and `<li>`,
stray close tags; `<script>` is dropped; entities are decoded.
`gx.xml.text(s)` decodes entities in a string.

**Fixed** documents (`kind == "fixed"`):

| Method | Description |
|---|---|
| `doc:pages()` | number of pages |
| `doc:page_size(i)` | width, height of page `i` (1-based) in document units: PDF points (1/72 in), image pixels |
| `doc:render(i, scale)` | page `i` as a gray image, `scale` pixels per unit (so `scale = screen_w / width` fits the width). Comic pages that already have the requested size are returned as decoded |
| `doc:page_text(i)` | the text of a PDF page (for search), or `nil` |

Images have `img:crop(x, y, w, h)`, `img:bounds([threshold])` (the box of
non-white content, for trimming margins), `img:invert()` (night mode),
`img:scale(w, h)`, `img:fit(w, h)`. Draw them with
`gx.screen.image(img, x, y)`.

### Fonts for book text

`gx.font.family(name, px, { bold =, italic =, darken = 0..4 })` gives a
TrueType font of an installed family ("Noto Serif", "Liberation Sans",
any font the user put in `~/Fonts`), synthesising bold/italic when the
family lacks them. `gx.font.families()` lists the families.
`gx.font.load(path_or_bytes, px, opts)` loads one file (or font bytes
embedded in a book, with `opts.data = true`). TrueType fonts work with every
`gx.screen.text*` function and have `font:measure(s)` (exact, fractional
width, for justification), `font:ascent()`, `font:descent()`,
`font:xheight()`, `font:has(char)`. Text is kerned, positioned with
quarter-pixel precision, and characters missing from a font are taken
from Noto Sans. `darken` makes thin strokes heavier on E Ink. At 300 dpi,
1 pt = 4.17 px.

### Your settings: `settings.ini`

The Settings > Reading page belongs to the reading manager the user chose:
it shows that manager's `settings.ini`, in its order, under a card with the
manager's name. A section named after a system key (`[reading.font]`) means
"I follow this system setting" (only `section` may be given); any other name
is your own setting, stored as `pkg.<id>.<name>` and read with
`gx.package.setting(name, default)`:

```ini
[reading.font]
section = Text

[status_left]
section = Status bar
label = Left
type = enum                    ; bool, int (min, max, step, unit), enum, text
options = none=Nothing | clock=Time | battery=Battery icon
default = clock
help = One sentence.
```

A manager without `settings.ini` gets the generic reading settings.
Lectern's file is a complete example (`packages/lectern/settings.ini`).

### Respect the user's reading settings

The **Reading** category of the settings registry holds the user's
preferences. They are global, so the experience stays the same when the
user switches reading managers. Read them with `gx.settings.get`, and react
to the `setting` event when they change (the user can change them from the
home manager while you are paused).

| Key | Meaning |
|---|---|
| `reading.font`, `reading.font_size` (pt), `reading.font_weight` (0–4 darkness), `reading.line_spacing` (100–200 %), `reading.margins` (`narrow`/`normal`/`wide`) | text appearance |
| `reading.justify`, `reading.hyphenation`, `reading.publisher_styles` | layout |
| `reading.tap_zones` (`sides`/`bottom`/`swipe`), `reading.show_progress`, `reading.night_mode` | interaction and chrome |
| `reading.comic_direction` (`auto`/`ltr`/`rtl`), `reading.comic_fit` (`page`/`width`) | comics; `auto` means right to left when the book says it is manga |
| `reading.continue_series` | offer / open the next book or chapter at the end |

Settings you invent for your own manager belong in your package's data
folder, not in the registry.

## 4. Display, input and power

- Turn pages with a **`text`** refresh (16 grays, no flash). The system
  turns every N-th one into a ghost-cleaning flash (`display.full_refresh_every`).
  For full-page images (comics), a **`full`** refresh per page looks best;
  Lectern makes this an option.
- Menus and press feedback: `fast`. A whole new screen: `full`.
- Draw only what changed when you can (the footer, a menu): the system
  refreshes just the changed area.
- Tap zones: left third back, right third forward, middle third menu is
  what users expect from the stock firmware. Swipes left/right turn pages.
  Swap left and right for right-to-left books.
- Prepare the next page after showing the current one (a timer of ~80 ms):
  the panel takes ~450 ms to update anyway, so the next turn is instant.
- `sleep` / `pause` / `quit` events: save your position.

## 5. Series and the library

The library (`gx.books`) knows series, so every reading manager and home
manager agrees on them:

- **A folder is a series** when most of its files have a number in their
  name: `Dune/01 - Dune - Frank Herbert (1965).epub`,
  `Manga/Snow White with the Red Hair/Chapter 04.5.cbz`,
  `Mushoku Tensei/... Volume-10.epub`. The folder name is the series name.
  A folder of unrelated, unnumbered books (`Unorganized/`) is not a series.
- Otherwise a series named in the book's **metadata** (calibre `series`,
  EPUB 3 `belongs-to-collection`, FB2 `sequence`, ComicInfo `Series`) is
  used, if at least two books share it.
- **Numbers** are read from the file name (`01 -`, `0.5 -`, `Chapter 120.2`,
  `Volume-10`, `Vol. 3`, `Book 2`, `#4`, `v03`, `c012`) or the metadata. They
  keep their parts: `1.2 < 1.10 < 2`, so split chapters (`01.1`–`01.7`) and
  extras (`04.5`) sort correctly, and novellas numbered `0.5`, `1.5` fall
  between the books.
- **Titles**: a file named `[NN - ]Title - Author (Year)` was named by the
  user on purpose, so its title and author are used instead of the (often
  messy) metadata. Comics keep their file name ("Chapter 04.5 Extra Cyst").

| Function | Description |
|---|---|
| `gx.books.series([kind])` | `{ {name, kind, count, books = {entries in order}, finished, started, unread, progress, last_read, continue = path, cover = path, author}, ... }` |
| `gx.books.series_of(path)` | the series of a book |
| `gx.books.next(path, [dir])` | next / previous entry in its series |
| `gx.books.mark(path, "new"|"reading"|"finished")`, `gx.books.forget(path)` | change the reading state |

`continue` is the book to open when the user taps a series: the one being
read, or the first unfinished one after the last finished one.

## 5b. Where the state lives

| File | Content |
|---|---|
| `~/.local/share/glyphex/reading.tsv` | every book's reading state (system) |
| `~/.local/share/glyphex/reading-log.tsv` | the reading journal: a line per reading session (start, end, active seconds, pages turned, progress) and per finished book. Active time is the time between your `gx.reader.save` calls (each gap counts up to 5 minutes), split at midnight and paused while the device sleeps, so **call `gx.reader.save` on every page turn** (debounced is fine) for accurate statistics |
| `~/.local/share/glyphex/goals.tsv` | reading goals (Atrium's Reading tab, `reading_stats.lua`) |
| `~/.local/share/glyphex/lookups.tsv` | words looked up in the dictionary while reading (the Dictionary app's "Words from your books") |
| `~/.cache/glyphex/library.tsv`, `covers/` | library metadata and cover thumbnails (safe to delete) |
| `/etc/glyphex.conf` | `reading.*` settings, the chosen managers |
| `~/.local/share/<your id>/` | your bookmarks, per-book preferences, caches |

## 6. A complete example: a 60-line comic and PDF viewer

```lua
-- manifest: id = com.example.pagesonly, type = reader, api = 2, formats = cbz, cbr, pdf, image
local S = gx.screen
local W, H = S.width(), S.height()
local book = gx.reader.book()
local doc, err = gx.doc.open(book.path)
if not doc then
  S.clear(); S.text_wrap(40, 400, err, gx.font.get(32), W - 80, 6); S.refresh("full")
  gx.delay(3000); gx.exit()
end

local n = doc:pages()
local page = 1
local st = gx.reader.state()
if st and st.position:match("^p(%d+)$") then page = tonumber(st.position:match("^p(%d+)$")) end

local function show()
  local w, h = doc:page_size(page)
  local img = doc:render(page, math.min(W / w, H / h))
  S.clear()
  if img then S.image(img, (W - img:width()) // 2, (H - img:height()) // 2) end
  S.refresh("full")
  gx.reader.save{ position = "p" .. page, progress = (page - 1) / math.max(1, n - 1), page = page, pages = n }
end

show()
while true do
  local ev = gx.event.wait()
  if ev.type == "quit" then break end
  if ev.type == "resume" then show() end
  local fwd = (ev.type == "tap" and ev.x > W * 0.6) or (ev.type == "swipe" and ev.dir == "left")
  local back = (ev.type == "tap" and ev.x < W * 0.4) or (ev.type == "swipe" and ev.dir == "right")
  if ev.type == "tap" and not fwd and not back then break end           -- middle: close
  if fwd then
    if page < n then page = page + 1; show()
    else
      gx.reader.save{ position = "p" .. page, progress = 1, finished = true }
      local nxt = gx.reader.next()
      if nxt then gx.reader.open(nxt.path) else break end
    end
  elseif back and page > 1 then page = page - 1; show() end
end
gx.exit()
```

Pack it (`tools/gxpack.py dir out.gxa`), copy it to `~/Readers`, and pick it
in Settings → Reading managers → *Comics (CBZ)*. Test it on a PC first:

```bash
build/sim/gxsim build/sim/sysroot out.gxa script.txt shots "/home/reader/Books/Manga/Some Series/Chapter 01.cbz"
```

(the 5th argument is the launch argument, see [simulator.md](simulator.md)).

## 7. Checklist

- [ ] `type = reader`, `api = 2`, a `formats` list that matches what you really handle
- [ ] save `position` + `progress` on every page turn (debounced) and on `quit`, `pause`, `sleep`
- [ ] restore from `gx.reader.state()`; start at the beginning when `status == "finished"`
- [ ] `finished = true` at the end; offer `gx.reader.next()` (comics: just open it)
- [ ] honour the `reading.*` settings and the `setting` event
- [ ] tap zones and swipes as in section 4, mirrored for right-to-left
- [ ] a way back to the library (`gx.exit()`) that the user can always reach
- [ ] errors shown to the user (`gx.doc.open` returns a readable message), never a blank screen
- [ ] long layouts split into steps (timers) so the process never blocks for 20 s
