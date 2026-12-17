--[[
GlyphexOS UI toolkit: the picture viewer (loaded by ui.lua; use it through `ui`).

  ui.image_viewer{ path = "/home/.../pic.jpg"  (or image = img),
                   title = "Photo from Alex",          -- default: the file name
                   paths = { ... }, index = 3,          -- optional: swipe through these
                   actions = { { label = "Reply", fn = function(path) end }, ... },
                   on_close = function() end }

A whole-screen viewer for any app (chat pictures, downloads, the file
manager): the picture fits the screen, a double tap or + zooms in around the
point (up to 8x), dragging moves a zoomed picture, the arrow turns it, Save
copies it into ~/Pictures. One tap shows or hides the bars. With `paths`,
swiping left/right goes to the next/previous picture. Back (or the system
Back) closes it and returns to the app exactly as it was.

E Ink: the picture is redrawn only when a gesture ends ("text" refresh,
"full" for a new picture), never while a finger moves.
]]

local ui = package.loaded.ui
local S = gx.screen

local ZOOMS = { 1, 1.5, 2, 3, 4, 6, 8 }
local BAR = 112                     -- top and bottom bars
local MAX_PIXELS = 12 * 1000 * 1000 -- decode budget: bigger pictures are reduced once

local function basename(p) return (p or ""):match("([^/]+)$") or p or "" end

local Viewer = ui.class(ui.View)

function Viewer:init()
  ui.View.init(self)
  self.fullscreen = true
  self.bars = true
  self.zoom = 1
  self.rot = 0
  self.last_tap = nil
end

function Viewer:load(path, image)
  self.path, self.err = path, nil
  self.orig, self.rimg, self.cache = nil, nil, nil
  self.zoom, self.rot = 1, 0
  local img, err = image, nil
  if not img and path then img, err = gx.image.load(path) end
  if not img then self.err = err or tr("This picture cannot be shown.") return end
  local w, h = img:width(), img:height()
  if w * h > MAX_PIXELS then                      -- keep memory in check: still sharp at 8x on screen
    local k = math.sqrt(MAX_PIXELS / (w * h))
    img = img:fit(math.floor(w * k), math.floor(h * k)) or img
  end
  self.orig = img
  self.nat_w, self.nat_h = w, h
  self.size = path and gx.fs.stat(path) and gx.fs.stat(path).size
  self:rotated()
end

function Viewer:rotated()
  if not self.orig then return nil end
  if not self.rimg then
    self.rimg = self.rot == 0 and self.orig or (self.orig.rotate and self.orig:rotate(self.rot)) or self.orig
    self.cx, self.cy = self.rimg:width() / 2, self.rimg:height() / 2
  end
  return self.rimg
end

-- the picture area: the whole screen (the bars float over it)
function Viewer:fit_scale()
  local im = self:rotated()
  if not im then return 1 end
  local s = math.min(self.w / im:width(), self.h / im:height())
  return math.min(s, 4)                            -- tiny pictures: up to 4x to fill the screen
end

function Viewer:scale() return self:fit_scale() * self.zoom end

-- clamp the centre so the picture never leaves an empty edge it could fill
function Viewer:clamp()
  local im = self:rotated()
  if not im then return end
  local sc = self:scale()
  local vw, vh = self.w / sc, self.h / sc
  local iw, ih = im:width(), im:height()
  if vw >= iw then self.cx = iw / 2 else self.cx = math.max(vw / 2, math.min(iw - vw / 2, self.cx)) end
  if vh >= ih then self.cy = ih / 2 else self.cy = math.max(vh / 2, math.min(ih - vh / 2, self.cy)) end
end

function Viewer:draw_picture()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local im = self:rotated()
  if not im then
    local f = ui.font(32, true)
    local t = self.err or tr("No picture")
    S.text_wrap(self.x + 60, self.y + self.h // 2 - 40, t, f, self.w - 120, 3, 4, ui.BLACK)
    return
  end
  self:clamp()
  local sc = self:scale()
  local iw, ih = im:width(), im:height()
  local vw, vh = self.w / sc, self.h / sc
  local x0, y0 = math.max(0, self.cx - vw / 2), math.max(0, self.cy - vh / 2)
  local cw, ch = math.min(iw - x0, vw), math.min(ih - y0, vh)
  local key = table.concat({ math.floor(x0), math.floor(y0), math.floor(cw), math.floor(ch), self.rot, self.zoom }, ":")
  if self.cache_key ~= key then
    local part = (x0 > 0 or y0 > 0 or cw < iw or ch < ih) and im:crop(math.floor(x0), math.floor(y0),
                  math.max(1, math.floor(cw)), math.max(1, math.floor(ch))) or im
    local dw, dh = math.max(1, math.floor(cw * sc + 0.5)), math.max(1, math.floor(ch * sc + 0.5))
    self.cache = (dw == part:width() and dh == part:height()) and part or part:scale(dw, dh)
    self.cache_key = key
  end
  local c = self.cache
  S.image(c, self.x + (self.w - c:width()) // 2, self.y + (self.h - c:height()) // 2)
end

function Viewer:button_rects()
  local W, y = self.w, self.y
  local by = y + self.h - BAR
  self.btn = {
    back = { x = 0, y = y, w = 130, h = BAR },
    rotate = { x = W - 130, y = y, w = 130, h = BAR },
    info = { x = W - 260, y = y, w = 130, h = BAR },
    minus = { x = 0, y = by, w = 150, h = BAR },
    plus = { x = 300, y = by, w = 150, h = BAR },
    fit = { x = 450, y = by, w = 200, h = BAR },
    save = { x = W - 260, y = by, w = 260, h = BAR },
  }
  if self.actions and self.actions[1] then self.btn.action = { x = 650, y = by, w = W - 260 - 650, h = BAR } end
end

function Viewer:draw_bars()
  if not self.bars then return end
  self:button_rects()
  local W, y = self.w, self.y
  local f, fb = ui.font(28), ui.font(32, true)
  -- top
  S.fill(0, y, W, BAR, ui.WHITE)
  S.fill(0, y + BAR - 3, W, 3, ui.BLACK)
  ui.draw_icon("back", 30, y + (BAR - 64) // 2, 64, 64, 56, ui.BLACK)
  local title = self.title or basename(self.path)
  if self.paths and #self.paths > 1 then title = string.format("%s  (%d / %d)", title, self.index, #self.paths) end
  S.text_ellipsis(130, y + (BAR - fb:height()) // 2, title, fb, W - 130 - 280)
  ui.draw_icon("info", W - 230, y + (BAR - 64) // 2, 64, 64, 52, ui.BLACK)
  ui.draw_icon("rotate", W - 100, y + (BAR - 64) // 2, 64, 64, 52, ui.BLACK)
  -- bottom
  local by = y + self.h - BAR
  S.fill(0, by, W, BAR, ui.WHITE)
  S.fill(0, by, W, 3, ui.BLACK)
  local big = ui.font(48, true)
  local function center(t, r, font, gray)
    S.text(r.x + (r.w - font:width(t)) // 2, r.y + (r.h - font:height()) // 2, t, font, gray or ui.BLACK)
  end
  local b = self.btn
  center("−", b.minus, big, self.zoom > 1 and ui.BLACK or ui.LIGHT)
  center(math.floor(self.zoom * 100 + 0.5) .. "%", { x = 150, y = by, w = 150, h = BAR }, f, ui.DARK)
  center("+", b.plus, big, self.zoom < ZOOMS[#ZOOMS] and ui.BLACK or ui.LIGHT)
  center(tr("Fit"), b.fit, fb, self.zoom > 1 and ui.BLACK or ui.LIGHT)
  if b.action then center(self.actions[1].label, b.action, fb) end
  center(self.saved and tr("Saved") or tr("Save"), b.save, fb, self.saved and ui.DARK or ui.BLACK)
end

function Viewer:draw_self()
  self:draw_picture()
  self:draw_bars()
end

local function hit(r, x, y) return r and x >= r.x and x < r.x + r.w and y >= r.y and y < r.y + r.h end

function Viewer:set_zoom(z, fx, fy)
  local im = self:rotated()
  if not im then return end
  z = math.max(ZOOMS[1], math.min(ZOOMS[#ZOOMS], z))
  if fx then                               -- keep the picture point under (fx, fy) where it is
    local sc = self:scale()
    local px = self.cx + (fx - (self.x + self.w / 2)) / sc
    local py = self.cy + (fy - (self.y + self.h / 2)) / sc
    self.zoom = z
    local sc2 = self:scale()
    self.cx = px - (fx - (self.x + self.w / 2)) / sc2
    self.cy = py - (fy - (self.y + self.h / 2)) / sc2
  else
    self.zoom = z
  end
  self:redraw("text")
end

function Viewer:step_zoom(d, fx, fy)
  local i = 1
  for k, z in ipairs(ZOOMS) do if z <= self.zoom + 0.01 then i = k end end
  if d < 0 and ZOOMS[i] >= self.zoom - 0.01 then i = i - 1 elseif d > 0 then i = i + 1 end
  i = math.max(1, math.min(#ZOOMS, i))
  self:set_zoom(ZOOMS[i], fx, fy)
end

function Viewer:show_info()
  local im = self:rotated()
  local lines = {}
  if self.path then lines[#lines + 1] = basename(self.path) end
  if self.nat_w then lines[#lines + 1] = trf("%d × %d pixels", self.nat_w, self.nat_h) end
  if self.size then lines[#lines + 1] = ui.size_text(self.size) end
  if self.path then lines[#lines + 1] = self.path:match("^(.*)/[^/]*$") or "" end
  if not im then lines[#lines + 1] = self.err or "" end
  ui.dialog{ title = tr("About this picture"), text = table.concat(lines, "\n"), buttons = { { label = tr("Close") } } }
end

function Viewer:save()
  if not self.path then ui.toast(tr("This picture has no file to save.")) return end
  local home = gx.paths and gx.paths.home or "/home/reader"
  local dir = home .. "/Pictures"
  gx.fs.mkdir(dir)
  local name = basename(self.path)
  local dest = dir .. "/" .. name
  if self.path == dest then self.saved = true; ui.toast(tr("Already in Pictures")); self:redraw("text") return end
  local base, ext = name:match("^(.*)(%.[^.]+)$")
  base, ext = base or name, ext or ""
  local n = 1
  while gx.fs.stat(dest) do n = n + 1; dest = string.format("%s/%s (%d)%s", dir, base, n, ext) end
  local data, err = gx.fs.read(self.path)
  local ok = data and gx.fs.write(dest, data)
  if ok then
    self.saved = true
    ui.toast(tr("Saved to Pictures"))
    self:redraw("text")
  else
    ui.toast(trf("Could not save: %s", tostring(err or tr("the card is full?"))), 3000)
  end
end

function Viewer:go(d)
  if not self.paths or #self.paths < 2 then return false end
  local i = self.index + d
  if i < 1 or i > #self.paths then ui.toast(d > 0 and tr("Last picture") or tr("First picture"), 1200) return true end
  self.index = i
  self.saved = false
  self.cache_key = nil
  self:load(self.paths[i])
  self:redraw("full")
  return true
end

function Viewer:close()
  ui.pop_screen()
  if self.on_close then self.on_close() end
end

function Viewer:on_tap(x, y)
  if self.bars then
    local b = self.btn or {}
    if hit(b.back, x, y) then self:close() return end
    if hit(b.rotate, x, y) then
      self.rot = (self.rot + 90) % 360
      self.rimg, self.cache_key = nil, nil
      self.zoom = 1
      self:redraw("full")
      return
    end
    if hit(b.info, x, y) then self:show_info() return end
    if hit(b.minus, x, y) then self:step_zoom(-1) return end
    if hit(b.plus, x, y) then self:step_zoom(1) return end
    if hit(b.fit, x, y) then self:set_zoom(1) return end
    if hit(b.save, x, y) then self:save() return end
    if hit(b.action, x, y) then self.actions[1].fn(self.path) return end
  end
  -- double tap: zoom in around the point (or back to fit when far in)
  local now = gx.uptime()
  local lt = self.last_tap
  if lt and now - lt.t < 420 and math.abs(lt.x - x) < 90 and math.abs(lt.y - y) < 90 then
    self.last_tap = nil
    if lt.timer then ui.cancel(lt.timer) end
    if self.zoom >= 3.9 then self:set_zoom(1) else self:step_zoom(1, x, y) end
    return
  end
  local entry = { t = now, x = x, y = y }
  entry.timer = ui.after(430, function()
    if self.last_tap == entry then
      self.last_tap = nil
      self.bars = not self.bars
      self:redraw("text")
    end
  end)
  self.last_tap = entry
end

function Viewer:on_long_press()
  local items = {
    { label = tr("Save to Pictures"), fn = function() self:save() end },
    { label = tr("Turn right"), fn = function() self.rot = (self.rot + 90) % 360; self.rimg = nil; self.zoom = 1; self:redraw("full") end },
    { label = tr("Turn left"), fn = function() self.rot = (self.rot + 270) % 360; self.rimg = nil; self.zoom = 1; self:redraw("full") end },
    { label = tr("Fit to screen"), fn = function() self:set_zoom(1) end },
    { label = tr("About this picture"), fn = function() self:show_info() end },
  }
  for i, a in ipairs(self.actions or {}) do table.insert(items, i, { label = a.label, fn = function() a.fn(self.path) end }) end
  if ui.menu then ui.menu{ title = self.title or basename(self.path), items = items } end
end

function Viewer:on_drag(phase, x, y)
  if phase == "down" then self.drag0 = { x = x, y = y, cx = self.cx, cy = self.cy } return end
  if phase ~= "up" or not self.drag0 then return end
  local d = self.drag0
  self.drag0 = nil
  local dx, dy = x - d.x, y - d.y
  if self.zoom <= 1.001 or (math.abs(dx) < 24 and math.abs(dy) < 24) then return end
  self.dragged = true
  local sc = self:scale()
  self.cx, self.cy = d.cx - dx / sc, d.cy - dy / sc
  self:redraw("text")
end

function Viewer:on_swipe(dir)
  if self.dragged then self.dragged = false return end
  if self.zoom > 1.001 then return end     -- a zoomed picture is moved by dragging
  if dir == "left" then self:go(1) elseif dir == "right" then self:go(-1)
  elseif dir == "down" and not self.paths then self:close() end
end

function Viewer:redraw(kind)
  if ui.top_overlay() then ui.redraw_all(kind) return end
  self:draw()
  ui.request_refresh(kind)
end

--- Open the viewer; returns it.
function ui.image_viewer(o)
  o = o or {}
  local v = Viewer{ x = 0, y = 0, w = ui.SCREEN_W or S.width(), h = ui.SCREEN_H or S.height(),
                    title = o.title, actions = o.actions, on_close = o.on_close, paths = o.paths, index = o.index or 1 }
  local path = o.path or (o.paths and o.paths[o.index or 1])
  if o.paths and o.path and not o.index then
    for i, p in ipairs(o.paths) do if p == o.path then v.index = i end end
  end
  v:load(path, o.image)
  local prev_exit = ui.on_exit
  -- the system Back closes the viewer, not the app
  ui.on_exit = function()
    if v.closed then return prev_exit and prev_exit() end
    v:close()
    return false
  end
  local close = v.close
  function v.close(self)
    if self.closed then return end
    self.closed = true
    ui.on_exit = prev_exit
    close(self)
  end
  ui.push_screen(v)
  return v
end

--- Pictures among files: the ones the viewer can show (for paths = ...).
function ui.is_picture(path)
  local e = (path or ""):lower():match("%.([a-z0-9]+)$")
  return e == "jpg" or e == "jpeg" or e == "png" or e == "gif" or e == "bmp" or e == "webp" or e == "pgm"
end
