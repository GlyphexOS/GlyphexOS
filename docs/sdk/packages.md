# Packages (.gxa)

A package is a **ZIP archive** with the extension `.gxa` (GlyphexOS
archive). EPUB books and Android APKs use the same container format.

```
myapp.gxa
├── manifest.ini        required: who the package is
├── main.lua            required: the entry point (name set by 'entry')
├── icon.png            recommended: shown in launchers (any size; 192x192 is good)
├── *.lua               more modules: require("name") loads name.lua, require("a.b") loads a/b.lua
└── anything else       images, data; read with gx.package.read("file") or gx.image.load("pkg:file")
```

Files are read straight from the archive: nothing is unpacked. Compression
is optional (stored and deflate are supported).

## manifest.ini

```ini
[package]
id = com.example.myapp          ; required, reverse-DNS, unique, letters/digits/. _ -
name = My App                   ; required, shown to the user
type = app                      ; app (~/Apps), home (~/Homes) or reader (~/Readers)
version = 1.2.0
api = 1                         ; lowest GlyphexOS API level it needs
entry = main.lua                ; default main.lua
icon = icon.png                 ; default icon.png
author = Your Name
description = One sentence shown in launchers and the boot menu.
permissions = files, books      ; informational in API level 1
formats = epub, pdf             ; reading managers only: the formats they open (reading-managers.md)
topbar = yes                    ; apps: the system top bar above the app (default yes; no = whole screen)
category = Games                ; App Store: Reading, Internet, Writing, Drawing, Pictures, Games, Tools
min_system = 0.9.0              ; App Store: the oldest GlyphexOS it runs on
background = auto               ; (API 4) start without a screen with every session (see below)
```

**Changelog.** Put a `CHANGELOG.md` next to the manifest, the newest version first:

```markdown
## 1.2.0 (2026-01-31)

- Tides for the whole week on one screen.

## 1.1.0

- …
```

`tools/mkappsrepo.py` reads it: the App Store shows the newest entry with an update and all of
them under *All versions*. The newest entry must be the `version` of the manifest. The file itself is
not packed. (`changes = …` in the manifest still works for a single line.)

**Starting in the background (API level 4).** An app with
`background = auto` (a reading tracker that syncs while you read) is started
with every session without a screen, with the argument `"background"`; it
has timers, the network and events, and is brought to the front like any
background app when the user opens it. The user can switch this off per app
(setting `apps.background.<id>`). At most eight apps run in the background (four before API 8).

**Where packages live.** Built-in packages (Atrium, Lectern, Files, App
Store, Setup) are in `/usr/share/glyphex/packages` and are updated with
GlyphexOS (docs/updates.md). Everything else is installed by the user into
`~/Apps`, `~/Homes` or `~/Readers`, usually from the App Store
(docs/sdk/app-repositories.md). A copy in the user's folders with a higher
`version` than the built-in one is used instead of it.

**The top bar.** Apps (`type = app` and `files`) get the system top bar
above their screen, the same one the home manager shows: **Back** (closes
the app), the app's name, clock, notifications, Wi-Fi, front light and
battery. The app draws below it: `y = 0` is the first line under the bar
and `ui.H` / `gx.screen.height()` is the height that is left (1344), so
layouts need no changes. `topbar = no` gives the app the whole screen; it
must then offer its own way out (`gx.exit()`). See ui-toolkit.md.

`key = value` lines. `#` and `;` start comments. `[sections]` are ignored.
The device and `tools/gxpack.py` parse the manifest the same way.

A package is shown as **unusable** (greyed out, with the reason) when the
archive is damaged, the manifest has no valid id, the API level is too new,
the entry file is missing, it is a home manager in `Apps` or the other way
round, or another package already uses the same id.

### Permissions (declared)

API level 1 does not enforce permissions: every package can use the whole
API. Declare what you use anyway (`files`, `books`, `packages`, `settings`,
`power`, `light`, `system`). Launchers may show it, and later API levels may
ask the user.

## Icons

PNG (also JPEG, BMP, GIF, PGM). Colour images are converted to gray.
Transparency is respected. Monochrome icons (black on transparent) look
best on E Ink and can be tinted by the launcher. `tools/mkicons.py` shows
how the bundled icons are drawn.

## Building

```bash
tools/gxpack.py path/to/myapp build/packages/myapp.gxa
```

`gxpack` checks the manifest like the device does, syntax-checks every
`.lua` file with `luac` (if installed), and writes the archive with the
manifest first. `make packages` builds all bundled packages, and `make image`
puts them on the card image.

## Running

- **On a PC**: `build/sim/gxsim` (see simulator.md).
- **On the device**: copy the `.gxa` to `~/Apps` or `~/Homes`. Apps appear
  in the launcher; home managers appear in the boot menu.
- From code: `gx.packages.launch("com.example.myapp", "optional argument")`.
  The argument arrives as `...` in the main chunk and as `gx.package.arg`.

## Versioning and updates

Replace the file to update. Data in `~/.local/share/<id>` survives updates
and removal (delete it by hand to reset a package).
