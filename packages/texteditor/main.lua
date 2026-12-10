--[[
Text Editor - read and edit any text file (opens = text: JSON, code, notes,
logs, configuration, subtitles, CSV, Markdown, ...).

  view      the file page by page, with line numbers; wrapped or not;
            a proportional or a monospace font; find; go to a line
  edit      tap a line: that part of the file (up to 40 lines) opens in the
            on-screen keyboard editor, so even large files stay fast;
            "Edit page" edits what is on the screen, small files can be
            edited as a whole
  save      keeps the file's line endings (LF / CRLF) and its last newline;
            "Save as" anywhere on the card; asks before leaving unsaved work

Started from the file manager with the file's path as the argument, or from
the launcher (new file / recent files).
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 30
local TOP = 112
local CONF = "editor.conf"

local prefs = { size = 26, mono = true, wrap = true, numbers = true, recent = "" }
do
  local t = gx.fs.read(CONF)
  if t then for k, v in t:gmatch("([%w_]+)=([^\n]*)") do
    if v == "true" then prefs[k] = true elseif v == "false" then prefs[k] = false
    elseif tonumber(v) and k ~= "recent" then prefs[k] = tonumber(v) else prefs[k] = v end
  end end
end
local function save_prefs()
  local t = {}
  for k, v in pairs(prefs) do t[#t + 1] = k .. "=" .. tostring(v) end
  gx.fs.write(CONF, table.concat(t, "\n") .. "\n")
end

local function add_recent(path)
  local list = { path }
  for p in (prefs.recent or ""):gmatch("[^|]+") do if p ~= path and #list < 12 then list[#list + 1] = p end end
  prefs.recent = table.concat(list, "|")
  save_prefs()
end

-- ---------------------------------------------------------------- document

local doc = { path = nil, lines = { "" }, crlf = false, final_nl = true, dirty = false, binary = false }

local function load_file(path)
  local data, err = gx.fs.read(path)
  if not data then return nil, err end
  local d = { path = path, crlf = data:find("\r\n", 1, true) ~= nil, final_nl = data:sub(-1) == "\n" or #data == 0,
              dirty = false, lines = {} }
  d.binary = data:sub(1, 8192):find("\0", 1, true) ~= nil
  if data:sub(1, 3) == "\239\187\191" then d.bom = true; data = data:sub(4) end
  if d.crlf then data = data:gsub("\r\n", "\n") end
  for line in (data .. (d.final_nl and "" or "\n")):gmatch("([^\n]*)\n") do d.lines[#d.lines + 1] = line end
  if #d.lines == 0 then d.lines[1] = "" end
  return d
end

local function serialize(d)
  local nl = d.crlf and "\r\n" or "\n"
  local s = table.concat(d.lines, nl)
  if d.final_nl then s = s .. nl end
  if d.bom then s = "\239\187\191" .. s end
  return s
end

local function save_to(path)
  local ok, err = gx.fs.write(path, serialize(doc))
  if not ok then ui.toast("Could not save: " .. tostring(err), 3500) return false end
  doc.path = path
  doc.dirty = false
  add_recent(path)
  ui.toast("Saved")
  return true
end

-- ---------------------------------------------------------------- layout of pages

local font, numfont
local function make_fonts()
  font = prefs.mono and gx.font.family("Liberation Mono", prefs.size) or ui.font(prefs.size >= 32 and 32 or prefs.size >= 28 and 28 or 24)
  if not font then font = ui.font(24) end
  numfont = ui.font(20)
end
make_fonts()

local view = { top = 1, top_row = 1, hist = {}, mark = nil }   -- first line (and its first wrapped row) on the page
local BODY_Y, BODY_H = TOP + 8, H - TOP - 8 - 70

local function gutter_w()
  if not prefs.numbers then return 0 end
  return numfont:width(tostring(#doc.lines)) + 24
end

-- wrapped rows of one line: list of {start, stop} byte ranges
local wrap_cache = {}
local function rows_of(i)
  local key = i
  local c = wrap_cache[key]
  if c and c.text == doc.lines[i] then return c.rows end
  local s = doc.lines[i] or ""
  local rows = {}
  local maxw = W - 2 * M - gutter_w()
  if not prefs.wrap or s == "" then rows[1] = { 1, #s }
  else
    local pos = 1
    while pos <= #s do
      local n = font:fit(s:sub(pos), maxw)
      if n <= 0 then n = 1 end
      local stop = pos + n - 1
      if stop < #s then
        local cut = s:sub(pos, stop):match(".*()[%s,;%-/]")
        if cut and cut > n // 3 then stop = pos + cut - 1 end
      end
      rows[#rows + 1] = { pos, stop }
      pos = stop + 1
    end
    if #rows == 0 then rows[1] = { 1, 0 } end
  end
  wrap_cache[key] = { text = doc.lines[i], rows = rows }
  return rows
end

local function line_h() return font:height() + 6 end
local function rows_per_page() return math.max(1, BODY_H // line_h()) end

-- the lines (and rows) that fit from view.top/top_row
local function page_layout()
  local out = {}
  local i, r = view.top, view.top_row
  local n = rows_per_page()
  while #out < n and i <= #doc.lines do
    local rows = rows_of(i)
    while r <= #rows and #out < n do
      out[#out + 1] = { line = i, row = r, range = rows[r] }
      r = r + 1
    end
    if r > #rows then i = i + 1; r = 1 end
  end
  return out, i, r
end

local function goto_line(n)
  view.top = math.max(1, math.min(n, #doc.lines))
  view.top_row = 1
  view.hist = {}
end

-- ---------------------------------------------------------------- screen

local screen, header, body
local search_text = nil

local function title_of() return doc.path and doc.path:match("([^/]+)$") or "New text" end

local function update_header()
  header.title = (doc.dirty and "• " or "") .. title_of()
  local lay = page_layout()
  local first, last = lay[1] and lay[1].line or 1, lay[#lay] and lay[#lay].line or 1
  header.subtitle = string.format("Lines %d–%d of %d%s%s", first, last, #doc.lines, doc.crlf and " · CRLF" or "",
    doc.binary and " · binary file (view only)" or "")
end

local function redraw(kind)
  update_header()
  screen:redraw(kind or "text")
end

local Body = ui.class(ui.View)
function Body:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local lay = page_layout()
  local gw = gutter_w()
  local lh = line_h()
  self.rows = lay
  for k, row in ipairs(lay) do
    local y = self.y + (k - 1) * lh
    local text = doc.lines[row.line] or ""
    local part = text:sub(row.range[1], row.range[2])
    if view.mark == row.line then S.fill(0, y - 2, W, lh, ui.LIGHT) end
    if prefs.numbers and row.row == 1 then
      local t = tostring(row.line)
      S.text(M + gw - 16 - numfont:width(t), y + (lh - numfont:height()) // 2, t, numfont, ui.GRAY)
    elseif prefs.numbers then
      S.text(M + gw - 16 - numfont:width("↪"), y + (lh - numfont:height()) // 2, "↪", numfont, ui.LIGHT)
    end
    part = part:gsub("\t", "    ")
    if doc.binary then part = part:gsub("[%z\1-\8\11-\31\127]", "·") end
    if not prefs.wrap and font:width(part) > W - 2 * M - gw then
      local n = font:fit(part, W - 2 * M - gw - font:width("…"))
      part = part:sub(1, n) .. "…"
    end
    S.text(M + gw, y + 3, part, font)
  end
  if prefs.numbers then S.fill(M + gw - 8, self.y, 1, #lay * lh, ui.LIGHT) end
  -- footer
  local fs = ui.font(22)
  local total_rows_hint = string.format("%d%%", math.floor((view.top - 1) * 100 / math.max(1, #doc.lines)))
  S.fill(0, H - 70, W, 70, ui.WHITE)
  S.fill(0, H - 70, W, 1, ui.LIGHT)
  S.text(M, H - 70 + (70 - fs:height()) // 2, "Tap a line to edit it  ·  swipe or tap the sides to turn pages", fs, ui.DARK)
  S.text(W - M - fs:width(total_rows_hint), H - 70 + (70 - fs:height()) // 2, total_rows_hint, fs, ui.DARK)
end

local function next_page()
  local _, i, r = page_layout()
  if i > #doc.lines then ui.toast("End of the file", 900) return end
  view.hist[#view.hist + 1] = { view.top, view.top_row }
  view.top, view.top_row = i, r
  redraw("text")
end

local function prev_page()
  if #view.hist > 0 then
    local h = table.remove(view.hist)
    view.top, view.top_row = h[1], h[2]
  else
    if view.top == 1 and view.top_row == 1 then return end
    -- go back one page worth of rows
    local need = rows_per_page()
    local i, r = view.top, view.top_row - 1
    while need > 0 and i >= 1 do
      if r < 1 then i = i - 1; if i < 1 then break end; r = #rows_of(i) end
      need = need - 1
      if need > 0 then r = r - 1 end
    end
    view.top, view.top_row = math.max(1, i), math.max(1, r)
  end
  redraw("text")
end

local edit_range   -- forward

function Body:on_tap(x, y)
  if x < 110 then prev_page() return end
  if x > W - 110 then next_page() return end
  local k = (y - self.y) // line_h() + 1
  local row = self.rows and self.rows[k]
  if not row then return end
  edit_range(row.line, math.min(#doc.lines, row.line + 39))
end
function Body:on_swipe(d)
  if d == "left" or d == "up" then next_page() else prev_page() end
end
function Body:on_long_press(x, y)
  local k = (y - self.y) // line_h() + 1
  local row = self.rows and self.rows[k]
  if not row then return end
  local i = row.line
  ui.menu{ title = "Line " .. i, anchor = { x = M, y = y - 30, w = W - 2 * M, h = 60 }, items = {
    { label = "Edit from here", fn = function() edit_range(i, math.min(#doc.lines, i + 39)) end },
    { label = "Insert a line above", fn = function() table.insert(doc.lines, i, ""); doc.dirty = true; wrap_cache = {}; redraw() end },
    { label = "Insert a line below", fn = function() table.insert(doc.lines, i + 1, ""); doc.dirty = true; wrap_cache = {}; redraw() end },
    { label = "Duplicate line", fn = function() table.insert(doc.lines, i + 1, doc.lines[i]); doc.dirty = true; wrap_cache = {}; redraw() end },
    { label = "Delete line", fn = function()
        if #doc.lines > 1 then table.remove(doc.lines, i) else doc.lines[1] = "" end
        doc.dirty = true; wrap_cache = {}; redraw() end },
  } }
end

function edit_range(a, b)
  if doc.binary then ui.toast("This is a binary file: editing it would damage it") return end
  local chunk = table.concat(doc.lines, "\n", a, b)
  ui.edit_text{ title = a == b and ("Line " .. a) or string.format("Lines %d–%d", a, b), text = chunk, multiline = true,
    font = prefs.mono and gx.font.family("Liberation Mono", 26) or nil, allow_empty = true, max_len = 200000,
    on_done = function(t)
      if t == chunk then return end
      local new = {}
      for line in (t .. "\n"):gmatch("([^\n]*)\n") do new[#new + 1] = line end
      for _ = a, b do table.remove(doc.lines, a) end
      for k, l in ipairs(new) do table.insert(doc.lines, a + k - 1, l) end
      if #doc.lines == 0 then doc.lines[1] = "" end
      doc.dirty = true
      wrap_cache = {}
      view.hist = {}
      redraw("full")
    end }
end

local function edit_page()
  local lay = page_layout()
  if #lay == 0 then edit_range(#doc.lines, #doc.lines) return end
  edit_range(lay[1].line, lay[#lay].line)
end

local function edit_all()
  local size = 0
  for _, l in ipairs(doc.lines) do size = size + #l + 1 end
  if size > 48 * 1024 then ui.toast("The file is large: edit it part by part (tap a line)", 3000) return end
  edit_range(1, #doc.lines)
end

local function find(text, from)
  if not text or text == "" then return end
  local needle = text:lower()
  local n = #doc.lines
  for k = 0, n - 1 do
    local i = (from - 1 + k) % n + 1
    if doc.lines[i]:lower():find(needle, 1, true) then
      if k > 0 and i < from then ui.toast("Continued from the top", 1200) end
      goto_line(math.max(1, i - 2))
      view.mark = i
      redraw("text")
      return i
    end
  end
  ui.toast("“" .. text .. "” not found")
end

local function ask_find()
  ui.ask_text{ title = "Find", text = search_text or "", done_label = "Find", on_done = function(t)
    search_text = t
    find(t, view.top)
  end }
end

local function format_json()
  local src = table.concat(doc.lines, "\n")
  local out, ind, instr, esc = {}, 0, false, false
  local function nl() out[#out + 1] = "\n" .. string.rep("  ", ind) end
  for ch in src:gmatch(".") do
    if instr then
      out[#out + 1] = ch
      if esc then esc = false elseif ch == "\\" then esc = true elseif ch == '"' then instr = false end
    elseif ch == '"' then instr = true; out[#out + 1] = ch
    elseif ch == "{" or ch == "[" then ind = ind + 1; out[#out + 1] = ch; nl()
    elseif ch == "}" or ch == "]" then ind = math.max(0, ind - 1); nl(); out[#out + 1] = ch
    elseif ch == "," then out[#out + 1] = ch; nl()
    elseif ch == ":" then out[#out + 1] = ": "
    elseif not ch:match("%s") then out[#out + 1] = ch end
  end
  local t = table.concat(out):gsub("([%[{])\n%s*([%]}])", "%1%2")
  doc.lines = {}
  for line in (t .. "\n"):gmatch("([^\n]*)\n") do doc.lines[#doc.lines + 1] = line end
  doc.dirty = true
  wrap_cache = {}
  goto_line(1)
  redraw("full")
end

local function save_as()
  local dir = doc.path and doc.path:match("^(.*)/[^/]+$") or ((gx.paths and gx.paths.home or "/home/reader") .. "/Notes")
  local name = doc.path and doc.path:match("([^/]+)$") or "text.txt"
  ui.ask_text{ title = "Save as", text = dir .. "/" .. name, done_label = "Save", on_done = function(p)
    if not p:match("^/") then p = dir .. "/" .. p end
    if gx.fs.stat(p) and p ~= doc.path then
      ui.confirm{ title = "Replace " .. p:match("([^/]+)$") .. "?", text = "A file with that name exists there.", ok = "Replace",
        on_ok = function() if save_to(p) then redraw() end end }
      return
    end
    gx.fs.mkdir(p:match("^(.*)/[^/]+$") or "/")
    if save_to(p) then redraw() end
  end }
end

local function leave()
  if doc.dirty then
    ui.dialog{ title = "Save changes to " .. title_of() .. "?", text = "Your changes are lost otherwise.", buttons = {
      { label = "Don't save", on_tap = function() gx.exit() end },
      { label = "Cancel" },
      { label = "Save", on_tap = function()
          if doc.path then if save_to(doc.path) then gx.exit() end else save_as() end
        end } } }
    return
  end
  gx.exit()
end

-- Back in the system top bar: the same question about unsaved work
ui.on_exit = function() leave(); return false end

local function more_menu(r)
  local items = {
    { label = "Save", fn = function() if doc.path then save_to(doc.path); redraw() else save_as() end end },
    { label = "Save as…", fn = save_as },
    { label = "Edit the whole file", fn = edit_all },
    { label = "Go to line…", fn = function()
        ui.ask_text{ title = "Go to line (1–" .. #doc.lines .. ")", done_label = "Go", on_done = function(t)
          local n = tonumber(t); if n then goto_line(n); view.mark = n; redraw() end end }
      end },
    { label = "Find next", disabled = not search_text, fn = function() find(search_text, (view.mark or view.top) + 1) end },
    { label = prefs.wrap and "Don't wrap long lines" or "Wrap long lines", fn = function()
        prefs.wrap = not prefs.wrap; save_prefs(); wrap_cache = {}; view.top_row = 1; view.hist = {}; redraw("full") end },
    { label = prefs.mono and "Proportional font" or "Monospace font", fn = function()
        prefs.mono = not prefs.mono; save_prefs(); make_fonts(); wrap_cache = {}; view.hist = {}; redraw("full") end },
    { label = "Text size…", sub = tostring(prefs.size), fn = function()
        ui.choose{ title = "Text size", selected = prefs.size, options = {
          { id = 20, label = "Small" }, { id = 24, label = "Medium" }, { id = 26, label = "Normal" },
          { id = 30, label = "Large" }, { id = 36, label = "Extra large" } },
          on_choose = function(v) prefs.size = v; save_prefs(); make_fonts(); wrap_cache = {}; view.hist = {}; redraw("full") end }
      end },
    { label = prefs.numbers and "Hide line numbers" or "Show line numbers", fn = function()
        prefs.numbers = not prefs.numbers; save_prefs(); wrap_cache = {}; view.hist = {}; redraw("full") end },
    { label = doc.crlf and "Use Unix line endings (LF)" or "Use Windows line endings (CRLF)", fn = function()
        doc.crlf = not doc.crlf; doc.dirty = true; redraw() end },
  }
  if doc.path and doc.path:lower():match("%.json$") then table.insert(items, 4, { label = "Format JSON", fn = format_json }) end
  if doc.path then
    items[#items + 1] = { label = "Reload from the card", fn = function()
      local d = load_file(doc.path)
      if d then doc = d; wrap_cache = {}; goto_line(view.top); redraw("full") end
    end }
  end
  ui.menu{ anchor = r, w = 600, items = items }
end

screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
header = screen:add(ui.Header{ title = "Text Editor", back = leave, actions = {
  { icon = "search", fn = function() ask_find() end },
  { label = "Edit page", filled = true, fn = function() edit_page() end },
  { icon = "more", fn = function(r) more_menu(r) end },
} })
body = screen:add(Body{ x = 0, y = BODY_Y, w = W, h = H - BODY_Y })

-- ---------------------------------------------------------------- start

local function open_path(p)
  local d, err = load_file(p)
  if not d then
    if not gx.fs.stat(p) then doc = { path = p, lines = { "" }, crlf = false, final_nl = true, dirty = false } return true end
    ui.toast("Cannot open " .. p .. ": " .. tostring(err), 4000)
    return false
  end
  doc = d
  add_recent(p)
  if d.binary then ui.toast("This looks like a binary file: shown read-only", 3500) end
  return true
end

local arg = gx.package.arg or ""
local function start_screen()
  local items = { { title = "New text", sub = "Start an empty file", icon = "plus", fn = function()
    ui.pop_screen(); doc = { path = nil, lines = { "" }, crlf = false, final_nl = true, dirty = false }; goto_line(1); redraw("full") end } }
  items[#items + 1] = { title = "Open a file…", sub = "Choose with the file manager", icon = "folder", fn = function()
    local ok, err = gx.files.pick{ title = "Open a text file", types = "text" }
    if not ok then ui.toast(tostring(err)) end
  end }
  for p in (prefs.recent or ""):gmatch("[^|]+") do
    if gx.fs.stat(p) then
      items[#items + 1] = { title = p:match("([^/]+)$"), sub = p, icon = "file_text", fn = function()
        if open_path(p) then ui.pop_screen(); goto_line(1); redraw("full") end end }
    end
  end
  ui.list_screen{ title = "Text Editor", items = items, on_back = function() gx.exit() end }
end

if arg ~= "" and not arg:match("^pick") then open_path(arg) else ui.after(10, start_screen) end
update_header()
ui.run{
  root = screen,
  on_resume = function(ev)
    if ev.result == "files:picked" then
      local r = gx.files.result()
      if r and r[1] and open_path(r[1]) then
        while ui.screen_depth() > 0 do ui.pop_screen() end
        goto_line(1)
      end
    end
    redraw("full")
  end,
  on_quit = function() if doc.dirty and doc.path then gx.fs.write(doc.path .. ".autosave", serialize(doc)) end end,
}
