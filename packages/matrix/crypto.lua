--[[
Matrix client: end-to-end encryption (Olm / Megolm through libolm).

  device keys       one Olm account per login; identity keys signed and
                    uploaded with one-time keys and a fallback key, topped
                    up when /sync reports fewer than half left
  device lists      /keys/query for everyone in encrypted rooms; each device
                    signature is checked; refreshed when /sync says changed
  sending           a Megolm session per room, rotated after 100 messages,
                    a week, or when someone left; its key goes to every device
                    of the room's members over Olm (claiming one-time keys
                    for devices without a session)
  receiving         Olm to-device messages (room keys, forwarded keys,
                    secrets, verification); Megolm room events
  missing keys      asked from our own other devices (m.room_key_request) and
                    taken from the server-side key backup
  recovery key      unlocks secret storage (SSSS): the cross-signing keys
                    (this device gets signed and becomes verified) and the
                    key backup (old messages become readable)
  answering         our own verified devices that ask for keys get them
                    (m.forwarded_room_key)

Everything persistent lives in store.crypto, pickled with store.pickle_key().
]]

local mx = require("matrix")
local api = require("api")
local store = require("store")

local C = {}
local OLM = "m.olm.v1.curve25519-aes-sha2"
local MEGOLM = "m.megolm.v1.aes-sha2"

local me, my_device, pkey
local acct, ident
local olm_cache = {}      -- curve key -> list of session objects (newest first)
local igs_cache = {}      -- session_id -> object
local ogs_cache = {}      -- room id -> object
local querying = {}       -- user -> true while a /keys/query runs
local waiting_keys = {}   -- session_id -> list of callbacks (decrypt retries)
C.on_room_key = nil       -- fn(room_id, session_id): a new key arrived (UI re-decrypts)
C.on_verification = nil   -- fn(type, content, sender): to-device verification event
C.on_secret = nil         -- fn(name, secret)
C.log = function(...) gx.log(table.concat({ ... }, " ")) end

local function cs() return store.crypto end
local function txn() return tostring(gx.uptime()) .. mx.b64(mx.random(6), false, true) end

-- ---------------------------------------------------------------- helpers

local function deepcopy(t)
  if type(t) ~= "table" then return t end
  local c = {}
  for k, v in pairs(t) do c[k] = deepcopy(v) end
  local mt = getmetatable(t)
  if mt then setmetatable(c, mt) end
  return c
end

-- canonical JSON of an object without signatures / unsigned
local function signable(obj)
  local c = deepcopy(obj)
  c.signatures = nil
  c.unsigned = nil
  return mx.tojson(c, true)
end
C.signable = signable

function C.verify_signature(obj, user, key_id, pub)
  local sig = obj.signatures and obj.signatures[user] and obj.signatures[user][key_id]
  if not sig or not pub then return false end
  return mx.ed25519_verify(pub, signable(obj), sig)
end

local function sign_obj(obj)
  local sig = acct:sign(signable(obj))
  obj.signatures = obj.signatures or {}
  obj.signatures[me] = obj.signatures[me] or {}
  obj.signatures[me]["ed25519:" .. my_device] = sig
  return obj
end

local function save_account()
  cs().account = acct:pickle(pkey)
  store.save("crypto")
end

-- ---------------------------------------------------------------- start

function C.init(user_id, device_id)
  me, my_device = user_id, device_id
  pkey = store.pickle_key()
  local c = cs()
  c.devices = c.devices or {}
  c.olm = c.olm or {}
  c.inbound = c.inbound or {}
  c.outbound = c.outbound or {}
  c.cross = c.cross or {}
  c.secrets = c.secrets or {}
  c.outdated = c.outdated or {}
  c.requested = c.requested or {}
  if c.account then acct = mx.account_unpickle(pkey, c.account) end
  if not acct then
    acct = mx.account_new()
    c.uploaded = false
    save_account()
  end
  ident = acct:identity_keys()
  return ident
end

function C.identity() return ident end
function C.device() return my_device end
function C.fingerprint()
  local k = ident and ident.ed25519 or ""
  return (k:gsub("(....)", "%1 "))
end

-- ---------------------------------------------------------------- key upload

local function device_keys()
  local dk = {
    user_id = me, device_id = my_device, algorithms = { OLM, MEGOLM },
    keys = { ["curve25519:" .. my_device] = ident.curve25519, ["ed25519:" .. my_device] = ident.ed25519 },
  }
  return sign_obj(dk)
end
C.device_keys = device_keys

local function signed_otks(otks, fallback)
  local out = {}
  for id, key in pairs(otks.curve25519 or {}) do
    local o = { key = key }
    if fallback then o.fallback = true end
    out["signed_curve25519:" .. id] = sign_obj(o)
  end
  return out
end

function C.upload_keys(count, cb)
  local body = {}
  if not cs().uploaded then body.device_keys = device_keys() end
  -- count = one-time keys the server holds (from /sync); nil = only device/fallback keys.
  -- Never top up blindly: libolm keeps max_one_time_keys() and forgets the oldest, so keys
  -- the server still hands out would become unusable (BAD_MESSAGE_KEY_ID).
  local want = count and math.max(0, math.min(math.floor(acct:max_one_time_keys() / 2) - count, 50)) or 0
  if want > 0 then
    acct:generate_one_time_keys(want)
    body.one_time_keys = signed_otks(acct:one_time_keys())
  end
  if cs().need_fallback or not cs().uploaded then
    acct:generate_fallback_key()
    body.fallback_keys = signed_otks(acct:unpublished_fallback_key(), true)
    cs().need_fallback = false
  end
  if not body.device_keys and not body.one_time_keys and not body.fallback_keys then if cb then cb(true) end return end
  save_account()
  api.call("POST", "/_matrix/client/v3/keys/upload", body, function(ok, data)
    if ok then
      acct:mark_keys_as_published()
      cs().uploaded = true
      save_account()
      C.log("keys uploaded; one-time keys on the server:", tostring(data.one_time_key_counts and data.one_time_key_counts.signed_curve25519))
    else C.log("key upload failed:", tostring(data)) end
    if cb then cb(ok, data) end
  end)
end

-- ---------------------------------------------------------------- device lists

local function store_devices(user, devs)
  local c = cs()
  local mine = {}
  for dev_id, dk in pairs(devs or {}) do
    local ed = dk.keys and dk.keys["ed25519:" .. dev_id]
    local curve = dk.keys and dk.keys["curve25519:" .. dev_id]
    if ed and curve and dk.user_id == user and dk.device_id == dev_id and C.verify_signature(dk, user, "ed25519:" .. dev_id, ed) then
      local old = c.devices[user] and c.devices[user][dev_id]
      if old and old.ed ~= ed then
        C.log("device", user, dev_id, "changed its keys: ignored")
      else
        local x = old or {}
        x.ed, x.curve = ed, curve
        x.name = dk.unsigned and dk.unsigned.device_display_name or x.name
        x.raw = dk
        -- cross-signed by its owner's self-signing key?
        local ssk = c.cross[user] and c.cross[user].self_signing
        x.cross_signed = ssk and C.verify_signature(dk, user, "ed25519:" .. ssk, ssk) or false
        mine[dev_id] = x
      end
    end
  end
  c.devices[user] = mine
end

local function first_key(k)
  for id, v in pairs(k and k.keys or {}) do return v, id end
end

function C.query(users, cb)
  local q = {}
  local n = 0
  for _, u in ipairs(users) do if not querying[u] then q[u] = mx.array({}); querying[u] = true; n = n + 1 end end
  if n == 0 then if cb then cb(true) end return end
  api.call("POST", "/_matrix/client/v3/keys/query", { device_keys = q, timeout = 10000 }, function(ok, data)
    for u in pairs(q) do querying[u] = nil end
    if not ok then if cb then cb(false, data) end return end
    local c = cs()
    for u in pairs(q) do
      local x = c.cross[u] or {}
      local mk = data.master_keys and data.master_keys[u]
      local sk = data.self_signing_keys and data.self_signing_keys[u]
      local uk = data.user_signing_keys and data.user_signing_keys[u]
      if mk then x.master = first_key(mk) end
      if sk and x.master and C.verify_signature(sk, u, "ed25519:" .. x.master, x.master) then x.self_signing = first_key(sk) end
      if uk and x.master and C.verify_signature(uk, u, "ed25519:" .. x.master, x.master) then x.user_signing = first_key(uk) end
      x.master_raw = mk
      c.cross[u] = x
      store_devices(u, data.device_keys and data.device_keys[u] or {})
      c.outdated[u] = nil
    end
    store.save("crypto")
    if cb then cb(true) end
  end)
end

function C.devices_of(user) return cs().devices[user] or {} end

function C.ensure_devices(users, cb)
  local need = {}
  for _, u in ipairs(users) do if not cs().devices[u] or cs().outdated[u] then need[#need + 1] = u end end
  if #need == 0 then cb(true) return end
  C.query(need, cb)
end

-- ---------------------------------------------------------------- Olm sessions

local function olm_sessions(curve)
  if olm_cache[curve] then return olm_cache[curve] end
  local list = {}
  for _, p in ipairs(cs().olm[curve] or {}) do
    local s = mx.session_unpickle(pkey, p)
    if s then list[#list + 1] = s end
  end
  olm_cache[curve] = list
  return list
end

local function save_olm(curve)
  local t = {}
  for i, s in ipairs(olm_sessions(curve)) do if i <= 5 then t[#t + 1] = s:pickle(pkey) end end
  cs().olm[curve] = t
  store.save("crypto")
end

local function add_olm(curve, s)
  table.insert(olm_sessions(curve), 1, s)
  save_olm(curve)
end

-- claim one-time keys for devices without a session, then call cb
local function ensure_olm(devs, cb, force)
  local claim, n = {}, 0
  for _, d in ipairs(devs) do
    if force or #olm_sessions(d.curve) == 0 then
      claim[d.user] = claim[d.user] or {}
      claim[d.user][d.id] = "signed_curve25519"
      n = n + 1
    end
  end
  if n == 0 then cb() return end
  api.call("POST", "/_matrix/client/v3/keys/claim", { one_time_keys = claim, timeout = 10000 }, function(ok, data)
    if ok then
      for _, d in ipairs(devs) do
        local keys = data.one_time_keys and data.one_time_keys[d.user] and data.one_time_keys[d.user][d.id]
        for kid, ko in pairs(keys or {}) do
          if type(ko) == "table" and C.verify_signature(ko, d.user, "ed25519:" .. d.id, d.ed) then
            local s = mx.session_outbound(acct, d.curve, ko.key)
            if s then add_olm(d.curve, s) end
          else C.log("bad one-time key signature from", d.user, d.id, kid) end
        end
      end
    end
    cb()
  end)
end

local function olm_encrypt(d, typ, content)
  local s = olm_sessions(d.curve)[1]
  if not s then return nil end
  local payload = mx.tojson{ type = typ, content = content, sender = me, sender_device = my_device,
    keys = { ed25519 = ident.ed25519 }, recipient = d.user, recipient_keys = { ed25519 = d.ed } }
  local t, body = s:encrypt(payload)
  save_olm(d.curve)
  return { algorithm = OLM, sender_key = ident.curve25519, ciphertext = { [d.curve] = { type = t, body = body } } }
end

-- send an event to devices over Olm: devs = { {user, id, curve, ed}, ... }
function C.send_encrypted_to_devices(devs, typ, content, cb, new_session)
  ensure_olm(devs, function()
    local msgs, n = {}, 0
    for _, d in ipairs(devs) do
      local enc = olm_encrypt(d, typ, content)
      if enc then
        msgs[d.user] = msgs[d.user] or {}
        msgs[d.user][d.id] = enc
        n = n + 1
      end
    end
    if n == 0 then if cb then cb(false, "no device could receive it") end return end
    api.call("PUT", "/_matrix/client/v3/sendToDevice/m.room.encrypted/" .. api.urlencode(txn()), { messages = msgs },
      function(ok, err) if cb then cb(ok, err, n) end end)
  end, new_session)
end

-- A device sent us an Olm message we cannot read (its session with us is broken, e.g. it
-- used a one-time key we no longer have): start a fresh session and send m.dummy, so its
-- next messages (room keys) use the new one. At most once an hour per device.
local function unwedge(user, sender_key)
  local now = gx.time.now()
  cs().unwedged = cs().unwedged or {}
  local last = cs().unwedged[sender_key]
  if last and now - last < 3600 then return end
  cs().unwedged[sender_key] = now
  store.save("crypto")
  C.ensure_devices({ user }, function()
    for id, d in pairs(C.devices_of(user)) do
      if d.curve == sender_key then
        C.log("Olm: session with", user, id, "is broken; starting a new one")
        C.send_encrypted_to_devices({ { user = user, id = id, curve = d.curve, ed = d.ed } }, "m.dummy", {}, nil, true)
        -- and ask for the room keys we are missing again
        if C.on_session_repaired then C.on_session_repaired(user) end
        return
      end
    end
  end)
end

function C.send_to_devices(typ, msgs, cb)        -- unencrypted (verification)
  api.call("PUT", "/_matrix/client/v3/sendToDevice/" .. api.urlencode(typ) .. "/" .. api.urlencode(txn()), { messages = msgs },
    function(ok, err) if cb then cb(ok, err) end end)
end

local function device_list(user, include_me)
  local out = {}
  for id, d in pairs(C.devices_of(user)) do
    if include_me or not (user == me and id == my_device) then
      out[#out + 1] = { user = user, id = id, curve = d.curve, ed = d.ed, verified = d.cross_signed }
    end
  end
  return out
end
C.device_list = device_list

-- ---------------------------------------------------------------- Megolm: inbound

local function igs_get(sid)
  if igs_cache[sid] then return igs_cache[sid] end
  for room, sessions in pairs(cs().inbound) do
    local e = sessions[sid]
    if e then
      local s = mx.igs_unpickle(pkey, e.pickle)
      if s then igs_cache[sid] = s; return s, e, room end
    end
  end
end

local function igs_entry(room, sid) return cs().inbound[room] and cs().inbound[room][sid] end

local function add_inbound(room, sid, s, sender_key, sender_ed, forwarded)
  local old = igs_entry(room, sid)
  if old then
    local cur = igs_get(sid)
    if cur and cur:first_known_index() <= s:first_known_index() then return false end    -- keep the better one
  end
  cs().inbound[room] = cs().inbound[room] or {}
  cs().inbound[room][sid] = { pickle = s:pickle(pkey), sender_key = sender_key, ed = sender_ed, forwarded = forwarded or nil }
  igs_cache[sid] = s
  store.save("crypto")
  local w = waiting_keys[sid]
  waiting_keys[sid] = nil
  if C.on_room_key then C.on_room_key(room, sid) end
  if w then for _, f in ipairs(w) do f() end end
  return true
end

-- decrypt an m.room.encrypted room event -> clear event (type, content) or nil, reason
function C.decrypt_event(room, ev)
  local c = ev.content or {}
  if c.algorithm ~= MEGOLM then return nil, "unsupported encryption" end
  local s, e = igs_get(c.session_id)
  if not s then return nil, "missing_key" end
  local pt, idx = s:decrypt(c.ciphertext or "")
  if not pt then return nil, "could not decrypt: " .. tostring(idx) end
  local clear = mx.json(pt)
  if type(clear) ~= "table" or (clear.room_id and clear.room_id ~= room) then return nil, "bad payload" end
  -- replay check: one event per message index
  e = e or igs_entry(room, c.session_id) or {}
  e.seen = e.seen or {}
  local key = tostring(idx)
  if e.seen[key] and e.seen[key] ~= ev.event_id then return nil, "replayed message" end
  if ev.event_id then e.seen[key] = ev.event_id end
  return { type = clear.type, content = clear.content or {}, sender_key = c.sender_key,
           verified_sender = e.ed ~= nil, forwarded = e.forwarded }
end

function C.wait_for_key(sid, fn)
  waiting_keys[sid] = waiting_keys[sid] or {}
  table.insert(waiting_keys[sid], fn)
end

-- ask our other devices for a key we do not have
function C.request_key(room, sender_key, sid, sender)
  if cs().requested[sid] then return end
  cs().requested[sid] = gx.time.now()
  store.save("crypto")
  local msgs = {}
  local req = { action = "request", requesting_device_id = my_device, request_id = txn(),
    body = { algorithm = MEGOLM, room_id = room, sender_key = sender_key, session_id = sid } }
  msgs[me] = { ["*"] = req }
  -- and the device that sent it, which answers if it shared the key with us before
  if sender and sender ~= me then
    for id, d in pairs(C.devices_of(sender)) do
      if d.curve == sender_key then msgs[sender] = { [id] = req } end
    end
  end
  C.send_to_devices("m.room_key_request", msgs)
  if C.backup_key() then C.restore_backup_session(room, sid) end
end

-- ---------------------------------------------------------------- Megolm: outbound

local function ogs_for(room)
  if ogs_cache[room] then return ogs_cache[room], cs().outbound[room] end
  local e = cs().outbound[room]
  if e then
    local s = mx.ogs_unpickle(pkey, e.pickle)
    if s then ogs_cache[room] = s; return s, e end
  end
end

local function new_outbound(room)
  local s = mx.ogs_new()
  local e = { created = gx.time.now(), count = 0, shared = {} }
  e.pickle = s:pickle(pkey)
  cs().outbound[room] = e
  ogs_cache[room] = s
  -- our own copy, to read our own messages
  add_inbound(room, s:id(), mx.igs_new(s:session_key()), ident.curve25519, ident.ed25519)
  store.save("crypto")
  return s, e
end

function C.discard_outbound(room)
  cs().outbound[room] = nil
  ogs_cache[room] = nil
  store.save("crypto")
end

-- encrypt content for a room whose members are user ids; cb(ok, encrypted_content | err)
function C.encrypt_for_room(room, members, typ, content, cb, settings)
  C.ensure_devices(members, function()
    local s, e = ogs_for(room)
    local max_msgs = settings and settings.rotation_period_msgs or 100
    local max_age = (settings and settings.rotation_period_ms or 604800000) // 1000
    if s then
      -- rotate when someone left, after too many messages or too long
      local member_set = {}
      for _, u in ipairs(members) do member_set[u] = true end
      for u in pairs(e.shared) do if not member_set[u] then s = nil break end end
      if s and (e.count >= max_msgs or gx.time.now() - (e.created or 0) > max_age) then s = nil end
    end
    if not s then s, e = new_outbound(room) end
    -- share the key with every device that does not have it yet
    local need = {}
    for _, u in ipairs(members) do
      for _, d in ipairs(device_list(u)) do
        if not (e.shared[u] and e.shared[u][d.id]) then need[#need + 1] = d end
      end
    end
    local function finish()
      local payload = mx.tojson{ type = typ, content = content, room_id = room }
      local ct = s:encrypt(payload)
      e.count = (e.count or 0) + 1
      e.pickle = s:pickle(pkey)
      store.save("crypto")
      cb(true, { algorithm = MEGOLM, sender_key = ident.curve25519, ciphertext = ct, session_id = s:id(), device_id = my_device })
    end
    if #need == 0 then finish() return end
    local key = { algorithm = MEGOLM, room_id = room, session_id = s:id(), session_key = s:session_key() }
    C.send_encrypted_to_devices(need, "m.room_key", key, function(ok)
      if ok then
        for _, d in ipairs(need) do
          e.shared[d.user] = e.shared[d.user] or {}
          e.shared[d.user][d.id] = true
        end
      end
      finish()
    end)
  end)
end

-- ---------------------------------------------------------------- to-device

local reshare     -- below

local function handle_decrypted(payload, sender, sender_key)
  local t, c = payload.type, payload.content or {}
  if t == "m.room_key" and c.algorithm == MEGOLM then
    local s = mx.igs_new(c.session_key or "")
    if s and s:id() == c.session_id then
      add_inbound(c.room_id, c.session_id, s, sender_key, payload.keys and payload.keys.ed25519)
      C.log("room key for", c.room_id, "from", sender)
    end
  elseif t == "m.forwarded_room_key" and c.algorithm == MEGOLM then
    -- from our own devices, or the original sender re-sending its own session
    if sender == me or c.sender_key == sender_key then
      local s = mx.igs_new(c.session_key or "", true)
      if s and s:id() == c.session_id then
        add_inbound(c.room_id, c.session_id, s, c.sender_key, c.sender_claimed_ed25519_key, true)
        C.log("forwarded key for", c.room_id)
      end
    end
  elseif t == "m.secret.send" then
    if sender == me and C.on_secret then C.on_secret(c.request_id, c.secret) end
  elseif t and t:match("^m%.key%.verification%.") then
    if C.on_verification then C.on_verification(t, c, sender) end
  elseif t == "m.dummy" then
    reshare(sender, sender_key)
  end
end

local function decrypt_olm(ev)
  local c = ev.content or {}
  if c.algorithm ~= OLM then return end
  local mine = c.ciphertext and c.ciphertext[ident.curve25519]
  if not mine then return end
  local sender_key = c.sender_key
  local plain
  for _, s in ipairs(olm_sessions(sender_key)) do
    if mine.type == 1 or s:matches_inbound(mine.body, sender_key) then
      plain = s:decrypt(mine.type, mine.body)
      if plain then save_olm(sender_key) break end
    end
  end
  if not plain and mine.type == 0 then
    local s, err = mx.session_inbound(acct, mine.body, sender_key)
    if s then
      plain = s:decrypt(0, mine.body)
      if plain then
        acct:remove_one_time_keys(s)
        save_account()
        add_olm(sender_key, s)
      end
    else C.log("Olm: cannot start a session with", ev.sender, tostring(err)) end
  end
  if not plain then
    C.log("Olm: undecryptable message from", ev.sender)
    unwedge(ev.sender, sender_key)
    return
  end
  local payload = mx.json(plain)
  if type(payload) ~= "table" then return end
  if payload.recipient ~= me or not payload.recipient_keys or payload.recipient_keys.ed25519 ~= ident.ed25519 then
    C.log("Olm: message not meant for this device") return
  end
  if payload.sender ~= ev.sender then return end
  -- the claimed signing key must match the device we know
  for _, d in pairs(C.devices_of(ev.sender)) do
    if d.curve == sender_key and payload.keys and payload.keys.ed25519 ~= d.ed then C.log("Olm: sender key mismatch") return end
  end
  handle_decrypted(payload, ev.sender, sender_key)
end

-- answer our own verified devices that ask for a room key
-- send a room key we hold (from its first known message) to one device
local function forward_key(room, sid, user, dev_id, d)
  local s = igs_get(sid)
  if not s then return end
  local e = igs_entry(room, sid) or {}
  local content = { algorithm = MEGOLM, room_id = room, sender_key = e.sender_key or ident.curve25519,
    session_id = sid, session_key = s:export(), sender_claimed_ed25519_key = e.ed or ident.ed25519,
    forwarding_curve25519_key_chain = mx.array({}) }
  C.send_encrypted_to_devices({ { user = user, id = dev_id, curve = d.curve, ed = d.ed } }, "m.forwarded_room_key", content)
end

-- did we give this device our outbound session `sid` in `room`?
local function shared_with(room, sid, user, dev_id)
  local e = cs().outbound[room]
  if not e or not e.shared[user] or not e.shared[user][dev_id] then return false end
  local s = ogs_for(room)
  return s ~= nil and s:id() == sid
end

-- answer key requests: from our own verified devices (any key we hold), and from other
-- people's devices for our own sessions that we had shared with that device anyway
local function answer_key_request(ev)
  local c = ev.content or {}
  if c.action ~= "request" or (ev.sender == me and c.requesting_device_id == my_device) then return end
  local b = c.body or {}
  if not b.room_id or not b.session_id then return end
  local function go()
    local d = C.devices_of(ev.sender)[c.requesting_device_id]
    if not d then return end
    if ev.sender == me then
      if d.cross_signed then forward_key(b.room_id, b.session_id, me, c.requesting_device_id, d) end
    elseif b.sender_key == ident.curve25519 and shared_with(b.room_id, b.session_id, ev.sender, c.requesting_device_id) then
      forward_key(b.room_id, b.session_id, ev.sender, c.requesting_device_id, d)
    end
  end
  if C.devices_of(ev.sender)[c.requesting_device_id] then go() else C.ensure_devices({ ev.sender }, go) end
end

-- a device repaired its broken Olm session with us (m.dummy over a new session): give it
-- again the room keys of ours it should have
function reshare(user, sender_key)
  for room, e in pairs(cs().outbound) do
    for dev_id in pairs(e.shared[user] or {}) do
      local d = C.devices_of(user)[dev_id]
      local s = ogs_for(room)
      if d and d.curve == sender_key and s then forward_key(room, s:id(), user, dev_id, d) end
    end
  end
end

function C.on_to_device(events)
  for _, ev in ipairs(events or {}) do
    if ev.type == "m.room.encrypted" then decrypt_olm(ev)
    elseif ev.type == "m.room_key_request" then answer_key_request(ev)
    elseif ev.type and ev.type:match("^m%.key%.verification%.") then
      if C.on_verification then C.on_verification(ev.type, ev.content or {}, ev.sender) end
    end
  end
end

function C.on_sync(resp)
  local counts = resp.device_one_time_keys_count or {}
  local n = counts.signed_curve25519 or 0
  local fb = resp.device_unused_fallback_key_types
  if fb and type(fb) == "table" then
    local has = false
    for _, t in ipairs(fb) do if t == "signed_curve25519" then has = true end end
    if not has then cs().need_fallback = true end
  end
  if n < acct:max_one_time_keys() // 4 or cs().need_fallback or not cs().uploaded then C.upload_keys(n) end
  local dl = resp.device_lists or {}
  for _, u in ipairs(dl.changed or {}) do cs().outdated[u] = true end
  for _, u in ipairs(dl.left or {}) do cs().devices[u] = nil end
  C.on_to_device(resp.to_device and resp.to_device.events)
end

-- ---------------------------------------------------------------- secret storage (recovery key)

local function hkdf_keys(key, name)
  local k = mx.hkdf_sha256(key, ("\0"):rep(32), name, 64)
  return k:sub(1, 32), k:sub(33, 64)
end

local function strip_b64(s) return (s or ""):gsub("=+$", "") end

-- key info from account data; check that 'key' (32 bytes) is the right one
local function check_ssss_key(key, info)
  if not info.iv or not info.mac then return true end            -- old keys have no check
  local aes, hmac = hkdf_keys(key, "")
  local ct = mx.aes_ctr(aes, mx.unb64(info.iv), ("\0"):rep(32))
  return strip_b64(mx.b64(mx.hmac_sha256(hmac, ct))) == strip_b64(info.mac)
end

local function decrypt_secret(key, key_id, name, account_data)
  local ad = account_data[name]
  local enc = ad and ad.encrypted and ad.encrypted[key_id]
  if not enc then return nil end
  local aes, hmac = hkdf_keys(key, name)
  local ct = mx.unb64(enc.ciphertext)
  if strip_b64(mx.b64(mx.hmac_sha256(hmac, ct))) ~= strip_b64(enc.mac) then return nil, "bad MAC" end
  return mx.aes_ctr(aes, mx.unb64(enc.iv), ct)
end

-- recovery key ("EsTc ...") -> 32 bytes
function C.decode_recovery_key(text)
  local raw = mx.b58(text or "")
  if not raw or #raw ~= 35 or raw:byte(1) ~= 0x8B or raw:byte(2) ~= 0x01 then return nil end
  local parity = 0
  for i = 1, 35 do parity = parity ~ raw:byte(i) end
  if parity ~= 0 then return nil end
  return raw:sub(3, 34)
end

-- unlock with a recovery key or a passphrase; account_data: the user's account data
function C.unlock_secret_storage(text, account_data)
  local def = account_data["m.secret_storage.default_key"]
  local key_id = def and def.key
  if not key_id then return nil, "This account has no secure backup (secret storage) yet." end
  local info = account_data["m.secret_storage.key." .. key_id] or {}
  local key = C.decode_recovery_key(text)
  if not key and info.passphrase and info.passphrase.algorithm == "m.pbkdf2" then
    key = mx.pbkdf2(text, info.passphrase.salt, info.passphrase.iterations, (info.passphrase.bits or 256) // 8)
  end
  if not key then return nil, "That is not a valid recovery key." end
  if not check_ssss_key(key, info) then return nil, "Wrong recovery key or passphrase." end
  local got = {}
  for _, name in ipairs({ "m.cross_signing.master", "m.cross_signing.self_signing", "m.cross_signing.user_signing", "m.megolm_backup.v1" }) do
    local s = decrypt_secret(key, key_id, name, account_data)
    if s then cs().secrets[name] = s; got[#got + 1] = name end
  end
  store.save("crypto", true)
  return got
end

function C.secret(name) return cs().secrets[name] end
function C.store_secret(name, value) cs().secrets[name] = value; store.save("crypto", true) end

-- ---------------------------------------------------------------- cross-signing

-- sign this device with our self-signing key (from secret storage or another device)
function C.cross_sign_self(cb)
  local seed = C.secret("m.cross_signing.self_signing")
  if not seed then if cb then cb(false, "no self-signing key") end return end
  local signer, pub = mx.pk_signing(mx.unb64(seed))
  if not signer then if cb then cb(false, "bad self-signing key") end return end
  C.query({ me }, function()
    local cross = cs().cross[me] or {}
    if cross.self_signing and cross.self_signing ~= pub then if cb then cb(false, "the self-signing key does not match the account") end return end
    local dk = device_keys()
    local sig = signer:sign(signable(dk))
    dk.signatures[me]["ed25519:" .. pub] = sig
    api.call("POST", "/_matrix/client/v3/keys/signatures/upload", { [me] = { [my_device] = dk } }, function(ok, data)
      if ok and data.failures and next(data.failures) then ok = false; data = "the server refused the signature" end
      if ok then cs().cross_signed = true; store.save("crypto", true); C.query({ me }) end
      if cb then cb(ok, data) end
    end)
  end)
end

-- sign another of our devices (after verifying it with emoji)
function C.cross_sign_device(device_id, cb)
  local seed = C.secret("m.cross_signing.self_signing")
  local d = C.devices_of(me)[device_id]
  if not seed or not d or not d.raw then if cb then cb(false) end return end
  local signer, pub = mx.pk_signing(mx.unb64(seed))
  local dk = deepcopy(d.raw)
  local sig = signer:sign(signable(dk))
  local body = { [me] = { [device_id] = { user_id = me, device_id = device_id, algorithms = dk.algorithms, keys = dk.keys,
                                          signatures = { [me] = { ["ed25519:" .. pub] = sig } } } } }
  api.call("POST", "/_matrix/client/v3/keys/signatures/upload", body, function(ok) if cb then cb(ok) end end)
end

function C.is_verified() return cs().cross_signed == true or (C.devices_of(me)[my_device] or {}).cross_signed == true end
function C.master_key() return (cs().cross[me] or {}).master end

-- ---------------------------------------------------------------- key backup

function C.backup_key()
  local k = C.secret("m.megolm_backup.v1")
  return k and mx.unb64(k)
end

local function restore_sessions(rooms, version_info)
  local key = C.backup_key()
  if not key then return 0 end
  local pkd = mx.pk_decryption(key)
  if not pkd then return 0 end
  local n = 0
  for room, r in pairs(rooms or {}) do
    for sid, sd in pairs(r.sessions or {}) do
      local d = sd.session_data or {}
      local pt = pkd:decrypt(d.ephemeral or "", d.mac or "", d.ciphertext or "")
      local s = pt and mx.json(pt)
      if type(s) == "table" and s.session_key then
        local igs = mx.igs_new(s.session_key, true)
        if igs and igs:id() == sid then
          if add_inbound(room, sid, igs, s.sender_key, s.sender_claimed_keys and s.sender_claimed_keys.ed25519, true) then n = n + 1 end
        end
      end
    end
  end
  return n
end

function C.restore_backup(cb)
  if not C.backup_key() then cb(false, "Unlock with your recovery key first.") return end
  api.call("GET", "/_matrix/client/v3/room_keys/version", nil, function(ok, v)
    if not ok then cb(false, "No key backup on the server.") return end
    local key = C.backup_key()
    local _, pub = mx.pk_decryption(key)
    if v.auth_data and v.auth_data.public_key and pub ~= v.auth_data.public_key:gsub("=+$", "") then
      cb(false, "The backup key does not match the backup on the server.") return
    end
    cs().backup_version = v.version
    api.call("GET", "/_matrix/client/v3/room_keys/keys", nil, function(ok2, data)
      if not ok2 then cb(false, tostring(data)) return end
      local n = restore_sessions(data.rooms, v)
      store.save("crypto", true)
      cb(true, n)
    end, { query = { version = v.version }, timeout = 180000 })
  end)
end

function C.restore_backup_session(room, sid)
  local version = cs().backup_version
  if not version then return end
  api.call("GET", "/_matrix/client/v3/room_keys/keys/" .. api.urlencode(room) .. "/" .. api.urlencode(sid), nil,
    function(ok, data)
      if ok then restore_sessions({ [room] = { sessions = { [sid] = data } } }) end
    end, { query = { version = version } })
end

-- ---------------------------------------------------------------- secret sharing (after verifying another device)

local secret_requests = {}
function C.request_secrets(device_id)
  local names = { "m.cross_signing.master", "m.cross_signing.self_signing", "m.cross_signing.user_signing", "m.megolm_backup.v1" }
  local msgs = { [me] = {} }
  for _, name in ipairs(names) do
    local id = txn()
    secret_requests[id] = name
    msgs[me][device_id] = { name = name, action = "request", requesting_device_id = my_device, request_id = id }
    C.send_to_devices("m.secret.request", msgs)
    msgs = { [me] = {} }
  end
end

function C.secret_for_request(request_id) return secret_requests[request_id] end

function C.stats()
  local rooms, sessions = 0, 0
  for _, r in pairs(cs().inbound) do rooms = rooms + 1; for _ in pairs(r) do sessions = sessions + 1 end end
  return { rooms = rooms, sessions = sessions }
end

return C
