--[[
GlyphexOS UI toolkit: notifications (loaded by ui.lua; use it through `ui`).
The service is gx.notify (docs/sdk/notifications.md); this is how every app
that uses ui.run shows it, with nothing to do in the app:

  - a banner below the top bar for a few seconds when one arrives
    (tap it to open the list); ui.banner_y moves it (default 116),
    ui.no_banners = true suppresses it (e.g. while a slideshow runs)
  - the "bell" item of ui.StatusCluster: an icon with the unread count;
    tap it for the list
  - ui.notifications_panel(anchor): the list (newest first) with "Clear all"
    and a ✕ per notification; opening it marks the ones shown as read;
    tapping one does its action ("app:<package id> <argument>")
]]

local ui = package.loaded.ui
local S = gx.screen
local W, H = ui.W, ui.H

ui.banner_y = ui.BAR_H > 0 and 12 or 116      -- apps: just below the system top bar
ui.no_banners = false

local function ago(t)
  if not t or t == 0 then return "" end
  local d = gx.time.now() - t
  if d < 60 then return "now" end
  if d < 3600 then return trf("%s min", (d // 60)) end
  if d < 86400 then return (d // 3600) .. " h" end
  return (d // 86400) .. " d"
end
ui.time_ago = ago

--- ui.software_update(): the system's Software update screen (drawn by
--- GlyphexOS itself; check, download, install).
function ui.software_update()
  local ok, err = gx.settings.action("update.open")
  if not ok then ui.toast(err or tr("The update screen is not available"), 3000) end
end

local function run_action(n)
  local a = n and n.action
  if not a or a == "" then return end
  local id, arg = a:match("^app:(%S+)%s*(.*)$")
  if id then
    ui.launch(id, arg or "")
    return
  end
  -- the system's own screens (0.8.1): GlyphexOS updates are not an app's job
  local sys = a:match("^system:(%S+)")
  if sys == "update" then ui.software_update()
  elseif sys == "whatsnew" and ui.whats_new then ui.whats_new{ to = gx.version, only = true } end
end

-- ---------------------------------------------------------------- the list

function ui.notifications_panel(anchor)
  if not gx.notify then return end
  local list = gx.notify.list()
  local f, fb, fs = ui.font(26), ui.font(28, true), ui.font(22)
  local w = math.min(W - 40, 820)
  local head = 96
  local row = 170
  local max_rows = math.max(1, (H - (anchor and anchor.y + anchor.h or 200) - 120 - head) // row)
  local shown = math.min(#list, max_rows)
  local foot = #list > shown and 80 or 0
  local h = head + math.max(1, shown) * row + foot + (shown == 0 and 60 or 0)
  -- the ones on screen now count as read
  local ids = {}
  for i = 1, shown do if not list[i].read then ids[#ids + 1] = list[i].id end end
  local ov
  local rects = {}
  local function draw(r)
    S.rrect(r.x, r.y, r.w, r.h, 20, ui.WHITE)          -- inside the rounded frame (a square fill cut its corners)
    S.text(r.x + 30, r.y + (head - fb:height()) // 2, tr("Notifications"), ui.font(32, true))
    if #list > 0 then
      local t = tr("Clear all")
      local tw = fs:width(t) + 40
      rects.clear = { x = r.x + r.w - 30 - tw, y = r.y + 18, w = tw, h = head - 36 }
      S.rrect_outline(rects.clear.x, rects.clear.y, tw, rects.clear.h, 28, 2, ui.BLACK)
      S.text(rects.clear.x + 20, rects.clear.y + (rects.clear.h - fs:height()) // 2, t, ui.font(22, true))
    end
    S.fill(r.x + 20, r.y + head - 2, r.w - 40, 2, ui.BLACK)
    if #list == 0 then
      local t = gx.notify.enabled() and tr("Nothing here. Apps you use can send notifications.") or
                tr("Notifications are turned off (Settings > Files & apps).")
      S.text_wrap(r.x + 30, r.y + head + 20, t, f, r.w - 60, 2, 2, ui.DARK)
      return
    end
    rects.rows = {}
    for i = 1, shown do
      local n = list[i]
      local y = r.y + head + (i - 1) * row
      if not n.read then S.circle(r.x + 22, y + 34, 7, ui.BLACK) end
      local meta = (n.app_name or n.app or "") .. "  ·  " .. ago(n.time)
      S.text_ellipsis(r.x + 40, y + 16, meta, fs, r.w - 140, ui.DARK)
      S.text_ellipsis(r.x + 40, y + 20 + fs:height(), n.title ~= "" and n.title or n.body, fb, r.w - 140)
      if n.title ~= "" and n.body ~= "" then
        S.text_wrap(r.x + 40, y + 26 + fs:height() + fb:height(), n.body, f, r.w - 140, 2, 0, ui.BLACK)
      end
      local cx = r.x + r.w - 70
      ui.draw_icon("close", cx, y + 20, 56, 56, 32, ui.DARK)
      rects.rows[i] = { y = y, x_close = cx, n = n }
      if i < shown then S.fill(r.x + 30, y + row - 1, r.w - 60, 1, ui.LIGHT) end
    end
    if foot > 0 then
      local t = trf("%s more  ·  Show all", (#list - shown))
      S.text(r.x + (r.w - fs:width(t)) // 2, r.y + r.h - foot + (foot - fs:height()) // 2, t, ui.font(22, true))
      rects.more = r.y + r.h - foot
    end
  end
  local function tap(x, y)
    local r = ov
    if rects.clear and x >= rects.clear.x and y >= rects.clear.y and y < rects.clear.y + rects.clear.h then
      gx.notify.clear()
      ui.close_overlay(ov)
      ui.toast(tr("Notifications cleared"))
      return true
    end
    if rects.more and y >= rects.more then
      ui.close_overlay(ov)
      ui.notifications_screen()
      return true
    end
    for _, rr in ipairs(rects.rows or {}) do
      if y >= rr.y and y < rr.y + row then
        if x >= rr.x_close - 10 then
          gx.notify.clear(rr.n.id)
          ui.close_overlay(ov)
          ui.notifications_panel(anchor)
        else
          ui.close_overlay(ov)
          run_action(rr.n)
        end
        return true
      end
    end
    return true
  end
  local a = anchor or { x = W - 120, y = 20, w = 80, h = 80 }
  ov = ui.popover{ anchor = a, w = w, h = h, draw = draw, on_tap = function(x, y) tap(x, y); return true end }
  if #ids > 0 then gx.notify.read(ids) end
  return ov
end

function ui.notifications_screen()
  local function items()
    local t = {}
    for _, n in ipairs(gx.notify.list()) do
      t[#t + 1] = { title = n.title ~= "" and n.title or n.body, sub = (n.app_name or n.app) .. " · " .. ago(n.time) ..
        (n.title ~= "" and n.body ~= "" and ("  ·  " .. n.body) or ""), bold = not n.read, right = "✕", n = n,
        fn = function(it) ui.pop_screen(); run_action(it.n) end,
        long = function(it) gx.notify.clear(it.n.id); ui.pop_screen(); ui.notifications_screen() end }
    end
    return t
  end
  local scr = ui.list_screen{ title = tr("Notifications"), items = items(), empty = tr("No notifications."),
    actions = { { label = tr("Clear all"), fn = function() gx.notify.clear(); ui.pop_screen(); ui.toast(tr("Notifications cleared")) end } } }
  gx.notify.read()
  return scr
end

-- ---------------------------------------------------------------- the banner

local banner, banner_timer

local function close_banner()
  if banner then ui.close_overlay(banner) end
  banner = nil
  if banner_timer then ui.cancel(banner_timer) end
  banner_timer = nil
end

ui.close_banner = close_banner

function ui.notify_banner(id)
  if ui.no_banners or not gx.notify then return end
  local n = gx.notify.get(id)
  if not n then return end
  close_banner()
  local fb, f, fs = ui.font(28, true), ui.font(26), ui.font(22)
  local x, w = 24, W - 48
  local y = ui.banner_y or 116
  local h = 30 + fs:height() + 4 + fb:height() + (n.title ~= "" and n.body ~= "" and (f:height() + 6) or 0) + 26
  local ov = { x = x, y = y, w = w, h = h, kind = "banner", passive = true }
  function ov.draw()
    S.rrect(x - 3, y - 3, w + 6, h + 6, 24, ui.BLACK)
    S.rrect(x, y, w, h, 21, ui.WHITE)
    ui.draw_icon("bell", x + 22, y + 22, 52, 52, 40, ui.BLACK)
    local tx = x + 96
    S.text_ellipsis(tx, y + 18, trf("%s  ·  now", (n.app_name or n.app)), fs, w - 120, ui.DARK)
    S.text_ellipsis(tx, y + 22 + fs:height(), n.title ~= "" and n.title or n.body, fb, w - 120)
    if n.title ~= "" and n.body ~= "" then
      S.text_ellipsis(tx, y + 28 + fs:height() + fb:height(), n.body, f, w - 120)
    end
  end
  ov.notification = n
  banner = ov
  ui.open_overlay(ov)
  ui.request_refresh("fast")
  banner_timer = ui.after(4500, function() banner_timer = nil; close_banner() end)
end

-- a tap on the banner opens the list (the banner itself never blocks taps elsewhere)
function ui.banner_tap(x, y)
  if not banner then return false end
  if x >= banner.x and x < banner.x + banner.w and y >= banner.y and y < banner.y + banner.h then
    local n = banner.notification
    close_banner()
    if n and n.action and n.action ~= "" then gx.notify.read({ n.id }); run_action(n)
    else ui.notifications_panel({ x = W - 140, y = 10 - ui.BAR_H, w = 100, h = 90 }) end
    return true
  end
  return false
end

-- status clusters with a bell redraw on changes
local clusters = setmetatable({}, { __mode = "k" })
function ui.register_bell(view) clusters[view] = true end

local function in_root(v)
  local root = ui.app.root
  if not root then return false end
  local function walk(node)
    if node == v then return true end
    for _, c in ipairs(node.children or {}) do if walk(c) then return true end end
    return false
  end
  return walk(root)
end

-- A notification that arrives while a screen of the system is up (the lock
-- screen after a wake, the update screen) gets no banner then: it would be drawn late, over whatever is there, or stay
-- half-drawn (0.10 did that after waking with a PIN). The newest of them is
-- shown when the app is back (ui.on_resume_banner, from the resume event).
-- With another app in front (ui.paused) that app shows it, so nothing is held.
ui.paused = (gx.package and gx.package.arg) == "background"
local held
function ui.on_resume_banner()
  if not held then return end
  local id = held
  held = nil
  ui.after(600, function()
    local n = gx.notify.get(id)
    if n and not n.read then ui.notify_banner(id) end
  end)
end

function ui.on_notify_event(ev)
  if ev.key == "new" and ev.id and ev.id > 0 then
    if ui.paused then held = nil
    elseif S.foreground and not S.foreground() then held = ev.id
    else ui.notify_banner(ev.id) end
  end
  if ev.key == "cleared" and held and gx.notify and not gx.notify.get(held) then held = nil end
  for c in pairs(clusters) do
    if not c.hidden and in_root(c) then c:draw() ui.request_refresh("fast") end
  end
end
