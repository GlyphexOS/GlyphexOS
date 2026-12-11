# Files, file managers and "open with"

GlyphexOS treats the file manager like the home manager and the reading
manager: a package the user chooses (**Settings > Files & apps > File
manager**), an app in the App Store, **Files** (`src/files` in GlyphexOS/apps), replaceable by anything
installed. The system service is `userspace/system/handlers.c`; Lua sees it
as `gx.files`.

## Declaring what an app opens

Any package can say which files it opens in its manifest:

```ini
opens = text            ; groups: text, image, or * for anything
opens = json, csv       ; or extensions (lowercase, no dot)
```

`text` covers about 90 extensions (txt, md, json, xml, html, css, js, lua, py,
c, ini, conf, toml, yaml, csv, log, srt, ...), `image` the picture formats the
system decodes (png, jpg, webp, bmp, tga, psd, pnm, qoi, ...). Books, comics
and documents are opened by reading managers (their `formats`), see
[reading-managers.md](reading-managers.md).

A file manager is a package with `type = files` (installed in `~/Apps`, also
listed with the apps).

## How a file is opened

`gx.files.open(path)` picks, in this order:

1. the app the user chose with "Always open with" for this extension
   (`/etc/glyphex/open-with.conf`, `ext = package.id` lines, editable),
2. the app chosen for its group in Settings (`files.open_text`,
   `files.open_image`; the Gallery opens pictures by default),
3. a reading manager, for books, comics and documents (the reading service
   chooses which),
4. the first installed app that opens it.

The app is started with the file's path as its argument (`gx.package.arg`).

## Lua API

| | |
|---|---|
| `gx.files.manager()` | the chosen file manager's package id |
| `gx.files.handlers(path)` | `{ {id, name, default, reader}, ... }`: every app that can open it |
| `gx.files.open(path [, app_id])` | open it (with the default, or with that app) |
| `gx.files.default(ext [, app_id \| false])` | get / set / forget "always open with" |
| `gx.files.group(ext)` | `"text"`, `"image"` or `nil` |
| `gx.files.pick{ title=, types=, multiple=, dir= }` | let the user choose files with the file manager (below) |
| `gx.files.result()` | after picking: `{ path, ... }` or `nil` (cancelled) |
| `gx.files.list(dir)` | `{ {name, dir, size, mtime}, ... }` |
| `gx.files.rename(from, to)`, `gx.files.copy(from, to [, fn(done, total)])` | file operations |
| `gx.files.space()` | `{ total, free }` bytes |

### Picking files (attachments, uploads)

```lua
gx.files.pick{ title = "Send a picture", types = "image", multiple = false }
-- ... the file manager runs; when it returns:
ui.run{ on_resume = function(ev)
  if ev.result == "files:picked" then
    local paths = gx.files.result()      -- nil if the user cancelled
  end
end }
```

`types`: groups or extensions, comma separated (`"image"`, `"text,pdf"`,
`"book"`). A file manager receives the request as its argument
`pick\t<title>\t<types>\t<multiple>\t<dir>`, hands the result back with
`gx.files.picked({paths})` (or `nil`) and ends with `gx.exit("files:picked")`.

## The bundled apps

- **Files**: folders and files with icons, sizes and dates; Places (Home,
  Books, Downloads, Pictures, Notes, the whole card); hold an item for Open,
  Open with, Rename, Copy, Move, Delete, Details; Select for several at once;
  Paste into the folder you are in; new folder, sorting, hidden files.
- **Text Editor** (`opens = text`): any text file page by page with line
  numbers; tap a line to edit that part (up to 40 lines) with the on-screen
  keyboard, so large files stay fast; find, go to line, wrap, monospace font,
  JSON formatting, keeps LF/CRLF and the final newline.
- **Gallery** (`opens = image`): albums by folder, a thumbnail grid (cached in
  `~/.cache`), a viewer with zoom (2×, 4×, swipe to move), rotation and
  delete. Animated GIFs are left out on purpose.
