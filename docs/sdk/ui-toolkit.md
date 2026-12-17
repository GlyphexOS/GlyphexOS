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

`ui.W`, `ui.H` (1072 × 1448, or 1072 × 1344 below the app top bar) ·
`ui.BAR_H` (104 with the top bar, else 0) · `ui.SCREEN_W`, `ui.SCREEN_H` · `ui.BLACK`, `ui.DARK`, `ui.MID`, `ui.GRAY`,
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

## The top bar (apps)

Apps get the system top bar (see packages.md, `topbar`): Back on the left,
then the app's name; clock, notifications, Wi-Fi, front light and battery
on the right, working exactly as on the home screen (tap Wi-Fi: on/off;
light, battery, bell: their panels). The toolkit draws it and keeps it up to
date (each minute, `battery`, `setting`, `wifi`, `notify`, `resume`); the
app's own drawing starts below it (`gx.screen.set_viewport`).

| | |
|---|---|
| `ui.on_exit = fn()` | called when Back is tapped. Return `false` to stay (ask about unsaved work and call `gx.exit()` yourself, or keep running with `gx.system.background()`) |
| `ui.exit_app()` | what Back does: `ui.on_exit`, then the run loop's `on_quit`, then `gx.exit()` |
| `ui.set_topbar_title(text)` | text next to Back (default: the app's name) |
| `ui.topbar` | the bar view (screen coordinates), nil without one |
| `ui.draw_unclipped(fn)` | run drawing code on the whole screen (outside the app's area) |

Back in the bar closes the app. A `ui.Header` therefore shows no arrow of its own on the
app's first screen (it would do the same), only on screens pushed on top of it, where it goes
one screen back. Do not draw another arrow yourself; `back = false` hides it.

`ui.is_covered(view)` (0.13.1) tells whether a menu, dialog or other screen is over the
view. Ask it before drawing something that arrives late (a picture that has loaded):
drawing then would paint over the menu. Skip it, the view is drawn again when the menu goes.

`ui.tick(cx, cy, r, line width, gray)` (0.13.1) draws a check mark that is not
mirrored in right-to-left languages.

**Full screen** (API level 3, GlyphexOS 0.8): a screen that should look like
a page of a book (the Bible's reader) is pushed with `fullscreen = true`:

```lua
local page = ui.View{ x = 0, y = 0, w = ui.SCREEN_W, h = ui.SCREEN_H, fullscreen = true }
ui.push_screen(page)          -- the bar hides; y = 0 is the screen's top, ui.H the full height
ui.pop_screen()               -- back to the screen below, with the bar
```

`ui.set_fullscreen(on)` does the same by hand. While it is on, the app must
offer its own way back (a menu with Back, like Lectern's).

## What's new and notices (0.8)

| | |
|---|---|
| `ui.whats_new{ from=, to=, only=, on_close= }` | the release notes of every version after `from` up to `to` (`only = true`: just `to`), page by page |
| `ui.check_whats_new(on_close)` | shows it once after GlyphexOS was updated; home managers call it when their first screen is up |
| `ui.show_notices()` | important and urgent notices from GlyphexOS that wait for the user, one card at a time (call it at start, on `resume` and on the `setting` event `system.notice`) |

## Text input (on-screen keyboard)

| | |
|---|---|
| `ui.edit_text{title, text, placeholder, multiline=true, mask, done_label, hint, max_len, allow_empty, validate=fn(t)->msg, on_done=fn(text), on_cancel, enter_sends}` | a whole screen: Cancel · title · Done, the text, the keyboard. Multi-line: the keyboard's hide key gives the text the whole screen, a tap on the text brings it back. `enter_sends = true`: Enter is Done/Send (chat messages) |
| `ui.ask_text{...}` | the same for one line (names, passwords: `mask = true` adds Show/Hide) |
| `ui.Keyboard{y, on_text, on_backspace, on_delete_word, on_enter, on_move, enter_label, on_hide}` | the keyboard alone (`ui.Keyboard.HEIGHT`); letters, `123`, `#+=` pages, shift (double tap: caps lock), hold a key for accents (é, ñ, ß …), hold backspace to delete a word, ‹ › move the cursor |
| `ui.TextEdit{x, y, w, h, text, font, multiline, mask, placeholder, on_change}` | text with a cursor: tap to place it, swipe up/down to scroll; `:insert(s)`, `:backspace()`, `:move(d)`, `:set_text(s)` |

Typing uses the 4-gray `"typing"` refresh; the text is redrawn crisply 1 s
after the last key. Keys are pure black and white (no gray backgrounds:
the fast waveforms turned them into noise). Shift and the `123`/`abc`
pages redraw with `"text"` so all labels are readable at once, and after
`ui.Keyboard.CLEAN_AFTER` (20) key presses the next pause in typing cleans
the keyboard area with one short `"clean"` flash, so ghosting never builds
up however long you type.

A screen covered by another (`ui.push_screen`, e.g. the editor) does not
draw: a web page or chat timeline that updates itself on network events can
no longer paint over the editor and keyboard. `ui.toast` replaces the
message on screen instead of drawing over it.

## Screens and status

| | |
|---|---|
| `ui.push_screen(view)` / `ui.pop_screen()` | a whole screen on top of the current one, which comes back exactly as it was |
| `ui.StatusCluster{x, y, w, h, items={"clock","wifi","light","battery"}}` | right-aligned status icons; tap Wi-Fi = on/off, light/battery = panels. `system = true` (0.11): the items and order the user chose (Settings > Customize > Top bar: `clock`, `bell`, `wifi`, `light`, `battery`, `user`); the gaps shrink to fit |
| `ui.topbar_items()` (0.11) | that choice, a list of ids |
| `ui.draw_avatar(user, x, y, size, [ring])` (0.11) | a person's picture (or their initial) as a disc; `user` from `gx.users.current()` (nil: the person using the reader) |
| `ui.user_popover(anchor)` (0.11) | the top bar's "you": picture, names, Switch user, Lock now, change or remove the picture |
| `ui.pick_image{title, on_pick=fn(path)}` (0.11) | a page of thumbnails of the pictures in the user's folders (Pictures, Downloads, Sketches, …) |
| `ui.emoji_picker{on_pick=fn(emoji)}` (0.11) | emoji by category, the recently used first; `ui.edit_text` has a button for it next to Paste |
| `ui.wifi_toggle()`, `ui.battery_popover(r)`, `ui.light_popover(r)` | the same actions directly |
| `ui.every_minute(fn)` | for clocks |
| `ui.icon(name, size)`, `ui.draw_icon(name, x, y, w, h, size, gray)` | system icons from `/usr/share/glyphex/icons` (back, close, wifi, wifi_off, sun, bookmark, note, highlight, dictionary, search, star, pen, eraser, undo, redo, save, trash, plus, folder, lock, usb, computer, shift, backspace, enter …) |
| `ui.duration_text(sec, with_seconds)`, `ui.hours_minutes(min)` | "1 h 02 min 33 s" |

## Flowing text, dates, games (API 8)

`require("flow")` sets paragraphs: bold, italics, links, pictures, any script, left to right
or right to left, broken into lines and pages.

| | |
|---|---|
| `flow.html(html, { size, family, image = fn(src), base })` | a piece of a web page or a book to blocks |
| `flow.inline(html, { font, bold, italic, small })` | one paragraph of HTML to runs |
| `flow.plain(html)` | its text |
| `flow.screen{ title, blocks, actions, on_link }` | a screen to read it, with the usual header |
| `flow.reader{ title, blocks, tools = fn(r), on_end = fn(d), on_hold, on_back }` | the whole screen like a page of a book: tap the sides to turn, the middle for a menu with your tools and a page slider; `r:set(title, blocks, page)` shows something else |
| `flow.View{ x, y, w, h, blocks }` | the same as a part of your screen |

A block: `{ text or runs, font, gray, align, indent, before, after, leading, keep, rule, img, rtl, data }`.
`flow.layout` and `flow.paginate` give lines and pages if you want to draw yourself.

`require("dates")`: `text(day or table, "long"|"day"|"medium"|"short"|"month")`, `days(y, m, d)`,
`civil(days)`, `weekday`, `month_days`, `today`, `first_day`, `ago(utc)`, names of months and days.

`require("game")`: `game.state(defaults)` (a table that is kept, `:save()`), `game.setup{…}` (the "new
game" page), `game.bar`, `game.think(fn)`, `game.count` and `game.record` (wins and losses), `game.over`.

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
