--[[
Bible: shared pieces - books and references, the open translations, the
reading plans, the verse of the day.
]]

local bc = require("biblecore")
local store = require("store")

local C = { bc = bc }

-- ---------------------------------------------------------------- books

C.BOOKS = bc.book_names()           -- every book GlyphexOS knows, canonical order
C.by_code = {}
for i, b in ipairs(C.BOOKS) do b.index = i; C.by_code[b.code] = b end

-- abbreviations people type
local ABBR = {
  gen = "GEN", ge = "GEN", gn = "GEN", ex = "EXO", exo = "EXO", exod = "EXO", lev = "LEV", lv = "LEV", num = "NUM", nu = "NUM",
  deut = "DEU", deu = "DEU", dt = "DEU", josh = "JOS", jos = "JOS", judg = "JDG", jdg = "JDG", jg = "JDG", ruth = "RUT", ru = "RUT",
  ["1sam"] = "1SA", ["1sa"] = "1SA", ["2sam"] = "2SA", ["2sa"] = "2SA", ["1kgs"] = "1KI", ["1ki"] = "1KI", ["1kings"] = "1KI",
  ["2kgs"] = "2KI", ["2ki"] = "2KI", ["2kings"] = "2KI", ["1chr"] = "1CH", ["1ch"] = "1CH", ["2chr"] = "2CH", ["2ch"] = "2CH",
  ezra = "EZR", ezr = "EZR", neh = "NEH", ne = "NEH", esth = "EST", est = "EST", job = "JOB", jb = "JOB", ps = "PSA", psa = "PSA",
  psalm = "PSA", psalms = "PSA", pss = "PSA", prov = "PRO", pro = "PRO", pr = "PRO", eccl = "ECC", ecc = "ECC", ec = "ECC",
  qoh = "ECC", song = "SNG", sng = "SNG", sos = "SNG", ss = "SNG", canticles = "SNG", isa = "ISA", is = "ISA", jer = "JER",
  je = "JER", lam = "LAM", la = "LAM", ezek = "EZK", eze = "EZK", ezk = "EZK", dan = "DAN", da = "DAN", dn = "DAN", hos = "HOS",
  ho = "HOS", joel = "JOL", jl = "JOL", amos = "AMO", am = "AMO", obad = "OBA", ob = "OBA", jonah = "JON", jon = "JON",
  mic = "MIC", mi = "MIC", nah = "NAM", na = "NAM", hab = "HAB", zeph = "ZEP", zep = "ZEP", hag = "HAG", zech = "ZEC",
  zec = "ZEC", mal = "MAL", matt = "MAT", mt = "MAT", mat = "MAT", mark = "MRK", mk = "MRK", mrk = "MRK", mar = "MRK",
  luke = "LUK", lk = "LUK", luk = "LUK", john = "JHN", jn = "JHN", jhn = "JHN", joh = "JHN", acts = "ACT", ac = "ACT", act = "ACT",
  rom = "ROM", ro = "ROM", rm = "ROM", ["1cor"] = "1CO", ["1co"] = "1CO", ["2cor"] = "2CO", ["2co"] = "2CO", gal = "GAL",
  ga = "GAL", eph = "EPH", phil = "PHP", php = "PHP", col = "COL", ["1thess"] = "1TH", ["1th"] = "1TH", ["2thess"] = "2TH",
  ["2th"] = "2TH", ["1tim"] = "1TI", ["1ti"] = "1TI", ["2tim"] = "2TI", ["2ti"] = "2TI", titus = "TIT", tit = "TIT",
  phlm = "PHM", phm = "PHM", philem = "PHM", heb = "HEB", jas = "JAS", jam = "JAS", james = "JAS", ["1pet"] = "1PE",
  ["1pe"] = "1PE", ["2pet"] = "2PE", ["2pe"] = "2PE", ["1john"] = "1JN", ["1jn"] = "1JN", ["2john"] = "2JN", ["2jn"] = "2JN",
  ["3john"] = "3JN", ["3jn"] = "3JN", jude = "JUD", jud = "JUD", rev = "REV", re = "REV", revelation = "REV", apoc = "REV",
  tob = "TOB", jdt = "JDT", wis = "WIS", sir = "SIR", ecclus = "SIR", bar = "BAR", ["1macc"] = "1MA", ["2macc"] = "2MA",
}

function C.book_name(code) return C.by_code[code] and C.by_code[code].name or code end

--- "John 3:16" / "jn 3 16" / "1 cor 13" / "Ps 23:1-4" -> code, ch, v1, v2
function C.parse_ref(s)
  s = (s or ""):lower():gsub("^%s+", ""):gsub("%s+$", "")
  local num, rest = s:match("^([123])%s*(.*)$")
  local name, tail = (rest or s):match("^([%a%.]+)%s*(.*)$")
  if not name then return nil end
  name = name:gsub("%.", "")
  local key = (num or "") .. name
  local code = ABBR[key]
  if not code then
    for _, b in ipairs(C.BOOKS) do
      local bn = b.name:lower():gsub("%s", "")
      if bn:sub(1, #key) == key then code = b.code break end
    end
  end
  if not code then return nil end
  local ch, v1, v2 = tail:match("^(%d+)[:%.%s]+(%d+)%s*%-%s*(%d+)")
  if not ch then ch, v1 = tail:match("^(%d+)[:%.%s]+(%d+)") end
  if not ch then ch = tail:match("^(%d+)") end
  return code, tonumber(ch) or 1, tonumber(v1), tonumber(v2) or tonumber(v1)
end

function C.ref_text(code, ch, v1, v2)
  local s = C.book_name(code) .. " " .. ch
  if v1 then s = s .. ":" .. v1 .. ((v2 and v2 ~= v1) and ("–" .. v2) or "") end
  return s
end

function C.ref_key(code, ch, v) return code .. " " .. ch .. ":" .. v end
function C.split_key(k)
  local code, ch, v = k:match("^(%S+) (%d+):?(%d*)$")
  return code, tonumber(ch), tonumber(v)
end

--- text without markup (search snippets, previews)
function C.plain(t)
  t = t:gsub("{[^}]*}", ""):gsub("[%[%]\3\4]", ""):gsub("¶%s*", "")
  return t
end

-- ---------------------------------------------------------------- translations

local open = {}
function C.bible(id)
  id = id or store.cfg.translation
  if not id or id == "" then return nil end
  if open[id] == nil then
    local b = bc.open(id)
    open[id] = b or false
  end
  return open[id] or nil
end
function C.forget(id) open[id] = nil; bc.close(id) end

function C.current()
  local id = store.cfg.translation
  if (not id or id == "" or not store.find_installed(id)) and store.installed[1] then
    id = store.installed[1].id
    store.cfg.translation = id
    store.save_cfg()
  end
  return C.bible(id), id
end

function C.short(id)
  local b = store.find_installed(id or "")
  local t = b and b.title or id or ""
  local known = { ["eng-kjv2006"] = "KJV+", ["eng-kjv"] = "KJV", engwebp = "WEB", ["eng-web"] = "WEB", ["eng-asv"] = "ASV",
                  engbsb = "BSB", engBBE = "BBE", engDBY = "Darby", engDRA = "DRA", enggnv = "Geneva", engylt = "YLT",
                  ["eng-rv"] = "RV", engjps = "JPS", deu1912 = "Luther", grcbyz = "Byz", hbo = "WLC" }
  return known[id] or (t:match("^(%u%u%u?%u?)") or id)
end

--- chapters of a book in the current translation (or nil)
function C.chapters(code, b)
  b = b or C.current()
  if not b then return 0 end
  for _, bk in ipairs(b:books()) do if bk.code == code then return bk.chapters end end
  return 0
end

--- the next / previous chapter, across books
function C.step(code, ch, d, b)
  b = b or C.current()
  local books = b:books()
  for i, bk in ipairs(books) do
    if bk.code == code then
      if d > 0 then
        if ch < bk.chapters then return code, ch + 1 end
        if books[i + 1] then return books[i + 1].code, 1 end
      else
        if ch > 1 then return code, ch - 1 end
        if books[i - 1] then return books[i - 1].code, books[i - 1].chapters end
      end
      return nil
    end
  end
end

-- ---------------------------------------------------------------- reading plans

local PROTESTANT = {}
for _, b in ipairs(C.BOOKS) do if b.testament ~= "D" then PROTESTANT[#PROTESTANT + 1] = b.code end end
-- chapter counts of the 66 books (the plans are the same whatever the translation)
local COUNTS = { GEN = 50, EXO = 40, LEV = 27, NUM = 36, DEU = 34, JOS = 24, JDG = 21, RUT = 4, ["1SA"] = 31, ["2SA"] = 24,
  ["1KI"] = 22, ["2KI"] = 25, ["1CH"] = 29, ["2CH"] = 36, EZR = 10, NEH = 13, EST = 10, JOB = 42, PSA = 150, PRO = 31, ECC = 12,
  SNG = 8, ISA = 66, JER = 52, LAM = 5, EZK = 48, DAN = 12, HOS = 14, JOL = 3, AMO = 9, OBA = 1, JON = 4, MIC = 7, NAM = 3,
  HAB = 3, ZEP = 3, HAG = 2, ZEC = 14, MAL = 4, MAT = 28, MRK = 16, LUK = 24, JHN = 21, ACT = 28, ROM = 16, ["1CO"] = 16,
  ["2CO"] = 13, GAL = 6, EPH = 6, PHP = 4, COL = 4, ["1TH"] = 5, ["2TH"] = 3, ["1TI"] = 6, ["2TI"] = 4, TIT = 3, PHM = 1, HEB = 13,
  JAS = 5, ["1PE"] = 5, ["2PE"] = 3, ["1JN"] = 5, ["2JN"] = 1, ["3JN"] = 1, JUD = 1, REV = 22 }
C.COUNTS = COUNTS

local function chapters_of(books)
  local out = {}
  for _, code in ipairs(books) do for c = 1, COUNTS[code] do out[#out + 1] = { code, c } end end
  return out
end
local function range(from, to)
  local out, on = {}, false
  for _, code in ipairs(PROTESTANT) do
    if code == from then on = true end
    if on then out[#out + 1] = code end
    if code == to then break end
  end
  return out
end
local function split_days(chs, days)
  local out = {}
  for d = 1, days do
    local a = math.floor((d - 1) * #chs / days) + 1
    local b = math.floor(d * #chs / days)
    local list = {}
    for i = a, b do list[#list + 1] = chs[i] end
    out[d] = list
  end
  return out
end
local function merge(...)
  local parts = { ... }
  local days = #parts[1]
  local out = {}
  for d = 1, days do
    local list = {}
    for _, p in ipairs(parts) do for _, c in ipairs(p[d] or {}) do list[#list + 1] = c end end
    out[d] = list
  end
  return out
end

C.PLANS = {
  { id = "bible365", name = "The whole Bible in a year", sub = "Genesis to Revelation, 3–4 chapters a day",
    days = function() return split_days(chapters_of(PROTESTANT), 365) end },
  { id = "otnt365", name = "Old and New Testament together", sub = "A year: every day some of each, Psalms and Proverbs too",
    days = function()
      local ot = {}
      for _, c in ipairs(range("GEN", "MAL")) do if c ~= "PSA" and c ~= "PRO" then ot[#ot + 1] = c end end
      return merge(split_days(chapters_of(ot), 365), split_days(chapters_of(range("MAT", "REV")), 365),
                   split_days(chapters_of({ "PSA", "PRO" }), 365))
    end },
  { id = "nt90", name = "The New Testament in 90 days", sub = "About 3 chapters a day",
    days = function() return split_days(chapters_of(range("MAT", "REV")), 90) end },
  { id = "gospels30", name = "The Gospels in 30 days", sub = "Matthew, Mark, Luke and John",
    days = function() return split_days(chapters_of({ "MAT", "MRK", "LUK", "JHN" }), 30) end },
  { id = "psprov31", name = "Psalms and Proverbs in a month", sub = "5 psalms and a proverb a day",
    days = function() return merge(split_days(chapters_of({ "PSA" }), 30), split_days(chapters_of({ "PRO" }), 30)) end },
  { id = "nt260", name = "A chapter a day: the New Testament", sub = "260 days, one chapter each",
    days = function() return split_days(chapters_of(range("MAT", "REV")), 260) end },
  { id = "wisdom", name = "The wisdom books in 60 days", sub = "Job, Psalms, Proverbs, Ecclesiastes, Song of Songs",
    days = function() return split_days(chapters_of({ "JOB", "PSA", "PRO", "ECC", "SNG" }), 60) end },
}
C.plan_by_id = {}
for _, p in ipairs(C.PLANS) do C.plan_by_id[p.id] = p end
local plan_days = {}
function C.plan_days(id)
  if not plan_days[id] then plan_days[id] = C.plan_by_id[id].days() end
  return plan_days[id]
end

--- the day of a plan the reader is on: the first day not done (not later than the calendar day)
function C.plan_today(id)
  local st = store.plans[id]
  if not st then return nil end
  local days = C.plan_days(id)
  local cal = store.today() - st.start + 1
  local first_open
  for d = 1, #days do if not st.done[d] then first_open = d break end end
  return first_open, math.max(1, math.min(cal, #days)), #days
end

function C.reading_text(list)
  -- "Genesis 1–3, Matthew 1"
  local out, i = {}, 1
  while list[i] do
    local code, a = list[i][1], list[i][2]
    local b = a
    while list[i + 1] and list[i + 1][1] == code and list[i + 1][2] == b + 1 do i = i + 1; b = b + 1 end
    out[#out + 1] = C.book_name(code) .. " " .. a .. (b > a and ("–" .. b) or "")
    i = i + 1
  end
  return table.concat(out, ", ")
end

-- ---------------------------------------------------------------- verse of the day

C.VOTD = { "JHN 3:16", "PSA 23:1", "PHP 4:13", "JER 29:11", "ROM 8:28", "PRO 3:5", "ISA 40:31", "MAT 11:28", "JOS 1:9",
  "PHP 4:6", "ROM 12:2", "2TI 1:7", "PSA 46:1", "MAT 6:33", "GAL 5:22", "HEB 11:1", "1CO 13:4", "PSA 119:105", "ISA 41:10",
  "JHN 14:6", "EPH 2:8", "ROM 5:8", "PRO 16:3", "MAT 5:9", "PSA 37:4", "LAM 3:22", "1JN 4:19", "JAS 1:5", "2CO 5:17",
  "PSA 121:1", "MIC 6:8", "ROM 15:13", "COL 3:23", "PSA 34:8", "JHN 16:33", "1PE 5:7", "MAT 5:16", "PSA 27:1", "HEB 13:8",
  "ISA 26:3", "ROM 10:9", "JHN 15:12", "PSA 90:12", "PRO 4:23", "ECC 3:1", "PSA 139:14", "MAT 7:7", "1TH 5:16", "PSA 19:14",
  "JHN 8:12", "ROM 6:23", "2CO 12:9", "PSA 51:10", "EPH 4:32", "PHP 1:6", "PSA 16:11", "DEU 31:6", "ZEP 3:17", "JHN 1:5",
  "PSA 103:12", "ISA 53:5", "MAT 28:20", "PSA 118:24", "HEB 12:1", "JAS 1:17", "PSA 145:18", "ROM 8:38", "NUM 6:24", "PSA 4:8",
  "MAT 22:37", "JHN 11:25", "PRO 18:10", "COL 3:2", "1JN 1:9", "PSA 62:1", "ISA 9:6", "LUK 1:37", "PSA 100:4", "GAL 2:20",
  "JHN 13:34", "PSA 56:3", "EPH 3:20", "HEB 4:12", "PSA 30:5", "ROM 12:12", "PRO 17:17", "1CO 10:13", "PSA 91:1", "JAS 4:8" }

function C.votd()
  local k = C.VOTD[store.today() % #C.VOTD + 1]
  return C.split_key(k)
end

return C
