--[[
GlyphexOS UI toolkit (system module):  local ui = require("ui")

A small retained-mode widget library on top of gx.screen, made for E Ink:
  * paging instead of scrolling (lists and grids flip whole pages),
  * every widget draws its own background, so a partial redraw is clean,
  * the run loop picks the refresh: "fast" for press feedback, "text" for
    in-place changes, "full" for new screens (the system adds ghost-cleaning
    full refreshes by itself, see docs/display-refresh.md).

Full reference: docs/sdk/ui-toolkit.md. Everything here is plain Lua using the
public gx API, so you can copy and change any widget for your own package.
]]

local ui = {}

--[[ The system top bar. Apps (manifest type app/files, unless 'topbar = no')
     get the same bar as the home manager above their screen: Back (closes
     the app), the app's name, clock, notifications, Wi-Fi, front light and
     battery. The screen below it is the app's: gx.screen draws from its top
     (y = 0 is just below the bar), ui.H is the height that is left, and
     touches arrive in the same coordinates. Home and reading managers draw
     their own bars. See docs/sdk/ui-toolkit.md "The top bar". ]]
ui.BAR_H = 0
ui.SCREEN_W, ui.SCREEN_H = gx.screen.width(), gx.screen.height()
if gx.package and gx.package.topbar and gx.screen.set_viewport then
  ui.BAR_H = 104
  gx.screen.set_viewport(ui.BAR_H)
end
ui.W, ui.H = gx.screen.width(), gx.screen.height()
ui.BLACK, ui.DARK, ui.GRAY, ui.LIGHT, ui.WHITE = gx.BLACK, gx.DARK, gx.GRAY, gx.LIGHT, gx.WHITE
ui.MID = 0x77

--[[ Dark mode for menus, dialogs and screens: while ui.dark is true, overlays
     and screens draw with inverted colours (gx.screen.set_invert), so code
     written for black on white needs no changes. A view or overlay with
     no_dark = true (e.g. a book page that does its own night mode) is left
     alone. Pictures (covers) are not inverted. ]]
ui.dark = false

ui.theme = {
  margin = 40,        -- outer page margin
  pad = 20,           -- inner padding
  radius = 18,        -- corner radius of buttons and cards
  line = 2,           -- hairline thickness
  row = 116,          -- default list row height
}

local font_cache = {}
--- ui.font(size, bold) -> font (cached)
function ui.font(size, bold)
  local k = size .. (bold and "b" or "r")
  local f = font_cache[k]
  if not f then f = gx.font.get(size, bold); font_cache[k] = f end
  return f
end

local S = gx.screen

-- ---------------------------------------------------------------- classes

--- ui.class(base) -> new class; instances via Class{...} or Class.new{...}
function ui.class(base)
  local c = {}
  c.__index = c
  if base then setmetatable(c, { __index = base, __call = function(cls, o) return cls.new(o) end })
  else setmetatable(c, { __call = function(cls, o) return cls.new(o) end }) end
  c.new = function(o)
    o = setmetatable(o or {}, c)
    if o.init then o:init() end
    return o
  end
  return c
end

-- ---------------------------------------------------------------- View

--[[ View: rectangle with children.
  fields: x, y, w, h, bg (gray or nil = transparent), children, hidden
  override: draw_self(), on_tap(x, y), on_long_press(x, y), on_swipe(dir),
            on_drag(phase, x, y) with phase "down"|"move"|"up" ]]
local View = ui.class()
ui.View = View

function View:init()
  self.x, self.y, self.w, self.h = self.x or 0, self.y or 0, self.w or 0, self.h or 0
  self.children = self.children or {}
end

function View:add(child)
  child.parent = self
  self.children[#self.children + 1] = child
  return child
end

function View:clear_children() self.children = {} end

function View:contains(x, y)
  return not self.hidden and x >= self.x and y >= self.y and x < self.x + self.w and y < self.y + self.h
end

-- is this view drawn dark? (inside a themed screen or overlay, while ui.dark)
local function themed(v)
  if not ui.dark then return false end
  while v do
    if v.no_dark then return false end
    if v._themed or v._ov then return true end
    v = v.parent
  end
  return false
end
ui.themed = themed

--- Run fn(...) with left and right as written, whatever the language: for what
--- must not be mirrored (a keyboard, a game board, a page of a book). `area`
--- is the view or rectangle it happens in: it stays at its mirrored place.
--- Views do this by themselves with no_mirror = true.
function ui.unmirrored(area, fn, ...)
  if S.set_mirror() ~= true then return fn(...) end
  S.set_mirror(S.width() - 2 * area.x - area.w)
  local ok, err = pcall(fn, ...)
  S.set_mirror(true)
  if not ok then error(err, 0) end
end

--- ui.tick(cx, cy, r, line width, gray): a check mark inside a circle of radius r;
--- it looks the same in right-to-left languages (a mirrored tick is wrong there too)
function ui.tick(cx, cy, r, lw, gray)
  local d = S.set_mirror() == true and -1 or 1
  S.line(cx - d * (r // 2), cy, cx - d * (r // 8), cy + r // 3, lw, gray)
  S.line(cx - d * (r // 8), cy + r // 3, cx + d * (r // 2), cy - r // 3, lw, gray)
end

-- the x of a touch as the view v sees it (touches arrive mirrored)
local function view_x(v, x)
  if S.set_mirror() ~= true then return x end
  while v do
    if v.no_mirror then return 2 * v.x + v.w - 1 - x end
    v = v.parent
  end
  return x
end
ui.view_x = view_x

--- Run fn with inverted colours when ui.dark is on (for drawing outside views).
function ui.paint_dark(fn, ...)
  if not ui.dark then return fn(...) end
  local old = S.set_invert(true)
  local ok, err = pcall(fn, ...)
  S.set_invert(old)
  if not ok then error(err, 0) end
end

-- A view whose screen is covered by another one (ui.push_screen) must not
-- draw: a web page or chat timeline that updates itself on network events
-- would paint over the editor and keyboard on top of it.
local covered_screen                    -- set below (screen stack)
local draw_depth = 0

--- Draw this view and its children (does not refresh the screen).
function View:draw()
  if self.hidden then return end
  if draw_depth == 0 and covered_screen(self) then return end
  draw_depth = draw_depth + 1
  local old
  if themed(self) then old = S.set_invert(true) end
  local moved = self.no_mirror and S.set_mirror() == true
  if moved then S.set_mirror(S.width() - 2 * self.x - self.w) end
  if self.bg then S.fill(self.x, self.y, self.w, self.h, self.bg) end
  if self.draw_self then self:draw_self() end
  for _, c in ipairs(self.children) do c:draw() end
  if moved then S.set_mirror(true) end
  if old ~= nil then S.set_invert(old) end
  draw_depth = draw_depth - 1
  -- A page drawn again under an open dialog or panel (a setting changed, a
  -- list came in) painted over it while it still took every tap: the reader
  -- looked frozen until something redrew it (0.13.1: "Delete the original
  -- file?" after adding a VPN vanished for ~50 s). Open overlays stay on top.
  if draw_depth == 0 and ui.app and ui.app.root and #ui.app.overlays > 0 and not self._ov then
    local r = self
    while r.parent do r = r.parent end
    if r == ui.app.root then ui.repaint_overlays() end
  end
end

--- Redraw now and ask the run loop for a refresh of the given kind.
-- Is v part of an open overlay (a panel), not of the screen under it?
local function in_overlay(v)
  while v.parent do v = v.parent end
  for _, ov in ipairs(ui.app.overlays or {}) do
    for _, w in ipairs(ov.views or {}) do if w == v then return true end end
  end
  return false
end

function View:redraw(kind)
  self:draw()
  -- a partial redraw must not cover an open panel (a view inside the panel
  -- is on top already: drawing the whole panel again would only make the
  -- refresh bigger and slower); views of the main screen do it in draw()
  local r = self
  while r.parent do r = r.parent end
  if r ~= ui.app.root and not in_overlay(self) then ui.repaint_overlays() end
  ui.request_refresh(kind or "text")
end

--- Draw the open overlays again (after drawing something underneath them).
function ui.repaint_overlays()
  local a = ui.app
  if a and a.overlays then for _, ov in ipairs(a.overlays) do ov.draw() end end
end

--- Deepest visible view at (x, y) that has the handler 'name'.
function View:find(x, y, name)
  if not self:contains(x, y) then return nil end
  local cx = x
  if self.no_mirror and S.set_mirror() == true then cx = 2 * self.x + self.w - 1 - x end
  for i = #self.children, 1, -1 do
    local v = self.children[i]:find(cx, y, name)
    if v then return v end
  end
  if self[name] then return self end
  return nil
end

-- ---------------------------------------------------------------- Label

--[[ Label{text, font, gray, align="left"|"center"|"right", lines=1, valign="top"|"middle",
           bg=gray (default white), transparent=true (no background)} ]]
local Label = ui.class(View)
ui.Label = Label

function Label:init()
  View.init(self)
  if self.bg == nil and not self.transparent then self.bg = ui.WHITE end   -- clean redraws
  self.font = self.font or ui.font(28)
  self.gray = self.gray or ui.BLACK
  self.lines = self.lines or 1
end

function Label:draw_self()
  local f, t = self.font, self.text or ""
  local lh = f:height()
  local y = self.y
  if self.valign == "middle" then
    local n = self.lines == 1 and 1 or math.min(self.lines, f:lines(t, self.w, self.lines))
    y = self.y + (self.h - n * lh) // 2
  end
  if self.lines == 1 then
    local w = math.min(f:width(t), self.w)
    local x = self.x
    if self.align == "center" then x = self.x + (self.w - w) // 2
    elseif self.align == "right" then x = self.x + self.w - w end
    S.text_ellipsis(x, y, t, f, self.w, self.gray)
  else
    S.text_wrap(self.x, y, t, f, self.w, self.lines, 2, self.gray)
  end
end

-- ---------------------------------------------------------------- Button

--[[ Button{label, on_tap=function(btn), style="outline"|"filled"|"flat",
            font, icon (image), radius} ]]
local Button = ui.class(View)
ui.Button = Button

function Button:init()
  View.init(self)
  self.style = self.style or "outline"
  self.font = self.font or ui.font(30, true)
  self.radius = self.radius or ui.theme.radius
end

function Button:draw_self(pressed)
  if self.disabled then pressed = false end
  local filled = (self.style == "filled") ~= (pressed == true) and not self.disabled
  local bg, fg = filled and ui.BLACK or ui.WHITE, filled and ui.WHITE or ui.BLACK
  if self.disabled then fg = ui.LIGHT end
  if self.style == "flat" and not pressed then
    if self.label == "" and not self.icon then return end      -- invisible hit area
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  else
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.rrect(self.x, self.y, self.w, self.h, self.radius, bg)
    if not filled then S.rrect_outline(self.x, self.y, self.w, self.h, self.radius, 3, self.disabled and ui.LIGHT or ui.BLACK) end
  end
  local tw = self.font:width(self.label or "")
  local ix = 0
  -- the gap between icon and label only when there is a label (icon-only
  -- buttons were 7 px left of centre)
  if self.icon then ix = self.icon:width() + (tw > 0 and 14 or 0) end
  local x = self.x + (self.w - tw - ix) // 2
  if self.icon then
    S.image(self.icon, x, self.y + (self.h - self.icon:height()) // 2, fg)
    x = x + ix
  end
  S.text_ellipsis(x, self.y + (self.h - self.font:height()) // 2, self.label or "", self.font,
                  self.w - 2 * ui.theme.pad, fg)
end

--- Show the pressed state at once (fast black/white update).
function ui.press_feedback(v)
  if v.draw_self and not v.disabled then
    local old
    if themed(v) then old = S.set_invert(true) end
    if v.no_mirror then ui.unmirrored(v, v.draw_self, v, true) else v:draw_self(true) end
    if old ~= nil then S.set_invert(old) end
    S.refresh_sync("fast")
  end
end

-- ---------------------------------------------------------------- Toggle

--[[ Toggle{value=bool, on_change=function(toggle, value)} - a switch 96x52 ]]
local Toggle = ui.class(View)
ui.Toggle = Toggle

function Toggle:init()
  View.init(self)
  self.w, self.h = self.w > 0 and self.w or 96, self.h > 0 and self.h or 52
end

function Toggle:draw_self()
  local r = self.h // 2
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  if self.value then
    S.rrect(self.x, self.y, self.w, self.h, r, ui.BLACK)
    S.circle(self.x + self.w - r, self.y + r, r - 7, ui.WHITE)
  else
    S.rrect_outline(self.x, self.y, self.w, self.h, r, 3, ui.BLACK)
    S.circle(self.x + r, self.y + r, r - 9, ui.BLACK)
  end
end

function Toggle:on_tap()
  self.value = not self.value
  self:redraw("fast")
  if self.on_change then self.on_change(self, self.value) end
end

-- ---------------------------------------------------------------- Stepper

--[[ Stepper{value, min, max, step=1, unit="", on_change=function(s, v)}
     "−  value  +" ; tap the buttons. Height 72, width >= 300. ]]
local Stepper = ui.class(View)
ui.Stepper = Stepper

function Stepper:init()
  View.init(self)
  self.step = self.step or 1
  self.unit = self.unit or ""
  self.h = self.h > 0 and self.h or 72
end

function Stepper:draw_self()
  local b = self.h
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.rrect_outline(self.x, self.y, b, b, 14, 3, ui.BLACK)
  S.rrect_outline(self.x + self.w - b, self.y, b, b, 14, 3, ui.BLACK)
  local f = ui.font(40, true)
  S.text(self.x + (b - f:width("−")) // 2, self.y + (b - f:height()) // 2, "−", f)
  S.text(self.x + self.w - b + (b - f:width("+")) // 2, self.y + (b - f:height()) // 2, "+", f)
  local v = tostring(self.value) .. (self.unit ~= "" and (" " .. self.unit) or "")
  local fv = ui.font(32, true)
  S.text(self.x + (self.w - fv:width(v)) // 2, self.y + (b - fv:height()) // 2, v, fv)
end

function Stepper:on_tap(x)
  local nv = self.value
  if x < self.x + self.h then nv = nv - self.step
  elseif x >= self.x + self.w - self.h then nv = nv + self.step
  else return end
  nv = math.max(self.min, math.min(self.max, nv))
  if nv ~= self.value then
    self.value = nv
    self:redraw("text")
    if self.on_change then self.on_change(self, nv) end
  end
end

-- ---------------------------------------------------------------- Slider

--[[ Slider{value, min, max, step=1, on_change=function(s, v) (on release),
           on_preview=function(s, v) (while dragging)} - height 72 ]]
local Slider = ui.class(View)
ui.Slider = Slider

function Slider:init()
  View.init(self)
  self.step = self.step or 1
  self.h = self.h > 0 and self.h or 72
  self.merge_moves = true          -- follow the finger: skip positions the screen could not show
end

function Slider:value_at(x)
  local r = self.h // 2
  local t = (x - self.x - r) / math.max(1, self.w - 2 * r)
  t = math.max(0, math.min(1, t))
  local v = self.min + t * (self.max - self.min)
  v = math.floor((v - self.min) / self.step + 0.5) * self.step + self.min
  return math.max(self.min, math.min(self.max, v))
end

function Slider:draw_self()
  local r = self.h // 2
  local cy = self.y + r
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.rrect_outline(self.x + r - 6, cy - 9, self.w - 2 * r + 12, 18, 9, 2, ui.BLACK)
  local t = (self.value - self.min) / math.max(1, self.max - self.min)
  local px = self.x + r + math.floor(t * (self.w - 2 * r))
  S.rrect(self.x + r - 6, cy - 9, px - self.x - r + 12, 18, 9, ui.BLACK)
  S.circle(px, cy, r - 6, ui.BLACK)
  S.circle(px, cy, r - 14, ui.WHITE)
end

-- While dragging only the slider itself is drawn, in pure black and white,
-- so every step goes out at once with the ~120 ms two-level waveform (the
-- display merges steps it could not show yet, and gx.event.wait skips
-- finger positions the screen could not keep up with). Redrawing the whole
-- panel around it (gray text) made each step a slow 16-gray update that
-- lagged behind the finger. On release the strip is drawn once more the
-- normal way; no flashing clean-up: it also covered whatever else changed
-- with the value (the panel, the top bar) and flashed all of that black.
function Slider:on_drag(phase, x)
  local v = self:value_at(x)
  local changed = v ~= self.value
  self.value = v
  local function paint()
    self:draw()
    if not in_overlay(self) and ui.top_overlay() then ui.repaint_overlays() end
  end
  if phase == "up" then
    if self.dragged then paint(); ui.request_refresh("text") end
    self.dragged = false
    if self.on_change then self.on_change(self, v) end
  elseif changed then
    self.dragged = true
    paint()
    S.refresh("fast")
    if self.on_preview then self.on_preview(self, v) end
  end
end

-- ---------------------------------------------------------------- Paged list / grid

--[[ Pager{items, item_h, cols=1, draw_item=function(pager, item, x, y, w, h, index),
           on_item=function(pager, item, index), footer=true}
     Shows one page of items; swipe left/right (or tap the footer arrows)
     to flip pages. ]]
local Pager = ui.class(View)
ui.Pager = Pager

function Pager:init()
  View.init(self)
  self.items = self.items or {}
  self.cols = self.cols or 1
  self.item_h = self.item_h or ui.theme.row
  self.page = self.page or 1
  if self.footer == nil then self.footer = true end
end

function Pager:footer_h() return self.footer and 76 or 0 end

function Pager:per_page()
  local rows = math.max(1, (self.h - self:footer_h()) // self.item_h)
  return rows * self.cols
end

function Pager:pages() return math.max(1, (#self.items + self:per_page() - 1) // self:per_page()) end

function Pager:set_items(items)
  self.items = items
  self.page = math.min(self.page, self:pages())
end

function Pager:cell(i)                    -- i: index on the page, 1-based
  local cw = self.w // self.cols
  local r, c = (i - 1) // self.cols, (i - 1) % self.cols
  return self.x + c * cw, self.y + r * self.item_h, cw, self.item_h
end

function Pager:draw_self()
  -- paint_bg(x, y, w, h): a background of the owner's (a wallpaper) instead of white
  if self.paint_bg then self.paint_bg(self.x, self.y, self.w, self.h) else S.fill(self.x, self.y, self.w, self.h, ui.WHITE) end
  local first = (self.page - 1) * self:per_page()
  for i = 1, self:per_page() do
    local item = self.items[first + i]
    if not item then break end
    local x, y, w, h = self:cell(i)
    self.draw_item(self, item, x, y, w, h, first + i)
  end
  if self.footer and self:pages() > 1 then
    local fy = self.y + self.h - self:footer_h()
    local f = ui.font(26, false)
    local t = trf("Page %d of %d", self.page, self:pages())
    S.text(self.x + (self.w - f:width(t)) // 2, fy + (self:footer_h() - f:height()) // 2, t, f, ui.DARK)
    local a = ui.font(44, true)
    if self.page > 1 then S.text(self.x + ui.theme.pad, fy + (self:footer_h() - a:height()) // 2, "‹", a) end
    if self.page < self:pages() then
      S.text(self.x + self.w - ui.theme.pad - a:width("›"), fy + (self:footer_h() - a:height()) // 2, "›", a)
    end
  end
end

function Pager:flip(d)
  local p = math.max(1, math.min(self:pages(), self.page + d))
  if p ~= self.page then
    self.page = p
    self:redraw("text")
    return true
  end
  return false
end

function Pager:on_swipe(dir)
  if dir == "left" or dir == "up" then self:flip(1) elseif dir == "right" or dir == "down" then self:flip(-1) end
end

function Pager:on_tap(x, y)
  local fy = self.y + self.h - self:footer_h()
  if self.footer and y >= fy then
    if x < self.x + self.w // 3 then self:flip(-1) elseif x > self.x + self.w * 2 // 3 then self:flip(1) end
    return
  end
  local first = (self.page - 1) * self:per_page()
  for i = 1, self:per_page() do
    local cx, cy, cw, ch = self:cell(i)
    if x >= cx and x < cx + cw and y >= cy and y < cy + ch then
      local item = self.items[first + i]
      if item and self.on_item then
        if self.press_item then
          self.press_item(self, item, cx, cy, cw, ch)
          S.refresh_sync("fast")
        end
        self.on_item(self, item, first + i)
      end
      return
    end
  end
end

-- ---------------------------------------------------------------- overlays

--[[ ui.popover{anchor={x,y,w,h}, w, h, draw=function(rect),
                views=function(rect) -> {view, ...}, on_tap=function(x,y) -> keep_open}
     A card below (or above) the anchor with a caret pointing at it. Views
     returned by 'views' (sliders, toggles, buttons) are interactive. Tapping
     outside closes it. Returns the overlay. ]]
function ui.popover(o)
  local W = o.w or 480
  local a = o.anchor
  local x = math.max(16, math.min(ui.W - W - 16, a.x + a.w // 2 - W // 2))
  local below = a.y + a.h + 20 + o.h < ui.H
  local y = below and (a.y + a.h + 20) or (a.y - 20 - o.h)
  local caret = true
  if y < 12 then y = math.max(12, (ui.H - o.h) // 2); caret = false end   -- fits neither below nor above
  local ov = { x = x, y = y, w = W, h = o.h, kind = "popover" }
  ov.views = o.views and o.views({ x = x, y = y, w = W, h = o.h }) or {}
  function ov.draw()
    S.rrect(x - 3, y - 3, W + 6, o.h + 6, 22, ui.BLACK)        -- 3 px frame
    S.rrect(x, y, W, o.h, 20, ui.WHITE)
    local cx = math.max(x + 40, math.min(x + W - 40, a.x + a.w // 2))
    if not caret then
    elseif below then
      S.triangle(cx - 22, y, cx + 22, y, cx, y - 20, ui.BLACK)
      S.triangle(cx - 17, y + 1, cx + 17, y + 1, cx, y - 15, ui.WHITE)
    else
      S.triangle(cx - 22, y + o.h, cx + 22, y + o.h, cx, y + o.h + 20, ui.BLACK)
      S.triangle(cx - 17, y + o.h - 1, cx + 17, y + o.h - 1, cx, y + o.h + 15, ui.WHITE)
    end
    if o.draw then o.draw({ x = x, y = y, w = W, h = o.h }) end
    for _, v in ipairs(ov.views) do v:draw() end
  end
  ov.on_tap = o.on_tap
  ov.on_drag = o.on_drag
  ui.open_overlay(ov)
  return ov
end

--[[ ui.dialog{title, text, buttons={{label=, on_tap=}, ...}} - modal, centred ]]
function ui.dialog(o)
  local W = ui.W - 2 * 90
  local ft, fb = ui.font(36, true), ui.font(28)
  local lines = o.text and fb:lines(o.text, W - 2 * 40, 12) or 0
  local H = 40 + ft:height() + 20 + lines * (fb:height() + 2) + 40 + 96 + 40
  local x, y = 90, (ui.H - H) // 2
  local ov = { x = x, y = y, w = W, h = H, kind = "dialog", modal = true, buttons = {} }
  local bw = (W - 80 - (#o.buttons - 1) * 24) // #o.buttons
  for i, b in ipairs(o.buttons) do
    ov.buttons[i] = Button{ x = x + 40 + (i - 1) * (bw + 24), y = y + H - 40 - 96, w = bw, h = 96,
                            label = b.label, style = i == #o.buttons and "filled" or "outline",
                            action = b.on_tap }
  end
  function ov.draw()
    S.rrect(x - 4, y - 4, W + 8, H + 8, 26, ui.BLACK)
    S.rrect(x, y, W, H, 22, ui.WHITE)
    S.text(x + 40, y + 40, o.title or "", ft)
    if o.text then S.text_wrap(x + 40, y + 40 + ft:height() + 20, o.text, fb, W - 80, 12, 2, ui.BLACK) end
    for _, b in ipairs(ov.buttons) do b:draw() end
  end
  function ov.on_tap(tx, ty)
    for _, b in ipairs(ov.buttons) do
      if b:contains(tx, ty) then
        ui.press_feedback(b)
        ui.close_overlay(ov)
        if b.action then b.action() end
        return false
      end
    end
    return true
  end
  ui.open_overlay(ov)
  return ov
end

--- ui.toast(text, ms=2500): a short message at the bottom, closes itself.
--- A new toast replaces the one on screen (they never overlap).
local current_toast
function ui.toast(text, ms)
  if current_toast then
    local old = current_toast
    current_toast = nil
    ui.cancel(old.timer)
    ui.close_overlay(old)
  end
  local f = ui.font(28, true)
  local w = math.min(ui.W - 80, f:width(text) + 64)
  local lines = f:width(text) > w - 64 and math.min(3, f:lines(text, w - 64, 3)) or 1     -- long messages: up to three lines
  local h = lines * f:height() + 40
  local ov = { x = (ui.W - w) // 2, y = ui.H - 260 - h, w = w, h = h, kind = "toast", passive = true }
  function ov.draw()
    S.rrect(ov.x, ov.y, w, h, (f:height() + 40) // 2, ui.BLACK)
    if lines > 1 then S.text_wrap(ov.x + 32, ov.y + 20, text, f, w - 64, lines, 0, ui.WHITE)
    else S.text_ellipsis(ov.x + 32, ov.y + 20, text, f, w - 64, ui.WHITE) end
  end
  ui.open_overlay(ov)
  current_toast = ov
  ov.timer = ui.after(ms or 2500, function()
    if current_toast == ov then current_toast = nil end
    ui.close_overlay(ov)
  end)
  return ov
end

-- ---------------------------------------------------------------- app / run loop

local app = { root = nil, overlays = {}, refresh = nil, timers = {}, drag = nil, running = false }
ui.app = app

local rank = { fast = 1, typing = 1.5, text = 2, clean = 2.5, full = 3 }
--- Ask for a screen refresh at the end of the current event (strongest wins).
function ui.request_refresh(kind)
  if not app.refresh or rank[kind] > rank[app.refresh] then app.refresh = kind end
end

--- Set the root view (a whole screen) and redraw it with a full refresh.
function ui.set_root(view)
  if view then view._themed = true end
  app.root = view
  app.overlays = {}
  ui.redraw_all("full")
end

--- Redraw root and overlays.
function ui.redraw_all(kind)
  if not app.root then return end
  S.clear(themed(app.root) and ui.BLACK or ui.WHITE)
  if ui.topbar then ui.topbar:draw() end
  app.root:draw()
  for _, ov in ipairs(app.overlays) do ov.draw() end
  ui.request_refresh(kind or "text")
end

-- Overlays draw dark while ui.dark is on: their draw function runs with
-- inverted colours and their views know which overlay they belong to.
local function theme_overlay(ov)
  if ov._wrapped then return end
  ov._wrapped = true
  local inner = ov.draw
  local plain = inner
  if ov.no_mirror then inner = function(...) return ui.unmirrored(ov, plain, ...) end end
  ov.draw = function(...)
    for _, v in ipairs(ov.views or {}) do v._ov = ov end
    for _, v in ipairs(ov.buttons or {}) do v._ov = ov end
    if not ui.dark or ov.no_dark then return inner(...) end
    local old = S.set_invert(true)
    local ok, err = pcall(inner, ...)
    S.set_invert(old)
    if not ok then error(err, 0) end
  end
end

function ui.open_overlay(ov)
  theme_overlay(ov)
  app.overlays[#app.overlays + 1] = ov
  ov.draw()
  ui.request_refresh("text")
end

function ui.close_overlay(ov)
  for i, o in ipairs(app.overlays) do
    if o == ov then
      table.remove(app.overlays, i)
      if ov.on_close then ov.on_close() end
      -- repaint what was under it
      if app.root then
        app.root:draw()
        for _, o2 in ipairs(app.overlays) do o2.draw() end
      end
      ui.request_refresh("text")
      return
    end
  end
end

function ui.top_overlay()
  for i = #app.overlays, 1, -1 do
    if not app.overlays[i].passive then return app.overlays[i] end
  end
end

--- ui.after(ms, fn) -> id ; ui.every(ms, fn) -> id ; ui.cancel(id)
function ui.after(ms, fn) local id = gx.timer.start(ms, false); app.timers[id] = { fn = fn }; return id end
function ui.every(ms, fn) local id = gx.timer.start(ms, true); app.timers[id] = { fn = fn, rep = true }; return id end
function ui.cancel(id) if id then gx.timer.stop(id); app.timers[id] = nil end end

local function inside(ov, x, y) return x >= ov.x and y >= ov.y and x < ov.x + ov.w and y < ov.y + ov.h end

local function find_in(views, x, y, name)
  for i = #(views or {}), 1, -1 do
    local v = views[i]:find(x, y, name)
    if v then return v end
  end
end

-- Tap a view: buttons show their pressed state first and are restored after.
local function overlay_open(ov)
  for _, o in ipairs(app.overlays) do if o == ov then return true end end
  return false
end

local function tap_view(v, x, y, ov)
  if v.disabled then return end
  local root = app.root
  local is_button = getmetatable(v) == Button and v.feedback ~= false
  if is_button then ui.press_feedback(v) end
  v:on_tap(view_x(v, x), y)
  -- restore the button, unless it went away with its screen or overlay
  if is_button and app.root == root and (not ov or overlay_open(ov)) then v:draw(); ui.request_refresh("text") end
end

local function dispatch(ev, handlers)
  local t = ev.type
  draw_depth = 0
  if ui.topbar_event and ui.topbar_event(ev, handlers) then return end
  if t == "notify" and ui.on_notify_event then ui.on_notify_event(ev) end
  if t == "tap" and ui.banner_tap and ui.banner_tap(ev.x, ev.y) then return end
  local ov = ui.top_overlay()
  if t == "tap" then
    if ov then
      if inside(ov, ev.x, ev.y) then
        local v = find_in(ov.views, ev.x, ev.y, "on_tap")
        if v then tap_view(v, ev.x, ev.y, ov)
        elseif ov.on_tap and not ov.on_tap(ov.no_mirror and view_x(ov, ev.x) or ev.x, ev.y) and ov.kind == "popover" then ui.close_overlay(ov) end
      elseif not ov.modal then
        ui.close_overlay(ov)
      end
      return
    end
    local v = app.root and app.root:find(ev.x, ev.y, "on_tap")
    if v then tap_view(v, ev.x, ev.y) end
  elseif t == "long_press" then
    local v
    if ov then v = inside(ov, ev.x, ev.y) and find_in(ov.views, ev.x, ev.y, "on_long_press")
    else v = app.root and app.root:find(ev.x, ev.y, "on_long_press") end
    if v then v:on_long_press(view_x(v, ev.x), ev.y)
    elseif ov and ov.on_long_press then ov.on_long_press(ev.x, ev.y) end
    -- an overlay opened by the hold (a text selection) may follow the finger
    -- until it is lifted: on_hold_drag(phase, x, y), phase "move" | "up"
    local now = ui.top_overlay()
    if now and now ~= ov and now.on_hold_drag then
      app.drag = { on_drag = function(_, phase, x, y) if phase ~= "down" then now.on_hold_drag(phase, x, y) end end }
    end
  elseif t == "swipe" then
    if ov then
      if ov.on_swipe and inside(ov, ev.x0, ev.y0) then ov.on_swipe(ev.dir) end
      return
    end
    local v = app.root and app.root:find(ev.x0, ev.y0, "on_swipe")
    if v then
      local dir = ev.dir
      if view_x(v, 0) ~= 0 then dir = dir == "left" and "right" or dir == "right" and "left" or dir end
      v:on_swipe(dir)
    elseif handlers.on_swipe then handlers.on_swipe(ev.dir) end
  elseif t == "down" then
    if ov and inside(ov, ev.x, ev.y) then app.drag = find_in(ov.views, ev.x, ev.y, "on_drag")
    elseif not ov then app.drag = app.root and app.root:find(ev.x, ev.y, "on_drag") end
    if app.drag then app.drag:on_drag("down", view_x(app.drag, ev.x), ev.y) end
  elseif t == "move" then
    if app.drag then app.drag:on_drag("move", view_x(app.drag, ev.x), ev.y) end
  elseif t == "up" then
    if app.drag then app.drag:on_drag("up", view_x(app.drag, ev.x), ev.y); app.drag = nil end
  elseif t == "timer" then
    local tm = app.timers[ev.id]
    if tm then
      if not tm.rep then app.timers[ev.id] = nil end
      tm.fn(ev.id)
    end
  elseif t == "pause" then
    ui.paused = true                                  -- another app is in front, or we went to the background
    if handlers.on_pause then handlers.on_pause(ev) end
  elseif t == "resume" then
    ui.paused = false
    ui.redraw_all("full")
    if handlers.on_resume then handlers.on_resume(ev) end
    if ui.on_resume_banner then ui.on_resume_banner() end
  elseif t == "setting" then
    if ev.key == "users.avatar" and ui.forget_avatars then ui.forget_avatars() end
    if handlers.on_setting then handlers.on_setting(ev) end
  elseif t == "sleep" then
    if ui.close_banner then ui.close_banner() end     -- not drawn again over the lock screen / after waking
    if handlers.on_sleep then handlers.on_sleep(ev) end
  elseif t == "async" and package.loaded.http and package.loaded.http.on_async(ev) then -- a request made with http.lua
    return
  elseif handlers["on_" .. t] then
    handlers["on_" .. t](ev)
  end
end

--[[ ui.run{root=view, on_battery=fn, on_setting=fn, on_resume=fn, on_quit=fn,
           on_swipe=fn, on_event=fn(ev) (every event, before the toolkit)}
     The event loop. Returns when the system asks the package to quit or
     ui.quit() is called. ]]
function ui.run(handlers)
  handlers = handlers or {}
  ui.handlers = handlers
  if ui.topbar_start then ui.topbar_start() end
  if handlers.root then ui.set_root(handlers.root) end
  app.running = true
  while app.running do
    if app.refresh then
      S.refresh(app.refresh)
      app.refresh = nil
    end
    local ev = gx.event.wait(nil, app.drag ~= nil and app.drag.merge_moves == true)
    if ev then
      if handlers.on_event then handlers.on_event(ev) end
      if ev.type == "quit" then
        if handlers.on_quit then handlers.on_quit(ev) end
        app.running = false
      else
        local ok, err = xpcall(dispatch, debug.traceback, ev, handlers)
        if not ok then error(err, 0) end
      end
    end
  end
end

function ui.quit() app.running = false end

-- ---------------------------------------------------------------- screen stack

--[[ ui.push_screen(view): show another whole screen on top of the current one
     (an editor, a picker). ui.pop_screen() returns to the screen below,
     with its overlays, exactly as it was. ]]
local screens = {}
covered_screen = function(v)
  if #screens == 0 then return false end
  while v.parent do v = v.parent end
  if v == app.root then return false end
  for _, s in ipairs(screens) do if s.root == v then return true end end
  return false
end

--- Is another screen (ui.push_screen) on top of the one this view belongs to?
--- View:draw() checks it by itself; code that draws parts of a screen directly,
--- for example when a picture finished loading, has to ask first.
function ui.is_covered(view) return view == nil or covered_screen(view) end

--- Is this the app's first screen, with nothing to go back to inside the app?
function ui.is_first_screen(view)
  while view.parent do view = view.parent end
  for _, s in ipairs(screens) do if s.root then return s.root == view end end
  return app.root == nil or app.root == view
end

function ui.push_screen(view)
  if view then view._themed = true end
  screens[#screens + 1] = { root = app.root, overlays = app.overlays }
  app.root = view
  app.overlays = {}
  app.drag = nil
  if ui.set_fullscreen then ui.set_fullscreen(view and view.fullscreen == true) end   -- ui_appbar.lua
  ui.redraw_all("full")
end

function ui.pop_screen()
  local s = table.remove(screens)
  if not s then return false end
  app.root, app.overlays, app.drag = s.root, s.overlays, nil
  if ui.set_fullscreen then ui.set_fullscreen(app.root and app.root.fullscreen == true) end
  ui.redraw_all("full")
  return true
end

function ui.screen_depth() return #screens end

-- ---------------------------------------------------------------- helpers

local icon_cache = {}
-- arrows and the like point the other way in right-to-left languages
local DIRECTIONAL = { back = true, forward = true, undo = true, redo = true, send = true, next = true, prev = true, backspace = true,
                      enter = true, logout = true, reply = true, play = true, contents = true }
--- ui.icon(name, size): a system icon from /usr/share/glyphex/icons (monochrome,
--- tint it with gx.screen.image(img, x, y, gray)). nil if missing.
function ui.icon(name, size)
  local k = name .. "@" .. size
  local v = icon_cache[k]
  if v == nil then
    local img = gx.image.load("/usr/share/glyphex/icons/" .. name .. ".png")
    v = img and img:fit(size, size) or false
    if v and DIRECTIONAL[name] and gx.i18n.mirrored then v = v:flip() end
    icon_cache[k] = v
  end
  return v or nil
end

--- Draw a centred system icon in a rectangle (white background first).
function ui.draw_icon(name, x, y, w, h, size, gray, bg)
  if bg ~= false then S.fill(x, y, w, h, bg or ui.WHITE) end
  local ic = ui.icon(name, size)
  if ic then S.image(ic, x + (w - ic:width()) // 2, y + (h - ic:height()) // 2, gray or ui.BLACK) end
end

--- Format a duration in seconds: 3725 -> "1 h 02 min"
function ui.duration_text(sec, with_seconds)
  sec = math.max(0, math.floor(sec or 0))
  local d, h, m, s = sec // 86400, sec // 3600 % 24, sec // 60 % 60, sec % 60
  if d > 0 then return trf("%d d %d h %02d min", d, h, m) end
  if h > 0 then return with_seconds and trf("%d h %02d min %02d s", h, m, s) or trf("%d h %02d min", h, m) end
  if m > 0 then return with_seconds and trf("%d min %02d s", m, s) or trf("%d min", m) end
  return string.format("%d s", s)
end

--- Format a byte count: 1536 -> "1.5 KB"
--- Capitals, also for letters with accents, Greek and Cyrillic (string.upper
--- knows only a to z).
function ui.upper(s)
  return (s:upper():gsub("[\xC3-\xD1][\x80-\xBF]", function(c)
    local u = utf8.codepoint(c)
    if u >= 0xE0 and u <= 0xFE and u ~= 0xF7 then u = u - 32
    elseif u == 0xFF then u = 0x178
    elseif u >= 0x100 and u <= 0x17F then
      -- pairs of capital and small letter; which one is even changes twice
      if u == 0x131 then u = 0x49
      elseif (u >= 0x139 and u <= 0x148) or u >= 0x179 and u <= 0x17E then if u % 2 == 0 then u = u - 1 end
      elseif u ~= 0x138 and u ~= 0x149 and u < 0x178 and u % 2 == 1 then u = u - 1 end
    elseif u >= 0x3B1 and u <= 0x3CB then u = u == 0x3C2 and 0x3A3 or u - 32
    else
      -- Greek capitals are written without the accent
      u = ({ [0x3AC] = 0x391, [0x3AD] = 0x395, [0x3AE] = 0x397, [0x3AF] = 0x399, [0x3CC] = 0x39F, [0x3CD] = 0x3A5, [0x3CE] = 0x3A9 })[u] or u
      if u >= 0x430 and u <= 0x44F then u = u - 32 elseif u >= 0x450 and u <= 0x45F then u = u - 80 elseif u == 0x491 then u = 0x490 end
    end
    return utf8.char(u)
  end))
end

function ui.size_text(n)
  if n >= 1048576 then return trf("%.1f MB", n / 1048576) end
  if n >= 1024 then return trf("%.0f KB", n / 1024) end
  return n .. " B"
end

--- Draw a battery icon (w x h) at x, y for percent p. `charging` adds a bolt;
--- `done` a check mark: the charger is connected and not needed any more (full,
--- or at the level where charging stops).
function ui.draw_battery(x, y, w, h, p, charging, done)
  local t = math.max(2, h // 11)
  S.fill(x, y, w, h, ui.WHITE)
  S.rrect_outline(x, y, w - h // 5, h, h // 5, t, ui.BLACK)
  S.rrect(x + w - h // 5, y + h // 3, h // 5, h - 2 * (h // 3), 2, ui.BLACK)
  local inner = w - h // 5 - 4 * t
  local fill = math.max(0, math.min(inner, inner * (p or 0) // 100))
  if fill > 0 then S.fill(x + 2 * t, y + 2 * t, fill, h - 4 * t, ui.BLACK) end
  if not (charging or done) then return end
  -- the mark sits on a white disc, so it is readable at every level
  local cx, cy, r = x + (w - h // 5) // 2, y + h // 2, h // 2 - t - 1
  S.circle(cx, cy, r + 2, ui.WHITE)
  if charging then
    local s = h * 9 // 20
    S.triangle(cx + s // 4, cy - s, cx - s // 2, cy + s // 8, cx + s // 10, cy + s // 8, ui.BLACK)
    S.triangle(cx - s // 4, cy + s, cx + s // 2, cy - s // 8, cx - s // 10, cy - s // 8, ui.BLACK)
  else
    ui.tick(cx, cy, r * 4 // 3, math.max(3, h // 8), ui.BLACK)
  end
end

package.loaded.ui = ui
require("ui_text")        -- ui.Keyboard, ui.TextEdit, ui.edit_text (on-screen keyboard)
require("ui_status")      -- ui.wifi_state, status-bar helpers shared by home and reading managers
require("ui_calendar")     -- ui.calendar_popover: the month behind the clock
require("ui_list")        -- ui.Header, ui.list_screen, ui.menu, ui.choose (app screens)
require("ui_notify")      -- notification banners, the bell, the notification list
require("ui_appbar")      -- the system top bar above apps (ui.BAR_H, ui.exit_app)
require("ui_whatsnew")    -- "What's new" after an update, notices from GlyphexOS
require("ui_imageview")   -- ui.image_viewer: whole-screen picture viewer for every app
require("ui_sheet")       -- ui.action_sheet: what a long press on a book, an app or a file shows
require("ui_secret")      -- ui.ask_secret: PIN pad or password entry (users, setup)
return ui
