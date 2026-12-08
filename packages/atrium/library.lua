--[[
Atrium: the Library tab. Lists the EPUB books in ~/Books with cover,
title and author, one page at a time. Covers load progressively after the
page is shown, so the list appears at once. Opening books comes later
(gx.books.open reports that it is not available yet).
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A, pager, header
local covers = {}               -- path -> image | false
local sort_modes = { "title", "author", "recent" }
local sort_labels = { title = "Title", author = "Author", recent = "Recently added" }
local sort = "title"
local loading

local COVER_W, COVER_H = 116, 168
local ROW_H = 212

local function sorted(books)
  local key = {
    title = function(a, b) return a.title:lower() < b.title:lower() end,
    author = function(a, b)
      local x, y = a.author:lower(), b.author:lower()
      if x == y then return a.title:lower() < b.title:lower() end
      if x == "" then return false end
      if y == "" then return true end
      return x < y
    end,
    recent = function(a, b) return a.mtime > b.mtime end,
  }
  table.sort(books, key[sort])
  return books
end

local function initials(title)
  local out = ""
  for w in title:gmatch("%S+") do
    out = out .. w:sub(1, 1):upper()
    if #out >= 2 then break end
  end
  return out
end

local function draw_cover(book, x, y)
  local img = covers[book.path]
  if img then
    S.fill(x, y, COVER_W, COVER_H, ui.WHITE)
    S.image(img, x + (COVER_W - img:width()) // 2, y + (COVER_H - img:height()) // 2)
    S.rect(x + (COVER_W - img:width()) // 2, y + (COVER_H - img:height()) // 2, img:width(), img:height(), 1, ui.GRAY)
  else
    S.rrect(x, y, COVER_W, COVER_H, 8, 0xEE)
    S.rrect_outline(x, y, COVER_W, COVER_H, 8, 2, ui.GRAY)
    local f = ui.font(40, true)
    local t = initials(book.title)
    S.text(x + (COVER_W - f:width(t)) // 2, y + (COVER_H - f:height()) // 2, t, f, ui.DARK)
  end
end

local function draw_book(p, book, x, y, w, h, index, pressed)
  local m = A.M
  S.fill(x, y, w, h, pressed and ui.LIGHT or ui.WHITE)
  draw_cover(book, x + m, y + (h - COVER_H) // 2)
  local tx = x + m + COVER_W + 32
  local tw = x + w - m - tx
  local ft, fa, fm = ui.font(32, true), ui.font(28, false), ui.font(22, false)
  local ty = y + 26
  local lines = S.text_wrap(tx, ty, book.title, ft, tw, 2, 2, ui.BLACK)
  ty = ty + lines * (ft:height() + 2) + 6
  if book.author ~= "" then
    S.text_ellipsis(tx, ty, book.author, fa, tw, ui.DARK)
    ty = ty + fa:height() + 6
  end
  S.text(tx, y + h - 26 - fm:height(), "EPUB · " .. ui.size_text(book.size), fm, ui.MID)
  if index % p:per_page() ~= 0 and index < #p.items then
    S.fill(tx, y + h - 1, x + w - m - tx, 1, ui.LIGHT)
  end
end

-- Load the covers of the current page one by one (each may take a moment
-- the first time; afterwards they come from the cover cache).
local function load_covers()
  if loading then ui.cancel(loading); loading = nil end
  local first = (pager.page - 1) * pager:per_page()
  local todo = {}
  for i = 1, pager:per_page() do
    local b = pager.items[first + i]
    if b and b.has_cover and covers[b.path] == nil then todo[#todo + 1] = { b, i } end
  end
  local function step()
    loading = nil
    local t = table.remove(todo, 1)
    if not t then return end
    local book, i = t[1], t[2]
    covers[book.path] = gx.image.cover(book.path, COVER_W, COVER_H) or false
    if covers[book.path] and pager.items[first + i] == book and A.content.children[1] == M.view then
      local x, y, w, h = pager:cell(i)
      draw_cover(book, x + A.M, y + (h - COVER_H) // 2)
      ui.request_refresh("text")
    end
    if #todo > 0 then loading = ui.after(30, step) end
  end
  if #todo > 0 then loading = ui.after(150, step) end
end

local Header = ui.class(ui.View)
function Header:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f, fb = ui.font(26, false), ui.font(26, true)
  local n = #pager.items
  local t = n == 1 and "1 book" or (n .. " books")
  S.text(A.M, self.y + (self.h - f:height()) // 2, t, f, ui.DARK)
  local s = "Sort: " .. sort_labels[sort]
  local sw = fb:width(s)
  S.rrect_outline(self.w - A.M - sw - 40, self.y + 14, sw + 40, self.h - 28, (self.h - 28) // 2, 2, ui.BLACK)
  S.text(self.w - A.M - sw - 20, self.y + (self.h - fb:height()) // 2, s, fb)
end
function Header:on_tap(x)
  if x < self.w // 2 then return end
  for i, m in ipairs(sort_modes) do
    if m == sort then sort = sort_modes[i % #sort_modes + 1]; break end
  end
  sorted(pager.items)
  pager.page = 1
  M.view:redraw("text")
  load_covers()
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local ic = A.icon("library", 160)
  local cy = self.y + self.h // 2 - 200
  if ic then S.image(ic, (self.w - 160) // 2, cy, ui.GRAY) end
  local fb, f = ui.font(40, true), ui.font(28, false)
  local t = "Your library is empty"
  S.text((self.w - fb:width(t)) // 2, cy + 200, t, fb)
  S.text_wrap(A.M + 60, cy + 270, "Copy EPUB books into /home/reader/Books on the SD card, then open "
    .. "the Library again.", f, self.w - 2 * A.M - 120, 4, 4, ui.DARK)
end

local function build()
  local c = A.CONTENT
  local books = sorted(gx.books.list())
  M.view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  if #books == 0 then
    M.view:add(Empty{ x = c.x, y = c.y, w = c.w, h = c.h })
    pager = { items = {}, page = 1, per_page = function() return 1 end }
    return
  end
  pager = ui.Pager{ x = c.x, y = c.y + 84, w = c.w, h = c.h - 84, item_h = ROW_H, items = books,
                    draw_item = draw_book }
  pager.press_item = function(p, item, x, y, w, h) draw_book(p, item, x, y, w, h, 0, true) end
  pager.on_item = function(p, book)
    local ok, err = gx.books.open(book.path)
    if not ok then ui.toast(err or "Cannot open this book") end
    p:redraw("text")
  end
  local flip = pager.flip
  pager.flip = function(self, d)
    if flip(self, d) then load_covers() end
  end
  header = Header{ x = c.x, y = c.y, w = c.w, h = 84 }
  M.view:add(header)
  M.view:add(pager)
  -- long press: details
  pager.on_long_press = function(p, x, y)
    local first = (p.page - 1) * p:per_page()
    for i = 1, p:per_page() do
      local cx, cy, cw, ch = p:cell(i)
      if y >= cy and y < cy + ch and p.items[first + i] then
        local b = p.items[first + i]
        ui.dialog{ title = b.title, text = (b.author ~= "" and ("by " .. b.author .. "\n\n") or "")
          .. "File: " .. b.path .. "\nSize: " .. ui.size_text(b.size) .. "\nFormat: EPUB",
          buttons = { { label = "Close" } } }
        return
      end
    end
  end
end

function M.show(a)
  A = a
  build()
  A.set_content(M.view, "Library")
  if pager.flip then load_covers() end
end

function M.on_reselect()
  gx.books.scan()
  covers = {}
  M.show(A)
  ui.toast("Library updated")
end

function M.on_swipe(dir)
  if pager and pager.on_swipe then pager:on_swipe(dir) end
end

return M
