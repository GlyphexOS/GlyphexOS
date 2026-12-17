--[[
Atrium: the Library tab.

What it shows is up to the reader:

  Sections   "All books", Books, Comics, Favourites, Reading now, Not started,
             Finished, and collections: sections the reader names and fills
             (a book or a whole series can be in any number of them). The
             section chip on the left of the header switches; "Manage
             collections" renames, reorders and deletes them.
  Layout     Covers (the default: what you are reading first, then the
             categories you choose, each a grid of covers side by side),
             List (rows with details), Grid (one section), or Shelves (one
             row of covers per section). The cover size changes how many fit
             next to each other.
  Sort       Recent, Title, Author, Series, Recently added, Progress; inside a
             collection also "My order" (move books up and down).
  Options    series as one entry or every book, progress bars, author and
             format lines, screen orientation (the round button in the header).

Hold a book or a series for its actions: open (with), favourite, add to a
collection, mark read/unread, details, select several, delete. In selection
mode the header acts on every selected entry (collection, favourite, delete).

A series (a numbered folder, or a series named in the books' metadata) is one
entry, shown as a stack of covers with how much of it is read; its page has
a "Continue" card and every volume or chapter in reading order.

Preferences, collections and favourites are kept in Atrium's config folder
(library.lua: a plain Lua table). Covers load progressively after a page is
shown. Files copied over FTP or USB or saved by the browser arrive as a
"library" event and are picked up by themselves.
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A
local covers = {}                 -- path@w -> image | false
local cover_queue = {}            -- requests made while drawing: { key, path, w, h, redraw }
local loading
local stack = {}                  -- { kind = "top" } | { kind = "series", name = ... }
local view, pager
local stale = false               -- files changed while we were not on screen: rescan when shown
local select_mode, selected = false, {}   -- selection: key -> true

-- ---------------------------------------------------------------- preferences

local CONF_DIR = gx.package.config_dir
local CONF = CONF_DIR .. "/library.lua"

local prefs = {
  view = "covers",        -- covers | list | grid | shelves
  v = 2,                  -- 2: the covers layout exists (0.13)
  cover = "medium",       -- small | medium | large (list, grid, shelves)
  across = 5,             -- covers layout: how many covers side by side
  titles = 1,             -- covers layout: lines of the title under a cover (0: none)
  show_author = false,
  show_year = true,
  show_format = true,
  once = true,            -- covers layout: a book appears in the first category that has it only
  sections = {            -- covers layout: the categories, top to bottom; rows 0: all of them
    { sec = "reading", rows = 1, on = true },
    { sec = "favourites", rows = 1, on = false },
    { sec = "all", rows = 0, on = true },
  },
  sort = "recent",
  section = "all",        -- all | books | comics | favourites | reading | unread | finished | col:<name>
  group_series = true,
  progress = "both",       -- both | percent | under | bar | off: how far a book is read
  show_meta = true,
  last_flat = "list",     -- the list/grid layout a shelf title opens
}
local collections = {}    -- { { name =, items = { key, ... } } }   key: book path or "series:<name>"
local favs = {}           -- key -> true

local function ser(v, ind)
  ind = ind or ""
  if type(v) == "table" then
    local out, n = { "{\n" }, #v
    for i = 1, n do out[#out + 1] = ind .. "  " .. ser(v[i], ind .. "  ") .. ",\n" end
    local keys = {}
    for k in pairs(v) do if not (type(k) == "number" and k >= 1 and k <= n and k % 1 == 0) then keys[#keys + 1] = k end end
    table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
    for _, k in ipairs(keys) do
      out[#out + 1] = ind .. "  [" .. string.format("%q", k) .. "] = " .. ser(v[k], ind .. "  ") .. ",\n"
    end
    return table.concat(out) .. ind .. "}"
  elseif type(v) == "string" then return string.format("%q", v)
  else return tostring(v) end
end

local function save()
  gx.fs.mkdir(CONF_DIR)
  gx.fs.write(CONF, "-- Atrium library: preferences, collections, favourites\nreturn " ..
    ser({ prefs = prefs, collections = collections, favourites = favs }) .. "\n")
end

local function load_conf()
  local text = gx.fs.read(CONF)
  if not text then return end
  local fn = load(text, "library.lua", "t", {})
  local ok, t = pcall(fn or function() end)
  if not ok or type(t) ~= "table" then gx.warn("library.lua is damaged: defaults used"); return end
  local p = t.prefs or {}
  for k, v in pairs(p) do if prefs[k] ~= nil and type(v) == type(prefs[k]) then prefs[k] = v end end
  if p.show_progress == false and not p.progress then prefs.progress = "off" end    -- until 0.13: bar or nothing
  if not p.v then prefs.view, prefs.v = "covers", 2 end          -- from 0.12: the new layout once
  local secs = {}
  for _, s in ipairs(type(p.sections) == "table" and p.sections or prefs.sections) do
    if type(s) == "table" and type(s.sec) == "string" then
      secs[#secs + 1] = { sec = s.sec, rows = math.tointeger(s.rows) or 1, on = s.on ~= false }
    end
  end
  prefs.sections = secs
  collections = {}
  for _, c in ipairs(t.collections or {}) do
    if type(c) == "table" and type(c.name) == "string" then
      local items = {}
      for _, k in ipairs(c.items or {}) do if type(k) == "string" then items[#items + 1] = k end end
      collections[#collections + 1] = { name = c.name, items = items }
    end
  end
  favs = {}
  for k, v in pairs(t.favourites or {}) do if type(k) == "string" and v then favs[k] = true end end
end
load_conf()

local function find_collection(name)
  for i, c in ipairs(collections) do if c.name == name then return c, i end end
end

local function in_collection(c, key)
  for i, k in ipairs(c.items) do if k == key then return i end end
end

-- A shelf's title opens its section in the list or grid layout for a while
-- (Back returns to the shelves); the saved preferences stay as they are.
local shelf_sec
local function cur_section() return shelf_sec or prefs.section end
local function cur_view()
  if prefs.view == "covers" then return "covers" end
  return shelf_sec and prefs.last_flat or prefs.view
end
local function set_section(sec)
  if shelf_sec then shelf_sec = sec else prefs.section = sec end
end

-- ---------------------------------------------------------------- sizes

local SIZES = {
  small = { w = 80, h = 116, cols = 5, shelf = 7 },
  medium = { w = 116, h = 168, cols = 4, shelf = 5 },
  large = { w = 156, h = 226, cols = 3, shelf = 4 },
}
local function size() return SIZES[prefs.cover] or SIZES.medium end
local function list_row_h() return size().h + 44 end
local CH_ROW_H = 112

-- ---------------------------------------------------------------- data

local FILTERS = {
  { id = "all", label = tr("All books") }, { id = "books", label = tr("Books") }, { id = "comics", label = tr("Comics") },
  { id = "favourites", label = tr("Favourites") }, { id = "reading", label = tr("Reading now") },
  { id = "unread", label = tr("Not started") }, { id = "finished", label = tr("Finished") },
  { id = "new", label = tr("Recently added") }, { id = "series", label = tr("Series") },
}
local SORTS = { "recent", "title", "author", "series", "added", "progress" }
local SORT_LABEL = { recent = tr("Recent"), title = tr("Title"), author = tr("Author"), series = tr("Series"), added = tr("Added"),
                     progress = tr("Progress"), manual = tr("My order") }

local function section_label(sec)
  sec = sec or cur_section()
  if sec:sub(1, 4) == "col:" then return sec:sub(5) end
  for _, f in ipairs(FILTERS) do if f.id == sec then return f.label end end
  return tr("All books")
end

local function strip_article(s)
  s = s:lower()
  return (s:gsub("^the%s+", ""):gsub("^a%s+", ""):gsub("^an%s+", ""))
end

local function natless(a, b) return gx.doc.natcmp(a, b) < 0 end

local function load_state()
  M.books = gx.books.list()
  M.series = gx.books.series()
  M.series_by_name = {}
  M.book_by_path = {}
  for _, s in ipairs(M.series) do M.series_by_name[s.name] = s end
  for _, b in ipairs(M.books) do M.book_by_path[b.path] = b end
end

local function key_of(it) return it.kind == "series" and ("series:" .. it.s.name) or it.b.path end

local function series_item(s)
  local newest = 0
  local read = 0
  for _, b in ipairs(s.books) do
    if (b.mtime or 0) > newest then newest = b.mtime end
    read = read + (b.status == "finished" and 1 or math.min(1, b.progress or 0))
  end
  local prog = read / math.max(1, s.count)                  -- the book being read counts with its part
  return { kind = "series", s = s, title = s.name, author = s.author or "", recent = s.last_read or 0, added = newest,
           progress = prog, status = s.finished == s.count and "finished" or s.started > 0 and "reading" or "new" }
end

local function book_item(b)
  return { kind = "book", b = b, title = b.title, author = b.author or "", recent = b.last_read or 0, added = b.mtime or 0,
           progress = b.status == "finished" and 1 or (b.progress or 0), status = b.status or "new" }
end

local function item_for_key(k)
  if k:sub(1, 7) == "series:" then
    local s = M.series_by_name[k:sub(8)]
    return s and series_item(s)
  end
  local b = M.book_by_path[k]
  return b and book_item(b)
end

local function kind_of(it) return it.kind == "series" and it.s.kind or it.b.kind end

local function passes(it, sec)
  if sec == "books" then return kind_of(it) ~= "comic" end
  if sec == "comics" then return kind_of(it) == "comic" end
  if sec == "reading" then return it.status == "reading" end
  if sec == "unread" then return it.status == "new" end
  if sec == "finished" then return it.status == "finished" end
  if sec == "favourites" then return favs[key_of(it)] == true end
  if sec == "series" then return it.kind == "series" end
  return true
end

local CMP = {
  recent = function(a, b)
    if a.recent ~= b.recent then return a.recent > b.recent end
    if a.added ~= b.added then return a.added > b.added end
    return natless(strip_article(a.title), strip_article(b.title))
  end,
  title = function(a, b) return natless(strip_article(a.title), strip_article(b.title)) end,
  author = function(a, b)
    local x, y = a.author:lower(), b.author:lower()
    if x == y then return natless(strip_article(a.title), strip_article(b.title)) end
    if x == "" then return false end
    if y == "" then return true end
    local lx, ly = x:match("(%S+)$") or x, y:match("(%S+)$") or y
    if lx ~= ly then return lx < ly end
    return x < y
  end,
  series = function(a, b)
    if a.kind ~= b.kind then return a.kind == "series" end
    return natless(strip_article(a.title), strip_article(b.title))
  end,
  added = function(a, b)
    if a.added ~= b.added then return a.added > b.added end
    return natless(strip_article(a.title), strip_article(b.title))
  end,
  progress = function(a, b)
    local function rank(x) return x.status == "reading" and 0 or x.status == "new" and 1 or 2 end
    if rank(a) ~= rank(b) then return rank(a) < rank(b) end
    if a.progress ~= b.progress then return a.progress > b.progress end
    return a.recent > b.recent
  end,
}

--- The entries of a section, sorted. 'sort' may differ from prefs.sort (shelves).
local function items_of(sec, sort)
  sort = sort or prefs.sort
  if sec == "new" then sort = "added" end
  local items = {}
  local col = sec:sub(1, 4) == "col:" and find_collection(sec:sub(5))
  if col then
    local seen = {}
    for _, k in ipairs(col.items) do
      local it = item_for_key(k)
      if it and not seen[k] then seen[k] = true; items[#items + 1] = it end
    end
    if sort == "manual" then return items end
  else
    if prefs.group_series then
      for _, s in ipairs(M.series) do
        local it = series_item(s)
        if passes(it, sec) then items[#items + 1] = it end
      end
    end
    for _, b in ipairs(M.books) do
      if not (prefs.group_series and b.series) then
        local it = book_item(b)
        if passes(it, sec) then items[#items + 1] = it end
      end
    end
    if sort == "manual" then sort = "recent" end
  end
  table.sort(items, CMP[sort] or CMP.recent)
  return items
end

-- ---------------------------------------------------------------- drawing helpers

local ago = require("dates").ago

local function initials(title)
  local out = ""
  for w in title:gmatch("%w+") do
    out = out .. w:sub(1, 1):upper()
    if #out >= 2 then break end
  end
  return out
end

local function count_text(s)
  if s.kind == "comic" then return trn("%s chapter", "%s chapters", s.count) end
  return trn("%s book", "%s books", s.count)
end

-- draw_cover(path, title, x, y, w, h, has_cover, redraw): the cover, or a
-- placeholder while it loads (redraw() is called when it arrives)
local function draw_cover(path, title, x, y, w, h, has_cover, redraw)
  local k = path and (path .. "@" .. w) or nil
  local img = k and covers[k]
  if img then
    S.fill(x, y, w, h, ui.WHITE)
    local ix, iy = x + (w - img:width()) // 2, y + (h - img:height()) // 2
    S.image(img, ix, iy)
    S.rect(ix, iy, img:width(), img:height(), 1, ui.GRAY)
    return
  end
  S.rrect(x, y, w, h, 8, 0xEE)
  S.rrect_outline(x, y, w, h, 8, 2, ui.GRAY)
  local f = ui.font(w >= 110 and 40 or 30, true)
  local t = initials(title or "")
  S.text(x + (w - f:width(t)) // 2, y + (h - f:height()) // 2, t, f, ui.DARK)
  if k and has_cover and covers[k] == nil and redraw then
    cover_queue[#cover_queue + 1] = { key = k, path = path, w = w, h = h, redraw = redraw }
  end
end

-- a check mark in a filled circle
local function check(cx, cy, r)
  S.circle(cx, cy, r, ui.BLACK)
  local t = math.max(3, r // 5)
  S.line(cx - r // 2, cy, cx - r // 8, cy + r // 3, t, ui.WHITE)
  S.line(cx - r // 8, cy + r // 3, cx + r // 2, cy - r // 3, t, ui.WHITE)
end

local function star(cx, cy, r, filled)
  local ic = ui.icon(filled and "star" or "star_outline", r * 2)
  if ic then S.image(ic, cx - r, cy - r, ui.BLACK) end
end

local function select_mark(x, y, on)
  S.circle(x, y, 24, ui.WHITE)
  if on then check(x, y, 22) else S.circle(x, y, 22, ui.BLACK, 3) end
end

local function progress_bar(x, y, w, frac)
  S.rrect(x, y, w, 10, 5, ui.LIGHT)
  if frac > 0 then S.rrect(x, y, math.max(10, math.floor(w * math.min(1, frac))), 10, 5, ui.BLACK) end
end

local function percent(frac)
  local p = math.floor((frac or 0) * 100 + 0.5)
  return math.max(0, math.min(100, p)) .. "%"
end

-- How far a book is read, on its cover (the style the user chose).
--   both     a white strip along the bottom edge: the bar, and the number at its end
--   percent  the number alone in the corner      bar  the bar alone
local function cover_progress(x, y, w, h, frac)
  local style = prefs.progress
  if style == "off" then return end
  if style == "bar" then
    S.fill(x, y + h - 12, w, 12, ui.WHITE)
    S.rect(x, y + h - 12, w, 12, 2, ui.BLACK)
    S.fill(x, y + h - 12, math.max(8, math.floor(w * math.min(1, frac))), 12, ui.BLACK)
    return
  end
  local f = ui.font(w >= 150 and 22 or 18, true)
  local t = percent(frac)
  local sh = f:height() + 2
  if style == "both" and w >= 110 then
    local tw = f:width("100%") + 10
    S.fill(x, y + h - sh, w, sh, ui.WHITE)
    S.rect(x, y + h - sh, w, sh, 1, ui.GRAY)
    local bx, bw = x + 8, w - tw - 16
    local by = y + h - sh + (sh - 10) // 2
    S.rrect(bx, by, bw, 10, 5, ui.LIGHT)
    if frac > 0 then S.rrect(bx, by, math.max(10, math.floor(bw * math.min(1, frac))), 10, 5, ui.BLACK) end
    S.text(x + w - 8 - f:width(t), y + h - sh + 1, t, f, ui.BLACK)
  else
    local tw = f:width(t) + 20
    S.rrect(x + w - tw - 5, y + h - sh - 5, tw + 2, sh + 2, (sh + 2) // 2, ui.WHITE)
    S.rrect(x + w - tw - 4, y + h - sh - 4, tw, sh, sh // 2, ui.BLACK)
    S.text(x + w - tw - 4 + 10, y + h - sh - 3, t, f, ui.WHITE)
  end
end

-- The same beside the status line of a list row: the bar, the number, or both.
local function row_progress(x, y, w, frac)
  local style = prefs.progress
  if style == "off" then return end
  if style == "bar" then progress_bar(x, y, w, frac) return end
  local f = ui.font(22, true)
  local t = percent(frac)
  local tx = x
  if style == "both" then progress_bar(x, y, w, frac); tx = x + w + 14 end
  S.text(tx, y + 5 - f:height() // 2, t, f, ui.BLACK)
end

local function status_text(b)
  if b.status == "finished" then return trf("Finished%s", (ago(b.last_read) and (" · " .. ago(b.last_read)) or "")) end
  if b.status == "reading" then
    local p = math.floor((b.progress or 0) * 100 + 0.5)
    local t = trf("%s%% read", p)
    if b.pages and b.pages > 0 and b.kind == "comic" then t = trf("Page %s of %s", b.page, b.pages) .. " · " .. p .. "%" end
    if ago(b.last_read) then t = t .. " · " .. ago(b.last_read) end
    return t
  end
  return tr("New")
end

local function series_status(s)
  if s.finished == s.count then return tr("All read") end
  if s.started == 0 then return tr("Not started") end
  local nxt
  for _, b in ipairs(s.books) do if b.path == s.continue then nxt = b end end
  local st = trf("%s of %s read", s.finished, s.count)
  if nxt and nxt.number then st = trf("%s · next: %s", st, nxt.number) end
  return st
end

local FORMAT = { epub = "EPUB", kepub = "KEPUB", mobi = "MOBI", azw3 = "AZW3", fb2 = "FB2", pdf = "PDF", cbz = "CBZ",
                 cbr = "CBR", txt = "TXT", html = "HTML", rtf = "RTF", image = tr("Picture") }

-- ---- list rows

local function draw_book_row(b, x, y, w, h, pressed, with_number, redraw)
  local m = A.M
  local sz = size()
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  local cy = y + (h - sz.h) // 2
  draw_cover(b.path, b.title, x + m, cy, sz.w, sz.h, b.has_cover, redraw)
  if select_mode then select_mark(x + m + 4, cy + 4, selected[b.path]) end
  local tx = x + m + sz.w + 32
  local tw = x + w - m - tx
  local small = prefs.cover == "small"
  local ft, fa, fm = ui.font(small and 28 or 32, true), ui.font(small and 24 or 28, false), ui.font(22, false)
  local ty = y + (small and 14 or 22)
  if with_number and b.number then
    S.text(tx, ty, b.number, ui.font(22, true), ui.DARK)
    ty = ty + ui.font(22, true):height() + 2
  end
  local fav = favs[b.path]
  local lines = S.text_wrap(tx, ty, b.title, ft, tw - (fav and 44 or 0), (with_number or small) and 1 or 2, 2, ui.BLACK)
  if fav then star(x + w - m - 18, ty + ft:height() // 2, 18, true) end
  ty = ty + lines * (ft:height() + 2) + 4
  if prefs.show_meta and b.author ~= "" then
    S.text_ellipsis(tx, ty, b.author .. (b.year and (" · " .. b.year) or ""), fa, tw, ui.DARK)
  end
  local st = status_text(b)
  local sy = y + h - (small and 16 or 30) - fm:height()
  if b.status == "reading" and not small then row_progress(tx, sy - 18, math.min(260, tw), b.progress or 0) end
  if b.status == "finished" then
    check(tx + 12, sy + fm:height() // 2, 12)
    S.text(tx + 32, sy, st, fm, ui.DARK)
  else
    S.text(tx, sy, st, fm, b.status == "reading" and ui.BLACK or ui.DARK)
  end
  if prefs.show_meta then
    local meta = (FORMAT[b.format] or b.format:upper()) .. " · " .. ui.size_text(b.size)
    S.text(x + w - m - fm:width(meta), sy, meta, fm, ui.MID)
  end
end

local function draw_stack(s, cx, cy, cw, ch, redraw)
  S.rrect(cx + 12, cy - 8, cw - 12, ch, 6, ui.LIGHT)
  S.rrect_outline(cx + 12, cy - 8, cw - 12, ch, 6, 2, ui.GRAY)
  S.rrect(cx + 6, cy - 4, cw - 6, ch, 6, 0xEE)
  S.rrect_outline(cx + 6, cy - 4, cw - 6, ch, 6, 2, ui.GRAY)
  draw_cover(s.cover, s.name, cx, cy, cw - 12, ch, s.cover ~= nil, redraw)
end

local function draw_series_row(s, x, y, w, h, pressed, redraw)
  local m = A.M
  local sz = size()
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  local cx, cy = x + m, y + (h - sz.h) // 2 + 4
  draw_stack(s, cx, cy, sz.w, sz.h - 4, redraw)
  if select_mode then select_mark(cx + 4, cy + 4, selected["series:" .. s.name]) end
  local tx = x + m + sz.w + 32
  local tw = x + w - m - tx
  local small = prefs.cover == "small"
  local ft, fa, fm = ui.font(small and 28 or 32, true), ui.font(small and 24 or 28, false), ui.font(22, false)
  local ty = y + (small and 14 or 22)
  local fav = favs["series:" .. s.name]
  local lines = S.text_wrap(tx, ty, s.name, ft, tw - (fav and 44 or 0), small and 1 or 2, 2, ui.BLACK)
  if fav then star(x + w - m - 18, ty + ft:height() // 2, 18, true) end
  ty = ty + lines * (ft:height() + 2) + 4
  local first = s.books[1]
  local line = count_text(s)
  if first and first.number and first.number:find("^Volume") then line = trn("%s volume", "%s volumes", s.count) end
  if prefs.show_meta and s.author and s.author ~= "" and s.kind ~= "comic" then line = s.author .. " · " .. line end
  S.text_ellipsis(tx, ty, line, fa, tw, ui.DARK)
  local sy = y + h - (small and 16 or 30) - fm:height()
  if s.started > 0 and not small then row_progress(tx, sy - 18, math.min(260, tw), series_item(s).progress) end
  S.text_ellipsis(tx, sy, series_status(s), fm, tw, ui.DARK)
end

local function draw_chapter_row(b, x, y, w, h, pressed, current)
  local m = A.M
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  local f, fs = ui.font(30, b.status == "reading" or current), ui.font(22, false)
  local label = b.number or b.title
  local tx = x + m + 56
  if select_mode then
    select_mark(x + m + 18, y + h // 2, selected[b.path])
  elseif b.status == "finished" then
    check(x + m + 18, y + h // 2, 17)
  elseif b.status == "reading" then
    S.circle(x + m + 18, y + h // 2, 16, ui.BLACK, 3)
    S.fill(x + m + 18, y + h // 2 - 12, 10, 24, ui.BLACK)
  else
    S.circle(x + m + 18, y + h // 2, 16, ui.GRAY, 2)
  end
  local extra = b.title ~= label and b.title:gsub("^[Cc]hapter%s*[%d%.]+%s*", "") or ""
  S.text_ellipsis(tx, y + 18, label .. (extra ~= "" and (" — " .. extra) or ""), f, w - tx - m)
  local st = status_text(b)
  S.text_ellipsis(tx, y + 18 + f:height() + 6, st, fs, w - tx - m, ui.DARK)
  if current then S.fill(x, y + 10, 8, h - 20, ui.BLACK) end
  S.fill(tx, y + h - 1, w - tx - m, 1, ui.LIGHT)
end

-- ---- grid cells

local function grid_geometry(cw)
  local cov_w = cw - 36
  local cov_h = math.floor(cov_w * 1.45)
  local small = prefs.cover == "small"
  local text_h = prefs.show_meta and (small and 64 or 84) or (small and 36 or 48)
  return cov_w, cov_h, cov_h + text_h + 30
end

local function draw_grid_cell(it, x, y, w, h, pressed, redraw)
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  local cov_w, cov_h = grid_geometry(w)
  local cx, cy = x + (w - cov_w) // 2, y + 16
  local key = key_of(it)
  if it.kind == "series" then draw_stack(it.s, cx, cy + 6, cov_w, cov_h - 6, redraw)
  else draw_cover(it.b.path, it.b.title, cx, cy, cov_w, cov_h, it.b.has_cover, redraw) end
  -- progress along the cover's bottom edge
  if it.status == "reading" then cover_progress(cx, cy, cov_w, cov_h, it.progress)
  elseif it.status == "finished" then
    check(cx + cov_w - 22, cy + cov_h - 22, 18)
  end
  if favs[key] then
    S.circle(cx + cov_w - 22, cy + 22, 22, ui.WHITE)
    star(cx + cov_w - 22, cy + 22, 16, true)
  end
  if select_mode then select_mark(cx + 22, cy + 22, selected[key]) end
  local small = prefs.cover == "small"
  local ft = ui.font(small and 20 or 24, true)
  local ty = cy + cov_h + 10
  local n = S.text_wrap(cx, ty, it.title, ft, cov_w, prefs.show_meta and 1 or 2, 0, ui.BLACK)
  if prefs.show_meta then
    local sub = it.kind == "series" and (count_text(it.s)) or it.author
    S.text_ellipsis(cx, ty + n * ft:height() + 2, sub or "", ui.font(small and 18 or 20), cov_w, ui.DARK)
  end
end

-- ---- shelves

local function shelf_list()
  local shelves = {}
  local function add(title, sec, items, sort_note)
    if #items > 0 then shelves[#shelves + 1] = { title = title, sec = sec, items = items, note = sort_note } end
  end
  local reading = {}
  for _, it in ipairs(items_of("all", "recent")) do if it.status == "reading" then reading[#reading + 1] = it end end
  add(tr("Continue reading"), "reading", reading)
  add(tr("Favourites"), "favourites", items_of("favourites", "recent"))
  for _, c in ipairs(collections) do add(c.name, "col:" .. c.name, items_of("col:" .. c.name, "manual")) end
  add(tr("Recently added"), "all", items_of("all", "added"))
  if #shelves == 0 then add(tr("All books"), "all", items_of("all")) end
  return shelves
end

local function shelf_h() return size().h + 112 end

local function draw_shelf(sh, x, y, w, h, redraw)
  S.fill(x, y, w, h, ui.WHITE)
  local m = A.M
  local ft = ui.font(30, true)
  local count = trn("%s book  ›", "%s books  ›", #sh.items)
  local fc = ui.font(22)
  S.text_ellipsis(x + m, y + 14, sh.title, ft, w - 2 * m - fc:width(count) - 20)
  S.text(x + w - m - fc:width(count), y + 14 + (ft:height() - fc:height()) // 2, count, fc, ui.DARK)
  local sz = size()
  local n = math.max(1, (w - 2 * m + 24) // (sz.w + 24))
  local gap = n > 1 and (w - 2 * m - n * sz.w) // (n - 1) or 0
  local cy = y + 14 + ft:height() + 14
  sh.cells = {}
  for i = 1, math.min(n, #sh.items) do
    local it = sh.items[i]
    local cx = x + m + (i - 1) * (sz.w + gap)
    if it.kind == "series" then draw_stack(it.s, cx, cy + 6, sz.w, sz.h - 6, redraw)
    else draw_cover(it.b.path, it.b.title, cx, cy, sz.w, sz.h, it.b.has_cover, redraw) end
    if it.status == "reading" then cover_progress(cx, cy, sz.w, sz.h, it.progress) end
    sh.cells[i] = { x = cx, w = sz.w, it = it }
  end
  S.fill(x + m, y + h - 2, w - 2 * m, 1, ui.LIGHT)
end

-- ---------------------------------------------------------------- covers

local function load_covers()
  if loading then ui.cancel(loading); loading = nil end
  -- one load per cover; every place that showed its placeholder is redrawn
  local todo, by_key = {}, {}
  for _, e in ipairs(cover_queue) do
    if covers[e.key] == nil then
      local t = by_key[e.key]
      if not t then t = { key = e.key, path = e.path, w = e.w, h = e.h, redraws = {} }; by_key[e.key] = t; todo[#todo + 1] = t end
      t.redraws[#t.redraws + 1] = e.redraw
    end
  end
  cover_queue = {}
  local function step()
    loading = nil
    local e = table.remove(todo, 1)
    if not e then return end
    -- as many as fit in half a second, then one screen update for all of
    -- them: one update per cover made a page of covers flicker for a while
    local t0, shown = gx.uptime(), false
    while e do
      if covers[e.key] == nil then
        covers[e.key] = gx.image.cover(e.path, e.w, e.h) or false
        -- not while another screen (What's new, a menu, the view options) is on top:
        -- closing it draws the library with the covers that are here by then
        if covers[e.key] and A.content.children[1] == M.view and not ui.is_covered(M.view) then
          for _, r in ipairs(e.redraws) do r() end
          cover_queue = {}                         -- redraws ask again for covers already queued
          shown = true
        end
      end
      if gx.uptime() - t0 > 500 then break end
      e = table.remove(todo, 1)
    end
    if shown then
      ui.repaint_overlays()
      ui.request_refresh("text")
    end
    if #todo > 0 then loading = ui.after(30, step) end
  end
  if #todo > 0 then loading = ui.after(120, step) end
end

-- ---------------------------------------------------------------- actions

local function open_book(b, reader)
  local ok, err = gx.books.open(b.path, reader)
  if not ok then ui.toast(err or tr("Cannot open this file"), 4000) end
end

local function details(b)
  local t = {}
  if b.author ~= "" then t[#t + 1] = trf("by %s", b.author) end
  if b.series then t[#t + 1] = trf("Series: %s%s", b.series, (b.number and (", " .. b.number) or "")) end
  t[#t + 1] = trf("Format: %s, %s", (FORMAT[b.format] or b.format), ui.size_text(b.size))
  if b.year then t[#t + 1] = trf("Year: %s", b.year) end
  if b.reading_seconds and b.reading_seconds > 60 then
    t[#t + 1] = trf("Reading time: %d h %02d min", b.reading_seconds // 3600, b.reading_seconds % 3600 // 60)
  end
  local in_cols = {}
  for _, c in ipairs(collections) do if in_collection(c, b.path) then in_cols[#in_cols + 1] = c.name end end
  if #in_cols > 0 then t[#t + 1] = trf("Collections: %s", table.concat(in_cols, ", ")) end
  local home = (gx.paths and gx.paths.books or "/home/reader/Books"):gsub("%p", "%%%0")
  t[#t + 1] = trf("File: %s", b.path:gsub("^" .. home .. "/", "Books/"))
  ui.dialog{ title = b.title, text = table.concat(t, "\n"), buttons = { { label = tr("Close") } } }
end

local function open_with(b)
  local readers = gx.books.readers(b.path)
  if #readers == 0 then ui.toast(tr("No reading manager can open this file")); return end
  local buttons = {}
  for _, r in ipairs(readers) do
    buttons[#buttons + 1] = { label = r.name .. (r.default and tr(" (default)") or ""), on_tap = function() open_book(b, r.id) end }
  end
  ui.dialog{ title = tr("Open with"), text = trf("Reading managers that open %s files. Choose per format in Settings > Reading managers.", (FORMAT[b.format] or b.format)), buttons = buttons }
end

local function title_of_key(k)
  if k:sub(1, 7) == "series:" then return k:sub(8) end
  local b = M.book_by_path and M.book_by_path[k]
  return b and b.title or k:match("([^/]+)$")
end

local function toggle_favourite(keys)
  local all_on = true
  for _, k in ipairs(keys) do if not favs[k] then all_on = false end end
  for _, k in ipairs(keys) do favs[k] = (not all_on) or nil end
  save()
  ui.toast(all_on and tr("Removed from Favourites") or (#keys == 1 and tr("Added to Favourites") or (trf("%s added to Favourites", #keys))), 2000)
end

local function new_collection(then_fn)
  ui.ask_text{ title = tr("New collection"), text = "", placeholder = tr("Name, e.g. To read, Summer, Classics"),
    on_done = function(name)
      name = (name or ""):gsub("^%s+", ""):gsub("%s+$", "")
      if name == "" then return end
      if find_collection(name) then ui.toast(trf("There is already a collection called %s", name), 2500); return end
      collections[#collections + 1] = { name = name, items = {} }
      save()
      if then_fn then then_fn(collections[#collections]) else ui.toast(trf("Collection “%s” created", name), 2000) end
      M.render("text")
    end }
end

local function add_to(c, keys)
  local n = 0
  for _, k in ipairs(keys) do if not in_collection(c, k) then c.items[#c.items + 1] = k; n = n + 1 end end
  save()
  ui.toast(n == 0 and (trf("Already in “%s”", c.name)) or
           (#keys == 1 and (trf("Added to “%s”", c.name)) or (trf("%s added to “%s”", n, c.name))), 2000)
end

local function choose_collection(keys, anchor)
  local items = {}
  for _, c in ipairs(collections) do
    local all_in = true
    for _, k in ipairs(keys) do if not in_collection(c, k) then all_in = false end end
    items[#items + 1] = { label = c.name, sub = #c.items .. " · " .. (all_in and tr("already in it") or "add"),
                          fn = function() add_to(c, keys); M.render("text") end }
  end
  items[#items + 1] = { label = tr("New collection…"), bold = true, fn = function() new_collection(function(c) add_to(c, keys) end) end }
  if #items <= 10 then ui.menu{ title = tr("Add to collection"), items = items, anchor = anchor }
  else
    local li = {}
    for _, it in ipairs(items) do li[#li + 1] = { title = it.label, sub = it.sub, fn = function() ui.pop_screen(); it.fn() end } end
    ui.list_screen{ title = tr("Add to collection"), items = li, on_back = function() ui.pop_screen() end }
  end
end

local function remove_from_collections(keys)
  local gone = {}
  for _, k in ipairs(keys) do gone[k] = true end
  for _, c in ipairs(collections) do
    local keep = {}
    for _, k in ipairs(c.items) do if not gone[k] then keep[#keep + 1] = k end end
    c.items = keep
  end
  for k in pairs(gone) do favs[k] = nil end
end

--- Delete files (books, or every book of a series) after asking.
local function delete_keys(keys, on_done)
  local paths, names, dirs = {}, {}, {}
  for _, k in ipairs(keys) do
    if k:sub(1, 7) == "series:" then
      local s = M.series_by_name[k:sub(8)]
      if s then
        for _, b in ipairs(s.books) do paths[#paths + 1] = b.path; dirs[b.path:match("^(.*)/[^/]+$") or ""] = true end
        names[#names + 1] = s.name .. " (" .. s.count .. ")"
      end
    else
      paths[#paths + 1] = k
      names[#names + 1] = title_of_key(k)
    end
  end
  if #paths == 0 then return end
  local what = #paths == 1 and ("“" .. names[1] .. "”") or (trf("%s files", #paths))
  local list = #names > 1 and ("\n\n" .. table.concat(names, ", ", 1, math.min(#names, 6)) .. (#names > 6 and ", …" or "")) or ""
  ui.dialog{ title = trf("Delete %s?", what),
    text = trf("The file%s deleted from the card and cannot be brought back. Your highlights and notes stay in the Notes folder.%s", (#paths == 1 and tr(" is") or tr("s are")), list),
    buttons = { { label = tr("Cancel") }, { label = tr("Delete"), on_tap = function()
      local failed = 0
      for _, p in ipairs(paths) do
        if gx.fs.remove(p) then gx.books.forget(p) else failed = failed + 1 end
      end
      for d in pairs(dirs) do
        local books = (gx.paths and gx.paths.books) or "/home/reader/Books"
        if d ~= "" and d ~= books then gx.fs.remove(d) end        -- only if it is empty now
      end
      remove_from_collections(keys)
      for _, k in ipairs(keys) do selected[k] = nil end
      save()
      gx.books.scan()
      covers = {}
      load_state()
      ui.toast(failed == 0 and (#paths == 1 and tr("Deleted") or (trf("%s files deleted", #paths))) or
               (trf("%s could not be deleted", failed)), 2500)
      if on_done then on_done() end
      M.render("text")
    end } } }
end

-- forward: selection mode
local start_select

local function sheet(title, acts, anchor)
  local items = {}
  for _, a in ipairs(acts) do items[#items + 1] = { label = a.label, fn = a.fn, sub = a.sub } end
  ui.menu{ title = title, items = items, anchor = #items <= 5 and anchor or nil, w = 600 }
end

local function current_collection()
  local top = stack[#stack]
  if top and top.kind == "top" and cur_section():sub(1, 4) == "col:" then return find_collection(cur_section():sub(5)) end
end

local function move_in_collection(c, key, to)
  local i = in_collection(c, key)
  if not i then return end
  table.remove(c.items, i)
  if to == "top" then table.insert(c.items, 1, key)
  elseif to == "bottom" then c.items[#c.items + 1] = key
  else table.insert(c.items, math.max(1, math.min(#c.items + 1, i + to)), key) end
  if prefs.sort ~= "manual" then prefs.sort = "manual" end
  save()
  M.render("text")
end

local function collection_entries(key, acts)
  local c = current_collection()
  if not c then return end
  acts[#acts + 1] = { label = trf("Remove from “%s”", c.name), icon = "close", fn = function()
    local i = in_collection(c, key)
    if i then table.remove(c.items, i); save(); M.render("text") end
  end }
  acts[#acts + 1] = { label = tr("Move in this collection…"), icon = "sort", fn = function()
    sheet(trf("Move in “%s”", c.name), {
      { label = tr("To the top"), fn = function() move_in_collection(c, key, "top") end },
      { label = tr("Up one"), fn = function() move_in_collection(c, key, -1) end },
      { label = tr("Down one"), fn = function() move_in_collection(c, key, 1) end },
      { label = tr("To the bottom"), fn = function() move_in_collection(c, key, "bottom") end },
    })
  end }
end

local function pct_text(frac) return math.floor((frac or 0) * 100 + 0.5) .. " %" end

local function cover_for(path)
  local ok, img = pcall(gx.image.cover, path, 132, 176)
  return ok and img or nil
end

local function book_actions(b, anchor)
  local sub = {}
  if b.author and b.author ~= "" then sub[#sub + 1] = b.author end
  if b.status == "finished" then sub[#sub + 1] = "finished"
  elseif b.status == "reading" then sub[#sub + 1] = trf("%s read", pct_text(b.progress))
  else sub[#sub + 1] = tr("not started") end
  sub[#sub + 1] = (FORMAT[b.format] or (b.format or ""):upper()) .. ", " .. ui.size_text(b.size or 0)
  local fav = favs[b.path]
  local items = {
    { label = tr("Open with…"), icon = "file", fn = function() open_with(b) end },
  }
  collection_entries(b.path, items)
  items[#items + 1] = { label = b.status == "finished" and tr("Mark as unread") or tr("Mark as finished"),
    icon = b.status == "finished" and "undo" or "check",
    fn = function() gx.books.mark(b.path, b.status == "finished" and "new" or "finished"); M.refresh() end }
  if b.status == "reading" then
    items[#items + 1] = { label = tr("Start over"), icon = "refresh", fn = function() gx.books.mark(b.path, "new"); M.refresh() end }
  end
  items[#items + 1] = { label = tr("Select several…"), icon = "select", fn = function() start_select(b.path) end }
  items[#items + 1] = { label = tr("Delete…"), icon = "trash", danger = true, fn = function() delete_keys({ b.path }) end }
  ui.action_sheet{ title = b.title, subtitle = table.concat(sub, " · "), image = cover_for(b.path),
    quick = {
      { label = b.status == "reading" and tr("Continue") or tr("Read"), icon = "book", fn = function() open_book(b) end },
      { label = tr("Favourite"), icon = fav and "star" or "star_outline",
        fn = function() toggle_favourite({ b.path }); M.render("text") end },
      { label = tr("Collection"), icon = "plus", fn = function() choose_collection({ b.path }) end },
      { label = tr("Details"), icon = "info", fn = function() details(b) end },
    },
    items = items }
end

local function series_actions(s, anchor)
  local key = "series:" .. s.name
  local fav = favs[key]
  local items = {}
  collection_entries(key, items)
  items[#items + 1] = { label = tr("Mark all as finished"), icon = "check", fn = function() for _, b in ipairs(s.books) do gx.books.mark(b.path, "finished") end; M.refresh() end }
  items[#items + 1] = { label = tr("Mark all as unread"), icon = "undo", fn = function() for _, b in ipairs(s.books) do gx.books.mark(b.path, "new") end; M.refresh() end }
  items[#items + 1] = { label = tr("Select several…"), icon = "select", fn = function() start_select(key) end }
  items[#items + 1] = { label = tr("Delete the whole series…"), icon = "trash", danger = true, fn = function() delete_keys({ key }, function() M.back() end) end }
  local first = s.books and s.books[1]
  ui.action_sheet{ title = s.name,
    subtitle = trf("Series · %d book%s · %d finished", s.count or #s.books, (s.count or #s.books) == 1 and "" or "s", s.finished or 0),
    image = first and cover_for(first.path),
    quick = {
      { label = tr("Open"), icon = "folder", fn = function() stack[#stack + 1] = { kind = "series", name = s.name, page = 1 }; M.render("full") end },
      { label = tr("Favourite"), icon = fav and "star" or "star_outline", fn = function() toggle_favourite({ key }); M.render("text") end },
      { label = tr("Collection"), icon = "plus", fn = function() choose_collection({ key }) end },
    },
    items = items }
end

local function item_actions(it, anchor)
  if it.kind == "series" then series_actions(it.s, anchor) else book_actions(it.b, anchor) end
end

-- ---------------------------------------------------------------- selection

local function selected_keys()
  local t = {}
  for k in pairs(selected) do t[#t + 1] = k end
  table.sort(t)
  return t
end

start_select = function(first)
  select_mode = true
  selected = {}
  if first then selected[first] = true end
  M.render("text")
end

local function end_select()
  select_mode = false
  selected = {}
  M.render("text")
end
M.end_select = end_select

local function toggle_selected(key)
  selected[key] = (not selected[key]) or nil
end

-- ---------------------------------------------------------------- settings screens

local function choose(title, options, current, fn)
  local opts = {}
  for _, o in ipairs(options) do opts[#opts + 1] = { id = o[1], label = o[2], sub = o[3] } end
  ui.choose{ title = title, options = opts, selected = current, on_choose = fn }
end

local ROWS_LABEL = { [0] = tr("All of them"), tr("One row"), tr("Two rows"), tr("Three rows") }

--- The categories of the Covers layout: which, in which order, how much of each.
local function edit_sections()
  local scr
  local function again(items) save(); scr:set_items(items()); scr:redraw() end
  local function items()
    local t = {}
    for i, s in ipairs(prefs.sections) do
      if s.sec:sub(1, 4) ~= "col:" or find_collection(s.sec:sub(5)) then
        t[#t + 1] = { title = section_label(s.sec), check = s.on, sub = s.on and ROWS_LABEL[s.rows] or tr("Hidden"), right = "⋯",
          fn = function() s.on = not s.on; again(items) end,
          long = function() M.section_menu(s, i, function() again(items) end) end,
          more = function() M.section_menu(s, i, function() again(items) end) end }
      end
    end
    return t
  end
  local function add()
    local have = {}
    for _, s in ipairs(prefs.sections) do have[s.sec] = true end
    local opts = {}
    for _, f in ipairs(FILTERS) do if not have[f.id] then opts[#opts + 1] = { id = f.id, label = f.label } end end
    for _, c in ipairs(collections) do
      if not have["col:" .. c.name] then opts[#opts + 1] = { id = "col:" .. c.name, label = c.name, sub = tr("Collection") } end
    end
    opts[#opts + 1] = { id = "+", label = tr("New collection…"), sub = tr("A category you name yourself and fill with books") }
    ui.choose{ title = tr("Add a category"), options = opts, on_choose = function(id)
      if id == "+" then
        new_collection(function(c) table.insert(prefs.sections, math.max(1, #prefs.sections), { sec = "col:" .. c.name, rows = 1, on = true }); again(items) end)
        return
      end
      table.insert(prefs.sections, math.max(1, #prefs.sections), { sec = id, rows = 1, on = true })
      again(items)
    end }
  end
  scr = ui.list_screen{ title = tr("Categories"), subtitle = tr("Top to bottom, as in the library"), items = items(), item_h = 116,
    actions = { { label = tr("Add"), fn = add } }, on_back = function() ui.pop_screen() end }
  -- the ⋯ at the right opens what a long press does
  local tap = scr.pager.on_item
  local on_tap = scr.pager.on_tap
  function scr.pager:on_tap(x, y)
    self.tap_x = x
    return on_tap(self, x, y)
  end
  scr.pager.on_item = function(p, it) if p.tap_x and p.tap_x > ui.W - 130 then it.more() else tap(p, it) end end
end

function M.section_menu(s, i, done)
  local list = prefs.sections
  local acts = {
    { label = tr("Move up"), icon = "up", disabled = i == 1, fn = function() list[i], list[i - 1] = list[i - 1], list[i]; done() end },
    { label = tr("Move down"), icon = "down", disabled = i == #list, fn = function() list[i], list[i + 1] = list[i + 1], list[i]; done() end },
  }
  for r = 1, 4 do
    local rows = r % 4
    acts[#acts + 1] = { label = ROWS_LABEL[rows], icon = s.rows == rows and "check" or "layout", fn = function() s.rows = rows; s.on = true; done() end }
  end
  acts[#acts + 1] = { label = tr("Take it out of the library page"), icon = "close", fn = function() table.remove(list, i); done() end }
  ui.action_sheet{ title = section_label(s.sec), subtitle = tr("How much of it the library page shows"), items = acts }
end

local function view_options()
  local scr
  local function items()
    local function yes(b) return b and tr("On") or tr("Off") end
    local function again() save(); scr:set_items(items()); scr:redraw() end
    local function flip(k) return function() prefs[k] = not prefs[k]; again() end end
    local layout = { covers = tr("Covers"), list = tr("List"), grid = tr("Grid"), shelves = tr("Shelves") }
    local csize = { small = tr("Small"), medium = tr("Medium"), large = tr("Large") }
    local rot = gx.settings.get("display.rotation")
    local t = {
      { title = tr("Layout"), right = layout[prefs.view], sub = tr("How the library looks"),
        fn = function() choose(tr("Layout"), {
          { "covers", tr("Covers"), tr("Covers side by side: what you are reading first, then your categories") },
          { "list", tr("List"), tr("One book per line with its details") },
          { "grid", tr("Grid"), tr("One section at a time, as large covers") },
          { "shelves", tr("Shelves"), tr("One row of covers for each section and collection") } }, prefs.view,
          function(v)
            prefs.view = v
            if v == "list" or v == "grid" then prefs.last_flat = v end
            shelf_sec = nil
            covers = {}
            again()
          end) end },
    }
    if prefs.view == "covers" then
      t[#t + 1] = { title = tr("Categories"), right = "›", sub = tr("What is shown, in which order, and how many rows"), fn = edit_sections }
      t[#t + 1] = { title = tr("Cover size"), right = trf("%d side by side", prefs.across), sub = tr("Smaller covers fit more books on a page"),
        fn = function() choose(tr("Cover size"), { { 3, tr("Very large"), tr("3 side by side") }, { 4, tr("Larger"), tr("4 side by side") },
          { 5, tr("Large"), tr("5 side by side") }, { 6, tr("Medium"), tr("6 side by side") }, { 8, tr("Small"), tr("8 side by side") } }, prefs.across,
          function(v) prefs.across = v; covers = {}; again() end) end }
      t[#t + 1] = { title = tr("Titles"), right = prefs.titles == 0 and tr("Off") or trn("%s line", "%s lines", prefs.titles), sub = tr("Under the covers"),
        fn = function() prefs.titles = (prefs.titles + 1) % 3; again() end }
      t[#t + 1] = { title = tr("Author"), right = yes(prefs.show_author), sub = tr("Under the title"), fn = flip("show_author") }
      t[#t + 1] = { title = tr("Year"), right = yes(prefs.show_year), sub = tr("The year the book came out"), fn = flip("show_year") }
      t[#t + 1] = { title = tr("File type"), right = yes(prefs.show_format), sub = tr("EPUB, PDF, CBZ and so on"), fn = flip("show_format") }
      t[#t + 1] = { title = tr("Each book once"), right = yes(prefs.once), sub = tr("A book you are reading is not shown again further down"), fn = flip("once") }
    else
      t[#t + 1] = { title = tr("Cover size"), right = csize[prefs.cover], sub = tr("Smaller covers fit more books on a page"),
        fn = function() choose(tr("Cover size"), { { "small", tr("Small") }, { "medium", tr("Medium") }, { "large", tr("Large") } }, prefs.cover,
          function(v) prefs.cover = v; covers = {}; again() end) end }
      t[#t + 1] = { title = tr("Author and format"), right = yes(prefs.show_meta), sub = tr("The second line under titles"), fn = flip("show_meta") }
    end
    t[#t + 1] = { title = tr("Series as one entry"), right = yes(prefs.group_series), sub = tr("Off: every book of a series on its own"), fn = flip("group_series") }
    local how = { both = tr("Bar and percentage"), percent = tr("Percentage in the corner"), under = tr("Percentage under the cover"),
                  bar = tr("Bar only"), off = tr("Off") }
    t[#t + 1] = { title = tr("Reading progress"), right = how[prefs.progress], sub = tr("How far each book is read, on covers and rows"),
      fn = function() choose(tr("Reading progress"), { { "both", how.both }, { "percent", how.percent }, { "under", how.under },
        { "bar", how.bar }, { "off", how.off } }, prefs.progress, function(v) prefs.progress = v; again() end) end }
    t[#t + 1] = { title = tr("Collections"), right = tostring(#collections), sub = tr("Create, rename, order and delete your own categories"),
        fn = function() M.manage_collections() end }
    t[#t + 1] = { title = tr("Screen orientation"), right = rot == "ccw" and tr("Upside down") or tr("Normal"),
        sub = tr("For every screen (Settings > Display & light)"),
        fn = function() choose(tr("Screen orientation"), { { "cw", tr("Portrait") }, { "ccw", tr("Portrait, upside down") } }, rot,
          function(v)
            if v ~= rot then
              local ok, err = gx.settings.set("display.rotation", v)
              if not ok then ui.toast(err or tr("Cannot change the orientation"), 3000) end
            end
          end) end }
    return t
  end
  scr = ui.list_screen{ title = tr("Library view"), items = items(), item_h = 112,
    on_back = function() ui.pop_screen(); M.render("full") end }
end

function M.manage_collections()
  local scr
  local function items()
    local t = {}
    for i, c in ipairs(collections) do
      t[#t + 1] = { title = c.name, sub = trn("%s entry", "%s entries", #c.items), right = "›",
        fn = function()
          sheet(c.name, {
            { label = tr("Show it"), fn = function()
                prefs.section = "col:" .. c.name; prefs.sort = "manual"
                if prefs.view == "shelves" then prefs.view = prefs.last_flat end
                shelf_sec = nil; save(); ui.pop_screen(); M.top()
              end },
            { label = tr("Rename…"), fn = function()
                ui.ask_text{ title = tr("Rename collection"), text = c.name, on_done = function(name)
                  name = (name or ""):gsub("^%s+", ""):gsub("%s+$", "")
                  if name == "" or name == c.name then return end
                  if find_collection(name) then ui.toast(tr("That name is taken"), 2000) return end
                  if prefs.section == "col:" .. c.name then prefs.section = "col:" .. name end
                  if shelf_sec == "col:" .. c.name then shelf_sec = "col:" .. name end
                  c.name = name; save(); scr:set_items(items()); scr:redraw()
                end }
              end },
            { label = tr("Move up"), fn = function()
                if i > 1 then collections[i], collections[i - 1] = collections[i - 1], collections[i]; save(); scr:set_items(items()); scr:redraw() end
              end },
            { label = tr("Move down"), fn = function()
                if i < #collections then collections[i], collections[i + 1] = collections[i + 1], collections[i]; save(); scr:set_items(items()); scr:redraw() end
              end },
            { label = tr("Delete collection…"), fn = function()
                ui.confirm{ title = trf("Delete “%s”?", c.name), ok = tr("Delete"),
                  text = tr("Only the collection goes; the books stay in your library."),
                  on_ok = function()
                    table.remove(collections, i)
                    if prefs.section == "col:" .. c.name then prefs.section = "all" end
                    if shelf_sec == "col:" .. c.name then shelf_sec = nil end
                    save(); scr:set_items(items()); scr:redraw()
                  end }
              end },
          })
        end }
    end
    return t
  end
  scr = ui.list_screen{ title = tr("Collections"), items = items(), item_h = 120,
    empty = tr("No collections yet. Collections are sections you name yourself: tap New, or hold a book and choose “Add to collection”."),
    actions = { { label = tr("New"), fn = function() new_collection(function() scr:set_items(items()); scr:redraw() end) end } },
    on_back = function() ui.pop_screen(); M.render("full") end }
end

local function choose_section(anchor)
  local items = {}
  local function pick(sec)
    return function()
      if sec == "home" then
        shelf_sec = nil
        prefs.sort = M.shelf_sort or prefs.sort
        M.top_page = 1
        M.render("text")
        return
      end
      if (prefs.view == "shelves" or prefs.view == "covers") and not shelf_sec then shelf_sec = sec; M.shelf_sort = prefs.sort else set_section(sec) end
      if sec:sub(1, 4) ~= "col:" and prefs.sort == "manual" then prefs.sort = "recent" end
      if sec:sub(1, 4) == "col:" then prefs.sort = "manual" end
      M.top_page = 1
      save()
      M.render("text")
    end
  end
  if prefs.view == "covers" then
    items[1] = { label = tr("My books"), bold = not shelf_sec, sub = not shelf_sec and tr("Shown now") or tr("All categories on one page"), fn = pick("home") }
  end
  local at_home = prefs.view == "covers" and not shelf_sec
  for _, f in ipairs(FILTERS) do
    local on = not at_home and cur_section() == f.id
    items[#items + 1] = { label = f.label, bold = on, sub = on and tr("Shown now") or nil, fn = pick(f.id) }
  end
  for _, c in ipairs(collections) do
    local on = cur_section() == "col:" .. c.name
    items[#items + 1] = { label = c.name, bold = on, sub = trf("Collection · %s%s", #c.items, (on and tr(" · shown now") or "")),
                          fn = pick("col:" .. c.name) }
  end
  items[#items + 1] = { label = tr("New collection…"), bold = true, fn = function() new_collection() end }
  items[#items + 1] = { label = tr("Manage collections…"), bold = true, fn = function() M.manage_collections() end }
  if #items <= 11 then
    ui.menu{ title = tr("Show"), items = items, anchor = anchor, w = 620 }
  else
    local li = {}
    for _, it in ipairs(items) do li[#li + 1] = { title = it.label, sub = it.sub, fn = function() ui.pop_screen(); it.fn() end } end
    ui.list_screen{ title = tr("Show"), items = li, on_back = function() ui.pop_screen() end }
  end
end

-- ---------------------------------------------------------------- pages

local HEADER_H = 84

local Header = ui.class(ui.View)
function Header:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local fb = ui.font(26, true)
  local bh = self.h - 28
  local by = self.y + 14
  self.zones = {}
  if select_mode then
    local n = #selected_keys()
    S.text(A.M, self.y + (self.h - fb:height()) // 2, trf("%s selected", n), ui.font(28, true))
    local x = self.w - A.M
    local acts = { { tr("Done"), "done", true }, { tr("Delete"), "delete" }, { "", "fav" }, { tr("Collection"), "col" } }
    for _, a in ipairs(acts) do
      local f = fb
      local w = a[2] == "fav" and bh + 20 or f:width(a[1]) + 40
      x = x - w
      if a[3] then S.rrect(x, by, w, bh, bh // 2, ui.BLACK) else S.rrect_outline(x, by, w, bh, bh // 2, 2, ui.BLACK) end
      if a[2] == "fav" then star(x + w // 2, by + bh // 2, bh // 2 - 8, true)
      else S.text(x + 20, self.y + (self.h - f:height()) // 2, a[1], f, a[3] and ui.WHITE or ui.BLACK) end
      self.zones[#self.zones + 1] = { x = x, w = w, id = a[2] }
      x = x - 12
    end
    return
  end
  -- section chip
  local home_page = (prefs.view == "shelves" or prefs.view == "covers") and not shelf_sec
  local label = home_page and (prefs.view == "covers" and tr("My books") or tr("Shelves")) or section_label()
  local x0 = A.M
  if shelf_sec then                                            -- back to the whole library
    ui.draw_icon("back", x0 - 14, by, bh, bh, 44, ui.BLACK, false)
    self.zones[#self.zones + 1] = { x = x0 - 14, w = bh, id = "home" }
    x0 = x0 + bh
  end
  local cw = math.min(fb:width(label) + 80, self.w // 2)
  S.rrect(x0, by, cw, bh, bh // 2, ui.BLACK)
  S.text_ellipsis(x0 + 22, self.y + (self.h - fb:height()) // 2, label, fb, cw - 80, ui.WHITE)
  local tx, ty = x0 + cw - 38, by + bh // 2 - 5               -- a small "open" triangle
  S.triangle(tx, ty, tx + 18, ty, tx + 9, ty + 11, ui.WHITE)
  self.zones[#self.zones + 1] = { x = x0, w = cw, id = "section" }
  local x = self.w - A.M
  -- options (round), sort pill, refresh (round)
  x = x - bh
  S.circle(x + bh // 2, by + bh // 2, bh // 2, ui.BLACK, 2)
  ui.draw_icon("settings", x + 6, by + 6, bh - 12, bh - 12, bh - 20, ui.BLACK, false)
  self.zones[#self.zones + 1] = { x = x, w = bh, id = "options" }
  if cur_view() ~= "shelves" then
    local s = SORT_LABEL[prefs.sort] or tr("Recent")
    local sw = fb:width(s) + 40
    x = x - 14 - sw
    S.rrect_outline(x, by, sw, bh, bh // 2, 2, ui.BLACK)
    S.text(x + 20, self.y + (self.h - fb:height()) // 2, s, fb)
    self.zones[#self.zones + 1] = { x = x, w = sw, id = "sort" }
  end
  x = x - 14 - bh
  S.circle(x + bh // 2, by + bh // 2, bh // 2, self.busy and ui.BLACK or ui.WHITE)
  S.circle(x + bh // 2, by + bh // 2, bh // 2, ui.BLACK, 2)
  ui.draw_icon("refresh", x + 6, by + 6, bh - 12, bh - 12, bh - 18, self.busy and ui.WHITE or ui.BLACK, false)
  self.zones[#self.zones + 1] = { x = x, w = bh, id = "refresh" }
end

function Header:on_tap(x)
  local hit
  for _, z in ipairs(self.zones or {}) do if x >= z.x - 6 and x < z.x + z.w + 6 then hit = z.id end end
  if not hit then return end
  local anchor = { x = x - 10, y = self.y + 10, w = 20, h = self.h - 20 }
  if hit == "done" then end_select()
  elseif hit == "delete" then
    local keys = selected_keys()
    if #keys == 0 then ui.toast(tr("Tap books to select them")) else delete_keys(keys, end_select) end
  elseif hit == "fav" then
    local keys = selected_keys()
    if #keys > 0 then toggle_favourite(keys); M.render("text") end
  elseif hit == "col" then
    local keys = selected_keys()
    if #keys == 0 then ui.toast(tr("Tap books to select them")) else choose_collection(keys, anchor) end
  elseif hit == "home" then M.back()
  elseif hit == "section" then choose_section(anchor)
  elseif hit == "options" then view_options()
  elseif hit == "sort" then
    local list = {}
    if current_collection() then list[#list + 1] = "manual" end
    for _, s in ipairs(SORTS) do list[#list + 1] = s end
    local items = {}
    for _, s in ipairs(list) do
      items[#items + 1] = { label = SORT_LABEL[s], bold = prefs.sort == s, sub = prefs.sort == s and tr("Current") or nil,
                            fn = function() prefs.sort = s; save(); M.render("text") end }
    end
    ui.menu{ title = tr("Sort by"), items = items, anchor = anchor, w = 460 }
  elseif hit == "refresh" then
    self.busy = true
    self:draw(); S.refresh_sync("fast")
    M.rescan(true)
  end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local ic = A.icon("library", 160)
  local cy = self.y + self.h // 2 - 260
  if ic then S.image(ic, (self.w - 160) // 2, cy, ui.GRAY) end
  local fb, f = ui.font(40, true), ui.font(26, false)
  local sec = cur_section()
  local t, text
  if sec:sub(1, 4) == "col:" then
    t = trf("“%s” is empty", section_label())
    text = tr("Hold a book or a series in the library and choose “Add to collection”, or select several and tap Collection.")
  elseif sec == "favourites" then
    t = tr("No favourites yet")
    text = tr("Hold a book or a series and choose “Add to Favourites”.")
  elseif sec ~= "all" and #(M.books or {}) > 0 then
    t = tr("Nothing here")
    text = trf("No entries in %s. Tap the section button to show another one.", section_label())
  else
    t = tr("Your library is empty")
    text = trf("Copy books, comics and documents into the Books folder (%s). EPUB, KEPUB, MOBI, AZW3, FB2, PDF, CBZ, CBR, TXT, HTML and RTF are supported.\n\nPut each series in its own folder and number the files: \"Dune/01 - Dune.epub\", \"Snow White/Chapter 04.5.cbz\".", ((gx.paths and gx.paths.books) or tr("Books")))
  end
  S.text((self.w - fb:width(t)) // 2, cy + 200, t, fb)
  S.text_wrap(A.M + 40, cy + 270, text, f, self.w - 2 * A.M - 80, 10, 4, ui.DARK)
end

local function anchor_at(cy, ch) return { x = A.W // 2 - 10, y = cy + 20, w = 20, h = ch - 40 } end

local function tap_entry(it)
  if select_mode then
    toggle_selected(key_of(it))
    return "redraw"
  end
  if it.kind == "series" then
    stack[#stack + 1] = { kind = "series", name = it.s.name, page = 1 }
    M.render("full")
  else
    open_book(it.b)
  end
end

local function entries_pager(c, y, h, items)
  local grid = cur_view() == "grid"
  local cols = grid and size().cols or 1
  local item_h = list_row_h()
  if grid then
    local _, _, gh = grid_geometry(c.w // cols)
    item_h = gh
  end
  local p
  local function draw_entry(it, x, yy, w, hh, index, pressed)
    local function redraw()
      if p.items[index] ~= it then return end
      local first = (p.page - 1) * p:per_page()
      if index <= first or index > first + p:per_page() then return end
      local cx, cy, cw, ch = p:cell(index - first)
      p.draw_item(p, it, cx, cy, cw, ch, index)
    end
    if grid then draw_grid_cell(it, x, yy, w, hh, pressed, redraw)
    elseif it.kind == "series" then draw_series_row(it.s, x, yy, w, hh, pressed, redraw)
    else draw_book_row(it.b, x, yy, w, hh, pressed, false, redraw) end
    if not grid and index % p:per_page() ~= 0 and index < #p.items then
      local cw = size().w
      S.fill(x + A.M + cw + 32, yy + hh - 1, w - 2 * A.M - cw - 32, 1, ui.LIGHT)
    end
  end
  p = ui.Pager{ x = c.x, y = y, w = c.w, h = h, cols = cols, item_h = item_h, items = items, page = M.top_page or 1,
    draw_item = function(pg, it, x, yy, w, hh, index) draw_entry(it, x, yy, w, hh, index, false) end }
  p.press_item = function(pg, it, x, yy, w, hh)
    local first = (pg.page - 1) * pg:per_page()
    for i = 1, pg:per_page() do if pg.items[first + i] == it then draw_entry(it, x, yy, w, hh, first + i, true) end end
  end
  p.on_item = function(pg, it, index)
    M.top_page = pg.page
    if tap_entry(it) == "redraw" then
      local first = (pg.page - 1) * pg:per_page()
      local cx, cy, cw, ch = pg:cell(index - first)
      draw_entry(it, cx, cy, cw, ch, index, false)
      view.children[1]:draw()
      ui.request_refresh("fast")
    end
  end
  p.on_long_press = function(pg, x, yy)
    local first = (pg.page - 1) * pg:per_page()
    for i = 1, pg:per_page() do
      local cx, cy, cw, ch = pg:cell(i)
      local it = pg.items[first + i]
      if it and x >= cx and x < cx + cw and yy >= cy and yy < cy + ch then
        if select_mode then toggle_selected(key_of(it)); M.render("fast") return end
        item_actions(it, grid and { x = cx + cw // 2 - 10, y = cy + 20, w = 20, h = ch - 40 } or anchor_at(cy, ch))
        return
      end
    end
  end
  local flip = p.flip
  p.flip = function(self, d)
    local r = flip(self, d)
    M.top_page = self.page
    if r then load_covers() end
    return r
  end
  return p
end

-- ---- covers: categories, each a grid of covers side by side

local GAP = 26

-- sizes for the chosen number of covers side by side
local function wall_geometry(w)
  local n = prefs.across
  local cw = (w - 2 * A.M - (n - 1) * GAP) // n
  local ch = cw * 29 // 20
  local small = n >= 6
  local ft, fm = ui.font(20, true), ui.font(20)
  if n <= 4 then ft, fm = ui.font(24, true), ui.font(20) end
  local text = prefs.titles * ft:height()
  if prefs.show_author then text = text + fm:height() end
  if prefs.show_year or prefs.show_format then text = text + fm:height() end
  if prefs.progress == "under" then text = text + fm:height() end
  return { n = n, cw = cw, ch = ch, ft = ft, fm = fm, text = text, small = small, row = ch + (text > 0 and text + 8 or 0) + 18 }
end

local SHORT = { epub = "EPUB", kepub = "KEPUB", mobi = "MOBI", azw3 = "AZW3", fb2 = "FB2", pdf = "PDF", cbz = "CBZ", cbr = "CBR",
                txt = "TXT", html = "HTML", rtf = "RTF", image = "IMG" }

local function draw_wall_cell(it, x, y, g, pressed, redraw)
  S.fill(x - GAP // 2 + 1, y - 10, g.cw + GAP - 2, g.row - 2, ui.WHITE)
  if pressed then S.rrect_outline(x - 8, y - 8, g.cw + 16, g.ch + 16, 10, 5, ui.BLACK) end
  local key = key_of(it)
  if it.kind == "series" then draw_stack(it.s, x, y + 8, g.cw, g.ch - 8, redraw)
  else draw_cover(it.b.path, it.b.title, x, y, g.cw, g.ch, it.b.has_cover, redraw) end
  if it.status == "reading" and prefs.progress ~= "under" then cover_progress(x, y, g.cw, g.ch, it.progress)
  elseif it.status == "finished" then
    local r = g.small and 14 or 18
    S.circle(x + g.cw - r - 4, y + g.ch - r - 4, r + 3, ui.WHITE)
    check(x + g.cw - r - 4, y + g.ch - r - 4, r)
  end
  if favs[key] then
    local r = g.small and 16 or 20
    S.circle(x + g.cw - r - 2, y + r + 2, r, ui.WHITE)
    star(x + g.cw - r - 2, y + r + 2, r * 3 // 4, true)
  end
  if select_mode then select_mark(x + 22, y + 22, selected[key]) end
  local ty = y + g.ch + 8
  if prefs.titles > 0 then
    S.text_wrap(x, ty, it.title, g.ft, g.cw, prefs.titles, 0, ui.BLACK)
    ty = ty + prefs.titles * g.ft:height()
  end
  if prefs.show_author then
    S.text_ellipsis(x, ty, it.author or "", g.fm, g.cw, ui.DARK)
    ty = ty + g.fm:height()
  end
  if prefs.show_year or prefs.show_format then
    local t = {}
    if it.kind == "series" then t[1] = count_text(it.s)
    else
      if prefs.show_year and it.b.year then t[#t + 1] = tostring(it.b.year) end
      if prefs.show_format then t[#t + 1] = SHORT[it.b.format] or it.b.format:upper() end
    end
    S.text_ellipsis(x, ty, table.concat(t, " · "), g.fm, g.cw, ui.DARK)
    ty = ty + g.fm:height()
  end
  if prefs.progress == "under" and it.status == "reading" then S.text(x, ty, percent(it.progress), ui.font(20, true), ui.BLACK) end
end

local HEAD = 58

-- What is on the library page: headings and rows of covers, cut into pages.
local function wall_pages(g, h)
  local pages, page, used = { {} }, 1, 0
  local function put(b)
    if used + b.h + (b.keep or 0) > h and used > 0 then
      page = page + 1; pages[page] = {}; used = 0
    end
    b.y = used
    used = used + b.h
    table.insert(pages[page], b)
  end
  local shown = {}
  local list = shelf_sec and { { sec = shelf_sec, rows = 0, on = true } } or prefs.sections
  local any = false
  local heads = 0
  for _, s in ipairs(list) do if s.on then heads = heads + 1 end end
  for _, s in ipairs(list) do
    if s.on and (s.sec:sub(1, 4) ~= "col:" or find_collection(s.sec:sub(5))) then
      local sort
      if not shelf_sec and (s.sec == "reading" or s.sec == "favourites") then sort = "recent" end
      if not shelf_sec and s.sec:sub(1, 4) == "col:" then sort = "manual" end
      local items = {}
      for _, it in ipairs(items_of(s.sec, sort)) do
        local k = key_of(it)
        if shelf_sec or not prefs.once or not shown[k] then items[#items + 1] = it end
      end
      local total = #items
      local rows = (total + g.n - 1) // g.n
      if s.rows > 0 then rows = math.min(rows, s.rows) end
      if total > 0 then
        any = true
        if heads > 1 then
          local rest = s.sec == "all" and prefs.once and next(shown) ~= nil
          put{ kind = "head", h = HEAD, keep = g.row, sec = s.sec, title = rest and tr("All other books") or section_label(s.sec), count = total,
               more = rows * g.n < total }
        end
        for r = 1, rows do
          local row = { kind = "row", h = g.row }
          for k = 1, g.n do
            local it = items[(r - 1) * g.n + k]
            if it then row[k] = it; shown[key_of(it)] = true end
          end
          put(row)
        end
        used = used + 6
      end
    end
  end
  -- spread what is left at the bottom of a full page between its rows
  for i = 1, #pages - 1 do
    local p = pages[i]
    local last = p[#p]
    local extra = last and math.min(34, (h - last.y - last.h) // math.max(1, #p)) or 0
    for k, b in ipairs(p) do b.y = b.y + (k - 1) * extra end
  end
  return pages, any
end

local Wall = ui.class(ui.View)
function Wall:init()
  ui.View.init(self)
  self.g = wall_geometry(self.w)
  self.foot = 64
  self.list, self.any = wall_pages(self.g, self.h - self.foot - 14)
  self.page = math.max(1, math.min(self.page or 1, #self.list))
end
function Wall:pages() return #self.list end
function Wall:cell_xy(b, k) return self.x + A.M + (k - 1) * (self.g.cw + GAP), self.y + 14 + b.y end
function Wall:draw_cell(b, k, pressed)
  local x, y = self:cell_xy(b, k)
  local page = self.page
  local it = b[k]
  local function redraw() if self.page == page then self:draw_cell(b, k) end end
  draw_wall_cell(it, x, y, self.g, pressed, redraw)
end
function Wall:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  for _, b in ipairs(self.list[self.page] or {}) do
    if b.kind == "head" then
      local f, fc = ui.font(28, true), ui.font(24)
      local y = self.y + 14 + b.y
      local c = tostring(b.count) .. "  ›"
      S.text_ellipsis(self.x + A.M, y, b.title, f, self.w - 2 * A.M - fc:width(c) - 20)
      S.text(self.x + self.w - A.M - fc:width(c), y + (f:height() - fc:height()) // 2, c, fc, ui.DARK)
    else
      for k = 1, self.g.n do if b[k] then self:draw_cell(b, k) end end
    end
  end
  if #self.list > 1 then
    local fy = self.y + self.h - self.foot
    local f, a = ui.font(26), ui.font(44, true)
    local t = trf("Page %d of %d", self.page, #self.list)
    S.text(self.x + (self.w - f:width(t)) // 2, fy + (self.foot - f:height()) // 2, t, f, ui.DARK)
    if self.page > 1 then S.text(self.x + 20, fy + (self.foot - a:height()) // 2, "‹", a) end
    if self.page < #self.list then S.text(self.x + self.w - 20 - a:width("›"), fy + (self.foot - a:height()) // 2, "›", a) end
  end
end
function Wall:flip(d)
  local p = math.max(1, math.min(#self.list, self.page + d))
  if p == self.page then return false end
  self.page = p
  M.top_page = p
  cover_queue = {}
  self:redraw("text")
  load_covers()
  return true
end
function Wall:on_swipe(dir)
  if dir == "left" or dir == "up" then self:flip(1) elseif dir == "right" or dir == "down" then self:flip(-1) end
end
function Wall:hit(x, y)
  for _, b in ipairs(self.list[self.page] or {}) do
    local by = self.y + 14 + b.y
    if y >= by - 8 and y < by + b.h - 8 then
      if b.kind == "head" then return b end
      local k = (x - self.x - A.M + GAP // 2) // (self.g.cw + GAP) + 1
      if b[k] then return b, k end
    end
  end
end
function Wall:on_tap(x, y)
  if y >= self.y + self.h - self.foot then
    if x < self.w // 3 then self:flip(-1) elseif x > self.w * 2 // 3 then self:flip(1) end
    return
  end
  local b, k = self:hit(x, y)
  if not b then return end
  M.top_page = self.page
  if b.kind == "head" then
    if select_mode then return end
    M.home_at = self.page
    shelf_sec = b.sec
    M.shelf_sort = prefs.sort
    if b.sec:sub(1, 4) == "col:" then prefs.sort = "manual" end
    M.top_page = 1
    M.render("full")
    return
  end
  self:draw_cell(b, k, true)
  S.refresh_sync("fast")
  if tap_entry(b[k]) == "redraw" then
    self:draw_cell(b, k)
    view.children[1]:draw()
    ui.request_refresh("text")
  end
end
function Wall:on_long_press(x, y)
  local b, k = self:hit(x, y)
  if not b then return end
  if b.kind == "head" then
    for i, s in ipairs(prefs.sections) do
      if s.sec == b.sec and not shelf_sec then M.section_menu(s, i, function() save(); M.render("text") end) end
    end
    return
  end
  if select_mode then toggle_selected(key_of(b[k])); M.render("text") return end
  local cx, cy = self:cell_xy(b, k)
  item_actions(b[k], { x = cx + self.g.cw // 2 - 10, y = cy + 20, w = 20, h = self.g.ch - 40 })
end

local function shelves_pager(c, y, h)
  local shelves = shelf_list()
  local p
  p = ui.Pager{ x = c.x, y = y, w = c.w, h = h, item_h = shelf_h(), items = shelves, page = M.top_page or 1,
    draw_item = function(pg, sh, x, yy, w, hh, index)
      local function redraw()
        if pg.items[index] ~= sh then return end
        local first = (pg.page - 1) * pg:per_page()
        if index <= first or index > first + pg:per_page() then return end
        local cx, cy, cw, ch = pg:cell(index - first)
        draw_shelf(sh, cx, cy, cw, ch, redraw)
      end
      draw_shelf(sh, x, yy, w, hh, redraw)
    end }
  local function hit(pg, x, yy)
    local first = (pg.page - 1) * pg:per_page()
    for i = 1, pg:per_page() do
      local cx, cy, cw, ch = pg:cell(i)
      local sh = pg.items[first + i]
      if sh and yy >= cy and yy < cy + ch then
        for _, cell in ipairs(sh.cells or {}) do
          if x >= cell.x - 12 and x < cell.x + cell.w + 12 and yy > cy + 60 then return sh, cell.it, cy, ch end
        end
        return sh, nil, cy, ch
      end
    end
  end
  function p:on_tap(x, yy)
    local fy = self.y + self.h - self:footer_h()
    if self.footer and yy >= fy then
      if x < self.x + self.w // 3 then self:flip(-1) elseif x > self.x + self.w * 2 // 3 then self:flip(1) end
      return
    end
    local sh, it = hit(self, x, yy)
    if not sh then return end
    M.top_page = self.page
    if it then tap_entry(it)
    else
      -- the shelf's title: its section as a list or grid
      shelf_sec = sh.sec
      M.shelf_sort = prefs.sort
      prefs.sort = sh.sec:sub(1, 4) == "col:" and "manual" or (sh.sec == "all" and "added" or "recent")
      M.top_page = 1
      M.render("full")
    end
  end
  p.on_long_press = function(pg, x, yy)
    local sh, it, cy, ch = hit(pg, x, yy)
    if it then item_actions(it, anchor_at(cy, ch)) end
  end
  local flip = p.flip
  p.flip = function(self, d)
    local r = flip(self, d)
    M.top_page = self.page
    if r then load_covers() end
    return r
  end
  return p
end

local function top_page()
  local c = A.CONTENT
  view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  view:add(Header{ x = c.x, y = c.y, w = c.w, h = HEADER_H })
  if cur_view() == "shelves" and not select_mode then
    local any = #(M.books or {}) > 0
    if not any then
      view:add(Empty{ x = c.x, y = c.y + HEADER_H, w = c.w, h = c.h - HEADER_H })
      pager = nil
      return view
    end
    pager = shelves_pager(c, c.y + HEADER_H, c.h - HEADER_H)
    view:add(pager)
    return view
  end
  if cur_view() == "covers" then
    local wall = Wall{ x = c.x, y = c.y + HEADER_H, w = c.w, h = c.h - HEADER_H, page = M.top_page }
    if wall.any then
      pager = wall
      view:add(wall)
    else
      view:add(Empty{ x = c.x, y = c.y + HEADER_H, w = c.w, h = c.h - HEADER_H })
      pager = nil
    end
    return view
  end
  local items = items_of(cur_section())
  if #items == 0 then
    view:add(Empty{ x = c.x, y = c.y + HEADER_H, w = c.w, h = c.h - HEADER_H })
    pager = nil
    return view
  end
  pager = entries_pager(c, c.y + HEADER_H, c.h - HEADER_H, items)
  view:add(pager)
  return view
end

-- Series page
local SeriesHead = ui.class(ui.View)
function SeriesHead:draw_self()
  local s = self.s
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local fa = ui.font(48, true)
  S.text(A.M - 8, self.y + 10, "‹", fa)
  local ft = ui.font(34, true)
  local fav = favs["series:" .. s.name]
  S.text_ellipsis(A.M + 44, self.y + 18, s.name, ft, self.w - 2 * A.M - 130)
  -- favourite star at the right of the title
  star(self.w - A.M - 30, self.y + 18 + ft:height() // 2, 26, fav)
  local sub = trf("%s · %s read", count_text(s), s.finished)
  if s.author and s.author ~= "" and s.kind ~= "comic" then sub = s.author .. " · " .. sub end
  S.text_ellipsis(A.M + 44, self.y + 18 + ft:height() + 4, sub, ui.font(24), self.w - 2 * A.M - 60, ui.DARK)
  -- continue card
  local cy = self.y + 120
  local nxt
  for _, b in ipairs(s.books) do if b.path == s.continue then nxt = b end end
  self.card = nil
  if nxt then
    S.rrect(A.M, cy, self.w - 2 * A.M, 150, 16, 0xEE)
    draw_cover(nxt.path, nxt.title, A.M + 20, cy + 15, 84, 120, nxt.has_cover, function() self:draw() end)
    local fx = A.M + 130
    local verb = nxt.status == "reading" and tr("Continue") or (s.started > 0 and tr("Up next") or tr("Start reading"))
    S.text(fx, cy + 20, verb, ui.font(24, true), ui.DARK)
    S.text_ellipsis(fx, cy + 54, (nxt.number and (nxt.number .. " · ") or "") .. nxt.title, ui.font(30, true), self.w - fx - A.M - 40)
    S.text_ellipsis(fx, cy + 98, status_text(nxt), ui.font(22), self.w - fx - A.M - 40, ui.DARK)
    self.card = { y = cy, h = 150, book = nxt }
  end
  S.fill(0, self.y + self.h - 2, self.w, 2, ui.BLACK)
end
function SeriesHead:on_tap(x, y)
  if y < self.y + 110 and x > self.w - A.M - 90 then
    toggle_favourite({ "series:" .. self.s.name }); self:draw(); ui.request_refresh("fast"); return
  end
  if y < self.y + 110 and x < self.w // 2 then M.back(); return end
  if self.card and y >= self.card.y and y < self.card.y + self.card.h then open_book(self.card.book) end
end
function SeriesHead:on_long_press() series_actions(self.s, { x = A.W // 2 - 10, y = self.y + 20, w = 20, h = 80 }) end

local function series_page(entry)
  local c = A.CONTENT
  local s = M.series_by_name[entry.name]
  if not s then table.remove(stack); return top_page() end
  view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  view:add(SeriesHead{ x = c.x, y = c.y, w = c.w, h = 290, s = s })
  local comic = s.kind == "comic"
  local items = {}
  for _, b in ipairs(s.books) do items[#items + 1] = { kind = "book", b = b } end
  local per_h = comic and CH_ROW_H or list_row_h()
  local list_h = c.h - 290
  local per = math.max(1, (list_h - 76) // per_h)
  if not entry.page_set then
    for i, it in ipairs(items) do
      if it.b.path == s.continue then entry.page = (i - 1) // per + 1 end
    end
    entry.page_set = true
  end
  local p
  local function draw_entry(it, x, y, w, h, index, pressed)
    local function redraw()
      if p.items[index] ~= it then return end
      local first = (p.page - 1) * p:per_page()
      if index <= first or index > first + p:per_page() then return end
      local cx, cy, cw, ch = p:cell(index - first)
      draw_entry(it, cx, cy, cw, ch, index, false)
    end
    if comic then draw_chapter_row(it.b, x, y, w, h, pressed, it.b.path == s.continue)
    else
      draw_book_row(it.b, x, y, w, h, pressed, true, redraw)
      if index % p:per_page() ~= 0 and index < #p.items then
        local cw = size().w
        S.fill(x + A.M + cw + 32, y + h - 1, w - 2 * A.M - cw - 32, 1, ui.LIGHT)
      end
    end
  end
  p = ui.Pager{ x = c.x, y = c.y + 290, w = c.w, h = list_h, item_h = per_h, items = items, page = entry.page or 1,
    draw_item = function(pg, it, x, y, w, h, index) draw_entry(it, x, y, w, h, index, false) end }
  p.press_item = function(pg, it, x, y, w, h)
    if comic then draw_chapter_row(it.b, x, y, w, h, true) else draw_book_row(it.b, x, y, w, h, true, true) end
  end
  p.on_item = function(pg, it, index)
    entry.page = pg.page
    if select_mode then
      toggle_selected(it.b.path)
      local first = (pg.page - 1) * pg:per_page()
      local cx, cy, cw, ch = pg:cell(index - first)
      draw_entry(it, cx, cy, cw, ch, index, false)
      ui.request_refresh("fast")
      return
    end
    open_book(it.b)
  end
  p.on_long_press = function(pg, x, y)
    local first = (pg.page - 1) * pg:per_page()
    for i = 1, pg:per_page() do
      local cx, cy, cw, ch = pg:cell(i)
      local it = pg.items[first + i]
      if it and y >= cy and y < cy + ch then
        if select_mode then toggle_selected(it.b.path); M.render("fast") return end
        book_actions(it.b, { x = A.W // 2 - 10, y = cy + 10, w = 20, h = ch - 20 })
        return
      end
    end
  end
  local flip = p.flip
  p.flip = function(self, d)
    local r = flip(self, d)
    entry.page = self.page
    if r then load_covers() end
    return r
  end
  pager = p
  view:add(p)
  return view
end

-- Selection bar over the series page (the top-level header carries it otherwise)
local SelBar = ui.class(ui.View)
function SelBar:draw_self() Header.draw_self(self) end
function SelBar:on_tap(x) Header.on_tap(self, x) end

-- ---------------------------------------------------------------- navigation

function M.render(kind)
  local top = stack[#stack]
  cover_queue = {}
  if top.kind == "series" then
    M.view = series_page(top)
    if select_mode then M.view:add(SelBar{ x = A.CONTENT.x, y = A.CONTENT.y, w = A.CONTENT.w, h = HEADER_H }) end
  else
    M.view = top_page()
  end
  A.set_content(M.view, top.kind == "series" and tr("Series") or tr("Library"), kind or "full")
  ui.after(10, load_covers)
end

function M.top()
  stack = { { kind = "top" } }
  M.top_page = 1
  M.render("full")
end

function M.back()
  if select_mode then end_select() return end
  if #stack > 1 then table.remove(stack); M.render("full")
  elseif shelf_sec then
    shelf_sec = nil
    prefs.sort = M.shelf_sort or prefs.sort
    M.top_page = M.home_at or 1
    M.home_at = nil
    M.render("full")
  end
end

function M.refresh()
  load_state()
  M.render("text")
end

function M.show(a)
  A = a
  if #stack == 0 then stack = { { kind = "top" } } end
  if stale == true then
    M.rescan(false, true)
  else
    load_state()
  end
  stale = false
  M.render("full")
end

local function count_files()
  return #(M.books or {})
end

--- Rescan ~/Books and show the result. 'announce': say what changed (the
--- user asked), otherwise only mention new or removed files.
function M.rescan(announce, no_render)
  local before = count_files()
  local known = {}
  for _, b in ipairs(M.books or {}) do known[b.path] = true end
  gx.books.scan()
  stale = false
  covers = {}
  load_state()
  local added = 0
  for _, b in ipairs(M.books) do if not known[b.path] then added = added + 1 end end
  local removed = math.max(0, before + added - count_files())
  if not no_render and A and A.current_module and A.current_module() == M then M.render("text") end
  local msg
  if added > 0 and removed > 0 then msg = trf("%d new, %d removed", added, removed)
  elseif added > 0 then msg = added == 1 and tr("1 new file in your library") or (trf("%s new files in your library", added))
  elseif removed > 0 then msg = removed == 1 and tr("1 file removed") or (trf("%s files removed", removed))
  elseif announce then msg = trf("Library is up to date (%s", trn("%s file)", "%s files)", count_files())) end
  if msg then ui.toast(msg, 2500) end
end

function M.on_reselect()
  if select_mode then end_select() return end
  if #stack > 1 or shelf_sec then
    stack = { { kind = "top" } }
    if shelf_sec then shelf_sec = nil; prefs.sort = M.shelf_sort or prefs.sort end
    M.top_page = 1
    M.render("full")
    return
  end
  M.rescan(true)
end

--- "library" event: files changed (FTP upload, browser download) or the
--- library was rescanned by someone else (Settings > Storage).
function M.on_library(what, visible)
  if what == "scanned" then
    if visible then load_state(); M.render("text") else stale = "reload" end
    return
  end
  if visible then M.rescan(false) else stale = true end
end

function M.on_resume()
  -- back from a reading manager (progress changed) or another app
  if stale == true then M.rescan(false, true); M.render("full"); return end
  stale = false
  load_state()
  M.render("full")
end

function M.on_swipe(dir)
  if dir == "right" and pager and pager.page == 1 and (#stack > 1 or shelf_sec) then M.back(); return end
  if pager and pager.on_swipe then pager:on_swipe(dir) end
end

return M
