--[[
Matrix - a small Matrix client for GlyphexOS (E Ink).

  sign in        any homeserver (matrix.org by default): password, or a login
                 token for single-sign-on servers
  this device    end-to-end encryption on (libolm); verify it with another of
                 your devices (emoji) or unlock it with your recovery key /
                 security passphrase, which also restores old messages from
                 the key backup
  chats          rooms and direct messages with avatars, unread counts,
                 invitations; a conversation page by page (swipe for older),
                 pictures inline, files to ~/Downloads, replies, edits,
                 reactions, deleting; sending text, pictures and files (picked
                 with the file manager)
  notifications  new messages go to the system notifications; with "Keep
                 running in the background" on, also when the app is not open
  settings       profile name and picture, notifications, read receipts,
                 sessions (rename, sign out), security, sign out
]]

local ui = require("ui")
local mx = require("matrix")
local api = require("api")
local store = require("store")
local crypto = require("crypto")
local verify = require("verify")
local K = require("client")

local S = gx.screen
local W, H = ui.W, ui.H
local M = 30
local TOP = 112

gx.fs.mkdir("/home/reader/.local/share/org.glyphex.matrix")
K.sim = os.getenv and os.getenv("GXSIM_MATRIX") ~= nil      -- gxsim runs HTTP synchronously: no long-polling

local open_room, show_rooms, settings_screen, verification_screen, security_prompt, room_info   -- forward
local rooms_view, room_view
local current = nil       -- the open room id

local function busy(text) return ui.toast(text, 60000) end
local function done_busy(t) if t then ui.close_overlay(t) end end

-- ---------------------------------------------------------------- small drawing helpers

local function initials(name)
  local s = (name or "?"):gsub("^[#@!]", "")
  local c = s:match("[%w]") or "?"
  return c:upper()
end

local function draw_avatar(mxc, name, x, y, size, view)
  local img
  if mxc then
    img = K.thumb_now(mxc, size * 2)
    if not img and not (view and view.avatar_requested and view.avatar_requested[mxc]) then
      if view then view.avatar_requested = view.avatar_requested or {}; view.avatar_requested[mxc] = true end
      K.thumbnail(mxc, size * 2, function(i) if i and view then ui.after(20, function() view:redraw("text") end) end end)
    end
  end
  if img then
    local im = img:fit(size, size)
    S.image(im, x + (size - im:width()) // 2, y + (size - im:height()) // 2)
  else
    S.circle(x + size // 2, y + size // 2, size // 2, ui.LIGHT)
    local f = ui.font(size >= 64 and 32 or 24, true)
    local t = initials(name)
    S.text(x + (size - f:width(t)) // 2, y + (size - f:height()) // 2, t, f, ui.BLACK)
  end
end


local function time_text(ts)
  if not ts or ts == 0 then return "" end
  local now = gx.time.now()
  local s = math.floor(ts / 1000)
  local lt = gx.time.localtime()
  local off = 0
  if lt then
    local y, m = lt.year, lt.month
    if m <= 2 then y = y - 1 end
    local era = (y >= 0 and y or y - 399) // 400
    local yoe = y - era * 400
    local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + lt.day - 1
    local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    off = (era * 146097 + doe - 719468) * 86400 + lt.hour * 3600 + lt.min * 60 + lt.sec - now
    off = math.floor(off / 60 + 0.5) * 60
  end
  if now - s < 86400 and os.date("!%d", now + off) == os.date("!%d", s + off) then return os.date("!%H:%M", s + off) end
  if now - s < 6 * 86400 then return os.date("!%a %H:%M", s + off) end
  return os.date("!%d %b", s + off)
end

local REACTION_NAMES = { ["👍"] = "+1", ["❤️"] = "♥", ["😂"] = "haha", ["😮"] = "wow", ["😢"] = "sad", ["🎉"] = "yay", ["👎"] = "-1" }
local function reaction_label(k) return REACTION_NAMES[k] or k end

-- ---------------------------------------------------------------- sign in

local function login_screen()
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local server = store.session.last_server or "matrix.org"
  local user, password, token_mode = "", "", false
  scr:add(ui.Header{ title = "Matrix", subtitle = "Sign in to your account", back = function() gx.exit() end })
  local Form = ui.class(ui.View)
  local fields = {}
  function Form:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f, fl = ui.font(30), ui.font(24, true)
    local y = self.y + 30
    fields = {}
    local function field(label, value, placeholder, masked, key)
      S.text(M, y, label, fl, ui.DARK)
      y = y + fl:height() + 8
      S.rrect_outline(M, y, W - 2 * M, 96, 16, 2, ui.BLACK)
      local t = value ~= "" and (masked and string.rep("•", #value) or value) or placeholder
      S.text_ellipsis(M + 24, y + (96 - f:height()) // 2, t, f, W - 2 * M - 48, value ~= "" and ui.BLACK or ui.GRAY)
      fields[#fields + 1] = { y = y, h = 96, key = key }
      y = y + 96 + 30
    end
    field("Homeserver", server, "matrix.org", false, "server")
    if token_mode then field("Login token", password, "From another signed-in device", false, "password")
    else
      field("User name", user, "@name:matrix.org or name", false, "user")
      field("Password", password, "Password", true, "password")
    end
    self.button_y = y + 10
    S.rrect(M, self.button_y, W - 2 * M, 104, 52, ui.BLACK)
    local fb = ui.font(32, true)
    S.text((W - fb:width("Sign in")) // 2, self.button_y + (104 - fb:height()) // 2, "Sign in", fb, ui.WHITE)
    local alt = token_mode and "Sign in with a password instead" or "Sign in with a token (single sign-on servers)"
    local fa = ui.font(24)
    self.alt_y = self.button_y + 140
    S.text((W - fa:width(alt)) // 2, self.alt_y, alt, fa, ui.DARK)
    local note = "Messages are end-to-end encrypted on this device. After signing in you can verify it with your phone or " ..
                 "computer, or with your recovery key, to read older encrypted messages."
    S.text_wrap(M, self.alt_y + 80, note, ui.font(24), W - 2 * M, 5, 4, ui.DARK)
    if K.logout_reason then S.text_wrap(M, self.alt_y + 260, K.logout_reason, ui.font(24, true), W - 2 * M, 3, 4) end
  end
  local form
  local function submit()
    if server == "" or (not token_mode and (user == "" or password == "")) or (token_mode and password == "") then
      ui.toast("Fill in every field first") return
    end
    store.session.last_server = server
    local t = busy("Signing in…")
    local s = user
    if not token_mode and not s:match("^@") then s = "@" .. s .. ":" .. server:gsub("^https?://", ""):gsub("/.*$", "") end
    if not token_mode and user:match("^@") == nil and not user:match(":") then s = user end   -- the server qualifies it
    local f = token_mode and K.login_token or K.login
    f({ server = server, user = s, password = password, token = password }, function(ok, err)
      done_busy(t)
      if not ok then ui.dialog{ title = "Could not sign in", text = tostring(err), buttons = { { label = "OK" } } } return end
      password = ""
      K.logout_reason = nil
      ui.pop_screen()
      show_rooms()
      K.start()
      security_prompt()
    end)
  end
  function Form:on_tap(x, y)
    for _, fd in ipairs(fields) do
      if y >= fd.y and y < fd.y + fd.h then
        local cur = fd.key == "server" and server or fd.key == "user" and user or password
        ui.ask_text{ title = fd.key == "server" and "Homeserver" or fd.key == "user" and "User name" or (token_mode and "Login token" or "Password"),
          text = cur, mask = fd.key == "password" and not token_mode, done_label = "Done",
          on_done = function(v)
            v = v:gsub("^%s+", ""):gsub("%s+$", "")
            if fd.key == "server" then server = v elseif fd.key == "user" then user = v else password = v end
            form:redraw("text")
          end }
        return
      end
    end
    if self.button_y and y >= self.button_y and y < self.button_y + 104 then submit() return end
    if self.alt_y and y >= self.alt_y - 20 and y < self.alt_y + 60 then token_mode = not token_mode; password = ""; form:redraw("text") end
  end
  form = scr:add(Form{ x = 0, y = TOP, w = W, h = H - TOP })
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- security (after sign-in, settings)

local function after_unlock(got)
  local has_ssk, has_backup = false, false
  for _, n in ipairs(got or {}) do
    if n == "m.cross_signing.self_signing" then has_ssk = true end
    if n == "m.megolm_backup.v1" then has_backup = true end
  end
  if has_ssk then
    crypto.cross_sign_self(function(ok, err)
      ui.toast(ok and "This device is verified" or ("Could not sign this device: " .. tostring(err)), 3500)
    end)
  end
  if has_backup then
    local t = busy("Restoring keys from the backup…")
    crypto.restore_backup(function(ok, n)
      done_busy(t)
      ui.toast(ok and (n .. " room keys restored") or tostring(n), 3500)
    end)
  end
end

local function recovery_key_flow()
  ui.ask_text{ title = "Recovery key or security passphrase", placeholder = "EsTc …", done_label = "Unlock", max_len = 200,
    hint = "The recovery key you saved when you set up secure backup (48 letters and digits in groups of 4), or your security passphrase.",
    on_done = function(text)
      local function run()
        local got, err = crypto.unlock_secret_storage(text, K.account_data)
        if not got then ui.dialog{ title = "Not unlocked", text = err, buttons = { { label = "OK" } } } return end
        if #got == 0 then ui.toast("Unlocked, but nothing was stored there") return end
        ui.toast("Unlocked: " .. #got .. " secrets", 2000)
        after_unlock(got)
      end
      if not K.account_data["m.secret_storage.default_key"] and not K.ready then
        local t = busy("Waiting for your account data…")
        local tries = 0
        local id
        id = ui.every(1000, function()
          tries = tries + 1
          if K.ready or tries > 30 then ui.cancel(id); done_busy(t); run() end
        end)
      else run() end
    end }
end

function security_prompt()
  if crypto.is_verified() then return end
  ui.dialog{ title = "Verify this device", text = "To read your encrypted messages here and let others trust this device, " ..
    "verify it with another device where you are signed in, or with your recovery key.",
    buttons = { { label = "Later" }, { label = "Recovery key", on_tap = recovery_key_flow },
                { label = "Other device", on_tap = function() verification_screen(true) end } } }
end

-- the emoji screen
function verification_screen(start)
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = "Verify this device", back = function()
    if verify.state and verify.state ~= "done" and verify.state ~= "cancelled" then verify.cancel("Cancelled on the Kobo") end
    verify.on_change = nil
    ui.pop_screen()
  end })
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f, fb, fs = ui.font(30), ui.font(34, true), ui.font(24)
    local y = self.y + 40
    local st = verify.state
    local function para(t, font, gray)
      local n = S.text_wrap(M, y, t, font or f, W - 2 * M, 8, 6, gray or ui.BLACK)
      y = y + (n or 1) * ((font or f):height() + 6) + 24
    end
    self.buttons = {}
    local function button(label, filled, fn)
      local bw = (W - 2 * M - 30) // 2
      local x = M + (#self.buttons % 2) * (bw + 30)
      if filled then S.rrect(x, y, bw, 100, 50, ui.BLACK) else S.rrect_outline(x, y, bw, 100, 50, 2, ui.BLACK) end
      local fbb = ui.font(28, true)
      S.text(x + (bw - fbb:width(label)) // 2, y + (100 - fbb:height()) // 2, label, fbb, filled and ui.WHITE or ui.BLACK)
      self.buttons[#self.buttons + 1] = { x = x, y = y, w = bw, h = 100, fn = fn }
      if #self.buttons % 2 == 0 then y = y + 130 end
    end
    if st == "requested" then
      para("Open Element (or another Matrix app) on your phone or computer. A request to verify this device appears there: accept it.", fb)
      para("Waiting for your other device…", f, ui.DARK)
    elseif st == "incoming" then
      para("Your device “" .. ((crypto.devices_of(K.me)[verify.device()] or {}).name or verify.device() or "?") .. "” wants to verify this one.", fb)
      button("Not now", false, function() verify.cancel("Declined") end)
      button("Verify", true, function() verify.accept_request() end)
    elseif st == "ready" or st == "started" then
      para("Connecting to your other device…", fb)
    elseif st == "keys" then
      para("Check that your other device shows the same emoji, in the same order:", fb)
      local cw = (W - 2 * M) // 4
      for i, name in ipairs(verify.emoji or {}) do
        local col, row = (i - 1) % 4, (i - 1) // 4
        local x, yy = M + col * cw, y + row * 150
        S.rrect_outline(x + 8, yy, cw - 16, 130, 20, 2, ui.BLACK)
        local fn = ui.font(26, true)
        S.text(x + (cw - fn:width(tostring(i))) // 2, yy + 14, tostring(i), ui.font(22), ui.GRAY)
        S.text_ellipsis(x + 16 + math.max(0, (cw - 32 - fn:width(name)) // 2), yy + 60, name, fn, cw - 32)
      end
      y = y + 2 * 150 + 20
      if verify.decimal then para("Numbers: " .. table.concat(verify.decimal, "  "), f, ui.DARK) end
      button("They don't match", false, function() verify.confirm(false) end)
      button("They match", true, function() verify.confirm(true) end)
    elseif st == "confirmed" then
      para("Waiting for your other device to confirm…", fb)
    elseif st == "done" then
      para("Verified. This device can now read your encrypted messages and is trusted by your other devices.", fb)
      button("Done", true, function() verify.on_change = nil; ui.pop_screen() end)
    elseif st == "cancelled" then
      para("Verification stopped" .. (verify.reason and (": " .. verify.reason) or "."), fb)
      button("Close", false, function() verify.on_change = nil; ui.pop_screen() end)
      button("Try again", true, function() local ok, err = verify.start(); if not ok then ui.toast(err) end end)
    else
      para("Verify this device with another device where you are signed in (phone or computer). You will compare a few emoji.", fb)
      button("Cancel", false, function() ui.pop_screen() end)
      button("Start", true, function() local ok, err = verify.start(); if not ok then ui.toast(err, 3500) end end)
    end
  end
  function Body:on_tap(x, y)
    for _, b in ipairs(self.buttons or {}) do
      if x >= b.x and x < b.x + b.w and y >= b.y and y < b.y + b.h then b.fn() return end
    end
  end
  local body = scr:add(Body{ x = 0, y = TOP, w = W, h = H - TOP })
  verify.on_change = function() body:redraw("text") end
  ui.push_screen(scr)
  if start and (not verify.state or verify.state == "done" or verify.state == "cancelled") then
    crypto.query({ K.me }, function()
      local ok, err = verify.start()
      if not ok then ui.toast(err, 3500) end
      body:redraw("text")
    end)
  end
end

verify.on_done = function(device_id)
  -- trust it both ways: sign it (if we can) and ask it for the secrets we lack
  if crypto.secret("m.cross_signing.self_signing") then crypto.cross_sign_device(device_id) end
  if not crypto.secret("m.cross_signing.self_signing") or not crypto.backup_key() then crypto.request_secrets(device_id) end
  crypto.query({ K.me })
end

crypto.on_verification = function(typ, c, sender)
  verify.on_event(typ, c, sender)
  if typ == "m.key.verification.request" and verify.state == "incoming" then
    if K.in_background then
      gx.notify.send{ title = "Verification request", body = "Another of your devices wants to verify this Kobo.",
                      action = "app:org.glyphex.matrix verify" }
    else verification_screen(false) end
  end
end

crypto.on_secret = function(request_id, secret)
  local name = crypto.secret_for_request(request_id)
  if not name or not secret then return end
  crypto.store_secret(name, secret)
  if name == "m.cross_signing.self_signing" then crypto.cross_sign_self(function(ok) if ok then ui.toast("This device is verified", 3000) end end) end
  if name == "m.megolm_backup.v1" then crypto.restore_backup(function(ok, n) if ok then ui.toast(n .. " room keys restored", 3000) end end) end
end

-- ---------------------------------------------------------------- chats

local function sorted_rooms()
  local list = {}
  for _, r in pairs(K.rooms) do if r.membership == "join" or r.membership == "invite" then list[#list + 1] = r end end
  table.sort(list, function(a, b)
    if (a.membership == "invite") ~= (b.membership == "invite") then return a.membership == "invite" end
    return (a.last_ts or 0) > (b.last_ts or 0)
  end)
  return list
end

local function status_text()
  if K.sync_error then return "Offline: " .. K.sync_error end
  if not K.ready then return "Connecting…" end
  return crypto.is_verified() and nil or "This device is not verified yet"
end

-- Leaving Matrix (Back in the top bar or the Chats header): keep running in
-- the background for notifications if the setting says so, else close.
local function leave()
  if K.settings and K.settings().background ~= false and gx.system.background then
    K.in_background = true
    K.flush()
    gx.system.background()
  else
    if K.flush then K.flush() end
    gx.exit()
  end
  return false
end
ui.on_exit = leave

function show_rooms()
  rooms_view = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local header = rooms_view:add(ui.Header{ title = "Chats", subtitle = status_text(), back = leave, actions = {
    { icon = "plus", fn = function(r)
        ui.menu{ anchor = r, w = 560, items = {
          { label = "New chat with…", sub = "@name:server", fn = function()
              ui.ask_text{ title = "Start a chat with", placeholder = "@name:matrix.org", done_label = "Start", on_done = function(u)
                u = u:gsub("%s", "")
                if not u:match("^@[^:]+:.+") then ui.toast("A Matrix ID looks like @name:server") return end
                local t = busy("Creating the chat…")
                K.create_dm(u, function(ok, rid) done_busy(t); if ok then open_room(rid) else ui.toast(tostring(rid), 3500) end end)
              end }
            end },
          { label = "Join a room…", sub = "#room:server", fn = function()
              ui.ask_text{ title = "Room address", placeholder = "#room:matrix.org", done_label = "Join", on_done = function(a)
                local t = busy("Joining…")
                K.join(a:gsub("%s", ""), function(ok, rid) done_busy(t); if ok then open_room(rid) else ui.toast(tostring(rid), 3500) end end)
              end }
            end },
        } }
      end },
    { icon = "bell", badge = gx.notify and gx.notify.unread() or 0, fn = function(r) ui.notifications_panel(r) end },
    { icon = "settings", fn = function() settings_screen() end },
  } })
  rooms_view.header = header
  local pager = rooms_view:add(ui.Pager{ x = 0, y = TOP, w = W, h = H - TOP, item_h = 140, items = sorted_rooms(), footer = true,
    draw_item = function(p, r, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      draw_avatar(K.room_avatar(r), r.name, M, y + 24, 92, rooms_view)
      local tx = M + 92 + 24
      local f, fb, fs = ui.font(30), ui.font(30, true), ui.font(24)
      local unread = (r.unread or 0) > 0 or r.membership == "invite"
      local time = r.membership == "invite" and "Invitation" or time_text(r.last_ts)
      local tw = fs:width(time)
      S.text(w - M - tw, y + 30, time, fs, ui.DARK)
      S.text_ellipsis(tx, y + 26, (r.encrypted and "" or "") .. (r.name or K.room_name(r)), unread and fb or f, w - tx - M - tw - 20)
      local prev = r.membership == "invite" and ("From " .. K.display_name(r.inviter or "?")) or K.preview(r)
      local bw = 0
      if (r.unread or 0) > 0 then
        local t = r.unread > 99 and "99+" or tostring(r.unread)
        local fbb = ui.font(22, true)
        bw = math.max(44, fbb:width(t) + 22)
        S.rrect(w - M - bw, y + 76, bw, 40, 20, r.highlight and r.highlight > 0 and ui.BLACK or ui.DARK)
        S.text(w - M - bw + (bw - fbb:width(t)) // 2, y + 76 + (40 - fbb:height()) // 2, t, fbb, ui.WHITE)
      end
      if r.muted then S.text(w - M - bw - 60, y + 80, "muted", ui.font(20), ui.GRAY) end
      S.text_ellipsis(tx, y + 32 + f:height(), prev, fs, w - tx - M - bw - 20, ui.DARK)
      S.fill(tx, y + h - 1, w - tx - M, 1, ui.LIGHT)
    end })
  pager.press_item = function(p, r, x, y, w, h) S.fill(x, y, w, h, ui.LIGHT) end
  pager.on_item = function(p, r)
    if r.membership == "invite" then
      ui.dialog{ title = r.name, text = K.display_name(r.inviter or "?") .. " invited you.", buttons = {
        { label = "Decline", on_tap = function() K.leave(r.id) end },
        { label = "Join", on_tap = function()
            local t = busy("Joining…")
            K.join(r.id, function(ok, rid) done_busy(t); if ok then open_room(rid) else ui.toast(tostring(rid)) end end)
          end } } }
      return
    end
    open_room(r.id)
  end
  function pager:on_long_press(x, y)
    local per = self:per_page()
    for i = 1, per do
      local cx, cy, cw, ch = self:cell(i)
      if y >= cy and y < cy + ch then
        local r = self.items[(self.page - 1) * per + i]
        if r then room_info(r.id) end
        return
      end
    end
  end
  local Empty = ui.class(ui.View)
  function Empty:draw_self()
    if #pager.items > 0 then return end
    local t = K.ready and "No chats yet. Tap + to start one." or "Loading your chats…"
    S.text_wrap(M + 20, self.y + 300, t, ui.font(30), W - 2 * M - 40, 3, 4, ui.DARK)
  end
  rooms_view:add(Empty{ x = 0, y = TOP, w = W, h = 600 })
  rooms_view.pager = pager
  function rooms_view:refresh()
    header.subtitle = status_text()
    header.actions[2].badge = gx.notify and gx.notify.unread() or 0
    pager:set_items(sorted_rooms())
    self:redraw("text")
  end
  ui.set_root(rooms_view)
end

-- ---------------------------------------------------------------- one conversation

local function wrap_lines(text, font, width, max)
  local n = font:lines(text, width, max or 400)
  return n
end

function open_room(id)
  local r = K.rooms[id]
  if not r then ui.toast("That chat is not available") return end
  current = id
  K.visible_room = id
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  room_view = scr
  local header = scr:add(ui.Header{ title = r.name or K.room_name(r), subtitle = (r.encrypted and "Encrypted · " or "") ..
    ((r.joined or 0) > 0 and (r.joined .. " members") or ""), back = function()
      current = nil
      K.visible_room = nil
      room_view = nil
      ui.pop_screen()
      if rooms_view then rooms_view:refresh() end
    end, actions = { { icon = "info", fn = function() room_info(id) end } } })
  local COMPOSER = 120
  local f, fb, fs = ui.font(28), ui.font(26, true), ui.font(22)
  local body_w = W - 2 * M - 80
  local page_from_end = 1          -- 1 = the newest page
  local Timeline = ui.class(ui.View)
  local tl_h = H - TOP - COMPOSER

  -- layout: blocks with heights
  local function blocks()
    local out = {}
    local prev
    for _, it in ipairs(r.timeline) do
      if it.kind ~= "reaction" then
        local b = { it = it }
        if it.kind == "state" then
          b.h = fs:lines(it.body or "", body_w, 3) * (fs:height() + 2) + 24
        else
          b.head = not prev or prev.sender ~= it.sender or (it.ts - (prev.ts or 0)) > 300000 or prev.kind == "state"
          local h = b.head and (fb:height() + 14) or 4
          if it.reply_to then h = h + fs:height() + 10 end
          if it.kind == "image" then
            local info = it.content and it.content.info or {}
            local iw, ih = info.w or 400, info.h or 300
            local s = math.min(1, 420 / math.max(iw, 1), 360 / math.max(ih, 1))
            b.img_w, b.img_h = math.max(60, math.floor(iw * s)), math.max(60, math.floor(ih * s))
            h = h + b.img_h + 12
          elseif it.kind == "file" then h = h + 90
          else
            local lines = f:lines(it.kind == "emote" and ("* " .. K.display_name(it.sender, id) .. " " .. (it.body or "")) or (it.body or ""), body_w, 200)
            h = h + lines * (f:height() + 4) + 6
          end
          if it.reactions then h = h + fs:height() + 10 end
          if it.pending or it.failed or it.edited then h = h + fs:height() + 4 end
          b.h = h + 10
        end
        out[#out + 1] = b
        prev = it
      end
    end
    return out
  end

  local function pages()
    local bl = blocks()
    local ps = {}
    local cur, used = {}, 0
    for i = #bl, 1, -1 do
      local b = bl[i]
      if used + b.h > tl_h - 20 and #cur > 0 then
        ps[#ps + 1] = cur
        cur, used = {}, 0
      end
      table.insert(cur, 1, b)
      used = used + b.h
    end
    if #cur > 0 then ps[#ps + 1] = cur end
    return ps
  end

  function Timeline:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local ps = pages()
    if page_from_end > #ps then page_from_end = math.max(1, #ps) end
    local page = ps[page_from_end] or {}
    self.rects = {}
    local used = 0
    for _, b in ipairs(page) do used = used + b.h end
    local y = self.y + math.max(10, self.h - used - 10)
    if page_from_end == #ps then
      local t = r.prev_batch and "Swipe right or tap here for older messages" or "Beginning of the conversation"
      S.text((W - fs:width(t)) // 2, self.y + 14, t, fs, ui.GRAY)
      self.older_y = self.y + 14
    else self.older_y = nil end
    for _, b in ipairs(page) do
      local it = b.it
      local rect = { y = y, h = b.h, it = it }
      self.rects[#self.rects + 1] = rect
      if it.kind == "state" then
        S.text_wrap(M + 40, y + 10, it.body or "", fs, body_w, 3, 2, ui.GRAY)
      else
        local x = M + 80
        local cy = y
        if b.head then
          local m = K.member(id, it.sender) or {}
          draw_avatar(m.avatar, K.display_name(it.sender, id), M, y + 4, 60, scr)
          local name = K.display_name(it.sender, id)
          S.text(x, cy, name, fb)
          S.text(x + fb:width(name) + 16, cy + 4, time_text(it.ts), fs, ui.GRAY)
          cy = cy + fb:height() + 10
        end
        if it.reply_to then
          local orig
          for _, o in ipairs(r.timeline) do if o.id == it.reply_to then orig = o end end
          local q = orig and (K.display_name(orig.sender, id) .. ": " .. (orig.body or "")) or "a message"
          S.fill(x, cy, 4, fs:height(), ui.GRAY)
          S.text_ellipsis(x + 14, cy, "↪ " .. q, fs, body_w - 14, ui.DARK)
          cy = cy + fs:height() + 10
        end
        if it.kind == "image" then
          local src = it.content and (it.content.file or it.content.url)
          local img = src and K.thumb_now(src, 420)
          if not img and src then
            K.thumbnail(src, 420, function(i) if i and room_view == scr then ui.after(10, function() if room_view == scr then scr:redraw("text") end end) end end)
          end
          if img then
            local im = img:fit(b.img_w, b.img_h)
            S.image(im, x, cy)
          else
            S.rrect_outline(x, cy, b.img_w, b.img_h, 10, 2, ui.LIGHT)
            S.text(x + 20, cy + 20, it.pending and "Sending…" or "Loading the picture…", fs, ui.GRAY)
          end
          rect.image = true
          cy = cy + b.img_h + 12
        elseif it.kind == "file" then
          S.rrect_outline(x, cy, body_w, 80, 14, 2, ui.BLACK)
          ui.draw_icon("file", x + 10, cy + 10, 60, 60, 44, ui.BLACK)
          local size = it.content and it.content.info and it.content.info.size
          S.text_ellipsis(x + 80, cy + 10, it.body or "file", fb, body_w - 100)
          S.text(x + 80, cy + 14 + fb:height(), (size and ui.size_text(size) .. " · " or "") .. "tap to download", fs, ui.DARK)
          rect.file = true
          cy = cy + 90
        else
          local text = it.kind == "emote" and ("* " .. K.display_name(it.sender, id) .. " " .. (it.body or "")) or (it.body or "")
          local gray = (it.kind == "encrypted" or it.kind == "redacted" or it.kind == "notice") and ui.DARK or ui.BLACK
          local n = S.text_wrap(x, cy, text, it.kind == "encrypted" and ui.font(26) or f, body_w, 200, 4, gray)
          cy = cy + (n or 1) * (f:height() + 4) + 6
        end
        if it.reactions then
          local parts = {}
          for k, v in pairs(it.reactions) do parts[#parts + 1] = reaction_label(k) .. " " .. v end
          table.sort(parts)
          S.text(x, cy, table.concat(parts, "   "), fs, ui.DARK)
          cy = cy + fs:height() + 10
        end
        if it.failed then S.text(x, cy, "Not sent: " .. it.failed .. " (hold to retry)", fs, ui.BLACK)
        elseif it.pending then S.text(x, cy, "Sending…", fs, ui.GRAY)
        elseif it.edited then S.text(x, cy, "(edited)", fs, ui.GRAY) end
      end
      y = y + b.h
    end
    -- page indicator
    if #ps > 1 then
      local t = string.format("%d / %d", #ps - page_from_end + 1, #ps)
      S.text(W - M - fs:width(t), self.y + self.h - fs:height() - 4, t, fs, ui.GRAY)
    end
  end

  local function older()
    local ps = pages()
    if page_from_end < #ps then page_from_end = page_from_end + 1; scr:redraw("text") return end
    if r.prev_batch then
      ui.toast("Loading older messages…", 1500)
      K.load_older(id, function(ok, n)
        if ok and n and n > 0 then
          local np = #pages()
          if np > #ps then page_from_end = math.min(np, page_from_end + 1) end
        end
        if room_view == scr then scr:redraw("text") end
      end)
    end
  end
  local function newer() if page_from_end > 1 then page_from_end = page_from_end - 1; scr:redraw("text") end end

  local tl = scr:add(Timeline{ x = 0, y = TOP, w = W, h = tl_h })
  function tl:on_swipe(d) if d == "right" or d == "down" then older() else newer() end end

  local function item_at(y)
    for _, rc in ipairs(tl.rects or {}) do if y >= rc.y and y < rc.y + rc.h then return rc end end
  end

  function tl:on_tap(x, y)
    if self.older_y and y < self.older_y + 50 then older() return end
    local rc = item_at(y)
    if not rc then return end
    local it = rc.it
    if rc.image then
      local t = busy("Opening the picture…")
      K.download(it.content, function(path, err)
        done_busy(t)
        if not path then ui.toast("Could not open: " .. tostring(err)) return end
        local ok, e = gx.files.open(path)
        if not ok then ui.toast(tostring(e)) end
      end)
    elseif rc.file then
      local t = busy("Downloading " .. (it.body or "the file") .. "…")
      K.download(it.content, function(path, err)
        done_busy(t)
        if not path then ui.toast("Download failed: " .. tostring(err), 3000) return end
        gx.notify.send{ title = "Download complete", body = path:match("([^/]+)$") .. " is in Downloads",
                        action = "app:" .. (gx.files.manager() or "org.glyphex.files") .. " " .. path }
      end)
    end
  end

  local function compose(opts)
    opts = opts or {}
    ui.edit_text{ title = opts.edit and "Edit message" or opts.reply and ("Reply to " .. K.display_name(opts.reply.sender, id)) or (r.name or "Message"),
      text = opts.edit and opts.edit.body or "", done_label = opts.edit and "Save" or "Send", allow_empty = false,
      enter_sends = true,
      on_done = function(text)
        if text:match("^%s*$") then return end
        if opts.edit then K.edit(id, opts.edit, text)
        else
          local emote = text:match("^/me (.+)")
          K.send_text(id, emote or text, { reply_to = opts.reply and opts.reply.id, emote = emote ~= nil })
        end
        page_from_end = 1
        scr:redraw("text")
      end }
  end

  function tl:on_long_press(x, y)
    local rc = item_at(y)
    if not rc or rc.it.kind == "state" then return end
    local it = rc.it
    local items = {}
    if it.failed then
      items[#items + 1] = { label = "Send again", bold = true, fn = function()
        for i, o in ipairs(r.timeline) do if o == it then table.remove(r.timeline, i) break end end
        K.send_text(id, it.body or "")
      end }
    end
    if it.id and not it.pending then
      items[#items + 1] = { label = "Reply", fn = function() compose{ reply = it } end }
      items[#items + 1] = { label = "React…", fn = function()
        ui.menu{ title = "React", w = 520, items = {
          { label = "Thumbs up", fn = function() K.react(id, it, "👍") end },
          { label = "Heart", fn = function() K.react(id, it, "❤️") end },
          { label = "Laugh", fn = function() K.react(id, it, "😂") end },
          { label = "Surprised", fn = function() K.react(id, it, "😮") end },
          { label = "Party", fn = function() K.react(id, it, "🎉") end } } }
      end }
      if it.sender == K.me and (it.kind == "text" or it.kind == "emote") then
        items[#items + 1] = { label = "Edit", fn = function() compose{ edit = it } end }
      end
      if it.sender == K.me and it.kind ~= "redacted" then
        items[#items + 1] = { label = "Delete", fn = function()
          ui.confirm{ title = "Delete this message?", text = "It is removed for everyone in the chat.", ok = "Delete",
            on_ok = function() K.redact(id, it, function(ok, e) if not ok then ui.toast(tostring(e)) end end) end }
        end }
      end
    end
    items[#items + 1] = { label = "Details", fn = function()
      local lines = { "From: " .. (it.sender or "?"), "Sent: " .. time_text(it.ts) }
      if it.encrypted then lines[#lines + 1] = it.kind == "encrypted" and "Encrypted: not decrypted yet" or "Encrypted (end-to-end)" end
      if it.id then lines[#lines + 1] = "Event: " .. it.id end
      ui.dialog{ title = "Message", text = table.concat(lines, "\n"), buttons = { { label = "Close" } } }
    end }
    ui.menu{ anchor = { x = M, y = y - 40, w = W - 2 * M, h = 80 }, w = 560, items = items }
  end

  -- composer
  local Composer = ui.class(ui.View)
  function Composer:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.fill(0, self.y, W, 2, ui.BLACK)
    S.rrect_outline(M, self.y + 16, W - 2 * M - 110, self.h - 32, 40, 2, ui.BLACK)
    S.text(M + 30, self.y + (self.h - f:height()) // 2, r.encrypted and "Write an encrypted message…" or "Write a message…", f, ui.GRAY)
    ui.draw_icon("attach", W - M - 90, self.y + 16, 90, self.h - 32, 52, ui.BLACK)
  end
  function Composer:on_tap(x)
    if x > W - M - 110 then
      local ok, err = gx.files.pick{ title = "Send a file", multiple = false }
      if not ok then ui.toast(tostring(err)) end
      return
    end
    compose()
  end
  scr:add(Composer{ x = 0, y = H - COMPOSER, w = W, h = COMPOSER })
  scr.room_id = id
  ui.push_screen(scr)
  K.mark_read(id)
  -- encrypted rooms: know the members' devices before the first message
  if r.encrypted then K.load_members(id, function() crypto.ensure_devices(K.joined_users(r), function() end) end)
  else K.load_members(id) end
  if #r.timeline < 10 and r.prev_batch then K.load_older(id) end
end

-- ---------------------------------------------------------------- room info

function room_info(id)
  local r = K.rooms[id]
  if not r then return end
  local function build()
    local items = {}
    if r.topic and r.topic ~= "" then items[#items + 1] = { title = "Topic", sub = r.topic } end
    items[#items + 1] = { title = r.encrypted and "End-to-end encrypted" or "Not encrypted", icon = r.encrypted and "lock" or nil,
      sub = r.encrypted and "Only the people here can read the messages" or "The server can read the messages" }
    items[#items + 1] = { title = r.muted and "Notifications: off" or "Notifications: on", sub = "Tap to turn them " .. (r.muted and "on" or "off") .. " for this chat",
      fn = function() K.set_muted(id, not r.muted); ui.pop_screen(); room_info(id) end }
    local members = {}
    for uid, m in pairs(r.members) do if m.membership == "join" then members[#members + 1] = { uid = uid, m = m } end end
    table.sort(members, function(a, b) return K.display_name(a.uid, id):lower() < K.display_name(b.uid, id):lower() end)
    items[#items + 1] = { title = "Members (" .. #members .. (r.members_loaded and "" or "+") .. ")", bold = true }
    for _, x in ipairs(members) do
      items[#items + 1] = { title = K.display_name(x.uid, id), sub = x.uid, icon = "person", fn = function()
        if x.uid == K.me then return end
        ui.dialog{ title = K.display_name(x.uid, id), text = x.uid, buttons = { { label = "Close" }, { label = "Message", on_tap = function()
          for rid, rr in pairs(K.rooms) do
            if rr.dm and rr.members[x.uid] and rr.membership == "join" then ui.pop_screen(); open_room(rid) return end
          end
          local t = busy("Creating the chat…")
          K.create_dm(x.uid, function(ok, rid) done_busy(t); if ok then ui.pop_screen(); open_room(rid) else ui.toast(tostring(rid)) end end)
        end } } }
      end }
    end
    items[#items + 1] = { title = "Leave this chat", fn = function()
      ui.confirm{ title = "Leave “" .. (r.name or "") .. "”?", text = "You stop receiving its messages.", ok = "Leave", on_ok = function()
        K.leave(id, function(ok, e)
          if ok then while ui.screen_depth() > 0 do ui.pop_screen() end current = nil; K.visible_room = nil; if rooms_view then rooms_view:refresh() end
          else ui.toast(tostring(e)) end
        end)
      end }
    end }
    return items
  end
  local scr = ui.list_screen{ title = r.name or "Chat", subtitle = id, items = build(), item_h = 110 }
  K.load_members(id, function() scr:set_items(build()); scr:redraw("text") end)
end

-- ---------------------------------------------------------------- settings

function settings_screen()
  local s = K.settings()
  local function onoff(v) return v and "On" or "Off" end
  local function build()
    local verified = crypto.is_verified()
    local st = crypto.stats()
    return {
      { title = K.profile.displayname or K.me, sub = K.me .. "  ·  tap to change your name", icon = "person", bold = true, fn = function()
          ui.ask_text{ title = "Display name", text = K.profile.displayname or "", done_label = "Save", on_done = function(n)
            K.set_display_name(n, function(ok, e) ui.toast(ok and "Name changed" or tostring(e)); ui.pop_screen(); settings_screen() end)
          end }
        end },
      { title = "Profile picture", sub = "Choose a picture with the file manager", icon = "image", fn = function()
          K.picking = "avatar"
          local ok, err = gx.files.pick{ title = "Your profile picture", types = "image" }
          if not ok then ui.toast(tostring(err)) end
        end },
      { title = "Notifications", right = onoff(s.notifications ~= false), sub = "New messages in the system notifications", fn = function()
          s.notifications = s.notifications == false; store.save("session", true); ui.pop_screen(); settings_screen() end },
      { title = "Show message text in notifications", right = onoff(not s.hide_text), fn = function()
          s.hide_text = not s.hide_text; store.save("session", true); ui.pop_screen(); settings_screen() end },
      { title = "Keep running in the background", right = onoff(s.background ~= false),
        sub = "Leaving the app keeps it connected (for notifications). Off: leaving closes it.", fn = function()
          s.background = s.background == false; store.save("session", true); ui.pop_screen(); settings_screen() end },
      { title = "Send read receipts", right = onoff(s.send_receipts ~= false), sub = "Others see when you read their messages",
        fn = function() s.send_receipts = s.send_receipts == false; store.save("session", true); ui.pop_screen(); settings_screen() end },
      { title = "This device: " .. (verified and "verified" or "not verified"), icon = verified and "shield" or "lock",
        sub = "Key " .. crypto.fingerprint():sub(1, 39) .. "…", bold = true },
      { title = "Verify with another device", sub = "Compare emoji with your phone or computer", fn = function() verification_screen(true) end },
      { title = "Use recovery key or passphrase", sub = "Verifies this device and restores old messages", fn = recovery_key_flow },
      { title = "Restore messages from key backup", sub = st.sessions .. " room keys on this device", fn = function()
          local t = busy("Restoring keys from the backup…")
          crypto.restore_backup(function(ok, n) done_busy(t); ui.toast(ok and (n .. " room keys restored") or tostring(n), 3500) end)
        end },
      { title = "Sessions", sub = "Your signed-in devices: rename, sign out", fn = function()
          local t = busy("Loading your sessions…")
          K.devices(function(ok, devs)
            done_busy(t)
            if not ok then ui.toast(tostring(devs)) return end
            local items = {}
            table.sort(devs, function(a, b) return (a.last_seen_ts or 0) > (b.last_seen_ts or 0) end)
            for _, d in ipairs(devs) do
              local known = crypto.devices_of(K.me)[d.device_id]
              local this = d.device_id == K.device
              items[#items + 1] = { title = (d.display_name or d.device_id) .. (this and " (this device)" or ""),
                sub = d.device_id .. "  ·  " .. ((known and known.cross_signed) and "verified" or "not verified") ..
                      (d.last_seen_ts and ("  ·  " .. time_text(d.last_seen_ts)) or ""),
                fn = function()
                  local acts = { { label = "Rename", fn = function()
                    ui.ask_text{ title = "Session name", text = d.display_name or "", done_label = "Save", on_done = function(n)
                      K.rename_device(d.device_id, n, function(ok2, e) ui.toast(ok2 and "Renamed" or tostring(e)) end)
                    end } end } }
                  if not this then
                    acts[#acts + 1] = { label = "Sign out this session", fn = function()
                      ui.ask_text{ title = "Your password (to confirm)", mask = true, done_label = "Sign out", on_done = function(pw)
                        K.delete_device(d.device_id, pw, function(ok2, e) ui.toast(ok2 and "Signed out" or tostring(e), 3000) end)
                      end }
                    end }
                  end
                  ui.menu{ title = d.display_name or d.device_id, w = 600, items = acts }
                end }
            end
            ui.list_screen{ title = "Sessions", items = items }
          end)
        end },
      { title = "Sign out", sub = "Encrypted messages are unreadable here afterwards unless you verify again", fn = function()
          ui.confirm{ title = "Sign out of " .. K.me .. "?", text = "This device's keys are deleted.", ok = "Sign out", on_ok = function()
            local t = busy("Signing out…")
            K.logout(function() done_busy(t) end)
          end }
        end },
      { title = "About", sub = "Matrix client for GlyphexOS · encryption: libolm 3.2.16", fn = function()
          ui.dialog{ title = "Matrix for GlyphexOS", text = "Server: " .. (api.hs or "?") .. "\nDevice: " .. (K.device or "?") ..
            "\nIdentity key: " .. (crypto.identity() and crypto.identity().curve25519 or "?"), buttons = { { label = "Close" } } }
        end },
    }
  end
  ui.list_screen{ title = "Settings", items = build(), item_h = 116 }
end

-- ---------------------------------------------------------------- events

K.on_change = function(kind, room)
  if kind == "logout" then
    while ui.screen_depth() > 0 do ui.pop_screen() end
    rooms_view, room_view, current = nil, nil, nil
    local blank = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
    ui.set_root(blank)
    login_screen()
    return
  end
  if K.in_background then return end
  if kind == "timeline" and room_view and room == current then room_view:redraw("text") end
  if (kind == "rooms" or kind == "sync" or kind == "ready" or kind == "profile") and rooms_view and not room_view and ui.screen_depth() == 0 then
    rooms_view:refresh()
  end
  if kind == "ready" and room_view and current then room_view:redraw("text") end
end

crypto.on_room_key = function(room)
  if room_view and current == room and not K.in_background then ui.after(50, function() if room_view then room_view:redraw("text") end end) end
end

local function handle_arg(arg)
  if not arg or arg == "" then return end
  local rid = arg:match("^room:(.+)$")
  if rid and K.rooms[rid] then
    while ui.screen_depth() > 0 do ui.pop_screen() end
    open_room(rid)
  elseif arg == "verify" then verification_screen(false) end
end

local root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
if K.resume() then
  show_rooms()
  K.start()
  ui.after(50, function() handle_arg(gx.package.arg) end)
  if not crypto.is_verified() and not store.session.prompted then
    store.session.prompted = true
    store.save("session")
    ui.after(3000, security_prompt)
  end
else
  ui.set_root(root)
  ui.after(10, login_screen)
end

ui.run{
  on_async = function(ev) api.on_async(ev) end,
  on_resume = function(ev)
    local res = ev.result or ""
    if res:match("^launch:") then                   -- back from the background
      K.in_background = false
      if rooms_view then rooms_view:refresh() end
      handle_arg(res:sub(8))
      return
    end
    if res == "files:picked" then
      local picked = gx.files.result()
      if not picked or not picked[1] then return end
      if K.picking == "avatar" then
        K.picking = nil
        local t = busy("Uploading your picture…")
        K.set_avatar(picked[1], function(ok, e) done_busy(t); ui.toast(ok and "Profile picture changed" or tostring(e), 3000) end)
      elseif current then
        local t = busy("Sending " .. picked[1]:match("([^/]+)$") .. "…")
        K.send_file(current, picked[1], function(ok, e) done_busy(t); if not ok then ui.toast("Not sent: " .. tostring(e), 3500) end end)
      end
    end
  end,
  on_pause = function(ev) if ev.reason == "background" then K.in_background = true end K.flush() end,
  on_notify = function() if rooms_view and not room_view and ui.screen_depth() == 0 and not K.in_background then rooms_view:refresh() end end,
  on_quit = function() K.flush() end,
  on_wifi = function(ev) ui.wifi_event(ev.what) end,
}
K.flush()
