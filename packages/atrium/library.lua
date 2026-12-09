--[[
Atrium: the Library tab.

Top level: books, comics and documents of ~/Books. A series (a numbered
folder, or a series named in the books' metadata) is one entry, shown as a
stack of covers with how much of it is read; standalone books are single
entries with their own progress. Filters (Books / Comics / All) and sort
orders (Recent / Title / Author / Series) sit in the header.

Series page: a "Continue" card that opens the right book or chapter, then
every volume or chapter in reading order (chapter 4.5 between 4 and 5,
1.10 after 1.9) with read marks.

Tap opens with the reading manager the system chooses (gx.books.open);
long-press offers Open with..., mark as read/unread and details. Covers load
progressively after the page is shown.

Refreshing: the round-arrow button in the header (or tapping "Library" in
the dock again) rescans ~/Books. Files copied over FTP or saved by the web
browser arrive as a "library" event and are picked up by themselves, at
once if the Library is on screen, otherwise the next time it is shown.
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A
local covers = {}                 -- path@w -> image | false
local loading
local filter = "all"
local sort = "recent"
local stack = {}                  -- { kind = "top" } | { kind = "series", name = ... }
local view, pager
local stale = false               -- files changed while we were not on screen: rescan when shown

local FILTERS = { { id = "books", label = "Books" }, { id = "comics", label = "Comics" }, { id = "all", label = "All" } }
local SORTS = { "recent", "title", "author", "series" }
local SORT_LABEL = { recent = "Recent", title = "Title", author = "Author", series = "Series" }

local COVER_W, COVER_H = 116, 168
local ROW_H = 212
local CH_ROW_H = 112

-- ---------------------------------------------------------------- data

local function strip_article(s)
  s = s:lower()
  return (s:gsub("^the%s+", ""):gsub("^a%s+", ""):gsub("^an%s+", ""))
end

local function natless(a, b) return gx.doc.natcmp(a, b) < 0 end

local function kind_ok(kind)
  if filter == "all" then return true end
  if filter == "comics" then return kind == "comic" end
  return kind ~= "comic"
end

local function load_state()
  M.books = gx.books.list()
  M.series = gx.books.series()
  M.series_by_name = {}
  for _, s in ipairs(M.series) do M.series_by_name[s.name] = s end
end

local function top_items()
  local items = {}
  for _, s in ipairs(M.series) do
    if kind_ok(s.kind) then items[#items + 1] = { kind = "series", s = s, title = s.name, author = s.author or "",
                                                  recent = s.last_read, added = 0 } end
  end
  for _, b in ipairs(M.books) do
    if not b.series and kind_ok(b.kind) then
      items[#items + 1] = { kind = "book", b = b, title = b.title, author = b.author or "", recent = b.last_read or 0,
                            added = b.mtime or 0 }
    end
  end
  -- newest files count as "recent" when nothing was read
  for _, it in ipairs(items) do
    if it.kind == "series" then
      local newest = 0
      for _, b in ipairs(it.s.books) do if (b.mtime or 0) > newest then newest = b.mtime end end
      it.added = newest
    end
  end
  local cmp = {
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
      -- by last name
      local lx, ly = x:match("(%S+)$") or x, y:match("(%S+)$") or y
      if lx ~= ly then return lx < ly end
      return x < y
    end,
    series = function(a, b)
      if a.kind ~= b.kind then return a.kind == "series" end
      return natless(strip_article(a.title), strip_article(b.title))
    end,
  }
  table.sort(items, cmp[sort])
  return items
end

-- ---------------------------------------------------------------- drawing helpers

local function ago(t)
  if not t or t == 0 then return nil end
  local now = gx.time.now()
  if now == 0 or now < t then return nil end
  local d = (now - t) // 86400
  if d == 0 then return "today" elseif d == 1 then return "yesterday" elseif d < 30 then return d .. " days ago" end
  return (d // 30) .. (d // 30 == 1 and " month ago" or " months ago")
end

local function initials(title)
  local out = ""
  for w in title:gmatch("%w+") do
    out = out .. w:sub(1, 1):upper()
    if #out >= 2 then break end
  end
  return out
end

local function cover_of(path, w, h)
  local k = path .. "@" .. w
  return covers[k] or nil, covers[k] == nil
end

local function draw_cover(path, title, x, y, w, h)
  local img = cover_of(path, w, h)
  if img then
    S.fill(x, y, w, h, ui.WHITE)
    local ix, iy = x + (w - img:width()) // 2, y + (h - img:height()) // 2
    S.image(img, ix, iy)
    S.rect(ix, iy, img:width(), img:height(), 1, ui.GRAY)
  else
    S.rrect(x, y, w, h, 8, 0xEE)
    S.rrect_outline(x, y, w, h, 8, 2, ui.GRAY)
    local f = ui.font(40, true)
    local t = initials(title or "")
    S.text(x + (w - f:width(t)) // 2, y + (h - f:height()) // 2, t, f, ui.DARK)
  end
end

-- a check mark in a filled circle
local function check(cx, cy, r)
  S.circle(cx, cy, r, ui.BLACK)
  local t = math.max(3, r // 5)
  S.line(cx - r // 2, cy, cx - r // 8, cy + r // 3, t, ui.WHITE)
  S.line(cx - r // 8, cy + r // 3, cx + r // 2, cy - r // 3, t, ui.WHITE)
end

local function progress_bar(x, y, w, frac)
  S.rrect(x, y, w, 10, 5, ui.LIGHT)
  if frac > 0 then S.rrect(x, y, math.max(10, math.floor(w * math.min(1, frac))), 10, 5, ui.BLACK) end
end

local function status_text(b)
  if b.status == "finished" then return "Finished" .. (ago(b.last_read) and (" · " .. ago(b.last_read)) or "") end
  if b.status == "reading" then
    local p = math.floor((b.progress or 0) * 100 + 0.5)
    local t = p .. "% read"
    if b.pages and b.pages > 0 and b.kind == "comic" then t = "Page " .. b.page .. " of " .. b.pages end
    if ago(b.last_read) then t = t .. " · " .. ago(b.last_read) end
    return t
  end
  return "New"
end

local FORMAT = { epub = "EPUB", kepub = "KEPUB", mobi = "MOBI", azw3 = "AZW3", fb2 = "FB2", pdf = "PDF", cbz = "CBZ",
                 cbr = "CBR", txt = "TXT", html = "HTML", rtf = "RTF", image = "Picture" }

local function draw_book_row(b, x, y, w, h, pressed, with_number)
  local m = A.M
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  draw_cover(b.path, b.title, x + m, y + (h - COVER_H) // 2, COVER_W, COVER_H)
  local tx = x + m + COVER_W + 32
  local tw = x + w - m - tx
  local ft, fa, fm = ui.font(32, true), ui.font(28, false), ui.font(22, false)
  local ty = y + 22
  if with_number and b.number then
    S.text(tx, ty, b.number, ui.font(22, true), ui.DARK)
    ty = ty + ui.font(22, true):height() + 2
  end
  local lines = S.text_wrap(tx, ty, b.title, ft, tw, with_number and 1 or 2, 2, ui.BLACK)
  ty = ty + lines * (ft:height() + 2) + 4
  if b.author ~= "" then
    S.text_ellipsis(tx, ty, b.author .. (b.year and (" · " .. b.year) or ""), fa, tw, ui.DARK)
  end
  local st = status_text(b)
  local sy = y + h - 30 - fm:height()
  if b.status == "reading" then progress_bar(tx, sy - 18, math.min(260, tw), b.progress or 0) end
  if b.status == "finished" then
    check(tx + 12, sy + fm:height() // 2, 12)
    S.text(tx + 32, sy, st, fm, ui.DARK)
  else
    S.text(tx, sy, st, fm, b.status == "reading" and ui.BLACK or ui.DARK)
  end
  local meta = (FORMAT[b.format] or b.format:upper()) .. " · " .. ui.size_text(b.size)
  S.text(x + w - m - fm:width(meta), sy, meta, fm, ui.MID)
end

local function draw_series_row(s, x, y, w, h, pressed)
  local m = A.M
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  -- stack of covers
  local cx, cy = x + m, y + (h - COVER_H) // 2
  S.rrect(cx + 12, cy - 8, COVER_W - 12, COVER_H, 6, ui.LIGHT)
  S.rrect_outline(cx + 12, cy - 8, COVER_W - 12, COVER_H, 6, 2, ui.GRAY)
  S.rrect(cx + 6, cy - 4, COVER_W - 6, COVER_H, 6, 0xEE)
  S.rrect_outline(cx + 6, cy - 4, COVER_W - 6, COVER_H, 6, 2, ui.GRAY)
  draw_cover(s.cover, s.name, cx, cy, COVER_W - 12, COVER_H)
  local tx = x + m + COVER_W + 32
  local tw = x + w - m - tx
  local ft, fa, fm = ui.font(32, true), ui.font(28, false), ui.font(22, false)
  local ty = y + 22
  local lines = S.text_wrap(tx, ty, s.name, ft, tw, 2, 2, ui.BLACK)
  ty = ty + lines * (ft:height() + 2) + 4
  local unit = s.kind == "comic" and "chapters" or "books"
  local first = s.books[1]
  if first and first.number and first.number:find("^Volume") then unit = "volumes" end
  local line = s.count .. " " .. unit
  if s.author and s.author ~= "" and s.kind ~= "comic" then line = s.author .. " · " .. line end
  S.text_ellipsis(tx, ty, line, fa, tw, ui.DARK)
  local sy = y + h - 30 - fm:height()
  local st
  if s.finished == s.count then st = "All read"
  elseif s.started == 0 then st = "Not started"
  else
    local nxt
    for _, b in ipairs(s.books) do if b.path == s.continue then nxt = b end end
    st = s.finished .. " of " .. s.count .. " read"
    if nxt and nxt.number then st = st .. " · next: " .. nxt.number end
  end
  if s.started > 0 then progress_bar(tx, sy - 18, math.min(260, tw), s.finished / math.max(1, s.count)) end
  S.text_ellipsis(tx, sy, st, fm, tw, ui.DARK)
end

local function draw_chapter_row(b, x, y, w, h, pressed, current)
  local m = A.M
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  local f, fs = ui.font(30, b.status == "reading" or current), ui.font(22, false)
  local label = b.number or b.title
  local title = b.title
  if b.number and (title == b.title and title:lower():find("chapter") or title == label) then title = nil end
  local tx = x + m + 56
  if b.status == "finished" then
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

-- ---------------------------------------------------------------- covers

local function load_covers(entries)
  if loading then ui.cancel(loading); loading = nil end
  local todo = {}
  for _, e in ipairs(entries) do
    local k = e.path .. "@" .. e.w
    if covers[k] == nil then todo[#todo + 1] = e end
  end
  local function step()
    loading = nil
    local e = table.remove(todo, 1)
    if not e then return end
    covers[e.path .. "@" .. e.w] = gx.image.cover(e.path, e.w, e.h) or false
    if covers[e.path .. "@" .. e.w] and A.content.children[1] == M.view and e.redraw then
      e.redraw()
      ui.repaint_overlays()
      ui.request_refresh("text")
    end
    if #todo > 0 then loading = ui.after(30, step) end
  end
  if #todo > 0 then loading = ui.after(120, step) end
end

local function visible_covers()
  if not pager or not pager.items then return end
  local per = pager:per_page()
  local first = (pager.page - 1) * per
  local list = {}
  for i = 1, per do
    local it = pager.items[first + i]
    if it then
      local path, has
      if it.kind == "series" then path = it.s.cover; has = true
      elseif it.kind == "book" then path = it.b.path; has = it.b.has_cover
      end
      if path and has then
        local idx = i
        list[#list + 1] = { path = path, w = it.kind == "series" and COVER_W - 12 or COVER_W, h = COVER_H,
          redraw = function()
            if pager.items[first + idx] ~= it then return end
            local x, y, w, h = pager:cell(idx)
            pager.draw_item(pager, it, x, y, w, h, first + idx)
          end }
      end
    end
  end
  load_covers(list)
end

-- ---------------------------------------------------------------- actions

local function open_book(b, reader)
  local ok, err = gx.books.open(b.path, reader)
  if not ok then ui.toast(err or "Cannot open this file", 4000) end
end

local function details(b)
  local t = {}
  if b.author ~= "" then t[#t + 1] = "by " .. b.author end
  if b.series then t[#t + 1] = "Series: " .. b.series .. (b.number and (", " .. b.number) or "") end
  t[#t + 1] = "Format: " .. (FORMAT[b.format] or b.format) .. ", " .. ui.size_text(b.size)
  if b.year then t[#t + 1] = "Year: " .. b.year end
  if b.reading_seconds and b.reading_seconds > 60 then
    t[#t + 1] = string.format("Reading time: %d h %02d min", b.reading_seconds // 3600, b.reading_seconds % 3600 // 60)
  end
  t[#t + 1] = "File: " .. b.path:gsub("^/home/reader/Books/", "Books/")
  ui.dialog{ title = b.title, text = table.concat(t, "\n"), buttons = { { label = "Close" } } }
end

local function open_with(b)
  local readers = gx.books.readers(b.path)
  if #readers == 0 then ui.toast("No reading manager can open this file"); return end
  local buttons = {}
  for _, r in ipairs(readers) do
    buttons[#buttons + 1] = { label = r.name .. (r.default and " (default)" or ""), on_tap = function() open_book(b, r.id) end }
  end
  ui.dialog{ title = "Open with", text = "Reading managers that open " .. (FORMAT[b.format] or b.format) .. " files. "
    .. "Choose per format in Settings > Reading managers.", buttons = buttons }
end

local function book_actions(b, anchor)
  local acts = {
    { label = "Open", fn = function() open_book(b) end },
    { label = "Open with…", fn = function() open_with(b) end },
    { label = b.status == "finished" and "Mark as unread" or "Mark as finished",
      fn = function() gx.books.mark(b.path, b.status == "finished" and "new" or "finished"); M.refresh() end },
  }
  if b.status == "reading" then
    acts[#acts + 1] = { label = "Start over", fn = function() gx.books.mark(b.path, "new"); M.refresh() end }
  end
  acts[#acts + 1] = { label = "Details", fn = function() details(b) end }
  local rows = #acts
  ui.popover{
    anchor = anchor, w = 520, h = 24 + rows * 92,
    views = function(r)
      local vs = {}
      for i, a in ipairs(acts) do
        local btn = ui.Button{ x = r.x + 20, y = r.y + 12 + (i - 1) * 92, w = r.w - 40, h = 84, label = a.label, style = "flat" }
        btn.on_tap = function()
          ui.close_overlay(ui.top_overlay())
          a.fn()
        end
        vs[#vs + 1] = btn
      end
      return vs
    end,
  }
end

local function series_actions(s, anchor)
  local acts = {
    { label = "Mark all as finished", fn = function() for _, b in ipairs(s.books) do gx.books.mark(b.path, "finished") end; M.refresh() end },
    { label = "Mark all as unread", fn = function() for _, b in ipairs(s.books) do gx.books.mark(b.path, "new") end; M.refresh() end },
  }
  ui.popover{
    anchor = anchor, w = 560, h = 24 + #acts * 92,
    views = function(r)
      local vs = {}
      for i, a in ipairs(acts) do
        local btn = ui.Button{ x = r.x + 20, y = r.y + 12 + (i - 1) * 92, w = r.w - 40, h = 84, label = a.label, style = "flat" }
        btn.on_tap = function() ui.close_overlay(ui.top_overlay()); a.fn() end
        vs[#vs + 1] = btn
      end
      return vs
    end,
  }
end

-- ---------------------------------------------------------------- pages

local Header = ui.class(ui.View)
function Header:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f, fb = ui.font(26, false), ui.font(26, true)
  -- filter chips
  local x = A.M
  self.chips = {}
  for _, fl in ipairs(FILTERS) do
    local on = fl.id == filter
    local cw = fb:width(fl.label) + 44
    if on then S.rrect(x, self.y + 14, cw, self.h - 28, (self.h - 28) // 2, ui.BLACK)
    else S.rrect_outline(x, self.y + 14, cw, self.h - 28, (self.h - 28) // 2, 2, ui.GRAY) end
    S.text(x + 22, self.y + (self.h - fb:height()) // 2, fl.label, fb, on and ui.WHITE or ui.BLACK)
    self.chips[#self.chips + 1] = { x = x, w = cw, id = fl.id }
    x = x + cw + 12
  end
  local s = "Sort: " .. SORT_LABEL[sort]
  local sw = fb:width(s)
  self.sort_x = self.w - A.M - sw - 40
  S.rrect_outline(self.sort_x, self.y + 14, sw + 40, self.h - 28, (self.h - 28) // 2, 2, ui.BLACK)
  S.text(self.w - A.M - sw - 20, self.y + (self.h - fb:height()) // 2, s, fb)
  -- refresh: a round button left of the sort pill
  local bh = self.h - 28
  self.refresh_x = self.sort_x - 16 - bh
  S.circle(self.refresh_x + bh // 2, self.y + 14 + bh // 2, bh // 2, self.busy and ui.BLACK or ui.WHITE)
  S.circle(self.refresh_x + bh // 2, self.y + 14 + bh // 2, bh // 2, ui.BLACK, 2)
  ui.draw_icon("refresh", self.refresh_x + 6, self.y + 20, bh - 12, bh - 12, bh - 18,
               self.busy and ui.WHITE or ui.BLACK, false)
end
function Header:on_tap(x)
  for _, c in ipairs(self.chips or {}) do
    if x >= c.x and x < c.x + c.w then
      if filter ~= c.id then filter = c.id; M.render("text") end
      return
    end
  end
  if self.refresh_x and x >= self.refresh_x - 12 and x < self.sort_x - 4 then
    self.busy = true
    self:draw(); S.refresh_sync("fast")
    M.rescan(true)
    return
  end
  if self.sort_x and x >= self.sort_x then
    for i, m in ipairs(SORTS) do
      if m == sort then sort = SORTS[i % #SORTS + 1]; break end
    end
    M.render("text")
  end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local ic = A.icon("library", 160)
  local cy = self.y + self.h // 2 - 260
  if ic then S.image(ic, (self.w - 160) // 2, cy, ui.GRAY) end
  local fb, f = ui.font(40, true), ui.font(26, false)
  local t = filter == "comics" and "No comics yet" or "Your library is empty"
  S.text((self.w - fb:width(t)) // 2, cy + 200, t, fb)
  S.text_wrap(A.M + 40, cy + 270, "Copy books, comics and documents into the Books folder (/home/reader/Books). "
    .. "EPUB, KEPUB, MOBI, AZW3, FB2, PDF, CBZ, CBR, TXT, HTML and RTF are supported.\n\n"
    .. "Put each series in its own folder and number the files: \"Dune/01 - Dune.epub\", "
    .. "\"Snow White/Chapter 04.5.cbz\".", f, self.w - 2 * A.M - 80, 10, 4, ui.DARK)
end

local function top_page()
  local c = A.CONTENT
  local items = top_items()
  view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  view:add(Header{ x = c.x, y = c.y, w = c.w, h = 84 })
  if #items == 0 then
    view:add(Empty{ x = c.x, y = c.y + 84, w = c.w, h = c.h - 84 })
    pager = nil
    return view
  end
  pager = ui.Pager{ x = c.x, y = c.y + 84, w = c.w, h = c.h - 84, item_h = ROW_H, items = items, page = M.top_page or 1,
    draw_item = function(p, it, x, y, w, h, index)
      if it.kind == "series" then draw_series_row(it.s, x, y, w, h)
      else draw_book_row(it.b, x, y, w, h) end
      if index % p:per_page() ~= 0 and index < #p.items then S.fill(x + A.M + COVER_W + 32, y + h - 1, w - 2 * A.M - COVER_W - 32, 1, ui.LIGHT) end
    end }
  pager.press_item = function(p, it, x, y, w, h)
    if it.kind == "series" then draw_series_row(it.s, x, y, w, h, true) else draw_book_row(it.b, x, y, w, h, true) end
  end
  pager.on_item = function(p, it)
    M.top_page = p.page
    if it.kind == "series" then
      stack[#stack + 1] = { kind = "series", name = it.s.name, page = 1 }
      M.render("full")
    else
      open_book(it.b)
    end
  end
  pager.on_long_press = function(p, x, y)
    local first = (p.page - 1) * p:per_page()
    for i = 1, p:per_page() do
      local cx, cy, cw, ch = p:cell(i)
      local it = p.items[first + i]
      if it and y >= cy and y < cy + ch then
        local anchor = { x = A.W // 2 - 10, y = cy + 20, w = 20, h = ch - 40 }
        if it.kind == "series" then series_actions(it.s, anchor) else book_actions(it.b, anchor) end
        return
      end
    end
  end
  local flip = pager.flip
  pager.flip = function(self, d)
    local r = flip(self, d)
    M.top_page = self.page
    if r then visible_covers() end
    return r
  end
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
  S.text_ellipsis(A.M + 44, self.y + 18, s.name, ft, self.w - 2 * A.M - 60)
  local unit = s.kind == "comic" and "chapters" or "books"
  local sub = s.count .. " " .. unit .. " · " .. s.finished .. " read"
  if s.author and s.author ~= "" and s.kind ~= "comic" then sub = s.author .. " · " .. sub end
  S.text_ellipsis(A.M + 44, self.y + 18 + ft:height() + 4, sub, ui.font(24), self.w - 2 * A.M - 60, ui.DARK)
  -- continue card
  local cy = self.y + 120
  local nxt
  for _, b in ipairs(s.books) do if b.path == s.continue then nxt = b end end
  self.card = nil
  if nxt then
    S.rrect(A.M, cy, self.w - 2 * A.M, 150, 16, 0xEE)
    draw_cover(nxt.path, nxt.title, A.M + 20, cy + 15, 84, 120)
    local fx = A.M + 130
    local verb = nxt.status == "reading" and "Continue" or (s.started > 0 and "Up next" or "Start reading")
    S.text(fx, cy + 20, verb, ui.font(24, true), ui.DARK)
    S.text_ellipsis(fx, cy + 54, (nxt.number and (nxt.number .. " · ") or "") .. nxt.title, ui.font(30, true), self.w - fx - A.M - 40)
    S.text_ellipsis(fx, cy + 98, status_text(nxt), ui.font(22), self.w - fx - A.M - 40, ui.DARK)
    self.card = { y = cy, h = 150, book = nxt }
  end
  S.fill(0, self.y + self.h - 2, self.w, 2, ui.BLACK)
end
function SeriesHead:on_tap(x, y)
  if y < self.y + 110 and x < self.w // 2 then M.back(); return end
  if self.card and y >= self.card.y and y < self.card.y + self.card.h then open_book(self.card.book) end
end

local function series_page(entry)
  local c = A.CONTENT
  local s = M.series_by_name[entry.name]
  if not s then table.remove(stack); return top_page() end
  view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  local head = view:add(SeriesHead{ x = c.x, y = c.y, w = c.w, h = 290, s = s })
  local comic = s.kind == "comic"
  local items = {}
  for _, b in ipairs(s.books) do items[#items + 1] = { kind = "book", b = b } end
  -- open on the page holding the book to continue
  local per_h = comic and CH_ROW_H or ROW_H
  local list_h = c.h - 290
  local per = math.max(1, (list_h - 76) // per_h)
  if not entry.page_set then
    for i, it in ipairs(items) do
      if it.b.path == s.continue then entry.page = (i - 1) // per + 1 end
    end
    entry.page_set = true
  end
  pager = ui.Pager{ x = c.x, y = c.y + 290, w = c.w, h = list_h, item_h = per_h, items = items, page = entry.page or 1,
    draw_item = function(p, it, x, y, w, h, index)
      if comic then draw_chapter_row(it.b, x, y, w, h, false, it.b.path == s.continue)
      else
        draw_book_row(it.b, x, y, w, h, false, true)
        if index % p:per_page() ~= 0 and index < #p.items then S.fill(x + A.M + COVER_W + 32, y + h - 1, w - 2 * A.M - COVER_W - 32, 1, ui.LIGHT) end
      end
    end }
  pager.press_item = function(p, it, x, y, w, h)
    if comic then draw_chapter_row(it.b, x, y, w, h, true) else draw_book_row(it.b, x, y, w, h, true, true) end
  end
  pager.on_item = function(p, it) entry.page = p.page; open_book(it.b) end
  pager.on_long_press = function(p, x, y)
    local first = (p.page - 1) * p:per_page()
    for i = 1, p:per_page() do
      local cx, cy, cw, ch = p:cell(i)
      local it = p.items[first + i]
      if it and y >= cy and y < cy + ch then
        book_actions(it.b, { x = A.W // 2 - 10, y = cy + 10, w = 20, h = ch - 20 })
        return
      end
    end
  end
  local flip = pager.flip
  pager.flip = function(self, d)
    local r = flip(self, d)
    entry.page = self.page
    if r and not comic then visible_covers() end
    return r
  end
  view:add(pager)
  -- covers: the continue card (its first page for manga chapters) and, for
  -- books, the visible rows. (head.card only exists once the header has been
  -- drawn, so the book is looked up here: 0.4.2 never loaded this cover.)
  local nxt
  for _, b in ipairs(s.books) do if b.path == s.continue then nxt = b end end
  if nxt and nxt.has_cover then
    load_covers({ { path = nxt.path, w = 84, h = 120, redraw = function() head:draw() end } })
  end
  return view
end

-- ---------------------------------------------------------------- navigation

function M.render(kind)
  local top = stack[#stack]
  if top.kind == "series" then M.view = series_page(top) else M.view = top_page() end
  A.set_content(M.view, top.kind == "series" and "Series" or "Library", kind or "full")
  if not (top.kind == "series" and M.series_by_name[top.name] and M.series_by_name[top.name].kind == "comic") then
    ui.after(10, visible_covers)
  end
end

function M.back()
  if #stack > 1 then table.remove(stack); M.render("full") end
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
  if added > 0 and removed > 0 then msg = string.format("%d new, %d removed", added, removed)
  elseif added > 0 then msg = added == 1 and "1 new file in your library" or (added .. " new files in your library")
  elseif removed > 0 then msg = removed == 1 and "1 file removed" or (removed .. " files removed")
  elseif announce then msg = "Library is up to date (" .. count_files() .. (count_files() == 1 and " file)" or " files)") end
  if msg then ui.toast(msg, 2500) end
end

function M.on_reselect()
  if #stack > 1 then stack = { { kind = "top" } }; M.render("full"); return end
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
  if dir == "right" and #stack > 1 and pager and pager.page == 1 then M.back(); return end
  if pager and pager.on_swipe then pager:on_swipe(dir) end
end

return M
