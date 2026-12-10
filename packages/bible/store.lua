--[[
Bible: what is kept on the card (the app's data folder).

  settings.txt     key=value
  marks.tsv        highlights, bookmarks and notes: kind, ref, style, time, note
  history.tsv      the last places read
  plans.tsv        reading plans: id, start day, done days
  installed.tsv    the translations downloaded: id, title, language, format
]]

local store = {}
local DATA = gx.package.data_dir

local function read_lines(name)
  local t = gx.fs.read(name)
  local out = {}
  for line in (t or ""):gmatch("[^\n]+") do out[#out + 1] = line end
  return out
end

local function split(line)
  local f = {}
  for v in (line .. "\t"):gmatch("([^\t]*)\t") do f[#f + 1] = v end
  return f
end

local function clean(s) return (tostring(s or ""):gsub("[\t\n\r]", " ")) end

store.split = split
store.DATA = DATA

-- ---------------------------------------------------------------- settings

local defaults = { size = 30, spacing = 10, serif = true, verse_numbers = true, layout = "paragraph", added = "italic",
                   jesus = "bold", strongs = true, translation = "", parallel = "", parallel_on = false, xref_min = 5,
                   margins = 44, last = "JHN 1" }
store.cfg = {}
for k, v in pairs(defaults) do store.cfg[k] = v end
for _, line in ipairs(read_lines("settings.txt")) do
  local k, v = line:match("^([%w_]+)=(.*)$")
  if k then
    if v == "true" then v = true elseif v == "false" then v = false elseif tonumber(v) then v = tonumber(v) end
    store.cfg[k] = v
  end
end
function store.save_cfg()
  local t = {}
  for k, v in pairs(store.cfg) do t[#t + 1] = k .. "=" .. tostring(v) end
  table.sort(t)
  gx.fs.write("settings.txt", table.concat(t, "\n") .. "\n")
end

-- ---------------------------------------------------------------- installed translations

store.installed = {}
for _, line in ipairs(read_lines("installed.tsv")) do
  local f = split(line)
  if f[1] and f[1] ~= "" then store.installed[#store.installed + 1] = { id = f[1], title = f[2], language = f[3], format = f[4], size = tonumber(f[5]) } end
end
function store.save_installed()
  local t = {}
  for _, b in ipairs(store.installed) do t[#t + 1] = table.concat({ b.id, clean(b.title), clean(b.language), b.format or "vpl", tostring(b.size or 0) }, "\t") end
  gx.fs.write("installed.tsv", table.concat(t, "\n") .. "\n")
end
function store.find_installed(id)
  for i, b in ipairs(store.installed) do if b.id == id then return b, i end end
end

-- ---------------------------------------------------------------- marks (highlights, bookmarks, notes)

-- ref "JHN 3:16" (a single verse)
store.marks = {}
local by_ref = {}
local function index_mark(m)
  by_ref[m.ref] = by_ref[m.ref] or {}
  table.insert(by_ref[m.ref], m)
end
for _, line in ipairs(read_lines("marks.tsv")) do
  local f = split(line)
  if f[1] and f[2] then
    local m = { kind = f[1], ref = f[2], style = tonumber(f[3]) or 1, time = tonumber(f[4]) or 0, note = (f[5] or ""):gsub("\\n", "\n") }
    store.marks[#store.marks + 1] = m
    index_mark(m)
  end
end
function store.save_marks()
  local t = {}
  for _, m in ipairs(store.marks) do
    t[#t + 1] = table.concat({ m.kind, m.ref, tostring(m.style or 1), tostring(m.time or 0), clean((m.note or ""):gsub("\n", "\\n")) }, "\t")
  end
  gx.fs.write("marks.tsv", table.concat(t, "\n") .. "\n")
end
function store.marks_at(ref) return by_ref[ref] or {} end
function store.mark_of(ref, kind)
  for _, m in ipairs(by_ref[ref] or {}) do if m.kind == kind then return m end end
end
function store.set_mark(ref, kind, style, note)
  local m = store.mark_of(ref, kind)
  if not m then
    m = { kind = kind, ref = ref, time = gx.time.now() }
    store.marks[#store.marks + 1] = m
    index_mark(m)
  end
  m.style = style or m.style or 1
  if note ~= nil then m.note = note end
  m.time = gx.time.now()
  store.save_marks()
  return m
end
function store.remove_mark(ref, kind)
  for i = #store.marks, 1, -1 do if store.marks[i].ref == ref and store.marks[i].kind == kind then table.remove(store.marks, i) end end
  local l = by_ref[ref] or {}
  for i = #l, 1, -1 do if l[i].kind == kind then table.remove(l, i) end end
  store.save_marks()
end

-- ---------------------------------------------------------------- history

store.history = {}
for _, line in ipairs(read_lines("history.tsv")) do
  local f = split(line)
  if f[1] then store.history[#store.history + 1] = { ref = f[1], time = tonumber(f[2]) or 0, translation = f[3] } end
end
function store.visit(ref, translation)
  for i = #store.history, 1, -1 do if store.history[i].ref == ref then table.remove(store.history, i) end end
  table.insert(store.history, 1, { ref = ref, time = gx.time.now(), translation = translation })
  while #store.history > 50 do table.remove(store.history) end
  local t = {}
  for _, h in ipairs(store.history) do t[#t + 1] = h.ref .. "\t" .. h.time .. "\t" .. (h.translation or "") end
  gx.fs.write("history.tsv", table.concat(t, "\n") .. "\n")
  store.cfg.last = ref
  store.save_cfg()
end

-- ---------------------------------------------------------------- reading plans

store.plans = {}
for _, line in ipairs(read_lines("plans.tsv")) do
  local f = split(line)
  if f[1] and f[1] ~= "" then
    local done = {}
    for d in (f[3] or ""):gmatch("%d+") do done[tonumber(d)] = true end
    store.plans[f[1]] = { id = f[1], start = tonumber(f[2]) or 0, done = done }
  end
end
function store.save_plans()
  local t = {}
  for id, p in pairs(store.plans) do
    local d = {}
    for k in pairs(p.done) do d[#d + 1] = k end
    table.sort(d)
    t[#t + 1] = id .. "\t" .. p.start .. "\t" .. table.concat(d, ",")
  end
  gx.fs.write("plans.tsv", table.concat(t, "\n") .. "\n")
end

-- ---------------------------------------------------------------- dates

function store.today()
  local lt = gx.time.localtime()
  if not lt then return gx.time.now() // 86400 end
  local y, m, d = lt.year, lt.month, lt.day
  y = m <= 2 and y - 1 or y
  local era = (y >= 0 and y or y - 399) // 400
  local yoe = y - era * 400
  local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + d - 1
  return era * 146097 + yoe * 365 + yoe // 4 - yoe // 100 + doy - 719468
end

return store
