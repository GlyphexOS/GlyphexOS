--[[
Files - the GlyphexOS file manager (type "files": the system's default file
manager, replaceable like home and reading managers; docs/sdk/files.md).

  browse        folders first, then files; icons by kind; size and date
  open          tap a file: the app chosen for its kind opens it
                (Settings > Files & apps; "Open with" can remember one per type)
  organise      hold a file or folder: open with, rename, copy, move, delete,
                details; "Select" for several at once; paste where you are
  places        Home, Books, Downloads, Pictures, Notes, the whole card
  pick          started by another app with the argument "pick..." (gx.files.pick):
                choose one or more files and hand them back
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40
local HOME = gx.paths and gx.paths.home or "/home/reader"
local CONF = "files.conf"

-- ---------------------------------------------------------------- arguments (pick mode)

local arg = gx.package.arg or ""
local pick = nil
if arg:match("^pick") then
  local _, title, types, multi, dir = (arg .. "\t\t\t\t\t"):match("^(pick)\t?([^\t]*)\t([^\t]*)\t([^\t]*)\t([^\t]*)")
  pick = { title = title ~= "" and title or "Choose a file", types = types or "", multiple = multi == "multiple",
           dir = dir ~= "" and dir or nil, chosen = {} }
end

-- ---------------------------------------------------------------- preferences

local prefs = { sort = "name", hidden = false, system = false }
do
  local t = gx.fs.read(CONF)
  if t then for k, v in t:gmatch("([%w_]+)=([^\n]*)") do prefs[k] = v == "true" and true or v == "false" and false or v end end
end
local function save_prefs()
  local t = {}
  for k, v in pairs(prefs) do t[#t + 1] = k .. "=" .. tostring(v) end
  gx.fs.write(CONF, table.concat(t, "\n") .. "\n")
end

-- ---------------------------------------------------------------- helpers

local function join(dir, name) return (dir == "/" and "" or dir) .. "/" .. name end
local function parent(dir) return dir:match("^(.*)/[^/]+$") ~= "" and dir:match("^(.*)/[^/]+$") or "/" end
local function base(p) return p:match("([^/]+)$") or p end
local function ext_of(name)
  local e = name:match("%.([^%./]+)$")
  return (e or name):lower()
end

local BOOKS = { epub = 1, kepub = 1, mobi = 1, azw = 1, azw3 = 1, fb2 = 1, pdf = 1, cbz = 1, cbr = 1, prc = 1, djvu = 1 }
local ARCHIVES = { zip = 1, gxa = 1, tar = 1, gz = 1, rar = 1, ["7z"] = 1, xz = 1, bz2 = 1 }
local function kind_of(e)
  if e.dir then return "folder" end
  local x = ext_of(e.name)
  if BOOKS[x] or e.name:lower():match("%.kepub%.epub$") then return "book" end
  local g = gx.files.group(x)
  if g == "image" then return "image" end
  if g == "text" then return "text" end
  if ARCHIVES[x] then return "archive" end
  return "file"
end
local ICON = { folder = "folder", book = "book", image = "image", text = "file_text", archive = "archive", file = "file" }

-- local time = UTC + the time zone's current offset (gx.time.localtime gives "now")
local tz_offset = 0
do
  local lt = gx.time.localtime and gx.time.localtime()
  if lt then
    local y, m = lt.year, lt.month
    if m <= 2 then y = y - 1 end
    local era = (y >= 0 and y or y - 399) // 400
    local yoe = y - era * 400
    local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + lt.day - 1
    local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    local local_s = (era * 146097 + doe - 719468) * 86400 + lt.hour * 3600 + lt.min * 60 + lt.sec
    tz_offset = math.floor((local_s - gx.time.now()) / 60 + 0.5) * 60
  end
end
local function date_text(ts)
  if not ts or ts <= 0 then return "" end
  return os.date("!%Y-%m-%d %H:%M", ts + tz_offset)
end

local function matches_pick(e)
  if not pick or e.dir or pick.types == "" then return true end
  local x = ext_of(e.name)
  for t in pick.types:gmatch("[^,%s]+") do
    if t == "*" or t == x or t == gx.files.group(x) or (t == "book" and kind_of(e) == "book") then return true end
  end
  return false
end

local function books_changed(path)
  if path:sub(1, #(HOME .. "/Books")) == HOME .. "/Books" and gx.books.changed then gx.books.changed() end
end

-- recursive operations (folders)
local function walk_size(path, depth)
  local st = gx.fs.stat(path)
  if not st then return 0, 0 end
  if not st.dir then return st.size or 0, 1 end
  if depth > 24 then return 0, 0 end
  local total, files = 0, 0
  for _, e in ipairs(gx.files.list(path) or {}) do
    local s, n = walk_size(join(path, e.name), depth + 1)
    total, files = total + s, files + n
  end
  return total, files
end

local function remove_tree(path, depth)
  depth = depth or 0
  local st = gx.fs.stat(path)
  if not st then return true end
  if st.dir and depth < 32 then
    for _, e in ipairs(gx.files.list(path) or {}) do
      local ok, err = remove_tree(join(path, e.name), depth + 1)
      if not ok then return nil, err end
    end
  end
  if not gx.fs.remove(path) then return nil, "could not delete " .. base(path) end
  return true
end

local function copy_tree(from, to, progress, depth)
  depth = depth or 0
  local st = gx.fs.stat(from)
  if not st then return nil, "missing: " .. base(from) end
  if st.dir then
    if depth > 24 then return nil, "folders nested too deeply" end
    if to:sub(1, #from + 1) == from .. "/" then return nil, "cannot copy a folder into itself" end
    gx.fs.mkdir(to)
    for _, e in ipairs(gx.files.list(from) or {}) do
      local ok, err = copy_tree(join(from, e.name), join(to, e.name), progress, depth + 1)
      if not ok then return nil, err end
    end
    return true
  end
  return gx.files.copy(from, to, progress)
end

local function unique_name(dir, name)
  if not gx.fs.stat(join(dir, name)) then return name end
  local stem, ext = name:match("^(.*)(%.[^%.]+)$")
  if not stem or stem == "" then stem, ext = name, "" end
  for i = 2, 999 do
    local n = string.format("%s (%d)%s", stem, i, ext)
    if not gx.fs.stat(join(dir, n)) then return n end
  end
  return name
end

-- ---------------------------------------------------------------- state

local cwd = pick and pick.dir or prefs.last or HOME
local highlight = nil              -- opened with a file's path (a download notification): show it in its folder
if not pick and arg ~= "" and arg:sub(1, 1) == "/" then
  local st = gx.fs.stat(arg)
  if st and st.dir then cwd = arg
  elseif st then cwd = arg:match("^(.*)/[^/]+$") or HOME; highlight = arg end
end
if not gx.fs.stat(cwd) then cwd = HOME end
local entries = {}
local selecting, selected = false, {}
local clipboard = nil          -- { mode = "copy"|"move", paths = {} }
local screen, header, pager

local function load_dir()
  local list, err = gx.files.list(cwd)
  entries = {}
  if not list then ui.toast("Cannot open " .. cwd .. ": " .. tostring(err)) list = {} end
  for _, e in ipairs(list) do
    local hidden = e.name:sub(1, 1) == "."
    if (prefs.hidden or not hidden) and (not pick or matches_pick(e)) then
      e.path = join(cwd, e.name)
      e.kind = kind_of(e)
      entries[#entries + 1] = e
    end
  end
  local key = prefs.sort
  table.sort(entries, function(a, b)
    if a.dir ~= b.dir then return a.dir end
    if key == "date" and a.mtime ~= b.mtime then return a.mtime > b.mtime end
    if key == "size" and a.size ~= b.size and not a.dir then return a.size > b.size end
    if key == "type" and ext_of(a.name) ~= ext_of(b.name) then return ext_of(a.name) < ext_of(b.name) end
    return a.name:lower() < b.name:lower()
  end)
end

local function n_selected() local n = 0 for _ in pairs(selected) do n = n + 1 end return n end

local function items_for_pager()
  local items = {}
  for _, e in ipairs(entries) do
    local sub
    if e.dir then sub = date_text(e.mtime)
    else sub = ui.size_text(e.size or 0) .. "  ·  " .. date_text(e.mtime) end
    local it = { title = e.name, sub = sub, icon = ICON[e.kind], entry = e, bold = e.path == highlight, selected = e.path == highlight }
    if selecting then it.check = selected[e.path] == true end
    if pick and pick.chosen[e.path] then it.check = true end
    items[#items + 1] = it
  end
  return items
end

local refresh, open_entry, item_menu, update_header   -- forward

local function place_label(dir)
  if dir == HOME then return "Home" end
  if dir == "/" then return "SD card" end
  return base(dir)
end

function update_header()
  local acts = {}
  if pick then
    header.title = pick.title
    header.subtitle = cwd
    if pick.multiple then
      local n = 0 for _ in pairs(pick.chosen) do n = n + 1 end
      acts[#acts + 1] = { label = n > 0 and ("Attach " .. n) or "Attach", filled = n > 0, disabled = n == 0, fn = function()
        local list = {}
        for p in pairs(pick.chosen) do list[#list + 1] = p end
        table.sort(list)
        gx.files.picked(list)
        gx.exit("files:picked")
      end }
    end
    acts[#acts + 1] = { label = "Cancel", fn = function() gx.files.picked(nil); gx.exit("files:picked") end }
  elseif selecting then
    local n = n_selected()
    header.title = n .. " selected"
    header.subtitle = cwd
    acts = {
      { icon = "copy", disabled = n == 0, fn = function()
          clipboard = { mode = "copy", paths = {} }
          for p in pairs(selected) do clipboard.paths[#clipboard.paths + 1] = p end
          selecting, selected = false, {}
          ui.toast(#clipboard.paths .. " copied: open a folder and tap Paste"); refresh()
        end },
      { icon = "cut", disabled = n == 0, fn = function()
          clipboard = { mode = "move", paths = {} }
          for p in pairs(selected) do clipboard.paths[#clipboard.paths + 1] = p end
          selecting, selected = false, {}
          ui.toast(#clipboard.paths .. " to move: open a folder and tap Paste"); refresh()
        end },
      { icon = "trash", disabled = n == 0, fn = function()
          local list = {}
          for p in pairs(selected) do list[#list + 1] = p end
          ui.confirm{ title = "Delete " .. #list .. " item" .. (#list == 1 and "" or "s") .. "?",
            text = "They are deleted from the SD card. This cannot be undone.", ok = "Delete", on_ok = function()
              local failed = 0
              for _, p in ipairs(list) do if not remove_tree(p) then failed = failed + 1 end books_changed(p) end
              selecting, selected = false, {}
              ui.toast(failed == 0 and "Deleted" or (failed .. " could not be deleted"))
              refresh()
            end }
        end },
      { label = "Done", fn = function() selecting, selected = false, {}; refresh() end },
    }
  else
    header.title = place_label(cwd)
    header.subtitle = cwd ~= HOME and cwd or nil
    if clipboard then
      acts[#acts + 1] = { label = "Paste " .. #clipboard.paths, filled = true, fn = function()
        local cb = clipboard
        local done, err = 0, nil
        for _, p in ipairs(cb.paths) do
          local name = unique_name(cwd, base(p))
          local target = join(cwd, name)
          local ok, e
          if cb.mode == "move" then
            ok, e = gx.files.rename(p, target)
            if not ok then                                   -- another file system: copy, then delete
              ok, e = copy_tree(p, target)
              if ok then remove_tree(p) end
            end
          else
            local st = gx.fs.stat(p)
            local big = st and not st.dir and (st.size or 0) > 4 * 1024 * 1024
            ok, e = copy_tree(p, target, big and function(d, t)
              ui.toast(string.format("Copying %s: %d%%", name, t > 0 and d * 100 // t or 0), 1500); ui.request_refresh("fast")
            end or nil)
          end
          if ok then done = done + 1; books_changed(target); books_changed(p) else err = e end
        end
        if cb.mode == "move" then clipboard = nil end
        ui.toast(err and ("Stopped: " .. tostring(err)) or ((cb.mode == "move" and "Moved " or "Copied ") .. done .. " item" .. (done == 1 and "" or "s")), 3000)
        refresh()
      end }
    end
    acts[#acts + 1] = { icon = "select", fn = function() selecting, selected = true, {}; refresh() end }
    acts[#acts + 1] = { icon = "more", fn = function(r)
      local mitems = {
        { label = "New folder", fn = function()
            ui.ask_text{ title = "New folder", placeholder = "Folder name", done_label = "Create", on_done = function(n)
              n = n:gsub("[/\\]", " "):gsub("^%s+", ""):gsub("%s+$", "")
              if n == "" then return end
              if gx.fs.stat(join(cwd, n)) then ui.toast("“" .. n .. "” already exists") return end
              if gx.fs.mkdir(join(cwd, n)) then refresh() else ui.toast("Could not create the folder") end
            end }
          end },
        { label = "Sort by…", sub = ({ name = "Name", date = "Newest first", size = "Largest first", type = "Type" })[prefs.sort], fn = function()
            ui.choose{ title = "Sort by", selected = prefs.sort, options = {
              { id = "name", label = "Name" }, { id = "date", label = "Date (newest first)" },
              { id = "size", label = "Size (largest first)" }, { id = "type", label = "Type" } },
              on_choose = function(id) prefs.sort = id; save_prefs(); refresh() end }
          end },
        { label = prefs.hidden and "Hide hidden files" or "Show hidden files", fn = function() prefs.hidden = not prefs.hidden; save_prefs(); refresh() end },
        { label = "Storage", fn = function()
            local sp = gx.files.space()
            ui.dialog{ title = "Storage", text = sp and (ui.size_text(sp.free) .. " free of " .. ui.size_text(sp.total)) or "Unknown",
              buttons = { { label = "Close" } } }
          end },
      }
      if clipboard then table.insert(mitems, 3, { label = "Clear the clipboard", fn = function() clipboard = nil; refresh() end }) end
      ui.menu{ anchor = r, w = 560, items = mitems }
    end }
  end
  header.actions = acts
end

function refresh(keep_page)
  load_dir()
  update_header()
  local page = pager.page
  pager:set_items(items_for_pager())
  if keep_page then pager.page = math.min(page, pager:pages()) else pager.page = 1 end
  if not pick then prefs.last = cwd end
  screen:redraw("full")
end

local function go(dir)
  if not gx.fs.stat(dir) then ui.toast("Not found: " .. dir) return end
  cwd = dir
  selected = {}
  refresh()
end

-- ---------------------------------------------------------------- opening, menus

local function open_with(e)
  local hs = gx.files.handlers(e.path)
  if #hs == 0 then ui.toast("No installed app opens this kind of file") return end
  local x = ext_of(e.name)
  local items = {}
  for _, h in ipairs(hs) do
    items[#items + 1] = { title = h.name, sub = h.default and ("Always opens ." .. x .. " files") or (h.reader and "Reading manager" or "App"),
      check = h.default or nil, icon = h.reader and "book" or "file",
      fn = function()
        ui.pop_screen()
        local ok, err = gx.files.open(e.path, h.id)
        if not ok then ui.toast(tostring(err)) end
      end,
      long = function()
        gx.files.default(x, h.id)
        ui.toast(h.name .. " now opens every ." .. x .. " file")
        ui.pop_screen()
      end }
  end
  local cur = gx.files.default(x)
  ui.list_screen{ title = "Open “" .. e.name .. "” with", items = items,
    actions = cur and { { label = "Forget choice", fn = function() gx.files.default(x, false); ui.pop_screen(); ui.toast("." .. x .. " files open with the default app again") end } } or nil,
    empty = "No app opens this kind of file." }
  ui.toast("Hold an app to always open ." .. x .. " files with it", 3500)
end

function open_entry(e)
  if e.dir then go(e.path) return end
  if pick then
    if pick.multiple then
      pick.chosen[e.path] = not pick.chosen[e.path] or nil
      update_header()
      pager:set_items(items_for_pager())
      screen:redraw("text")
    else
      gx.files.picked({ e.path })
      gx.exit("files:picked")
    end
    return
  end
  local ok, err = gx.files.open(e.path)
  if not ok then
    ui.dialog{ title = "Cannot open “" .. e.name .. "”", text = tostring(err),
      buttons = { { label = "Close" }, { label = "Open with…", on_tap = function() open_with(e) end } } }
  end
end

local function details(e)
  local size, files
  if e.dir then size, files = walk_size(e.path, 0) else size, files = e.size or 0, 1 end
  local lines = {
    "Where: " .. parent(e.path),
    "Size: " .. ui.size_text(size) .. (e.dir and string.format(" in %d file%s", files, files == 1 and "" or "s") or ""),
    "Changed: " .. date_text(e.mtime),
  }
  if not e.dir then
    local h = gx.files.handlers(e.path)
    local d = gx.files.default(ext_of(e.name))
    lines[#lines + 1] = "Type: ." .. ext_of(e.name) .. (d and ("  (always opens with " .. d .. ")") or "")
    if #h > 0 then
      local names = {}
      for _, x in ipairs(h) do names[#names + 1] = x.name end
      lines[#lines + 1] = "Opens with: " .. table.concat(names, ", ")
    end
  end
  ui.dialog{ title = e.name, text = table.concat(lines, "\n"), buttons = { { label = "Close" } } }
end

local function rename(e)
  ui.ask_text{ title = "Rename", text = e.name, done_label = "Rename", on_done = function(n)
    n = n:gsub("[/\\]", " "):gsub("^%s+", ""):gsub("%s+$", "")
    if n == "" or n == e.name then return end
    if gx.fs.stat(join(cwd, n)) then ui.toast("“" .. n .. "” already exists") return end
    local ok, err = gx.files.rename(e.path, join(cwd, n))
    if not ok then ui.toast("Could not rename: " .. tostring(err)) return end
    books_changed(e.path)
    refresh(true)
  end }
end

function item_menu(e, r)
  local items = {}
  if e.dir then
    items[#items + 1] = { label = "Open", fn = function() go(e.path) end }
  else
    items[#items + 1] = { label = "Open", bold = true, fn = function() open_entry(e) end }
    items[#items + 1] = { label = "Open with…", fn = function() open_with(e) end }
  end
  items[#items + 1] = { label = "Rename", fn = function() rename(e) end }
  items[#items + 1] = { label = "Copy", fn = function() clipboard = { mode = "copy", paths = { e.path } }; ui.toast("Copied: open a folder and tap Paste"); refresh(true) end }
  items[#items + 1] = { label = "Move", fn = function() clipboard = { mode = "move", paths = { e.path } }; ui.toast("Open the new folder and tap Paste"); refresh(true) end }
  items[#items + 1] = { label = "Delete", fn = function()
    ui.confirm{ title = "Delete “" .. e.name .. "”?", text = e.dir and "The folder and everything in it are deleted from the SD card." or
      "The file is deleted from the SD card. This cannot be undone.", ok = "Delete", on_ok = function()
        local ok, err = remove_tree(e.path)
        books_changed(e.path)
        ui.toast(ok and "Deleted" or tostring(err))
        refresh(true)
      end }
  end }
  items[#items + 1] = { label = "Details", fn = function() details(e) end }
  ui.menu{ title = e.name, items = items, anchor = r, w = 600 }
end

-- ---------------------------------------------------------------- places

local function places()
  local list = {
    { "Home", HOME, "home" }, { "Books", HOME .. "/Books", "book" }, { "Downloads", HOME .. "/Books/Downloads", "file" },
    { "Pictures", HOME .. "/Pictures", "image" }, { "Notes", HOME .. "/Notes", "file_text" }, { "Sketches", HOME .. "/Sketches", "image" },
    { "Apps", HOME .. "/Apps", "archive" }, { "Fonts", HOME .. "/Fonts", "file" }, { "SD card (everything)", "/", "folder" },
  }
  local items = {}
  for _, p in ipairs(list) do
    if p[2] == HOME .. "/Pictures" then gx.fs.mkdir(p[2]) end
    if gx.fs.stat(p[2]) then
      items[#items + 1] = { title = p[1], sub = p[2], icon = p[3], fn = function() ui.pop_screen(); go(p[2]) end }
    end
  end
  ui.list_screen{ title = "Places", items = items }
end

-- ---------------------------------------------------------------- screen

screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
header = screen:add(ui.Header{ title = "Files",
  back = function()
    if selecting then selecting, selected = false, {}; refresh() return end
    if cwd ~= "/" and cwd ~= (pick and "/" or "") and cwd ~= HOME then go(parent(cwd)) return end
    if cwd == HOME and not pick then gx.exit() return end
    if cwd == HOME and pick then go("/") return end
    if cwd == "/" and pick then gx.files.picked(nil); gx.exit("files:picked") return end
    go(HOME)
  end })

-- the path bar: tap a part to jump there; "Places" on the left
local PathBar = ui.class(ui.View)
function PathBar:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f = ui.font(24, true)
  local x = M
  S.rrect_outline(x, self.y + 14, 150, self.h - 28, 26, 2, ui.BLACK)
  S.text(x + (150 - f:width("Places")) // 2, self.y + (self.h - f:height()) // 2, "Places", f)
  x = x + 170
  self.parts = {}
  local parts = {}
  local p = ""
  for seg in cwd:gmatch("[^/]+") do p = p .. "/" .. seg; parts[#parts + 1] = { seg, p } end
  table.insert(parts, 1, { "/", "/" })
  -- show the tail that fits
  local fr = ui.font(24)
  local total = 0
  local first = #parts
  for i = #parts, 1, -1 do
    local w = fr:width(parts[i][1]) + 34
    if total + w > self.w - x - M then break end
    total = total + w
    first = i
  end
  for i = first, #parts do
    local t = parts[i][1]
    local w = fr:width(t)
    S.text(x, self.y + (self.h - fr:height()) // 2, t, i == #parts and ui.font(24, true) or fr, i == #parts and ui.BLACK or ui.DARK)
    self.parts[#self.parts + 1] = { x = x, w = w, path = parts[i][2] }
    x = x + w
    if i < #parts then S.text(x + 8, self.y + (self.h - fr:height()) // 2, "›", fr, ui.GRAY); x = x + 34 end
  end
  S.fill(0, self.y + self.h - 1, W, 1, ui.LIGHT)
end
function PathBar:on_tap(x)
  if x < M + 160 then places() return end
  for _, p in ipairs(self.parts or {}) do
    if x >= p.x - 10 and x < p.x + p.w + 10 then go(p.path) return end
  end
end
screen:add(PathBar{ x = 0, y = 112, w = W, h = 84 })

pager = screen:add(ui.Pager{ x = 0, y = 196, w = W, h = H - 196, item_h = 116, items = {}, footer = true,
  draw_item = function(p, it, x, y, w, h) ui.draw_list_row(it, x, y, w, h) end })
pager.press_item = function(p, it, x, y, w, h) S.fill(x, y, w, h, ui.LIGHT) end
pager.on_item = function(p, it)
  local e = it.entry
  if selecting then
    selected[e.path] = not selected[e.path] or nil
    update_header()
    pager:set_items(items_for_pager())
    screen:redraw("text")
    return
  end
  open_entry(e)
end
function pager:on_long_press(x, y)
  if pick or selecting then return end
  local per = self:per_page()
  for i = 1, per do
    local cx, cy, cw, ch = self:cell(i)
    if y >= cy and y < cy + ch then
      local it = self.items[(self.page - 1) * per + i]
      if it then item_menu(it.entry, { x = M, y = cy, w = cw - 2 * M, h = ch }) end
      return
    end
  end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  if #entries > 0 then return end
  local f = ui.font(28)
  local t = pick and "No matching files here." or "This folder is empty."
  S.text((W - f:width(t)) // 2, 500, t, f, ui.DARK)
end
screen:add(Empty{ x = 0, y = 400, w = W, h = 200 })

load_dir()
update_header()
pager:set_items(items_for_pager())
if highlight then                    -- the page with the file on it
  for k, e in ipairs(entries) do if e.path == highlight then pager.page = (k - 1) // pager:per_page() + 1 end end
end

ui.run{
  root = screen,
  on_resume = function() refresh(true) end,
  on_library = function() refresh(true) end,
  on_swipe = function(dir) if dir == "left" then pager:flip(1) elseif dir == "right" then pager:flip(-1) end end,
  on_quit = function() if not pick then save_prefs() end end,
}
if not pick then save_prefs() end
