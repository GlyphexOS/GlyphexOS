--[[
Bible: the reader. One chapter at a time, laid out in pages.

  - verse numbers, paragraphs (¶) or one verse per line
  - KJV's added words in italics, the words of Jesus in bold (when the text
    marks them), Strong's numbers behind the words (tap a word)
  - highlights (four styles), bookmarks and notes shown in the text
  - a second translation side by side (parallel)
  - tap a verse for: highlight, bookmark, note, compare, cross references
  - swipe or tap the edges to turn pages; the chapter after follows on
  - a reading plan's day can be read straight through (R.open_plan)
]]

local ui = require("ui")
local store = require("store")
local C = require("core")
local S = gx.screen
local W, H = ui.W, ui.H

local R = {}
local TOP, BOT = 104, 78

-- ---------------------------------------------------------------- fonts

local fonts = {}
local function font(kind, size)
  size = size or store.cfg.size
  local fam = store.cfg.serif and "Noto Serif" or "Noto Sans"
  local k = kind .. size .. fam
  if not fonts[k] then
    if kind == "it" then fonts[k] = gx.font.get(size, false, fam, true)
    elseif kind == "b" then fonts[k] = gx.font.get(size, true, fam, false)
    elseif kind == "num" then fonts[k] = gx.font.get(math.max(16, size * 6 // 10), true, "sans")
    else fonts[k] = gx.font.get(size, false, fam, false) end
  end
  return fonts[k]
end
R.font = font

-- ---------------------------------------------------------------- tokens

--[[ a verse -> { para = bool, words = { {t, kind = nil|"it"|"b", s = "G3056,G..."} } } ]]
local function tokens(text)
  local out = { words = {} }
  local added, jesus = false, false
  local i, n = 1, #text
  local cur, cur_kind = {}, nil
  local attach = false               -- right after "]" or "{...}": punctuation joins the word before
  local function push()
    if #cur > 0 then
      local w = table.concat(cur)
      out.words[#out.words + 1] = { t = w, kind = cur_kind }
      cur = {}
    end
  end
  while i <= n do
    local c = text:sub(i, i)
    if c == "\3" then jesus = true; i = i + 1
    elseif c == "\4" then jesus = false; i = i + 1
    elseif c == "[" then push(); added = true; attach = false; i = i + 1
    elseif c == "]" then push(); added = false; attach = true; i = i + 1
    elseif c == "{" then
      local e = text:find("}", i, true) or n
      local s = text:sub(i + 1, e - 1)
      push()
      local last = out.words[#out.words]
      if last then last.s = s end
      attach = true
      i = e + 1
    elseif text:sub(i, i + 1) == "¶" then
      if #out.words == 0 and #cur == 0 then out.para = true end
      i = i + 2
    elseif c == " " then push(); attach = false; i = i + 1
    elseif attach and #cur == 0 and c:match("[%p]") and out.words[#out.words] then
      local last = out.words[#out.words]
      last.t = last.t .. c
      i = i + 1
    else
      attach = false
      if #cur == 0 then
        cur_kind = added and "it" or (jesus and "b") or nil
      end
      cur[#cur + 1] = c
      i = i + 1
    end
  end
  push()
  return out
end
R.tokens = tokens

-- ---------------------------------------------------------------- layout

--[[ lays verses out in a column of width w: returns lines { {runs, y, verse}, ... } and their height.
     run = { x, t, f, v, s, kind } ]]
local function layout_column(verses, w, opts)
  local size = store.cfg.size
  local lh = font("r"):height() + store.cfg.spacing
  local lines = {}
  local line = { runs = {} }
  local x = 0
  local fnum = font("num")
  local sp = font("r"):width(" ")
  local function newline(gap)
    if #line.runs > 0 or gap then
      lines[#lines + 1] = line
      line = { runs = {}, gap = gap }
    end
    x = 0
  end
  for vi, vs in ipairs(verses) do
    local tk = vs.tok
    local verse_line = opts.verse_lines or store.cfg.layout == "verse"
    if vi == 1 then
      -- nothing
    elseif verse_line then newline()
    elseif tk.para then newline(true) end
    if store.cfg.verse_numbers or verse_line then
      local nt = tostring(vs.v)
      if x > 0 then x = x + 4 end
      -- the number stays with the verse's first word
      local first = tk.words[1]
      local need = fnum:width(nt) + 6 + (first and font(first.kind == "it" and "it" or "r"):width(first.t) or 0)
      if x > 0 and x + need > w then newline() end
      line.runs[#line.runs + 1] = { x = x, t = nt, f = fnum, v = vs.v, num = true }
      line.verse = line.verse or vs.v
      x = x + fnum:width(nt) + 6
    end
    for _, wd in ipairs(tk.words) do
      local f = wd.kind == "it" and store.cfg.added ~= "plain" and font("it")
             or (wd.kind == "b" and store.cfg.jesus == "bold" and font("b")) or font("r")
      local tw = f:width(wd.t)
      if x + tw > w and x > 0 then newline() end
      line.runs[#line.runs + 1] = { x = x, t = wd.t, f = f, v = vs.v, s = wd.s, kind = wd.kind }
      line.verse = line.verse or vs.v
      x = x + tw + sp
    end
  end
  newline()
  local y = 0
  for _, l in ipairs(lines) do
    if l.gap then y = y + lh // 2 end
    l.y = y
    y = y + lh
  end
  return lines, y, lh
end

-- ---------------------------------------------------------------- the reader screen

local function verse_marks(code, ch)
  local m = {}
  for _, mk in ipairs(store.marks) do
    local c2, h2, v2 = C.split_key(mk.ref)
    if c2 == code and h2 == ch and v2 then
      m[v2] = m[v2] or {}
      m[v2][mk.kind] = mk
    end
  end
  return m
end

local Study                               -- study.lua (cross references, Strong's, compare), set by main

function R.set_study(s) Study = s end

function R.open(code, ch, verse, opts)
  opts = opts or {}
  local b, tid = C.current()
  if not b then ui.toast("Download a Bible first") return end
  local st = { code = code, ch = ch, page = 1, pages = {}, plan = opts.plan, sel = nil }
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local view

  local M = store.cfg.margins
  local text_h = H - TOP - BOT - 24

  local function build()
    b, tid = C.current()
    local vs = b:chapter(st.code, st.ch)
    if #vs == 0 then
      -- this book or chapter is not in this translation
      st.pages = { { lines = {}, empty = true } }
      st.marks = {}
      return
    end
    for _, v in ipairs(vs) do v.tok = tokens(v.text) end
    st.marks = verse_marks(st.code, st.ch)
    st.pages = {}
    local par_id = store.cfg.parallel_on and store.cfg.parallel ~= "" and store.cfg.parallel ~= tid and store.cfg.parallel or nil
    local pb = par_id and C.bible(par_id)
    if pb then
      -- two columns, verse by verse
      local cw = (W - 2 * M - 30) // 2
      local pv = {}
      for _, v in ipairs(pb:chapter(st.code, st.ch)) do pv[v.v] = v end
      local rows = {}
      for _, v in ipairs(vs) do
        local l1, h1 = layout_column({ v }, cw, { verse_lines = true })
        local other = pv[v.v]
        local l2, h2 = {}, 0
        if other then other.tok = tokens(other.text); l2, h2 = layout_column({ other }, cw, { verse_lines = true }) end
        rows[#rows + 1] = { v = v.v, left = l1, right = l2, h = math.max(h1, h2) + 10 }
      end
      local page, y = { rows = {} }, 0
      for _, r in ipairs(rows) do
        if y + r.h > text_h and #page.rows > 0 then st.pages[#st.pages + 1] = page; page, y = { rows = {} }, 0 end
        r.y = y
        page.rows[#page.rows + 1] = r
        y = y + r.h
      end
      st.pages[#st.pages + 1] = page
      st.parallel = par_id
      st.cw = cw
    else
      st.parallel = nil
      local lines, _, lh = layout_column(vs, W - 2 * M, {})
      local page, y0 = { lines = {} }, nil
      for _, l in ipairs(lines) do
        if y0 == nil then y0 = l.y end
        if l.y - y0 + lh > text_h and #page.lines > 0 then
          st.pages[#st.pages + 1] = page
          page = { lines = {} }
          y0 = l.y
        end
        l.py = l.y - y0
        page.lines[#page.lines + 1] = l
      end
      st.pages[#st.pages + 1] = page
    end
    st.page = math.min(st.page, #st.pages)
  end

  local function page_of_verse(v)
    for i, p in ipairs(st.pages) do
      for _, l in ipairs(p.lines or {}) do for _, r in ipairs(l.runs) do if r.v == v then return i end end end
      for _, r in ipairs(p.rows or {}) do if r.v == v then return i end end
    end
    return 1
  end

  -- top bar
  local Top = ui.class(ui.View)
  function Top:draw_self()
    S.fill(0, 0, W, TOP, ui.WHITE)
    S.fill(0, TOP - 2, W, 2, ui.BLACK)
    ui.draw_icon("back", 8, 10, 92, 84, 52, ui.BLACK)
    local ft = ui.font(36, true)
    local title = C.book_name(st.code) .. " " .. st.ch
    S.text_ellipsis(110, (TOP - ft:height()) // 2, title, ft, W - 110 - 420)
    -- translation and tools on the right
    local fb = ui.font(24, true)
    local tl = C.short(tid) .. (st.parallel and (" | " .. C.short(st.parallel)) or "")
    local tw = fb:width(tl) + 40
    local x = W - 24 - 84 - 84 - 84 - tw
    S.rrect_outline(x, 22, tw, 60, 30, 2, ui.BLACK)
    S.text(x + 20, 22 + (60 - fb:height()) // 2, tl, fb)
    self.tr = { x = x, w = tw }
    ui.draw_icon("text", W - 24 - 252, 14, 84, 76, 44, ui.BLACK)
    ui.draw_icon("search", W - 24 - 168, 14, 84, 76, 44, ui.BLACK)
    ui.draw_icon("more", W - 24 - 84, 14, 84, 76, 44, ui.BLACK)
  end
  function Top:on_tap(x)
    if x < 110 then
      ui.pop_screen()
    elseif self.tr and x >= self.tr.x and x < self.tr.x + self.tr.w then
      R.choose_translation(function() build(); scr:redraw("full") end)
    elseif x >= W - 24 - 252 and x < W - 24 - 168 then
      R.text_settings(function() fonts = {}; build(); scr:redraw("full") end)
    elseif x >= W - 24 - 168 and x < W - 24 - 84 then
      if Study then Study.search() end
    elseif x >= W - 24 - 84 then
      R.menu(st, function() build(); scr:redraw("full") end)
    else
      if Study then Study.navigator(function(c2, h2) st.code, st.ch, st.page = c2, h2, 1; build(); store.visit(st.code .. " " .. st.ch, tid); scr:redraw("full") end) end
    end
  end

  -- bottom bar
  local Bot = ui.class(ui.View)
  function Bot:draw_self()
    S.fill(0, H - BOT, W, BOT, ui.WHITE)
    S.fill(0, H - BOT, W, 1, ui.LIGHT)
    local f = ui.font(22)
    local fa = ui.font(40, true)
    local t = #st.pages > 1 and string.format("%d / %d", st.page, #st.pages) or ""
    if st.plan then
      t = string.format("Day %d  ·  %d of %d", st.plan.day, st.plan.i, #st.plan.list) .. (t ~= "" and ("  ·  page " .. t) or "")
    end
    S.text((W - f:width(t)) // 2, H - BOT + (BOT - f:height()) // 2, t, f, ui.DARK)
    S.text(30, H - BOT + (BOT - fa:height()) // 2, "‹", fa)
    S.text(W - 30 - fa:width("›"), H - BOT + (BOT - fa:height()) // 2, "›", fa)
  end
  function Bot:on_tap(x) if x < W // 3 then R.flip(-1) elseif x > W * 2 // 3 then R.flip(1) end end

  -- the text
  local Text = ui.class(ui.View)
  function Text:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local p = st.pages[st.page]
    local y0 = self.y + 12
    if p.empty then
      S.text_wrap(M, y0 + 80, C.book_name(st.code) .. " " .. st.ch .. " is not in this translation. Choose another one above.",
        ui.font(30), W - 2 * M, 4, 6, ui.DARK)
      return
    end
    local function draw_line(l, x0, y, cw)
      local lh = font("r"):height() + store.cfg.spacing
      for _, r in ipairs(l.runs) do
        local mk = st.marks[r.v]
        local hl = mk and mk.highlight
        local rw = r.f:width(r.t)
        if hl and not r.num then
          local style = hl.style or 1
          if style == 1 then S.fill(x0 + r.x - 3, y - 2, rw + 10, lh - 2, 0xD8)
          elseif style == 2 then S.fill(x0 + r.x - 3, y - 2, rw + 10, lh - 2, 0xB8)
          elseif style == 3 then S.fill(x0 + r.x, y + r.f:height() + 1, rw + 6, 3, ui.BLACK)
          else for dx = 0, rw, 10 do S.fill(x0 + r.x + dx, y + r.f:height() + 1, 6, 3, ui.BLACK) end end
        end
        if st.sel == r.v and not r.num then S.fill(x0 + r.x, y + r.f:height() + 4, rw + 4, 2, ui.DARK) end
        if r.num then
          S.text(x0 + r.x, y, r.t, r.f, ui.DARK)
          if mk and mk.bookmark then S.fill(x0 + r.x - 12, y + 2, 6, r.f:height(), ui.BLACK) end
          if mk and mk.note then
            local fnum = r.f
            S.circle(x0 + r.x + fnum:width(r.t) + 4, y + 4, 5, ui.BLACK)
          end
        else
          S.text(x0 + r.x, y, r.t, r.f, ui.BLACK)
          if r.s and store.cfg.strongs and store.cfg.strongs_marks then S.fill(x0 + r.x, y + r.f:height() + 2, rw, 1, ui.MID) end
        end
      end
    end
    if p.rows then
      local cw = st.cw
      S.fill(M + cw + 14, y0, 1, self.h - 24, ui.LIGHT)
      for _, row in ipairs(p.rows) do
        for _, l in ipairs(row.left) do draw_line(l, M, y0 + row.y + l.y, cw) end
        for _, l in ipairs(row.right) do draw_line(l, M + cw + 30, y0 + row.y + l.y, cw) end
      end
    else
      for _, l in ipairs(p.lines) do draw_line(l, M, y0 + l.py, W - 2 * M) end
    end
  end

  -- what is at a point: run (with verse), and which column
  function Text:hit(x, y)
    local p = st.pages[st.page]
    local y0 = self.y + 12
    local lh = font("r"):height() + store.cfg.spacing
    local function in_line(l, x0, ly)
      if y < ly - 4 or y >= ly + lh then return nil end
      local best
      for _, r in ipairs(l.runs) do
        if x >= x0 + r.x - 8 and x < x0 + r.x + r.f:width(r.t) + 8 then return r end
        if x0 + r.x <= x then best = r end
      end
      return best
    end
    if p.rows then
      for _, row in ipairs(p.rows) do
        local col, x0 = (x < M + st.cw + 15) and row.left or row.right, (x < M + st.cw + 15) and M or (M + st.cw + 30)
        for _, l in ipairs(col) do local r = in_line(l, x0, y0 + row.y + l.y); if r then return r, x0 ~= M end end
        if y >= y0 + row.y and y < y0 + row.y + row.h then return { v = row.v } end
      end
    else
      for _, l in ipairs(p.lines or {}) do local r = in_line(l, M, y0 + l.py); if r then return r end end
    end
  end

  function Text:on_tap(x, y)
    -- the outer edges turn pages
    if x < 50 then R.flip(-1) return end
    if x > W - 50 then R.flip(1) return end
    local r, right = self:hit(x, y)
    if not r then return end
    if r.s and store.cfg.strongs and Study and not right then
      Study.strongs_popup(r, { x = x - 60, y = y, w = 120, h = 40 })
      return
    end
    st.sel = r.v
    self:draw(); ui.request_refresh("fast")
    R.verse_menu(st, r.v, { x = x - 60, y = y - 10, w = 120, h = 40 }, function()
      st.sel = nil
      st.marks = verse_marks(st.code, st.ch)
      if ui.app.root == scr then scr:redraw("text") end      -- not over a screen the menu opened
    end)
  end
  -- hold: the verse menu, also on words with Strong's numbers
  function Text:on_long_press(x, y)
    local r = self:hit(x, y)
    if not r then return end
    st.sel = r.v
    self:draw(); ui.request_refresh("fast")
    R.verse_menu(st, r.v, { x = x - 60, y = y - 10, w = 120, h = 40 }, function()
      st.sel = nil
      st.marks = verse_marks(st.code, st.ch)
      if ui.app.root == scr then scr:redraw("text") end      -- not over a screen the menu opened
    end)
  end
  function Text:on_swipe(dir)
    if dir == "left" or dir == "up" then R.flip(1) elseif dir == "right" or dir == "down" then R.flip(-1) end
  end

  local function chapter_read()
    -- a plan day: the next chapter of the day, or the day is done
    if st.plan then
      local pl = st.plan
      if pl.i < #pl.list then
        pl.i = pl.i + 1
        st.code, st.ch, st.page = pl.list[pl.i][1], pl.list[pl.i][2], 1
        return true
      end
      local ps = store.plans[pl.id]
      if ps then ps.done[pl.day] = true; store.save_plans() end
      ui.toast("Day " .. pl.day .. " done", 2500)
      st.plan = nil
      return false
    end
    local c2, h2 = C.step(st.code, st.ch, 1, b)
    if not c2 then ui.toast("The end of this Bible") return false end
    st.code, st.ch, st.page = c2, h2, 1
    return true
  end

  function R.flip(d)
    if d > 0 then
      if st.page < #st.pages then st.page = st.page + 1
      elseif chapter_read() then build()
      else return end
    else
      if st.page > 1 then st.page = st.page - 1
      else
        if st.plan then return end
        local c2, h2 = C.step(st.code, st.ch, -1, b)
        if not c2 then return end
        st.code, st.ch = c2, h2
        build()
        st.page = #st.pages
      end
    end
    store.visit(st.code .. " " .. st.ch, tid)
    scr:redraw("text")
  end

  scr:add(Top{ x = 0, y = 0, w = W, h = TOP })
  view = scr:add(Text{ x = 0, y = TOP, w = W, h = H - TOP - BOT })
  scr:add(Bot{ x = 0, y = H - BOT, w = W, h = BOT })
  st.redraw = function() build(); scr:redraw("full") end
  build()
  if verse then st.page = page_of_verse(verse); st.sel = verse end
  store.visit(st.code .. " " .. st.ch, tid)
  ui.push_screen(scr)
  if verse then ui.after(1500, function() st.sel = nil; if ui.app.root == scr then view:redraw("fast") end end) end
end

--- read a plan's day straight through
function R.open_plan(id, day)
  local list = C.plan_days(id)[day]
  if not list or #list == 0 then return end
  R.open(list[1][1], list[1][2], nil, { plan = { id = id, day = day, list = list, i = 1 } })
end

-- ---------------------------------------------------------------- verse actions

local HL_NAMES = { "Light", "Dark", "Underline", "Dashed" }

function R.verse_menu(st, v, anchor, done)
  local ref = C.ref_key(st.code, st.ch, v)
  local hl = store.mark_of(ref, "highlight")
  local bm = store.mark_of(ref, "bookmark")
  local note = store.mark_of(ref, "note")
  local items = {
    { label = hl and "Highlight: change or remove" or "Highlight", fn = function()
      local opts = {}
      for i, n in ipairs(HL_NAMES) do opts[#opts + 1] = { label = n, fn = function() store.set_mark(ref, "highlight", i); done() end } end
      if hl then opts[#opts + 1] = { label = "Remove the highlight", fn = function() store.remove_mark(ref, "highlight"); done() end } end
      ui.menu{ title = "Highlight " .. C.ref_text(st.code, st.ch, v), anchor = anchor, items = opts }
    end },
    { label = bm and "Remove bookmark" or "Bookmark", fn = function()
      if bm then store.remove_mark(ref, "bookmark") else store.set_mark(ref, "bookmark", 1) end
      ui.toast(bm and "Bookmark removed" or "Bookmarked")
      done()
    end },
    { label = note and "Edit note" or "Add a note", fn = function()
      ui.edit_text{ title = "Note on " .. C.ref_text(st.code, st.ch, v), text = note and note.note or "",
        hint = C.plain(C.current():verses(st.code, st.ch, v) or ""), done_label = "Save",
        on_done = function(t)
          if t:match("^%s*$") then store.remove_mark(ref, "note") else store.set_mark(ref, "note", 1, t) end
          done()
        end, on_cancel = done }
    end },
    { label = "Compare translations", fn = function() if Study then Study.compare(st.code, st.ch, v) end; done() end },
    { label = "Cross references", fn = function() if Study then Study.xrefs(st.code, st.ch, v) end; done() end },
  }
  if Study then
    items[#items + 1] = { label = "Words of this chapter", fn = function() Study.words(st.code, st.ch); done() end }
  end
  local ov = ui.menu{ title = C.ref_text(st.code, st.ch, v), anchor = anchor, items = items }
  if ov then
    local prev = ov.on_close
    ov.on_close = function() if prev then prev() end end
  end
end

-- ---------------------------------------------------------------- settings and choices

function R.choose_translation(after)
  local opts = {}
  for _, b in ipairs(store.installed) do opts[#opts + 1] = { id = b.id, label = b.title, sub = b.language .. "  ·  " .. C.short(b.id) } end
  if #opts == 0 then ui.toast("No Bible downloaded yet") return end
  ui.choose{ title = "Translation", options = opts, selected = store.cfg.translation, on_choose = function(id)
    store.cfg.translation = id
    store.save_cfg()
    if after then after() end
  end }
end

function R.text_settings(after)
  local scr
  local function items()
    local c = store.cfg
    return {
      { title = "Text size", right = tostring(c.size), fn = function()
        local opts = {}
        for _, n in ipairs({ 22, 26, 30, 34, 38, 44, 52 }) do opts[#opts + 1] = { id = n, label = n .. (n == 30 and "  (normal)" or "") } end
        ui.choose{ title = "Text size", options = opts, selected = c.size, on_choose = function(id) c.size = id; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Line spacing", right = tostring(c.spacing), fn = function()
        local opts = {}
        for _, n in ipairs({ 4, 8, 10, 14, 20 }) do opts[#opts + 1] = { id = n, label = tostring(n) } end
        ui.choose{ title = "Line spacing", options = opts, selected = c.spacing, on_choose = function(id) c.spacing = id; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Margins", right = tostring(c.margins), fn = function()
        local opts = {}
        for _, n in ipairs({ 24, 44, 70, 100 }) do opts[#opts + 1] = { id = n, label = tostring(n) } end
        ui.choose{ title = "Margins", options = opts, selected = c.margins, on_choose = function(id) c.margins = id; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Serif font", check = c.serif, fn = function() c.serif = not c.serif; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Layout", right = c.layout == "verse" and "A verse per line" or "Paragraphs", fn = function()
        c.layout = c.layout == "verse" and "paragraph" or "verse"; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Verse numbers", check = c.verse_numbers, fn = function() c.verse_numbers = not c.verse_numbers; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Added words in italics", sub = "Words the translators added (KJV and others)", check = c.added ~= "plain",
        fn = function() c.added = c.added == "plain" and "italic" or "plain"; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Words of Jesus in bold", sub = "Where the translation marks them", check = c.jesus == "bold",
        fn = function() c.jesus = c.jesus == "bold" and "plain" or "bold"; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Strong's numbers: tap a word", sub = "In translations that have them (KJV+)", check = c.strongs,
        fn = function() c.strongs = not c.strongs; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Show which words have Strong's", sub = "A thin line under them", check = c.strongs_marks == true,
        fn = function() c.strongs_marks = not c.strongs_marks; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Parallel translation", sub = c.parallel ~= "" and (C.short(c.parallel) .. (c.parallel_on and "  ·  on" or "  ·  off")) or "None",
        fn = function()
          local opts = { { id = "", label = "None" } }
          for _, b in ipairs(store.installed) do if b.id ~= c.translation then opts[#opts + 1] = { id = b.id, label = b.title, sub = b.language } end end
          ui.choose{ title = "Side by side with", options = opts, selected = c.parallel_on and c.parallel or "", on_choose = function(id)
            c.parallel = id; c.parallel_on = id ~= ""; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end }
        end },
    }
  end
  scr = ui.list_screen{ title = "Text", items = items(), item_h = 110, on_back = function() ui.pop_screen(); if after then after() end end }
end

function R.menu(st, after)
  ui.menu{ anchor = { x = W - 120, y = 20, w = 90, h = 70 }, items = {
    { label = "Go to a reference…", fn = function()
      ui.ask_text{ title = "Go to", placeholder = "John 3:16, Ps 23, 1 Cor 13…", done_label = "Go", allow_empty = false,
        on_done = function(t)
          local code, ch, v = C.parse_ref(t)
          if not code then ui.toast("Not a reference I know") return end
          ui.pop_screen()
          R.open(code, ch, v)
        end }
    end },
    { label = st.parallel and "Parallel: off" or "Parallel: on", fn = function()
      if store.cfg.parallel == "" then ui.toast("Choose a parallel translation in Text") return end
      store.cfg.parallel_on = not store.cfg.parallel_on
      store.save_cfg()
      after()
    end },
    { label = "Bookmark this chapter", fn = function()
      store.set_mark(C.ref_key(st.code, st.ch, 1), "bookmark", 1)
      ui.toast("Bookmarked")
      after()
    end },
    { label = "Cross references of this chapter", fn = function() if Study then Study.chapter_xrefs(st.code, st.ch) end end },
    { label = "Search this book", fn = function() if Study then Study.search(nil, { [st.code] = true }) end end },
  } }
end

return R
