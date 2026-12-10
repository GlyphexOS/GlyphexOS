--[[
Matrix client: the account, /sync, rooms and timelines, sending, media.

  K.login{server, user, password} / K.login_token{server, token}, K.resume()
  K.start() runs the sync loop (long-poll /sync: 30 s, then right again);
  K.rooms[id] = { id, name, topic, avatar, members, timeline, unread, highlight,
                  encrypted, membership ("join" | "invite"), last_ts, dm, ... }
  K.send_text(room, text, opts), K.send_file(room, path, cb), K.redact, K.edit,
  K.load_older(room, cb), K.mark_read(room), K.join, K.leave, K.create_dm,
  K.thumbnail(mxc | file, size, cb(img)), K.download(content, cb(path))
  K.on_change(kind, room_id) - the UI redraws ("rooms", "timeline", "sync", "logout")

Notifications: a message that raises a room's unread count (the server's
push rules decide) and is not from us posts gx.notify.send, unless the room
is muted or notifications are off in the app's settings.
]]

local mx = require("matrix")
local api = require("api")
local store = require("store")
local crypto = require("crypto")
local verify = require("verify")
local ui = require("ui")

local K = { rooms = {}, account_data = {}, me = nil, device = nil, ready = false, sync_error = nil,
            visible_room = nil, in_background = false, profile = {} }
local CACHE = "/home/reader/.cache/org.glyphex.matrix"
local DATA = "/home/reader/.local/share/org.glyphex.matrix"
local MAX_TIMELINE = 150
local sync_id, sync_timer
local sync_once
local member_reqs = {}

local function changed(kind, room) if K.on_change then K.on_change(kind, room) end end
local function txn() return tostring(math.floor(gx.time.now())) .. mx.b64(mx.random(6), false, true) end
local function enc(s) return api.urlencode(s) end
local function settings() store.session.settings = store.session.settings or {}; return store.session.settings end
K.settings = settings

-- ---------------------------------------------------------------- login

local function after_login(server, data)
  store.session = { hs = server, user_id = data.user_id, device_id = data.device_id, token = data.access_token,
                    settings = store.session.settings or {} }
  store.crypto, store.rooms = {}, {}
  store.save("session", true)
  store.save("crypto", true)
  K.resume()
end

function K.login(o, cb)
  api.discover(o.server, function(base)
    if not base then cb(false, "Cannot reach a Matrix server at “" .. o.server .. "”. Check the address and Wi-Fi.") return end
    api.hs, api.token = base, nil
    api.call("GET", "/_matrix/client/v3/login", nil, function(ok, flows)
      local has_password = false
      for _, f in ipairs(ok and flows.flows or {}) do if f.type == "m.login.password" then has_password = true end end
      if ok and not has_password then
        cb(false, "This server only allows single sign-on. Sign in on another device, create a login token there (or use " ..
          "“Sign in with a token”), and enter it here.") return
      end
      local user = o.user:gsub("^%s+", ""):gsub("%s+$", "")
      api.call("POST", "/_matrix/client/v3/login", {
        type = "m.login.password", identifier = { type = "m.id.user", user = user }, password = o.password,
        initial_device_display_name = "GlyphexOS on Kobo Clara HD" }, function(ok2, data)
        if not ok2 then cb(false, "Sign-in failed: " .. tostring(data)) return end
        after_login(base, data)
        cb(true)
      end, { no_auth = true })
    end, { no_auth = true })
  end)
end

function K.login_token(o, cb)
  api.discover(o.server, function(base)
    if not base then cb(false, "Cannot reach that server.") return end
    api.hs, api.token = base, nil
    api.call("POST", "/_matrix/client/v3/login", { type = "m.login.token", token = o.token,
      initial_device_display_name = "GlyphexOS on Kobo Clara HD" }, function(ok, data)
      if not ok then cb(false, "Sign-in failed: " .. tostring(data)) return end
      after_login(base, data)
      cb(true)
    end, { no_auth = true })
  end)
end

function K.signed_in() return store.session.token ~= nil end

function K.resume()
  local s = store.session
  if not s.token then return false end
  api.hs, api.token = s.hs, s.token
  K.me, K.device = s.user_id, s.device_id
  crypto.init(K.me, K.device)
  verify.init(K.me, K.device)
  -- the cached rooms, shown until /sync answers
  for id, r in pairs(store.rooms or {}) do
    if type(r) == "table" and r.id then
      r.members = r.members or {}
      r.timeline = r.timeline or {}
      K.rooms[id] = r
    end
  end
  api.on_logout = function() K.forget("The server signed this device out.") end
  return true
end

function K.forget(why)
  if sync_id then api.cancel(sync_id) end
  sync_id = nil
  store.wipe()
  K.rooms, K.account_data = {}, {}
  K.ready = false
  api.token = nil
  K.logout_reason = why
  changed("logout")
end

function K.logout(cb)
  api.call("POST", "/_matrix/client/v3/logout", {}, function() K.forget(); if cb then cb() end end)
end

-- ---------------------------------------------------------------- names

function K.member(room, user)
  local r = K.rooms[room]
  return r and r.members[user]
end

function K.display_name(user, room)
  local m = room and K.member(room, user)
  if m and m.name and m.name ~= "" then return m.name end
  if user == K.me and K.profile.displayname then return K.profile.displayname end
  return (user or "?"):match("^@([^:]+)") or user or "?"
end

local function compute_name(r)
  if r.explicit_name and r.explicit_name ~= "" then return r.explicit_name end
  if r.alias and r.alias ~= "" then return r.alias end
  local names = {}
  for _, h in ipairs(r.heroes or {}) do if h ~= K.me then names[#names + 1] = K.display_name(h, r.id) end end
  if #names == 0 then
    for uid, m in pairs(r.members) do
      if uid ~= K.me and (m.membership == "join" or m.membership == "invite") and #names < 4 then names[#names + 1] = K.display_name(uid, r.id) end
    end
  end
  if #names == 0 then return r.membership == "invite" and "Invitation" or "Empty room" end
  table.sort(names)
  local extra = ((r.joined or 0) + (r.invited or 0)) - 1 - #names
  return table.concat(names, ", ") .. (extra > 0 and (" and " .. extra .. " others") or "")
end

function K.room_name(r) r.name = compute_name(r) return r.name end

--- The picture of a room for lists and headers: its own avatar, or for a
--- direct chat (or a room with one other person) that person's picture,
--- like other Matrix clients. nil = draw the initial.
function K.room_avatar(r)
  if r.avatar and r.avatar ~= "" then return r.avatar end
  local others = {}
  for _, h in ipairs(r.heroes or {}) do if h ~= K.me then others[#others + 1] = h end end
  if #others == 0 then
    for uid, m in pairs(r.members or {}) do
      if uid ~= K.me and (m.membership == "join" or m.membership == "invite") then others[#others + 1] = uid end
    end
  end
  if #others ~= 1 and not (r.dm and #others > 0) then return nil end
  table.sort(others)
  local m = r.members and r.members[others[1]]
  if m and m.avatar and m.avatar ~= "" then return m.avatar end
  -- the member event may not be loaded yet (lazy loading): ask for the profile once
  K.profiles = K.profiles or {}
  local uid = others[1]
  local p = K.profiles[uid]
  if p == nil then
    K.profiles[uid] = false
    api.call("GET", "/_matrix/client/v3/profile/" .. enc(uid), nil, function(ok, data)
      if ok and type(data) == "table" and data.avatar_url then
        K.profiles[uid] = data
        changed("rooms")
      end
    end)
  end
  return p and p.avatar_url or nil
end

-- ---------------------------------------------------------------- timeline events

local function strip_reply(body)
  if not body then return "" end
  local out, skipping = {}, true
  for line in (body .. "\n"):gmatch("([^\n]*)\n") do
    if skipping and line:match("^> ") then
    elseif skipping and line == "" and #out == 0 then skipping = false
    else skipping = false; out[#out + 1] = line end
  end
  return table.concat(out, "\n")
end

-- a display item from a (clear) event
local function to_item(r, ev, clear)
  local c = clear and clear.content or ev.content or {}
  local t = clear and clear.type or ev.type
  local it = { id = ev.event_id, sender = ev.sender, ts = ev.origin_server_ts or 0, type = t, content = c, raw = ev,
               encrypted = ev.type == "m.room.encrypted" }
  if ev.unsigned and ev.unsigned.redacted_because then it.kind = "redacted"; it.body = "Message deleted" return it end
  if t == "m.room.message" or t == "m.sticker" then
    local rel = c["m.relates_to"]
    if rel and rel.rel_type == "m.replace" then it.edit_of = rel.event_id; it.content = c["m.new_content"] or c end
    if rel and rel["m.in_reply_to"] then it.reply_to = rel["m.in_reply_to"].event_id end
    local cc = it.content
    local mt = t == "m.sticker" and "m.image" or cc.msgtype
    it.kind = (mt == "m.image" and "image") or ((mt == "m.file" or mt == "m.video" or mt == "m.audio") and "file") or
              (mt == "m.emote" and "emote") or (mt == "m.notice" and "notice") or "text"
    it.body = it.reply_to and strip_reply(cc.body) or (cc.body or "")
    return it
  end
  if t == "m.reaction" then
    local rel = c["m.relates_to"]
    if rel and rel.event_id then it.reaction_to = rel.event_id; it.key = rel.key end
    it.kind = "reaction"
    return it
  end
  if t == "m.room.encrypted" then it.kind = "encrypted"; it.body = "Waiting for the key to this message…" return it end
  if t == "m.room.member" then
    local name = c.displayname or (ev.state_key and ev.state_key:match("^@([^:]+)")) or "?"
    local prev = ev.unsigned and ev.unsigned.prev_content or {}
    local m = c.membership
    if m == "join" and prev.membership == "join" then
      if prev.displayname ~= c.displayname then it.body = (prev.displayname or name) .. " is now " .. name
      else it.body = name .. " changed their picture" end
    else
      it.body = name .. ({ join = " joined", leave = " left", invite = " was invited", ban = " was banned", knock = " asked to join" })[m or ""] or (" (" .. tostring(m) .. ")")
    end
    it.kind = "state"
    return it
  end
  if t == "m.room.name" then it.kind = "state"; it.body = K.display_name(ev.sender, r.id) .. " named the room “" .. (c.name or "") .. "”" return it end
  if t == "m.room.topic" then it.kind = "state"; it.body = K.display_name(ev.sender, r.id) .. " changed the topic" return it end
  if t == "m.room.encryption" then it.kind = "state"; it.body = "Messages here are end-to-end encrypted" return it end
  if t == "m.room.create" then it.kind = "state"; it.body = K.display_name(ev.sender, r.id) .. " created the room" return it end
  if t == "m.room.avatar" then it.kind = "state"; it.body = K.display_name(ev.sender, r.id) .. " changed the room picture" return it end
  return nil
end

local function apply_state(r, ev)
  local c = ev.content or {}
  local t = ev.type
  if t == "m.room.name" then r.explicit_name = c.name
  elseif t == "m.room.topic" then r.topic = c.topic
  elseif t == "m.room.avatar" then r.avatar = c.url
  elseif t == "m.room.canonical_alias" then r.alias = c.alias
  elseif t == "m.room.encryption" then r.encrypted = c
  elseif t == "m.room.member" and ev.state_key then
    local m = r.members[ev.state_key] or {}
    m.membership = c.membership
    m.name = c.displayname
    m.avatar = c.avatar_url
    r.members[ev.state_key] = m
    r.members_dirty = true
  end
end

local function decrypt_item(r, it)
  local clear, why = crypto.decrypt_event(r.id, it.raw)
  if clear then
    local new = to_item(r, it.raw, clear)
    if new then for k, v in pairs(new) do it[k] = v end it.encrypted = true; it.verified = clear.verified_sender end
    return true
  end
  it.kind = "encrypted"
  if why == "missing_key" then
    local c = it.raw.content or {}
    it.body = "Waiting for the key to this message…"
    crypto.request_key(r.id, c.sender_key, c.session_id, it.raw.sender)
    crypto.wait_for_key(c.session_id, function() if decrypt_item(r, it) then changed("timeline", r.id) end end)
  else
    it.body = "Unable to decrypt (" .. tostring(why) .. ")"
  end
  return false
end

-- edits and reactions fold into the message they belong to
local function fold(r, it)
  if it.kind == "reaction" and it.reaction_to then
    for i = #r.timeline, 1, -1 do
      local m = r.timeline[i]
      if m.id == it.reaction_to then
        m.reactions = m.reactions or {}
        m.reactions[it.key or "?"] = (m.reactions[it.key or "?"] or 0) + 1
        return true
      end
    end
    return true
  end
  if it.edit_of then
    for i = #r.timeline, 1, -1 do
      local m = r.timeline[i]
      if m.id == it.edit_of then
        m.body = it.body; m.content = it.content; m.edited = true; m.kind = it.kind
        return true
      end
    end
  end
  return false
end

local function add_event(r, ev, prepend)
  if ev.state_key ~= nil then apply_state(r, ev) end
  local it = to_item(r, ev)
  if not it then return nil end
  if it.encrypted and it.kind == "encrypted" then decrypt_item(r, it) end
  for _, x in ipairs(r.timeline) do if x.id and x.id == it.id then return nil end end
  -- our own message coming back from the server replaces its local echo
  if ev.unsigned and ev.unsigned.transaction_id then
    for _, x in ipairs(r.timeline) do
      if x.txn == ev.unsigned.transaction_id then for k, v in pairs(it) do x[k] = v end x.pending = nil x.txn = nil return x end
    end
  end
  if fold(r, it) then return nil end
  if prepend then table.insert(r.timeline, 1, it) else r.timeline[#r.timeline + 1] = it end
  if #r.timeline > MAX_TIMELINE then table.remove(r.timeline, 1) end
  if not prepend and it.ts > (r.last_ts or 0) then r.last_ts = it.ts end
  return it
end

function K.preview(r)
  for i = #r.timeline, 1, -1 do
    local it = r.timeline[i]
    if it.kind ~= "state" and it.kind ~= "reaction" then
      local who = it.sender == K.me and "You" or K.display_name(it.sender, r.id)
      local body = it.kind == "image" and "sent a picture" or it.kind == "file" and ("sent " .. (it.body or "a file")) or
                   (it.body or ""):gsub("%s+", " ")
      return (r.dm and it.sender ~= K.me) and body or (who .. ": " .. body)
    end
  end
  return r.topic or ""
end

-- ---------------------------------------------------------------- notifications

local function notify(r, it)
  local s = settings()
  if s.notifications == false or r.muted or it.sender == K.me then return end
  if it.kind ~= "text" and it.kind ~= "notice" and it.kind ~= "emote" and it.kind ~= "image" and it.kind ~= "file" and it.kind ~= "encrypted" then return end
  if K.visible_room == r.id and not K.in_background then return end
  local who = K.display_name(it.sender, r.id)
  local body = s.hide_text and "New message" or (it.kind == "image" and "Sent a picture" or it.kind == "file" and "Sent a file" or it.body)
  gx.notify.send{ title = r.dm and who or (who .. " · " .. K.room_name(r)), body = body or "",
                  action = "app:org.glyphex.matrix room:" .. r.id }
end

-- ---------------------------------------------------------------- sync

local function room_of(id)
  local r = K.rooms[id]
  if not r then r = { id = id, members = {}, timeline = {} }; K.rooms[id] = r end
  return r
end

local function process(resp, initial)
  for _, ev in ipairs(resp.account_data and resp.account_data.events or {}) do
    K.account_data[ev.type] = ev.content
    if ev.type == "m.direct" then
      for _, list in pairs(ev.content or {}) do for _, rid in ipairs(list) do if K.rooms[rid] then K.rooms[rid].dm = true end end end
    end
  end
  crypto.on_sync(resp)
  local rooms = resp.rooms or {}
  local direct = K.account_data["m.direct"] or {}
  local dm_rooms = {}
  for _, list in pairs(direct) do for _, rid in ipairs(list) do dm_rooms[rid] = true end end
  for id, j in pairs(rooms.join or {}) do
    local r = room_of(id)
    r.membership = "join"
    r.dm = dm_rooms[id] or r.dm
    for _, ev in ipairs(j.state and j.state.events or {}) do apply_state(r, ev) end
    if j.summary then
      if j.summary["m.heroes"] then r.heroes = j.summary["m.heroes"] end
      if j.summary["m.joined_member_count"] then r.joined = j.summary["m.joined_member_count"] end
      if j.summary["m.invited_member_count"] then r.invited = j.summary["m.invited_member_count"] end
    end
    local tl = j.timeline or {}
    if tl.limited then r.timeline = {}; r.gap = true end
    if tl.prev_batch and (tl.limited or not r.prev_batch) then r.prev_batch = tl.prev_batch end
    local before = r.unread or 0
    local un = j.unread_notifications or {}
    r.unread = un.notification_count or r.unread or 0
    r.highlight = un.highlight_count or 0
    local new_items = {}
    for _, ev in ipairs(tl.events or {}) do
      local it = add_event(r, ev)
      if it then new_items[#new_items + 1] = it end
    end
    for _, ev in ipairs(j.account_data and j.account_data.events or {}) do
      if ev.type == "m.tag" then r.tags = ev.content and ev.content.tags end
    end
    K.room_name(r)
    if not initial and r.unread > before and #new_items > 0 then notify(r, new_items[#new_items]) end
    if #new_items > 0 then changed("timeline", id) end
  end
  for id, inv in pairs(rooms.invite or {}) do
    local r = room_of(id)
    r.membership = "invite"
    for _, ev in ipairs(inv.invite_state and inv.invite_state.events or {}) do
      apply_state(r, ev)
      if ev.type == "m.room.member" and ev.state_key == K.me then r.inviter = ev.sender; r.last_ts = ev.origin_server_ts or r.last_ts end
      if ev.type == "m.room.member" and ev.content and ev.content.is_direct then r.dm = true end
    end
    r.last_ts = r.last_ts or math.floor(gx.time.now() * 1000)
    K.room_name(r)
    if not initial and not r.notified_invite then
      r.notified_invite = true
      if settings().notifications ~= false then
        gx.notify.send{ title = "Invitation", body = K.display_name(r.inviter or "?") .. " invited you to " .. r.name,
                        action = "app:org.glyphex.matrix room:" .. id }
      end
    end
  end
  for id in pairs(rooms.leave or {}) do K.rooms[id] = nil end
  changed("rooms")
end

local function save_cache()
  local c = {}
  for id, r in pairs(K.rooms) do
    local tl = {}
    for i = math.max(1, #r.timeline - 30), #r.timeline do
      local it = r.timeline[i]
      if not it.pending then
        tl[#tl + 1] = { id = it.id, sender = it.sender, ts = it.ts, type = it.type, kind = it.kind, body = it.body,
                        content = it.content, edited = it.edited, reply_to = it.reply_to, reactions = it.reactions, raw = it.kind == "encrypted" and it.raw or nil,
                        encrypted = it.encrypted, verified = it.verified }
      end
    end
    local members = {}
    for uid, m in pairs(r.members) do if m.membership == "join" or uid == K.me then members[uid] = m end end
    c[id] = { id = id, name = r.name, explicit_name = r.explicit_name, alias = r.alias, topic = r.topic, avatar = r.avatar,
              encrypted = r.encrypted, membership = r.membership, dm = r.dm, unread = r.unread, highlight = r.highlight,
              last_ts = r.last_ts, heroes = r.heroes, joined = r.joined, invited = r.invited, timeline = tl, members = members,
              muted = r.muted, prev_batch = r.prev_batch, inviter = r.inviter }
  end
  store.rooms = c
  store.save("rooms")
end

local function sync_filter(cb)
  if store.session.filter then cb(store.session.filter) return end
  api.call("POST", "/_matrix/client/v3/user/" .. enc(K.me) .. "/filter", {
    room = { timeline = { limit = 20 }, state = { lazy_load_members = true }, ephemeral = { not_types = { "*" } } },
    presence = { not_types = { "*" } } }, function(ok, data)
    if ok and data.filter_id then store.session.filter = data.filter_id; store.save("session") end
    cb(ok and data.filter_id or nil)
  end)
end

local backoff = 2000
function sync_once()
  if not api.token then return end
  local initial = not store.session.next_batch
  sync_filter(function(filter)
    local q = { timeout = initial and "0" or (K.sim and "0" or "30000") }
    if filter then q.filter = filter end
    if store.session.next_batch then q.since = store.session.next_batch end
    sync_id = api.call("GET", "/_matrix/client/v3/sync", nil, function(ok, data)
      sync_id = nil
      if not ok then
        K.sync_error = tostring(data)
        changed("sync")
        sync_timer = ui.after(backoff, sync_once)
        backoff = math.min(backoff * 2, 120000)
        return
      end
      backoff = 2000
      K.sync_error = nil
      process(data, initial)
      store.session.next_batch = data.next_batch
      store.save("session")
      save_cache()
      store.flush()
      if not K.ready then K.ready = true; changed("ready") end
      changed("sync")
      if K.sim then sync_timer = ui.after(5000, sync_once) else sync_once() end
    end, { query = q, long_poll = true, timeout = 90000, tag = "sync" })
  end)
end


-- messages cached while their key was missing: the key may have arrived since
local function retry_cached()
  for _, r in pairs(K.rooms) do
    local any = false
    for _, it in ipairs(r.timeline or {}) do
      if it.kind == "encrypted" and it.raw and it.raw.content then
        if decrypt_item(r, it) then any = true end
      end
    end
    if any then changed("timeline", r.id) end
  end
end

function K.start()
  retry_cached()
  crypto.upload_keys(nil)      -- device + fallback keys; one-time keys follow the count /sync reports
  api.call("GET", "/_matrix/client/v3/profile/" .. enc(K.me), nil, function(ok, p) if ok then K.profile = p; changed("profile") end end)
  crypto.query({ K.me })
  sync_once()
end

-- ---------------------------------------------------------------- members (encrypted rooms need all of them)

function K.load_members(room, cb)
  local r = K.rooms[room]
  if not r then if cb then cb(false) end return end
  if r.members_loaded and not r.members_dirty then if cb then cb(true) end return end
  if member_reqs[room] then table.insert(member_reqs[room], cb) return end
  member_reqs[room] = { cb }
  api.call("GET", "/_matrix/client/v3/rooms/" .. enc(room) .. "/members", nil, function(ok, data)
    if ok then
      for _, ev in ipairs(data.chunk or {}) do apply_state(r, ev) end
      r.members_loaded = true
      r.members_dirty = false
    end
    local list = member_reqs[room]
    member_reqs[room] = nil
    for _, f in ipairs(list) do if f then f(ok) end end
  end, { query = { not_membership = "leave" } })
end

local function joined_users(r)
  local t = {}
  for uid, m in pairs(r.members) do if m.membership == "join" or m.membership == "invite" then t[#t + 1] = uid end end
  return t
end
K.joined_users = joined_users

-- ---------------------------------------------------------------- sending

local function send_event(room, typ, content, echo, cb)
  local r = K.rooms[room]
  local t = txn()
  if echo then
    echo.txn = t
    echo.pending = true
    echo.sender = K.me
    echo.ts = math.floor(gx.time.now() * 1000)
    r.timeline[#r.timeline + 1] = echo
    changed("timeline", room)
  end
  local function put(ev_type, body)
    api.call("PUT", "/_matrix/client/v3/rooms/" .. enc(room) .. "/send/" .. enc(ev_type) .. "/" .. enc(t), body, function(ok, data)
      if echo then
        echo.pending = nil
        if ok then echo.id = data.event_id else echo.failed = tostring(data) end
        changed("timeline", room)
      end
      if cb then cb(ok, ok and data.event_id or data) end
    end)
  end
  if r.encrypted then
    K.load_members(room, function()
      crypto.encrypt_for_room(room, joined_users(r), typ, content, function(ok, c)
        if not ok then
          if echo then echo.pending = nil; echo.failed = tostring(c); changed("timeline", room) end
          if cb then cb(false, c) end
          return
        end
        put("m.room.encrypted", c)
      end, r.encrypted)
    end)
  else put(typ, content) end
end

function K.send_text(room, text, opts)
  opts = opts or {}
  local content = { msgtype = opts.emote and "m.emote" or "m.text", body = text }
  if opts.reply_to then
    local r = K.rooms[room]
    local orig
    for _, it in ipairs(r.timeline) do if it.id == opts.reply_to then orig = it end end
    content["m.relates_to"] = { ["m.in_reply_to"] = { event_id = opts.reply_to } }
    if orig then
      local quoted = {}
      for line in ((orig.body or "") .. "\n"):gmatch("([^\n]*)\n") do quoted[#quoted + 1] = "> " .. line end
      if #quoted > 0 then quoted[1] = "> <" .. orig.sender .. "> " .. quoted[1]:sub(3) end
      content.body = table.concat(quoted, "\n") .. "\n\n" .. text
    end
  end
  local echo = { kind = opts.emote and "emote" or "text", body = text, content = content, reply_to = opts.reply_to, type = "m.room.message" }
  send_event(room, "m.room.message", content, echo)
end

function K.edit(room, item, text)
  local content = { msgtype = "m.text", body = "* " .. text, ["m.new_content"] = { msgtype = "m.text", body = text },
                    ["m.relates_to"] = { rel_type = "m.replace", event_id = item.id } }
  item.body = text
  item.edited = true
  changed("timeline", room)
  send_event(room, "m.room.message", content, nil)
end

function K.react(room, item, key)
  item.reactions = item.reactions or {}
  item.reactions[key] = (item.reactions[key] or 0) + 1
  changed("timeline", room)
  send_event(room, "m.reaction", { ["m.relates_to"] = { rel_type = "m.annotation", event_id = item.id, key = key } }, nil)
end

function K.redact(room, item, cb)
  api.call("PUT", "/_matrix/client/v3/rooms/" .. enc(room) .. "/redact/" .. enc(item.id) .. "/" .. enc(txn()), {}, function(ok, err)
    if ok then item.kind = "redacted"; item.body = "Message deleted"; changed("timeline", room) end
    if cb then cb(ok, err) end
  end)
end

local MIME = { png = "image/png", jpg = "image/jpeg", jpeg = "image/jpeg", gif = "image/gif", webp = "image/webp",
               bmp = "image/bmp", pdf = "application/pdf", epub = "application/epub+zip", txt = "text/plain",
               json = "application/json", zip = "application/zip", mp3 = "audio/mpeg", ogg = "audio/ogg", mp4 = "video/mp4" }

function K.send_file(room, path, cb)
  local r = K.rooms[room]
  local st = gx.fs.stat(path)
  if not st then cb(false, "The file is gone.") return end
  if st.size > 50 * 1024 * 1024 then cb(false, "The file is larger than 50 MB.") return end
  local data = gx.fs.read(path)
  if not data then cb(false, "Cannot read the file.") return end
  local name = path:match("([^/]+)$")
  local ext = (name:match("%.([^%.]+)$") or ""):lower()
  local mime = MIME[ext] or "application/octet-stream"
  local info = { size = #data, mimetype = mime }
  local is_image = mime:match("^image/")
  local img = is_image and gx.image.decode(data)
  if img then info.w, info.h = img:width(), img:height() end
  local body, file = data, nil
  if r.encrypted then
    local key, iv = mx.random(32), mx.random(8) .. ("\0"):rep(8)
    body = mx.aes_ctr(key, iv, data)
    file = { key = { kty = "oct", key_ops = { "encrypt", "decrypt" }, alg = "A256CTR", k = mx.b64(key, false, true), ext = true },
             iv = mx.b64(iv), hashes = { sha256 = mx.b64(mx.sha256(body)) }, v = "v2" }
  end
  local echo = { kind = img and "image" or "file", body = name, pending = true, type = "m.room.message", content = {} }
  echo.sender, echo.ts = K.me, math.floor(gx.time.now() * 1000)
  r.timeline[#r.timeline + 1] = echo
  changed("timeline", room)
  api.call("POST", "/_matrix/media/v3/upload", nil, function(ok, res)
    if not ok then echo.pending = nil; echo.failed = "upload failed: " .. tostring(res); changed("timeline", room); cb(false, res) return end
    local content = { msgtype = img and "m.image" or "m.file", body = name, info = info }
    if file then file.url = res.content_uri; file.mimetype = mime; content.file = file else content.url = res.content_uri end
    for i, x in ipairs(r.timeline) do if x == echo then table.remove(r.timeline, i) break end end
    echo.content = content
    send_event(room, "m.room.message", content, echo, cb)
  end, { raw_body = body, content_type = r.encrypted and "application/octet-stream" or mime, query = { filename = name }, timeout = 300000 })
end

-- ---------------------------------------------------------------- reading

function K.load_older(room, cb)
  local r = K.rooms[room]
  if not r or not r.prev_batch or r.loading_older then if cb then cb(false) end return end
  r.loading_older = true
  api.call("GET", "/_matrix/client/v3/rooms/" .. enc(room) .. "/messages", nil, function(ok, data)
    r.loading_older = false
    if ok then
      for _, ev in ipairs(data.state or {}) do apply_state(r, ev) end
      local n = 0
      for _, ev in ipairs(data.chunk or {}) do if add_event(r, ev, true) then n = n + 1 end end
      r.prev_batch = data["end"]
      if not data["end"] or #(data.chunk or {}) == 0 then r.prev_batch = nil end
      changed("timeline", room)
      if cb then cb(true, n) end
    elseif cb then cb(false, data) end
  end, { query = { dir = "b", from = r.prev_batch, limit = "30", filter = '{"lazy_load_members":true}' } })
end

function K.mark_read(room)
  local r = K.rooms[room]
  if not r then return end
  local last
  for i = #r.timeline, 1, -1 do if r.timeline[i].id and not r.timeline[i].pending then last = r.timeline[i].id break end end
  r.unread, r.highlight = 0, 0
  if not last or last == r.read_up_to then return end
  r.read_up_to = last
  if settings().send_receipts == false then
    api.call("POST", "/_matrix/client/v3/rooms/" .. enc(room) .. "/read_markers", { ["m.fully_read"] = last, ["m.read.private"] = last })
  else
    api.call("POST", "/_matrix/client/v3/rooms/" .. enc(room) .. "/read_markers", { ["m.fully_read"] = last, ["m.read"] = last })
  end
end

function K.join(room, cb)
  api.call("POST", "/_matrix/client/v3/join/" .. enc(room), {}, function(ok, data)
    if ok and data.room_id then
      local r = room_of(data.room_id)
      r.membership = "join"
      changed("rooms")
    end
    if cb then cb(ok, ok and data.room_id or data) end
  end)
end

function K.leave(room, cb)
  api.call("POST", "/_matrix/client/v3/rooms/" .. enc(room) .. "/leave", {}, function(ok, err)
    if ok then K.rooms[room] = nil; save_cache(); changed("rooms") end
    if cb then cb(ok, err) end
  end)
end

function K.create_dm(user, cb)
  api.call("POST", "/_matrix/client/v3/createRoom", { is_direct = true, invite = { user }, preset = "trusted_private_chat",
    initial_state = { { type = "m.room.encryption", state_key = "", content = { algorithm = "m.megolm.v1.aes-sha2" } } } },
    function(ok, data)
      if not ok then cb(false, data) return end
      local direct = K.account_data["m.direct"] or {}
      direct[user] = direct[user] or mx.array({})
      table.insert(direct[user], data.room_id)
      K.account_data["m.direct"] = direct
      api.call("PUT", "/_matrix/client/v3/user/" .. enc(K.me) .. "/account_data/m.direct", direct)
      local r = room_of(data.room_id)
      r.membership, r.dm = "join", true
      r.encrypted = { algorithm = "m.megolm.v1.aes-sha2" }
      cb(true, data.room_id)
    end)
end

function K.set_muted(room, muted)
  local r = K.rooms[room]
  if r then r.muted = muted; save_cache() end
end

-- ---------------------------------------------------------------- profile, devices

function K.set_display_name(name, cb)
  api.call("PUT", "/_matrix/client/v3/profile/" .. enc(K.me) .. "/displayname", { displayname = name }, function(ok, err)
    if ok then K.profile.displayname = name end
    cb(ok, err)
  end)
end

function K.set_avatar(path, cb)
  local data = gx.fs.read(path)
  if not data then cb(false, "Cannot read the picture") return end
  local ext = (path:match("%.([^%.]+)$") or ""):lower()
  api.call("POST", "/_matrix/media/v3/upload", nil, function(ok, res)
    if not ok then cb(false, res) return end
    api.call("PUT", "/_matrix/client/v3/profile/" .. enc(K.me) .. "/avatar_url", { avatar_url = res.content_uri }, function(ok2, err)
      if ok2 then K.profile.avatar_url = res.content_uri end
      cb(ok2, err)
    end)
  end, { raw_body = data, content_type = MIME[ext] or "image/png", query = { filename = path:match("([^/]+)$") }, timeout = 120000 })
end

function K.devices(cb)
  api.call("GET", "/_matrix/client/v3/devices", nil, function(ok, data) cb(ok, ok and data.devices or data) end)
end

function K.rename_device(id, name, cb)
  api.call("PUT", "/_matrix/client/v3/devices/" .. enc(id), { display_name = name }, function(ok, err) cb(ok, err) end)
end

function K.delete_device(id, password, cb)
  api.call("DELETE", "/_matrix/client/v3/devices/" .. enc(id), {}, function(ok, err, status, data)
    if ok then cb(true) return end
    if status == 401 and type(data) == "table" and data.session then
      api.call("DELETE", "/_matrix/client/v3/devices/" .. enc(id), { auth = { type = "m.login.password", session = data.session,
        identifier = { type = "m.id.user", user = K.me }, password = password } }, function(ok2, err2) cb(ok2, err2) end)
    else cb(false, err) end
  end)
end

-- ---------------------------------------------------------------- media

local function hash(s)
  local h1, h2 = 5381, 52711
  for i = 1, #s do local c = s:byte(i); h1 = (h1 * 33 + c) % 4294967296; h2 = (h2 * 31 + c) % 4294967296 end
  return string.format("%08x%08x", h1, h2)
end

local media_mem = {}
local media_wait = {}

local function decrypt_file(file, data)
  if not file or not file.key then return data end
  if file.hashes and file.hashes.sha256 and mx.b64(mx.sha256(data)):gsub("=+$", "") ~= file.hashes.sha256:gsub("=+$", "") then
    return nil, "the file was changed"
  end
  return mx.aes_ctr(mx.unb64(file.key.k), mx.unb64(file.iv), data)
end

-- an image for an mxc URI (or an encrypted file object) at most size x size; cb(img or nil)
function K.thumbnail(src, size, cb)
  local mxc = type(src) == "table" and src.url or src
  if not mxc then cb(nil) return end
  local key = mxc .. "|" .. size
  if media_mem[key] ~= nil then cb(media_mem[key] or nil) return end
  local file = CACHE .. "/" .. hash(key) .. ".png"
  if gx.fs.stat(file) then
    local img = gx.image.load(file)
    media_mem[key] = img or false
    cb(img)
    return
  end
  if media_wait[key] then table.insert(media_wait[key], cb) return end
  media_wait[key] = { cb }
  local encrypted = type(src) == "table" and src.key
  local function done(img)
    media_mem[key] = img or false
    if img then gx.fs.mkdir(CACHE); img:save(file) end
    local list = media_wait[key]
    media_wait[key] = nil
    for _, f in ipairs(list or {}) do f(img) end
  end
  local function fetch(url, fallback)
    api.call("GET", url, nil, function(ok, data, status)
      if not ok and fallback then fetch(fallback) return end
      if not ok then done(nil) return end
      local raw = encrypted and decrypt_file(src, data) or data
      local img = raw and gx.image.decode(raw)
      if img and (img:width() > size or img:height() > size) then img = img:fit(size, size) end
      done(img)
    end, { raw = true, timeout = 120000 })
  end
  if encrypted then fetch(api.mxc_url(mxc), api.mxc_url_legacy(mxc))
  else fetch(api.mxc_url(mxc, size, size), api.mxc_url_legacy(mxc, size, size)) end
end

-- the image if it is already here (memory or disk cache), without downloading
function K.thumb_now(src, size)
  local mxc = type(src) == "table" and src.url or src
  if not mxc then return nil end
  local key = mxc .. "|" .. size
  if media_mem[key] ~= nil then return media_mem[key] or nil end
  local file = CACHE .. "/" .. hash(key) .. ".png"
  if gx.fs.stat(file) then
    local img = gx.image.load(file)
    media_mem[key] = img or false
    return img
  end
end

-- download a file message into ~/Downloads; cb(path | nil, err)
function K.download(content, cb)
  local file = content.file
  local mxc = file and file.url or content.url
  if not mxc then cb(nil, "no file") return end
  local name = (content.body or "file"):gsub("[/\\:*?\"<>|]", "_")
  local dir = "/home/reader/Downloads"
  gx.fs.mkdir(dir)
  local path = dir .. "/" .. name
  if gx.fs.stat(path) then
    local stem, ext = name:match("^(.*)(%.[^%.]+)$")
    for i = 2, 99 do path = dir .. "/" .. (stem or name) .. " (" .. i .. ")" .. (ext or ""); if not gx.fs.stat(path) then break end end
  end
  local function got(ok, data)
    if not ok then cb(nil, tostring(data)) return end
    local raw, err = decrypt_file(file, data)
    if not raw then cb(nil, err) return end
    if not gx.fs.write(path, raw) then cb(nil, "cannot write " .. path) return end
    cb(path)
  end
  api.call("GET", api.mxc_url(mxc), nil, function(ok, data)
    if ok then got(ok, data) else api.call("GET", api.mxc_url_legacy(mxc), nil, got, { raw = true, timeout = 300000 }) end
  end, { raw = true, timeout = 300000 })
end

function K.flush() save_cache(); store.flush() end

return K
