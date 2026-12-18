--[[
GlyphexOS UI toolkit: list screens and menus (loaded by ui.lua; use it
through `ui`).

  ui.Header{title=, back=fn|nil, actions={{label=, icon=, fn=}, ...}}
      the standard top bar of an app screen (112 px): back arrow, title,
      buttons on the right
  ui.list_screen{title=, items=, actions=, empty=, item_h=, on_back=}
      a whole screen with a paged list; items are
      { title=, sub=, right=, icon=, check=true|false|nil, bold=, fn=, long= }
      returns the screen; screen.pager:set_items(t) + screen:redraw() to update
  ui.menu{title=, items={{label=, fn=, danger=, sub=}}, anchor=}
      an action sheet (popover at anchor, or a centred card)
  ui.choose{title=, options={{id=, label=, sub=}}, selected=, on_choose=fn(id)}
      pick one option (list screen with a check mark)
  ui.confirm{title=, text=, ok=, danger=, on_ok=fn}
]]

local ui = package.loaded.ui
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local Header = ui.class(ui.View)
ui.Header = Header

function Header:init()
  local x, y, w, h = self.x, self.y, self.w, self.h
  ui.View.init(self)
  self.x, self.y = x or 0, y or 0
  self.w = (w and w > 0) and w or W
  self.h = (h and h > 0) and h or 112
end

-- The arrow goes back inside the app. On its first screen there is nothing to
-- go back to: Back in the top bar closes the app, a second arrow below it
-- would look like a menu one can leave. (A function given as `back` is used:
-- the screen has something to go back to, like a folder above.)
function Header:has_back()
  if self.back == false then return false end
  if self.back or not ui.topbar or ui.fullscreen then return true end
  return not ui.is_first_screen(self)
end

function Header:layout_actions()
  local fa = ui.font(26, true)
  local x = self.w - M
  self.rects = {}
  for i = #(self.actions or {}), 1, -1 do
    local a = self.actions[i]
    local aw = (a.icon or a.draw) and 84 or (fa:width(a.label) + 44)
    x = x - aw
    self.rects[i] = { x = x, y = 22, w = aw, h = 68 }
    x = x - 14
  end
  return x
end

function Header:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.fill(self.x, self.y + self.h - 2, self.w, 2, ui.BLACK)
  local tx = M
  if self:has_back() then ui.draw_icon("back", 8, self.y + 14, 92, 84, 52, ui.BLACK); tx = 110 end
  local right = self:layout_actions()
  local f = ui.font(self.title_size or 36, true)
  if self.subtitle then
    local fs = ui.font(22)
    S.text_ellipsis(tx, self.y + 16, self.title or "", f, right - tx - 10)
    S.text_ellipsis(tx, self.y + 20 + f:height(), self.subtitle, fs, right - tx - 10, ui.DARK)
  else
    S.text_ellipsis(tx, self.y + (self.h - f:height()) // 2, self.title or "", f, right - tx - 10)
  end
  local fa = ui.font(26, true)
  for i, a in ipairs(self.actions or {}) do
    local r = self.rects[i]
    if a.draw then a.draw(r.x, r.y, r.w, r.h)          -- 0.14: drawn by the app (a user's picture)
    elseif a.icon then ui.draw_icon(a.icon, r.x, r.y, r.w, r.h, 48, a.disabled and ui.GRAY or ui.BLACK)
    else
      if a.filled then S.rrect(r.x, r.y, r.w, r.h, 34, ui.BLACK) else S.rrect_outline(r.x, r.y, r.w, r.h, 34, 2, ui.BLACK) end
      S.text(r.x + 22, r.y + (r.h - fa:height()) // 2, a.label, fa, a.filled and ui.WHITE or (a.disabled and ui.GRAY or ui.BLACK))
    end
    if a.badge and a.badge > 0 then
      local t = a.badge > 99 and "99+" or tostring(a.badge)
      local fb = ui.font(18, true)
      local bw = math.max(30, fb:width(t) + 14)
      S.rrect(r.x + r.w - bw + 4, r.y - 4, bw, 30, 15, ui.BLACK)
      S.text(r.x + r.w - bw + 4 + (bw - fb:width(t)) // 2, r.y - 4 + (30 - fb:height()) // 2, t, fb, ui.WHITE)
    end
  end
end

function Header:on_tap(x, y)
  for i, a in ipairs(self.actions or {}) do
    local r = self.rects and self.rects[i]
    if r and x >= r.x - 6 and x < r.x + r.w + 6 and not a.disabled then
      if a.fn then a.fn(r) end
      return
    end
  end
  if self:has_back() and x < 320 then
    if type(self.back) == "function" then self.back()
    elseif not ui.pop_screen() then ui.exit_app() end      -- the app's first screen: close it
  end
end

local function draw_row(it, x, y, w, h)
  S.fill(x, y, w, h, it.selected and ui.LIGHT or ui.WHITE)
  local tx = x + M
  if it.check ~= nil then
    S.circle(tx + 22, y + h // 2, 22, ui.BLACK, 3)
    if it.check then S.circle(tx + 22, y + h // 2, 12, ui.BLACK) end
    tx = tx + 66
  end
  if it.icon then
    local sz = math.min(h - 30, 64)
    if type(it.icon) == "string" then ui.draw_icon(it.icon, tx, y + (h - sz) // 2, sz, sz, sz - 8, it.icon_gray or ui.BLACK)
    else S.image(it.icon, tx + (sz - it.icon.w) // 2, y + (h - it.icon.h) // 2) end
    tx = tx + sz + 24
  end
  local f, fs = ui.font(it.size or 30, it.bold), ui.font(22)
  local fr = ui.font(24, true)
  local rw = it.right and (fr:width(it.right) + 24) or 0
  if it.sub and it.sub ~= "" then
    S.text_ellipsis(tx, y + (h - f:height() - fs:height() - 6) // 2, it.title or "", f, x + w - tx - M - rw, it.gray)
    S.text_ellipsis(tx, y + (h - f:height() - fs:height() - 6) // 2 + f:height() + 6, it.sub, fs, x + w - tx - M - rw, ui.DARK)
  else
    S.text_ellipsis(tx, y + (h - f:height()) // 2, it.title or "", f, x + w - tx - M - rw, it.gray)
  end
  if it.right then S.text(x + w - M - fr:width(it.right), y + (h - fr:height()) // 2, it.right, fr, ui.DARK) end
  S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
end
ui.draw_list_row = draw_row

function ui.list_screen(o)
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  v.header = v:add(Header{ title = o.title, subtitle = o.subtitle, actions = o.actions, back = o.on_back })
  local Empty = ui.class(ui.View)
  function Empty:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text_wrap(M + 20, self.y + 200, o.empty or tr("Nothing here yet."), ui.font(30), W - 2 * M - 40, 6, 4, ui.DARK)
  end
  v.empty = v:add(Empty{ x = 0, y = 112, w = W, h = H - 112, hidden = #(o.items or {}) > 0 })
  v.pager = v:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, item_h = o.item_h or 120, items = o.items or {}, footer = true,
    hidden = #(o.items or {}) == 0,
    draw_item = function(p, it, x, y, w, h) (o.draw_item or draw_row)(it, x, y, w, h) end })
  v.pager.press_item = function(p, it, x, y, w, h) S.fill(x, y, w, h, ui.LIGHT) end
  v.pager.on_item = function(p, it) if it.fn then it.fn(it) end end
  local pl = v.pager.on_long_press
  function v.pager:on_long_press(x, y)
    local per = self:per_page()
    for i = 1, per do
      local cx, cy, cw, ch = self:cell(i)
      if x >= cx and x < cx + cw and y >= cy and y < cy + ch then
        local it = self.items[(self.page - 1) * per + i]
        if it and it.long then it.long(it, { x = cx, y = cy, w = cw, h = ch }) return end
      end
    end
    if pl then pl(self, x, y) end
  end
  function v:set_items(items)
    self.pager:set_items(items)
    self.pager.hidden = #items == 0
    self.empty.hidden = #items > 0
  end
  if not o.no_push then ui.push_screen(v) end
  return v
end

function ui.menu(o)
  local items = o.items or {}
  local f, fs, ft = ui.font(30), ui.font(22), ui.font(26, true)
  local row = 96
  local th = o.title and 70 or 0
  local w = o.w or 640
  local h = th + #items * row + 16
  if h > H - 200 then h = H - 200 end
  local ov
  local function draw(r)
    S.rrect(r.x, r.y, r.w, r.h, 20, ui.WHITE)      -- keeps the popover's rounded frame
    local y = r.y + 8
    if o.title then
      S.text_ellipsis(r.x + 30, y + (th - ft:height()) // 2, o.title, ft, r.w - 60, ui.DARK)
      y = y + th
      S.fill(r.x + 20, y - 2, r.w - 40, 1, ui.LIGHT)
    end
    for i, it in ipairs(items) do
      local ry = y + (i - 1) * row
      if ry + row > r.y + r.h then break end
      if it.sub then
        S.text_ellipsis(r.x + 30, ry + 14, it.label, f, r.w - 60, it.disabled and ui.GRAY or ui.BLACK)
        S.text_ellipsis(r.x + 30, ry + 18 + f:height(), it.sub, fs, r.w - 60, ui.DARK)
      else
        S.text_ellipsis(r.x + 30, ry + (row - f:height()) // 2, it.label, it.bold and ui.font(30, true) or f, r.w - 60,
          it.disabled and ui.GRAY or ui.BLACK)
      end
      if i < #items then S.fill(r.x + 20, ry + row - 1, r.w - 40, 1, ui.LIGHT) end
    end
  end
  local function tap(x, y)
    local r = ov.rect or ov
    local i = (y - (r.y + 8 + th)) // row + 1
    local it = items[i]
    if it and not it.disabled and x >= r.x and x < r.x + r.w then
      ui.close_overlay(ov)
      if it.fn then it.fn() end
      return true
    end
    return false
  end
  if o.anchor then
    ov = ui.popover{ anchor = o.anchor, w = w, h = h, draw = draw, on_tap = function(x, y) tap(x, y); return false end }
  else
    local r = { x = (W - w) // 2, y = (H - h) // 2, w = w, h = h }
    ov = ui.popover{ anchor = { x = W // 2, y = r.y - 30, w = 1, h = 1 }, w = w, h = h, draw = draw,
      on_tap = function(x, y) tap(x, y); return false end }
  end
  return ov
end

function ui.choose(o)
  local items = {}
  for _, op in ipairs(o.options) do
    items[#items + 1] = { title = op.label, sub = op.sub, check = op.id == o.selected,
      fn = function() ui.pop_screen(); if o.on_choose then o.on_choose(op.id) end end }
  end
  return ui.list_screen{ title = o.title, items = items, empty = o.empty }
end

function ui.confirm(o)
  ui.dialog{ title = o.title, text = o.text, buttons = { { label = o.cancel or tr("Cancel"), on_tap = o.on_cancel },
    { label = o.ok or tr("OK"), on_tap = function() if o.on_ok then o.on_ok() end end } } }
end

--[[ ui.launch(id, [arg]) -> true | false: start a package like gx.packages.launch,
     but when it failed the last times it was opened (gx.packages.health) the
     user is asked first: open it anyway, or reset it - its data is moved
     aside (kept, never deleted) so it starts like new. Home managers and
     notifications use this, so one broken app can never trap the user. ]]
function ui.launch(id, arg)
  local function go()
    local ok, err = gx.packages.launch(id, arg or "")
    if not ok then ui.toast(tostring(err or (trf("Cannot open %s", id))), 3500) end
    return ok
  end
  local h = gx.packages.health and gx.packages.health(id)
  if not h or h.failures < 2 then return go() end
  local p = gx.packages.get(id)
  local name = p and p.name or id
  ui.dialog{ title = trf("%s keeps stopping", name),
    text = trf("%s stopped working the last %s times it was used%s\n\nResetting it starts it like new. Its data (downloads, settings) is moved aside, not deleted.", name, h.failures, (h.error ~= "" and (":\n" .. h.error) or ".")),
    buttons = {
      { label = tr("Cancel") },
      { label = tr("Open anyway"), on_tap = go },
      { label = tr("Reset"), on_tap = function()
          local ok, moved = gx.packages.reset(id)
          if not ok then ui.toast(tostring(moved), 3500) return end
          ui.toast(trf("%s was reset", name), 2500)
          go()
        end },
    } }
  return false
end

