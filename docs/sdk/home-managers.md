# Writing a home manager

A **home manager** is the package that is the user interface after boot.
Android calls it a launcher. It decides what the user sees: library, apps,
settings, status bar. GlyphexOS ships **Atrium**, but a home manager is just
a package with `type = home`, and the user picks one in the boot menu.

## What the system expects

1. **`type = home`** in `manifest.ini`, installed in `/home/reader/Homes`.
2. **Run an event loop** (`gx.event.wait()` or `ui.run`) and return to it
   often. A process busy for 20 s is stopped as "not responding".
3. **Redraw everything on `resume`.** You get it after an app closes, after
   sleep, and after the touch calibration. The screen may show anything at
   that point.
4. **Exit on `quit`.** The system asks before power-off, restart and the
   boot menu.
5. **Let the user reach the boot menu**, for example with a settings entry:
   the `system.boot_menu` action appears automatically if you render the
   settings registry, or call `gx.system.boot_menu()`.

That is all. If your home manager stops with an error (or exits), the
system shows the boot menu with the error message, and the user can choose
another one. A broken home manager can never lock the user out.

## What you get for free

The system handles these, so every home manager behaves the same:

- the power button (sleep/wake, hold to power off), the sleep cover,
  auto-sleep and auto-off, and the sleep screen;
- gestures (`tap`, `long_press`, `swipe`) from raw touches;
- safe screen refreshes and ghost cleaning;
- crash and hang handling for apps you launch;
- battery monitoring (`battery` events), and settings changes (`setting`
  events) from anywhere.

## The building blocks

| You want | Use |
|---|---|
| the user's books | `gx.books.list()`, `gx.books.series()`, covers: `gx.image.cover(path, w, h)` |
| open a book | `gx.books.open(path)` (the system picks the reading manager; you get `pause`, then `resume` when the user closes the book: re-read the list for the new progress). "Open with…": `gx.books.readers(path)` |
| installed apps and their icons | `gx.packages.list("app")`, `gx.image.icon(id, size)` |
| start an app | `gx.packages.launch(id)` (you get `pause`, then `resume` with `result`/`failed`) |
| all system settings | `gx.settings.categories()`, `gx.settings.list(cat)`, `get`, `set`, `action` (see settings.md: render them generically and you show every setting, including future ones) |
| battery in a status bar | `gx.power.battery()` + the `battery` event; `ui.draw_battery()` |
| front light controls | `gx.light.get/set/preview` |
| clock | `gx.time.clock()`, redraw each minute (`ui.after`) |
| other home managers | `gx.packages.list("home")`, `gx.system.set_home(id)` |
| hardware status | `gx.system.hardware()` |

## A minimal home manager

```lua
-- manifest.ini: id = com.example.minihome, type = home, name = Mini Home
local ui = require("ui")
local S = gx.screen

local root = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }

-- one row per installed app
local list = root:add(ui.Pager{ x = 0, y = 140, w = ui.W, h = ui.H - 140, item_h = 120,
  items = gx.packages.list("app"),
  draw_item = function(_, app, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    S.text(40, y + 40, app.name, ui.font(32, true))
  end,
  on_item = function(_, app) gx.packages.launch(app.id) end })

local title = root:add(ui.Label{ x = 40, y = 40, w = 600, h = 60, text = "Mini Home",
                                 font = ui.font(48, true) })

local menu = root:add(ui.Button{ x = ui.W - 300, y = 30, w = 260, h = 80, label = "Boot menu" })
function menu:on_tap() gx.system.boot_menu() end

ui.run{ root = root }
```

Package it (`tools/gxpack.py minihome build/packages/minihome.gxa`), copy
it into `/home/reader/Homes`, restart, and pick it in the boot menu.

## Tips

- Use `full` refreshes for screen changes and `text` for everything else.
  Draw the pressed state with `fast` before slow work.
- Load book covers and app icons progressively (`ui.after(30, ...)`) so the
  screen appears at once. Atrium's `library.lua` shows how.
- Keep state in `gx.package.data_dir`, for example the last tab or sort
  order.
- Respect `ui.show_battery_percent` and `time.24h` (the settings are global
  user preferences, not just Atrium's).
- Study Atrium ([atrium.md](atrium.md)): about 900 lines of plain Lua using
  only this API.
