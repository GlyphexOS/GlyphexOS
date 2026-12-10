--[[
Bible - read and study the Bible on GlyphexOS.

  Library      download any of the public-domain translations of eBible.org
               (over 100, in many languages); several side by side
  Reading      paragraphs or verse by verse, added words in italics, words of
               Jesus in bold, text size/spacing/margins/font, parallel columns
  Marking      four highlight styles, bookmarks, notes (exported as a text file)
  Finding      a navigator, "John 3:16"-style references, full-text search
               (all words / phrase / any word, whole words, any part of the
               Bible) with where the hits are book by book
  Studying     compare a verse in every translation, cross references (ranked
               by votes), Strong's Hebrew and Greek dictionaries behind the
               words of the KJV, every use of a Hebrew or Greek word, the most
               used words of a chapter
  Plans        seven reading plans (the Bible in a year, OT+NT together, NT in
               90 days, ...), read day by day, catch up when behind
  Every day    the verse of the day

Text: the Bibles are public domain (eBible.org). Study tools: Strong's
dictionaries by Open Scriptures (CC BY-SA), cross references by openbible.info
(CC BY).
]]

local ui = require("ui")
local store = require("store")
local C = require("core")
local R = require("reader")
local Study = require("study")
local Lib = require("library")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

R.set_study(Study)
Study.set_reader(R)
Study.library = Lib

-- ---------------------------------------------------------------- plans

local function plans_screen()
  local scr
  local function items()
    local out = {}
    for _, p in ipairs(C.PLANS) do
      local st = store.plans[p.id]
      local sub = p.sub
      if st then
        local open, cal, total = C.plan_today(p.id)
        local done = 0
        for _ in pairs(st.done) do done = done + 1 end
        if not open then sub = "Finished: all " .. total .. " days"
        else
          local behind = cal - done
          sub = string.format("Day %d of %d  ·  %d%%%s", open, total, math.floor(100 * done / total),
            behind > 1 and ("  ·  " .. behind .. " days behind") or (behind <= 0 and "  ·  ahead" or "  ·  on track"))
        end
      end
      out[#out + 1] = { title = p.name, sub = sub, check = st ~= nil, p = p }
    end
    return out
  end
  local function plan_screen(p)
    local st = store.plans[p.id]
    local days = C.plan_days(p.id)
    local open, cal = C.plan_today(p.id)
    local list = {}
    for d = 1, #days do
      list[#list + 1] = { title = "Day " .. d .. (d == cal and "  (today)" or ""), sub = C.reading_text(days[d]), check = st.done[d] == true, d = d }
    end
    local s2
    s2 = ui.list_screen{ title = p.name, subtitle = "Tap a day to read it; hold to mark it", items = list, item_h = 116,
      actions = { { label = "Stop", fn = function()
        ui.confirm{ title = "Stop this plan?", text = "Its progress is forgotten.", ok = "Stop", on_ok = function()
          store.plans[p.id] = nil; store.save_plans(); ui.pop_screen(); scr:set_items(items()); scr:redraw("text") end }
      end } } }
    s2.pager.page = math.max(1, ((open or #days) - 1) // s2.pager:per_page() + 1)
    s2.pager.on_item = function(_, it) ui.pop_screen(); R.open_plan(p.id, it.d) end
    function s2.pager:on_long_press(x, y)
      local per = self:per_page()
      for k = 1, per do
        local cx, cy, cw, ch = self:cell(k)
        if y >= cy and y < cy + ch then
          local it = self.items[(self.page - 1) * per + k]
          if it then
            st.done[it.d] = not st.done[it.d] or nil
            it.check = st.done[it.d] == true
            store.save_plans()
            self:redraw("text")
          end
          return
        end
      end
    end
    s2:redraw("full")
  end
  scr = ui.list_screen{ title = "Reading plans", items = items(), item_h = 120 }
  scr.pager.on_item = function(_, it)
    local p = it.p
    if store.plans[p.id] then plan_screen(p) return end
    ui.dialog{ title = p.name, text = p.sub .. "\n\n" .. #C.plan_days(p.id) .. " days. Today's reading appears on the first screen.",
      buttons = { { label = "Cancel" }, { label = "Start today", on_tap = function()
        store.plans[p.id] = { id = p.id, start = store.today(), done = {} }
        store.save_plans()
        scr:set_items(items()); scr:redraw("text")
      end } } }
  end
end

-- ---------------------------------------------------------------- highlights, bookmarks, notes

local function sort_marks(list)
  table.sort(list, function(a, b)
    local ca, ha, va = C.split_key(a.ref)
    local cb, hb, vb = C.split_key(b.ref)
    local ia, ib = C.by_code[ca] and C.by_code[ca].index or 999, C.by_code[cb] and C.by_code[cb].index or 999
    if ia ~= ib then return ia < ib end
    if ha ~= hb then return ha < hb end
    return (va or 0) < (vb or 0)
  end)
end

local function marks_screen(kind)
  local b = C.current()
  local scr
  local by_time = false
  local function items()
    local list = {}
    for _, m in ipairs(store.marks) do if m.kind == kind then list[#list + 1] = m end end
    if by_time then table.sort(list, function(a, b2) return a.time > b2.time end) else sort_marks(list) end
    local out = {}
    for _, m in ipairs(list) do
      local code, ch, v = C.split_key(m.ref)
      local t = b and v and b:verses(code, ch, v)
      out[#out + 1] = { title = C.ref_text(code, ch, v), sub = kind == "note" and m.note or (t and C.plain(t) or ""), m = m }
    end
    return out
  end
  local titles = { highlight = "Highlights", bookmark = "Bookmarks", note = "Notes" }
  scr = ui.list_screen{ title = titles[kind], items = items(), item_h = 150,
    empty = "Tap a verse while reading to add one.",
    actions = { { label = "Sort", fn = function() by_time = not by_time; scr:set_items(items()); scr:redraw("text"); ui.toast(by_time and "Newest first" or "In Bible order") end },
      kind == "note" and { label = "Export", fn = function()
        local lines = { "Bible notes (GlyphexOS)", "" }
        for _, it in ipairs(items()) do
          lines[#lines + 1] = it.title
          local code, ch, v = C.split_key(it.m.ref)
          local t = b and v and b:verses(code, ch, v)
          if t then lines[#lines + 1] = "  " .. C.plain(t) end
          lines[#lines + 1] = "  > " .. it.m.note:gsub("\n", "\n  > ")
          lines[#lines + 1] = ""
        end
        gx.fs.mkdir("/home/reader/Documents")
        local path = "/home/reader/Documents/Bible notes.txt"
        gx.fs.write(path, table.concat(lines, "\n"))
        ui.toast("Saved in Documents/Bible notes.txt", 3000)
      end } or nil },
    draw_item = function(it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local fr, ft = ui.font(24, true), ui.font(24)
      if kind == "highlight" then
        local st = it.m.style or 1
        S.fill(x + M, y + 16, 14, h - 32, st == 1 and 0xD8 or st == 2 and 0xB8 or ui.BLACK)
      end
      local tx = x + M + (kind == "highlight" and 30 or 0)
      S.text(tx, y + 14, it.title, fr)
      S.text_wrap(tx, y + 18 + fr:height(), it.sub, ft, w - tx - M, 3, 2, kind == "note" and ui.BLACK or ui.DARK)
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end }
  scr.pager.on_item = function(_, it)
    local code, ch, v = C.split_key(it.m.ref)
    R.open(code, ch, v)
  end
end

-- ---------------------------------------------------------------- settings

local function settings_screen()
  local scr
  local function items()
    local c = store.cfg
    return {
      { title = "Text", sub = "Size, spacing, font, layout, italics, parallel", fn = function() R.text_settings() end },
      { title = "Cross references to show", right = (c.xref_min or 5) <= 0 and "All" or ("≥ " .. c.xref_min .. " votes"), fn = function()
        ui.choose{ title = "Cross references", options = { { id = -100, label = "All of them" }, { id = 1, label = "With a vote or more" },
          { id = 5, label = "With 5 votes or more" }, { id = 20, label = "Only the strongest (20+)" } }, selected = c.xref_min,
          on_choose = function(id) c.xref_min = id; store.save_cfg(); scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Clear the reading history", fn = function()
        store.history = {}
        gx.fs.write("history.tsv", "")
        ui.toast("Cleared")
      end },
      { title = "About", sub = "Sources and licences", fn = function()
        ui.dialog{ title = "Bible", text = "Bible texts: public domain, from eBible.org.\n\n" ..
          "Strong's dictionaries: Open Scriptures (CC BY-SA), from James Strong's 1890/1894 dictionaries.\n\n" ..
          "Cross references: openbible.info (CC BY), drawing mostly on the Treasury of Scripture Knowledge.\n\n" ..
          "The British Crown holds rights in the King James Version in the United Kingdom.", buttons = { { label = "OK" } } }
      end },
    }
  end
  scr = ui.list_screen{ title = "Settings", items = items(), item_h = 116 }
end

-- ---------------------------------------------------------------- home

local home = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
home:add(ui.Header{ title = "Bible", back = false, actions = {
  { icon = "search", fn = function() Study.search() end },
  { icon = "settings", fn = settings_screen } } })

local Home = ui.class(ui.View)
function Home:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  self.zones = {}
  local y = self.y + 24
  local b, tid = C.current()
  local fl, fb, f = ui.font(20, true), ui.font(34, true), ui.font(26)
  if not b then
    S.text_wrap(M, y + 60, "Welcome. Download a Bible to begin: over 100 public-domain translations in many languages, " ..
      "among them the King James Version (also with Strong's numbers), the World English Bible, the American Standard " ..
      "Version, Luther 1912, the Chinese Union Version and the Reina-Valera.", ui.font(30), W - 2 * M, 10, 6, ui.DARK)
    S.rrect(M, y + 420, W - 2 * M, 100, 50, ui.BLACK)
    local t = "Get a Bible"
    S.text((W - fb:width(t)) // 2, y + 420 + (100 - fb:height()) // 2, t, fb, ui.WHITE)
    self.zones[#self.zones + 1] = { y = y + 420, h = 100, fn = function() Lib.browse(function() home:redraw("full") end) end }
    return
  end
  -- continue reading
  local code, ch = store.cfg.last:match("^(%S+) (%d+)")
  code, ch = code or "JHN", tonumber(ch) or 1
  S.rrect(M, y, W - 2 * M, 150, 24, ui.BLACK)
  S.text(M + 30, y + 22, "CONTINUE READING", fl, ui.LIGHT)
  S.text_ellipsis(M + 30, y + 54, C.book_name(code) .. " " .. ch, fb, W - 2 * M - 220, ui.WHITE)
  local t = C.short(tid)
  S.text(W - M - 30 - f:width(t), y + 60, t, f, ui.LIGHT)
  self.zones[#self.zones + 1] = { y = y, h = 150, fn = function() R.open(code, ch) end }
  y = y + 174
  -- verse of the day
  local vc, vch, vv = C.votd()
  local vt = b:verses(vc, vch, vv)
  if vt then
    S.rrect(M, y, W - 2 * M, 250, 24, ui.LIGHT)
    S.text(M + 30, y + 20, "VERSE OF THE DAY", fl, ui.DARK)
    local ft = gx.font.get(28, false, "Noto Serif", true)
    S.text_wrap(M + 30, y + 54, C.plain(vt), ft, W - 2 * M - 60, 4, 6, ui.BLACK)
    local rt = "— " .. C.ref_text(vc, vch, vv)
    S.text(W - M - 30 - ui.font(22, true):width(rt), y + 250 - 46, rt, ui.font(22, true), ui.DARK)
    self.zones[#self.zones + 1] = { y = y, h = 250, fn = function() R.open(vc, vch, vv) end }
    y = y + 274
  end
  -- today's plan readings
  for _, p in ipairs(C.PLANS) do
    if store.plans[p.id] and y < self.y + self.h - 520 then
      local open, cal, total = C.plan_today(p.id)
      if open then
        S.rrect_outline(M, y, W - 2 * M, 120, 24, 2, ui.BLACK)
        S.text(M + 30, y + 16, (p.name:upper()) .. "  ·  DAY " .. open .. " OF " .. total, fl, ui.DARK)
        S.text_ellipsis(M + 30, y + 50, C.reading_text(C.plan_days(p.id)[open]), ui.font(28, true), W - 2 * M - 60)
        if cal - open > 0 then S.text(M + 30, y + 86, (cal - open) .. " day" .. (cal - open == 1 and "" or "s") .. " to catch up", ui.font(20), ui.DARK) end
        local pid, day = p.id, open
        self.zones[#self.zones + 1] = { y = y, h = 120, fn = function() R.open_plan(pid, day) end }
        y = y + 140
      end
    end
  end
  -- the tools
  local tools = {
    { "Books", "book", function() Study.navigator() end },
    { "Search", "search", function() Study.search() end },
    { "Plans", "calendar", plans_screen },
    { "Highlights", "highlighter", function() marks_screen("highlight") end },
    { "Bookmarks", "bookmark", function() marks_screen("bookmark") end },
    { "Notes", "note", function() marks_screen("note") end },
    { "History", "refresh", function()
      local items = {}
      for _, h in ipairs(store.history) do
        local c2, h2 = h.ref:match("^(%S+) (%d+)")
        if c2 then items[#items + 1] = { title = C.book_name(c2) .. " " .. h2, right = C.short(h.translation), c = c2, h = tonumber(h2) } end
      end
      local s = ui.list_screen{ title = "History", items = items, item_h = 96, empty = "Nothing read yet." }
      s.pager.on_item = function(_, it) R.open(it.c, it.h) end
    end },
    { "Library", "download", function() Lib.screen(function() home:redraw("full") end) end },
    { "Study tools", "dictionary", Lib.study_tools },
  }
  local cols = 3
  local cw = (W - 2 * M) // cols
  local chh = 150
  for i, tl in ipairs(tools) do
    local cx, cy = M + ((i - 1) % cols) * cw, y + ((i - 1) // cols) * chh
    if cy + chh > self.y + self.h then break end
    S.rrect_outline(cx + 8, cy + 8, cw - 16, chh - 16, 20, 2, ui.BLACK)
    ui.draw_icon(tl[2], cx + (cw - 56) // 2, cy + 20, 56, 56, 48, ui.BLACK)
    local ft = ui.font(24, true)
    S.text(cx + (cw - ft:width(tl[1])) // 2, cy + 86, tl[1], ft)
    self.zones[#self.zones + 1] = { x = cx, w = cw, y = cy, h = chh, fn = tl[3] }
  end
end
function Home:on_tap(x, y)
  for _, z in ipairs(self.zones or {}) do
    if y >= z.y and y < z.y + z.h and (not z.x or (x >= z.x and x < z.x + z.w)) then z.fn() return end
  end
end
home:add(Home{ x = 0, y = 112, w = W, h = H - 112 })

ui.set_root(home)
ui.run{
  on_resume = function() home:redraw("full") end,
}
