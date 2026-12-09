# The `ui` toolkit

```lua
local ui = require("ui")      -- /usr/lib/glyphex/lua/ui.lua
```

A small retained-mode widget library written in plain Lua on top of the
`gx` API (read the source, it is meant to be copied and adapted). It is
designed for E Ink:

- **Pages, not scrolling.** Lists and grids flip whole pages (swipe or
  footer arrows). Scrolling would need dozens of slow refreshes.
- **Every widget paints its own background**, so redrawing one widget never
  leaves stale pixels.
- **The run loop chooses refreshes**: `fast` for press feedback, `text` for
  in-place changes, `full` for new screens.

## Constants

`ui.W`, `ui.H` (1072, 1448) · `ui.BLACK`, `ui.DARK`, `ui.MID`, `ui.GRAY`,
`ui.LIGHT`, `ui.WHITE` · `ui.theme = { margin, pad, radius, line, row }` ·
`ui.font(size, bold)` (cached `gx.font.get`).

## Classes

```lua
local Card = ui.class(ui.View)          -- subclass
function Card:draw_self() ... end
local c = Card{ x = 40, y = 200, w = 400, h = 300 }
```

`ui.class(base)` returns a class. `Class{...}` creates an instance and calls
`init` if defined (call the base `init` from yours).

## View

Every widget is a `View`: `x, y, w, h`, `bg` (gray or nil), `hidden`,
`children`.

| Method | |
|---|---|
| `view:add(child)` | add a child (returns it) |
| `view:clear_children()` | remove all children |
| `view:draw()` | paint background, `draw_self`, children (no refresh) |
| `view:redraw(kind="text")` | draw and ask the loop for a refresh |
| `view:contains(x, y)`, `view:find(x, y, handler)` | hit testing |

Handlers you can define (on a class or an instance):
`on_tap(self, x, y)`, `on_long_press(self, x, y)`, `on_swipe(self, dir)`,
`on_drag(self, phase, x, y)` with phase `"down"`, `"move"`, `"up"`. The
deepest visible view under the finger that has the handler gets the event.

## Widgets

| Widget | Fields | Notes |
|---|---|---|
| `ui.Label` | `text, font, gray, align ("left"/"center"/"right"), lines=1, valign, bg (white), transparent` | ellipsis or word-wrap |
| `ui.Button` | `label, style ("outline"/"filled"/"flat"), font, icon, radius` + your `on_tap` | shows a pressed state immediately (fast update) before your handler runs |
| `ui.Toggle` | `value, on_change(t, value)` | 96 × 52 switch |
| `ui.Stepper` | `value, min, max, step, unit, on_change(s, v)` | "− value +" |
| `ui.Slider` | `value, min, max, step, on_change(s, v)` (on release), `on_preview(s, v)` (while dragging) | drag with fast updates |
| `ui.Pager` | `items, item_h, cols=1, draw_item(p, item, x, y, w, h, index), on_item(p, item, index), press_item(...), footer=true` | paged list or grid; `p:flip(±1)`, `p:set_items(t)`, `p:per_page()`, `p:pages()`, `p:cell(i)` |

## Overlays

| Function | |
|---|---|
| `ui.popover{ anchor = {x,y,w,h}, w, h, draw = fn(rect), views = fn(rect) -> {views}, on_tap = fn(x, y) -> keep_open }` | a card with a caret pointing at `anchor` (below it if there is room). Its `views` (sliders, toggles, buttons) are interactive. A tap outside closes it |
| `ui.dialog{ title, text, buttons = {{label, on_tap}, ...} }` | modal, centred; the last button is filled |
| `ui.toast(text, [ms=2500])` | a short message near the bottom |
| `ui.close_overlay(ov)` | close one |

## The run loop

```lua
ui.run{
  root = my_root_view,            -- optional: shown with a full refresh
  on_battery = function(ev) end,  -- any event type: on_<type>
  on_setting = function(ev) print(ev.key) end,
  on_resume  = function(ev) end,  -- after the toolkit redrew everything
  on_swipe   = function(dir) end, -- swipes nobody else handled
  on_quit    = function(ev) end,  -- save your state here
  on_event   = function(ev) end,  -- every event, before the toolkit
}
```

`ui.run` returns on `quit` or `ui.quit()`. Errors in handlers propagate,
and the system shows them (boot menu for home managers, a toast in the
launcher for apps).

| Function | |
|---|---|
| `ui.set_root(view)` | replace the whole screen (full refresh) |
| `ui.redraw_all(kind)` | redraw root + overlays |
| `ui.request_refresh(kind)` | refresh at the end of this event (strongest kind wins) |
| `ui.after(ms, fn)`, `ui.every(ms, fn)`, `ui.cancel(id)` | timers |
| `ui.press_feedback(view)` | show a view's pressed state now |

## Text input (on-screen keyboard)

| | |
|---|---|
| `ui.edit_text{title, text, placeholder, multiline=true, mask, done_label, hint, max_len, allow_empty, validate=fn(t)->msg, on_done=fn(text), on_cancel}` | a whole screen: Cancel · title · Done, the text, the keyboard |
| `ui.ask_text{...}` | the same for one line (names, passwords: `mask = true` adds Show/Hide) |
| `ui.Keyboard{y, on_text, on_backspace, on_delete_word, on_enter, on_move, enter_label}` | the keyboard alone (`ui.Keyboard.HEIGHT`); letters, `123`, `#+=` pages, shift (double tap: caps lock), hold a key for accents (é, ñ, ß …), hold backspace to delete a word, ‹ › move the cursor |
| `ui.TextEdit{x, y, w, h, text, font, multiline, mask, placeholder, on_change}` | text with a cursor: tap to place it, swipe up/down to scroll; `:insert(s)`, `:backspace()`, `:move(d)`, `:set_text(s)` |

Typing uses the 4-gray `"typing"` refresh; the text is redrawn crisply 1 s
after the last key.

## Screens and status

| | |
|---|---|
| `ui.push_screen(view)` / `ui.pop_screen()` | a whole screen on top of the current one, which comes back exactly as it was |
| `ui.StatusCluster{x, y, w, h, items={"clock","wifi","light","battery"}}` | right-aligned status icons; tap Wi-Fi = on/off, light/battery = panels |
| `ui.wifi_toggle()`, `ui.battery_popover(r)`, `ui.light_popover(r)` | the same actions directly |
| `ui.every_minute(fn)` | for clocks |
| `ui.icon(name, size)`, `ui.draw_icon(name, x, y, w, h, size, gray)` | system icons from `/usr/share/glyphex/icons` (back, close, wifi, wifi_off, sun, bookmark, note, highlight, dictionary, search, star, pen, eraser, undo, redo, save, trash, plus, folder, lock, usb, computer, shift, backspace, enter …) |
| `ui.duration_text(sec, with_seconds)`, `ui.hours_minutes(min)` | "1 h 02 min 33 s" |

## Helpers

`ui.size_text(bytes)` → "1.5 MB" · `ui.draw_battery(x, y, w, h, percent, charging)`.

## Example

```lua
local ui = require("ui")
local root = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
local label = root:add(ui.Label{ x = 40, y = 200, w = ui.W - 80, h = 60, text = "Brightness" })
local s = root:add(ui.Slider{ x = 40, y = 280, w = ui.W - 80, min = 1, max = 100,
                              value = gx.light.get().brightness })
s.on_preview = function(_, v) gx.light.preview(v) end
s.on_change = function(_, v) gx.light.set{ brightness = v, on = true } end
local close = root:add(ui.Button{ x = 40, y = 420, w = 300, h = 96, label = "Close" })
function close:on_tap() gx.exit() end
ui.run{ root = root }
```
