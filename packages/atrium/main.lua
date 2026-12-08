--[[
Atrium - the default GlyphexOS home manager.

Layout:  top bar (section title, clock, front light, battery)
         content (Library | Apps | Settings)
         dock (three tabs)

Everything Atrium does goes through the public API (gx.* and the ui
toolkit), so it doubles as a worked example for writing your own home
manager. See docs/sdk/home-managers.md.
]]

local ui = require("ui")
local S = gx.screen

local A = {
  ui = ui,
  W = ui.W, H = ui.H,
  TOP_H = 104,
  DOCK_H = 156,
  M = 40,
  icons = {},
}
A.CONTENT = { x = 0, y = A.TOP_H, w = A.W, h = A.H - A.TOP_H - A.DOCK_H }

--- A.icon(name, size): package icon from icons/<name>.png, cached per size.
function A.icon(name, size)
  local k = name .. "@" .. size
  if not A.icons[k] then
    local img = gx.image.load("pkg:icons/" .. name .. ".png")
    A.icons[k] = img and img:fit(size, size) or false
  end
  return A.icons[k] or nil
end

local library = require("library")
local apps = require("apps")
local settings = require("settingsui")

local tabs = {
  { id = "library", label = "Library", icon = "library", module = library },
  { id = "apps", label = "Apps", icon = "apps", module = apps },
  { id = "settings", label = "Settings", icon = "settings", module = settings },
}
local current = 1

-- ---------------------------------------------------------------- top bar

local TopBar = ui.class(ui.View)

function TopBar:draw_self()
  local h = A.TOP_H
  S.fill(0, 0, A.W, h, ui.WHITE)
  S.fill(0, h - 2, A.W, 2, ui.BLACK)
  local ft = ui.font(40, true)
  S.text_ellipsis(A.M, (h - ft:height()) // 2, A.title or "", ft, A.W // 2 - A.M, ui.BLACK)

  -- right side, from the right edge: battery [+ percent], light, clock
  local x = A.W - A.M
  local bat = gx.power.battery()
  local pct = bat and bat.percent or 0
  local bw, bh = 64, 32
  x = x - bw
  ui.draw_battery(x, (h - bh) // 2, bw, bh, pct, bat and bat.charging)
  local right = A.W - A.M
  if gx.settings.get("ui.show_battery_percent") ~= false and bat then
    local fp = ui.font(28, true)
    local t = pct .. "%"
    x = x - 12 - fp:width(t)
    S.text(x, (h - fp:height()) // 2, t, fp)
  end
  self.battery_rect = { x = x - 12, y = 0, w = right - x + 24, h = h }
  x = x - 36
  local sun = A.icon("sun", 48)
  x = x - 48
  local lit = gx.light.get()
  if sun then S.image(sun, x, (h - 48) // 2, lit.on and ui.BLACK or ui.GRAY) end
  self.light_rect = { x = x - 30, y = 0, w = 108, h = h }
  x = x - 36
  local fc = ui.font(28, false)
  local clock = gx.time.clock()
  x = x - fc:width(clock)
  S.text(x, (h - fc:height()) // 2, clock, fc, ui.DARK)
end

local function in_rect(r, x, y) return r and x >= r.x and x < r.x + r.w and y >= r.y and y < r.y + r.h end

function TopBar:on_tap(x, y)
  if in_rect(self.battery_rect, x, y) then A.battery_popover(self.battery_rect)
  elseif in_rect(self.light_rect, x, y) then A.light_popover(self.light_rect) end
end

--- The battery panel: big percentage, gauge and status, like the stock
--- Kobo firmware's battery drop-down.
function A.battery_popover(anchor)
  local bat = gx.power.battery() or { percent = 0 }
  local status
  if bat.full then status = "Fully charged"
  elseif bat.charging then status = "Charging"
  elseif bat.usb then status = "Connected to USB"
  elseif bat.minutes_left and bat.minutes_left >= 0 then
    status = string.format("About %d h %02d min left", bat.minutes_left // 60, bat.minutes_left % 60)
  else status = "On battery" end
  ui.popover{
    anchor = anchor, w = 560, h = 300,
    draw = function(r)
      local fb = ui.font(64, true)
      local t = bat.percent .. "%"
      ui.draw_battery(r.x + 40, r.y + 44, 190, 92, bat.percent, bat.charging)
      S.text(r.x + 270, r.y + 40 + (92 - fb:height()) // 2, t, fb)
      local fs = ui.font(28, false)
      S.text(r.x + 40, r.y + 162, "Battery level", ui.font(28, true))
      S.text_ellipsis(r.x + 40, r.y + 204, status, fs, r.w - 80, ui.DARK)
    end,
    on_tap = function() return true end,
  }
end

--- Front light panel: on/off, brightness and colour temperature sliders.
function A.light_popover(anchor)
  local L = gx.light.get()
  ui.popover{
    anchor = anchor, w = 700, h = 450,
    draw = function(r)
      local fb = ui.font(30, true)
      S.text(r.x + 36, r.y + 40, "Front light", fb)
      S.text(r.x + 36, r.y + 130, "Brightness", fb)
      S.text(r.x + 36, r.y + 270, "Color temperature", fb)
      local fs = ui.font(22, false)
      S.text(r.x + 36, r.y + 386, "Cool", fs, ui.DARK)
      S.text(r.x + r.w - 36 - fs:width("Warm"), r.y + 386, "Warm", fs, ui.DARK)
    end,
    views = function(r)
      local toggle = ui.Toggle{ x = r.x + r.w - 36 - 96, y = r.y + 32, value = L.on }
      toggle.on_change = function(_, v) gx.light.set{ on = v }; A.topbar:redraw("text") end
      local b = ui.Slider{ x = r.x + 24, y = r.y + 176, w = r.w - 48, min = 1, max = 100, value = L.brightness }
      b.on_preview = function(_, v) gx.light.preview(v) end
      b.on_change = function(_, v)
        gx.light.set{ brightness = v, on = true }
        toggle.value = true; toggle:redraw("fast")
        A.topbar:redraw("text")
      end
      local w = ui.Slider{ x = r.x + 24, y = r.y + 302, w = r.w - 48, min = 0, max = 100, step = 5,
                           value = L.warmth }
      w.on_preview = function(_, v) gx.light.preview(gx.light.get().brightness, v) end
      w.on_change = function(_, v) gx.light.set{ warmth = v, on = true } end
      return { toggle, b, w }
    end,
    on_tap = function() return true end,
  }
end

-- ---------------------------------------------------------------- dock

local Dock = ui.class(ui.View)

function Dock:draw_self()
  local y0 = A.H - A.DOCK_H
  S.fill(0, y0, A.W, A.DOCK_H, ui.WHITE)
  S.fill(0, y0, A.W, 2, ui.BLACK)
  local tw = A.W // #tabs
  for i, t in ipairs(tabs) do
    local x = (i - 1) * tw
    local active = i == current
    if active then S.rrect(x + tw // 2 - 70, y0 + 2, 140, 8, 4, ui.BLACK) end
    local ic = A.icon(t.icon, 64)
    if ic then S.image(ic, x + (tw - 64) // 2, y0 + 26, active and ui.BLACK or ui.MID) end
    local f = ui.font(26, active)
    S.text(x + (tw - f:width(t.label)) // 2, y0 + 100, t.label, f, active and ui.BLACK or ui.DARK)
  end
end

function Dock:on_tap(x)
  local i = math.min(#tabs, x // (A.W // #tabs) + 1)
  if i ~= current then A.show_tab(i)
  elseif tabs[i].module.on_reselect then tabs[i].module.on_reselect() end
end

-- ---------------------------------------------------------------- shell

local root = ui.View{ x = 0, y = 0, w = A.W, h = A.H }
A.topbar = root:add(TopBar{ x = 0, y = 0, w = A.W, h = A.TOP_H })
A.content = root:add(ui.View{ x = A.CONTENT.x, y = A.CONTENT.y, w = A.CONTENT.w, h = A.CONTENT.h, bg = ui.WHITE })
A.dock = root:add(Dock{ x = 0, y = A.H - A.DOCK_H, w = A.W, h = A.DOCK_H })

--- Replace the content area (used by the tab modules for sub-pages).
function A.set_content(view, title, kind)
  A.content:clear_children()
  A.content:add(view)
  A.title = title or tabs[current].label
  if kind == "keep" then return end
  A.topbar:draw()
  A.content:draw()
  ui.request_refresh(kind or "full")
end

function A.show_tab(i)
  current = i
  A.title = tabs[i].label
  tabs[i].module.show(A)
  A.dock:draw()
  ui.request_refresh("full")
end

-- Clock: redraw the top bar on every minute change.
local function schedule_clock()
  local t = gx.time.localtime()
  local ms = t and (60 - t.sec) * 1000 + 50 or 60000
  ui.after(ms, function()
    A.topbar:redraw("text")
    schedule_clock()
  end)
end

ui.set_root(root)
A.show_tab(1)
schedule_clock()
gx.log("Atrium started")

ui.run{
  on_battery = function() A.topbar:redraw("text") end,
  on_setting = function(ev)
    if ev.key:find("^light%.") or ev.key == "ui.show_battery_percent" or ev.key:find("^time%.") then
      A.topbar:redraw("text")
    end
    local m = tabs[current].module
    if m.on_setting then m.on_setting(ev.key) end
  end,
  on_packages = function() if apps.on_packages then apps.on_packages() end end,
  on_resume = function(ev)
    if ev.failed then ui.toast("The app stopped with an error") end
    local m = tabs[current].module
    if m.on_resume then m.on_resume(ev) end
  end,
  on_swipe = function(dir)
    local m = tabs[current].module
    if m.on_swipe then m.on_swipe(dir) end
  end,
}
