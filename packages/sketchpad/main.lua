--[[
Sketchpad - a GlyphexOS sample app.

Shows how to use raw touch events (down/move/up) with the fastest display
updates ("fast" = A2/DU waveforms, ~120 ms) and how to save data in the
package's data directory. Drawings are kept in sketch.pgm and restored the
next time the app opens.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local BAR = 112
local AREA = { x = 0, y = BAR, w = W, h = H - BAR }
local pen = 6                       -- radius
local last                          -- previous point while drawing
local strokes = 0

local function draw_bar()
  S.fill(0, 0, W, BAR, ui.WHITE)
  S.fill(0, BAR - 2, W, 2, ui.BLACK)
  local f = ui.font(36, true)
  S.text(40, (BAR - f:height()) // 2, "Sketchpad", f)
  local fb = ui.font(28, true)
  local x = W - 40
  for _, b in ipairs({ { "Close", "close" }, { "Clear", "clear" }, { pen > 6 and "Thin" or "Thick", "pen" } }) do
    local w = fb:width(b[1]) + 48
    x = x - w
    S.rrect_outline(x, 22, w, BAR - 44, 16, 3, ui.BLACK)
    S.text(x + 24, (BAR - fb:height()) // 2, b[1], fb)
    b.x, b.w = x, w
    _G["btn_" .. b[2]] = b
    x = x - 20
  end
end

local function save()
  -- Save the drawing area as a PGM image in the data directory.
  local rows = {}
  for y = AREA.y, AREA.y + AREA.h - 1, 2 do
    local row = {}
    for x = 0, W - 1, 2 do row[#row + 1] = string.char(S.peek(x, y)) end
    rows[#rows + 1] = table.concat(row)
  end
  local data = string.format("P5\n%d %d\n255\n", W // 2, #rows) .. table.concat(rows)
  gx.fs.write("sketch.pgm", data)
end

local function restore()
  local img = gx.image.load(gx.package.data_dir .. "/sketch.pgm")
  if img then
    local full = img:scale(W, AREA.h)
    S.image(full, 0, AREA.y)
  end
end

local function redraw()
  S.clear(ui.WHITE)
  draw_bar()
  restore()
  S.refresh("full")
end

local function hit(b, x, y) return b and y < BAR and x >= b.x and x < b.x + b.w end

local function dot(x, y)
  if y < AREA.y + pen then return end
  S.circle(x, y, pen, ui.BLACK)
end

local function line_to(x, y)
  if not last then dot(x, y); last = { x, y }; return end
  local dx, dy = x - last[1], y - last[2]
  local n = math.max(1, math.floor(math.sqrt(dx * dx + dy * dy) / (pen * 0.7)))
  for i = 1, n do dot(last[1] + dx * i // n, last[2] + dy * i // n) end
  last = { x, y }
end

redraw()
gx.log("ready; data directory " .. gx.package.data_dir)

while true do
  local ev = gx.event.wait()
  local t = ev.type
  if t == "quit" then save(); break
  elseif t == "resume" then redraw()
  elseif t == "down" and ev.y >= AREA.y then
    last = nil
    line_to(ev.x, ev.y)
    S.refresh("fast")
  elseif t == "move" and last then
    line_to(ev.x, ev.y)
    S.refresh("fast")                -- the system merges updates while one runs
  elseif t == "up" and last then
    last = nil
    strokes = strokes + 1
  elseif t == "tap" and ev.y < BAR then
    if hit(btn_close, ev.x, ev.y) then save(); gx.exit("saved")
    elseif hit(btn_clear, ev.x, ev.y) then
      S.fill(AREA.x, AREA.y, AREA.w, AREA.h, ui.WHITE)
      S.refresh("full")
      gx.fs.remove("sketch.pgm")
    elseif hit(btn_pen, ev.x, ev.y) then
      pen = pen > 6 and 6 or 14
      draw_bar()
      S.refresh("text")
    end
  end
end
