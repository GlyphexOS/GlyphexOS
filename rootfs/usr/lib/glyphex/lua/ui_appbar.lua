--[[
GlyphexOS UI toolkit: the system top bar above apps (loaded by ui.lua).

Apps get the home manager's top bar - clock, notifications, Wi-Fi, front
light, battery - with a Back button on the left that closes the app (like
Lectern's). The bar is drawn outside the app's screen area: the app draws
below it with y = 0 at its own top (gx.screen.set_viewport), so existing
layouts keep working and simply get ui.H = screen height - ui.BAR_H.

  ui.BAR_H              104 when the bar is shown, else 0
  ui.topbar             the bar (a view in screen coordinates) or nil
  ui.on_exit = fn()     called when Back is tapped; return false to stay
                        (e.g. ask about unsaved work, or keep running in
                        the background). Default: on_quit, then gx.exit()
  ui.exit_app()         what Back does
  ui.set_topbar_title(s) text next to Back (default: the app's name)
  ui.set_fullscreen(on) the app takes the whole screen (a page of a book):
                        the bar is hidden, y = 0 is the screen's top and
                        ui.H the full height. A screen pushed with
                        `fullscreen = true` (ui.push_screen) switches it on
                        while it is on top and off again when it is popped.

An app chooses with 'topbar = no' in manifest.ini (it then draws on the
whole screen and must offer its own way out).
]]

local ui = package.loaded.ui
local S = gx.screen

ui.on_exit = nil
ui.fullscreen = false
function ui.set_fullscreen(on) end            -- apps without the bar: always the whole screen

--- Close the app: the app may veto (ui.on_exit), then it saves (on_quit).
function ui.exit_app()
  if ui.on_exit and ui.on_exit() == false then return end
  local h = ui.handlers
  if h and h.on_quit then pcall(h.on_quit, { type = "quit", reason = "back" }) end
  gx.exit()
end

if ui.BAR_H <= 0 then return end

local BAR_H = ui.BAR_H
local W = ui.SCREEN_W
local M = 40

--- Run fn drawing on the whole screen (outside the app's area).
local function unclipped(fn, ...)
  S.set_viewport(0, true)
  local ok, err = pcall(fn, ...)
  S.set_viewport(ui.fullscreen and 0 or BAR_H, true)
  if not ok then error(err, 0) end
end
ui.draw_unclipped = unclipped

local Bar = ui.class(ui.View)

function Bar:init()
  ui.View.init(self)
  self.title = gx.package.name or ""
  self.back_w = math.min(W // 2 - 40, 420)
  self.status = ui.StatusCluster{ x = W // 2, y = 0, w = W // 2 - M + 10, h = BAR_H - 4,
                                  system = true,                 -- the items the user chose
                                  anchor_dy = -BAR_H }
  self.status.parent = self
  -- the cluster redraws itself (Wi-Fi tap, bell): always outside the app's area
  local st = self.status
  st.draw = function(v) if not ui.fullscreen then unclipped(ui.View.draw, v) end end
  self.children = { st }
end

function Bar:draw_back(pressed)
  local bw = self.back_w
  S.fill(0, 0, bw, BAR_H - 2, ui.WHITE)
  if pressed then S.rrect(12, 14, bw - 12, BAR_H - 30, 18, ui.BLACK) end
  local fg = pressed and ui.WHITE or ui.BLACK
  local ic = ui.icon("back", 44)
  if ic then S.image(ic, 24, (BAR_H - 2 - 44) // 2, fg) end
  local f = ui.font(34, true)
  S.text_ellipsis(24 + 44 + 12, (BAR_H - 2 - f:height()) // 2, self.title, f, bw - 24 - 44 - 12 - 16, fg)
end

function Bar:draw_self()
  S.fill(0, 0, W, BAR_H, ui.WHITE)
  S.fill(0, BAR_H - 2, W, 2, ui.BLACK)
  self:draw_back(false)
end

function Bar:draw() if not ui.fullscreen then unclipped(ui.View.draw, self) end end

function Bar:redraw(kind)
  self:draw()
  ui.request_refresh(kind or "text")
end

local bar = Bar{ x = 0, y = 0, w = W, h = BAR_H }
ui.topbar = bar

function ui.set_topbar_title(t)
  bar.title = t or gx.package.name or ""
  if ui.fullscreen then return end
  unclipped(Bar.draw_back, bar, false)
  ui.request_refresh("text")
end

function ui.set_fullscreen(on)
  on = on and true or false
  if on == ui.fullscreen then return end
  ui.fullscreen = on
  S.set_viewport(on and 0 or BAR_H)                -- drawing and touches
  ui.H = on and ui.SCREEN_H or (ui.SCREEN_H - BAR_H)
  ui.banner_y = on and 12 or ui.banner_y
  if not on then bar:draw(); ui.request_refresh("text") end
end

-- Popovers the bar opens (light, battery, notifications) are app overlays:
-- they appear just below the bar, in the app's coordinates.

local function bar_tap(x, y)
  local ov = ui.top_overlay()
  if ov and not ov.modal then ui.close_overlay(ov) end   -- like a tap outside the panel
  if ov and ov.modal then return end
  if x < bar.back_w then
    unclipped(Bar.draw_back, bar, true)
    S.refresh_sync("fast")
    ui.exit_app()
    unclipped(Bar.draw_back, bar, false)          -- the app chose to stay
    ui.request_refresh("text")
  elseif x >= bar.status.x then
    bar.status:on_tap(x, y)
  end
end

local minute_armed = false

--- Called by ui.run before the first event.
function ui.topbar_start()
  if ui.fullscreen then return end
  bar:draw()
  ui.request_refresh("text")
  if not minute_armed then
    minute_armed = true
    ui.every_minute(function() bar.status:redraw("text") end)
  end
end

--- Called for every event by ui.run: true if the bar took it.
function ui.topbar_event(ev, handlers)
  local t = ev.type
  if ui.fullscreen then
    if t == "wifi" and not handlers.on_wifi then ui.wifi_event(ev.what) end
    return false
  end
  if t == "tap" or t == "long_press" then
    if ev.y < 0 then
      if t == "tap" then bar_tap(ev.x, ev.y + BAR_H) end
      return true
    end
  elseif t == "down" or t == "move" or t == "up" then
    if ev.y < 0 and not ui.app.drag then return true end   -- drags that start in the bar
  elseif t == "swipe" then
    if (ev.y0 or 0) < 0 then return true end
  elseif t == "battery" or t == "setting" or t == "wifi" then
    if t == "setting" and ev.key == "users.avatar" and ui.forget_avatars then ui.forget_avatars() end
    bar.status:redraw("text")
    -- Wi-Fi messages ("connected", "connection lost") like on the home screen,
    -- unless the app shows the Wi-Fi state itself
    if t == "wifi" and not handlers.on_wifi then ui.wifi_event(ev.what) end
  elseif t == "notify" or t == "resume" then
    ui.after(0, function() bar:draw(); ui.request_refresh("text") end)
  end
  return false
end

-- draw it at once: the app's first full refresh shows it
bar:draw()
