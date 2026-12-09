--[[
Atrium: Settings > Wi-Fi & FTP > Networks (the "@wifi" settings page).

Lists the networks in range (best signal first), connects with a password
typed on the on-screen keyboard, remembers networks (gx.wifi saves them),
forgets them, and joins hidden networks. Uses only gx.wifi.
]]

local ui = require("ui")
local S = gx.screen

local W = {}
local scanned_at = -60000

local function bars(x, y, signal, gray)
  local n = signal >= 75 and 4 or signal >= 50 and 3 or signal >= 25 and 2 or 1
  for i = 1, 4 do
    local h = 10 + i * 9
    S.fill(x + (i - 1) * 13, y + 46 - h, 9, h, i <= n and (gray or ui.BLACK) or ui.LIGHT)
  end
end

local function connect(nw, M)
  local function try(pw)
    ui.toast("Connecting to " .. nw.ssid .. "…", 1500)
    S.refresh("text")                      -- show it now: connecting takes a few seconds
    local ok, err = gx.wifi.connect(nw.ssid, pw, true)
    if ok then
      ui.toast("Connected to " .. nw.ssid)
    else
      ui.dialog{ title = "Could not connect", text = (err or "The connection failed.") ..
                 (nw.secure and "\n\nCheck the password and try again." or ""),
                 buttons = { { label = "Close" },
                             nw.secure and { label = "Try again", on_tap = function() W.ask_password(nw, try) end } or nil } }
    end
    M.rerender("text")
  end
  if nw.secure and not nw.saved then W.ask_password(nw, try) else try(nil) end
end

function W.ask_password(nw, cb)
  ui.ask_text{ title = nw.ssid, mask = true, placeholder = "Password", done_label = "Connect", max_len = 63,
    hint = "Enter the password of “" .. nw.ssid .. "” (" .. (nw.security or "secured") ..
           "). It is saved on this Kobo so you only type it once.",
    validate = function(t)
      if #t < 8 and nw.security ~= "WEP" then return "Wi-Fi passwords have at least 8 characters" end
    end,
    on_done = cb }
end

local function details(nw, M)
  local st = gx.wifi.status()
  local lines = {}
  if nw.connected then
    lines[#lines + 1] = "IP address: " .. (st.ip or "–")
    lines[#lines + 1] = "Router: " .. (st.gateway or "–")
  end
  lines[#lines + 1] = string.format("Signal: %d%% (%d dBm), channel %d", nw.signal or 0, nw.rssi or 0, nw.channel or 0)
  lines[#lines + 1] = "Security: " .. (nw.security or "?")
  local buttons = { { label = "Close" } }
  if nw.saved then
    table.insert(buttons, 1, { label = "Forget", on_tap = function()
      gx.wifi.forget(nw.ssid); ui.toast(nw.ssid .. " forgotten"); M.rerender("text") end })
  end
  if nw.connected then
    table.insert(buttons, 1, { label = "Disconnect", on_tap = function() gx.wifi.disconnect(); M.rerender("text") end })
  elseif nw.ssid then
    buttons[#buttons] = { label = "Connect", on_tap = function() connect(nw, M) end }
    table.insert(buttons, #buttons, { label = "Close" })
  end
  ui.dialog{ title = nw.ssid, text = table.concat(lines, "\n"), buttons = buttons }
end

function W.page(M, A)
  local rows = {}
  local w = A.CONTENT.w
  local m = A.M
  local st = gx.wifi.status()
  rows[#rows + 1] = (function()
    local h, b = M.row_for(gx.settings.describe("wifi.enabled"), w)
    return { h = h, build = b }
  end)()
  if st.state == "unavailable" then
    local h, b = M.row_for({ type = "info", label = "Wi-Fi", value = st.error or "No Wi-Fi hardware was found." }, w)
    rows[#rows + 1] = { h = h, build = b }
    return rows, M.HEADER_H, "Networks"
  end
  if not st.enabled then
    local h, b = M.row_for({ type = "info", label = "Wi-Fi is off",
      value = "Turn it on to see the networks around you. You can also tap the Wi-Fi icon in the top bar." }, w)
    rows[#rows + 1] = { h = h, build = b }
    return rows, M.HEADER_H, "Networks"
  end
  if gx.uptime() - scanned_at > 20000 then
    scanned_at = gx.uptime()
    gx.wifi.scan()
  end
  local status_txt = gx.settings.get("wifi.status") or ""
  local h0, b0 = M.row_for({ type = "info", label = "Status", value = status_txt }, w)
  rows[#rows + 1] = { h = h0, build = b0 }

  rows[#rows + 1] = M.section_row("Networks in range")
  local nets = gx.wifi.networks()
  local seen = {}
  if #nets == 0 then
    local h, b = M.row_for({ type = "info", label = st.state == "scanning" and "Looking for networks…" or "No networks found",
      value = "Move closer to your router, then tap “Look again”." }, w)
    rows[#rows + 1] = { h = h, build = b }
  end
  for _, nw in ipairs(nets) do
    seen[nw.ssid] = true
    local h = 120
    rows[#rows + 1] = { h = h, build = function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self(pressed)
        S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
        bars(m, y + 34, nw.signal, nw.connected and ui.BLACK or ui.DARK)
        local x = m + 80
        local f, fs = ui.font(30, nw.connected), ui.font(22)
        S.text_ellipsis(x, y + 22, nw.ssid ~= "" and nw.ssid or "(hidden network)", f, w - x - m - 70)
        local sub
        if nw.connected then sub = "Connected" .. (st.ip and (" · " .. st.ip) or "")
        elseif st.state == "connecting" and st.ssid == nw.ssid then sub = "Connecting…"
        elseif nw.saved then sub = "Saved · tap to connect"
        else sub = nw.secure and ("Secured (" .. nw.security .. ")") or "Open network (not encrypted)" end
        S.text_ellipsis(x, y + 22 + f:height() + 6, sub, fs, w - x - m - 70, nw.connected and ui.BLACK or ui.DARK)
        if nw.secure then ui.draw_icon("lock", w - m - 40, y + (h - 40) // 2, 40, 40, 32, ui.DARK, false) end
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      function row:on_tap()
        self:draw_self(true); S.refresh_sync("fast")
        if nw.connected or (nw.saved and st.state ~= "connected") then
          if nw.connected then details(nw, M) else connect(nw, M) end
        else connect(nw, M) end
      end
      function row:on_long_press() details(nw, M) end
    end }
  end

  -- actions
  rows[#rows + 1] = { h = 132, build = function(parent, y)
    local again = parent:add(ui.Button{ x = m, y = y + 24, w = (w - 2 * m - 24) // 2, h = 88, label = "Look again" })
    again.on_tap = function() scanned_at = gx.uptime(); gx.wifi.scan(); ui.toast("Looking for networks…", 1200) end
    local other = parent:add(ui.Button{ x = m + (w - 2 * m - 24) // 2 + 24, y = y + 24, w = (w - 2 * m - 24) // 2, h = 88,
                                        label = "Hidden network…" })
    other.on_tap = function()
      ui.ask_text{ title = "Network name", placeholder = "SSID", done_label = "Next", max_len = 32, allow_empty = false,
        hint = "The exact name of a network that does not announce itself.",
        on_done = function(ssid)
          W.ask_password({ ssid = ssid, secure = true, security = "WPA2" }, function(pw)
            local ok, err = gx.wifi.connect(ssid, pw, true)
            ui.toast(ok and ("Connected to " .. ssid) or (err or "Could not connect"))
            M.rerender("text")
          end)
        end }
    end
  end }

  -- saved networks that are not in range
  local others = {}
  for _, ssid in ipairs(gx.wifi.saved()) do if not seen[ssid] then others[#others + 1] = ssid end end
  if #others > 0 then
    rows[#rows + 1] = M.section_row("Saved, not in range")
    for _, ssid in ipairs(others) do
      local h = 100
      rows[#rows + 1] = { h = h, build = function(parent, y)
        local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
        function row:draw_self()
          S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
          S.text_ellipsis(m, y + (h - ui.font(30):height()) // 2, ssid, ui.font(30), w - 2 * m - 200, ui.DARK)
          S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
        end
        local b = row:add(ui.Button{ x = w - m - 180, y = y + 14, w = 180, h = 72, label = "Forget", font = ui.font(26, true) })
        b.on_tap = function()
          ui.dialog{ title = "Forget " .. ssid .. "?", text = "The saved password is deleted.",
            buttons = { { label = "Cancel" }, { label = "Forget", on_tap = function() gx.wifi.forget(ssid); M.rerender("text") end } } }
        end
      end }
    end
  end
  return rows, M.HEADER_H, "Networks"
end

return W
