--[[
GlyphexOS UI toolkit: status items shared by home and reading managers
(loaded by ui.lua; use it through `ui`).

  ui.StatusCluster{...}   clock · bell · Wi-Fi · front light · battery · user, right-aligned;
                          tapping Wi-Fi turns it on/off, the others open panels.
                          system = true: the items and their order the user chose
                          (Settings > Customize > Top bar, setting ui.topbar)
  ui.topbar_items()       that choice, as a list of ids
  ui.draw_avatar(u, x, y, size)   a user's picture (or initial) as a disc
  ui.user_popover(r)      who is reading: picture, names, switch user, lock, picture
  ui.wifi_toggle()        quick Wi-Fi on/off with a short message
  ui.battery_popover(r)   battery panel (level, time left, learned health)
  ui.light_popover(r)     front light panel (on/off, brightness, colour)
  ui.draw_wifi(x, y, size, [gray]) / ui.wifi_icon()

Everything goes through the public API (gx.wifi, gx.power, gx.light).
]]

local ui = package.loaded.ui
local S = gx.screen

-- ---------------------------------------------------------------- Wi-Fi

local function wifi_status()
  if not gx.wifi then return { enabled = false, state = "unavailable" } end
  return gx.wifi.status() or { enabled = false, state = "unavailable" }
end
ui.wifi_status = wifi_status

local BUSY = { starting = true, scanning = true, connecting = true }

--- Icon name and gray for the current Wi-Fi state:
---   off / not available  crossed-out fan
---   starting, connecting fan in gray with a dot (busy)
---   on, no connection    fan with a small x
---   connected            black fan
function ui.wifi_icon(st)
  st = st or wifi_status()
  if not st.enabled or st.state == "off" or st.state == "unavailable" then return "wifi_off", ui.DARK end
  if st.state == "connected" then return "wifi", ui.BLACK end
  if BUSY[st.state] then return "wifi", ui.GRAY end
  return "wifi_noconn", ui.DARK
end

function ui.draw_wifi(x, y, size, st)
  st = st or wifi_status()
  local name, gray = ui.wifi_icon(st)
  local ic = ui.icon(name, size)
  if ic then S.image(ic, x, y, gray) end
  if st.enabled and BUSY[st.state] then S.circle(x + size - 6, y + 6, 6, ui.BLACK) end
  if gx.vpn and gx.vpn.status().state == "connected" then        -- a small shield: the VPN is up
    local s = size * 5 // 9
    local v = ui.icon("vpn", s)
    if v then
      S.rrect(x + size - s + 3, y + size - s + 1, s + 4, s + 4, 6, ui.WHITE)
      S.image(v, x + size - s + 5, y + size - s + 3, ui.BLACK)
    end
  end
end

--[[ ui.wifi_describe([st]) -> headline, detail, busy
     Plain-language description of the Wi-Fi state shared by every screen:
     what is happening right now (never an error-like sentence for a normal
     in-between state) and, when not connected, what happens next. ]]
local function lower_first(s) return s and (s:sub(1, 1):lower() .. s:sub(2)) or s end
function ui.wifi_describe(st)
  st = st or wifi_status()
  local s = st.state
  local retry = ""
  if st.retry_in then
    retry = st.retry_in <= 1 and tr(" Trying your saved networks again…")
      or st.retry_in < 90 and (trf(" Next try in about %s s.", st.retry_in))
      or (trf(" Next try in about %s min.", ((st.retry_in + 59) // 60)))
  end
  if s == "unavailable" then return tr("Wi-Fi is not working"), trf("%s Restart the Kobo and try again.", (st.error or tr("No Wi-Fi hardware was found."))), false end
  if s == "stopping" then return tr("Turning Wi-Fi off…"), "", true end
  if not st.enabled or s == "off" then return tr("Wi-Fi is off"), tr("Turn it on to connect. Off saves battery."), false end
  if s == "starting" then return tr("Turning Wi-Fi on…"), tr("This takes a few seconds."), true end
  if s == "connecting" then
    return trf("Connecting to %s…", (st.ssid or tr("the network"))),
           st.step and st.step ~= "Starting" and (st.step .. "…") or tr("This takes a few seconds."), true
  end
  if s == "connected" then
    local d = trf("Signal %s %%", (st.signal or 0))
    if st.ip then d = trf("%s · address %s", d, st.ip) end
    return trf("Connected to %s", (st.ssid or "Wi-Fi")), d, false
  end
  if s == "scanning" then
    return tr("Looking for networks…"), #gx.wifi.saved() > 0 and tr("Your saved networks are connected automatically.") or
           tr("Choose one below when the list appears."), true
  end
  if s == "failed" then
    return trf("Could not connect to %s", (st.ssid or tr("the network"))), (st.error or tr("Something went wrong.")) ..
           (st.error and not st.error:find("[%.%)]$") and "." or "") .. retry, false
  end
  -- on, not connected
  if st.scanning then return tr("Looking for networks…"), "", true end
  if st.error then return tr("Not connected"), st.error .. "." .. retry, false end
  if #gx.wifi.saved() == 0 then return tr("Not connected"), tr("Choose a network below."), false end
  return tr("Not connected"), trf("None of your saved networks is in range.%s", retry), false
end

--- Call from a package's on_wifi handler: short messages when the state
--- changes (could not start, connected, connection lost). Failed attempts
--- are only announced when the user started them (automatic retries are
--- shown on the Networks page, not as a toast every 30 s).
local last_state
local switching_off = false  -- the user switched Wi-Fi off; announce "off" once it is
ui.wifi_quiet = false        -- set by a page that shows the state itself
function ui.wifi_event(what)
  if what ~= "state" then return end
  local st = wifi_status()
  if st.state == last_state then return end
  local prev = last_state
  last_state = st.state
  if prev == nil then return end          -- the first event only tells us where we are
  -- Switching off: the "Disconnecting…" / "Turning Wi-Fi off…" message
  -- shown by the switch is enough; a second "Wi-Fi is off" message only
  -- covered the first one.
  if not st.enabled or st.state == "stopping" then
    if st.state == "off" then switching_off = false end
    return
  end
  switching_off = false
  if ui.wifi_quiet or st.background then return end      -- background: on only for an update check
  if st.state == "unavailable" and prev then ui.toast(trf("Wi-Fi could not start: %s", (st.error or tr("unknown error"))), 4000)
  elseif st.state == "connected" and prev ~= "connected" then ui.toast(trf("Connected to %s", (st.ssid or "Wi-Fi")), 2000)
  elseif st.state == "failed" and st.user_connect then
    ui.toast(trf("Could not connect to %s: %s", (st.ssid or "Wi-Fi"), lower_first(st.error or tr("unknown error"))), 4000)
  elseif st.state == "disconnected" and prev == "connected" then
    ui.toast(#gx.wifi.saved() > 0 and tr("Wi-Fi connection lost. Reconnecting…") or tr("Wi-Fi connection lost"), 2500)
  end
end

--- Set by a home manager: called when Wi-Fi is switched on and no network is
--- saved yet (Atrium opens the network list).
ui.on_wifi_needs_network = nil

local function wifi_message(st)
  if st.state == "stopping" then return tr("Wi-Fi: turning off…") end
  if not st.enabled then return tr("Wi-Fi off") end
  if st.state == "connected" then return trf("Wi-Fi: %s", (st.ssid or "connected")) end
  if st.state == "starting" then return tr("Wi-Fi: turning on…") end
  if st.state == "scanning" then return tr("Wi-Fi: looking for networks…") end
  if st.state == "connecting" then return trf("Wi-Fi: connecting to %s", (st.ssid or "…")) end
  if st.state == "failed" then return tr("Wi-Fi: not connected") end
  return tr("Wi-Fi on, not connected")
end
ui.wifi_message = wifi_message

function ui.wifi_toggle()
  if not gx.wifi then ui.toast(tr("Wi-Fi is not available")); return end
  local st = wifi_status()
  if st.state == "unavailable" then ui.toast(st.error or tr("No Wi-Fi hardware found")); return end
  local on = not st.enabled or st.background       -- on just for an update check: the tap means "on"
  local was = st.state
  local ok, err = gx.wifi.set_enabled(on)
  if not ok then ui.toast(err or tr("Wi-Fi could not be switched")); return end
  if on then
    last_state = "off"            -- the next real state (connected, ...) is news
    switching_off = false
    if #gx.wifi.saved() == 0 then
      if ui.on_wifi_needs_network then ui.on_wifi_needs_network()
      else ui.toast(tr("Wi-Fi is on. Choose a network in Settings > Wi-Fi & FTP"), 3000) end
      return
    end
    ui.toast(tr("Turning Wi-Fi on…"), 1500)
  else
    last_state = "stopping"
    local now = wifi_status().state
    if now == "off" or was == "off" then
      switching_off = false
      ui.toast(tr("Wi-Fi is off"), 1500)
    else
      switching_off = true
      ui.toast(was == "connected" and (trf("Disconnecting from %s…", (st.ssid or "Wi-Fi"))) or tr("Turning Wi-Fi off…"), 1500)
    end
  end
end

-- ---------------------------------------------------------------- battery

local function hm(min)
  if not min or min < 0 then return nil end
  if min >= 48 * 60 then return trn("%s day", "%s days", (min + 720) // 1440) end
  if min < 60 then return trf("%d min", min) end
  return trf("%d h %02d min", min // 60, min % 60)
end
ui.hours_minutes = hm

-- A time left is an estimate: no more exact than it can be.
local function about(min)
  if not min or min < 0 then return nil end
  if min >= 48 * 60 then return trn("%s day", "%s days", (min + 720) // 1440) end
  if min >= 180 then return trn("%s hour", "%s hours", (min + 30) // 60) end
  if min >= 60 then return trf("%d h %02d min", min // 60, min % 60 // 10 * 10) end
  return trf("%d min", math.max(5, (min + 2) // 5 * 5))
end

--- Text for the battery state, in one sentence.
function ui.battery_text(bat, stats)
  if not bat then return tr("The battery cannot be read.") end
  if bat.charging then
    local m = stats and stats.charge_minutes
    local goal = bat.charge_limit or 100
    if m and m > 0 then return trf("Charging. It reaches %d %% in about %s.", goal, about(m)) end
    return tr("Charging.")
  end
  if bat.note and bat.note ~= "" then return bat.note end
  if bat.full then return tr("Full. You can unplug the charger.") end
  if bat.plugged or bat.usb then return tr("Plugged in, not charging.") end
  local m = stats and stats.ready and stats.minutes_left or bat.minutes_left
  if m and m >= 0 then return trf("Enough for about %s of reading.", about(m)) end
  return tr("Not plugged in.")
end

--[[ The battery panel: a wide battery with its level (and the level charging
stops at), one sentence about what is going on, then what is known about the
battery in plain words. ]]
function ui.battery_popover(anchor)
  local bat = gx.power.battery() or { percent = 0 }
  local stats = gx.power.battery_stats and gx.power.battery_stats() or {}
  local rows = {}
  local function row(label, value) rows[#rows + 1] = { label, value } end
  local plugged = bat.plugged or bat.usb
  if stats.standby_days and not plugged then row(tr("If it only sleeps"), trf("about %s", trn("%s day", "%s days", stats.standby_days))) end
  if stats.drain_pct_per_hour and not plugged then row(tr("Reading uses"), trf("%.1f %% an hour", stats.drain_pct_per_hour)) end
  if stats.health then
    local h = math.min(100, stats.health)
    row(tr("Battery condition"), h >= 85 and tr("good") or h >= 70 and tr("a little worn") or tr("worn"))
    if h < 85 then row(tr("It still holds"), trf("%d %% of what it did when new", h)) end
  else
    row(tr("Battery condition"), tr("known after a few charges"))
  end
  local limit = bat.charge_limit or 100
  local W = math.min(ui.W - 40, 760)
  local P = 40
  local ft, fr, fb = ui.font(30), ui.font(28), ui.font(28, true)
  local text = ui.battery_text(bat, stats)
  local lines = math.min(3, ft:lines(text, W - 2 * P, 3))
  local BATT_H = 120
  local y_text = P + BATT_H + 28
  local y_rows = y_text + lines * (ft:height() + 4) + 24
  local ROW = 64
  local y_limit = y_rows + #rows * ROW + 20
  local h = y_limit + 44 + 84 + P
  local ov
  ov = ui.popover{
    anchor = anchor, w = W, h = h,
    draw = function(r)
      -- the battery, as wide as the panel, with its level in it
      local bx, by, bw = r.x + P, r.y + P, r.w - 2 * P - 18
      S.rrect_outline(bx, by, bw, BATT_H, 22, 5, ui.BLACK)
      S.rrect(bx + bw + 2, by + 36, 16, BATT_H - 72, 6, ui.BLACK)
      local inner = bw - 28
      local pct = math.max(0, math.min(100, bat.percent or 0))
      local fill = math.max(16, inner * pct // 100)
      S.rrect(bx + 14, by + 14, fill, BATT_H - 28, 12, ui.BLACK)
      if limit < 100 then                                          -- where charging stops
        local lx = bx + 14 + inner * limit // 100
        S.fill(lx - 1, by + 14, 3, BATT_H - 28, pct >= limit and ui.WHITE or ui.BLACK)
      end
      local fp = ui.font(64, true)
      local t = trf("%d %%", pct)
      local tw = fp:width(t)
      local ic = bat.charging and "bolt" or bat.done and "check" or nil
      local on_fill = fill >= tw + 120
      local tx = on_fill and bx + 40 or bx + 14 + fill + 24
      S.text(tx, by + (BATT_H - fp:height()) // 2, t, fp, on_fill and ui.WHITE or ui.BLACK)
      if ic then
        local img = ui.icon(ic, 72)
        local ix = bx + bw - 14 - 92
        local dark = fill >= ix + 72 - bx - 14
        if img then S.image(img, ix, by + (BATT_H - 72) // 2, dark and ui.WHITE or ui.BLACK) end
      end
      S.text_wrap(r.x + P, r.y + y_text, text, ft, r.w - 2 * P, 3, 4, ui.BLACK)
      for i, rw in ipairs(rows) do
        local y = r.y + y_rows + (i - 1) * ROW
        S.fill(r.x + P, y, r.w - 2 * P, 1, ui.LIGHT)
        local vw = fb:width(rw[2])
        S.text_ellipsis(r.x + P, y + (ROW - fr:height()) // 2, rw[1], fr, r.w - 2 * P - vw - 20, ui.DARK)
        S.text(r.x + r.w - P - vw, y + (ROW - fb:height()) // 2, rw[2], fb)
      end
      S.fill(r.x + P, r.y + y_limit - 18, r.w - 2 * P, 1, ui.LIGHT)
      S.text(r.x + P, r.y + y_limit, tr("Charge up to"), fr, ui.DARK)
    end,
    views = function(r)
      local out = {}
      local bw = (r.w - 2 * P - 20) // 2
      for i, o in ipairs({ { 80, tr("80 %, lasts longer") }, { 100, tr("100 %") } }) do
        local b = ui.Button{ x = r.x + P + (i - 1) * (bw + 20), y = r.y + y_limit + 44, w = bw, h = 84, label = o[2],
                             font = fb, style = limit == o[1] and "filled" or "outline", feedback = false }
        function b:on_tap()
          if limit == o[1] then return end
          gx.settings.set("battery.charge_limit", tostring(o[1]))
          ui.close_overlay(ov)
          ui.after(300, function() ui.battery_popover(anchor) end)      -- the charger has answered by then
        end
        out[i] = b
      end
      return out
    end,
    on_tap = function() return true end,
  }
  return ov
end

-- ---------------------------------------------------------------- front light

function ui.light_popover(anchor, on_change)
  local L = gx.light.get()
  ui.popover{
    anchor = anchor, w = 700, h = 450,
    draw = function(r)
      local fb = ui.font(30, true)
      S.text(r.x + 36, r.y + 40, tr("Front light"), fb)
      S.text(r.x + 36, r.y + 130, tr("Brightness"), fb)
      S.text(r.x + 36, r.y + 270, tr("Color temperature"), fb)
      local fs = ui.font(22, false)
      S.text(r.x + 36, r.y + 386, tr("Cool"), fs, ui.DARK)
      S.text(r.x + r.w - 36 - fs:width(tr("Warm")), r.y + 386, tr("Warm"), fs, ui.DARK)
    end,
    views = function(r)
      local toggle = ui.Toggle{ x = r.x + r.w - 36 - 96, y = r.y + 32, value = L.on }
      toggle.on_change = function(_, v) gx.light.set{ on = v }; if on_change then on_change() end end
      local b = ui.Slider{ x = r.x + 24, y = r.y + 176, w = r.w - 48, min = 1, max = 100, value = L.brightness }
      b.on_preview = function(_, v) gx.light.preview(v) end
      b.on_change = function(_, v)
        gx.light.set{ brightness = v, on = true }
        toggle.value = true; toggle:redraw("fast")
        if on_change then on_change() end
      end
      local w = ui.Slider{ x = r.x + 24, y = r.y + 302, w = r.w - 48, min = 0, max = 100, step = 5, value = L.warmth }
      w.on_preview = function(_, v) gx.light.preview(gx.light.get().brightness, v) end
      w.on_change = function(_, v) gx.light.set{ warmth = v, on = true }; if on_change then on_change() end end
      return { toggle, b, w }
    end,
    on_tap = function() return true end,
  }
end

-- ---------------------------------------------------------------- users (0.11)

ui.TOPBAR_ITEMS = { "clock", "date", "bell", "wifi", "light", "battery", "user" }
ui.TOPBAR_NAMES = { date = tr("Date"), clock = tr("Clock"), bell = tr("Notifications"), wifi = "Wi-Fi", light = tr("Front light"),
                    battery = tr("Battery"), user = tr("User") }
ui.TOPBAR_DEFAULT = "clock,bell,wifi,light,battery,user"

--- The top bar's items, left to right, as the user arranged them.
function ui.topbar_items()
  local v = gx.settings.get("ui.topbar")
  if type(v) ~= "string" or v == "" then v = ui.TOPBAR_DEFAULT end
  local t, seen = {}, {}
  for id in v:gmatch("[%w_]+") do
    if ui.TOPBAR_NAMES[id] and not seen[id] then t[#t + 1] = id; seen[id] = true end
  end
  return t
end

local avatar_cache = {}          -- "path@size" -> image | false
function ui.forget_avatars() avatar_cache = {} end

local function current_user()
  local ok, u = pcall(function() return gx.users and gx.users.current() end)
  if ok and type(u) == "table" then return u end
  return { name = gx.paths and gx.paths.user or "reader", display = gx.paths and gx.paths.user or tr("Reader") }
end
ui.current_user = current_user

--- A user's picture as a disc (size x size at x, y); the initial when there is none.
function ui.draw_avatar(u, x, y, size, ring)
  u = u or current_user()
  local img
  if u.avatar then
    local k = u.avatar .. "@" .. size
    img = avatar_cache[k]
    if img == nil then
      local src = gx.image.load(u.avatar)
      img = src and src:fit(size, size) or false
      avatar_cache[k] = img
    end
  end
  if img and S.image_round then
    S.image_round(img, x, y, size, ring or 2)
  else
    local r = size // 2
    S.circle(x + r, y + r, r, ui.BLACK)
    local f = ui.font(size >= 80 and 48 or size >= 48 and 28 or 22, true)
    local t = ((u.display ~= "" and u.display or u.name or "?"):match("[%w]") or "?"):upper()
    S.text(x + (size - f:width(t)) // 2, y + (size - f:height()) // 2, t, f, ui.WHITE)
  end
end

--- Who is reading: picture, display name, user name; switch user, lock, picture.
function ui.user_popover(anchor)
  local u = current_user()
  local users = (gx.users and gx.users.list and gx.users.list()) or {}
  local locked = u.lock and u.lock ~= "none"
  local w, h = 600, 0
  local acts = {}
  if #users > 1 then acts[#acts + 1] = { tr("Switch user"), function() gx.users.choose() end } end
  if locked and gx.users.lock_now then acts[#acts + 1] = { tr("Lock now"), function() gx.users.lock_now() end } end
  acts[#acts + 1] = { u.avatar and tr("Change picture") or tr("Add a picture"), function()
    ui.pick_image{ title = tr("Your picture"), on_pick = function(path)
      local ok, err = gx.users.set_avatar(u.name, path)
      ui.forget_avatars()
      ui.toast(ok and tr("Picture changed") or tostring(err), 2500)
    end }
  end }
  if u.avatar then acts[#acts + 1] = { tr("Remove picture"), function()
    gx.users.set_avatar(u.name, nil); ui.forget_avatars(); ui.toast(tr("Picture removed"), 2000) end } end
  local head = 200
  h = head + #acts * 100 + 24
  local rects = {}
  local ov
  ov = ui.popover{ anchor = anchor, w = w, h = h, draw = function(r)
    ui.draw_avatar(u, r.x + 30, r.y + 36, 128, 4)
    local fb, f = ui.font(34, true), ui.font(24)
    S.text_ellipsis(r.x + 186, r.y + 56, u.display ~= "" and u.display or u.name, fb, r.w - 210)
    local sub = "@" .. (u.name or "?") .. (locked and ("  ·  " .. (u.lock == "pin" and "PIN" or "password")) or "") ..
                (u.encrypted and tr("  ·  encrypted") or "")
    S.text_ellipsis(r.x + 186, r.y + 64 + fb:height(), sub, f, r.w - 210, ui.DARK)
    S.fill(r.x + 24, r.y + head - 12, r.w - 48, 2, ui.BLACK)
    for i, a in ipairs(acts) do
      local y = r.y + head + (i - 1) * 100
      rects[i] = { y = y, fn = a[2] }
      S.text(r.x + 40, y + (100 - ui.font(30, true):height()) // 2, a[1], ui.font(30, true))
      if i < #acts then S.fill(r.x + 30, y + 99, r.w - 60, 1, ui.LIGHT) end
    end
  end, on_tap = function(x, y)
    for _, rr in ipairs(rects) do
      if y >= rr.y and y < rr.y + 100 then ui.close_overlay(ov); rr.fn() return true end
    end
    return true
  end }
  return ov
end

--[[ ui.pick_image{ title, on_pick = fn(path) }: pictures in the user's folders
     (Pictures, Downloads, Sketches, the home, Books), a page of thumbnails at a
     time. Used for a user's picture and the wallpaper/sleep screens. ]]
local IMG_EXT = { png = true, jpg = true, jpeg = true, bmp = true, gif = true, pgm = true, webp = true }
function ui.pick_image(o)
  local home = gx.paths and gx.paths.home or "/home/reader"
  local found, seen = {}, {}
  local function scan(dir, depth)
    if depth > 3 or #found >= 400 then return end
    local list = gx.fs.list(dir) or {}
    table.sort(list, function(a, b) return a.name:lower() < b.name:lower() end)
    for _, e in ipairs(list) do
      if e.name:sub(1, 1) ~= "." then
        local p = dir .. "/" .. e.name
        if e.dir then scan(p, depth + 1)
        elseif IMG_EXT[(e.name:match("%.([%w]+)$") or ""):lower()] and not seen[p] then
          seen[p] = true; found[#found + 1] = { path = p, name = e.name }
        end
      end
    end
  end
  for _, d in ipairs({ tr("Pictures"), tr("Downloads"), tr("Sketches"), tr("Screenshots") }) do scan(home .. "/" .. d, 1) end
  scan(home, 3)
  local W, H = ui.W, ui.H
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = o.title or tr("Choose a picture"), subtitle = trf("%s pictures", #found), back = function() ui.pop_screen() end })
  if #found == 0 then
    local Empty = ui.class(ui.View)
    function Empty:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(60, self.y + 160, tr("No pictures yet. Copy pictures (PNG or JPEG) into the Pictures folder over USB, FTP or KDE Connect, then come back here."), ui.font(30), W - 120, 6, 4, ui.DARK)
    end
    scr:add(Empty{ x = 0, y = 112, w = W, h = H - 112 })
    ui.push_screen(scr)
    return
  end
  local thumbs = {}
  local cell = W // 3
  local grid = scr:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, cols = 3, item_h = cell + 50, items = found,
    draw_item = function(p, it, x, y, w, h)
      local t = thumbs[it.path]
      if t == nil then
        local img = gx.image.load(it.path)
        t = img and img:fit(w - 24, w - 24) or false
        thumbs[it.path] = t
      end
      if t then S.image(t, x + (w - t:width()) // 2, y + 12 + (w - 24 - t:height()) // 2)
      else S.rrect_outline(x + 12, y + 12, w - 24, w - 24, 12, 2, ui.GRAY) end
      S.text_ellipsis(x + 12, y + w - 4, it.name, ui.font(20), w - 24, ui.DARK)
    end })
  grid.press_item = function(p, it, x, y, w, h) S.rrect_outline(x + 4, y + 4, w - 8, h - 8, 14, 4, ui.BLACK) end
  grid.on_item = function(p, it) ui.pop_screen(); if o.on_pick then o.on_pick(it.path) end end
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- StatusCluster

--[[ StatusCluster{ x, y, w, h, items = {"clock","wifi","light","battery"}, font_size=28,
                    show_percent=nil (setting ui.show_battery_percent), on_wifi=fn }
     Right-aligned inside its rectangle. Redraw it on battery / setting / wifi
     events and every minute (ui.every_minute). ]]
local StatusCluster = ui.class(ui.View)
ui.StatusCluster = StatusCluster

function StatusCluster:init()
  ui.View.init(self)
  if self.system then self.items = ui.topbar_items() end
  self.items = self.items or { "clock", "wifi", "light", "battery" }
  self.font_size = self.font_size or 28
  self.rects = {}
end

-- the width of one item (to fit them all: the gaps shrink when there are many)
function StatusCluster:item_w(it, icon)
  if it == "battery" then
    local w = math.floor(icon * 1.33)
    local sp = self.show_percent
    if sp == nil then sp = gx.settings.get("ui.show_battery_percent") ~= false end
    if sp then w = w + 10 + ui.font(self.font_size, true):width("100%") end
    return w
  elseif it == "clock" then return ui.font(self.font_size, false):width(gx.time.clock())
  elseif it == "date" then return ui.font(self.font_size, false):width(require("dates").text(gx.time.localtime(), "short"))
  elseif it == "user" then return icon + 4 end
  return icon
end

function StatusCluster:draw_self()
  local h = self.h
  if self.system then self.items = ui.topbar_items() end
  S.fill(self.x, self.y, self.w, self.h, self.bg or ui.WHITE)
  local x = self.x + self.w
  local cy = self.y + h // 2
  self.rects = {}
  local icon = math.min(48, h - 24)
  local need = 0
  for _, it in ipairs(self.items) do need = need + self:item_w(it, icon) end
  local gap = #self.items > 1 and math.max(14, math.min(34, (self.w - 10 - need) // (#self.items - 1))) or 34
  for i = #self.items, 1, -1 do
    local it = self.items[i]
    local x1 = x
    if it == "user" then
      x = x - icon - 4
      ui.draw_avatar(nil, x, cy - (icon + 4) // 2, icon + 4, 2)
    elseif it == "battery" then
      local bat = gx.power.battery()
      local pct = bat and bat.percent or 0
      local bw, bh = math.floor(icon * 1.33), icon * 2 // 3
      x = x - bw
      ui.draw_battery(x, cy - bh // 2, bw, bh, pct, bat and bat.charging, bat and bat.done)
      local sp = self.show_percent
      if sp == nil then sp = gx.settings.get("ui.show_battery_percent") ~= false end
      if sp and bat then
        local fp = ui.font(self.font_size, true)
        local t = pct .. "%"
        x = x - 10 - fp:width(t)
        S.text(x, cy - fp:height() // 2, t, fp)
      end
    elseif it == "light" then
      x = x - icon
      local lit = gx.light.get()
      local ic = ui.icon("sun", icon)
      if ic then S.image(ic, x, cy - icon // 2, lit.on and ui.BLACK or ui.GRAY) end
    elseif it == "wifi" then
      x = x - icon
      ui.draw_wifi(x, cy - icon // 2, icon)
    elseif it == "bell" then
      ui.register_bell(self)
      local n = gx.notify and gx.notify.unread() or 0
      local on = gx.notify and gx.notify.enabled()
      x = x - icon
      local ic = ui.icon("bell", icon)
      if ic then S.image(ic, x, cy - icon // 2, (n > 0 and ui.BLACK) or (on and ui.DARK) or ui.LIGHT) end
      if n > 0 then
        local t = n > 99 and "99+" or tostring(n)
        local fb = ui.font(20, true)
        local bw = math.max(30, fb:width(t) + 14)
        local bx, by = x + icon - bw // 2, cy - icon // 2 - 10
        S.rrect(bx - 2, by - 2, bw + 4, 34, 17, ui.WHITE)
        S.rrect(bx, by, bw, 30, 15, ui.BLACK)
        S.text(bx + (bw - fb:width(t)) // 2, by + (30 - fb:height()) // 2, t, fb, ui.WHITE)
      end
    elseif it == "clock" then
      local fc = ui.font(self.font_size, false)
      local c = gx.time.clock()
      x = x - fc:width(c)
      S.text(x, cy - fc:height() // 2, c, fc, ui.DARK)
    elseif it == "date" then
      local fc = ui.font(self.font_size, false)
      local c = require("dates").text(gx.time.localtime(), "short")
      x = x - fc:width(c)
      S.text(x, cy - fc:height() // 2, c, fc, ui.DARK)
    end
    self.rects[#self.rects + 1] = { id = it, x = x - gap // 2, w = x1 - x + gap }
    x = x - gap
  end
  self.left = x
end

function StatusCluster:on_tap(x)
  for _, r in ipairs(self.rects) do
    if x >= r.x and x < r.x + r.w then
      local a = { x = r.x, y = self.y + (self.anchor_dy or 0), w = r.w, h = self.h }
      if r.id == "wifi" then
        if self.on_wifi then self.on_wifi() else ui.wifi_toggle() end
        self:redraw("text")
      elseif r.id == "light" then ui.light_popover(a, function() self:redraw("text") end)
      elseif r.id == "battery" then ui.battery_popover(a)
      elseif r.id == "user" then ui.user_popover(a)
      elseif r.id == "bell" then
        ui.notifications_panel(a)
        self:redraw("text")
      elseif r.id == "clock" or r.id == "date" then
        if self.on_clock then self.on_clock() else ui.calendar_popover(a) end
      end
      return
    end
  end
end

-- Wi-Fi state changes: long-press the Wi-Fi icon opens the network list (if the
-- owner set on_wifi_long).
function StatusCluster:on_long_press(x)
  for _, r in ipairs(self.rects) do
    if r.id == "wifi" and x >= r.x and x < r.x + r.w and self.on_wifi_long then self.on_wifi_long() return end
  end
end

--- ui.every_minute(fn): call fn at every change of minute (clocks).
function ui.every_minute(fn)
  local function arm()
    local t = gx.time.localtime()
    local ms = t and (60 - t.sec) * 1000 + 50 or 60000
    ui.after(ms, function() fn(); arm() end)
  end
  arm()
end
