--[[
GlyphexOS reading statistics: the numbers behind the reading calendar, goals
and statistics screens (Atrium's Reading tab uses it; any home manager or app
can: local RS = require("reading_stats")).

Data: the system's reading journal (gx.books.journal: one entry per reading
session with active time, pages turned and progress, and "finished" marks)
and the library (gx.books.list: status, progress, pages). Books finished
before the journal existed count on the day they were last read.

  local st = RS.load()          -- reads everything once (cheap: a few ms per 1000 sessions)
  st.days[daynum]               -- { seconds, pages, sessions = {...}, finished = {path...} }
  RS.day(t) / RS.date(daynum)   -- local day number <-> {year, month, day}
  st:range(d0, d1)              -- totals for days d0..d1
  st:streaks()                  -- current, longest (days with reading)
  st:goal_status(goal)          -- progress and pace of a goal (see below)

Goals (~/.local/share/glyphex/goals.tsv): kinds
  books_year   read N books in a year         pages_year   read N pages in a year
  hours_year   read N hours in a year         minutes_day  read N minutes every day
  books_month  read N books every month
]]

local RS = {}
local STATE = (gx.paths and gx.paths.home or "/home/reader") .. "/.local/share/glyphex"
local GOALS_FILE = STATE .. "/goals.tsv"
local MIN_DAY = 60            -- a day counts as a "reading day" from one minute on

-- ---------------------------------------------------------------- calendar maths

-- days since 1970-01-01 of a civil date (proleptic Gregorian)
function RS.days_from_civil(y, m, d)
  y = m <= 2 and y - 1 or y
  local era = (y >= 0 and y or y - 399) // 400
  local yoe = y - era * 400
  local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + d - 1
  local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
  return era * 146097 + doe - 719468
end

function RS.civil_from_days(z)
  z = z + 719468
  local era = (z >= 0 and z or z - 146096) // 146097
  local doe = z - era * 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local y = yoe + era * 400
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local d = doy - (153 * mp + 2) // 5 + 1
  local m = mp + (mp < 10 and 3 or -9)
  return { year = m <= 2 and y + 1 or y, month = m, day = d }
end

function RS.weekday(daynum) return (daynum + 4) % 7 end      -- 0 = Sunday (1970-01-01 was a Thursday)
function RS.is_leap(y) return (y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0 end
function RS.days_in_year(y) return RS.is_leap(y) and 366 or 365 end
function RS.days_in_month(y, m)
  local t = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }
  return (m == 2 and RS.is_leap(y)) and 29 or t[m]
end

RS.MONTHS = { tr("January"), tr("February"), tr("March"), tr("April"), tr("May"), tr("June"), tr("July"), tr("August"), tr("September"), tr("October"),
              tr("November"), tr("December") }
RS.MON = { tr("Jan"), tr("Feb"), tr("Mar"), tr("Apr"), tr("May"), tr("Jun"), tr("Jul"), tr("Aug"), tr("Sep"), tr("Oct"), tr("Nov"), tr("Dec") }
RS.WEEKDAYS = { tr("Sunday"), tr("Monday"), tr("Tuesday"), tr("Wednesday"), tr("Thursday"), tr("Friday"), tr("Saturday") }
RS.WD = { tr("Sun"), tr("Mon"), tr("Tue"), tr("Wed"), tr("Thu"), tr("Fri"), tr("Sat") }

local day_cache = {}
--- local day number of a UTC time (and the local hour)
function RS.day(t)
  local k = t // 60
  local c = day_cache[k]
  if c then return c[1], c[2] end
  local lt = gx.time.localtime(t)
  local d, h
  if lt then d, h = RS.days_from_civil(lt.year, lt.month, lt.day), lt.hour
  else d, h = t // 86400, (t // 3600) % 24 end
  day_cache[k] = { d, h }
  return d, h
end

function RS.date(daynum) return RS.civil_from_days(daynum) end

function RS.today()
  local now = gx.time.now()
  return RS.day(now), now
end

function RS.date_text(daynum, with_year)
  local c = RS.civil_from_days(daynum)
  local s = RS.WD[RS.weekday(daynum) + 1] .. " " .. c.day .. " " .. RS.MON[c.month]
  return with_year and (s .. " " .. c.year) or s
end

-- ---------------------------------------------------------------- formatting

function RS.hm(sec)
  sec = math.floor(sec or 0)
  if sec < 60 then return sec > 0 and tr("<1 min") or tr("0 min") end
  local m = sec // 60
  if m < 60 then return trf("%s min", m) end
  local h, mm = m // 60, m % 60
  return mm == 0 and trf("%d h", h) or trf("%d h %02d", h, mm)
end

function RS.hours(sec)
  local h = (sec or 0) / 3600
  if h >= 100 then return trf("%d h", math.floor(h + 0.5)) end
  return trf("%.1f h", h)
end

function RS.num(n)
  local s = tostring(math.floor(n + 0.5))
  local out = s:reverse():gsub("(%d%d%d)", "%1,"):reverse()
  return (out:gsub("^,", ""))
end

local COUNT = {
  page = function(n) return trn("%s page", "%s pages", n) end,
  session = function(n) return trn("%s session", "%s sessions", n) end,
  day = function(n) return trn("%s day", "%s days", n) end,
  book = function(n) return trn("%s book", "%s books", n) end,
  hour = function(n) return trn("%s hour", "%s hours", n) end,
}
--- RS.plural(3, "page") -> "3 pages", in the user's language
function RS.plural(n, what)
  n = math.tointeger(n) or math.floor(n + 0.5)
  return COUNT[what](n)
end

-- ---------------------------------------------------------------- loading

local Stats = {}
Stats.__index = Stats

--- Comics and manga are pages to look at, everything else is text to read.
function RS.is_comic(path, b)
  if b then return b.kind == "comic" or b.manga == true end
  return path:lower():match("%.cb[zr7t]$") ~= nil
end

--- RS.load([what]): everything, or only "text" (books, documents) or "comic".
function RS.load(what)
  local st = setmetatable({ days = {}, books = {}, by_path = {}, finished = {}, sessions = {}, hours = {},
                            weekdays = {}, first_day = nil, what = what }, Stats)
  local function wanted(path, b)
    return not what or (what == "comic") == RS.is_comic(path, b)
  end
  for h = 0, 23 do st.hours[h] = 0 end
  for w = 0, 6 do st.weekdays[w] = 0 end
  local today = RS.today()
  st.today = today
  for _, b in ipairs(gx.books.list() or {}) do
    if wanted(b.path, b) then st.books[#st.books + 1] = b end
    st.by_path[b.path] = b
  end
  local function day(d)
    local x = st.days[d]
    if not x then x = { seconds = 0, pages = 0, sessions = {}, finished = {} }; st.days[d] = x end
    return x
  end
  local per_book = {}
  st.per_book = per_book
  local function pb(path)
    local x = per_book[path]
    if not x then
      x = { seconds = 0, pages = 0, sessions = 0, progress = 0, first = nil, last = nil, days = {}, ndays = 0, longest = 0,
            words = 0, word_seconds = 0, mpages = 0, mseconds = 0 }
      per_book[path] = x
    end
    return x
  end
  local finished_seen = {}
  for _, e in ipairs(gx.books.journal() or {}) do
    if not wanted(e.path, st.by_path[e.path]) then
    elseif e.kind == "session" then
      local d, h = RS.day(e.start)
      local x = day(d)
      x.seconds = x.seconds + e.seconds
      x.pages = x.pages + e.pages
      x.sessions[#x.sessions + 1] = e
      st.sessions[#st.sessions + 1] = e
      e.day, e.hour = d, h
      st.hours[h] = st.hours[h] + e.seconds
      st.weekdays[RS.weekday(d)] = st.weekdays[RS.weekday(d)] + e.seconds
      if not st.first_day or d < st.first_day then st.first_day = d end
      local b = pb(e.path)
      b.seconds = b.seconds + e.seconds
      b.pages = b.pages + e.pages
      b.sessions = b.sessions + 1
      if e.measured then                       -- skipped pages are not in these
        b.words, b.word_seconds = b.words + (e.words or 0), b.word_seconds + (e.word_seconds or 0)
        b.mpages, b.mseconds = b.mpages + e.pages, b.mseconds + e.seconds
      end
      if e.to > e.from then b.progress = b.progress + (e.to - e.from) end
      b.first = b.first and math.min(b.first, e.start) or e.start
      b.last = b.last and math.max(b.last, e.finish) or e.finish
      if not b.days[d] then b.days[d] = true; b.ndays = b.ndays + 1 end
      if e.seconds > b.longest then b.longest = e.seconds end
    elseif e.kind == "finished" then
      local d = RS.day(e.start)
      finished_seen[e.path] = d          -- the last "finished" mark wins (re-reads count again below)
      st.finished[#st.finished + 1] = { path = e.path, day = d, time = e.start }
      day(d).finished[#day(d).finished + 1] = e.path
    end
  end
  -- books marked finished before the journal knew about them
  for _, b in ipairs(st.books) do
    if b.status == "finished" and not finished_seen[b.path] and (b.last_read or 0) > 0 then
      local d = RS.day(b.last_read)
      st.finished[#st.finished + 1] = { path = b.path, day = d, time = b.last_read, approximate = true }
      day(d).finished[#day(d).finished + 1] = b.path
    end
  end
  table.sort(st.finished, function(a, b) return a.time < b.time end)
  st.goals = RS.goals()
  return st
end

function Stats:title(path)
  local b = self.by_path[path]
  if b then return b.title ~= "" and b.title or path:match("([^/]+)$") end
  return (path:match("([^/]+)$") or path):gsub("%.%w+$", "")
end

function Stats:book(path) return self.by_path[path] end

-- ---------------------------------------------------------------- totals

--- totals for days d0..d1 (inclusive)
function Stats:range(d0, d1)
  local r = { seconds = 0, pages = 0, sessions = 0, days = 0, finished = 0, longest = 0, best_day = nil, best = 0,
              books = {}, nbooks = 0 }
  for d = d0, d1 do
    local x = self.days[d]
    if x then
      r.seconds = r.seconds + x.seconds
      r.pages = r.pages + x.pages
      r.sessions = r.sessions + #x.sessions
      r.finished = r.finished + #x.finished
      if x.seconds >= MIN_DAY then r.days = r.days + 1 end
      if x.seconds > r.best then r.best, r.best_day = x.seconds, d end
      for _, s in ipairs(x.sessions) do
        if s.seconds > r.longest then r.longest = s.seconds end
        if not r.books[s.path] then r.books[s.path] = true; r.nbooks = r.nbooks + 1 end
      end
    end
  end
  r.ndays = d1 - d0 + 1
  return r
end

function Stats:year_range(y) return RS.days_from_civil(y, 1, 1), RS.days_from_civil(y, 12, 31) end
function Stats:month_range(y, m) return RS.days_from_civil(y, m, 1), RS.days_from_civil(y, m, RS.days_in_month(y, m)) end
function Stats:week_start(d)            -- Settings > Language & time > First day of the week
  return d - (RS.weekday(d) - require("dates").first_day()) % 7
end

function Stats:finished_in(d0, d1)
  local out = {}
  for _, f in ipairs(self.finished) do if f.day >= d0 and f.day <= d1 then out[#out + 1] = f end end
  return out
end

--- current streak (ending today or yesterday) and longest streak of reading days
function Stats:streaks()
  local today = self.today
  local function read(d) local x = self.days[d]; return x and x.seconds >= MIN_DAY end
  local cur = 0
  local d = read(today) and today or today - 1
  while read(d) do cur = cur + 1; d = d - 1 end
  local longest, run, best_end = 0, 0, nil
  if self.first_day then
    for k = self.first_day, today do
      if read(k) then
        run = run + 1
        if run > longest then longest, best_end = run, k end
      else run = 0 end
    end
  end
  return cur, longest, best_end, read(today)
end

--- How fast text is read: words per minute, over every book (path: in one).
--- nil until about two pages of text were measured.
function Stats:wpm(path)
  local w, s = 0, 0
  for p, x in pairs(path and { [path] = self.per_book[path] } or self.per_book) do
    if not RS.is_comic(p, self.by_path[p]) then w, s = w + x.words, s + x.word_seconds end
  end
  if w < (path and 300 or 600) or s <= 0 then return nil end
  return w * 60 / s, w
end

--- Seconds per page: of comics (comic = true) or of everything else, or of one book.
function Stats:speed(comic, path)
  local sec, pages, osec, opages = 0, 0, 0, 0
  for p, x in pairs(path and { [path] = self.per_book[path] } or self.per_book) do
    if path or RS.is_comic(p, self.by_path[p]) == (comic == true) then
      sec, pages = sec + x.mseconds, pages + x.mpages
      osec, opages = osec + x.seconds, opages + x.pages
    end
  end
  if pages >= 10 then return sec / pages, pages, sec end
  if opages < 5 then return nil end                -- only sessions from before 0.13
  return osec / opages, opages, osec
end

--- per-book figures: time, sessions, days, pages/h, estimated time left
function Stats:book_stats(path)
  local x = self.per_book[path] or { seconds = 0, pages = 0, sessions = 0, progress = 0, ndays = 0, longest = 0 }
  local b = self.by_path[path]
  local out = { seconds = x.seconds, pages = x.pages, sessions = x.sessions, days = x.ndays, first = x.first,
                last = x.last, longest = x.longest }
  if b then
    out.progress = b.progress or 0
    out.status = b.status
    out.total_pages = b.pages
  end
  -- Time left: what is left to read, at the speed this book is read (mixed
  -- with the usual speed until there is enough of it). Never from how far the
  -- position moved: skipping chapters made every estimate far too short.
  out.comic = RS.is_comic(path, b)
  local left
  if b and (out.progress or 0) < 1 then
    if out.comic then
      local own, n = self:speed(true, path)
      local usual = self:speed(true) or 12
      local k = own and math.min(1, n / 25) or 0
      if b.pages and b.pages > 0 then left = (b.pages - (b.page or 0)) * ((own or 0) * k + usual * (1 - k)) end
    else
      local own, n = self:wpm(path)
      local usual = self:wpm() or 230
      local k = own and math.min(1, n / 1500) or 0
      local wpm = (own or 0) * k + usual * (1 - k)
      out.wpm = own
      if b.words and b.words > 0 then
        left = b.words_left * 60 / wpm
        out.words, out.words_left = b.words, b.words_left
      elseif b.pages and b.pages > 0 then        -- not opened since 0.13: about 220 words on a page
        left = (1 - (out.progress or 0)) * b.pages * 220 * 60 / wpm
      end
    end
  end
  out.wpm = out.wpm or (not out.comic and self:wpm(path)) or nil
  out.left = left
  local spp = self:speed(out.comic, path)
  if spp then out.pages_per_hour = 3600 / spp end
  for _, f in ipairs(self.finished) do
    if f.path == path then
      out.finished_day = f.day
      if x.first then out.days_taken = f.day - RS.day(x.first) + 1 end
    end
  end
  return out
end

--- average reading time of the books you finished (for goal maths)
function Stats:avg_book_seconds()
  local total, n = 0, 0
  for _, f in ipairs(self.finished) do
    local x = self.per_book[f.path]
    if x and x.seconds > 600 and not f.approximate then total = total + x.seconds; n = n + 1 end
  end
  if n == 0 then return nil, 0 end
  return total / n, n
end

--- library breakdown
function Stats:library()
  local r = { total = 0, finished = 0, reading = 0, new = 0, kinds = {}, formats = {}, authors = {}, series = {} }
  for _, b in ipairs(self.books) do
    r.total = r.total + 1
    r[b.status] = (r[b.status] or 0) + 1
    local k = b.manga and "manga" or (b.kind or "book")
    r.kinds[k] = r.kinds[k] or { total = 0, finished = 0 }
    r.kinds[k].total = r.kinds[k].total + 1
    if b.status == "finished" then r.kinds[k].finished = r.kinds[k].finished + 1 end
    local f = (b.format or "?"):upper()
    r.formats[f] = (r.formats[f] or 0) + 1
    if b.author and b.author ~= "" then
      local a = r.authors[b.author] or { total = 0, finished = 0, seconds = 0 }
      a.total = a.total + 1
      if b.status == "finished" then a.finished = a.finished + 1 end
      a.seconds = a.seconds + ((self.per_book[b.path] or {}).seconds or 0)
      r.authors[b.author] = a
    end
    if b.series then
      local s = r.series[b.series] or { total = 0, finished = 0 }
      s.total = s.total + 1
      if b.status == "finished" then s.finished = s.finished + 1 end
      r.series[b.series] = s
    end
  end
  return r
end

--- the year's months: seconds, pages, finished
function Stats:months(y)
  local out = {}
  for m = 1, 12 do
    local d0, d1 = self:month_range(y, m)
    local r = self:range(d0, d1)
    out[m] = { seconds = r.seconds, pages = r.pages, finished = r.finished, days = r.days }
  end
  return out
end

--- records over all time
function Stats:records()
  local r = { longest_session = 0, best_day = nil, best_day_seconds = 0, best_month = nil, best_month_seconds = 0,
              fastest = nil, most_pages_day = nil, most_pages = 0 }
  for _, s in ipairs(self.sessions) do
    if s.seconds > r.longest_session then r.longest_session, r.longest_session_at = s.seconds, s end
  end
  local months = {}
  for d, x in pairs(self.days) do
    if x.seconds > r.best_day_seconds then r.best_day_seconds, r.best_day = x.seconds, d end
    if x.pages > r.most_pages then r.most_pages, r.most_pages_day = x.pages, d end
    local c = RS.civil_from_days(d)
    local k = c.year * 100 + c.month
    months[k] = (months[k] or 0) + x.seconds
  end
  for k, v in pairs(months) do if v > r.best_month_seconds then r.best_month_seconds, r.best_month = v, k end end
  for _, f in ipairs(self.finished) do
    local x = self.per_book[f.path]
    if x and x.first and not f.approximate then
      local days = f.day - RS.day(x.first) + 1
      if not r.fastest or days < r.fastest.days then r.fastest = { path = f.path, days = days, seconds = x.seconds } end
    end
  end
  return r
end

-- ---------------------------------------------------------------- goals

RS.GOAL_KINDS = {
  books_year = { label = tr("Books in a year"), unit = "books", yearly = true },
  pages_year = { label = tr("Pages in a year"), unit = "pages", yearly = true },
  hours_year = { label = tr("Hours in a year"), unit = "hours", yearly = true },
  books_month = { label = tr("Books every month"), unit = "books", monthly = true },
  minutes_day = { label = tr("Minutes every day"), unit = "minutes", daily = true },
}

function RS.goals()
  local out = {}
  local t = gx.fs.read(GOALS_FILE)
  if t then
    for line in t:gmatch("[^\n]+") do
      local id, kind, target, year = line:match("^(%d+)\t(%w+_%w+)\t(%d+)\t(%d+)")
      if id and RS.GOAL_KINDS[kind] then
        out[#out + 1] = { id = tonumber(id), kind = kind, target = tonumber(target), year = tonumber(year) }
      end
    end
  end
  table.sort(out, function(a, b) if a.year ~= b.year then return a.year > b.year end return a.id < b.id end)
  return out
end

function RS.save_goals(goals)
  local t = {}
  for _, g in ipairs(goals) do t[#t + 1] = string.format("%d\t%s\t%d\t%d", g.id, g.kind, g.target, g.year or 0) end
  gx.fs.mkdir(STATE)
  gx.fs.write(GOALS_FILE, table.concat(t, "\n") .. "\n")
end

function RS.add_goal(kind, target, year)
  local goals = RS.goals()
  local id = 1
  for _, g in ipairs(goals) do if g.id >= id then id = g.id + 1 end end
  goals[#goals + 1] = { id = id, kind = kind, target = target, year = year or 0 }
  RS.save_goals(goals)
  return id
end

function RS.remove_goal(id)
  local goals = RS.goals()
  for i = #goals, 1, -1 do if goals[i].id == id then table.remove(goals, i) end end
  RS.save_goals(goals)
end

function RS.goal_label(g)
  local k = RS.GOAL_KINDS[g.kind]
  if g.kind == "books_year" then return trf("Read %s in %d", RS.plural(g.target, "book"), g.year) end
  if g.kind == "pages_year" then return trf("Read %s pages in %d", RS.num(g.target), g.year) end
  if g.kind == "hours_year" then return trf("Read %s in %d", RS.plural(g.target, "hour"), g.year) end
  if g.kind == "books_month" then return trf("Read %s every month", RS.plural(g.target, "book")) end
  if g.kind == "minutes_day" then return trf("Read %d minutes every day", g.target) end
  return k and k.label or g.kind
end

--[[ Progress and pace of a goal:
     done, target, fraction (0..1 of the target), expected (where you should be today
     on a straight line), ahead (done - expected, in the goal's unit), status
     ("done" | "ahead" | "on_track" | "behind" | "not_started" | "over"),
     per_day/per_week needed from now on, projected (the year's end at your
     current pace), lines = { sentences explaining it }. ]]
function Stats:goal_status(g)
  local today = self.today
  local r = { target = g.target, lines = {} }
  local function count(d0, d1)
    if g.kind == "books_year" or g.kind == "books_month" then return #self:finished_in(d0, d1) end
    local t = self:range(d0, d1)
    if g.kind == "pages_year" then return t.pages end
    if g.kind == "hours_year" then return t.seconds / 3600 end
    return t.seconds / 60
  end
  local unit = RS.GOAL_KINDS[g.kind].unit
  local function amount(n)
    if unit == "hours" then return trf("%.1f hours", n) end
    if unit == "books" then
      local v = math.floor(n * 10 + 0.5) / 10
      return (v == math.floor(v) and tostring(math.floor(v)) or string.format("%.1f", v)) .. (v == 1 and tr(" book") or tr(" books"))
    end
    return RS.num(n) .. " " .. unit
  end
  r.amount = amount
  if g.kind == "minutes_day" then
    local min = count(today, today)
    r.done = min
    r.fraction = math.min(1, min / g.target)
    r.status = min >= g.target and "done" or "today"
    -- days the goal was met this week / year, and the streak
    local c = RS.civil_from_days(today)
    local y0 = RS.days_from_civil(c.year, 1, 1)
    local met, met_week, streak = 0, 0, 0
    local w0 = self:week_start(today)
    for d = y0, today do
      local x = self.days[d]
      if x and x.seconds >= g.target * 60 then met = met + 1; if d >= w0 then met_week = met_week + 1 end end
    end
    local d = (count(today, today) >= g.target) and today or today - 1
    while true do
      local x = self.days[d]
      if x and x.seconds >= g.target * 60 then streak = streak + 1; d = d - 1 else break end
    end
    r.met_year, r.met_week, r.streak = met, met_week, streak
    if min >= g.target then r.lines[#r.lines + 1] = trf("Done for today: %s minutes.", math.floor(min))
    else r.lines[#r.lines + 1] = trf("%d of %d minutes today: %d to go.", math.floor(min), g.target, math.ceil(g.target - min)) end
    r.lines[#r.lines + 1] = trf("Met on %d of %d days this year (%d this week).", met, today - y0 + 1, met_week)
    if streak > 1 then r.lines[#r.lines + 1] = trf("%d days in a row.", streak) end
    return r
  end
  -- yearly or monthly
  local d0, d1
  if g.kind == "books_month" then
    local c = RS.civil_from_days(today)
    d0, d1 = self:month_range(c.year, c.month)
  else
    d0, d1 = self:year_range(g.year)
  end
  local n = d1 - d0 + 1
  r.done = count(d0, math.min(d1, today))
  r.fraction = math.min(1, r.done / g.target)
  if today < d0 then
    r.status = "not_started"
    r.expected = 0
    local per_day = g.target / n
    r.lines[#r.lines + 1] = trf("Starts in %s.", RS.plural(d0 - today, "day"))
    if unit == "books" then
      r.lines[#r.lines + 1] = trf("That is one book every %.1f days (%.1f a month).", n / g.target, g.target / 12)
      local avg = self:avg_book_seconds()
      if avg then
        r.lines[#r.lines + 1] = trf("Your books take you about %s each, so plan on %s a day.",
          RS.hours(avg), RS.hm(avg * g.target / n))
      end
    elseif unit == "pages" then
      r.lines[#r.lines + 1] = trf("That is %d pages a day.", math.ceil(per_day))
    else
      r.lines[#r.lines + 1] = trf("That is %s a day.", RS.hm(per_day * 3600))
    end
    return r
  end
  local elapsed = math.min(n, today - d0 + 1)
  local left = n - elapsed                           -- whole days after today
  -- where a straight line from 0 to the target is today (end of today)
  r.expected = g.target * elapsed / n
  r.ahead = r.done - r.expected
  if today > d1 then
    r.status = r.done >= g.target and "done" or "over"
    r.lines[#r.lines + 1] = r.done >= g.target and (trf("Goal reached: %s.", amount(r.done)))
      or trf("Ended at %s of %s (%d%%).", amount(r.done), amount(g.target), math.floor(100 * r.done / g.target))
    return r
  end
  if r.done >= g.target then
    r.status = "done"
    r.lines[#r.lines + 1] = trf("Goal reached with %s to spare.", RS.plural(left, "day"))
  else
    local tol = unit == "books" and 0.5 or g.target * 0.02
    r.status = r.ahead >= tol and "ahead" or (r.ahead > -tol and "on_track" or "behind")
    local remaining = g.target - r.done
    if r.status == "ahead" then
      r.lines[#r.lines + 1] = trf("Ahead of schedule by %s.", amount(r.ahead))
    elseif r.status == "on_track" then
      r.lines[#r.lines + 1] = trf("On track: %s by today keeps the pace.", amount(r.expected))
    else
      r.lines[#r.lines + 1] = trf("Behind by %s: by today you would have read %s.", amount(-r.ahead), amount(r.expected))
    end
    -- what it takes from here
    local days_for = math.max(1, left + 1)            -- today counts
    r.per_day = remaining / days_for
    r.per_week = r.per_day * 7
    if unit == "books" then
      r.lines[#r.lines + 1] = trf("%s to go in %s: one book every %.1f days.", amount(remaining),
        RS.plural(days_for, "day"), days_for / remaining)
      local avg, nb = self:avg_book_seconds()
      if avg and nb >= 1 then
        local need = remaining * avg / days_for
        local last30 = self:range(today - 29, today).seconds / 30
        r.lines[#r.lines + 1] = trf("A book takes you about %s, so that is %s a day. Over the last 30 days you read %s a day%s",
          RS.hours(avg), RS.hm(need), RS.hm(last30), last30 >= need and tr(" - enough.") or tr(" - a little more is needed."))
        r.feasible = last30 >= need
      end
    elseif unit == "pages" then
      r.lines[#r.lines + 1] = trf("%s pages to go: %d a day (%d a week).", RS.num(remaining),
        math.ceil(r.per_day), math.ceil(r.per_week))
    else
      r.lines[#r.lines + 1] = trf("%.1f hours to go: %s a day.", remaining, RS.hm(r.per_day * 3600))
    end
    -- projection at the current pace
    if r.done > 0 and elapsed >= 7 then
      r.projected = r.done * n / elapsed
      r.lines[#r.lines + 1] = trf("At your pace so far you would end at %s (%d%% of the goal).",
        amount(r.projected), math.floor(100 * r.projected / g.target + 0.5))
    end
  end
  return r
end

return RS
