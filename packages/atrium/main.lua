--[[
Atrium - the default GlyphexOS home manager.

Layout:  top bar (section title, clock, front light, battery)
         content (Library | Reading | Apps | Settings)
         dock (four tabs)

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
    -- settings categories may name any system icon (e.g. "folder")
    if not A.icons[k] then A.icons[k] = ui.icon(name, size) or false end
  end
  return A.icons[k] or nil
end

local library = require("library")
local apps = require("apps")
local settings = require("settingsui")
local reading = require("reading")

local SECTIONS = {
  library = { id = "library", label = tr("Library"), icon = "library", module = library },
  reading = { id = "reading", label = tr("Reading"), icon = "reading", module = reading },
  apps = { id = "apps", label = tr("Apps"), icon = "apps", module = apps },
  settings = { id = "settings", label = tr("Settings"), icon = "settings", module = settings },
}
-- 0.11: the bar as the user arranged it (Settings > Customize > Home screen
-- bar): sections and apps of their choice; Settings is always there.
local customize = require("customizeui")
local tabs, current = {}, 1
local function build_tabs()
  local keep = tabs[current] and tabs[current].id
  tabs = {}
  for _, e in ipairs(customize.dock_entries()) do
    local app = e:match("^app:(.+)$")
    if app then
      local p = gx.packages.get(app)
      if p then tabs[#tabs + 1] = { id = e, app = app, label = p.name } end
    elseif SECTIONS[e] then tabs[#tabs + 1] = SECTIONS[e] end
  end
  current = 1
  for i, t in ipairs(tabs) do if t.id == keep then current = i end end
  if tabs[current].app then for i, t in ipairs(tabs) do if not t.app then current = i break end end end
end
build_tabs()
local function tab_index(id) for i, t in ipairs(tabs) do if t.id == id then return i end end end

-- ---------------------------------------------------------------- top bar

-- Title on the left; clock, Wi-Fi (tap: on/off, hold: networks), front light
-- and battery on the right (ui.StatusCluster, shared with reading managers).
local TopBar = ui.class(ui.View)

function TopBar:init()
  ui.View.init(self)
  self.status = ui.StatusCluster{ x = A.W // 2, y = 0, w = A.W // 2 - A.M + 10, h = A.TOP_H - 4,
                                  system = true }   -- the items the user chose (Settings > Customize)
  self.status.on_wifi_long = function() if A.open_wifi then A.open_wifi() end end
  self:add(self.status)
end

function TopBar:draw_self()
  local h = A.TOP_H
  S.fill(0, 0, A.W, h, ui.WHITE)
  S.fill(0, h - 2, A.W, 2, ui.BLACK)
  local ft = ui.font(40, true)
  S.text_ellipsis(A.M, (h - ft:height()) // 2, A.title or "", ft, A.W // 2 - A.M, ui.BLACK)
end

A.battery_popover = ui.battery_popover
A.light_popover = function(anchor) ui.light_popover(anchor, function() A.topbar:redraw("text") end) end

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
    if t.app then                                    -- an app of the user's choice: its own icon
      t.img = t.img or gx.image.icon(t.app, 64) or false
      if t.img then S.image(t.img, x + (tw - t.img:width()) // 2, y0 + 26) end
    else
      local ic = A.icon(t.icon, 64)
      if ic then S.image(ic, x + (tw - 64) // 2, y0 + 26, active and ui.BLACK or ui.MID) end
    end
    local f = ui.font(#tabs > 5 and 22 or 26, active)
    S.text_ellipsis(x + 6 + math.max(0, (tw - 12 - f:width(t.label)) // 2), y0 + 100, t.label, f, tw - 12, active and ui.BLACK or ui.DARK)
  end
end

function Dock:on_tap(x)
  local i = math.min(#tabs, x // (A.W // #tabs) + 1)
  if tabs[i].app then ui.launch(tabs[i].app) return end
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

function A.current_module() return tabs[current].module end

function A.show_tab(i)
  current = i
  ui.wifi_quiet = false
  A.title = tabs[i].label
  tabs[i].module.show(A)
  A.dock:draw()
  ui.request_refresh("full")
end

-- Settings > Wi-Fi & FTP > Networks (also: long-press the Wi-Fi icon)
function A.open_wifi()
  local si = tab_index("settings")
  if current ~= si then A.show_tab(si) end
  settings.open_page("@wifi", tr("Networks"))
end

ui.set_root(root)
A.show_tab(current)           -- the first section of the bar (an app may come first)
ui.every_minute(function() A.topbar:redraw("text") end)
-- After a GlyphexOS update: what is new (once); then notices that wait for
-- the user (a release to avoid, back up first, ...).
ui.after(700, function()
  if not ui.check_whats_new(function() ui.after(300, ui.show_notices) end) then ui.show_notices() end
end)
ui.on_wifi_needs_network = function() A.open_wifi() end
gx.log("Atrium started")

ui.run{
  on_battery = function() A.topbar:redraw("text") end,
  on_setting = function(ev)
    if ev.key == "system.notice" then
      if not A.paused and ui.screen_depth() == 0 then ui.show_notices() end
      return
    end
    if ev.key:find("^light%.") or ev.key == "ui.show_battery_percent" or ev.key:find("^time%.") or
       ev.key == "wifi.enabled" or ev.key == "ui.topbar" or ev.key == "users.avatar" then
      A.topbar:redraw("text")
    end
    if ev.key == "home.dock" then build_tabs(); A.dock:redraw("text") end
    if (ev.key == "ui.wallpaper" or ev.key == "ui.wallpaper_fade") and apps.on_wallpaper then apps.on_wallpaper() end
    local m = tabs[current].module
    if m.on_setting then m.on_setting(ev.key) end
  end,
  on_packages = function() if apps.on_packages then apps.on_packages() end end,
  on_wifi = function(ev)
    ui.wifi_event(ev.what)
    A.topbar:redraw("text")
    local m = tabs[current].module
    if m.on_wifi then m.on_wifi(ev.what) end
  end,
  on_resume = function(ev)
    A.paused = false
    if ev.failed then ui.toast(tr("The app stopped with an error")) end
    local m = tabs[current].module
    if m.on_resume then m.on_resume(ev) end
    ui.after(500, ui.show_notices)
  end,
  -- files in ~/Books changed (FTP upload, browser download, Settings > Storage)
  on_library = function(ev)
    if library.on_library then library.on_library(ev.what, current == 1 and not A.paused) end
    if reading.on_library then reading.on_library() end
  end,
  on_pause = function() A.paused = true end,
  on_swipe = function(dir)
    local m = tabs[current].module
    if m.on_swipe then m.on_swipe(dir) end
  end,
}
