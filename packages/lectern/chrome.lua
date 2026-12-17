--[[
Lectern: the page chrome of books - a thin status bar under the text and an
optional line above it. What appears where is set in Settings > Reading >
Status bar (Lectern's own settings, settings.ini).

Slots: left / middle / right at the bottom, and the top line. Items:
  clock, battery, battery_pct, clock_battery, book_pct, book_pages,
  book_pages_pct, chapter_left, chapter_pages, chapter_title, book_title,
  time_chapter, time_book, wifi, light, none
]]

local ui = require("ui")
local S = gx.screen
local W, H = S.width(), S.height()

local C = {}

local SIZES = { small = { 20, 40 }, normal = { 24, 48 }, large = { 28, 56 } }

function C.read_opts(o)
  local P = gx.package.setting
  o.status_bar = P("status_bar", true)
  o.status = { left = P("status_left", "chapter_left"), center = P("status_center", "book_pages_pct"),
               right = P("status_right", "clock_battery") }
  o.header_item = P("header_center", "chapter_title")
  local sz = SIZES[P("status_size", "small")] or SIZES.small
  o.status_font, o.status_h = sz[1], sz[2]
  o.footer_h = o.status_bar and (o.status_h + 14) or 28
  o.header_h = o.header_item ~= "none" and 60 or 30
end

-- does any slot show something that changes by itself (clock, battery)?
function C.has_live(o)
  local live = { clock = true, clock_battery = true, battery = true, battery_pct = true, wifi = true }
  if o.status_bar then
    for _, v in pairs(o.status) do if live[v] then return true end end
  end
  return live[o.header_item] or false
end

local function book_text(R, which)
  local view = R.view
  local bp, bn = view:book_pages()
  local pct = math.floor(view:progress() * 100 + 0.5)
  if which == "book_pct" then return pct .. "%" end
  if which == "book_pages" then return bp and string.format("%d / %d", bp, bn) or (pct .. "%") end
  if which == "book_pages_pct" then
    return bp and string.format("%d / %d  ·  %d%%", bp, bn, pct) or (pct .. "%")
  end
  local cp, cn = view:chapter_pages()
  if which == "chapter_left" then
    local left = cn - cp
    return left == 0 and tr("Last page in chapter") or trn("%s page left in chapter", "%s pages left in chapter", left)
  end
  if which == "chapter_pages" then return trf("%d / %d in chapter", cp, cn) end
  if which == "time_chapter" or which == "time_book" then
    local s = R.time_left and R.time_left(which == "time_chapter" and "chapter" or "book")
    if not s then return "" end
    local t = s < 60 and tr("1 min") or ui.hours_minutes(math.floor(s / 60 + 0.5))
    return which == "time_chapter" and trf("%s left in chapter", t) or trf("%s left in book", t)
  end
  if which == "chapter_title" then return view:chapter_title() or "" end
  if which == "book_title" then return R.book.title or "" end
  if which == "clock" then return gx.time.clock() end
  return nil
end

-- width and a draw function for one item
local function item(R, which, f, fg, bg)
  if which == "none" or not which then return 0, function() end end
  local bat_w, bat_h = math.floor(f:height() * 1.5), math.floor(f:height() * 0.72)
  local function battery(x, cy, with_pct)
    local b = gx.power.battery() or { percent = 0 }
    local w = bat_w
    S.fill(x, cy - bat_h // 2, w, bat_h, bg)
    -- outline + level (drawn here so it follows dark mode)
    local t = 2
    S.rect(x, cy - bat_h // 2, w - 4, bat_h, t, fg)
    S.fill(x + w - 4, cy - bat_h // 4, 4, bat_h // 2, fg)
    local inner = w - 4 - 2 * (t + 1)
    S.fill(x + t + 1, cy - bat_h // 2 + t + 1, math.max(0, inner * (b.percent or 0) // 100), bat_h - 2 * (t + 1), fg)
    if b.charging then S.fill(x + w // 2 - 4, cy - bat_h // 2 - 4, 6, 4, fg) end
    if with_pct then S.text(x + w + 8, cy - f:height() // 2, (b.percent or 0) .. "%", f, fg) end
  end
  if which == "battery" then
    return bat_w, function(x, cy) battery(x, cy, false) end
  elseif which == "battery_pct" then
    local b = gx.power.battery() or { percent = 0 }
    return bat_w + 8 + f:width((b.percent or 0) .. "%"), function(x, cy) battery(x, cy, true) end
  elseif which == "clock_battery" then
    local c = gx.time.clock()
    local cw = f:width(c)
    return cw + 14 + bat_w, function(x, cy)
      S.text(x, cy - f:height() // 2, c, f, fg)
      battery(x + cw + 14, cy, false)
    end
  elseif which == "wifi" then
    local s = f:height()
    return s, function(x, cy)
      local name = ui.wifi_icon()
      local ic = ui.icon(name, s)
      if ic then S.image(ic, x, cy - s // 2, fg) end
    end
  elseif which == "light" then
    local L = gx.light.get()
    local t = L.on and (L.brightness .. "%") or "off"
    local s = f:height()
    return s + 6 + f:width(t), function(x, cy)
      local ic = ui.icon("sun", s)
      if ic then S.image(ic, x, cy - s // 2, fg) end
      S.text(x + s + 6, cy - f:height() // 2, t, f, fg)
    end
  end
  local t = book_text(R, which) or ""
  return f:width(t), function(x, cy, maxw) S.text_ellipsis(x, cy - f:height() // 2, t, f, maxw or W, fg) end
end

local function draw_row(R, y, h, slots, f, fg, bg)
  local x0 = math.max(24, R.view.x0)
  local x1 = W - x0
  local cy = y + h // 2
  local wl, dl = item(R, slots.left, f, fg, bg)
  local wc, dc = item(R, slots.center, f, fg, bg)
  local wr, dr = item(R, slots.right, f, fg, bg)
  local room = x1 - x0
  -- the middle item is centred; side items are shortened if they would collide
  local cx = (W - math.min(wc, room // 2)) // 2
  local left_max = (wc > 0 and cx - 24 or (wr > 0 and x1 - wr - 24 or x1)) - x0
  dl(x0, cy, math.max(0, left_max))
  if wc > 0 then dc(cx, cy, room // 2) end
  dr(x1 - wr, cy, wr)
end

--- Draw the status bar and the top line (books only).
function C.draw(R)
  local o = R.opts
  if R.kind ~= "reflow" then return end
  local fg = R.night and 230 or ui.DARK
  local bg = R.night and 0 or 255
  local f = ui.font(o.status_font or 20)
  if o.header_item and o.header_item ~= "none" then
    local hf = ui.font(math.max(20, (o.status_font or 20)))
    S.fill(0, 0, W, o.header_h - 8, bg)
    draw_row(R, 10, hf:height() + 12, { center = o.header_item }, hf, fg, bg)
  end
  if o.status_bar then
    local y = H - o.status_h - 6
    S.fill(0, y, W, o.status_h + 6, bg)
    draw_row(R, y, o.status_h, o.status, f, fg, bg)
  end
end

--- Redraw only the status bar (clock tick, battery change).
function C.refresh_status(R)
  if R.kind ~= "reflow" or not R.opts.status_bar then return false end
  C.draw(R)
  return true
end

return C
