--[[
GlyphexOS system module: book annotations.   local ann = require("annotations")

Highlights, notes, bookmarks and favourites of every book, shared by
reading managers (Lectern) and the Notes app. One file per book in the
user's Notes folder, so they survive reinstalling apps and can be copied
off the device:

  /home/reader/Notes/Books/<Title> - <Author>.notes   the data (a Lua table)
  /home/reader/Notes/Books/<Title> - <Author>.md      the same as readable Markdown
  /home/reader/Notes/*.txt                            the user's own notes (Notes app)

An item:
  { id, kind = "highlight" | "note" | "bookmark" | "favorite",
    scope = "text" | "page" | "chapter" | "book",
    pos = "r1:3:120" (reading-manager position), w0, w1 (word range, highlights),
    text (the highlighted words), note (the user's text), chapter, page,
    favorite = true (starred highlight), created, modified }

See docs/sdk/annotations.md.
]]

local A = {}
A.DIR = gx.paths.home .. "/Notes"
A.BOOKS_DIR = A.DIR .. "/Books"
A.OPEN_REQUEST = gx.paths.home .. "/.cache/glyphex/open-at"

local function sanitize(s)
  s = (s or ""):gsub("[/\\:%*%?\"<>|%c]", " "):gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
  if #s > 80 then s = s:sub(1, 80) end
  return s ~= "" and s or tr("Untitled")
end

local function serialize(v, indent)
  indent = indent or ""
  local t = type(v)
  if t == "string" then return string.format("%q", v)
  elseif t == "number" or t == "boolean" then return tostring(v)
  elseif t ~= "table" then return "nil" end
  local out, inner = { "{\n" }, indent .. "  "
  local n = #v
  for i = 1, n do out[#out + 1] = inner .. serialize(v[i], inner) .. ",\n" end
  local keys = {}
  for k in pairs(v) do if type(k) == "string" then keys[#keys + 1] = k end end
  table.sort(keys)
  for _, k in ipairs(keys) do
    local key = k:match("^[%a_][%w_]*$") and k or ("[" .. string.format("%q", k) .. "]")
    out[#out + 1] = inner .. key .. " = " .. serialize(v[k], inner) .. ",\n"
  end
  out[#out + 1] = indent .. "}"
  return table.concat(out)
end
A.serialize = serialize

function A.parse(text)
  if not text then return nil end
  local fn = load(text:gsub("^%s*return", "return", 1), "notes", "t", {})
  if not fn then return nil end
  local ok, t = pcall(fn)
  if ok and type(t) == "table" then return t end
end

local counter = 0
function A.new_id()
  counter = counter + 1
  return string.format("%x%03x", gx.time.now(), (gx.uptime() + counter) % 4096)
end

-- ---------------------------------------------------------------- store

local Store = {}
Store.__index = Store

local function path_hash(s)
  local h = 5381
  for i = 1, #s do h = (h * 33 + s:byte(i)) % 4294967296 end
  return string.format("%08x", h)
end

--- The file for a book (a library entry or { path, title, author }).
function A.file_for(book)
  local name = sanitize(book.title or (book.path or ""):match("([^/]+)%.%w+$"))
  if book.author and book.author ~= "" then name = name .. " - " .. sanitize(book.author) end
  local f = A.BOOKS_DIR .. "/" .. name .. ".notes"
  local existing = A.parse(gx.fs.read(f))
  if existing and existing.book and existing.book.path and existing.book.path ~= book.path then
    f = A.BOOKS_DIR .. "/" .. name .. " (" .. path_hash(book.path or "") .. ").notes"
  end
  return f
end

--- Open (or create) the annotations of a book.
function A.open(book)
  local file = A.file_for(book)
  local t = A.parse(gx.fs.read(file)) or {}
  local s = setmetatable({ file = file, items = t.items or {},
                           book = { path = book.path, title = book.title, author = book.author } }, Store)
  return s
end

function A.open_file(file)
  local t = A.parse(gx.fs.read(file))
  if not t then return nil end
  return setmetatable({ file = file, items = t.items or {}, book = t.book or {} }, Store)
end

function Store:save()
  gx.fs.mkdir(A.BOOKS_DIR)
  if #self.items == 0 then
    gx.fs.remove(self.file)
    gx.fs.remove((self.file:gsub("%.notes$", ".md")))
    return true
  end
  local ok, err = gx.fs.write(self.file, "-- GlyphexOS book notes (written by " .. (gx.package.name or "?") ..
    "); readable copy: the .md file next to it\nreturn " ..
    serialize({ version = 1, book = self.book, items = self.items }) .. "\n")
  if ok then gx.fs.write((self.file:gsub("%.notes$", ".md")), self:markdown()) end
  return ok, err
end

function Store:add(item)
  item.id = item.id or A.new_id()
  item.created = item.created or gx.time.now()
  item.modified = gx.time.now()
  self.items[#self.items + 1] = item
  self:sort()
  self:save()
  return item
end

function Store:update(item)
  item.modified = gx.time.now()
  self:save()
end

function Store:remove(id)
  for i, it in ipairs(self.items) do
    if it.id == id then table.remove(self.items, i); self:save(); return true end
  end
  return false
end

function Store:get(id)
  for _, it in ipairs(self.items) do if it.id == id then return it end end
end

-- book order: by position ("r1:spine:word" / "p1:page:y"), book-wide notes first
local function pos_key(it)
  if it.scope == "book" then return -1, 0 end
  local a, b = (it.pos or ""):match("^%a%d:(%d+):(%d+)")
  return tonumber(a) or 0, tonumber(it.w0 or b) or 0
end
function Store:sort()
  table.sort(self.items, function(x, y)
    local a1, b1 = pos_key(x)
    local a2, b2 = pos_key(y)
    if a1 ~= a2 then return a1 < a2 end
    if b1 ~= b2 then return b1 < b2 end
    return (x.created or 0) < (y.created or 0)
  end)
end

function Store:filter(kind)
  local out = {}
  for _, it in ipairs(self.items) do
    if not kind or kind == "all" or it.kind == kind or (kind == "favorite" and (it.favorite or it.kind == "favorite"))
       or (kind == "note" and it.note and it.note ~= "") then
      out[#out + 1] = it
    end
  end
  return out
end

--- Highlights of one chapter (spine index) for drawing: { {w0, w1, item}, ... }
function Store:ranges(spine)
  local out = {}
  for _, it in ipairs(self.items) do
    if it.kind == "highlight" and it.spine == spine then out[#out + 1] = it end
  end
  return out
end

function Store:find_bookmark(pos_prefix_fn)
  for _, it in ipairs(self.items) do
    if it.kind == "bookmark" and pos_prefix_fn(it) then return it end
  end
end

local function date(ts)
  if not ts or ts == 0 then return "" end
  return os.date("!%Y-%m-%d", ts)
end

function A.describe(it)
  local where = {}
  if it.chapter and it.chapter ~= "" then where[#where + 1] = it.chapter end
  if it.page and it.page ~= 0 then where[#where + 1] = trf("page %s", it.page) end
  if it.percent then where[#where + 1] = it.percent .. "%" end
  return table.concat(where, " · ")
end

A.KIND_LABEL = { highlight = tr("Highlight"), note = tr("Note"), bookmark = tr("Bookmark"), favorite = tr("Favourite") }
A.SCOPE_LABEL = { text = tr("Text"), page = tr("Page"), chapter = tr("Chapter"), book = tr("Whole book") }

function Store:markdown()
  local b = self.book
  local out = { "# " .. (b.title or tr("Book")), "" }
  if b.author and b.author ~= "" then out[#out + 1] = "*" .. b.author .. "*"; out[#out + 1] = "" end
  local sections = { { "book", tr("Notes on the whole book") }, { "favorite", tr("Favourites") }, { "highlight", tr("Highlights") },
                     { "note", tr("Notes") }, { "bookmark", tr("Bookmarks") } }
  for _, sec in ipairs(sections) do
    local list = {}
    for _, it in ipairs(self.items) do
      local k = it.scope == "book" and "book" or it.kind
      if k == sec[1] then list[#list + 1] = it end
    end
    if #list > 0 then
      out[#out + 1] = "## " .. sec[2]
      out[#out + 1] = ""
      for _, it in ipairs(list) do
        local where = A.describe(it)
        if it.text and it.text ~= "" then out[#out + 1] = "> " .. it.text:gsub("\n", "\n> ") end
        if it.note and it.note ~= "" then out[#out + 1] = "" ; out[#out + 1] = it.note end
        if it.kind == "bookmark" and (not it.text or it.text == "") then out[#out + 1] = "- " .. (it.label or where) end
        out[#out + 1] = ""
        out[#out + 1] = "<small>" .. (it.favorite and "★ " or "") .. where .. (where ~= "" and " · " or "") ..
                        date(it.created) .. "</small>"
        out[#out + 1] = ""
      end
    end
  end
  return table.concat(out, "\n")
end

-- ---------------------------------------------------------------- all books

--- Every book with notes: { {file, title, author, path, count, highlights, notes, bookmarks, modified}, ... }
function A.list_books()
  local out = {}
  for _, e in ipairs(gx.fs.list(A.BOOKS_DIR) or {}) do
    if not e.dir and e.name:match("%.notes$") then
      local file = A.BOOKS_DIR .. "/" .. e.name
      local s = A.open_file(file)
      if s and #s.items > 0 then
        local c = { highlight = 0, note = 0, bookmark = 0, favorite = 0 }
        local newest = 0
        for _, it in ipairs(s.items) do
          c[it.kind] = (c[it.kind] or 0) + 1
          if it.note and it.note ~= "" and it.kind ~= "note" then c.note = c.note + 1 end
          newest = math.max(newest, it.modified or it.created or 0)
        end
        out[#out + 1] = { file = file, title = s.book.title or e.name, author = s.book.author, path = s.book.path,
                          count = #s.items, highlights = c.highlight, notes = c.note, bookmarks = c.bookmark,
                          favorites = c.favorite, modified = newest, store = s }
      end
    end
  end
  table.sort(out, function(a, b) return a.modified > b.modified end)
  return out
end

-- ---------------------------------------------------------------- opening a book at a place

--- Open a book at a position (the reading manager picks the request up).
function A.open_at(path, pos)
  gx.fs.mkdir(gx.paths.home .. "/.cache/glyphex")
  gx.fs.write(A.OPEN_REQUEST, path .. "\n" .. (pos or ""))
  local ok, err = gx.books.open(path)
  if not ok then gx.fs.remove(A.OPEN_REQUEST) end
  return ok, err
end

--- For reading managers: the position requested for this book, once.
function A.take_open_request(path)
  local s = gx.fs.read(A.OPEN_REQUEST)
  if not s then return nil end
  gx.fs.remove(A.OPEN_REQUEST)
  local p, pos = s:match("^([^\n]*)\n(.*)$")
  if p == path and pos ~= "" then return pos end
end

return A
