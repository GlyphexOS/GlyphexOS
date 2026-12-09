--[[
Notes - a GlyphexOS app.

  My notes      plain text files in /home/reader/Notes (new, read, edit,
                rename, delete); readable and editable on a computer too
  Book notes    every book with highlights, notes, bookmarks or favourites
                (the annotations module, written by reading managers); open
                a book at a highlight, edit or delete notes, add a note about
                a book
  Favourites    starred highlights and favourite chapters of all books

Typing uses the system on-screen keyboard (ui.edit_text).
]]

local ui = require("ui")
local ann = require("annotations")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40
local TOP, TABS = 112, 96
local DIR = ann.DIR

local tab = "mine"
local root, list
local refresh_list    -- forward

-- ---------------------------------------------------------------- my notes (files)

local function sanitize(s)
  s = (s or ""):gsub("[/\\:%*%?\"<>|%c]", " "):gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
  if #s > 60 then s = s:sub(1, 60) end
  return s
end

local function title_of(text)
  local first = (text or ""):match("^%s*([^\n]+)") or ""
  return sanitize(first) ~= "" and sanitize(first) or "Untitled note"
end

local function my_notes()
  local out = {}
  for _, e in ipairs(gx.fs.list(DIR) or {}) do
    if not e.dir and (e.name:match("%.txt$") or e.name:match("%.md$")) then
      local p = DIR .. "/" .. e.name
      local st = gx.fs.stat(p) or {}
      local text = gx.fs.read(p) or ""
      out[#out + 1] = { file = p, name = e.name:gsub("%.%w+$", ""), mtime = st.mtime or 0, size = st.size or 0,
                        preview = text:gsub("^[^\n]*\n?", "", 1):gsub("%s+", " "):sub(1, 140), text = text }
    end
  end
  table.sort(out, function(a, b) return a.mtime > b.mtime end)
  return out
end

local function unique_file(base, except)
  local p = DIR .. "/" .. base .. ".txt"
  local n = 2
  while gx.fs.stat(p) and p ~= except do
    p = DIR .. "/" .. base .. " (" .. n .. ").txt"
    n = n + 1
  end
  return p
end

local function save_note(note, text)
  gx.fs.mkdir(DIR)
  local want = unique_file(title_of(text), note and note.file)
  local ok, err = gx.fs.write(want, text)
  if not ok then ui.toast("Could not save: " .. tostring(err)); return end
  if note and note.file ~= want then gx.fs.remove(note.file) end
  ui.toast("Saved")
  return want
end

local function date_text(ts)
  if not ts or ts == 0 then return "" end
  local now = gx.time.now()
  if now - ts < 86400 and os.date("!%d", now) == os.date("!%d", ts) then return "Today " .. os.date("!%H:%M", ts) end
  return os.date("!%d %b %Y", ts)
end

local edit_note    -- forward

-- full-screen reading view of a note
local function view_note(note)
  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local f = ui.font(30)
  local lines = {}
  for para in ((note.text or "") .. "\n"):gmatch("(.-)\n") do
    if para == "" then lines[#lines + 1] = "" else
      local rest = para
      while #rest > 0 do
        local n = f:fit(rest, W - 2 * M)
        if n >= #rest then lines[#lines + 1] = rest break end
        local cut = rest:sub(1, n):match(".*()%s") or n
        lines[#lines + 1] = rest:sub(1, cut)
        rest = rest:sub(cut + 1)
      end
    end
  end
  local lh = f:height() + 8
  local top = TOP + 20
  local per = (H - top - 140) // lh
  local page, pages = 1, math.max(1, math.ceil(#lines / per))
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(0, 0, W, H, ui.WHITE)
    ui.draw_icon("back", 8, 0, 90, TOP, 44)
    S.text_ellipsis(100, (TOP - ui.font(34, true):height()) // 2, note.name, ui.font(34, true), W - 100 - 380)
    S.fill(0, TOP - 2, W, 2, ui.BLACK)
    for i = 1, per do
      local l = lines[(page - 1) * per + i]
      if not l then break end
      S.text(M, top + (i - 1) * lh, l, f)
    end
    local fs = ui.font(24)
    local t = (pages > 1 and string.format("Page %d of %d  ·  ", page, pages) or "") .. date_text(note.mtime)
    S.text((W - fs:width(t)) // 2, H - 60, t, fs, ui.DARK)
  end
  function Body:on_tap(x, y)
    if y < TOP and x < 100 then ui.pop_screen(); refresh_list() return end
    if y > TOP then
      if x > W / 2 and page < pages then page = page + 1; self:redraw("text")
      elseif x <= W / 2 and page > 1 then page = page - 1; self:redraw("text") end
    end
  end
  function Body:on_swipe(d)
    if d == "left" or d == "up" then self:on_tap(W, H // 2) else self:on_tap(0, H // 2) end
  end
  screen:add(Body{ x = 0, y = 0, w = W, h = H })
  local edit = screen:add(ui.Button{ x = W - 24 - 170, y = 18, w = 170, h = TOP - 36, label = "Edit", style = "filled" })
  edit.on_tap = function() ui.pop_screen(); edit_note(note) end
  local del = screen:add(ui.Button{ x = W - 24 - 170 - 16 - 170, y = 18, w = 170, h = TOP - 36, label = "Delete" })
  del.on_tap = function()
    ui.dialog{ title = "Delete “" .. note.name .. "”?", text = "The note is deleted from the SD card.",
      buttons = { { label = "Cancel" }, { label = "Delete", on_tap = function()
        gx.fs.remove(note.file); ui.pop_screen(); refresh_list(); ui.toast("Note deleted") end } } }
  end
  ui.push_screen(screen)
end

edit_note = function(note)
  ui.edit_text{ title = note and note.name or "New note", text = note and note.text or "",
    placeholder = "The first line is the title…", done_label = "Save", allow_empty = false,
    on_done = function(text)
      local p = save_note(note, text)
      refresh_list()
      if p then
        local st = gx.fs.stat(p) or {}
        view_note({ file = p, name = title_of(text), text = text, mtime = st.mtime })
      end
    end }
end

-- ---------------------------------------------------------------- book notes

local function open_in_book(book, it)
  if not book.path or not gx.fs.stat(book.path) then ui.toast("The book is no longer in the library"); return end
  local ok, err = ann.open_at(book.path, it and it.pos)
  if not ok then ui.toast(err or "Cannot open the book") end
end

local function item_title(it)
  if it.kind == "highlight" then return "“" .. (it.text or "") .. "”" end
  if it.kind == "bookmark" then return "Bookmark: " .. (it.label or ann.describe(it)) end
  if it.kind == "favorite" then return "Favourite chapter: " .. (it.chapter or "") end
  return ann.SCOPE_LABEL[it.scope or "page"] .. " note" .. (it.scope == "chapter" and it.chapter and (": " .. it.chapter) or "")
end

local function item_actions(store, it, after)
  local buttons = {
    { label = "Open book", on_tap = function() open_in_book(store.book, it) end },
    { label = it.note and it.note ~= "" and "Edit note" or "Add note", on_tap = function()
        ui.edit_text{ title = "Note", text = it.note or "", done_label = "Save",
          hint = it.text and ("“" .. it.text:sub(1, 160) .. "”") or ann.describe(it),
          on_done = function(t) it.note = t ~= "" and t or nil; store:update(it); after() end }
      end },
    { label = "Delete", on_tap = function()
        ui.dialog{ title = "Delete this " .. (ann.KIND_LABEL[it.kind] or "note"):lower() .. "?",
          buttons = { { label = "Cancel" }, { label = "Delete", on_tap = function() store:remove(it.id); after() end } } }
      end },
    { label = "Close" },
  }
  local body = it.text and ("“" .. it.text .. "”") or ""
  if it.note and it.note ~= "" then body = body .. (body ~= "" and "\n\n" or "") .. it.note end
  local where = ann.describe(it)
  ui.dialog{ title = (store.book.title or "Book") .. (where ~= "" and (" · " .. where) or ""),
             text = body ~= "" and body or nil, buttons = buttons }
end

local function draw_item(it, x, y, w, h, show_book)
  S.fill(x, y, w, h, ui.WHITE)
  local icon = it.favorite and "star" or ({ highlight = "highlight", note = "note", bookmark = "bookmark", favorite = "star" })[it.kind]
  ui.draw_icon(icon or "note", M - 8, y + 22, 52, 52, 40, ui.BLACK, false)
  local tx = M + 64
  local f, fs = ui.font(26, it.kind ~= "highlight"), ui.font(22)
  local n = S.text_wrap(tx, y + 18, item_title(it), f, w - tx - M, 2, 2)
  local ny = y + 18 + n * (f:height() + 2) + 4
  if it.note and it.note ~= "" then S.text_wrap(tx, ny, it.note, fs, w - tx - M, 2, 2) end
  local where = ann.describe(it)
  if show_book then where = (show_book.title or "") .. (where ~= "" and (" · " .. where) or "") end
  S.text_ellipsis(tx, y + h - 18 - fs:height(), where, fs, w - tx - M, ui.DARK)
  S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
end

local FILTERS = { { "all", "All" }, { "highlight", "Highlights" }, { "note", "Notes" }, { "bookmark", "Bookmarks" },
                  { "favorite", "Favourites" } }

local function book_screen(entry)
  local store = ann.open_file(entry.file) or entry.store
  local filter = "all"
  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local pager
  local function items()
    local t = store:filter(filter)
    if #t == 0 then t = { { empty = true } } end
    return t
  end
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(0, 0, W, TOP + TABS, ui.WHITE)
    ui.draw_icon("back", 8, 0, 90, TOP, 44)
    S.text_ellipsis(100, 18, store.book.title or "Book", ui.font(32, true), W - 100 - 300)
    S.text_ellipsis(100, 18 + 42, store.book.author or "", ui.font(22), W - 100 - 300, ui.DARK)
    S.fill(0, TOP - 2, W, 2, ui.BLACK)
    local x, f = 24, ui.font(24, true)
    self.rects = {}
    for _, fl in ipairs(FILTERS) do
      local c = #store:filter(fl[1])
      local t = fl[2] .. (fl[1] ~= "all" and c > 0 and (" " .. c) or "")
      local tw = f:width(t) + 40
      local on = fl[1] == filter
      S.rrect(x, TOP + 18, tw, 60, 30, on and ui.BLACK or ui.WHITE)
      if not on then S.rrect_outline(x, TOP + 18, tw, 60, 30, 2, ui.BLACK) end
      S.text(x + 20, TOP + 18 + (60 - f:height()) // 2, t, f, on and ui.WHITE or ui.BLACK)
      self.rects[#self.rects + 1] = { x = x, w = tw, id = fl[1] }
      x = x + tw + 12
    end
  end
  function Head:on_tap(x, y)
    if y < TOP then if x < 100 then ui.pop_screen(); refresh_list() end return end
    for _, r in ipairs(self.rects or {}) do
      if x >= r.x and x < r.x + r.w then filter = r.id; pager:set_items(items()); pager.page = 1; ui.redraw_all("text") return end
    end
  end
  screen:add(Head{ x = 0, y = 0, w = W, h = TOP + TABS })
  local open = screen:add(ui.Button{ x = W - 24 - 250, y = 18, w = 250, h = TOP - 36, label = "Open book", style = "filled" })
  open.on_tap = function() open_in_book(store.book) end
  pager = screen:add(ui.Pager{ x = 0, y = TOP + TABS, w = W, h = H - TOP - TABS - 120, item_h = 168, items = items(),
    draw_item = function(_, it, x, y, w, h)
      if it.empty then S.fill(x, y, w, h, ui.WHITE); S.text(M, y + 40, "Nothing here.", ui.font(26), ui.DARK) return end
      draw_item(it, x, y, w, h)
    end,
    on_item = function(_, it)
      if it.empty then return end
      item_actions(store, it, function() pager:set_items(items()); ui.redraw_all("text") end)
    end })
  local add = screen:add(ui.Button{ x = M, y = H - 110, w = W - 2 * M, h = 88, label = "Add a note about this book" })
  add.on_tap = function()
    ui.edit_text{ title = "Note on " .. (store.book.title or "the book"), done_label = "Save", allow_empty = false,
      on_done = function(t)
        store:add{ kind = "note", scope = "book", note = t }
        pager:set_items(items()); ui.redraw_all("text")
      end }
  end
  ui.push_screen(screen)
end

-- ---------------------------------------------------------------- main screen

local function favourites()
  local out = {}
  for _, b in ipairs(ann.list_books()) do
    for _, it in ipairs(b.store:filter("favorite")) do out[#out + 1] = { item = it, book = b } end
  end
  return out
end

local function items_for_tab()
  if tab == "mine" then
    local t = my_notes()
    table.insert(t, 1, { new = true })
    return t
  elseif tab == "books" then
    local t = ann.list_books()
    if #t == 0 then t = { { empty = true, text = "No book notes yet. While reading, hold a word to highlight it or " ..
      "add a note; hold the top-right corner of a page to bookmark it." } } end
    return t
  else
    local t = favourites()
    if #t == 0 then t = { { empty = true, text = "No favourites yet. Select text in a book and tap the star, or " ..
      "hold a chapter in the table of contents." } } end
    return t
  end
end

refresh_list = function()
  if list then list:set_items(items_for_tab()) end
end

local Top = ui.class(ui.View)
function Top:draw_self()
  S.fill(0, 0, W, TOP + TABS, ui.WHITE)
  S.text(M, (TOP - ui.font(40, true):height()) // 2, "Notes", ui.font(40, true))
  S.fill(0, TOP - 2, W, 2, ui.BLACK)
  local tabs = { { "mine", "My notes" }, { "books", "Book notes" }, { "fav", "Favourites" } }
  local tw = W // #tabs
  for i, t in ipairs(tabs) do
    local on = t[1] == tab
    local f = ui.font(28, on)
    local x = (i - 1) * tw
    S.text(x + (tw - f:width(t[2])) // 2, TOP + (TABS - f:height()) // 2, t[2], f, on and ui.BLACK or ui.DARK)
    if on then S.fill(x + 40, TOP + TABS - 10, tw - 80, 6, ui.BLACK) end
  end
  S.fill(0, TOP + TABS - 2, W, 2, ui.LIGHT)
end
function Top:on_tap(x, y)
  if y < TOP then return end
  local ids = { "mine", "books", "fav" }
  local t = ids[math.min(3, x // (W // 3) + 1)]
  if t ~= tab then
    tab = t
    list.page = 1
    list:set_items(items_for_tab())
    ui.redraw_all("text")
  end
end

root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
root:add(Top{ x = 0, y = 0, w = W, h = TOP + TABS })
local close = root:add(ui.Button{ x = W - 24 - 170, y = 18, w = 170, h = TOP - 36, label = "Back",
                                  icon = ui.icon("back", 30), style = "filled" })
close.on_tap = function() gx.exit() end

list = root:add(ui.Pager{ x = 0, y = TOP + TABS, w = W, h = H - TOP - TABS, item_h = 150, items = items_for_tab(),
  draw_item = function(_, it, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    if it.empty then S.text_wrap(M, y + 30, it.text, ui.font(26), w - 2 * M, 5, 4, ui.DARK) return end
    if it.new then
      S.rrect_outline(M, y + 20, w - 2 * M, h - 40, 18, 3, ui.BLACK)
      ui.draw_icon("plus", M + 24, y + 20, 70, h - 40, 40, ui.BLACK, false)
      S.text(M + 110, y + (h - ui.font(30, true):height()) // 2, "New note", ui.font(30, true))
      return
    end
    if tab == "mine" then
      ui.draw_icon("note", M - 8, y + 26, 52, 52, 40, ui.BLACK, false)
      local tx = M + 64
      S.text_ellipsis(tx, y + 22, it.name, ui.font(30, true), w - tx - M)
      S.text_ellipsis(tx, y + 22 + 44, it.preview ~= "" and it.preview or "(empty)", ui.font(24), w - tx - M, ui.DARK)
      S.text(tx, y + h - 40, date_text(it.mtime), ui.font(22), ui.MID)
      S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    elseif tab == "books" then
      local cover = it.path and gx.image.cover(it.path, 80, 120)
      if cover then S.image(cover, M, y + (h - cover:height()) // 2) else ui.draw_icon("note", M, y + 30, 80, 90, 56) end
      local tx = M + 104
      S.text_ellipsis(tx, y + 22, it.title or "", ui.font(30, true), w - tx - M)
      S.text_ellipsis(tx, y + 22 + 44, it.author or "", ui.font(24), w - tx - M, ui.DARK)
      local parts = {}
      if it.highlights > 0 then parts[#parts + 1] = it.highlights .. (it.highlights == 1 and " highlight" or " highlights") end
      if it.notes > 0 then parts[#parts + 1] = it.notes .. (it.notes == 1 and " note" or " notes") end
      if it.bookmarks > 0 then parts[#parts + 1] = it.bookmarks .. (it.bookmarks == 1 and " bookmark" or " bookmarks") end
      if it.favorites > 0 then parts[#parts + 1] = it.favorites .. " favourite" .. (it.favorites == 1 and "" or "s") end
      S.text_ellipsis(tx, y + h - 44, table.concat(parts, " · "), ui.font(22), w - tx - M, ui.MID)
      S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    else
      draw_item(it.item, x, y, w, h, it.book)
    end
  end,
  on_item = function(_, it)
    if it.empty then return end
    if it.new then edit_note(nil) return end
    if tab == "mine" then view_note(it)
    elseif tab == "books" then book_screen(it)
    else item_actions(it.book.store, it.item, refresh_list) end
  end,
})

function list:on_long_press(x, y)
  if tab ~= "mine" then return end
  local per = self:per_page()
  local it = self.items[(self.page - 1) * per + (y - self.y) // self.item_h + 1]
  if not it or it.new or it.empty then return end
  ui.dialog{ title = it.name, buttons = {
    { label = "Rename", on_tap = function()
        ui.ask_text{ title = "Rename note", text = it.name, done_label = "Rename", allow_empty = false, max_len = 60,
          on_done = function(t)
            local p = unique_file(sanitize(t), it.file)
            local rest = it.text:match("^[^\n]*\n(.*)$") or ""
            gx.fs.write(p, sanitize(t) .. "\n" .. rest)    -- the first line is the title
            if p ~= it.file then gx.fs.remove(it.file) end
            refresh_list(); ui.redraw_all("text")
          end }
      end },
    { label = "Delete", on_tap = function() gx.fs.remove(it.file); refresh_list(); ui.redraw_all("text"); ui.toast("Note deleted") end },
    { label = "Close" } } }
end

gx.fs.mkdir(DIR)
ui.run{ root = root, on_resume = function() refresh_list(); ui.redraw_all("full") end }
