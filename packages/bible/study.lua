--[[
Bible: finding and studying - the book and chapter navigator, search (with
where the hits are, book by book), comparing translations, cross references,
Strong's entries (with every use of the word), the words of a chapter.
]]

local ui = require("ui")
local store = require("store")
local C = require("core")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local Study = {}
local R                                  -- reader.lua (set by main)
function Study.set_reader(r) R = r end

-- ---------------------------------------------------------------- navigator

function Study.navigator(go)
  local b = C.current()
  if not b then return end
  go = go or function(code, ch) R.open(code, ch) end
  local books = b:books()
  local function chapters(bk)
    local items = {}
    for c = 1, bk.chapters do items[#items + 1] = { title = tostring(c), c = c } end
    local scr = ui.list_screen{ title = bk.name, items = items, item_h = 120,
      draw_item = function(it, x, y, w, h)
        S.fill(x, y, w, h, ui.WHITE)
        S.rrect_outline(x + 8, y + 8, w - 16, h - 16, 16, 2, ui.BLACK)
        local f = ui.font(32, true)
        S.text(x + (w - f:width(it.title)) // 2, y + (h - f:height()) // 2, it.title, f)
      end }
    scr.pager.cols = 6
    scr.pager.on_item = function(_, it)
      ui.pop_screen(); ui.pop_screen()
      go(bk.code, it.c)
    end
    scr:redraw("full")
  end
  local items = {}
  local last_t
  for _, bk in ipairs(books) do
    items[#items + 1] = { title = bk.name, bk = bk, t = bk.testament }
  end
  local scr = ui.list_screen{ title = "Books", items = items, item_h = 96,
    actions = { { label = "Go to…", fn = function()
      ui.ask_text{ title = "Go to", placeholder = "John 3:16, Ps 23, 1 Cor 13…", done_label = "Go", allow_empty = false,
        on_done = function(t)
          local code, ch, v = C.parse_ref(t)
          if not code then ui.toast("Not a reference I know") return end
          ui.pop_screen()
          if v then R.open(code, ch, v) else go(code, ch) end
        end }
    end } },
    draw_item = function(it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local f = ui.font(28, it.bk.code == store.cfg.last:match("^(%S+)"))
      S.text_ellipsis(x + 24, y + (h - f:height()) // 2, it.title, f, w - 70)
      local tag = it.t == "O" and "OT" or it.t == "N" and "NT" or "DC"
      local ft = ui.font(18)
      S.text(x + w - 20 - ft:width(tag), y + (h - ft:height()) // 2, tag, ft, ui.GRAY)
      S.fill(x + 20, y + h - 1, w - 40, 1, ui.LIGHT)
    end }
  scr.pager.cols = 2
  scr.pager.on_item = function(_, it)
    if it.bk.chapters == 1 then ui.pop_screen(); go(it.bk.code, 1) else chapters(it.bk) end
  end
  scr:redraw("full")
end

-- ---------------------------------------------------------------- search

local SCOPES = {
  { id = "all", label = "Whole Bible" },
  { id = "ot", label = "Old Testament" },
  { id = "nt", label = "New Testament" },
  { id = "gospels", label = "Gospels", books = { "MAT", "MRK", "LUK", "JHN" } },
  { id = "paul", label = "Paul's letters", books = { "ROM", "1CO", "2CO", "GAL", "EPH", "PHP", "COL", "1TH", "2TH", "1TI", "2TI", "TIT", "PHM" } },
  { id = "law", label = "The Law (Genesis–Deuteronomy)", books = { "GEN", "EXO", "LEV", "NUM", "DEU" } },
  { id = "wisdom", label = "Wisdom & poetry", books = { "JOB", "PSA", "PRO", "ECC", "SNG" } },
  { id = "prophets", label = "The prophets", books = { "ISA", "JER", "LAM", "EZK", "DAN", "HOS", "JOL", "AMO", "OBA", "JON", "MIC", "NAM", "HAB", "ZEP", "HAG", "ZEC", "MAL" } },
}

local function scope_books(id)
  if id == "all" then return nil end
  local set = {}
  for _, s in ipairs(SCOPES) do
    if s.id == id and s.books then for _, c in ipairs(s.books) do set[c] = true end return set end
  end
  for _, bk in ipairs(C.BOOKS) do
    if (id == "ot" and bk.testament == "O") or (id == "nt" and bk.testament == "N") then set[bk.code] = true end
  end
  return set
end

--[[ the results screen: a bar per book (where the hits are), then the verses ]]
local function show_results(query, opts, results, total, per)
  local b, tid = C.current()
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local filter
  local header = scr:add(ui.Header{ title = "“" .. query .. "”", subtitle = string.format("%d verse%s in %s", total,
    total == 1 and "" or "s", C.short(tid)) })
  -- distribution of hits
  local books = {}
  for _, bk in ipairs(b:books()) do if per[bk.code] then books[#books + 1] = { code = bk.code, n = per[bk.code], t = bk.testament } end end
  local Dist = ui.class(ui.View)
  function Dist:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    if #books == 0 then return end
    local max = 0
    for _, x in ipairs(books) do if x.n > max then max = x.n end end
    local bw = math.max(6, math.min(60, (W - 2 * M) // #books))
    local ch = self.h - 60
    self.bw = bw
    for i, x in ipairs(books) do
      local h = math.max(3, ch * x.n // max)
      local bx = M + (i - 1) * bw
      S.fill(bx + 1, self.y + 10 + ch - h, bw - 2, h, (filter == x.code) and ui.BLACK or (x.t == "N" and ui.DARK or ui.MID))
    end
    local f = ui.font(18)
    S.fill(M, self.y + 10 + ch, #books * bw, 2, ui.BLACK)
    local tip = filter and (C.book_name(filter) .. ": " .. per[filter] .. "  ·  tap again for all") or
      "Where the hits are, book by book (tap a bar)"
    S.text(M, self.y + 20 + ch, tip, f, ui.DARK)
  end
  function Dist:on_tap(x)
    if not self.bw then return end
    local i = (x - M) // self.bw + 1
    local bk = books[i]
    if not bk then return end
    filter = filter ~= bk.code and bk.code or nil
    local items = {}
    for _, r in ipairs(results) do if not filter or r.book == filter then items[#items + 1] = r end end
    Study.pager:set_items(items)
    Study.pager.page = 1
    scr:redraw("text")
  end
  local dist_h = #books > 1 and 190 or 0
  if dist_h > 0 then scr:add(Dist{ x = 0, y = 112, w = W, h = dist_h }) end
  local words = {}
  for w in query:lower():gmatch("%S+") do words[#words + 1] = w end
  local pager = scr:add(ui.Pager{ x = 0, y = 112 + dist_h, w = W, h = H - 112 - dist_h, item_h = 150, items = results,
    draw_item = function(_, r, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local fr, ft = ui.font(24, true), ui.font(24)
      S.text(x + M, y + 12, C.ref_text(r.book, r.ch, r.v), fr)
      local text = C.plain(r.text)
      if query:match("^[HGhg]%d+$") then
        -- Strong's: show the word(s) translated from it
        local key = query:upper():gsub("^(%a)0*", "%1")
        local hits = {}
        for word, s in r.text:gmatch("([^%s{%[%]]+){([^}]*)}") do
          for k in s:gmatch("[^,]+") do if k == key then hits[#hits + 1] = word end end
        end
        if #hits > 0 then text = "(" .. table.concat(hits, ", ") .. ")  " .. text end
      end
      S.text_wrap(x + M, y + 14 + fr:height(), text, ft, w - 2 * M, 3, 2, ui.BLACK)
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end })
  Study.pager = pager
  pager.on_item = function(_, r) R.open(r.book, r.ch, r.v) end
  if total > #results then
    ui.after(200, function() ui.toast("Showing the first " .. #results .. " of " .. total) end)
  end
  ui.push_screen(scr)
end

function Study.search(query, books)
  local b = C.current()
  if not b then ui.toast("Download a Bible first") return end
  local opts = { mode = "all", whole = true, scope = books and "custom" or "all" }
  local custom = books
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = "Search" })
  local edit_text = query or ""
  local Box = ui.class(ui.View)
  function Box:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.rrect_outline(M, self.y + 20, W - 2 * M, 90, 45, 3, ui.BLACK)
    local f = ui.font(32)
    S.text_ellipsis(M + 36, self.y + 20 + (90 - f:height()) // 2, edit_text ~= "" and edit_text or "Words, a phrase, or a Strong's number (G26)",
      f, W - 2 * M - 72, edit_text ~= "" and ui.BLACK or ui.GRAY)
    local y = self.y + 140
    local fb, fs = ui.font(26, true), ui.font(22)
    local function chips(label, list, cur, row)
      S.text(M, y, label, fs, ui.DARK)
      local x = M
      self.rows[row] = { y = y + 34, items = {} }
      for _, c in ipairs(list) do
        local cw = fb:width(c[2]) + 40
        if x + cw > W - M then break end
        if cur == c[1] then S.rrect(x, y + 34, cw, 60, 30, ui.BLACK) else S.rrect_outline(x, y + 34, cw, 60, 30, 2, ui.BLACK) end
        S.text(x + 20, y + 34 + (60 - fb:height()) // 2, c[2], fb, cur == c[1] and ui.WHITE or ui.BLACK)
        table.insert(self.rows[row].items, { x = x, w = cw, id = c[1] })
        x = x + cw + 12
      end
      y = y + 120
    end
    self.rows = {}
    chips("Find", { { "all", "All the words" }, { "phrase", "The phrase" }, { "any", "Any word" } }, opts.mode, 1)
    chips("Match", { { true, "Whole words" }, { false, "Parts of words" } }, opts.whole, 2)
    local sc = { { "all", "All" }, { "ot", "OT" }, { "nt", "NT" }, { "more", opts.scope ~= "all" and opts.scope ~= "ot" and opts.scope ~= "nt" and
      (opts.scope == "custom" and "This book" or "Other…") or "Other…" } }
    chips("In", sc, (opts.scope == "all" or opts.scope == "ot" or opts.scope == "nt") and opts.scope or "more", 3)
    -- history of searches
    S.text(M, y + 10, "Try: “love one another”, “faith hope charity”, “G26” (agapē), “H7225”", fs, ui.DARK)
  end
  function Box:on_tap(x, y)
    if y < self.y + 120 then
      ui.ask_text{ title = "Search", text = edit_text, placeholder = "Words or a phrase", done_label = "Search", allow_empty = false,
        on_done = function(t) edit_text = t; Study.run_search() end }
      return
    end
    for ri, row in pairs(self.rows or {}) do
      if y >= row.y and y < row.y + 60 then
        for _, c in ipairs(row.items) do
          if x >= c.x and x < c.x + c.w then
            if ri == 1 then opts.mode = c.id
            elseif ri == 2 then opts.whole = c.id
            elseif c.id == "more" then
              local o = {}
              for _, s in ipairs(SCOPES) do if s.books then o[#o + 1] = { id = s.id, label = s.label } end end
              for _, bk in ipairs(b:books()) do o[#o + 1] = { id = "book:" .. bk.code, label = bk.name } end
              ui.choose{ title = "Search in", options = o, selected = opts.scope, on_choose = function(id)
                if id:match("^book:") then custom = { [id:sub(6)] = true }; opts.scope = "custom"
                else opts.scope = id end
                self:redraw("text")
              end }
              return
            else opts.scope = c.id end
            self:redraw("text")
            return
          end
        end
      end
    end
  end
  scr:add(Box{ x = 0, y = 112, w = W, h = 600 })
  scr:add(ui.Button{ x = M, y = 112 + 620, w = W - 2 * M, h = 100, label = "Search", style = "filled", on_tap = function() Study.run_search() end })
  function Study.run_search()
    if edit_text == "" then return end
    local set = opts.scope == "custom" and custom or scope_books(opts.scope)
    local results, total, per = b:search(edit_text, { mode = opts.mode, whole = opts.whole, books = set, max = 800 })
    if total == 0 then ui.toast("Nothing found", 2500) return end
    show_results(edit_text, opts, results, total, per)
  end
  ui.push_screen(scr)
  if not query then
    ui.ask_text{ title = "Search", placeholder = "Words or a phrase", done_label = "Search", allow_empty = false,
      on_done = function(t) edit_text = t; Study.run_search() end }
  end
end

-- ---------------------------------------------------------------- compare

function Study.compare(code, ch, v)
  local items = {}
  for _, ins in ipairs(store.installed) do
    local b = C.bible(ins.id)
    local t = b and b:verses(code, ch, v)
    if t then items[#items + 1] = { id = ins.id, title = ins.title, text = C.plain(t) } end
  end
  local scr = ui.list_screen{ title = C.ref_text(code, ch, v), subtitle = "In every translation you have", items = items, item_h = 260,
    draw_item = function(it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local fr, ft = ui.font(22, true), ui.font(26)
      S.text_ellipsis(x + M, y + 14, it.title, fr, w - 2 * M, ui.DARK)
      S.text_wrap(x + M, y + 20 + fr:height(), it.text, ft, w - 2 * M, 6, 4, ui.BLACK)
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end }
  scr.pager.on_item = function(_, it)
    store.cfg.translation = it.id
    store.save_cfg()
    ui.pop_screen()
    R.open(code, ch, v)
  end
end

-- ---------------------------------------------------------------- cross references

local function xref_items(list, b)
  local items = {}
  for _, x in ipairs(list) do
    local v2 = (x.book2 == x.book and x.ch2 == x.ch) and x.v2 or x.v
    local t = b and b:verses(x.book, x.ch, x.v, v2)
    items[#items + 1] = { title = C.ref_text(x.book, x.ch, x.v, v2), sub = t and C.plain(t) or "", votes = x.votes, x = x }
  end
  return items
end

local function no_xrefs()
  ui.dialog{ title = "Cross references", text = "Cross references are not downloaded yet: Library > Study tools > Cross references (about 2 MB).",
    buttons = { { label = "Later" }, { label = "Open", on_tap = function() if Study.library then Study.library.study_tools() end end } } }
end

function Study.xrefs(code, ch, v)
  local list, err = C.bc.xrefs(code, ch, v, store.cfg.xref_min or 5)
  if not list then no_xrefs() return end
  local b = C.current()
  local items = xref_items(list, b)
  local scr = ui.list_screen{ title = "Cross references", subtitle = C.ref_text(code, ch, v) .. "  ·  " .. #items .. " found", items = items,
    item_h = 180, empty = "No cross references for this verse" .. ((store.cfg.xref_min or 5) > 0 and " (with enough votes; see Settings)." or "."),
    draw_item = function(it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local fr, ft, fv = ui.font(24, true), ui.font(24), ui.font(18)
      S.text(x + M, y + 12, it.title, fr)
      local vt = it.votes .. " votes"
      S.text(x + w - M - fv:width(vt), y + 16, vt, fv, ui.GRAY)
      S.text_wrap(x + M, y + 16 + fr:height(), it.sub, ft, w - 2 * M, 3, 2, ui.BLACK)
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end }
  scr.pager.on_item = function(_, it) R.open(it.x.book, it.x.ch, it.x.v) end
end

function Study.chapter_xrefs(code, ch)
  local b = C.current()
  local vs = b:chapter(code, ch)
  local items = {}
  local any = false
  for _, v in ipairs(vs) do
    local list = C.bc.xrefs(code, ch, v.v, math.max(20, store.cfg.xref_min or 5))
    if not list then no_xrefs() return end
    any = true
    local refs = {}
    for i = 1, math.min(6, #list) do refs[#refs + 1] = C.ref_text(list[i].book, list[i].ch, list[i].v) end
    if #refs > 0 then items[#items + 1] = { title = C.ref_text(code, ch, v.v), sub = table.concat(refs, "; "), v = v.v } end
  end
  if not any then return end
  local scr = ui.list_screen{ title = "Cross references", subtitle = C.book_name(code) .. " " .. ch .. " (the best of each verse)", items = items, item_h = 120 }
  scr.pager.on_item = function(_, it) Study.xrefs(code, ch, it.v) end
end

-- ---------------------------------------------------------------- Strong's

local heb_font
local function hebrew(s)
  -- right to left: reverse letters, keeping each letter's points with it
  local clusters, cur = {}, nil
  for _, cp in utf8.codes(s) do
    local ch = utf8.char(cp)
    if (cp >= 0x0591 and cp <= 0x05C7 and cp ~= 0x05BE and cp ~= 0x05C0 and cp ~= 0x05C3 and cp ~= 0x05C6) and cur then cur = cur .. ch
    else if cur then clusters[#clusters + 1] = cur end cur = ch end
  end
  if cur then clusters[#clusters + 1] = cur end
  local out = {}
  for i = #clusters, 1, -1 do out[#out + 1] = clusters[i] end
  return table.concat(out)
end

-- Hebrew words inside a text: right to left
local function fix_hebrew_runs(t)
  local out, run = {}, {}
  local function flush()
    if #run > 0 then out[#out + 1] = hebrew(table.concat(run)); run = {} end
  end
  for _, cp in utf8.codes(t) do
    if cp >= 0x0590 and cp <= 0x05FF then run[#run + 1] = utf8.char(cp)
    else flush(); out[#out + 1] = utf8.char(cp) end
  end
  flush()
  return table.concat(out)
end

function Study.strongs_entry(key, from_word)
  local e, err = C.bc.strongs(key)
  if not e then
    if err == "not installed" then
      ui.dialog{ title = "Strong's dictionary", text = "The Strong's dictionaries are not downloaded yet: Library > Study tools > Strong's (about 3 MB).",
        buttons = { { label = "Later" }, { label = "Open", on_tap = function() if Study.library then Study.library.study_tools() end end } } }
    else ui.toast("No entry for " .. key) end
    return
  end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = e.key .. (from_word and ("  ·  “" .. from_word .. "”") or ""), subtitle = key:sub(1, 1) == "H" and "Hebrew" or "Greek" })
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local y = self.y + 30
    local lemma_font
    if key:sub(1, 1) == "H" then
      heb_font = heb_font or gx.font.load("/usr/share/fonts/LiberationSerif-Regular.ttf", 64)
      lemma_font = heb_font
    else lemma_font = gx.font.get(64, false, "Noto Serif") end
    local lemma = key:sub(1, 1) == "H" and hebrew(e.lemma or "") or (e.lemma or "")
    if lemma_font then S.text(M, y, lemma, lemma_font) ; y = y + lemma_font:height() + 10 end
    -- Noto: the UI font has no Greek, and few of the transliteration's accents
    local heb = key:sub(1, 1) == "H"
    local fam = heb and "Liberation Serif" or "Noto Sans"            -- Hebrew letters in the texts
    local f, fb, fs = gx.font.get(28, false, fam), gx.font.get(30, true, "Noto Sans"), ui.font(24)
    S.text(M, y, (e.xlit or "") .. (e.pron and e.pron ~= "" and ("   ·   " .. e.pron) or ""), fb)
    y = y + 56
    local function para(label, text)
      if not text or text == "" then return end
      if heb then text = fix_hebrew_runs(text) end
      S.text(M, y, label, fs, ui.DARK)
      y = y + 36
      local n = f:lines(text, W - 2 * M, 12)
      S.text_wrap(M, y, text, f, W - 2 * M, 12, 6, ui.BLACK)
      y = y + n * (f:height() + 6) + 24
    end
    para("Meaning", e.def)
    para("In the King James Version", e.kjv)
    para("Origin", e.derivation)
  end
  scr:add(Body{ x = 0, y = 112, w = W, h = H - 112 - 140 })
  scr:add(ui.Button{ x = M, y = H - 124, w = W - 2 * M, h = 96, label = "Every verse with " .. e.key, style = "filled",
    on_tap = function()
      local b, tid = C.current()
      local src = b
      if not b:info().strongs then
        src = C.bible("eng-kjv2006")
        if not src then ui.toast("Download “King James Version” (with Strong's numbers) in the Library") return end
      end
      local results, total, per = src:search(e.key, { max = 800 })
      if total == 0 then ui.toast("Not found") return end
      local keep = store.cfg.translation
      if src ~= b then store.cfg.translation = "eng-kjv2006" end
      show_results(e.key, {}, results, total, per)
      store.cfg.translation = keep
    end })
  ui.push_screen(scr)
end

function Study.strongs_popup(run, anchor)
  local keys = {}
  for k in (run.s or ""):gmatch("[^,]+") do keys[#keys + 1] = k end
  if #keys == 1 then Study.strongs_entry(keys[1], run.t:gsub("[%p]+$", "")) return end
  local items = {}
  for _, k in ipairs(keys) do
    local e = C.bc.strongs(k)
    items[#items + 1] = { label = k .. (e and ("  " .. (e.def or ""):sub(1, 30)) or ""), sub = e and e.kjv and e.kjv:sub(1, 60) or nil,
      fn = function() Study.strongs_entry(k, run.t) end }
  end
  ui.menu{ title = run.t, anchor = anchor, items = items }
end

-- ---------------------------------------------------------------- words of a chapter

function Study.words(code, ch)
  local b = C.current()
  local list = b:words(code, ch)
  local items = {}
  for _, w in ipairs(list) do
    items[#items + 1] = { title = w.word, right = w.n .. "×", fn = function()
      local results, total, per = b:search(w.word, { whole = true, max = 800 })
      show_results(w.word, {}, results, total, per)
    end }
  end
  ui.list_screen{ title = "Words of " .. C.book_name(code) .. " " .. ch, subtitle = "Most used (tap: every verse in the Bible)", items = items, item_h = 96 }
end

return Study
