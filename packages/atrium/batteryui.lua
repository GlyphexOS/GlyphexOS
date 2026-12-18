--[[
Atrium: Settings > Battery > Battery usage ("@battery_usage") and
Settings > Battery > Running now ("@running").

Battery usage (gx.power.usage, kernel/core/energy.c): since the last charge,
  ┌──────────────────────────────────────────────┐
  │ 412 mWh used · about 11 % of the battery     │
  │ 6 h 20 min in use · 41 h asleep · since …    │
  │ ▁▁▁▁▁▁▁▁▁▃▅▇▆▅▃▁▁▁▁▁▁▁▁▁   last 24 hours      │
  └──────────────────────────────────────────────┘
  BY PART OF THE READER    screen, front light, Wi-Fi, processor, sleep, …
  BY APP AND SERVICE       each with its share, and what it was spent on
A tap on an app that runs offers to stop it.

Running now (gx.system.processes): the apps that are open or work in the
background (stop them), which apps start by themselves, and the system
services that cost battery, each with its switch.
]]

local ui = require("ui")
local S = gx.screen
local cz = require("customizeui")

local P = {}

local PARTS = {
  { "screen", tr("Screen"), tr("Every page turn and drawing on the screen") },
  { "light", tr("Front light"), tr("The light, by how bright and how long") },
  { "wifi", tr("Wi-Fi"), tr("The Wi-Fi chip while it is on") },
  { "cpu", tr("Processor"), tr("Apps and the system working") },
  { "touch", tr("Touch screen"), nil },
  { "led", tr("Status light"), nil },
  { "sleep", tr("Sleep"), tr("While the reader sleeps") },
  { "base", tr("Standby base"), tr("Memory and chips that are always on") },
}

local function pct(x, total) return total > 0 and math.floor(x * 100 / total + 0.5) or 0 end

local function energy_text(mwh)
  if mwh >= 1000 then return trf("%.1f Wh", mwh / 1000) end
  return trf("%d mWh", math.floor(mwh + 0.5))
end

-- share of the whole battery (about 1500 mAh at 3.8 V when nothing better is known)
local function battery_share(mwh)
  local st = gx.power.battery_stats and gx.power.battery_stats() or {}
  local cap = (st.capacity_mah or st.design_mah or 1500) * 3.8
  return math.floor(mwh * 100 / cap + 0.5)
end

-- a row with a name, a line below, a bar and the share on the right
local function share_row(A, o)
  local w, m = A.CONTENT.w, A.M
  local h = o.sub and 118 or 96
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self(pressed)
      S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
      local fl, fs, fr = ui.font(28, true), ui.font(22), ui.font(28, true)
      local tx = m
      if o.icon then
        S.image(o.icon, m + (56 - o.icon:width()) // 2, y + (h - o.icon:height()) // 2)
        tx = m + 76
      end
      local right = o.percent .. "%"
      local rw = math.max(fr:width("100%"), fr:width(right))
      local bar_w = 150
      local bx = w - m - rw - 20 - bar_w
      S.text(w - m - fr:width(right), y + 18, right, fr)
      S.text(w - m - fs:width(o.amount), y + 20 + fr:height() + 2, o.amount, fs, ui.DARK)
      S.rrect_outline(bx, y + 26, bar_w, 22, 8, 2, ui.DARK)
      local f = math.floor(bar_w * math.min(100, o.percent) / 100)
      if f > 0 then S.rrect(bx, y + 26, math.max(f, 6), 22, 8, ui.BLACK) end
      S.text_ellipsis(tx, y + 18, o.label, fl, bx - tx - 16)
      if o.sub then S.text_ellipsis(tx, y + 24 + fl:height(), o.sub, fs, w - m - rw - 30 - tx, ui.DARK) end
      S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
    end
    if o.on_tap then function v:on_tap() o.on_tap() end end
  end }
end

local function summary_row(A, u)
  local w, m = A.CONTENT.w, A.M
  local h = 330
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local fb, fs = ui.font(36, true), ui.font(24)
      S.text(m, y + 20, trf("%s used, about %d%% of the battery", energy_text(u.total_mwh), battery_share(u.total_mwh)), fb)
      local since
      if u.since and gx.time.valid() then
        local lt = gx.time.localtime(u.since)
        since = trf("Counted since %s", require("dates").text({ year = lt.year, month = lt.month, day = lt.day }) .. string.format(" %02d:%02d", lt.hour, lt.min))
      end
      local line = trf("%s in use · %s asleep", ui.duration_text(u.on_battery_s), ui.duration_text(u.asleep_s))
      if u.since_percent and u.since_percent >= 0 then line = line .. " · " .. trf("since it was charged to %d%%", u.since_percent) end
      S.text_ellipsis(m, y + 26 + fb:height(), line, fs, w - 2 * m, ui.DARK)
      if since then S.text_ellipsis(m, y + 30 + fb:height() + fs:height(), since, fs, w - 2 * m, ui.DARK) end
      -- the last 24 hours, one bar per hour
      local gx0, gy0, gw, gh = m, y + 140, w - 2 * m, 130
      local hours = u.hours or {}
      local max = 1
      for _, hr in ipairs(hours) do if hr.mwh > max then max = hr.mwh end end
      S.fill(gx0, gy0 + gh, gw, 2, ui.BLACK)
      local n = math.max(1, #hours)
      local bw = gw // n
      for i, hr in ipairs(hours) do
        local bh = math.floor(gh * hr.mwh / max)
        if hr.mwh > 0 and bh < 3 then bh = 3 end
        local light = (hr.parts and hr.parts.light or 0)
        local lh = hr.mwh > 0 and math.floor(bh * light / hr.mwh) or 0
        local x = gx0 + (i - 1) * bw + 2
        if bh > 0 then
          S.fill(x, gy0 + gh - bh, bw - 4, bh - lh, ui.BLACK)
          if lh > 0 then S.fill(x, gy0 + gh - lh, bw - 4, lh, ui.GRAY) end
        end
      end
      local ft = ui.font(20)
      local l1, l2 = tr("24 hours ago"), tr("now")
      S.text(gx0, gy0 + gh + 8, l1, ft, ui.DARK)
      S.text(gx0 + gw - ft:width(l2), gy0 + gh + 8, l2, ft, ui.DARK)
      local leg = tr("gray: front light")
      S.text(gx0 + (gw - ft:width(leg)) // 2, gy0 + gh + 8, leg, ft, ui.DARK)
    end
  end }
end

local function what_text(it)
  local parts = {}
  local total = math.max(0.001, it.mwh)
  if it.screen_mwh > 0.5 then parts[#parts + 1] = trf("screen %d%%", pct(it.screen_mwh, total)) end
  if it.cpu_mwh > 0.5 then parts[#parts + 1] = trf("processor %d%%", pct(it.cpu_mwh, total)) end
  if it.net_mwh > 0.5 then parts[#parts + 1] = trf("network %d%%", pct(it.net_mwh, total)) end
  local s = table.concat(parts, ", ")
  if it.front_s and it.front_s >= 60 then
    s = (s ~= "" and (s .. " · ") or "") .. trf("%s on screen", ui.duration_text(it.front_s))
  end
  if it.cpu_s and it.cpu_s > 0 then s = (s ~= "" and (s .. " · ") or "") .. trf("%s of processor time", ui.duration_text(it.cpu_s, true)) end
  return s
end

local SYS_HINT = {
  ["sys.kernel"] = tr("The system itself: drivers, the log, the power monitor"),
  ["sys.display"] = tr("Drawing on the screen when no app was in front"),
  ["sys.network"] = tr("Update checks, time, KDE Connect and other connections of the system"),
  ["sys.wifi_idle"] = tr("Wi-Fi was on but nothing was sent. Switch it off when you do not need it."),
  ["sys.light"] = tr("Lower the light or use it less to save the most"),
  ["sys.sleep"] = tr("While the reader sleeps"),
  ["sys.base"] = tr("Memory and chips that are always on while the reader is awake"),
  ["sys.touch"] = tr("The touch screen waiting for your finger"),
}

function P.usage(M, A)
  local rows = {}
  local u = gx.power.usage and gx.power.usage()
  if not u or (u.total_mwh or 0) < 0.5 then
    rows[#rows + 1] = cz.note_row(A, tr("Nothing measured yet. Battery usage is counted while the reader runs on its battery, from the moment it was last charged."))
    return rows, M.HEADER_H, tr("Battery usage")
  end
  rows[#rows + 1] = summary_row(A, u)

  rows[#rows + 1] = M.section_row(tr("By part of the reader"))
  local parts = {}
  for _, p in ipairs(PARTS) do
    local v = u.parts[p[1]] or 0
    if v >= 0.5 then parts[#parts + 1] = { p = p, v = v } end
  end
  table.sort(parts, function(a, b) return a.v > b.v end)
  for _, e in ipairs(parts) do
    rows[#rows + 1] = share_row(A, { label = e.p[2], sub = e.p[3], percent = pct(e.v, u.total_mwh), amount = energy_text(e.v) })
  end

  rows[#rows + 1] = M.section_row(tr("By app and service"))
  local running = {}
  for _, p in ipairs(gx.system.processes and gx.system.processes() or {}) do running[p.id] = p end
  for _, it in ipairs(u.who) do
    if it.mwh >= 0.5 then
      local sub = it.system and SYS_HINT[it.id] or what_text(it)
      local proc = running[it.id]
      if proc then sub = (proc.where == "background" and tr("Running in the background") or tr("Open now")) .. (sub ~= "" and (" · " .. sub) or "") end
      local icon = not it.system and gx.image.icon(it.id, 56) or nil
      rows[#rows + 1] = share_row(A, { label = it.name, sub = sub ~= "" and sub or nil, icon = icon,
        percent = pct(it.mwh, u.total_mwh), amount = energy_text(it.mwh),
        on_tap = proc and not proc.home and function()
          ui.confirm{ title = trf("Stop %s?", it.name), ok = tr("Stop"), text = tr("It closes now. Anything it was doing in the background stops until you open it again."),
            on_ok = function()
              local ok, err = gx.system.stop(it.id)
              if not ok then ui.toast(tostring(err), 3000) end
              ui.after(800, function() M.rerender("text") end)
            end }
        end or nil })
    end
  end
  rows[#rows + 1] = cz.note_row(A, tr("Estimated: the measured battery drain is shared out by how long each part was on and how much each app made the processor, the screen and Wi-Fi work. It starts again when the reader is unplugged after charging."))
  rows[#rows + 1] = cz.button_row(A, tr("Start counting again"), function()
    ui.confirm{ title = tr("Start counting again?"), ok = tr("Start again"), text = tr("Battery usage is cleared and counted from now."),
      on_ok = function() gx.power.usage_reset(); M.rerender("text") end }
  end)
  return rows, M.HEADER_H, tr("Battery usage")
end

-- ---------------------------------------------------------------- running now

local function mem_text(b) return ui.size_text(b or 0) end

local function set(k, v)
  local ok, err = gx.settings.set(k, v)
  if not ok then ui.toast(tostring(err), 3000) end
end

-- system services that cost battery, with their switch (setting, on value, label, what it does)
local SERVICES = {
  { "wifi.enabled", tr("Wi-Fi"), tr("Needed for the store, updates, sync and FTP. Off saves the most after the light.") },
  { "ftp.enabled", tr("FTP server"), tr("Lets a computer change your files over Wi-Fi. Only while Wi-Fi is on.") },
  { "system.update_auto", tr("Automatic update checks"), tr("Looks for new versions of GlyphexOS and your apps now and then.") },
  { "update.on_wake", tr("Check for updates on waking"), tr("Also looks when the reader wakes up.") },
  { "notify.enabled", tr("Notifications"), tr("Apps may show messages. Off: no app can wake the screen with one.") },
  { "clipboard.history", tr("Clipboard history"), nil },
  { "led.heartbeat", tr("Status light heartbeat"), tr("Blinks the white light every 3 s (diagnostics).") },
}

function P.running(M, A)
  local rows = {}
  local procs = gx.system.processes and gx.system.processes() or {}
  local usage = gx.power.usage and gx.power.usage() or { who = {}, total_mwh = 0 }
  local use = {}
  for _, it in ipairs(usage.who or {}) do use[it.id] = it end

  rows[#rows + 1] = M.section_row(tr("Apps running now"))
  local WHERE = { front = tr("In front"), behind = tr("Open behind it"), background = tr("In the background") }
  for _, p in ipairs(procs) do
    local bits = { WHERE[p.where] or p.where, trf("memory %s", mem_text(p.memory)), trf("running %s", ui.duration_text(p.running_s)) }
    local u = use[p.id]
    if u and usage.total_mwh > 0 then bits[#bits + 1] = trf("%d%% of the battery use", pct(u.mwh, usage.total_mwh)) end
    rows[#rows + 1] = cz.item_row(M, A, { label = p.name, sub = table.concat(bits, " · "), icon = gx.image.icon(p.id, 72),
      buttons = not p.home and p.id ~= "org.glyphex.atrium" and { { tr("Stop"), function()
        local ok, err = gx.system.stop(p.id)
        if not ok then ui.toast(tostring(err), 3000) else ui.toast(trf("%s was stopped", p.name), 2000) end
        ui.after(900, function() M.rerender("text") end)
      end } } or nil })
  end
  if #procs == 0 then rows[#rows + 1] = cz.note_row(A, tr("No app is running.")) end

  -- apps that can work in the background
  local bg = {}
  for _, p in ipairs(gx.packages.list("app")) do if p.background then bg[#bg + 1] = p end end
  table.sort(bg, function(a, b) return a.name:lower() < b.name:lower() end)
  if #bg > 0 then
    rows[#rows + 1] = M.section_row(tr("Start by themselves"))
    rows[#rows + 1] = cz.note_row(A, tr("These apps work in the background from the moment the reader starts (messages, sync, transfers). Off: only while you have them open."))
    for _, p in ipairs(bg) do
      local key = "apps.background." .. p.id
      local on = gx.settings.get(key) ~= false
      rows[#rows + 1] = cz.item_row(M, A, { label = p.name, icon = gx.image.icon(p.id, 72),
        sub = on and tr("Starts with the reader") or tr("Only when opened"), toggle = on,
        on_toggle = function()
          local ok, err = gx.system.set_background(p.id, not on)
          if not ok then ui.toast(tostring(err), 3000) end
          ui.after(600, function() M.rerender("text") end)
        end })
    end
  end

  rows[#rows + 1] = M.section_row(tr("System services"))
  for _, s in ipairs(SERVICES) do
    local d = gx.settings.describe and gx.settings.describe(s[1])
    if d then
      local on = gx.settings.get(s[1]) == true
      rows[#rows + 1] = cz.item_row(M, A, { label = s[2], sub = s[3], toggle = on, on_toggle = function()
        set(s[1], not on); ui.after(300, function() M.rerender("text") end) end })
    end
  end
  local vpn = gx.vpn and gx.vpn.status()
  if vpn and vpn.state ~= "off" then
    rows[#rows + 1] = cz.item_row(M, A, { label = tr("VPN"), sub = vpn.state == "connected" and tr("Connected") or tr("Connecting…"),
      buttons = { { tr("Disconnect"), function() gx.vpn.disconnect(); ui.after(500, function() M.rerender("text") end) end } } })
  end
  rows[#rows + 1] = cz.button_row(A, tr("Refresh"), function() M.rerender("text") end)
  return rows, M.HEADER_H, tr("Running now")
end

return P
