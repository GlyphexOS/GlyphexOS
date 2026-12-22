--[[
Atrium: the Reading tab - your reading calendar, goals and statistics, from
the system's reading journal (see reading_stats.lua).

  Overview   today, streak, this week, your main goal, totals (week, month,
             year, all time), the books you are reading with the time left
  Calendar   the whole year, one square per day shaded by reading time, a mark
             on the days you finished a book; tap a day for its sessions, a
             month's name for the month
  Goals      reading goals (books, pages or hours in a year, books a month,
             minutes a day) with the pace you need and whether you are on track
  Stats      charts: last 30 days, months, time of day, weekdays; speed;
             your library (finished, reading, unread), authors, series; records
  Books      every book you read with its time, speed and time left
]]

local ui = require("ui")
local RS = require("reading_stats")
local S = gx.screen

local M = {}
local A
local st                       -- the loaded statistics
-- What they are about: everything, only text, or only comics. Comics have
-- their own speed and page counts (a page of pictures is not a page of text).
local WHAT = { { id = nil, label = tr("Everything") }, { id = "text", label = tr("Books") }, { id = "comic", label = tr("Comics and manga") } }
local what = 1
local function load_stats() return RS.load(WHAT[what].id) end
local panel_id = "overview"
local year_shown
local stats_page = 1
local PAD = 40

-- ---------------------------------------------------------------- drawing helpers

local function font(n, b) return ui.font(n, b) end

local function shade(sec)
  if not sec or sec < 60 then return nil end
  if sec < 15 * 60 then return 0xD8 end
  if sec < 30 * 60 then return 0xB0 end
  if sec < 60 * 60 then return 0x78 end
  if sec < 120 * 60 then return 0x40 end
  return 0x00
end

local function progress_bar(x, y, w, h, frac, expected)
  S.rrect_outline(x, y, w, h, h // 2, 2, ui.BLACK)
  local fw = math.floor((w - 6) * math.max(0, math.min(1, frac or 0)))
  if fw > 0 then S.rrect(x + 3, y + 3, math.max(fw, h - 6), h - 6, (h - 6) // 2, ui.BLACK) end
  if expected then
    local ex = x + 3 + math.floor((w - 6) * math.max(0, math.min(1, expected)))
    S.fill(ex - 2, y - 8, 4, h + 16, ui.DARK)
  end
end

local function card(x, y, w, h) S.rrect_outline(x, y, w, h, 20, 2, ui.BLACK) end

local function center_text(x, w, y, t, f, g) S.text(x + (w - f:width(t)) // 2, y, t, f, g) end

--- vertical bars: values[i], labels[i] (optional), highlight index
local function bars(x, y, w, h, values, labels, o)
  o = o or {}
  local n = #values
  local max = o.max or 0
  for _, v in ipairs(values) do if v > max then max = v end end
  local fl = font(o.label_size or 20)
  local lh = labels and (fl:height() + 6) or 0
  local top = o.value_labels and (fl:height() + 4) or 0
  local ch = h - lh - top
  local gap = o.gap or math.max(2, math.floor(w / n * 0.25))
  local bw = (w - gap * (n - 1)) / n
  S.fill(x, y + top + ch, w, 2, ui.BLACK)
  for i, v in ipairs(values) do
    local bx = math.floor(x + (i - 1) * (bw + gap))
    local bh = max > 0 and math.floor(ch * v / max) or 0
    if v > 0 and bh < 3 then bh = 3 end
    if bh > 0 then S.fill(bx, y + top + ch - bh, math.floor(bw), bh, (o.highlight == i) and ui.BLACK or (o.gray or ui.DARK)) end
    if o.value_labels and v > 0 and o.value_labels[i] then
      local t = o.value_labels[i]
      S.text(bx + (math.floor(bw) - fl:width(t)) // 2, y + top + ch - bh - fl:height() - 2, t, fl, ui.BLACK)
    end
    if labels and labels[i] and labels[i] ~= "" then
      S.text(bx + (math.floor(bw) - fl:width(labels[i])) // 2, y + top + ch + 6, labels[i], fl, o.highlight == i and ui.BLACK or ui.DARK)
    end
  end
end

local function status_chip(x, y, status)
  local names = { ahead = tr("Ahead"), on_track = tr("On track"), behind = tr("Behind"), done = tr("Done"), not_started = tr("Upcoming"),
                  over = tr("Ended"), today = tr("In progress") }
  local t = names[status] or status
  local f = font(22, true)
  local w = f:width(t) + 28
  local filled = status == "ahead" or status == "done" or status == "on_track"
  if filled then S.rrect(x - w, y, w, 40, 20, ui.BLACK) else S.rrect_outline(x - w, y, w, 40, 20, 2, ui.BLACK) end
  S.text(x - w + 14, y + (40 - f:height()) // 2, t, f, filled and ui.WHITE or ui.BLACK)
  return w
end

-- ---------------------------------------------------------------- detail screens

local function open_book_stats(path)
  local b = st:book(path)
  local bs = st:book_stats(path)
  local scr = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
  scr:add(ui.Header{ title = st:title(path), subtitle = b and b.author ~= "" and b.author or nil })
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local y = self.y + 30
    local f, fb, fs = font(28), font(28, true), font(22)
    local pct = math.floor((bs.progress or 0) * 100 + 0.5)
    S.text(PAD, y, (bs.status == "finished" and tr("Finished") or (trf("%s%% read", pct))), font(34, true))
    y = y + 56
    progress_bar(PAD, y, self.w - 2 * PAD, 30, bs.progress or 0)
    y = y + 70
    local rows = {
      { tr("Reading time"), RS.hm(bs.seconds) },
      { tr("Sessions"), tostring(bs.sessions) .. (bs.sessions > 0 and (trf("  ·  %s on average", RS.hm(bs.seconds / bs.sessions))) or "") },
      { tr("Days with this book"), tostring(bs.days or 0) },
      { tr("Pages turned"), RS.num(bs.pages or 0) .. (bs.total_pages and (trf(" of %s", RS.num(bs.total_pages))) or "") },
      { tr("Reading speed"), not bs.comic and (bs.wpm and trf("%d words a minute", math.floor(bs.wpm + 0.5)) or tr("after a few pages")) or
        bs.pages_per_hour and trf("%d pages an hour", math.floor(bs.pages_per_hour + 0.5)) or "—" },
      { tr("Longest session"), RS.hm(bs.longest or 0) },
      { tr("Started"), bs.first and RS.date_text(RS.day(bs.first), true) or "—" },
      { bs.finished_day and tr("Finished") or tr("Last read"), bs.finished_day and RS.date_text(bs.finished_day, true) or
        (bs.last and RS.date_text(RS.day(bs.last), true) or "—") },
    }
    if bs.days_taken then rows[#rows + 1] = { tr("Took"), RS.plural(bs.days_taken, "day") } end
    if bs.left and bs.status ~= "finished" then rows[#rows + 1] = { tr("Time left to finish"), trf("about %s", RS.hm(bs.left)) } end
    if bs.words and bs.words > 0 then rows[#rows + 1] = { tr("Words in the book"), RS.num(bs.words) } end
    for _, r in ipairs(rows) do
      S.text(PAD, y, r[1], f, ui.DARK)
      S.text(self.w - PAD - fb:width(r[2]), y, r[2], fb)
      y = y + 54
      S.fill(PAD, y - 12, self.w - 2 * PAD, 1, ui.LIGHT)
    end
    -- minutes per day for this book (the last 30 days it was read)
    local days = {}
    for d, x in pairs(st.days) do
      for _, s in ipairs(x.sessions) do if s.path == path then days[d] = (days[d] or 0) + s.seconds end end
    end
    local keys = {}
    for d in pairs(days) do keys[#keys + 1] = d end
    table.sort(keys)
    if #keys > 1 then
      y = y + 10
      S.text(PAD, y, tr("Minutes on each reading day"), fs, ui.DARK)
      local vals, labels = {}, {}
      for i = math.max(1, #keys - 29), #keys do
        vals[#vals + 1] = days[keys[i]] / 60
        local c = RS.civil_from_days(keys[i])
        labels[#labels + 1] = (#vals == 1 or i == #keys) and (c.day .. "/" .. c.month) or ""
      end
      bars(PAD, y + 36, self.w - 2 * PAD, math.min(260, self.y + self.h - y - 160), vals, labels)
    end
  end
  scr:add(Body{ x = 0, y = 112, w = ui.W, h = ui.H - 112 - 130 })
  if b then
    scr:add(ui.Button{ x = PAD, y = ui.H - 120, w = ui.W - 2 * PAD, h = 92, label = tr("Open the book"), style = "filled",
      on_tap = function() gx.books.open(path) end })
  end
  ui.push_screen(scr)
end

local function open_day(d)
  local x = st.days[d] or { seconds = 0, pages = 0, sessions = {}, finished = {} }
  local items = {}
  for _, p in ipairs(x.finished) do
    items[#items + 1] = { title = st:title(p), sub = tr("Finished this day"), icon = "check", fn = function() open_book_stats(p) end }
  end
  for _, s in ipairs(x.sessions) do
    local lt0, lt1 = gx.time.localtime(s.start), gx.time.localtime(s.finish)
    local when = lt0 and lt1 and string.format("%02d:%02d – %02d:%02d", lt0.hour, lt0.min, lt1.hour, lt1.min) or ""
    local prog = s.to > s.from and string.format(tr("  ·  %d%% to %d%%"), s.from // 100, s.to // 100) or ""
    items[#items + 1] = { title = st:title(s.path), sub = when .. "  ·  " .. RS.plural(s.pages, "page") .. prog,
      right = RS.hm(s.seconds), icon = "book", fn = function() open_book_stats(s.path) end }
  end
  local sub = RS.hm(x.seconds) .. "  ·  " .. RS.plural(x.pages, "page") .. "  ·  " .. RS.plural(#x.sessions, "session")
  ui.list_screen{ title = RS.date_text(d, true), subtitle = sub, items = items, item_h = 120,
    empty = tr("You did not read on this day.") }
end

local function open_month(y, m)
  local d0, d1 = st:month_range(y, m)
  local r = st:range(d0, d1)
  local scr = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
  local hdr = scr:add(ui.Header{ title = RS.MONTHS[m] .. " " .. y, actions = {
    { label = "‹", fn = function() ui.pop_screen(); local pm, py = m - 1, y; if pm < 1 then pm, py = 12, y - 1 end; open_month(py, pm) end },
    { label = "›", fn = function() ui.pop_screen(); local nm, ny = m + 1, y; if nm > 12 then nm, ny = 1, y + 1 end; open_month(ny, nm) end } } })
  local Cal = ui.class(ui.View)
  local cw = (ui.W - 2 * PAD) // 7
  local chh = 118
  local first_wd = (RS.weekday(d0) - require("dates").first_day()) % 7
  function Cal:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local fl = font(22, true)
    for i = 0, 6 do center_text(PAD + i * cw, cw, self.y + 10, RS.WD[(require("dates").first_day() + i) % 7 + 1], fl, ui.DARK) end
    local f, fs = font(26, true), font(20)
    for d = d0, d1 do
      local k = first_wd + (d - d0)
      local cx, cy = PAD + (k % 7) * cw, self.y + 50 + (k // 7) * chh
      local x = st.days[d]
      local g = shade(x and x.seconds)
      if g then S.rrect(cx + 4, cy + 4, cw - 8, chh - 8, 12, g) end
      if d == st.today then S.rrect_outline(cx + 2, cy + 2, cw - 4, chh - 4, 14, 4, ui.BLACK) end
      local c = RS.civil_from_days(d)
      local tc = (g and g < 0x90) and ui.WHITE or ui.BLACK
      S.text(cx + 14, cy + 12, tostring(c.day), f, tc)
      if x and x.seconds >= 60 then
        local t = RS.hm(x.seconds):gsub(" min", "m"):gsub(" h ", "h"):gsub(" h", "h")
        S.text(cx + (cw - fs:width(t)) // 2, cy + chh - 40, t, fs, tc)
      end
      if x and #x.finished > 0 then
        S.circle(cx + cw - 24, cy + 24, 12, tc == ui.WHITE and ui.WHITE or ui.BLACK)
      end
    end
  end
  function Cal:on_tap(x, y)
    local k = (y - self.y - 50) // chh * 7 + (x - PAD) // cw
    local d = d0 + k - first_wd
    if d >= d0 and d <= d1 and x >= PAD then open_day(d) end
  end
  local rows = math.ceil((first_wd + d1 - d0 + 1) / 7)
  local cal_h = 50 + rows * chh
  scr:add(Cal{ x = 0, y = 112, w = ui.W, h = cal_h })
  local Sum = ui.class(ui.View)
  function Sum:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f, fb = font(26), font(26, true)
    local y = self.y + 20
    local lines = {
      { tr("Reading time"), RS.hm(r.seconds) },
      { tr("Days read"), trf("%d of %d", r.days, r.ndays) },
      { tr("Average per reading day"), r.days > 0 and RS.hm(r.seconds / r.days) or "—" },
      { tr("Pages"), RS.num(r.pages) },
      { tr("Best day"), r.best_day and (RS.date_text(r.best_day) .. "  ·  " .. RS.hm(r.best)) or "—" },
    }
    local fin = st:finished_in(d0, d1)
    local titles = {}
    for _, f2 in ipairs(fin) do titles[#titles + 1] = st:title(f2.path) end
    lines[#lines + 1] = { tr("Books finished"), tostring(#fin) }
    for _, l in ipairs(lines) do
      S.text(PAD, y, l[1], f, ui.DARK)
      S.text(self.w - PAD - fb:width(l[2]), y, l[2], fb)
      y = y + 46
    end
    if #titles > 0 then
      S.text_wrap(PAD, y + 4, table.concat(titles, "  ·  "), font(24), self.w - 2 * PAD, 3, 4, ui.BLACK)
    end
  end
  scr:add(Sum{ x = 0, y = 112 + cal_h, w = ui.W, h = ui.H - 112 - cal_h })
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- goals editor

local function new_goal(on_done)
  local c = RS.civil_from_days(st.today)
  local kinds = {
    { id = "books_year", label = tr("Books in a year"), sub = trf("e.g. read 25 books in %s", c.year) },
    { id = "books_month", label = tr("Books every month") },
    { id = "minutes_day", label = tr("Minutes every day"), sub = tr("a daily habit") },
    { id = "pages_year", label = tr("Pages in a year") },
    { id = "hours_year", label = tr("Hours in a year") },
  }
  ui.choose{ title = tr("New goal"), options = kinds, on_choose = function(kind)
    local k = RS.GOAL_KINDS[kind]
    local defaults = { books_year = 25, books_month = 2, minutes_day = 30, pages_year = 6000, hours_year = 100 }
    local steps = { books_year = 1, books_month = 1, minutes_day = 5, pages_year = 500, hours_year = 10 }
    local maxs = { books_year = 500, books_month = 50, minutes_day = 600, pages_year = 200000, hours_year = 3000 }
    local state = { target = defaults[kind], year = c.year }
    local scr = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
    scr:add(ui.Header{ title = k.label })
    local Info = ui.class(ui.View)
    function Info:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local f = font(28)
      S.text(PAD, self.y + 40, tr("Target"), font(26, true), ui.DARK)
      if k.yearly then S.text(PAD, self.y + 250, tr("Year"), font(26, true), ui.DARK) end
      -- preview of what it means
      local g = { id = 0, kind = kind, target = state.target, year = state.year }
      local gs = st:goal_status(g)
      local y = self.y + (k.yearly and 470 or 260)
      S.text(PAD, y, RS.goal_label(g), font(32, true))
      y = y + 60
      for _, l in ipairs(gs.lines) do
        local n = f:lines(l, self.w - 2 * PAD, 4)
        S.text_wrap(PAD, y, l, f, self.w - 2 * PAD, 4, 4, ui.BLACK)
        y = y + n * (f:height() + 4) + 14
      end
    end
    -- the steppers lie over this view without being part of it: a change draws
    -- the whole screen (drawing this view alone wiped them out)
    scr:add(Info{ x = 0, y = 112, w = ui.W, h = ui.H - 112 - 140 })
    scr:add(ui.Stepper{ x = PAD, y = 112 + 90, w = ui.W - 2 * PAD, h = 100, value = state.target, min = steps[kind],
      max = maxs[kind], step = steps[kind], unit = k.unit, on_change = function(_, v) state.target = v; scr:redraw("text") end })
    if k.yearly then
      scr:add(ui.Stepper{ x = PAD, y = 112 + 300, w = ui.W - 2 * PAD, h = 100, value = state.year, min = c.year - 1,
        max = c.year + 5, step = 1, unit = "", on_change = function(_, v) state.year = v; scr:redraw("text") end })
    end
    scr:add(ui.Button{ x = PAD, y = ui.H - 124, w = ui.W - 2 * PAD, h = 96, label = tr("Save goal"), style = "filled",
      on_tap = function()
        RS.add_goal(kind, state.target, k.yearly and state.year or 0)
        ui.pop_screen()
        if on_done then on_done() end
      end })
    ui.push_screen(scr)
  end }
end

-- ---------------------------------------------------------------- panels

local Panel = ui.class(ui.View)

-- Overview -----------------------------------------------------------

local function overview_draw(self)
  local x0, y = PAD, self.y + 24
  local w = self.w - 2 * PAD
  local today = st.today
  local day = st:range(today, today)
  local cur, longest, _, read_today = st:streaks()
  -- today / streak cards
  local half = (w - 24) // 2
  card(x0, y, half, 200)
  S.text(x0 + 28, y + 22, tr("TODAY"), font(22, true), ui.DARK)
  S.text(x0 + 28, y + 60, RS.hm(day.seconds), font(56, true))
  local daily
  for _, g in ipairs(st.goals) do if g.kind == "minutes_day" then daily = g break end end
  if daily then
    local gs = st:goal_status(daily)
    progress_bar(x0 + 28, y + 140, half - 56, 26, gs.fraction)
    S.text(x0 + 28, y + 170, trf("goal %d min", daily.target), font(20), ui.DARK)
  else
    S.text(x0 + 28, y + 140, RS.plural(day.pages, "page") .. "  ·  " .. RS.plural(day.sessions, "session"), font(24), ui.DARK)
  end
  local sx = x0 + half + 24
  card(sx, y, half, 200)
  S.text(sx + 28, y + 22, tr("STREAK"), font(22, true), ui.DARK)
  S.text(sx + 28, y + 60, RS.plural(cur, "day"), font(56, true))
  S.text(sx + 28, y + 140, trf("Longest: %s", RS.plural(longest, "day")), font(24), ui.DARK)
  if cur > 0 and not read_today then S.text(sx + 28, y + 168, tr("Read today to keep it"), font(20), ui.DARK) end
  y = y + 224
  -- this week
  local w0 = st:week_start(today)
  local vals, labels = {}, {}
  for i = 0, 6 do
    local x = st.days[w0 + i]
    vals[#vals + 1] = x and x.seconds / 60 or 0
    labels[#labels + 1] = RS.WD[(require("dates").first_day() + i) % 7 + 1]
  end
  local wk = st:range(w0, w0 + 6)
  local lw = st:range(w0 - 7, w0 - 1)
  S.text(x0, y, tr("This week"), font(28, true))
  local cmp = ""
  if lw.seconds > 0 then
    local p = math.floor((wk.seconds - lw.seconds) * 100 / lw.seconds + 0.5)
    cmp = trf("  ·  %s%d%% vs last week", p >= 0 and "+" or "", p)
  end
  local t = RS.hm(wk.seconds) .. cmp
  S.text(x0 + w - font(24):width(t), y + 4, t, font(24), ui.DARK)
  local vl = {}
  for i, v in ipairs(vals) do vl[i] = v >= 1 and tostring(math.floor(v + 0.5)) or nil end
  bars(x0, y + 44, w, 190, vals, labels, { highlight = today - w0 + 1, value_labels = vl, gap = 24 })
  y = y + 260
  -- main goal
  local cy = RS.civil_from_days(today).year
  local main
  for _, g in ipairs(st.goals) do if g.kind == "books_year" and g.year == cy then main = g break end end
  if not main then for _, g in ipairs(st.goals) do if g.kind ~= "minutes_day" then main = g break end end end
  self.goal_rect = { y = y, h = 190 }
  card(x0, y, w, 190)
  if main then
    local gs = st:goal_status(main)
    S.text(x0 + 28, y + 20, RS.goal_label(main), font(28, true))
    status_chip(x0 + w - 24, y + 16, gs.status)
    progress_bar(x0 + 28, y + 76, w - 56, 34, gs.fraction, main.target > 0 and gs.expected and gs.expected / main.target or nil)
    local line = trf("%s of %s", gs.amount(gs.done), gs.amount(main.target))
    S.text(x0 + 28, y + 124, line, font(24, true))
    S.text_ellipsis(x0 + 28, y + 154, gs.lines[1] or "", font(22), w - 56, ui.DARK)
  else
    S.text(x0 + 28, y + 40, tr("No reading goal yet"), font(30, true))
    S.text(x0 + 28, y + 96, trf("Tap to set one, like 25 books in %s.", cy), font(24), ui.DARK)
  end
  y = y + 214
  -- totals
  local c = RS.civil_from_days(today)
  local m0 = RS.days_from_civil(c.year, c.month, 1)
  local y0 = RS.days_from_civil(c.year, 1, 1)
  local cols = {
    { tr("Week"), wk, #st:finished_in(w0, w0 + 6) },
    { tr("Month"), st:range(m0, today), #st:finished_in(m0, today) },
    { tr("Year"), st:range(y0, today), #st:finished_in(y0, today) },
    { tr("All time"), st:range(st.first_day or today, today), #st.finished },
  }
  local cw = w // 4
  local fh, fv, fs = font(22, true), font(30, true), font(22)
  for i, col in ipairs(cols) do
    local cx = x0 + (i - 1) * cw
    center_text(cx, cw, y, ui.upper(col[1]), fh, ui.DARK)
    center_text(cx, cw, y + 34, RS.hours(col[2].seconds), fv)
    center_text(cx, cw, y + 76, trf("%s pages", RS.num(col[2].pages)), fs, ui.DARK)
    center_text(cx, cw, y + 104, RS.plural(col[3], "book"), fs, ui.DARK)
    if i > 1 then S.fill(cx, y, 1, 130, ui.LIGHT) end
  end
  y = y + 150
  -- reading now
  local reading = {}
  for _, b in ipairs(st.books) do if b.status == "reading" then reading[#reading + 1] = b end end
  table.sort(reading, function(a, b) return (a.last_read or 0) > (b.last_read or 0) end)
  self.reading_rows = {}
  if #reading > 0 then
    S.text(x0, y, tr("Reading now"), font(28, true))
    y = y + 50
    for i = 1, math.min(#reading, 3) do
      if y + 80 > self.y + self.h then break end
      local b = reading[i]
      local bs = st:book_stats(b.path)
      S.text_ellipsis(x0, y, b.title ~= "" and b.title or st:title(b.path), font(26, true), w - 260)
      local right = bs.left and (trf("%s left", RS.hm(bs.left))) or (math.floor((b.progress or 0) * 100) .. "%")
      S.text(x0 + w - font(22):width(right), y + 4, right, font(22), ui.DARK)
      progress_bar(x0, y + 40, w, 18, b.progress or 0)
      self.reading_rows[#self.reading_rows + 1] = { y = y, h = 76, path = b.path }
      y = y + 80
    end
  end
end

local function overview_tap(self, x, y)
  local g = self.goal_rect
  if g and y >= g.y and y < g.y + g.h then
    if #st.goals == 0 then new_goal(function() M.refresh() end) else M.show_panel("goals") end
    return
  end
  for _, r in ipairs(self.reading_rows or {}) do
    if y >= r.y and y < r.y + r.h then open_book_stats(r.path) return end
  end
end

-- Calendar -----------------------------------------------------------

local CAL = { top = 84, mw = 0, mh = 0, cell = 38 }

local function calendar_draw(self)
  local y = year_shown
  local x0, w = PAD, self.w - 2 * PAD
  local d0, d1 = st:year_range(y)
  local r = st:range(d0, math.min(d1, st.today))
  local fin = #st:finished_in(d0, d1)
  -- year navigation and summary
  local fa, fy = font(44, true), font(36, true)
  S.text(x0, self.y + 14, "‹", fa)
  S.text(x0 + 50, self.y + 18, tostring(y), fy)
  S.text(x0 + 50 + fy:width(tostring(y)) + 18, self.y + 14, "›", fa)
  local sum = trf("%d days  ·  %s  ·  %s", r.days, RS.hours(r.seconds), RS.plural(fin, "book"))
  S.text(x0 + w - font(24):width(sum), self.y + 28, sum, font(24), ui.DARK)
  -- 12 months, 4 columns
  local cols = 4
  local gapx = 22
  local mw = (w - gapx * (cols - 1)) // cols
  local cell = mw // 7
  cell = math.min(cell, 33)
  local mh = 34 + 6 * cell + 14
  CAL.mw, CAL.mh, CAL.cell, CAL.gapx = mw, mh, cell, gapx
  local fm, fd = font(22, true), font(15)
  for m = 1, 12 do
    local col, row = (m - 1) % cols, (m - 1) // cols
    local mx, my = x0 + col * (mw + gapx), self.y + CAL.top + row * mh
    S.text(mx, my, RS.MONTHS[m], fm)
    local md0 = RS.days_from_civil(y, m, 1)
    local first = (RS.weekday(md0) - require("dates").first_day()) % 7
    local nd = RS.days_in_month(y, m)
    for k = 0, nd - 1 do
      local d = md0 + k
      local p = first + k
      local cx, cy = mx + (p % 7) * cell, my + 32 + (p // 7) * cell
      local x = st.days[d]
      local g = shade(x and x.seconds)
      if d > st.today then
        -- future: nothing
      elseif g then
        S.fill(cx + 2, cy + 2, cell - 4, cell - 4, g)
      else
        S.fill(cx + cell // 2 - 2, cy + cell // 2 - 2, 4, 4, ui.MID)
      end
      if x and #x.finished > 0 then
        -- a book finished: a ring
        S.circle(cx + cell // 2, cy + cell // 2, cell // 2 - 2, (g and g < 0x90) and ui.WHITE or ui.BLACK, 3)
      end
      if d == st.today then S.rect(cx, cy, cell, cell, 3, ui.BLACK) end
    end
  end
  -- legend
  local ly = self.y + CAL.top + 3 * mh + 4
  local fl = font(20)
  local lx = x0
  S.text(lx, ly + 4, tr("Less"), fl, ui.DARK)
  lx = lx + fl:width(tr("Less")) + 12
  for _, g in ipairs({ 0xD8, 0xB0, 0x78, 0x40, 0x00 }) do S.fill(lx, ly, 30, 30, g); lx = lx + 36 end
  S.text(lx + 6, ly + 4, tr("More"), fl, ui.DARK)
  lx = lx + 6 + fl:width(tr("More")) + 40
  S.circle(lx + 14, ly + 15, 13, ui.BLACK, 3)
  S.text(lx + 38, ly + 4, tr("book finished     tap a day or a month"), fl, ui.DARK)
  -- the year's months
  local by = ly + 60
  local h = self.y + self.h - by - 10
  if h > 120 then
    local months = st:months(y)
    local mv, ml, mvl = {}, {}, {}
    for m = 1, 12 do
      mv[m] = months[m].seconds / 3600
      ml[m] = RS.MON[m]
      mvl[m] = months[m].seconds >= 360 and (string.format("%.0f h", mv[m]) .. (months[m].finished > 0 and (" · " .. months[m].finished .. "b") or "")) or nil
    end
    bars(x0, by, w, h, mv, ml, { value_labels = mvl, label_size = 18,
      highlight = (y == RS.civil_from_days(st.today).year) and RS.civil_from_days(st.today).month or nil })
  end
end

local function calendar_tap(self, x, y)
  if y < self.y + CAL.top then
    if x < PAD + 50 then year_shown = year_shown - 1; self:redraw("text")
    elseif x < PAD + 260 then year_shown = year_shown + 1; self:redraw("text") end
    return
  end
  local cols = 4
  local col = (x - PAD) // (CAL.mw + CAL.gapx)
  local row = (y - self.y - CAL.top) // CAL.mh
  if col < 0 or col >= cols or row < 0 or row > 2 then return end
  local m = row * cols + col + 1
  local mx, my = PAD + col * (CAL.mw + CAL.gapx), self.y + CAL.top + row * CAL.mh
  if y < my + 32 then open_month(year_shown, m) return end
  local md0 = RS.days_from_civil(year_shown, m, 1)
  local first = (RS.weekday(md0) - require("dates").first_day()) % 7
  local p = ((y - my - 32) // CAL.cell) * 7 + (x - mx) // CAL.cell
  local k = p - first
  if k >= 0 and k < RS.days_in_month(year_shown, m) then open_day(md0 + k) end
end

-- Goals --------------------------------------------------------------

local function goals_draw(self)
  local x0, w = PAD, self.w - 2 * PAD
  local y = self.y + 20
  self.rows = {}
  if #st.goals == 0 then
    S.text_wrap(x0, y + 40, tr("Set yourself a goal: a number of books, pages or hours in a year, books every month or minutes every day. GlyphexOS works out the pace you need and tells you whether you are on track."),
      font(28), w, 6, 6, ui.DARK)
  end
  local f, fs = font(24), font(22)
  local cy = RS.civil_from_days(st.today).year
  local function rank(g)
    if g.kind == "minutes_day" or g.kind == "books_month" then return 1 end
    if g.year == cy then return 0 end
    return g.year > cy and 2 or 3
  end
  local goals = {}
  for _, g in ipairs(st.goals) do goals[#goals + 1] = g end
  table.sort(goals, function(a, b) if rank(a) ~= rank(b) then return rank(a) < rank(b) end return a.id < b.id end)
  for i, g in ipairs(goals) do
    local gs = st:goal_status(g)
    local lines = gs.lines
    local nl = 0
    for _, l in ipairs(lines) do nl = nl + fs:lines(l, w - 56, 3) end
    local h = 150 + nl * (fs:height() + 6) + 6
    if y + h > self.y + self.h - 120 then break end
    card(x0, y, w, h)
    S.text(x0 + 28, y + 20, RS.goal_label(g), font(28, true))
    status_chip(x0 + w - 24, y + 16, gs.status)
    progress_bar(x0 + 28, y + 76, w - 56, 30, gs.fraction,
      gs.expected and g.target > 0 and gs.expected / g.target or nil)
    S.text(x0 + 28, y + 114, trf("%s of %s  (%d%%)", gs.amount(gs.done), gs.amount(g.target),
      math.floor(100 * gs.done / g.target)), font(22, true))
    local ly = y + 150
    for _, l in ipairs(lines) do
      local n = fs:lines(l, w - 56, 3)
      S.text_wrap(x0 + 28, ly, l, fs, w - 56, 3, 6, ui.DARK)
      ly = ly + n * (fs:height() + 6)
    end
    self.rows[#self.rows + 1] = { y = y, h = h, goal = g, status = gs }
    y = y + h + 20
  end
  self.add_y = self.y + self.h - 110
  S.rrect(x0, self.add_y, w, 90, 45, ui.BLACK)
  center_text(x0, w, self.add_y + (90 - font(28, true):height()) // 2, tr("New goal"), font(28, true), ui.WHITE)
end

local function goals_tap(self, x, y)
  if self.add_y and y >= self.add_y then new_goal(function() M.refresh() end) return end
  for _, r in ipairs(self.rows or {}) do
    if y >= r.y and y < r.y + r.h then
      local g, gs = r.goal, r.status
      ui.dialog{ title = RS.goal_label(g), text = table.concat(gs.lines, "\n\n"),
        buttons = { { label = tr("Delete"), on_tap = function()
          ui.confirm{ title = tr("Delete this goal?"), ok = tr("Delete"), on_ok = function() RS.remove_goal(g.id); M.refresh() end }
        end }, { label = tr("OK") } } }
      return
    end
  end
end

-- Stats --------------------------------------------------------------

local STATS_PAGES = 4

local function stats_draw(self)
  local x0, w = PAD, self.w - 2 * PAD
  local y = self.y + 20
  local today = st.today
  local fh, f, fb, fs = font(28, true), font(24), font(24, true), font(22)
  local function row(label, value)
    S.text(x0, y, label, f, ui.DARK)
    S.text(x0 + w - fb:width(value), y, value, fb)
    y = y + 44
  end
  if stats_page == 1 then
    S.text(x0, y, tr("Last 30 days"), fh)
    local r30 = st:range(today - 29, today)
    local t = trf("%s  ·  %s days", RS.hm(r30.seconds), r30.days)
    S.text(x0 + w - fs:width(t), y + 4, t, fs, ui.DARK)
    local vals, labels = {}, {}
    for d = today - 29, today do
      local x = st.days[d]
      vals[#vals + 1] = x and x.seconds / 60 or 0
      local c = RS.civil_from_days(d)
      labels[#labels + 1] = (c.day == 1 or d == today - 29 or d == today) and (c.day .. "/" .. c.month) or ""
    end
    bars(x0, y + 44, w, 250, vals, labels, { highlight = 30 })
    y = y + 320
    local cy = RS.civil_from_days(today).year
    S.text(x0, y, trf("Hours by month, %s", cy), fh)
    local months = st:months(cy)
    local mv, ml, mvl = {}, {}, {}
    for m = 1, 12 do
      mv[m] = months[m].seconds / 3600
      ml[m] = RS.MON[m]:sub(1, 1)
      mvl[m] = months[m].seconds >= 360 and string.format("%.0f", mv[m]) or nil
    end
    bars(x0, y + 44, w, 240, mv, ml, { highlight = RS.civil_from_days(today).month, value_labels = mvl })
    y = y + 310
    S.text(x0, y, tr("Books finished by month"), fh)
    local bv, bvl = {}, {}
    for m = 1, 12 do bv[m] = months[m].finished; bvl[m] = bv[m] > 0 and tostring(bv[m]) or nil end
    bars(x0, y + 44, w, 180, bv, ml, { value_labels = bvl, gray = ui.MID })
  elseif stats_page == 2 then
    S.text(x0, y, tr("When you read"), fh)
    local hv, hl = {}, {}
    for h = 0, 23 do hv[#hv + 1] = st.hours[h] / 60; hl[#hl + 1] = (h % 6 == 0) and tostring(h) or "" end
    local best_h, best_v = 0, -1
    for h = 0, 23 do if st.hours[h] > best_v then best_h, best_v = h, st.hours[h] end end
    bars(x0, y + 44, w, 220, hv, hl, { highlight = best_h + 1 })
    y = y + 290
    S.text(x0, y, tr("Weekdays"), fh)
    local wv, wl = {}, {}
    local best_w, bw = 1, -1
    for i = 0, 6 do
      local wd = (require("dates").first_day() + i) % 7
      wv[#wv + 1] = st.weekdays[wd] / 3600
      wl[#wl + 1] = RS.WD[wd + 1]
      if st.weekdays[wd] > bw then bw, best_w = st.weekdays[wd], i + 1 end
    end
    bars(x0, y + 44, w, 200, wv, wl, { highlight = best_w, gap = 30 })
    y = y + 270
    local n = #st.sessions
    local total = 0
    for _, s in ipairs(st.sessions) do total = total + s.seconds end
    if best_v > 0 then row(tr("Favourite time"), string.format("%02d:00 – %02d:00", best_h, (best_h + 1) % 24)) end
    if bw > 0 then row(tr("Favourite day"), RS.WEEKDAYS[(require("dates").first_day() + best_w - 1) % 7 + 1]) end
    if WHAT[what].id ~= "comic" then
      local wpm = st:wpm()
      row(tr("Reading speed, books"), wpm and trf("%d words a minute", math.floor(wpm + 0.5)) or tr("after a few pages"))
    end
    if WHAT[what].id ~= "text" then
      local spp = st:speed(true)
      row(tr("Reading speed, comics"), spp and trf("%d pages an hour  ·  %d s a page", math.floor(3600 / spp + 0.5), math.floor(spp + 0.5)) or "—")
    end
    row(tr("Sessions"), RS.num(n) .. (n > 0 and (trf("  ·  %s on average", RS.hm(total / n))) or ""))
    local avg_book = st:avg_book_seconds()
    row(tr("Average book"), avg_book and RS.hours(avg_book) or "—")
    local cy = RS.civil_from_days(today).year
    local y0 = RS.days_from_civil(cy, 1, 1)
    local yr = st:range(y0, today)
    row(tr("Average a day this year"), RS.hm(yr.seconds / (today - y0 + 1)))
    row(tr("Days read this year"), trf("%d of %d (%d%%)", yr.days, today - y0 + 1, math.floor(100 * yr.days / (today - y0 + 1))))
  elseif stats_page == 3 then
    local lib = st:library()
    S.text(x0, y, tr("Your library"), fh)
    y = y + 50
    local total = math.max(1, lib.total)
    local segs = { { lib.finished or 0, ui.BLACK, tr("Finished") }, { lib.reading or 0, ui.MID, tr("Reading") }, { lib.new or 0, ui.LIGHT, tr("Unread") } }
    local bx = x0
    for _, sg in ipairs(segs) do
      local sw = math.floor(w * sg[1] / total)
      if sw > 0 then S.fill(bx, y, sw, 48, sg[2]) end
      bx = bx + sw
    end
    S.rect(x0, y, w, 48, 2, ui.BLACK)
    y = y + 66
    for _, sg in ipairs(segs) do
      S.fill(x0, y + 6, 24, 24, sg[2]); S.rect(x0, y + 6, 24, 24, 1, ui.BLACK)
      S.text(x0 + 40, y, sg[3], f)
      local v = string.format("%d  (%d%%)", sg[1], math.floor(100 * sg[1] / total + 0.5))
      S.text(x0 + w - fb:width(v), y, v, fb)
      y = y + 44
    end
    row(tr("Books in the library"), tostring(lib.total))
    y = y + 10
    S.text(x0, y, tr("By kind"), fh); y = y + 48
    local names = { book = tr("Books"), comic = tr("Comics"), manga = tr("Manga"), document = tr("Documents") }
    for k, v in pairs(lib.kinds) do row(names[k] or k, trf("%d finished of %d", v.finished, v.total)) end
    y = y + 10
    S.text(x0, y, tr("Authors you read most"), fh); y = y + 48
    local al = {}
    for a, v in pairs(lib.authors) do if v.finished > 0 or v.seconds > 0 then al[#al + 1] = { a = a, v = v } end end
    table.sort(al, function(p, q) if p.v.seconds ~= q.v.seconds then return p.v.seconds > q.v.seconds end return p.a < q.a end)
    for i = 1, math.min(5, #al) do
      if y + 44 > self.y + self.h - 230 then break end
      row(al[i].a, trf("%s  ·  %d of %d read", RS.hm(al[i].v.seconds), al[i].v.finished, al[i].v.total))
    end
    if #al == 0 then S.text(x0, y, "—", f, ui.DARK); y = y + 44 end
    y = y + 10
    local sl = {}
    for s, v in pairs(lib.series) do if v.finished > 0 then sl[#sl + 1] = { s = s, v = v } end end
    table.sort(sl, function(p, q) return p.v.finished / p.v.total > q.v.finished / q.v.total end)
    if #sl > 0 and y + 100 < self.y + self.h then
      S.text(x0, y, tr("Series"), fh); y = y + 48
      for i = 1, math.min(3, #sl) do
        if y + 44 > self.y + self.h - 80 then break end
        row(sl[i].s, trf("%d of %d", sl[i].v.finished, sl[i].v.total))
      end
    end
  else
    local rec = st:records()
    local cur, longest, best_end = st:streaks()
    S.text(x0, y, tr("Records"), fh)
    y = y + 56
    row(tr("Longest session"), rec.longest_session > 0 and (RS.hm(rec.longest_session) ..
      (rec.longest_session_at and ("  ·  " .. RS.date_text(rec.longest_session_at.day, true)) or "")) or "—")
    row(tr("Most reading in a day"), rec.best_day and (RS.hm(rec.best_day_seconds) .. "  ·  " .. RS.date_text(rec.best_day, true)) or "—")
    row(tr("Most pages in a day"), rec.most_pages_day and (RS.num(rec.most_pages) .. "  ·  " .. RS.date_text(rec.most_pages_day, true)) or "—")
    row(tr("Best month"), rec.best_month and (RS.hours(rec.best_month_seconds) .. "  ·  " .. RS.MONTHS[rec.best_month % 100] .. " " .. rec.best_month // 100) or "—")
    row(tr("Longest streak"), longest > 0 and (RS.plural(longest, "day") .. (best_end and (trf("  ·  until %s", RS.date_text(best_end, true))) or "")) or "—")
    row(tr("Current streak"), RS.plural(cur, "day"))
    row(tr("Fastest book"), rec.fastest and (st:title(rec.fastest.path):sub(1, 28) .. "  ·  " .. RS.plural(rec.fastest.days, "day")) or "—")
    y = y + 20
    S.text(x0, y, tr("All time"), fh)
    y = y + 56
    local all = st:range(st.first_day or today, today)
    row(tr("Reading time"), RS.hours(all.seconds))
    row(tr("Pages"), RS.num(all.pages))
    row(tr("Books finished"), tostring(#st.finished))
    row(tr("Reading days"), tostring(all.days))
    row(tr("Average per reading day"), all.days > 0 and RS.hm(all.seconds / all.days) or "—")
    row(tr("Since"), st.first_day and RS.date_text(st.first_day, true) or "—")
  end
  -- page footer
  local fy = self.y + self.h - 56
  local t = string.format("%d / %d", stats_page, STATS_PAGES)
  center_text(0, self.w, fy + 10, t, font(24), ui.DARK)
  local fa = font(44, true)
  if stats_page > 1 then S.text(PAD, fy, "‹", fa) end
  if stats_page < STATS_PAGES then S.text(self.w - PAD - fa:width("›"), fy, "›", fa) end
end

local function stats_flip(self, d)
  local p = math.max(1, math.min(STATS_PAGES, stats_page + d))
  if p ~= stats_page then stats_page = p; self:redraw("text") end
end

local function stats_tap(self, x, y)
  if y > self.y + self.h - 80 then
    if x < self.w // 3 then stats_flip(self, -1) elseif x > self.w * 2 // 3 then stats_flip(self, 1) end
  end
end

-- Books --------------------------------------------------------------

local function book_items()
  local items = {}
  local reading = {}
  for _, b in ipairs(st.books) do if b.status == "reading" then reading[#reading + 1] = b end end
  table.sort(reading, function(a, b) return (a.last_read or 0) > (b.last_read or 0) end)
  for _, b in ipairs(reading) do
    local bs = st:book_stats(b.path)
    items[#items + 1] = { title = b.title ~= "" and b.title or st:title(b.path),
      sub = trf("%d%%  ·  %s read%s", math.floor((b.progress or 0) * 100), RS.hm(bs.seconds),
        bs.left and (trf("  ·  about %s left", RS.hm(bs.left))) or ""),
      right = tr("reading"), fn = function() open_book_stats(b.path) end }
  end
  for i = #st.finished, 1, -1 do
    local f = st.finished[i]
    local bs = st:book_stats(f.path)
    items[#items + 1] = { title = st:title(f.path),
      sub = RS.date_text(f.day, true) .. (bs.seconds > 0 and ("  ·  " .. RS.hm(bs.seconds)) or "") ..
        (bs.days_taken and ("  ·  " .. RS.plural(bs.days_taken, "day")) or ""),
      right = tr("finished"), fn = function() open_book_stats(f.path) end }
  end
  return items
end

-- ---------------------------------------------------------------- the tab

local PANELS = {
  { id = "overview", label = tr("Overview") },
  { id = "calendar", label = tr("Calendar") },
  { id = "goals", label = tr("Goals") },
  { id = "stats", label = tr("Stats") },
  { id = "books", label = tr("Books") },
}

local Seg = ui.class(ui.View)
function Seg:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f = font(24, true)
  local w = (self.w - 2 * PAD) // #PANELS
  for i, p in ipairs(PANELS) do
    local x = PAD + (i - 1) * w
    if p.id == panel_id then S.rrect(x + 4, self.y + 14, w - 8, 58, 29, ui.BLACK)
    else S.rrect_outline(x + 4, self.y + 14, w - 8, 58, 29, 2, ui.BLACK) end
    center_text(x, w, self.y + 14 + (58 - f:height()) // 2, p.label, f, p.id == panel_id and ui.WHITE or ui.BLACK)
  end
end
function Seg:on_tap(x)
  local w = (self.w - 2 * PAD) // #PANELS
  local i = math.max(1, math.min(#PANELS, (x - PAD) // w + 1))
  if PANELS[i].id ~= panel_id then M.show_panel(PANELS[i].id) end
end

local function make_panel(rect)
  if panel_id == "books" then
    local p = ui.Pager{ x = rect.x, y = rect.y, w = rect.w, h = rect.h, item_h = 116, items = book_items(),
      draw_item = function(_, it, x, y, w, h) ui.draw_list_row(it, x, y, w, h) end }
    p.on_item = function(_, it) if it.fn then it.fn() end end
    if #p.items == 0 then
      local E = ui.class(ui.View)
      function E:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        S.text_wrap(PAD, self.y + 60, tr("The books you read and finish appear here with their reading time."), font(28),
          self.w - 2 * PAD, 4, 6, ui.DARK)
      end
      return E{ x = rect.x, y = rect.y, w = rect.w, h = rect.h }
    end
    return p
  end
  local v = Panel{ x = rect.x, y = rect.y, w = rect.w, h = rect.h }
  local draws = { overview = overview_draw, calendar = calendar_draw, goals = goals_draw, stats = stats_draw }
  local taps = { overview = overview_tap, calendar = calendar_tap, goals = goals_tap, stats = stats_tap }
  function v:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    draws[panel_id](self)
  end
  function v:on_tap(x, y) taps[panel_id](self, x, y) end
  function v:on_swipe(dir)
    if panel_id == "stats" then stats_flip(self, (dir == "left" or dir == "up") and 1 or -1)
    elseif panel_id == "calendar" then
      year_shown = year_shown + ((dir == "left" or dir == "up") and 1 or -1)
      self:redraw("text")
    end
  end
  return v
end

-- Everything / Books / Comics
local Filter = ui.class(ui.View)
function Filter:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f, fb = font(24), font(24, true)
  local x = PAD + 6
  self.zones = {}
  for i, w in ipairs(WHAT) do
    local on = i == what
    local tw = (on and fb or f):width(w.label)
    S.text(x, self.y + (self.h - f:height()) // 2, w.label, on and fb or f, on and ui.BLACK or ui.DARK)
    if on then S.fill(x, self.y + self.h - 8, tw, 4, ui.BLACK) end
    self.zones[i] = { x = x - 18, w = tw + 36 }
    x = x + tw + 48
  end
end
function Filter:on_tap(x)
  for i, z in ipairs(self.zones or {}) do
    if x >= z.x and x < z.x + z.w and i ~= what then
      what = i
      M.refresh()
      return
    end
  end
end

local root, seg, filter, panel
local SEG_H, FILTER_H = 88, 52

function M.show_panel(id)
  panel_id = id
  root:clear_children()
  root:add(seg)
  root:add(filter)
  panel = root:add(make_panel{ x = 0, y = A.CONTENT.y + SEG_H + FILTER_H, w = A.CONTENT.w, h = A.CONTENT.h - SEG_H - FILTER_H })
  root:draw()
  ui.request_refresh("full")
end

function M.refresh()
  st = load_stats()
  if not year_shown then year_shown = RS.civil_from_days(st.today).year end
  if root then M.show_panel(panel_id) end
end

function M.show(a)
  A = a
  st = load_stats()
  if not year_shown then year_shown = RS.civil_from_days(st.today).year end
  root = ui.View{ x = A.CONTENT.x, y = A.CONTENT.y, w = A.CONTENT.w, h = A.CONTENT.h, bg = ui.WHITE }
  seg = root:add(Seg{ x = 0, y = A.CONTENT.y, w = A.CONTENT.w, h = SEG_H })
  filter = root:add(Filter{ x = 0, y = A.CONTENT.y + SEG_H - 8, w = A.CONTENT.w, h = FILTER_H })
  panel = root:add(make_panel{ x = 0, y = A.CONTENT.y + SEG_H + FILTER_H, w = A.CONTENT.w, h = A.CONTENT.h - SEG_H - FILTER_H })
  A.set_content(root, tr("Reading"))
end

function M.on_reselect()
  panel_id = "overview"
  M.refresh()
end

function M.on_resume() M.refresh() end
function M.on_library() st = load_stats() end

return M
