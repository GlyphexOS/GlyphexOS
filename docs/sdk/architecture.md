# Architecture

```
 power on
    │
 U-Boot (stock) ──► GlyphexOS kernel (FreeRTOS + drivers)
                        │
                        ├─ hardware bring-up screen (every component: OK / WARN / FAIL)
                        │
                        ├─ settings, packages, power monitor start
                        │
                        ▼
                  ┌───────────── boot menu (C, always works) ─────────────┐
                  │  choose a home manager · hardware status · power off  │
                  └───────────────┬───────────────────────────────────────┘
                                  │ start
                                  ▼
                  ┌─────────────── session ───────────────┐
                  │  process stack (top = foreground)      │
                  │   [2] app (e.g. Sketchpad)   ◄─ input  │
                  │   [1] app                              │
                  │   [0] home manager (e.g. Atrium)       │
                  └───────────────┬───────────────────────┘
                                  │ home manager stops / crashes /
                                  │ asks for the boot menu
                                  └──────► back to the boot menu (with the error)
```

## Boot menu

The boot menu is part of the system (C code in `userspace/ui/bootmenu.c`).
It works even when every package is broken.

- **First boot after flashing**: no home manager has been chosen yet. The
  menu waits until the user taps one, which then becomes the default
  (`system.home`).
- **Later boots**: the default home manager starts right away. Touch the screen
  while the logo shows to get the menu instead. `system.boot_menu_timeout` brings
  back a countdown, or makes the menu always wait.
- **Hardware status**: the bring-up screen with every component, the
  battery, and the **touch test**.
- **Power off**.
- When the home manager stops with an error, the menu comes back with the
  error message, and there is no countdown. Packages that cannot be started
  (bad manifest, missing entry file, too-new API level) are listed with the
  reason.

A home manager can return to the boot menu with `gx.system.boot_menu()`
(Atrium: *Settings → Device → Open boot menu*).

### Starting without flashing

The last picture before power-off is kept in `/var/lib/glyphex/panel.img`. E Ink still
shows it at the next start, so the display engine takes it over (`epdc_adopt_image`)
instead of clearing the panel: the logo, the progress and the home screen are drawn
over it with updates that do not flash (`userspace/ui/splash.c`, `fb_set_calm`). Full
refreshes begin again with the first touch or 15 s after the home screen is up. If the
file is missing (first start after flashing, a crash, an empty battery), the panel is
cleared once, as every start used to do. `debug.boot_details = 1` shows the list of hardware
checks instead of the logo.

## Processes

Every running package is a **process** (`userspace/runtime/runtime.c`):

| Property | Value |
|---|---|
| Interpreter | Lua 5.4.7, full standard library except `os.exit`/`os.execute` (use `gx.exit()`) |
| Task | its own FreeRTOS task, 128 KB stack |
| Memory limit | home managers 96 MB, reading managers 112 MB, apps 48 MB. Exceeding it raises a Lua "not enough memory" error, not a crash |
| Event queue | 64 events. `gx.event.wait()` blocks until the next one |
| Timers | 16 per process (`gx.timer`) |
| Data folders | `~/.local/share/<id>` (created automatically), `~/.config/<id>`, `~/.cache/<id>` |
| Modules | `require("x")` loads `x.lua` from the package, then from `/usr/lib/glyphex/lua` |

Processes form a **stack**. The home manager is at the bottom. An app
started with `gx.packages.launch()` goes on top. The previous top gets a
`pause` event. When the app exits, the one below gets `resume` (with
`result`/`failed`) and must redraw. Only the top process may draw: drawing
calls from others are ignored and return `false`. Only the top process gets
input.

### Reading managers

Opening a book (`gx.books.open(path)`) starts a **reading manager** (a
package of type `reader`, chosen by the system: see
[reading-managers.md](reading-managers.md)) on top of the caller, with the
book's path as its argument. It behaves like an app, with a larger memory
limit. When it calls `gx.reader.open(other)` it ends and the system opens
the other book at once (the next chapter of a manga) without resuming the
caller in between. The time between opening and closing a book is added to
the book's reading time.

### Ending and crashing

| What happens | Result |
|---|---|
| `gx.exit(result)` or the main chunk returns | normal exit. The process below gets `resume` with `result` |
| Lua error not caught | the process stops; the error and traceback go to the log. An app's parent gets `resume` with `failed = true`; a home manager returns the system to the boot menu, which shows the error |
| Busy for 20 s without waiting for events (60 s in the background) | the system stops it ("not responding"), same as an error |
| Out of memory (its limit) | Lua error, same as an error |
| System asks it to stop (boot menu, power off, an update of the app) | it gets a `quit` event and has 2.5 s to save and return (`on_quit` of `ui.run`); then it is stopped. Being stopped this way is never counted as a crash |

## Events

`gx.event.wait([timeout_ms])` returns tables like `{ type = "tap", x = 512,
y = 900 }`. The session layer (`session_input()` in `runtime.c`) turns raw
touches into gestures:

| type | fields | meaning |
|---|---|---|
| `tap` | x, y | touch shorter than 1.5 s that moved < 40 px |
| `long_press` | x, y | finger held still for 600 ms (sent while still down) |
| `swipe` | x0, y0, x, y, dir | movement ≥ 110 px within 1.5 s; dir = left/right/up/down |
| `down`, `move`, `up` | x, y | raw touch, for drawing and sliders |
| `resume` | result, failed | the process is in front again (also after sleep): redraw everything |
| `pause` | reason | another process is now in front |
| `timer` | id | a `gx.timer` expired |
| `battery` | | battery level or charging state changed |
| `setting` | key | a setting changed (anyone may have changed it) |
| `packages` | | the installed packages were rescanned |
| `sleep`, `wake` | | the device goes to sleep / woke up |
| `quit` | reason | the system asks the process to exit |

Coordinates are portrait: x 0…1071 (left→right), y 0…1447 (top→bottom).

## Sleep and the power button

The session handles the power button, the sleep cover and auto-sleep for
every home manager:

- **Short press**: sleep. The system draws the sleep screen
  (`power.sleep_screen`) and switches the front light off. Another press
  wakes, restores the light and sends `wake` and `resume`.
- **Hold 2 s**: power off (from anywhere, including a hung app).
- **Cover**: closing it sleeps and opening it wakes (`power.sleep_cover`).
- **Auto sleep** after `power.sleep_after` minutes without touches, and
  **auto power-off** after `power.off_after` hours asleep.

Deep sleep (near-zero standby current) is not implemented yet. A sleeping
GlyphexOS still draws about as much power as idle (see docs/power.md).

## Screen updates

Packages draw into the framebuffer with `gx.screen` and then request a
refresh. `fast` means pen strokes and press feedback, `text` is a normal
non-flashing update, `full` is a flashing clean refresh for new screens.
The system picks the waveform, cleans ghosting automatically, and never
uses unsafe waveforms for gray content. See docs/display-refresh.md.

## Source map

| Path | Part |
|---|---|
| `userspace/init.c` | bring-up, boot menu loop, session loop, shutdown, restart |
| `userspace/ui/bootmenu.c` | boot menu, hardware status screen |
| `userspace/runtime/runtime.c` | processes, stack, session (gestures, sleep, hang detection) |
| `userspace/runtime/lapi.c`, `lapi_gfx.c` | the `gx` Lua API |
| `userspace/system/settings.c` | settings registry |
| `userspace/system/packages.c` | package registry |
| `userspace/system/books.c` | library: all formats, metadata, covers, series and numbering |
| `userspace/system/reading.c` | reading managers (which one opens a file) and the reading state of every book |
| `userspace/system/timezone.c` | time zones (cities, POSIX TZ rules, daylight saving) |
| `userspace/doc/` | document engines: EPUB/KEPUB, MOBI/AZW3, FB2, TXT, HTML, RTF, CBZ, CBR, images, `pdf/` (PDF) |
| `userspace/lib/ttf.c` | TrueType/OpenType text (stb_truetype), font registry |
| `userspace/runtime/lapi_doc.c` | `gx.doc`, `gx.xml` |
| `packages/lectern` | the bundled reading manager (docs/sdk/lectern.md) |
| `userspace/lib/gfx.c`, `zip.c` | fonts, shapes, images; ZIP reader |
| `rootfs/usr/lib/glyphex/lua/ui.lua` | the UI toolkit |
| `packages/atrium`, `packages/lectern`, `packages/store`, `packages/setup` | built-in packages (apps: GlyphexOS/apps) |
| `third_party/lua`, `third_party/stb`, `third_party/fonts` | Lua 5.4.7, stb_image, stb_truetype, Noto and Liberation fonts |
