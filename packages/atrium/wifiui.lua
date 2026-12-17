--[[
Atrium: Settings > Wi-Fi & FTP > Networks (the "@wifi" settings page).

Layout (0.4.8, reworked so the page always says what is going on):

  Wi-Fi                         [switch]
  ┌ status card ──────────────────────┐   what is happening right now:
  │ Connected to Home Network         │   turning on / looking / connecting
  │ Signal 80 % · address 192.…       │   (with the current step) / connected /
  └───────────────────────────────────┘   could not connect (why, next try)
  YOUR NETWORKS        saved networks, in range or not
  OTHER NETWORKS       everything else in range
  [ Scan again ]  [ Hidden network… ]

Connecting does not block: gx.wifi.join() starts the attempt and the page
follows it through "wifi" events (status.step tells the step). Uses only
gx.wifi and the shared wording of ui.wifi_describe().
]]

local ui = require("ui")
local S = gx.screen

local W = {}
local scanned_at = -60000
local pending                    -- { ssid =, nw = } attempt the user started from this page

local UNSUPPORTED = { WEP = true, WPA = true, WPA3 = true }

local function bars(x, y, signal, gray)
  local n = signal >= 75 and 4 or signal >= 50 and 3 or signal >= 25 and 2 or 1
  for i = 1, 4 do
    local h = 10 + i * 9
    S.fill(x + (i - 1) * 13, y + 46 - h, 9, h, i <= n and (gray or ui.BLACK) or ui.LIGHT)
  end
end

local function start_join(ssid, pw, nw, M)
  pending = { ssid = ssid, nw = nw }
  ui.toast(trf("Connecting to %s…", ssid), 1200)
  S.refresh("text")                      -- show it now: preparing the key takes a moment
  local ok, err = gx.wifi.join(ssid, pw, true)
  if not ok then
    pending = nil
    ui.dialog{ title = tr("Could not connect"), text = err or tr("The connection could not be started."),
               buttons = { { label = tr("Close") } } }
  end
  M.rerender("text")
end

local function connect(nw, M)
  if UNSUPPORTED[nw.security] then
    ui.dialog{ title = nw.ssid, text = trf("%s networks are not supported yet. GlyphexOS connects to WPA2 networks (the most common kind) and open networks. Many routers can be set to “WPA2/WPA3 mixed” mode.", nw.security),
      buttons = { { label = tr("Close") } } }
    return
  end
  if nw.secure and not nw.saved then
    W.ask_password(nw, function(pw) start_join(nw.ssid, pw, nw, M) end)
  else
    start_join(nw.ssid, nil, nw, M)
  end
end

function W.ask_password(nw, cb)
  ui.ask_text{ title = nw.ssid, mask = true, placeholder = tr("Password"), done_label = tr("Connect"), max_len = 63,
    hint = trf("Enter the password of “%s”. It is saved on this Kobo, so you only type it once.", nw.ssid),
    validate = function(t)
      if #t < 8 then return tr("Wi-Fi passwords have at least 8 characters") end
    end,
    on_done = cb }
end

local function forget(ssid, M)
  ui.dialog{ title = trf("Forget “%s”?", ssid),
    text = tr("The saved password is deleted and this Kobo stops connecting to it by itself."),
    buttons = { { label = tr("Cancel") }, { label = tr("Forget"), on_tap = function()
      gx.wifi.forget(ssid); ui.toast(trf("“%s” forgotten", ssid)); M.rerender("text") end } } }
end

local function details(nw, M)
  local st = gx.wifi.status()
  local lines = {}
  if nw.connected then
    lines[#lines + 1] = trf("Address: %s", (st.ip or "–"))
    lines[#lines + 1] = trf("Router: %s", (st.gateway or "–"))
  end
  if nw.signal then
    lines[#lines + 1] = trf("Signal: %d %% (%d dBm), channel %d", nw.signal or 0, nw.rssi or 0, nw.channel or 0)
  else
    lines[#lines + 1] = tr("Not in range right now.")
  end
  if nw.security then lines[#lines + 1] = trf("Security: %s", (nw.secure and nw.security or tr("none (open network)"))) end
  if nw.saved then lines[#lines + 1] = tr("Saved: connects automatically when in range.") end
  local buttons = { { label = tr("Close") } }
  if nw.saved then
    table.insert(buttons, 1, { label = tr("Forget"), on_tap = function() forget(nw.ssid, M) end })
  end
  if nw.connected then
    table.insert(buttons, 1, { label = tr("Disconnect"), on_tap = function() gx.wifi.disconnect(); M.rerender("text") end })
  elseif nw.signal then
    table.insert(buttons, 1, { label = tr("Connect"), on_tap = function() connect(nw, M) end })
  end
  ui.dialog{ title = nw.ssid, text = table.concat(lines, "\n"), buttons = buttons }
end

-- Called by settingsui on every "wifi" event while this page is shown.
function W.on_wifi(what, M)
  if what == "scan" then scanned_at = gx.uptime() end
  if not pending then return end
  local st = gx.wifi.status()
  if st.ssid ~= pending.ssid then return end
  if st.state == "connected" then
    pending = nil
  elseif st.state == "failed" then
    local p = pending
    pending = nil
    local wrong_pw = (st.error or ""):find("password")
    local buttons = { { label = tr("Close") } }
    if p.nw and p.nw.secure then
      buttons[#buttons + 1] = { label = wrong_pw and tr("Enter password again") or tr("Try again"), on_tap = function()
        if wrong_pw or not p.nw.saved then W.ask_password(p.nw, function(pw) start_join(p.ssid, pw, p.nw, M) end)
        else start_join(p.ssid, nil, p.nw, M) end
      end }
    else
      buttons[#buttons + 1] = { label = tr("Try again"), on_tap = function() start_join(p.ssid, nil, p.nw, M) end }
    end
    ui.dialog{ title = trf("Could not connect to %s", p.ssid), text = st.error or tr("The connection failed."), buttons = buttons }
  end
end

-- ---------------------------------------------------------------- rows

local function status_card(st, w, m)
  local head, detail, busy = ui.wifi_describe(st)
  local fh, fd = ui.font(32, true), ui.font(24)
  local tw = w - 2 * m - 48 - 96
  local dl = detail ~= "" and math.min(3, fd:lines(detail, tw, 3)) or 0
  local h = 28 + fh:height() + (dl > 0 and (8 + dl * (fd:height() + 2)) or 0) + 28 + 24
  return { h = h, build = function(parent, y)
    local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function row:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local cy, ch = y + 12, h - 24
      S.rrect(m, cy, w - 2 * m, ch, 18, st.state == "connected" and ui.LIGHT or 0xEE)
      if st.state == "failed" or st.state == "unavailable" then S.rrect_outline(m, cy, w - 2 * m, ch, 18, 3, ui.BLACK) end
      ui.draw_wifi(m + 28, cy + (ch - 64) // 2, 64, st)
      local tx = m + 28 + 64 + 28
      S.text_ellipsis(tx, cy + 26, head, fh, tw)
      if dl > 0 then S.text_wrap(tx, cy + 26 + fh:height() + 8, detail, fd, tw, 3, 2, ui.DARK) end
      if busy then                                             -- three dots: "working on it"
        for i = 0, 2 do S.circle(w - m - 70 + i * 22, cy + 26 + fh:height() // 2, 6, i == 0 and ui.BLACK or ui.GRAY) end
      end
    end
  end }
end

local function info_row(M, w, label, value)
  local h, b = M.row_for({ type = "info", label = label, value = value }, w)
  return { h = h, build = b }
end

local function network_row(nw, st, w, m, M)
  local h = 120
  return { h = h, build = function(parent, y)
    local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function row:draw_self(pressed)
      S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
      local here = st.ssid == nw.ssid
      if nw.signal then bars(m, y + 34, nw.signal, nw.connected and ui.BLACK or ui.DARK)
      else ui.draw_icon("wifi_off", m, y + 32, 52, 52, 44, ui.GRAY, false) end
      local x = m + 80
      local f, fs = ui.font(30, nw.connected or (here and st.state == "connecting")), ui.font(22)
      S.text_ellipsis(x, y + 22, nw.ssid, f, w - x - m - 70)
      local sub, dark = nil, false
      if nw.connected then sub = trf("Connected%s", (st.ip and (" · " .. st.ip) or "")); dark = true
      elseif here and st.state == "connecting" then
        sub = trf("Connecting…%s", (st.step and st.step ~= "Starting" and (" " .. st.step:lower() .. "…") or "")); dark = true
      elseif here and st.state == "failed" then sub = trf("Could not connect: %s", (st.error or tr("unknown error"))); dark = true
      elseif not nw.signal then sub = tr("Saved · not in range")
      elseif nw.saved then sub = tr("Saved · connects automatically · tap to connect now")
      elseif UNSUPPORTED[nw.security] then sub = trf("%s · not supported yet", nw.security)
      else sub = nw.secure and tr("Needs a password") or tr("Open network (not encrypted)") end
      S.text_ellipsis(x, y + 22 + f:height() + 6, sub, fs, w - x - m - 70, dark and ui.BLACK or ui.DARK)
      if nw.secure then ui.draw_icon("lock", w - m - 40, y + (h - 40) // 2, 40, 40, 32, ui.DARK, false) end
      S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
    end
    function row:on_tap()
      self:draw_self(true); S.refresh_sync("fast")
      if nw.connected or not nw.signal then details(nw, M)
      elseif st.state == "connecting" and st.ssid == nw.ssid then ui.toast(trf("Already connecting to %s", nw.ssid))
      else connect(nw, M) end
    end
    function row:on_long_press() details(nw, M) end
  end }
end

function W.page(M, A)
  local rows = {}
  local w = A.CONTENT.w
  local m = A.M
  local st = gx.wifi.status()
  ui.wifi_quiet = true                       -- this page shows the state itself
  rows[#rows + 1] = (function()
    local h, b = M.row_for(gx.settings.describe("wifi.enabled"), w)
    return { h = h, build = b }
  end)()
  rows[#rows + 1] = status_card(st, w, m)
  if st.state == "unavailable" or not st.enabled or st.state == "off" then
    local saved = gx.wifi.saved()
    if st.state ~= "unavailable" and #saved > 0 then
      rows[#rows + 1] = M.section_row(tr("Your networks"))
      for _, ssid in ipairs(saved) do rows[#rows + 1] = network_row({ ssid = ssid, saved = true }, st, w, m, M) end
    end
    return rows, M.HEADER_H, tr("Networks")
  end
  -- look around when the page opens (at most every 20 s; a scan running now counts)
  if st.scanning or st.state == "scanning" then scanned_at = gx.uptime() end
  if not st.scanning and st.state ~= "starting" and st.state ~= "connecting" and gx.uptime() - scanned_at > 20000 then
    scanned_at = gx.uptime()
    gx.wifi.scan()
    st = gx.wifi.status()
  end
  local looking = st.scanning or st.state == "scanning" or st.state == "starting"

  local nets = gx.wifi.networks()
  local saved_set = {}
  for _, ssid in ipairs(gx.wifi.saved()) do saved_set[ssid] = true end
  local yours, others, seen = {}, {}, {}
  for _, nw in ipairs(nets) do
    seen[nw.ssid] = true
    if nw.saved or nw.connected then yours[#yours + 1] = nw else others[#others + 1] = nw end
  end
  table.sort(yours, function(a, b)
    if a.connected ~= b.connected then return a.connected end
    return (a.signal or 0) > (b.signal or 0)
  end)
  for ssid in pairs(saved_set) do
    if not seen[ssid] then yours[#yours + 1] = { ssid = ssid, saved = true, secure = true } end
  end
  -- the network being connected to may not be in the list yet (hidden)
  if (st.state == "connecting" or st.state == "failed") and st.ssid and not seen[st.ssid] and not saved_set[st.ssid] then
    table.insert(yours, 1, { ssid = st.ssid, secure = true })
  end

  if #yours > 0 then
    rows[#rows + 1] = M.section_row(tr("Your networks"))
    for _, nw in ipairs(yours) do rows[#rows + 1] = network_row(nw, st, w, m, M) end
  end
  rows[#rows + 1] = M.section_row(#yours > 0 and tr("Other networks") or tr("Networks in range"))
  if #others == 0 then
    if looking then
      rows[#rows + 1] = info_row(M, w, tr("Looking for networks…"), tr("The list fills in after a few seconds."))
    else
      rows[#rows + 1] = info_row(M, w, #yours > 0 and tr("No other networks found") or tr("No networks found"),
        tr("Move closer to your router, then tap “Scan again”. Networks on 5 GHz only are not visible to this Kobo."))
    end
  end
  for _, nw in ipairs(others) do rows[#rows + 1] = network_row(nw, st, w, m, M) end

  -- actions
  rows[#rows + 1] = { h = 132, build = function(parent, y)
    local bw = (w - 2 * m - 24) // 2
    local again = parent:add(ui.Button{ x = m, y = y + 24, w = bw, h = 88,
                                        label = looking and tr("Scanning…") or tr("Scan again"), disabled = looking })
    again.on_tap = function()
      if looking then return end
      scanned_at = gx.uptime()
      gx.wifi.scan()
      M.rerender("text")
    end
    local other = parent:add(ui.Button{ x = m + bw + 24, y = y + 24, w = bw, h = 88, label = tr("Hidden network…") })
    other.on_tap = function()
      ui.ask_text{ title = tr("Network name"), placeholder = tr("Name (SSID)"), done_label = tr("Next"), max_len = 32,
        allow_empty = false, hint = tr("The exact name of a network that does not show up in the list."),
        on_done = function(ssid)
          local nw = { ssid = ssid, secure = true, security = "WPA2" }
          ui.dialog{ title = ssid, text = tr("Does this network have a password?"),
            buttons = { { label = tr("No (open)"), on_tap = function() start_join(ssid, nil, { ssid = ssid }, M) end },
                        { label = tr("Yes"), on_tap = function()
                            W.ask_password(nw, function(pw) start_join(ssid, pw, nw, M) end) end } } }
        end }
    end
  end }
  return rows, M.HEADER_H, tr("Networks")
end

return W
