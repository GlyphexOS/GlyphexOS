--[[
System Monitor - a GlyphexOS sample app.

Shows how to read system information (gx.power, gx.system, gx.light),
update part of the screen periodically with a timer, and page through a
list with the ui toolkit.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local Top = ui.class(ui.View)
function Top:draw_self()
  S.fill(0, 0, W, 112, ui.WHITE)
  S.fill(0, 110, W, 2, ui.BLACK)
  S.text(M, 30, "System Monitor", ui.font(36, true))
end

local Stats = ui.class(ui.View)
local function card(x, y, w, h, title, value, sub)
  S.rrect_outline(x, y, w, h, 20, 3, ui.BLACK)
  S.text(x + 28, y + 22, title, ui.font(24, true), ui.DARK)
  S.text_ellipsis(x + 28, y + 60, value, ui.font(48, true), w - 56)
  if sub then S.text_ellipsis(x + 28, y + h - 52, sub, ui.font(22), w - 56, ui.DARK) end
end

function Stats:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local b = gx.power.battery() or { percent = 0, voltage_mv = 0, current_ma = 0, power_mw = 0 }
  local sys = gx.system.info()
  local cw, ch = (W - 3 * M) // 2, 220
  local y = self.y + 30
  local state = b.charging and "charging" or (b.usb and "USB power" or "on battery")
  card(M, y, cw, ch, "Battery", b.percent .. "%", string.format("%d mV, %s", b.voltage_mv, state))
  local left = b.minutes_left and b.minutes_left >= 0
    and string.format("%d h %02d min left", b.minutes_left // 60, b.minutes_left % 60) or "time left unknown"
  card(2 * M + cw, y, cw, ch, "Power", math.abs(b.power_mw or 0) .. " mW",
       string.format("%+d mA, %s", b.current_ma or 0, left))
  y = y + ch + 30
  local up = sys.uptime_ms // 1000
  card(M, y, cw, ch, "Memory free", string.format("%d MB", sys.memory_free // 1048576),
       string.format("of %d MB; this app %d KB", sys.memory_total // 1048576, sys.memory_used // 1024))
  card(2 * M + cw, y, cw, ch, "Storage free", string.format("%d MB", (sys.storage_free or 0) // 1048576),
       string.format("of %d MB", (sys.storage_total or 0) // 1048576))
  y = y + ch + 30
  card(M, y, cw, ch, "Running for", string.format("%d:%02d", up // 3600, up // 60 % 60),
       sys.name .. " " .. sys.version)
  local l = gx.light.get()
  card(2 * M + cw, y, cw, ch, "Front light", l.on and (l.brightness .. "%") or "off",
       "warmth " .. l.warmth .. "%")
  self.bottom = y + ch + 40
end

local root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
root:add(Top{ x = 0, y = 0, w = W, h = 112 })
local close = root:add(ui.Button{ x = W - M - 170, y = 20, w = 170, h = 72, label = "Close" })
close.on_tap = function() gx.exit() end
local stats = root:add(Stats{ x = 0, y = 112, w = W, h = 3 * 250 + 40 })

-- Hardware list (paged) below the cards.
local hw_y = 112 + 3 * 250 + 40
local hw = root:add(ui.Pager{ x = 0, y = hw_y, w = W, h = H - hw_y, item_h = 64, items = gx.system.hardware(),
  draw_item = function(_, it, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    local f = ui.font(24, true)
    S.text(M, y + (h - f:height()) // 2, it.state, f)
    S.text_ellipsis(M + 110, y + (h - f:height()) // 2, it.name, f, 260)
    S.text_ellipsis(M + 390, y + (h - f:height()) // 2, it.detail, ui.font(22), w - M - 390 - M, ui.DARK)
  end })

ui.every(10000, function() stats:redraw("text") end)

ui.run{
  root = root,
  on_battery = function() stats:redraw("text") end,
}
