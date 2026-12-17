--[[
GlyphexOS UI toolkit: the calendar behind the clock of the top bar (loaded by
ui.lua; use it through `ui`).

  ui.calendar_popover(anchor)   this month; arrows turn the months, a tap on
                                a day shows what is planned on it. Events come
                                from the Calendar app.
  ui.draw_month{ x, y, w, year, month, [selected], [marks], [cell_h] }
                                draws a month, returns hit(x, y) -> day number
  ui.calendar_events()          { [day number] = { { title, time, all_day }, ... } }

The Calendar app (App Store) writes what it knows into one file any home
manager or app can read: ~/.local/share/glyphex/events.tsv, one line per event
and day: <day number> TAB <minutes after midnight or -1> TAB <title>.
]]

local ui = package.loaded.ui
local S = gx.screen
local dates = require("dates")

local EVENTS = (gx.paths and gx.paths.home or "/home/reader") .. "/.local/share/glyphex/events.tsv"

function ui.calendar_events()
  local by_day = {}
  for line in ((gx.fs.read(EVENTS) or "") .. "\n"):gmatch("([^\n]+)\n") do
    local d, m, title = line:match("^(%-?%d+)\t(%-?%d+)\t(.*)$")
    if d then
      d = tonumber(d)
      by_day[d] = by_day[d] or {}
      table.insert(by_day[d], { minute = tonumber(m), title = title })
    end
  end
  for _, l in pairs(by_day) do table.sort(l, function(a, b) return a.minute < b.minute end) end
  return by_day
end

--- "14:30" or "2:30 PM" for minutes after midnight.
function ui.clock_text(minute)
  local h, m = minute // 60, minute % 60
  if gx.settings.get("time.24h") ~= false then return string.format("%02d:%02d", h, m) end
  return string.format("%d:%02d %s", (h + 11) % 12 + 1, m, h < 12 and tr("AM") or tr("PM"))
end

function ui.draw_month(o)
  local first = dates.first_day()
  local cw, ch = o.w // 7, o.cell_h or 72
  local fd, f, fb = ui.font(o.small and 20 or 24, true), ui.font(o.small and 24 or 30), ui.font(o.small and 24 or 30, true)
  local today = dates.today()
  local d0 = dates.days(o.year, o.month, 1)
  local lead = (dates.weekday(d0) - first) % 7
  local n = dates.month_days(o.year, o.month)
  for i = 0, 6 do
    local t = dates.DAYS_MIN[(first + i) % 7 + 1]
    S.text(o.x + i * cw + (cw - fd:width(t)) // 2, o.y, t, fd, ui.DARK)
  end
  local y0 = o.y + fd:height() + 12
  for k = 1, n do
    local i = lead + k - 1
    local cx, cy = o.x + (i % 7) * cw + cw // 2, y0 + (i // 7) * ch + ch // 2
    local d = d0 + k - 1
    local r = math.min(cw, ch) // 2 - 4
    local on = d == today
    if on then S.circle(cx, cy, r, ui.BLACK) end
    if o.selected == d then S.circle(cx, cy, r, on and ui.BLACK or ui.WHITE); S.circle(cx, cy, r + (on and 5 or 0), ui.BLACK, 3) end
    local t, ft = tostring(k), on and fb or f
    S.text(cx - ft:width(t) // 2, cy - ft:height() // 2, t, ft, on and ui.WHITE or ui.BLACK)
    if o.marks and o.marks[d] then S.circle(cx, cy + r - 9, 4, on and ui.WHITE or ui.BLACK) end
  end
  return function(x, y)
    if x < o.x or x >= o.x + 7 * cw or y < y0 then return nil end
    local k = (y - y0) // ch * 7 + (x - o.x) // cw - lead + 1
    return k >= 1 and k <= n and d0 + k - 1 or nil
  end, y0 + ((lead + n + 6) // 7) * ch
end

function ui.calendar_popover(anchor)
  local t = gx.time.localtime()
  if not t or not gx.time.valid() then
    ui.toast(tr("The clock is not set yet (Settings > Language & time)"), 3000)
    return
  end
  local events = ui.calendar_events()
  local year, month = t.year, t.month
  local sel = dates.days(t.year, t.month, t.day)
  local P, W = 32, math.min(ui.W - 40, 720)
  local CH = 78
  local top = 150                                  -- the day, written out
  local grid = 84 + 46 + 6 * CH
  local H = top + grid + 3 * 52 + 110
  local hit, ov, rects = nil, nil, {}
  local function turn(d)
    month = month + d
    if month < 1 then month, year = 12, year - 1 elseif month > 12 then month, year = 1, year + 1 end
  end
  local function draw(r)
    S.rrect(r.x, r.y, r.w, r.h, 20, ui.WHITE)
    local x, y = r.x + P, r.y + 24
    S.text_ellipsis(x, y, dates.text(sel, "day"), ui.font(38, true), r.w - 2 * P)
    local y2 = y + ui.font(38, true):height() + 2
    local yd = sel - dates.days((dates.civil(sel)), 1, 1) + 1
    local diff = sel - dates.today()
    local sub = diff == 0 and gx.time.clock() or diff == 1 and tr("tomorrow") or diff == -1 and tr("yesterday") or
                diff > 0 and trn("in %s day", "in %s days", diff) or trn("%s day ago", "%s days ago", -diff)
    S.text_ellipsis(x, y2, trf("%s  ·  day %d of the year", sub, yd), ui.font(24), r.w - 2 * P, ui.DARK)
    S.fill(x, r.y + top - 10, r.w - 2 * P, 1, ui.LIGHT)
    -- month and arrows
    local my = r.y + top
    local fm, fa = ui.font(30, true), ui.font(48, true)
    local mt = dates.text({ year = year, month = month, day = 1 }, "month")
    S.text(r.x + (r.w - fm:width(mt)) // 2, my + (84 - fm:height()) // 2, mt, fm)
    S.text(x + 14, my + (84 - fa:height()) // 2, "‹", fa)
    S.text(r.x + r.w - P - 14 - fa:width("›"), my + (84 - fa:height()) // 2, "›", fa)
    rects.prev = { x = r.x, w = 170 } rects.next = { x = r.x + r.w - 170, w = 170 } rects.my = my
    hit = ui.draw_month{ x = x, y = my + 88, w = r.w - 2 * P, year = year, month = month, selected = sel, marks = events, cell_h = CH }
    -- what is planned
    local ey = my + grid + 4
    S.fill(x, ey - 6, r.w - 2 * P, 1, ui.LIGHT)
    local list = events[sel] or {}
    local f = ui.font(26)
    if #list == 0 then S.text_ellipsis(x, ey + 10, tr("Nothing planned"), f, r.w - 2 * P, ui.DARK) end
    for i = 1, math.min(3, #list) do
      local e = list[i]
      local when = e.minute >= 0 and ui.clock_text(e.minute) or tr("All day")
      if i == 3 and #list > 3 then S.text(x, ey + 10 + 2 * 52, trf("and %d more", #list - 2), f, ui.DARK) break end
      S.text(x, ey + 10 + (i - 1) * 52, when, ui.font(26, true))
      S.text_ellipsis(x + 150, ey + 10 + (i - 1) * 52, e.title, f, r.w - 2 * P - 150)
    end
    -- buttons
    local by = r.y + r.h - 100
    local fb = ui.font(26, true)
    rects.buttons = {}
    local has = gx.packages.get("org.glyphex.calendar")
    local bx = x
    for _, b in ipairs({ { tr("Today"), "today" }, { has and tr("Open the calendar") or tr("Get the Calendar app"), "open" } }) do
      local w = fb:width(b[1]) + 56
      S.rrect_outline(bx, by, w, 72, 36, 2, ui.BLACK)
      S.text(bx + 28, by + (72 - fb:height()) // 2, b[1], fb)
      rects.buttons[#rects.buttons + 1] = { x = bx, y = by, w = w, h = 72, id = b[2] }
      bx = bx + w + 18
    end
  end
  local function again() ov.draw(); ui.request_refresh("text") end
  ov = ui.popover{ anchor = anchor, w = W, h = H, draw = draw, on_tap = function(x, y)
    for _, b in ipairs(rects.buttons or {}) do
      if x >= b.x and x < b.x + b.w and y >= b.y - 8 and y < b.y + b.h + 8 then
        if b.id == "today" then
          year, month = t.year, t.month
          sel = dates.today()
          again()
          return true
        end
        ui.close_overlay(ov)
        if gx.packages.get("org.glyphex.calendar") then ui.launch("org.glyphex.calendar", "day " .. sel)
        else ui.launch("org.glyphex.store", "show org.glyphex.calendar") end
        return true
      end
    end
    if y >= rects.my and y < rects.my + 84 then
      if x < rects.prev.x + rects.prev.w then turn(-1); again() elseif x >= rects.next.x then turn(1); again() end
      return true
    end
    local d = hit and hit(x, y)
    if d then sel = d; again() end
    return true
  end }
  return ov
end
