# Tutorial: your first app

We build `Hello` (it is in `sdk/examples/hello`): a greeting, a button that
counts taps, and a Close button.

## 1. Make a folder

```
hello/
├── manifest.ini
├── main.lua
└── icon.png      (optional: any PNG, black on transparent looks best)
```

## 2. manifest.ini

```ini
[package]
id = com.example.hello
name = Hello
type = app
version = 1.0.0
api = 1
author = You
description = Says hello and counts taps.
```

The `id` must be unique. Use a domain you own, reversed.

## 3. main.lua

```lua
local ui = require("ui")

local taps = 0
local root = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }

root:add(ui.Label{ x = 0, y = 300, w = ui.W, h = 80, align = "center",
                   font = ui.font(64, true), text = "Hello, GlyphexOS!" })
local count = root:add(ui.Label{ x = 0, y = 420, w = ui.W, h = 50, align = "center",
                                 font = ui.font(32), gray = ui.DARK, text = "Tap the button" })

local button = root:add(ui.Button{ x = (ui.W - 400) // 2, y = 560, w = 400, h = 110,
                                   label = "Tap me", style = "filled" })
function button:on_tap()
  taps = taps + 1
  count.text = "Tapped " .. taps .. (taps == 1 and " time" or " times")
  count:redraw("text")          -- redraw just the label, non-flashing update
end

local close = root:add(ui.Button{ x = (ui.W - 400) // 2, y = 720, w = 400, h = 110, label = "Close" })
function close:on_tap() gx.exit() end

ui.run{ root = root }           -- the event loop: draws root, handles taps, quit, resume
```

What happens:
- `ui.run` draws `root` with a full refresh and waits for events.
- A tap on a button shows its pressed state at once (fast update), then
  calls `on_tap`.
- `count:redraw("text")` repaints the label and asks for a non-flashing
  refresh of that area only.
- `gx.exit()` ends the app. The launcher comes back and redraws.

## 4. Try it on the PC

```bash
make sim
tools/gxpack.py sdk/examples/hello build/packages/hello.gxa
tools/sim/mksysroot.py build/sim/sysroot
cat > /tmp/hello.txt <<'EOF'
wait 300
tap 536 615
tap 536 615
shot hello
EOF
build/sim/gxsim build/sim/sysroot build/packages/hello.gxa /tmp/hello.txt /tmp/shots
```

Open `/tmp/shots/hello.pgm` (any image viewer). It says "Tapped 2 times".
Errors are printed with a Lua traceback.

## 5. Install it

Copy `build/packages/hello.gxa` to `/home/reader/Apps/` on the SD card. In
Atrium, open **Apps** (tap the tab again to rescan) and tap **Hello**.

## Next steps

- Draw your own widgets: subclass `ui.View` and write `draw_self`
  ([ui-toolkit.md](ui-toolkit.md)).
- Handle raw touches for drawing (`src/sketchpad` in GlyphexOS/apps).
- Read system information and update periodically (`src/sysmon` in GlyphexOS/apps).
- Save data: `gx.fs.write("notes.txt", text)` stores it in your data
  folder.
- Full API: [lua-api.md](lua-api.md).
