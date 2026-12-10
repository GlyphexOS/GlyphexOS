--[[
Sketchpad - a GlyphexOS app for drawing with your finger.

  Gallery   all sketches in /home/reader/Sketches (PNG, open them on a PC too);
            tap one to keep drawing, hold it to rename or delete it
  Canvas    three pen sizes, eraser, undo / redo, clear, save (asks for a name
            the first time); leaving with unsaved changes asks first

Each sketch is <name>.png plus <name>.strokes (the pen strokes, so undo and
the eraser keep working after reopening). Thumbnails are cached in
Sketches/.thumbs. Strokes use the fastest black/white display updates.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local DIR = gx.paths.home .. "/Sketches"
local THUMBS = DIR .. "/.thumbs"
local BAR = 120
local AREA = { x = 0, y = BAR, w = W, h = H - BAR }
local PENS = { 3, 7, 14 }
local ERASER = 30

local gallery_root, show_gallery          -- forward
local refresh_gallery

-- ---------------------------------------------------------------- files

local function sanitize(s)
  s = (s or ""):gsub("[/\\:%*%?\"<>|%c]", " "):gsub("%s+", " "):gsub("^%s+", ""):gsub("%s+$", "")
  return #s > 60 and s:sub(1, 60) or s
end

local function list_sketches()
  local out = {}
  for _, e in ipairs(gx.fs.list(DIR) or {}) do
    if not e.dir and e.name:match("%.png$") then
      local name = e.name:gsub("%.png$", "")
      local st = gx.fs.stat(DIR .. "/" .. e.name) or {}
      out[#out + 1] = { name = name, mtime = st.mtime or 0 }
    end
  end
  table.sort(out, function(a, b) return a.mtime > b.mtime end)
  return out
end

local function encode_strokes(strokes)
  local t = {}
  for _, st in ipairs(strokes) do
    t[#t + 1] = (st.erase and "e " or "p ") .. st.size .. " " .. table.concat(st.pts, " ")
  end
  return table.concat(t, "\n")
end

local function decode_strokes(s)
  local out = {}
  for line in (s or ""):gmatch("[^\n]+") do
    local kind, size, rest = line:match("^(%a) (%d+) ?(.*)$")
    if kind then
      local pts = {}
      for n in rest:gmatch("%-?%d+") do pts[#pts + 1] = tonumber(n) end
      out[#out + 1] = { erase = kind == "e", size = tonumber(size), pts = pts }
    end
  end
  return out
end

-- 0.3.0 kept one drawing in the app's data folder
local function migrate()
  local old = gx.package.data_dir .. "/sketch.pgm"
  if not gx.fs.stat(old) then return end
  local img = gx.image.load(old)
  if img then
    gx.fs.mkdir(DIR)
    img:scale(W, AREA.h):save(DIR .. "/My first sketch.png")
  end
  gx.fs.remove(old)
end

-- ---------------------------------------------------------------- canvas

local function open_canvas(name)
  local strokes, redo = {}, {}
  local background                       -- PNG without strokes file (made elsewhere)
  local tool, pen = "pen", 2
  local dirty = false
  local cur                              -- stroke being drawn
  if name then
    local s = gx.fs.read(DIR .. "/" .. name .. ".strokes")
    if s then strokes = decode_strokes(s)
    else background = gx.image.load(DIR .. "/" .. name .. ".png") end
  end

  local function dot(x, y, r, gray)
    if y - r < AREA.y then return end
    S.circle(x, y, r, gray)
  end

  local function segment(x0, y0, x1, y1, r, gray)
    local dx, dy = x1 - x0, y1 - y0
    local n = math.max(1, math.floor(math.sqrt(dx * dx + dy * dy) / math.max(1, r * 0.6)))
    for i = 1, n do dot(x0 + dx * i // n, y0 + dy * i // n, r, gray) end
  end

  local function draw_stroke(st)
    local gray = st.erase and ui.WHITE or ui.BLACK
    local p = st.pts
    if #p >= 2 then dot(p[1], p[2], st.size, gray) end
    for i = 3, #p - 1, 2 do segment(p[i - 2], p[i - 1], p[i], p[i + 1], st.size, gray) end
  end

  local function draw_canvas()
    S.fill(AREA.x, AREA.y, AREA.w, AREA.h, ui.WHITE)
    if background then S.image(background, 0, AREA.y) end
    for _, st in ipairs(strokes) do draw_stroke(st) end
  end

  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Bar = ui.class(ui.View)
  local buttons = {}

  local function save(then_fn)
    local function write(nm)
      gx.fs.mkdir(DIR)
      gx.fs.mkdir(THUMBS)
      local ok, err = S.save(DIR .. "/" .. nm .. ".png", AREA.x, AREA.y, AREA.w, AREA.h)
      if not ok then ui.toast("Could not save: " .. tostring(err)); return end
      gx.fs.write(DIR .. "/" .. nm .. ".strokes", encode_strokes(strokes))
      local img = S.capture(AREA.x, AREA.y, AREA.w, AREA.h)
      if img then img:fit(300, 380):save(THUMBS .. "/" .. nm .. ".png") end
      if name and name ~= nm then
        gx.fs.remove(DIR .. "/" .. name .. ".png"); gx.fs.remove(DIR .. "/" .. name .. ".strokes")
        gx.fs.remove(THUMBS .. "/" .. name .. ".png")
      end
      name = nm
      dirty = false
      ui.toast("Saved “" .. nm .. "”")
      if then_fn then then_fn() end
    end
    if name then write(name); return end
    local t = gx.time.localtime()
    local default = t and string.format("Sketch %04d-%02d-%02d %02d.%02d", t.year, t.month, t.day, t.hour, t.min) or "Sketch"
    ui.ask_text{ title = "Name this sketch", text = default, done_label = "Save", allow_empty = false, max_len = 60,
      validate = function(v)
        local nm = sanitize(v)
        if nm == "" then return "Please type a name" end
        if gx.fs.stat(DIR .. "/" .. nm .. ".png") then return "A sketch with this name exists" end
      end,
      on_done = function(v)
        -- the editor screen is back now: redraw the canvas before saving it as a picture
        write(sanitize(v))
      end }
  end

  -- Back in the system top bar while drawing: ask about unsaved changes, then close
  ui.on_exit = function()
    if not dirty then return true end
    ui.dialog{ title = "Save your changes?", text = name and ("“" .. name .. "” was changed.") or "This sketch has not been saved.",
      buttons = { { label = "Discard", on_tap = function() gx.exit() end },
                  { label = "Cancel" },
                  { label = "Save", on_tap = function() save(function() gx.exit() end) end } } }
    return false
  end

  local function leave()
    local function back() ui.on_exit = nil; ui.pop_screen(); refresh_gallery() end
    if not dirty then back(); return end
    ui.dialog{ title = "Save your changes?", text = name and ("“" .. name .. "” was changed.") or "This sketch has not been saved.",
      buttons = { { label = "Discard", on_tap = back },
                  { label = "Cancel" },
                  { label = "Save", on_tap = function() save(back) end } } }
  end

  local function redraw_bar() screen.children[1]:draw(); ui.request_refresh("fast") end

  local items = {
    { id = "back", icon = "back", w = 88 },
    { id = "pen1", label = "S", w = 84 }, { id = "pen2", label = "M", w = 84 }, { id = "pen3", label = "L", w = 84 },
    { id = "eraser", icon = "eraser", w = 96 },
    { id = "undo", icon = "undo", w = 88 }, { id = "redo", icon = "redo", w = 88 },
    { id = "refresh", icon = "refresh", w = 88 },
    { id = "clear", icon = "trash", w = 88 }, { id = "save", icon = "save", w = 104, filled = true },
  }
  function Bar:draw_self()
    S.fill(0, 0, W, BAR, ui.WHITE)
    S.fill(0, BAR - 3, W, 3, ui.BLACK)
    local total = 0
    for _, it in ipairs(items) do total = total + it.w end
    local gap = (W - 32 - total) / (#items - 1)
    local x = 16
    for _, it in ipairs(items) do
      it.x = math.floor(x)
      local on = it.filled or (tool == "pen" and it.id == "pen" .. pen) or (tool == "eraser" and it.id == "eraser")
      local dim = (it.id == "undo" and #strokes == 0) or (it.id == "redo" and #redo == 0)
      S.rrect(it.x, 20, it.w, BAR - 40, 16, on and ui.BLACK or ui.WHITE)
      if not on then S.rrect_outline(it.x, 20, it.w, BAR - 40, 16, 3, dim and ui.LIGHT or ui.BLACK) end
      local fg = on and ui.WHITE or (dim and ui.LIGHT or ui.BLACK)
      if it.icon then
        local ic = ui.icon(it.icon, 48)
        if ic then S.image(ic, it.x + (it.w - 48) // 2, 20 + (BAR - 40 - 48) // 2, fg) end
      else
        local r = PENS[tonumber(it.id:sub(4))]
        S.circle(it.x + it.w // 2, BAR // 2, math.max(3, r), fg)
      end
      x = x + it.w + gap
    end
  end
  function Bar:on_tap(x)
    for _, it in ipairs(items) do
      if x >= it.x and x < it.x + it.w then
        local id = it.id
        if id == "back" then leave()
        elseif id:sub(1, 3) == "pen" then tool, pen = "pen", tonumber(id:sub(4)); redraw_bar()
        elseif id == "eraser" then tool = "eraser"; redraw_bar()
        elseif id == "undo" and #strokes > 0 then
          redo[#redo + 1] = table.remove(strokes); dirty = true
          draw_canvas(); self:draw(); ui.request_refresh("text")
        elseif id == "redo" and #redo > 0 then
          strokes[#strokes + 1] = table.remove(redo); dirty = true
          draw_canvas(); self:draw(); ui.request_refresh("text")
        elseif id == "refresh" then
          -- a full flashing refresh clears the e-ink ghosts erased lines leave behind;
          -- only on request, never automatically while drawing
          draw_canvas(); self:draw(); ui.request_refresh("full")
        elseif id == "clear" then
          ui.dialog{ title = "Clear the page?", text = "Undo brings the drawing back.",
            buttons = { { label = "Cancel" }, { label = "Clear", on_tap = function()
              -- one big eraser stroke over everything keeps clearing undoable
              strokes[#strokes + 1] = { erase = true, size = 2000, pts = { W // 2, AREA.y + 2000 } }
              background = nil; dirty = true; redo = {}
              draw_canvas(); screen.children[1]:draw(); ui.request_refresh("full")
            end } } }
        elseif id == "save" then save()
        end
        return
      end
    end
  end
  screen:add(Bar{ x = 0, y = 0, w = W, h = BAR })

  local Canvas = ui.class(ui.View)
  function Canvas:draw_self() draw_canvas() end
  function Canvas:on_drag(phase, x, y)
    if phase == "down" then
      cur = { erase = tool == "eraser", size = tool == "eraser" and ERASER or PENS[pen], pts = { x, y } }
      dot(x, y, cur.size, cur.erase and ui.WHITE or ui.BLACK)
      ui.request_refresh("fast")
    elseif cur then
      local p = cur.pts
      if phase == "move" then
        local lx, ly = p[#p - 1], p[#p]
        if (x - lx) ^ 2 + (y - ly) ^ 2 < 9 then return end
        segment(lx, ly, x, y, cur.size, cur.erase and ui.WHITE or ui.BLACK)
        p[#p + 1] = x; p[#p + 1] = y
        S.refresh("fast")                 -- straight away: the system merges while one runs
      else
        strokes[#strokes + 1] = cur
        cur = nil
        redo = {}
        if not dirty or #strokes == 1 then dirty = true; screen.children[1]:draw() end
        dirty = true
        ui.request_refresh("fast")
      end
    end
  end
  screen:add(Canvas{ x = AREA.x, y = AREA.y, w = AREA.w, h = AREA.h })
  ui.push_screen(screen)
end

-- ---------------------------------------------------------------- gallery

local COLS, CELL_H = 3, 470
local grid

local function thumb(name)
  local img = gx.image.load(THUMBS .. "/" .. name .. ".png")
  if not img then
    local full = gx.image.load(DIR .. "/" .. name .. ".png")
    if full then
      img = full:fit(300, 380)
      gx.fs.mkdir(THUMBS)
      img:save(THUMBS .. "/" .. name .. ".png")
    end
  end
  return img
end

refresh_gallery = function()
  local items = { { new = true } }
  for _, s in ipairs(list_sketches()) do items[#items + 1] = s end
  grid:set_items(items)
  if ui.screen_depth() == 0 then ui.redraw_all("text") end
end

local Top = ui.class(ui.View)
function Top:draw_self()
  S.fill(0, 0, W, BAR, ui.WHITE)
  S.text(40, (BAR - ui.font(40, true):height()) // 2, "Sketchpad", ui.font(40, true))
  S.fill(0, BAR - 2, W, 2, ui.BLACK)
end

gallery_root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
gallery_root:add(Top{ x = 0, y = 0, w = W, h = BAR })
-- closing: Back in the system top bar
grid = gallery_root:add(ui.Pager{ x = 16, y = BAR + 16, w = W - 32, h = H - BAR - 16, cols = COLS, item_h = CELL_H,
  items = {},
  draw_item = function(_, it, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    local bx, bw, bh = x + 12, w - 24, h - 80
    if it.new then
      S.rrect_outline(bx, y + 12, bw, bh, 18, 3, ui.BLACK)
      ui.draw_icon("plus", bx, y + 12, bw, bh - 40, 72, ui.BLACK, false)
      local f = ui.font(28, true)
      S.text(bx + (bw - f:width("New sketch")) // 2, y + 12 + bh - 80, "New sketch", f)
      return
    end
    S.rect(bx, y + 12, bw, bh, 2, ui.BLACK)
    local img = thumb(it.name)
    if img then S.image(img, bx + (bw - img:width()) // 2, y + 12 + (bh - img:height()) // 2) end
    local f = ui.font(24, true)
    S.text_ellipsis(bx, y + 12 + bh + 12, it.name, f, bw)
  end,
  on_item = function(_, it) open_canvas(not it.new and it.name or nil) end,
})
function grid:on_long_press(x, y)
  local per = self:per_page()
  local col = math.min(COLS - 1, (x - self.x) // (self.w // COLS))
  local row = (y - self.y) // self.item_h
  local it = self.items[(self.page - 1) * per + row * COLS + col + 1]
  if not it or it.new then return end
  ui.dialog{ title = it.name, buttons = {
    { label = "Rename", on_tap = function()
        ui.ask_text{ title = "Rename sketch", text = it.name, done_label = "Rename", allow_empty = false, max_len = 60,
          on_done = function(v)
            local nm = sanitize(v)
            if nm == "" or nm == it.name then return end
            for _, ext in ipairs({ ".png", ".strokes" }) do
              local d = gx.fs.read(DIR .. "/" .. it.name .. ext)
              if d then gx.fs.write(DIR .. "/" .. nm .. ext, d); gx.fs.remove(DIR .. "/" .. it.name .. ext) end
            end
            gx.fs.remove(THUMBS .. "/" .. it.name .. ".png")
            refresh_gallery()
          end }
      end },
    { label = "Delete", on_tap = function()
        ui.dialog{ title = "Delete “" .. it.name .. "”?", buttons = { { label = "Cancel" }, { label = "Delete", on_tap = function()
          gx.fs.remove(DIR .. "/" .. it.name .. ".png"); gx.fs.remove(DIR .. "/" .. it.name .. ".strokes")
          gx.fs.remove(THUMBS .. "/" .. it.name .. ".png"); refresh_gallery() end } } }
      end },
    { label = "Close" } } }
end

migrate()
refresh_gallery()
ui.run{ root = gallery_root }
