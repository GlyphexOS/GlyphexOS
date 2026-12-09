--[[
System Monitor - a GlyphexOS app.

Live view of the device: battery and power draw, CPU load, memory, storage,
Wi-Fi, front light and how long the system has been running, plus the busiest
tasks and the hardware bring-up results. Values update every 2 seconds
(only the cards whose text changed are redrawn, so the screen stays calm).

Also an example of: gx.system.load(), gx.power.battery_stats(), gx.wifi,
timers (ui.every) and partial redraws.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 32
local TOP = 112
local CW, CH = (W - 3 * M) // 2, 196
local tab = "tasks"

local function card_values()
  local b = gx.power.battery() or { percent = 0, voltage_mv = 0, current_ma = 0, power_mw = 0 }
  local st = gx.power.battery_stats and gx.power.battery_stats() or {}
  local sys = gx.system.info()
  local load = gx.system.load and gx.system.load() or { cpu = 0, irq_per_s = 0, tasks = {} }
  local wifi = ui.wifi_status()
  local l = gx.light.get()
  local state = b.full and "full" or b.charging and "charging" or (b.usb and "USB power" or "on battery")
  local left = (st.ready and st.minutes_left) or (b.minutes_left and b.minutes_left >= 0 and b.minutes_left)
  local up = (sys.uptime_ms or gx.uptime()) // 1000
  local cards = {
    { "Battery", b.percent .. "%", string.format("%d mV · %s%s", b.voltage_mv, state,
        st.health and string.format(" · health %d%%", st.health) or "") },
    { "Power draw", math.abs(b.power_mw or 0) .. " mW", string.format("%+d mA · %s", b.current_ma or 0,
        left and (ui.hours_minutes(left) .. " left") or "time left: learning") },
    { "CPU", string.format("%.1f%%", load.cpu or 0), string.format("%d interrupts/s", load.irq_per_s or 0) },
    { "Memory free", string.format("%d MB", sys.memory_free // 1048576),
        string.format("of %d MB · this app %d KB", sys.memory_total // 1048576, (sys.memory_used or 0) // 1024) },
    { "Storage free", string.format("%.1f GB", (sys.storage_free or 0) / 1073741824),
        string.format("of %.1f GB", (sys.storage_total or 0) / 1073741824) },
    { "Running for", ui.duration_text(up, true), sys.name .. " " .. sys.version },
    { "Wi-Fi", wifi.enabled and (wifi.state == "connected" and (wifi.signal .. "%") or wifi.state) or "off",
        wifi.state == "connected" and ((wifi.ssid or "") .. " · " .. (wifi.ip or "")) or
        (wifi.ftp and "FTP on" or (wifi.error or "")) },
    { "Front light", l.on and (l.brightness .. "%") or "off", "colour " .. l.warmth .. "% warm" },
  }
  return cards, load
end

local Top = ui.class(ui.View)
function Top:draw_self()
  S.fill(0, 0, W, TOP, ui.WHITE)
  S.fill(0, TOP - 2, W, 2, ui.BLACK)
  S.text(M, (TOP - ui.font(38, true):height()) // 2, "System Monitor", ui.font(38, true))
end

local Card = ui.class(ui.View)
function Card:draw_self()
  local c = self.values
  if not c then return end
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.rrect_outline(self.x, self.y, self.w, self.h, 20, 3, ui.BLACK)
  S.text(self.x + 26, self.y + 18, c[1], ui.font(24, true), ui.DARK)
  S.text_ellipsis(self.x + 26, self.y + 54, c[2], ui.font(48, true), self.w - 52)
  S.text_ellipsis(self.x + 26, self.y + self.h - 46, c[3] or "", ui.font(22), self.w - 52, ui.DARK)
end

local root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
root:add(Top{ x = 0, y = 0, w = W, h = TOP })
local close = root:add(ui.Button{ x = W - 24 - 170, y = 20, w = 170, h = TOP - 40, label = "Back",
                                  icon = ui.icon("back", 30), style = "filled" })
close.on_tap = function() gx.exit() end

local cards = {}
for i = 1, 8 do
  local col, row = (i - 1) % 2, (i - 1) // 2
  cards[i] = root:add(Card{ x = M + col * (CW + M), y = TOP + 24 + row * (CH + 20), w = CW, h = CH })
end
local list_y = TOP + 24 + 4 * (CH + 20) + 4

-- tabs: busiest tasks / hardware
local Tabs = ui.class(ui.View)
function Tabs:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local names = { { "tasks", "Busiest tasks" }, { "hw", "Hardware" } }
  local tw = W // 2
  for i, t in ipairs(names) do
    local on = t[1] == tab
    local f = ui.font(28, on)
    S.text((i - 1) * tw + (tw - f:width(t[2])) // 2, self.y + (self.h - f:height()) // 2, t[2], f, on and ui.BLACK or ui.DARK)
    if on then S.fill((i - 1) * tw + 60, self.y + self.h - 8, tw - 120, 6, ui.BLACK) end
  end
end
local list
function Tabs:on_tap(x)
  local t = x < W // 2 and "tasks" or "hw"
  if t ~= tab then tab = t; list.page = 1; list:set_items(tab == "hw" and gx.system.hardware() or {}); ui.redraw_all("text") end
end
root:add(Tabs{ x = 0, y = list_y, w = W, h = 72 })

list = root:add(ui.Pager{ x = 0, y = list_y + 76, w = W, h = H - list_y - 76, item_h = 56, items = {},
  draw_item = function(_, it, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    local f = ui.font(24, true)
    if tab == "tasks" then
      S.text_ellipsis(M, y + (h - f:height()) // 2, it.name, f, 320)
      local bw = math.floor((w - M - 560) * math.min(100, it.cpu) / 100)
      S.rrect_outline(M + 340, y + 14, w - M - 560, h - 28, 8, 2, ui.DARK)
      if bw > 0 then S.rrect(M + 340, y + 14, bw, h - 28, 8, ui.BLACK) end
      local t = string.format("%.1f%%", it.cpu)
      S.text(w - M - f:width(t), y + (h - f:height()) // 2, t, f)
    else
      S.text(M, y + (h - f:height()) // 2, it.state, f)
      S.text_ellipsis(M + 100, y + (h - f:height()) // 2, it.name, f, 280)
      S.text_ellipsis(M + 400, y + (h - f:height()) // 2, it.detail, ui.font(22), w - M - 400 - M, ui.DARK)
    end
  end })

local function update(kind)
  local values, load = card_values()
  local changed = false
  for i, c in ipairs(cards) do
    local v = values[i]
    if not c.values or c.values[2] ~= v[2] or c.values[3] ~= v[3] then
      c.values = v
      c:draw()
      changed = true
    end
  end
  if tab == "tasks" then
    local tasks = {}
    for _, t in ipairs(load.tasks or {}) do tasks[#tasks + 1] = t end
    table.sort(tasks, function(a, b) return a.cpu > b.cpu end)
    while #tasks > 8 do table.remove(tasks) end
    list:set_items(tasks)
    list:draw()
    changed = true
  end
  if changed then ui.request_refresh(kind or "text") end
end

update()
ui.every(2000, function() if ui.top_overlay() == nil then update() end end)

ui.run{
  root = root,
  on_battery = function() update() end,
  on_wifi = function(ev) ui.wifi_event(ev.what); update() end,
  on_resume = function() update("full") end,
}
