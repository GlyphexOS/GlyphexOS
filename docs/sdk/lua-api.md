# The `gx` API (Lua)

Every package runs Lua 5.4 with the standard library (`string`, `table`,
`math`, `utf8`, `io`, `os` without `exit`/`execute`, `coroutine`, `debug`)
plus the global table **`gx`**. Implementation:
`userspace/runtime/lapi.c` and `lapi_gfx.c`.

Conventions:
- Coordinates are portrait pixels: x 0…1071, y 0…1447 (`gx.screen.width()`
  and `height()`). The panel has 300 dpi, so 10 px ≈ 0.85 mm.
- Gray levels are 0 (black) … 255 (white). The panel shows 16 levels.
  Constants: `gx.BLACK` (0), `gx.DARK` (0x55), `gx.GRAY` (0x99),
  `gx.LIGHT` (0xDD), `gx.WHITE` (255).
- Functions that can fail return `nil, "message"` (or `false`, `"message"`).
- Strings are UTF-8. The UI fonts cover Latin-1 plus typographic
  punctuation (‘ ’ “ ” – — … • € ← ↑ → ↓ ‹ ›).

---

## gx (base)

| Function | Description |
|---|---|
| `gx.version` | system version string, e.g. `"0.2.0"` |
| `gx.api` | API level (number), `9` (1: first release; 2: reading managers, `gx.doc`, `gx.reader`, TrueType fonts, time zones; 3 (0.8): `ui.set_fullscreen`, update notices; 4 (0.9): `gx.alarm`, `gx.users`, `gx.net.request`, `gx.time.zones`, `background = auto`; 5 (0.10): `gx.clipboard`; 6 (0.11): users' pictures, `gx.users.choose`/`lock_now`, `gx.system.screen`, `img:cover`/`fade`, `gx.screen.image_round`, the emoji and picture pickers, the configurable top bar; every app also gets the `wake` event when the reader wakes, background apps included; 7 (0.12): `gx.gray`; 8 (0.13): translations (`tr`, `trf`, `trn`, `gx.i18n`), text shaping and right-to-left, `gx.vpn`, headers in `gx.net.get` and of answers, the modules `http`, `flow`, `dates`, `game`; 9 (0.14): `gx.power.usage`, `gx.system.processes`/`stop`/`set_background`, `gx.vpn.users`, tasks with their app in `gx.system.load`, header actions drawn by the app (`draw`)) |
| `gx.log(msg)` / `gx.warn(msg)` | write to the system log (`/var/log/latest.log`) with your package id as tag. `print()` also logs |
| `gx.exit([result])` | end this process normally. The process below gets a `resume` event with `result` (string, ≤ 47 bytes) |
| `gx.delay(ms)` | sleep without handling events (≤ 10 s; prefer timers) |
| `gx.uptime()` | milliseconds since boot |

## gx.event

| Function | Description |
|---|---|
| `gx.event.wait([timeout_ms])` | next event table, or `nil` after the timeout. Without a timeout it waits forever (timers still fire) |
| `gx.event.flush()` | drop queued events (except `quit`); returns how many |
| `gx.event.wait(timeout, true)` (0.10) | the same, but when the finger moves faster than the program draws only the newest `move` is returned (the `ui` toolkit asks for this while a view with `merge_moves = true` is dragged, e.g. `ui.Slider`); pen strokes leave it off and get every point |

Event types and fields: see [architecture.md](architecture.md#events).
Always handle `quit` (return or `gx.exit()`) and `resume` (redraw the whole
screen). The `ui` toolkit does both for you.

```lua
while true do
  local ev = gx.event.wait()
  if ev.type == "quit" then break end
  if ev.type == "tap" then print("tap at", ev.x, ev.y) end
end
```

## gx.wifi

| Function | Description |
|---|---|
| `status()` | `{ hardware, enabled, state, connected, ssid, signal (0–100), rssi, channel, mac, ip, netmask, gateway, dns, error, connected_s, rx_bytes, tx_bytes, ftp, ftp_clients, step, scanning, retry_in, user_connect }`; `state`: `unavailable`, `off`, `starting`, `disconnected`, `scanning`, `connecting`, `connected`, `failed`. `step`: what connecting is doing now ("Checking the password", ...); `scanning`: a scan is queued or running (also while connected); `retry_in`: seconds until saved networks are tried again; `user_connect`: the last attempt was started by the user |
| `set_enabled(on)` | switch the radio (setting `wifi.enabled`; the FTP server follows `ftp.mode`) |
| `scan()` | look for networks; a `wifi` event with `what = "scan"` follows |
| `networks()` | last scan, strongest first: `{ {ssid, bssid, rssi, signal, channel, security, secure, saved, connected}, ... }` |
| `connect(ssid, [password], [save=true])` | blocks until connected or failed (up to 45 s): `true` or `nil, err` |
| `join(ssid, [password], [save=true])` | starts connecting and returns at once; follow `wifi` events and `status()` (`step`, then `connected` or `failed` with `error`) |
| `disconnect()`, `forget(ssid)`, `saved()` | |

Event `wifi` (`ev.what`: `"state"` or `"scan"`).

## gx.usb

`status()` → `{ state = "none"|"power"|"computer"|"shared", cable, computer, shared }`;
`share()`, `decline()`. Event `usb` (`ev.what`: `plugged`, `ask`, `shared`,
`unplugged`). The system itself shows the "Computer detected" dialog.

## gx.dict — dictionaries (StarDict)

| Function | Description |
|---|---|
| `list()` | `{ {id, name, words, path, user, description}, ... }` |
| `lookup(word, [dict_id])` | `{ {dict, dict_id, word, form_of, text}, ... }` (`form_of`: the inflected word asked for) |
| `prefix(prefix, [n=20], [dict_id])` | headwords starting with prefix |
| `browse(from, [n=20], [dict_id])` | headwords from `from` on, alphabetically (A–Z browsing) |
| `word(seed, [dict_id])` | a headword chosen by a number (the day number: a word of the day) |
| `rescan()` | after copying dictionaries |

See [../dictionaries.md](../dictionaries.md).

## gx.timer

| Function | Description |
|---|---|
| `gx.timer.start(ms, [repeat])` | start a timer, returns its id. A `timer` event with that `id` arrives after `ms` (and every `ms` if `repeat`) |
| `gx.timer.stop(id)` | cancel it |

At most 16 timers per process. The `ui` toolkit wraps these as
`ui.after(ms, fn)` and `ui.every(ms, fn)`.

## gx.screen — drawing

Drawing goes into the framebuffer. Nothing appears until you call
`refresh`. Calls from a process that is not in front are ignored and return
`false`.

| Function | Description |
|---|---|
| `width()`, `height()` | 1072, 1448 |
| `clear([gray=255])` | fill the screen |
| `fill(x, y, w, h, [gray=0])` | filled rectangle |
| `invert(x, y, w, h)` | invert a rectangle (white becomes black): dark mode for menus drawn black on white |
| `set_invert(on) -> previous` | while on, every colour given to the drawing calls is mapped to 255 - gray (tinted icons too, pictures are not): draw a black-on-white menu in dark mode. Returns the previous state |
| `rect(x, y, w, h, [thickness=1], [gray=0])` | rectangle outline |
| `rrect(x, y, w, h, radius, [gray=0])` | filled rounded rectangle |
| `rrect_outline(x, y, w, h, radius, [thickness=1], [gray=0])` | rounded outline |
| `line(x0, y0, x1, y1, [thickness=1], [gray=0])` | line |
| `circle(cx, cy, r, [gray=0], [thickness])` | filled circle, or an outline if `thickness` is given |
| `triangle(x0, y0, x1, y1, x2, y2, [gray=0])` | filled triangle |
| `text(x, y, str, font, [gray=0])` | draw text, top-left at (x, y). Returns the width. Anti-aliased over what is there (no background) |
| `text_ellipsis(x, y, str, font, max_w, [gray])` | like `text`, shortened with "…" to fit |
| `text_wrap(x, y, str, font, max_w, [max_lines], [line_gap=0], [gray])` | word-wrapped; the last line gets "…" if text remains. Returns lines used |
| `image(img, x, y, [tint])` | draw an image (alpha-blended). With `tint`, every opaque dark pixel becomes that gray (monochrome icons) |
| `peek(x, y)` | gray value of a pixel |
| `capture(x, y, w, h)` | an image of what is on screen there |
| `save(path, x, y, w, h)` | write that part of the screen as an 8-bit gray PNG; returns the size |
| `refresh(kind)` | show what was drawn: `"fast"`, `"typing"`, `"text"`, `"clean"` or `"full"` (below). Returns at once |
| `refresh_sync(kind)` | same, but waits until the panel has finished |
| `foreground()` | true if this process may draw |
| `set_viewport(top, [draw_only]) -> previous top` | draw (and get touches) below the first `top` lines of the screen: `(0, 0)` becomes `(0, top)`, `height()` shrinks, nothing above is touched, touches above arrive with `y < 0`. `0` = whole screen. `draw_only` changes only the drawing. The UI toolkit uses it for the app top bar; only this process (and its native libraries) is affected |
| `viewport() -> x, y, w, h` | the current drawing area in screen coordinates |

### Choosing a refresh

| kind | use for | how it looks |
|---|---|---|
| `"fast"` | pen strokes, pressed buttons, anything **pure black and white** | ~120–260 ms, no flash. Gray content is upgraded to `text` automatically |
| `"typing"` | keys and typed text (on-screen keyboard) | ~260 ms (DU4, 4 grays); redraw with `"text"` when typing pauses |
| `"text"` | normal updates: new text, a changed row, a page of a list | ~450 ms, no flash, 16 grays |
| `"clean"` | clean the ghosting of one area (a keyboard after much typing) | flashes the changed area only (GC16) |
| `"full"` | a completely new screen | flashes once, cleans ghosting |

You do not need to schedule ghost cleaning: after about six page turns'
worth of `text` updates, the system turns the next one into a cleaning
refresh (`display.full_refresh_every`). Only the changed area is updated.
Repeated requests while the panel is busy are merged.

## gx.font

Two kinds of fonts work everywhere a font is expected:

- the built-in **UI font** (Noto Sans, pre-rendered, fast): `gx.font.get(size, [bold])`;
- **TrueType / OpenType fonts** from `/usr/share/fonts` and the user's `~/Fonts`
  (any size, kerned, quarter-pixel positioned, missing characters from Noto Sans).

| Function | Description |
|---|---|
| `gx.font.get(size, [bold], [family="sans"], [italic])` | the UI font (sizes 20, 24, 28, 32, 40, 48, 64 px; others give the nearest), or an installed family by name |
| `gx.font.family(name, px, [{bold, italic, darken}])` | an installed family ("Noto Serif", "Liberation Sans", ...); missing bold/italic styles are synthesised. `darken` 0–4 makes strokes heavier. `nil, err` if unknown |
| `gx.font.load(path_or_bytes, px, [{bold, italic, darken, data}])` | one font file, or font bytes (`data = true`), e.g. embedded in a book |
| `gx.font.families([rescan])` | `{ {name, bold, italic, bold_italic, user}, ... }` |
| `font:width(str)` | width in px (integer) |
| `font:measure(str)` | exact width (fractional), for justification |
| `font:height()` | line height (ascent + descent) |
| `font:ascent()`, `font:descent()`, `font:xheight()`, `font:size()`, `font:bold()` | metrics |
| `font:is_ttf()`, `font:has(char)` | TrueType font? does it have this character (without fallback)? |
| `font:fit(str, max_w)` | number of bytes of `str` that fit |
| `font:lines(str, max_w, [max_lines])` | lines `text_wrap` would use |

`gx.screen.text(x, y, ...)` accepts a fractional `x` with TrueType fonts.
Readable sizes at 300 dpi: 24 for small print, 28–32 for UI text, 37 (9 pt)
for book text, 40+ for titles. 1 pt = 4.17 px.

## gx.gray (API 7)

Colour pictures, and the pictures in books, to grey files: `gx.gray.convert(src, dst, [opts])`, `gx.gray.info(path)`,
`gx.gray.book(src, dst, [opts])`, `gx.gray.is_book(path)`. See [grayscale.md](grayscale.md).

## gx.image

| Function | Description |
|---|---|
| `gx.image.load(path)` | decode PNG/JPEG/BMP/GIF/PGM from a file, or `"pkg:name"` from your package. Returns `img` or `nil, err` |
| `gx.image.decode(data)` | decode from a string |
| `gx.image.icon(package_id, [size=96])` | a package's icon scaled to fit size × size |
| `gx.image.cover(book_path, w, h)` | a book's cover scaled to fit (cached on disk) |
| `img:width()`, `img:height()` | size |
| `img:scale(w, h)` | new image, exactly w × h (area-averaged) |
| `img:fit(w, h)` | new image fitting inside w × h, aspect kept |
| `img:crop(x, y, w, h)` | new image, a part of this one |
| `img:bounds([threshold=230])` | x, y, w, h of the content darker than `threshold` (e.g. to trim page margins), `nil` if blank |
| `img:invert()` | invert in place (dark mode) |
| `img:save(path)` | write as PNG (relative paths: your data folder) |
| `img:cover(w, h)` (API 6) | new image exactly w × h, scaled to fill (the middle kept), transparency on white — wallpapers |
| `img:fade([strength=70])` (API 6) | lighten in place towards white, 0–100 % (a picture behind text) |
| `gx.screen.image_round(img, x, y, size, [ring])` (API 6) | draw `img` (size × size, e.g. `img:cover(size, size)`) as a disc, with a black ring of `ring` px — users' pictures |

Images are freed by the garbage collector.

## gx.power

| Function | Description |
|---|---|
| `gx.power.battery()` | `{ percent, voltage_mv, current_ma, power_mw, charging, usb, full, minutes_left, state }`, or `nil` if the fuel gauge is unreadable. `current_ma`/`power_mw` are negative while discharging. `minutes_left` is -1 when unknown or charging (smoothed estimate) |
| `gx.power.battery_stats()` | what the system learned: `{ ready, minutes_left, learn_progress, health, health_progress, capacity_mah, design_mah, cycles, drain_pct_per_hour, standby_days, charge_minutes, awake_mw, asleep_mw }` (fields missing until known; `health` appears only when fully calculated) |
| `gx.power.usage()` (API 9) | battery usage since the last charge (kernel/core/energy.c, docs/power.md "Battery usage"): `{ since, since_percent, on_battery_s, asleep_s, total_mwh, parts = { screen, light, wifi, cpu, touch, led, sleep, base } (mWh), who = { {id, name, system, mwh, cpu_mwh, screen_mwh, net_mwh, cpu_s, front_s, conns}, ... } (biggest first; ids of system parts start with "sys."), hours = { {hour, mwh, parts}, ... } (the last 24, oldest first) }` |
| `gx.power.usage_reset()` (API 9) | built-in packages and apps with `system` in `permissions`: start counting again |
| `gx.power.sleep()` | go to sleep now |
| `gx.power.poweroff()` | shut down (asks nothing: confirm first) |
| `gx.power.restart()` | restart |

Listen for `battery` events instead of polling.

## gx.light — front light (ComfortLight PRO)

| Function | Description |
|---|---|
| `gx.light.get()` | `{ on = bool, brightness = 1…100, warmth = 0…100 }` |
| `gx.light.set{ on =, brightness =, warmth = }` | change and save (any subset of fields) |
| `gx.light.preview(brightness, [warmth])` | set the LEDs without saving (while a slider is dragged) |

Brightness and warmth go through the factory calibration of the
ComfortLight PRO, exactly like the stock firmware (drivers/frontlight): each
percentage has the same perceived brightness at every colour, and 1 % is very
dim for reading in the dark. Warmth 0 % is cool white, 100 % is warm amber. These are the
settings `light.on`, `light.brightness` and `light.warmth`.

## gx.settings — the system settings registry

| Function | Description |
|---|---|
| `gx.settings.categories()` | `{ {id, label, icon, description}, ... }` in display order |
| `gx.settings.list([category])` | setting descriptions (below), all or one category |
| `gx.settings.describe(key)` | one description |
| `gx.settings.get(key)` | current value: boolean (bool), number (int), string (enum, info) |
| `gx.settings.set(key, value)` | validate, save, apply; `true` or `nil, err`. Everyone gets a `setting` event |
| `gx.settings.action(key)` | run an action setting (restart, touch calibration, …) |

A description: `{ key, category, label, help, type = "bool"|"int"|"enum"|"action"|"info", value, default, min, max, step, unit, options = {{value, label}, ...}, value_label, restart, advanced, future }`.
See [settings.md](settings.md) for every key and how to render them.

## gx.packages

| Function | Description |
|---|---|
| `gx.packages.list([type])` | installed packages (`"app"`, `"home"` or all): `{ id, name, type, version, author, description, path, permissions, api, size, valid, error }` |
| `gx.packages.get(id)` | one of them |
| `gx.packages.launch(id, [arg])` | start it on top of the caller. `true` or `nil, err`. The caller gets `pause`, and later `resume` |
| `gx.packages.rescan()` | re-read `~/Apps` and `~/Homes`; returns the count and sends `packages` to everyone |

## gx.package — your own package

| Field / function | Description |
|---|---|
| `id`, `name`, `type`, `version`, `author`, `description`, `path`, `permissions`, `api`, `size` | from the manifest |
| `topbar` | true if the system top bar is shown above this package (manifest `topbar`, apps by default) |
| `data_dir`, `config_dir`, `cache_dir` | your folders (see filesystem.md) |
| `arg` | the launch argument (also passed to the main chunk as `...`) |
| `gx.package.read(name)` | a file from your archive as a string |
| `gx.package.files()` | names of all files in your archive |
| `gx.package.setting(name, [default])` | one of your own settings (declared in `settings.ini`) |
| `gx.package.set_setting(name, value)` | change it (validated, saved, `setting` event `pkg.<id>.<name>`) |

## Native libraries

A package can ship compiled C code as `lib/<name>.so`; `require("<name>")`
loads it. See [native.md](native.md). The Browser's web engine is one:
`require("web")` (GlyphexOS/apps, docs/web.md).

## gx.books — the library

Every book, comic and document under `~/Books`, with series and reading
state. See [reading-managers.md](reading-managers.md) for the full story.

| Function | Description |
|---|---|
| `gx.books.list([kind])` | entries sorted by title (`kind`: `"book"`, `"comic"`, `"document"`). Scans `~/Books` the first time |
| `gx.books.get(path)` | one entry |
| `gx.books.scan()` | rescan; returns the count. Metadata is cached in `~/.cache/glyphex/library.tsv` |
| `gx.books.series([kind])` | series with their books in reading order, read counts and the book to `continue` with |
| `gx.books.series_of(path)`, `gx.books.next(path, [dir])` | a book's series; the next / previous book in it |
| `gx.books.open(path, [reader_id])` | open with the right reading manager (it starts on top of you: you get `pause`, later `resume`). `true` or `nil, err` |
| `gx.books.readers(path)` | reading managers that can open it: `{ {id, name, version, default, chosen}, ... }` |
| `gx.books.set_reader(path, [id])` | always open this book with `id` (`nil`: automatic) |
| `gx.books.mark(path, "new"|"reading"|"finished")`, `gx.books.forget(path)` | change / clear the reading state |
| `gx.books.formats()` | every format: `{ {id, label, kind, reader}, ... }` (`reader`: who would open it) |
| `gx.books.journal([since])` | the reading journal, oldest first: `{ {kind = "session", start, finish, seconds, pages, from, to, path}, {kind = "finished", start, path}, ... }` (`seconds`: active reading time; `from`/`to`: progress 0–10000). Library `reading_stats.lua` turns it into calendars, streaks, speeds and goals |

An entry: `path, title, author, format, kind, size, mtime, has_cover,
language, folder, year, rtl, manga`; in a series also `series, number
("Chapter 4.5"), index`; reading state `progress (0–1), status, last_read,
chapter, page, pages, reader, open_with, reading_seconds`.

Covers: `gx.image.cover(path, w, h)` (EPUB/MOBI/FB2 covers, the first page
of comics and PDFs; cached).

`gx.books.changed()` tells the home manager that files were added to
`~/Books` (a `library` event with `what = "files"`); it rescans when it is
on screen. Apps that save books (the Browser) call it instead of scanning
themselves.

## gx.reader — for reading managers

Available to every package, meaningful in packages of type `reader`
(started by `gx.books.open` with a book). See
[reading-managers.md](reading-managers.md#gxreader--talking-to-the-system).

| Function | Description |
|---|---|
| `gx.reader.book()` | the book this process was opened with (a library entry) |
| `gx.reader.state()` | the saved state: `{ position, progress, chapter, page, pages, status, last_read }` or `nil` |
| `gx.reader.save{ position, progress, chapter, page, pages, finished }` | save the reading state |
| `gx.reader.next([dir])` | next / previous book of the series |
| `gx.reader.open(path)` | end this process and open another book (does not return) |

## gx.doc — document engines

| Function | Description |
|---|---|
| `gx.doc.open(path)` | a document, or `nil, err` ("this book is protected by DRM", ...) |
| `gx.doc.format(path)` | format id and kind: `"epub", "book"` |
| `gx.doc.formats()` | `{ {id, label, kind}, ... }` |
| `gx.doc.natcmp(a, b)` | natural comparison (`"Chapter 9" < "Chapter 10"`) |
| `doc:info()` | metadata and `kind` (`"reflow"` / `"fixed"`) |
| `doc:toc()`, `doc:cover([w, h])`, `doc:close()` | both kinds |
| `doc:spine()`, `doc:read(href)`, `doc:image(href, [w, h])` | reflowable documents (XHTML chapters and resources) |
| `doc:pages()`, `doc:page_size(i)`, `doc:render(i, scale)`, `doc:page_text(i)` | paged documents (PDF, comics) |

## gx.xml

| Function | Description |
|---|---|
| `gx.xml.parse(text, [xml])` | (X)HTML / XML → `{ tag = "#root", [i] = child }`, elements `{ tag, attr = {...}, [i] = child or text }` (lower-case local names; tolerant of HTML). With `xml = true`, and for feeds (`rss`, `feed`, `rdf`, `opml`), HTML's rules such as empty `<link>` elements do not apply (API 8) |
| `gx.xml.text(s)` | decode character entities |

## gx.system

| Function | Description |
|---|---|
| `gx.system.info()` | `{ name, version, codename, build, api, device, uptime_ms, memory_free, memory_total, storage_free, storage_total, screen_width, screen_height, dpi, memory_used, memory_limit }` (the last two: this process) |
| `gx.system.hardware()` | the bring-up results: `{ {name, state = "OK"|"WARN"|"FAIL"|"SKIP", detail}, ... }` |
| `gx.system.home()` / `set_home(id)` | the default home manager (setting `system.home`) |
| `gx.system.boot_menu()` | stop all packages and show the boot menu |
| `gx.system.load()` | `{ cpu (% since the previous call), irq_per_s, tasks = { {name, cpu, stack_free, priority, cpu_s, state, app}, ... } }`; `app`: the package a task works for (API 9), `state`: `running`, `ready`, `blocked`, `suspended` |
| `gx.system.processes()` (API 9) | what runs: `{ {id, name, where = "front"|"behind"|"background", home, system, autostart, memory, memory_peak, running_s, cpu_ms, events}, ... }` |
| `gx.system.stop(id)` (API 9) | built-in packages and apps with `system` in `permissions`: stop a running package (never the home manager) |
| `gx.system.set_background(id, on)` (API 9) | the same: an app with `background = auto` starts with the reader (on) or only when opened; applied at once |
| `gx.system.screen(which)` (API 6) | the user's own `"sleep"`, `"off"`, `"restart"` or `"lock"` screen: `{ picture = path or nil, text }` (Settings > Customize) |
| `gx.system.set_screen_picture(which, path or nil)` (API 6) | built-in packages only: copy a picture (scaled to the screen, gray) to `/etc/glyphex/screens/<which>.png`, or remove it. Texts are the settings `screens.<which>.text` |

## gx.wifi

| Function | Description |
|---|---|
| `status()` | `{ hardware, enabled, state, connected, ssid, signal (0–100), rssi, channel, mac, ip, netmask, gateway, dns, error, connected_s, rx_bytes, tx_bytes, ftp, ftp_clients }`; `state`: `unavailable`, `off`, `starting`, `disconnected`, `scanning`, `connecting`, `connected`, `failed` |
| `set_enabled(on)` | switch the radio (setting `wifi.enabled`; the FTP server follows `ftp.mode`) |
| `scan()` | look for networks; a `wifi` event with `what = "scan"` follows |
| `networks()` | last scan, strongest first: `{ {ssid, bssid, rssi, signal, channel, security, secure, saved, connected}, ... }` |
| `connect(ssid, [password], [save=true])` | blocks until connected or failed (up to 30 s): `true` or `nil, err` |
| `disconnect()`, `forget(ssid)`, `saved()` | |

Event `wifi` (`ev.what`: `"state"` or `"scan"`).

## gx.usb

`status()` → `{ state = "none"|"power"|"computer"|"shared", cable, computer, shared }`;
`share()`, `decline()`. Event `usb` (`ev.what`: `plugged`, `ask`, `shared`,
`unplugged`). The system itself shows the "Computer detected" dialog.

## gx.dict — dictionaries (StarDict)

| Function | Description |
|---|---|
| `list()` | `{ {id, name, words, path, user, description}, ... }` |
| `lookup(word, [dict_id])` | `{ {dict, dict_id, word, form_of, text}, ... }` (`form_of`: the inflected word asked for) |
| `prefix(prefix, [n=20], [dict_id])` | headwords starting with prefix |
| `browse(from, [n=20], [dict_id])` | headwords from `from` on, alphabetically (A–Z browsing) |
| `word(seed, [dict_id])` | a headword chosen by a number (the day number: a word of the day) |
| `rescan()` | after copying dictionaries |

See [../dictionaries.md](../dictionaries.md).

## gx.time

| Function | Description |
|---|---|
| `gx.time.now()` | UTC seconds since 1970 |
| `gx.time.valid()` | whether the clock was ever set |
| `gx.time.localtime([utc], [zone])` | `{ year, month, day, hour, min, sec, wday, offset, dst }` in the user's time zone (setting `time.zone`, daylight saving included), now or for a UTC time. (0.9) With `zone` (an id from `zones()`, e.g. `"Asia/Tokyo"`) the time there: world clocks. `offset` is minutes east of UTC |
| `gx.time.zones()` (0.9) | `{ { id, region, city }, ... }` every time zone the system knows |
| `gx.time.clock()` | `"14:05"` or `"2:05 PM"` (setting `time.24h`) |

The standard `os.time()`/`os.date()` work too, in UTC.

## gx.fs — files

Relative paths are relative to `gx.package.data_dir`.

| Function | Description |
|---|---|
| `read(path)` | whole file as a string, or `nil, err` |
| `write(path, data, [append])` | write (or append); `true` or `nil, err` |
| `list(dir)` | `{ {name, dir = bool}, ... }` |
| `stat(path)` | `{ size, mtime, dir }` or `nil` |
| `mkdir(path)` | create with parents |
| `remove(path)` | delete a file or empty folder |

## gx.storage — what uses the card (0.8.2)

| | |
|---|---|
| `gx.storage.usage()` | `{ total, free, scanned, ms, categories = { { id, label, bytes, files }, ... } }`. Walks the whole card: a few seconds on a full one. Category ids: `books`, `comics`, `documents`, `notes`, `pictures`, `downloads`, `apps`, `app_data`, `dictionaries`, `fonts`, `stats`, `cache`, `logs`, `updates`, `system`, `other_users`, `other` |
| `gx.storage.apps()` | `{ { id, name, package, data, cache, system }, ... }` (bytes) |
| `gx.storage.largest(category, [n=20])` | `{ { path, bytes }, ... }`, biggest first |
| `gx.storage.clean(what)` | `"cache"`, `"logs"`, `"updates"`, `"stats"`, `"app_cache:<id>"`, `"app_data:<id>"` → `bytes_freed, message`. Apps may only clean their own `app_cache:`/`app_data:`; the rest is for built-in packages |
| `gx.storage.apply_limits()` | apply the log and statistics limits now (settings `logs.max_mb`, `logs.max_boots`, `stats.keep_days`) |

## UI: picture viewer and action sheets (0.8.2)

| | |
|---|---|
| `ui.image_viewer{ path, [image], [title], [paths, index], [actions = { {label, fn(path)} }], [on_close] }` | whole-screen picture viewer: fit, double tap / + to zoom (up to 8x), drag to move, turn, Save to Pictures, details; with `paths` swipe left/right between pictures. Back returns to the app |
| `ui.action_sheet{ title, [subtitle], [image], quick = { {label, icon, fn, [disabled]} }, items = { {label, [icon], [sub], [right], [danger], [disabled], fn} } }` | what a long press shows: a sheet from the bottom with the item, up to 4 big buttons and a list (paged when long). Tapping outside or × closes it |
| `ui.is_picture(path)` | whether the viewer can show the file |

### PIN and password entry, JSON (0.9)

| | |
|---|---|
| `ui.ask_secret{ title, kind = "pin"\|"password", [hint], [confirm], on_done(secret), [on_cancel] }` | a PIN pad of round buttons, or the keyboard with the text hidden (Show reveals it); with `confirm` it is asked twice and must match |
| `local json = require("json")` | `json.decode(text) -> value \| nil, err`, `json.encode(value)`, `json.null`, `json.array(t)` (encode an empty table as `[]`), `json.is_array(t)` |

## gx.clipboard — the system clipboard (0.10, API 5)

One clipboard for every app, with a history (see [../clipboard.md](../clipboard.md)).
What is copied on a computer arrives here through the KDE Connect app, and
what an app copies goes to the computer.

| | |
|---|---|
| `gx.clipboard.get([id]) -> text, info \| nil` | the current text (or an older entry by id) and `info = { id, time (Unix s, 0 = clock not set), size (bytes), pinned, source, preview }` |
| `gx.clipboard.set(text, [source]) -> id` | put text on the clipboard (on top of the history). `source` defaults to the app's name; copying the same text again moves it to the top |
| `gx.clipboard.history([max]) -> { info, ... }` | newest first; `[1]` is what Paste inserts |
| `gx.clipboard.use(id)` | make an older entry the current one again |
| `gx.clipboard.pin(id, [on = true])`, `gx.clipboard.remove(id)`, `gx.clipboard.clear([keep_pinned = true])` | manage the history |
| `gx.clipboard.seq()` | a counter that changes with every change |

Every change sends a `clipboard` event (`ev.id`, `ev.key` = `"copied"` when
the current text changed, `"changed"` for pins and deletions). The `ui`
toolkit adds paste everywhere: the Paste button of `ui.edit_text` /
`ui.ask_text` (hold it for older entries), holding any `ui.TextEdit`
(Paste, older entries, Copy all, Cut all; not for `readonly` ones),
`ui.clipboard_picker{ title, on_pick = fn(text) }` and
`ui.clip_describe(info)` (one line: source, when, size).

## gx.alarm — alarms that wake the reader (0.9)

Alarms are kept by the system: they ring when the app is closed and wake
the reader from sleep. The ringing screen (Stop / Snooze, the front light
turned up slowly if `light`) belongs to the system; a missed alarm becomes
a notification.

| | |
|---|---|
| `gx.alarm.set{ [id], time = utc \| hour =, min =, [days = {0..6}], title, [body], [action], [snooze = 10], [light = true], [enabled = true] } -> id \| nil, err` | a new alarm, or a change to one of the app's own (`id`). `time` rings once at that UTC time; `hour`/`min` is local time, every day or only on `days` (0 = Sunday). `action` is the argument the app is opened with from the notification |
| `gx.alarm.cancel(id)` | remove one of the app's alarms |
| `gx.alarm.list()` | the app's alarms: `{ id, time (next ring, UTC), enabled, light, snooze, title, body, action, [hour, min, days] }` |
| `gx.alarm.next()` | UTC time of the next alarm of any app, or `nil` |

## gx.users — the people using the reader (0.9)

| | |
|---|---|
| `gx.users.list()` | `{ { name, display, lock = "none"\|"pin"\|"password", encrypted, admin, current, unlocked, converting, created }, ... }` |
| `gx.users.current()` | the same table for the person using the reader now |
| `gx.users.secret_ok(kind, secret)` | whether a PIN (4 to 12 digits) or password (4 to 128 characters) is acceptable, `true` or `false, reason` |
| `avatar` (API 6) | in the tables above: the path of the person's picture (`/etc/glyphex/avatars/<name>.png`, 256 × 256 gray), missing when there is none |
| `gx.users.set_avatar(name, path or nil)` (API 6) | set a picture (any PNG/JPEG/BMP/GIF; the middle square is kept) or remove it. Any app for the person using the reader now; built-in packages for anyone. A `setting` event with key `users.avatar` follows |
| `gx.users.choose()` (API 6) | the system's "Who is reading?" screen (switching still needs the other person's PIN or password; Cancel returns) |
| `gx.users.lock_now()` (API 6) | show the lock screen of the person using the reader now |

Creating and removing people, changing locks, switching, locking and
encrypting homes (`create`, `remove`, `set_lock`, `set_display`, `verify`,
`recovery_key`, `switch`, `lock`, `encrypt`, `setup`) are only for the
built-in packages (Atrium's Settings, Setup). See [../users.md](../users.md)
and [../encryption.md](../encryption.md).

## gx.paths

`home`, `books`, `apps`, `homes`, `readers`, `fonts` (the user's fonts),
`system_fonts`, `lua` (system modules), `share`.

## gx.net — the system's HTTP(S) client

| | |
|---|---|
| `gx.net.get(url, [{ to = path, sha256 = hex, max = bytes, headers = { name = value } }]) -> id` | download in the background (redirects, chunked, certificates checked). With `to` the body goes into that file (written as `<path>.part`, renamed when complete and, if `sha256` is given, only when it matches); without it the body is kept in memory (default max 2 MiB). An `async` event with `id` and `key = "net"` arrives when it ends |
| `gx.net.request{ url, [method], [headers = { name = value }], [body], [content_type], [max] } -> id` (0.9) | an API call in the background: any method (default `POST` with a body, `GET` without), your headers, a body (JSON by default). The answer's body is kept whatever its status, so error replies can be read; same `async` event and `gx.net.status(id)` as `get` |
| `gx.net.status(id) -> { state = "running"\|"done"\|"failed", done, total, status, error, body, headers }` | progress and the result (`body` for in-memory requests; `headers` (API 8): the answer's header lines, up to 2 KB) |
| `gx.net.cancel(id)`, `gx.net.forget(id)` | stop it / free it |
| `gx.net.online()` | Wi-Fi connected with an address |
| `gx.net.sha256(path)` | SHA-256 of a file (hex) |

Most apps are better served by the **`http`** module (API 8), which turns this into callbacks,
waits its turn when many requests are made, and reads JSON:

```lua
local http = require("http")
http.json("https://api.example.org/books?" .. http.query{ q = "dune" }, function(data, err)
  if not data then ui.toast(err) return end
  ...
end)
http.post(url, { name = "value" }, { headers = { Authorization = token } }, function(answer, err, status) end)
http.save(url, path, { low = true }, function(path, err) end, function(done, total) end)
```

`ui.run` feeds it; nothing else to do. Options: `headers`, `method`, `body`, `content_type`,
`max` (bytes), `retry` (times), `low` (pictures: everything else goes first).

## gx.i18n, tr, trf, trn (API 8)

See [translations.md](translations.md). `gx.i18n`: `code` ("de"), `name`, `rtl`, `first_day`, `mirrored`,
`translated`, `languages()`, `is_rtl(text)`.

## gx.vpn (API 8)

| | |
|---|---|
| `gx.vpn.status()` | `{ state, config, endpoint, ip, error, connected_s, here }`; `here`: whether this app goes through the tunnel |
| `gx.vpn.users()` (API 9) | who connected while the tunnel was up: `{ {id, tunnel, direct, ago_s}, ... }`; `id` is a package or `"system"`. With "only chosen apps" every other app shows up with `direct` only |

Changes send a `wifi` event with key `vpn`.

## gx.update — GlyphexOS updates (docs/updates.md)

| | |
|---|---|
| `gx.update.status()` | `{ state, current, latest, name, notes, size, done, last_check, error }`; state is `idle`, `checking`, `up_to_date`, `available`, `downloading`, `ready`, `installing` or `failed`. Changes send a `setting` event with key `system.update` |
| `gx.update.check()`, `gx.update.download()` | start them in the background |
| `gx.update.install() -> true \| nil, err` | stop every package, install, restart (asks nothing: ask the user first) |
| `gx.update.compare(a, b)` | version comparison: <0, 0, >0 |
| `gx.update.status()` (0.8) | also `importance`, `notice`, `backup` (what the release says about itself), `app_updates`, `app_names`, `background`, `wifi_for_check`, `next_check` (seconds, -1 = off), `summary` (one line for people) |
| `gx.update.whats_new() -> { from, to } \| nil`, `gx.update.whats_new_done()` | after an update, until the home manager has shown it |
| `gx.update.notices() -> { { id, level, title, body, action }, ... }`, `gx.update.ack(id)` | important and urgent notices that wait for the user (a `setting` event `system.notice` when one arrives) |
| `ui.software_update()` (0.8.1) | open the system's Software update screen (the same as `gx.settings.action("update.open")`); notification actions `system:update` and `system:whatsnew` |

## Packages, recovery and the user

| | |
|---|---|
| `gx.packages.health(id)` | `{ failures, error, time }`: how often in a row it stopped with an error, was stopped as not responding, or had to be removed |
| `gx.packages.reset(id) -> true, moved_to` | move its data aside (kept as `<id>.reset-<time>`) so it starts like new |
| `gx.packages.uninstall(id, [delete_data])` | remove an app from `~/Apps` (never a built-in one, never while it runs) |
| `ui.launch(id, [arg])` | like `gx.packages.launch`, but asks "Open anyway / Reset" when the app keeps failing: home managers should use it |
| `gx.system.set_user(name)` | first-start setup only: rename the home folder to `/home/<name>` |
| `gx.paths.user`, `gx.paths.home`, `gx.paths.system_packages` | the user's name and real home; built-in packages |
| `gx.package.system` / package field `system` | built in (updated with GlyphexOS, cannot be removed) |

If a native library calls `abort()`, `exit()` or fails an `assert`, only that
package (or that library thread) is stopped. A package that does not stop
within 6 s of being told to (stuck inside native code) is removed by the system.

