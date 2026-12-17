--[[
Lectern: highlights, notes, bookmarks, favourites and the dictionary.

  Hold a word            select it; keep the finger down and drag to select
                         more, or tap another word to extend the selection;
                         then Highlight, Note, Look up (one word) or ★ Favourite
  Tap a highlight        its note, look up, favourite, change, remove
  Menu > Notes           everything saved in this book; add a note to the
                         page, the chapter or the whole book
  Menu > Look up         type a word and look it up

Data: the annotations system module (one file per book in ~/Notes/Books, also
shown by the Notes app). Dictionaries: gx.dict (StarDict, WordNet bundled).
]]

local ui = require("ui")
local ann = require("annotations")
local S = gx.screen
local W, H = S.width(), S.height()

local M = {}
local R            -- the reader state (main.lua)

function M.init(reader)
  R = reader
  R.store = ann.open(R.book)
  M.migrate_bookmarks()
end

-- 0.3.0 kept bookmarks in the package data folder
function M.migrate_bookmarks()
  local old = R.data .. "/bookmarks-" .. R.hash .. ".txt"
  local s = gx.fs.read(old)
  if not s then return end
  for line in s:gmatch("[^\n]+") do
    local pos, label = line:match("^([^\t]*)\t?(.*)$")
    if pos and pos ~= "" then
      R.store.items[#R.store.items + 1] = { id = ann.new_id(), kind = "bookmark", scope = "page", pos = pos,
        label = label, chapter = label:match("^(.-) %- ") or "", created = gx.time.now(), modified = gx.time.now() }
    end
  end
  R.store:sort()
  R.store:save()
  gx.fs.remove(old)
  gx.log("moved old bookmarks to " .. R.store.file)
end

-- ---------------------------------------------------------------- where am I

local function here()
  local view = R.view
  local p = view:book_pages()
  return { pos = view:position(), chapter = R.chapter_label() or "", page = p,
           percent = math.floor(view:progress() * 100 + 0.5) }
end
M.here = here

local function on_this_page(it)
  if not it.pos then return false end
  if R.kind == "reflow" then
    local sp, w = it.pos:match("^r1:(%d+):(%d+)")
    sp, w = tonumber(sp), tonumber(w)
    if sp ~= R.view.cur.spine then return false end
    local a, b = R.view:page_words()
    return w >= a and w <= b
  end
  return it.pos:match("^p1:(%d+)") == R.view:position():match("^p1:(%d+)")
end
M.on_this_page = on_this_page

function M.bookmark_here()
  for _, it in ipairs(R.store.items) do
    if it.kind == "bookmark" and on_this_page(it) then return it end
  end
end

function M.toggle_bookmark()
  local b = M.bookmark_here()
  if b then
    R.store:remove(b.id)
    ui.toast(tr("Bookmark removed"))
  else
    local h = here()
    h.kind, h.scope = "bookmark", "page"
    h.label = (h.chapter ~= "" and (h.chapter .. " · ") or "") .. (h.page and (trf("page %s", h.page)) or (h.percent .. "%"))
    R.store:add(h)
    ui.toast(tr("Page bookmarked"))
  end
  R.draw_page()
  ui.request_refresh("text")
end

-- marks for the current chapter (for reflow:draw)
function M.marks(extra)
  local out = {}
  if R.kind ~= "reflow" then return out end
  local style = gx.package.setting("highlight_style", "gray")
  local notes = gx.package.setting("show_note_marks", true)
  for _, it in ipairs(R.store:ranges(R.view.cur.spine)) do
    out[#out + 1] = { w0 = it.w0, w1 = it.w1, style = style, note = notes and it.note ~= nil and it.note ~= "", item = it }
  end
  if extra then out[#out + 1] = extra end
  return out
end

function M.highlight_at(word)
  for _, it in ipairs(R.store:ranges(R.view.cur.spine)) do
    if word >= it.w0 and word <= it.w1 then return it end
  end
end

-- ---------------------------------------------------------------- dictionary

local function wrap_lines(text, f, maxw)
  local lines = {}
  for para in (text .. "\n"):gmatch("(.-)\n") do
    if para == "" then lines[#lines + 1] = ""
    else
      local indent = para:match("^(%s*)")
      local rest = para
      while #rest > 0 do
        local n = f:fit(rest, maxw)
        if n >= #rest then lines[#lines + 1] = rest; break end
        local cut = rest:sub(1, n):match(".*()%s") or n
        if cut < 2 then cut = n end
        lines[#lines + 1] = rest:sub(1, cut)
        rest = indent .. rest:sub(cut + 1):gsub("^%s+", "")
        if rest == indent then break end
      end
    end
  end
  return lines
end

--[[ A card over the lower part of the page: title, sub-title, paged text and
     buttons. o = { title, subtitle, text, buttons = {{label, on_tap}}, top = bool } ]]
function M.card(o)
  local fb, ft, fs = ui.font(28), ui.font(36, true), ui.font(22)
  local x, w = 24, W - 48
  local h = math.floor(H * 0.52)
  local y = o.top and 24 or (H - h - 24)
  local lh = fb:height() + 4
  local text_y = y + 28 + ft:height() + (o.subtitle and (fs:height() + 6) or 0) + 18
  local text_h = h - (text_y - y) - 120
  local per = math.max(1, text_h // lh)
  local lines = wrap_lines(o.text or "", fb, w - 64)
  local pages = math.max(1, math.ceil(#lines / per))
  local page = 1
  local ov = { x = x, y = y, w = w, h = h, kind = "popover", views = {} }
  local function draw()
    S.rrect(x - 3, y - 3, w + 6, h + 6, 22, ui.BLACK)
    S.rrect(x, y, w, h, 20, ui.WHITE)
    S.text_ellipsis(x + 32, y + 24, o.title or "", ft, w - 64 - 120)
    if o.subtitle then S.text_ellipsis(x + 32, y + 28 + ft:height(), o.subtitle, fs, w - 64, ui.DARK) end
    S.fill(x + 32, text_y - 10, w - 64, 2, ui.LIGHT)
    for i = 1, per do
      local l = lines[(page - 1) * per + i]
      if not l then break end
      S.text(x + 32, text_y + (i - 1) * lh, l, fb)
    end
    if pages > 1 then
      local t = string.format("%d / %d", page, pages)
      S.text(x + w - 32 - fs:width(t), y + 34, t, fs, ui.DARK)
    end
    for _, v in ipairs(ov.views) do v:draw() end
  end
  ov.draw = draw
  local n = #o.buttons + (pages > 1 and 2 or 0)
  local bw = (w - 48 - (n - 1) * 12) // n
  local bx = x + 24
  local function btn(label, fn)
    local b = ui.Button{ x = bx, y = y + h - 24 - 84, w = bw, h = 84, label = label, font = ui.font(26, true) }
    b.on_tap = fn
    ov.views[#ov.views + 1] = b
    bx = bx + bw + 12
    return b
  end
  if pages > 1 then
    btn("‹", function() if page > 1 then page = page - 1; ov.draw(); ui.request_refresh("text") end end)
  end
  for _, b in ipairs(o.buttons) do btn(b.label, function() if b.keep ~= true then ui.close_overlay(ov) end; if b.on_tap then b.on_tap(ov) end end) end
  if pages > 1 then
    btn("›", function() if page < pages then page = page + 1; ov.draw(); ui.request_refresh("text") end end)
  end
  ov.on_tap = function() return true end
  ui.open_overlay(ov)
  return ov
end

function M.define(word, top, after)
  local dicts = gx.dict and gx.dict.list() or {}
  if #dicts == 0 then
    M.card{ title = word, top = top, text = tr("No dictionary is installed.\n\nCopy a StarDict dictionary (.ifo, .idx and .dict or .dict.dz files) into the Dictionaries folder on the SD card (/home/reader/Dictionaries) over USB or FTP. GlyphexOS images include the WordNet English dictionary."),
      buttons = { { label = tr("Close") } } }
    return
  end
  local results = gx.dict.lookup(word) or {}
  local idx = 1
  -- remember it for the Dictionary app ("Words from your books", flashcards)
  if results[1] then
    local line = string.format("%d\t%s\t%s\n", gx.time.now(), (results[1].word or word):gsub("[\t\n]", " "),
                               (R.book.title or ""):gsub("[\t\n]", " "))
    gx.fs.mkdir("/home/reader/.local/share/glyphex")
    gx.fs.write("/home/reader/.local/share/glyphex/lookups.tsv", line, true)
  end
  local dict_app = gx.packages.get and gx.packages.get("org.glyphex.dictionary")
  local function show()
    local r = results[idx]
    local buttons = { { label = tr("Close"), on_tap = after } }
    if r and dict_app then
      table.insert(buttons, 1, { label = tr("More"), on_tap = function() gx.packages.launch("org.glyphex.dictionary", "word:" .. r.word) end })
    end
    if #results > 1 then
      table.insert(buttons, 1, { label = trf("Next (%s/%s)", idx, #results), on_tap = function()
        idx = idx % #results + 1; show() end })
    end
    if not r then
      local similar = gx.dict.prefix(word:sub(1, math.max(3, #word - 2)), 8)
      M.card{ title = word, top = top, subtitle = tr("Not found"),
        text = trf("“%s” is not in %s.%s", word, (#dicts == 1 and dicts[1].name or tr("your dictionaries")), (#similar > 0 and (trf("\n\nSimilar words:\n%s", table.concat(similar, ", "))) or "")),
        buttons = { { label = tr("Search…"), on_tap = function() M.search() end }, { label = tr("Close"), on_tap = after } } }
      return
    end
    M.card{ title = r.word, top = top,
            subtitle = r.dict .. (r.form_of and (trf("  ·  for “%s”", r.form_of)) or ""),
            text = r.text, buttons = buttons }
  end
  show()
end

function M.search()
  ui.ask_text{ title = tr("Look up a word"), placeholder = tr("Word"), done_label = tr("Look up"), allow_empty = false,
    max_len = 60, on_done = function(t) M.define(t) end }
end

-- ---------------------------------------------------------------- notes

local function edit_note(it, title, on_saved)
  ui.edit_text{ title = title or tr("Note"), text = it.note or "", placeholder = tr("Write your note…"),
    hint = it.text and it.text ~= "" and ("“" .. (#it.text > 160 and (it.text:sub(1, 157) .. "…") or it.text) .. "”") or
           (ann.describe(it) ~= "" and ann.describe(it) or nil),
    done_label = tr("Save"),
    on_done = function(t)
      it.note = t ~= "" and t or nil
      if it.id and R.store:get(it.id) then R.store:update(it) else R.store:add(it) end
      ui.toast(t ~= "" and tr("Note saved") or tr("Note removed"))
      if on_saved then on_saved(it) end
    end }
end
M.edit_note = edit_note

--- Add a note to the page, the chapter or the whole book.
function M.add_note(scope)
  local h = here()
  h.kind, h.scope = "note", scope
  if scope == "book" then h.pos, h.page, h.percent = nil, nil, nil; h.chapter = nil end
  if scope == "chapter" and R.kind == "reflow" then
    local k = R.view:toc_index()
    local t = k and R.view.toc[k]
    if t and t.spine then h.pos = string.format("r1:%d:%d", t.spine, t.anchor and (R.view:chapter(t.spine).flow.anchors[t.anchor] or 0) or 0) end
    h.page = nil
  end
  local titles = { page = tr("Note on this page"), chapter = trf("Note on %s", (h.chapter ~= "" and h.chapter or tr("this chapter"))),
                   book = trf("Note on %s", (R.book.title or tr("this book"))) }
  edit_note(h, titles[scope], function() R.draw_page(); ui.request_refresh("text") end)
end

function M.add_note_menu()
  ui.dialog{ title = tr("Add a note"), text = tr("What is the note about?"),
    buttons = { { label = tr("This page"), on_tap = function() M.add_note("page") end },
                { label = tr("Chapter"), on_tap = function() M.add_note("chapter") end },
                { label = tr("Whole book"), on_tap = function() M.add_note("book") end } } }
end

function M.favorite_chapter(entry)
  local pos
  if entry and entry.spine then
    pos = string.format("r1:%d:%d", entry.spine, entry.anchor and (R.view:chapter(entry.spine).flow.anchors[entry.anchor] or 0) or 0)
  elseif entry and entry.page then
    pos = string.format("p1:%d:0", entry.page)
  end
  for _, it in ipairs(R.store.items) do
    if it.kind == "favorite" and it.pos == pos then R.store:remove(it.id); ui.toast(tr("Removed from favourites")); return end
  end
  R.store:add{ kind = "favorite", scope = "chapter", pos = pos, chapter = entry and entry.title or R.chapter_label() }
  ui.toast(tr("Chapter added to favourites"))
end

-- ---------------------------------------------------------------- selection

local sel             -- { spine, a, b, anchor }

local function sel_range() return math.min(sel.a, sel.b), math.max(sel.a, sel.b) end

local function show_selection(ov_draw)
  local a, b = sel_range()
  R.draw_page({ w0 = a, w1 = b, style = "select" })
  if ov_draw then ov_draw() end
  ui.request_refresh("typing")
end

function M.cancel_selection(ov)
  sel = nil
  if ov then ui.close_overlay(ov) end
  R.draw_page()
  ui.request_refresh("text")
end

local function save_highlight(extra)
  local a, b = sel_range()
  local text = R.view:words_text(a, b)
  -- quotation marks around the selection are not part of the passage
  text = text:gsub("^[\"']+", ""):gsub("^\xe2\x80[\x98\x9c]", ""):gsub("[\"']+$", ""):gsub("\xe2\x80[\x99\x9d]$", "")
  local h = here()
  local it = { kind = "highlight", scope = "text", spine = sel.spine, w0 = a, w1 = b, text = text,
               pos = string.format("r1:%d:%d", sel.spine, a), chapter = h.chapter, page = h.page, percent = h.percent }
  for k, v in pairs(extra or {}) do it[k] = v end
  return it
end

--- Long-press on the page: start selecting at the word under the finger.
function M.start_selection(x, y)
  if R.kind ~= "reflow" then return false end
  local wd = R.view:word_at(x, y, 6) or R.view:word_at(x, y, 24)
  if not wd then return false end
  sel = { spine = R.view.cur.spine, a = wd.word, b = wd.word }
  local bar_top = y > H * 0.55
  local BH = 236
  local by = bar_top and 16 or (H - BH - 16)
  local ov = { x = 0, y = 0, w = W, h = H, kind = "popover", modal = true, views = {} }
  local function draw_bar()
    S.rrect(13, by - 3, W - 26, BH + 6, 22, ui.BLACK)
    S.rrect(16, by, W - 32, BH, 20, ui.WHITE)
    local a, b = sel_range()
    local t = R.view:words_text(a, b)
    local f = ui.font(24)
    S.text_ellipsis(44, by + 20, "“" .. t .. "”", ui.font(26, true), W - 88)
    S.text_ellipsis(44, by + 20 + 40, a == b and tr("Drag, or tap another word, to select more") or
                    trf("%d words · drag or tap a word to change the end", b - a + 1), f, W - 88, ui.DARK)
    -- the dictionary looks up single words: greyed out for a passage
    if ov.lookup then ov.lookup.disabled = a ~= b end
    for _, v in ipairs(ov.views) do v:draw() end
  end
  ov.draw = draw_bar
  local function redraw() show_selection(function() ov.draw() end) end
  local labels = {
    { tr("Highlight"), function()
        local it = R.store:add(save_highlight())
        M.cancel_selection(ov)
        ui.toast(tr("Highlighted"))
        return it
      end },
    { tr("Note"), function()
        local it = save_highlight()
        M.cancel_selection(ov)
        edit_note(it, tr("Note on this passage"), function() R.draw_page(); ui.request_refresh("text") end)
      end },
    { tr("Look up"), function()
        local a, b = sel_range()
        if a ~= b then return end
        local word = R.view:words_text(a, a)
        M.cancel_selection(ov)
        M.define(word, not bar_top)
      end },
    { "", function()                         -- copy the passage (the system clipboard)
        local a, b = sel_range()
        local t = R.view:words_text(a, b)
        M.cancel_selection(ov)
        if t and t ~= "" then gx.clipboard.set(t); ui.toast(tr("Copied"), 1500) end
      end },
    { "", function()
        R.store:add(save_highlight({ favorite = true }))
        M.cancel_selection(ov)
        ui.toast(tr("Saved to favourites"))
      end },
    { "", function() M.cancel_selection(ov) end },
  }
  local widths = { 200, 140, 180, 104, 104, 104 }
  local total = 0
  for _, w in ipairs(widths) do total = total + w end
  local gap = (W - 32 - 56 - total) // (#widths - 1)
  local bx = 44
  for i, l in ipairs(labels) do
    local icons = { [4] = "copy", [5] = "star", [6] = "close" }
    local b = ui.Button{ x = bx, y = by + BH - 24 - 92, w = widths[i], h = 92, label = l[1],
                         icon = icons[i] and ui.icon(icons[i], 44), style = i == 1 and "filled" or "outline",
                         font = ui.font(28, true) }
    b.on_tap = l[2]
    ov.views[#ov.views + 1] = b
    if i == 3 then ov.lookup = b end
    bx = bx + widths[i] + gap
  end
  function ov.on_tap(tx, ty)
    if ty >= by and ty < by + BH then return true end
    local wd2 = R.view:word_at(tx, ty, 10)
    if not wd2 then M.cancel_selection(ov); return true end
    sel.b = wd2.word
    redraw()
    return true
  end
  -- the finger that started the selection can drag it further before lifting
  function ov.on_hold_drag(phase, tx, ty)
    if not sel then return end
    if ty < by or ty >= by + BH then
      local wd2 = R.view:word_at(tx, ty, 10)
      if wd2 and wd2.word ~= sel.b then sel.b = wd2.word; redraw(); return end
    end
    if phase == "up" then ui.request_refresh("text") end
  end
  ui.open_overlay(ov)
  redraw()
  return true
end

--- Tap on a highlight: show it with its actions.
function M.open_highlight(it)
  local text = "“" .. (it.text or "") .. "”"
  if it.note and it.note ~= "" then text = text .. "\n\nNote:\n" .. it.note end
  local where = ann.describe(it)
  M.card{ title = it.favorite and tr("Favourite highlight") or tr("Highlight"), subtitle = where ~= "" and where or nil,
    text = text,
    buttons = {
      { label = it.note and tr("Edit note") or tr("Add note"), on_tap = function()
          edit_note(it, tr("Note on this passage"), function() R.draw_page(); ui.request_refresh("text") end) end },
      { label = tr("Look up"), on_tap = function() M.define((it.text or ""):match("[%w’'%-]+") or "") end },
      { label = it.favorite and tr("Unfavourite") or tr("Favourite"), on_tap = function()
          it.favorite = not it.favorite or nil; R.store:update(it); ui.toast(it.favorite and tr("Starred") or tr("Unstarred")) end },
      { label = tr("Remove"), on_tap = function()
          R.store:remove(it.id); R.draw_page(); ui.request_refresh("text"); ui.toast(tr("Highlight removed")) end },
    } }
end

-- ---------------------------------------------------------------- notes screen

local FILTERS = { { "all", tr("All") }, { "highlight", tr("Highlights") }, { "note", tr("Notes") }, { "bookmark", tr("Bookmarks") },
                  { "favorite", tr("Favourites") } }

local ICON = { highlight = "highlight", note = "note", bookmark = "bookmark", favorite = "star" }

function M.goto_item(it)
  if not it.pos then return end
  R.history[#R.history + 1] = R.view:position()
  R.view:goto_position(it.pos)
  R.schedule_save()
end

--- The list of everything saved in this book (menu > Notes).
function M.notes_screen(filter)
  filter = filter or "all"
  local TOP = 120
  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local pager
  local function items()
    local out = R.store:filter(filter)
    if #out == 0 then out = { { empty = true } } end
    return out
  end
  local Header = ui.class(ui.View)
  function Header:draw_self()
    S.fill(0, 0, W, TOP, ui.WHITE)
    ui.draw_icon("back", 16, 0, 80, TOP, 44)
    S.text_ellipsis(100, 18, tr("Notes"), ui.font(34, true), W - 400)
    S.text_ellipsis(100, 18 + 44, R.book.title or "", ui.font(22), W - 400, ui.DARK)
    S.fill(0, TOP - 3, W, 3, ui.BLACK)
  end
  function Header:on_tap(x) if x < 100 then ui.pop_screen() end end
  screen:add(Header{ x = 0, y = 0, w = W, h = TOP })
  local add = screen:add(ui.Button{ x = W - 24 - 260, y = 22, w = 260, h = TOP - 44, label = tr("+ Add note"), style = "filled" })
  add.on_tap = function() M.add_note_menu() end
  -- filter chips
  local Chips = ui.class(ui.View)
  function Chips:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local x = 24
    local f = ui.font(24, true)
    self.rects = {}
    for _, fl in ipairs(FILTERS) do
      local n = #R.store:filter(fl[1])
      local t = fl[2] .. (fl[1] ~= "all" and n > 0 and (" " .. n) or "")
      local w = f:width(t) + 40
      local on = fl[1] == filter
      S.rrect(x, self.y + 16, w, 60, 30, on and ui.BLACK or ui.WHITE)
      if not on then S.rrect_outline(x, self.y + 16, w, 60, 30, 2, ui.BLACK) end
      S.text(x + 20, self.y + 16 + (60 - f:height()) // 2, t, f, on and ui.WHITE or ui.BLACK)
      self.rects[#self.rects + 1] = { x = x, w = w, id = fl[1] }
      x = x + w + 12
    end
  end
  function Chips:on_tap(x)
    for _, r in ipairs(self.rects or {}) do
      if x >= r.x and x < r.x + r.w then
        filter = r.id
        pager:set_items(items())
        pager.page = 1
        ui.redraw_all("text")
        return
      end
    end
  end
  screen:add(Chips{ x = 0, y = TOP, w = W, h = 92 })
  pager = screen:add(ui.Pager{ x = 0, y = TOP + 92, w = W, h = H - TOP - 92, item_h = 168, items = items(),
    draw_item = function(_, it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      if it.empty then
        S.text_wrap(40, y + 40, filter == "all" and tr("Nothing saved in this book yet. Hold a word to highlight it, or tap “+ Add note”.") or tr("Nothing here yet."), ui.font(26), w - 80, 4, 4, ui.DARK)
        return
      end
      ui.draw_icon(it.favorite and "star" or ICON[it.kind] or "note", 32, y + 24, 48, 48, 40, ui.BLACK, false)
      local tx = 104
      local f, fs = ui.font(26, it.kind ~= "highlight"), ui.font(22)
      local main
      if it.kind == "highlight" then main = "“" .. (it.text or "") .. "”"
      elseif it.kind == "bookmark" then main = it.label or ann.describe(it)
      elseif it.kind == "favorite" then main = trf("Favourite chapter: %s", (it.chapter or ""))
      else main = trf("%s note%s", ann.SCOPE_LABEL[it.scope or "page"], (it.scope == "chapter" and it.chapter and (": " .. it.chapter) or "")) end
      local lines = S.text_wrap(tx, y + 20, main, f, w - tx - 40, 2, 2)
      local ny = y + 20 + lines * (f:height() + 2) + 4
      if it.note and it.note ~= "" then
        S.text_wrap(tx, ny, it.note, fs, w - tx - 40, 2, 2, ui.BLACK)
      end
      local where = ann.describe(it)
      S.text_ellipsis(tx, y + h - 20 - fs:height(), (it.favorite and tr("Favourite · ") or "") .. where, fs, w - tx - 40, ui.DARK)
      S.fill(40, y + h - 1, w - 80, 1, ui.LIGHT)
    end,
    on_item = function(_, it)
      if it.empty then return end
      local buttons = {}
      if it.pos then buttons[#buttons + 1] = { label = tr("Go to"), on_tap = function() M.goto_item(it); ui.pop_screen(); R.redraw_reader() end } end
      buttons[#buttons + 1] = { label = it.note and it.note ~= "" and tr("Edit note") or tr("Add note"), on_tap = function()
        edit_note(it, nil, function() pager:set_items(items()); ui.redraw_all("text") end) end }
      buttons[#buttons + 1] = { label = tr("Delete"), on_tap = function()
        R.store:remove(it.id); pager:set_items(items()); ui.redraw_all("text") end }
      buttons[#buttons + 1] = { label = tr("Close") }
      local body = it.text and ("“" .. it.text .. "”") or ""
      if it.note and it.note ~= "" then body = body .. (body ~= "" and "\n\n" or "") .. it.note end
      ui.dialog{ title = (ann.KIND_LABEL[it.kind] or tr("Note")) .. (ann.describe(it) ~= "" and (" · " .. ann.describe(it)) or ""),
                 text = body ~= "" and body or nil, buttons = buttons }
    end,
  })
  ui.push_screen(screen)
end

return M
