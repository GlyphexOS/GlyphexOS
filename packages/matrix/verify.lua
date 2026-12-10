--[[
Matrix client: verifying this device with another of your devices, by
comparing emoji (SAS, m.sas.v1 over to-device messages; Matrix spec
"Key verification framework" and "Short Authentication String").

  V.start()                  ask every other device of ours to verify (request)
  V.accept_request()         answer an incoming request (ready)
  V.confirm(match)           the user compared the emoji: they match / not
  V.cancel(reason)
  V.state                    nil | "requested" | "incoming" | "ready" | "started"
                             | "keys" (emoji shown) | "confirmed" | "done" | "cancelled"
  V.emoji, V.decimal         the short authentication string
  V.on_change                fn() - the UI redraws
  V.on_done                  fn(device_id) - verified: cross-sign it, request secrets

E Ink has no colour emoji font: the emoji are shown with their names (the
names are part of the spec, every client shows them).
]]

local mx = require("matrix")
local crypto = require("crypto")

local V = { state = nil }
local me, my_device

local EMOJI = { "Dog", "Cat", "Lion", "Horse", "Unicorn", "Pig", "Elephant", "Rabbit", "Panda", "Rooster", "Penguin",
  "Turtle", "Fish", "Octopus", "Butterfly", "Flower", "Tree", "Cactus", "Mushroom", "Globe", "Moon", "Cloud", "Fire",
  "Banana", "Apple", "Strawberry", "Corn", "Pizza", "Cake", "Heart", "Smiley", "Robot", "Hat", "Glasses", "Spanner",
  "Santa", "Thumbs Up", "Umbrella", "Hourglass", "Clock", "Gift", "Light Bulb", "Book", "Pencil", "Paperclip",
  "Scissors", "Lock", "Key", "Hammer", "Telephone", "Flag", "Train", "Bicycle", "Aeroplane", "Rocket", "Trophy", "Ball",
  "Guitar", "Trumpet", "Bell", "Anchor", "Headphones", "Folder", "Pin" }
V.EMOJI_NAMES = EMOJI

local t = {}          -- the current transaction

local function changed() if V.on_change then V.on_change() end end

local function send(typ, content, device)
  content.transaction_id = t.id
  local msgs = { [me] = {} }
  if device then msgs[me][device] = content
  else for _, d in ipairs(crypto.device_list(me)) do msgs[me][d.id] = content end end
  crypto.send_to_devices(typ, msgs)
end

function V.init(user, device) me, my_device = user, device end

function V.cancel(reason, code)
  if t.id and V.state ~= "done" then send("m.key.verification.cancel", { code = code or "m.user", reason = reason or "Cancelled" }, t.device) end
  V.state = "cancelled"
  V.reason = reason
  t = {}
  changed()
end

function V.start()
  local others = crypto.device_list(me)
  if #others == 0 then return nil, "You have no other device signed in to this account." end
  t = { id = mx.b64(mx.random(12), false, true), we_requested = true }
  V.state = "requested"
  V.reason = nil
  V.emoji, V.decimal = nil, nil
  send("m.key.verification.request", { from_device = my_device, methods = { "m.sas.v1" }, timestamp = math.floor(gx.time.now() * 1000) })
  changed()
  return true
end

function V.accept_request()
  if V.state ~= "incoming" then return end
  send("m.key.verification.ready", { from_device = my_device, methods = { "m.sas.v1" } }, t.device)
  V.state = "ready"
  changed()
end

local function send_start()
  t.sas = mx.sas_new()
  t.start = { from_device = my_device, method = "m.sas.v1", key_agreement_protocols = { "curve25519-hkdf-sha256" },
    hashes = { "sha256" }, message_authentication_codes = { "hkdf-hmac-sha256.v2", "hkdf-hmac-sha256" },
    short_authentication_string = { "decimal", "emoji" }, transaction_id = t.id }
  t.we_started = true
  send("m.key.verification.start", t.start, t.device)
  V.state = "started"
  changed()
end

local function compute_sas()
  local s_user, s_dev, s_key, a_user, a_dev, a_key
  if t.we_started then
    s_user, s_dev, s_key = me, my_device, t.sas:pubkey()
    a_user, a_dev, a_key = me, t.device, t.their_key
  else
    s_user, s_dev, s_key = me, t.device, t.their_key
    a_user, a_dev, a_key = me, my_device, t.sas:pubkey()
  end
  local info = "MATRIX_KEY_VERIFICATION_SAS|" .. s_user .. "|" .. s_dev .. "|" .. s_key .. "|" .. a_user .. "|" .. a_dev ..
               "|" .. a_key .. "|" .. t.id
  local b = t.sas:bytes(info, 6)
  local bits = 0
  for i = 1, 6 do bits = bits * 256 + b:byte(i) end
  V.emoji = {}
  for i = 0, 6 do
    local idx = (bits >> (48 - 6 * (i + 1))) & 63
    V.emoji[#V.emoji + 1] = EMOJI[idx + 1]
  end
  local b1, b2, b3, b4, b5 = b:byte(1, 5)
  V.decimal = { ((b1 << 5) | (b2 >> 3)) + 1000, (((b2 & 7) << 10) | (b3 << 2) | (b4 >> 6)) + 1000, (((b4 & 63) << 7) | (b5 >> 1)) + 1000 }
  V.state = "keys"
  changed()
end

local function mac_of(input, info) return t.sas:mac(input, info, t.mac_method == "hkdf-hmac-sha256") end

local function send_mac()
  local base = "MATRIX_KEY_VERIFICATION_MAC" .. me .. my_device .. me .. t.device .. t.id
  local keys = { ["ed25519:" .. my_device] = crypto.identity().ed25519 }
  local master = crypto.master_key()
  if master then keys["ed25519:" .. master] = master end
  local mac, ids = {}, {}
  for kid, key in pairs(keys) do mac[kid] = mac_of(key, base .. kid); ids[#ids + 1] = kid end
  table.sort(ids)
  send("m.key.verification.mac", { mac = mac, keys = mac_of(table.concat(ids, ","), base .. "KEY_IDS") }, t.device)
  t.mac_sent = true
end

local function check_their_mac()
  local c = t.their_mac
  if not c then return end
  local base = "MATRIX_KEY_VERIFICATION_MAC" .. me .. t.device .. me .. my_device .. t.id
  local ids = {}
  for kid in pairs(c.mac or {}) do ids[#ids + 1] = kid end
  table.sort(ids)
  if mac_of(table.concat(ids, ","), base .. "KEY_IDS") ~= c.keys then V.cancel("The key list did not match", "m.key_mismatch") return false end
  local dev = crypto.devices_of(me)[t.device]
  for kid, m in pairs(c.mac or {}) do
    local key
    local id = kid:match("^ed25519:(.+)$")
    if id == t.device then key = dev and dev.ed
    elseif id == crypto.master_key() then key = crypto.master_key() end
    if key and mac_of(key, base .. kid) ~= m then V.cancel("A key did not match", "m.key_mismatch") return false end
  end
  return true
end

local function finish_if_ready()
  if t.mac_sent and t.their_mac and V.state == "confirmed" then
    if check_their_mac() then
      send("m.key.verification.done", {}, t.device)
      V.state = "done"
      local dev = t.device
      changed()
      if V.on_done then V.on_done(dev) end
    end
  end
end

function V.confirm(match)
  if V.state ~= "keys" then return end
  if not match then V.cancel("The emoji did not match", "m.mismatched_sas") return end
  V.state = "confirmed"
  send_mac()
  changed()
  finish_if_ready()
end

-- to-device verification events (from crypto.on_verification)
function V.on_event(typ, c, sender)
  if sender ~= me then return end                  -- only our own devices here
  local id = c.transaction_id
  if typ == "m.key.verification.request" then
    if c.from_device == my_device then return end
    -- the spec: ignore requests older than 10 minutes or more than 5 minutes in the future
    local age = gx.time.now() - (tonumber(c.timestamp) or 0) / 1000
    if age > 600 or age < -300 then return end
    -- busy with a verification that has started: ignore; one only asked/accepted: a newer request replaces it
    if V.state and V.state ~= "done" and V.state ~= "cancelled" and V.state ~= "incoming" and V.state ~= "ready" then return end
    if V.state == "ready" and t.we_requested then return end
    t = { id = id, device = c.from_device }
    V.state = "incoming"
    V.reason = nil
    V.emoji, V.decimal = nil, nil
    changed()
    return
  end
  if not t.id or id ~= t.id then
    -- a transaction we do not know (e.g. a request we replaced): tell the other side, so it does not wait
    if id and c.from_device and (typ == "m.key.verification.ready" or typ == "m.key.verification.start") then
      crypto.send_to_devices("m.key.verification.cancel",
        { [me] = { [c.from_device] = { transaction_id = id, code = "m.unknown_transaction", reason = "Unknown verification" } } })
    end
    return
  end
  if typ == "m.key.verification.ready" then
    if V.state ~= "requested" then return end
    t.device = c.from_device
    -- tell the other devices that this request is taken
    for _, d in ipairs(crypto.device_list(me)) do
      if d.id ~= t.device then
        local msgs = { [me] = { [d.id] = { transaction_id = t.id, code = "m.accepted", reason = "Answered by another device" } } }
        crypto.send_to_devices("m.key.verification.cancel", msgs)
      end
    end
    V.state = "ready"
    send_start()
  elseif typ == "m.key.verification.start" then
    if c.method ~= "m.sas.v1" then V.cancel("Only emoji verification is supported", "m.unknown_method") return end
    if t.we_started then
      -- both sent start: the smaller device id wins
      if (c.from_device or "") > my_device then return end
      t.we_started = false
    end
    t.device = c.from_device or t.device
    t.sas = mx.sas_new()
    local mac = "hkdf-hmac-sha256"
    for _, m in ipairs(c.message_authentication_codes or {}) do if m == "hkdf-hmac-sha256.v2" then mac = m end end
    t.mac_method = mac
    local commitment = mx.b64(mx.sha256(t.sas:pubkey() .. mx.tojson(c, true)))
    send("m.key.verification.accept", { method = "m.sas.v1", key_agreement_protocol = "curve25519-hkdf-sha256", hash = "sha256",
      message_authentication_code = mac, short_authentication_string = { "decimal", "emoji" }, commitment = commitment }, t.device)
    V.state = "started"
    changed()
  elseif typ == "m.key.verification.accept" then
    if not t.we_started then return end
    t.commitment = c.commitment
    t.mac_method = c.message_authentication_code
    send("m.key.verification.key", { key = t.sas:pubkey() }, t.device)
  elseif typ == "m.key.verification.key" then
    t.their_key = c.key
    if t.we_started then
      if mx.b64(mx.sha256(c.key .. mx.tojson(t.start, true))) ~= t.commitment then
        V.cancel("The other device's key did not match its commitment", "m.mismatched_commitment") return
      end
      t.sas:set_their_key(c.key)
    else
      t.sas:set_their_key(c.key)
      send("m.key.verification.key", { key = t.sas:pubkey() }, t.device)
    end
    compute_sas()
  elseif typ == "m.key.verification.mac" then
    t.their_mac = c
    finish_if_ready()
  elseif typ == "m.key.verification.done" then
    -- nothing more to do
  elseif typ == "m.key.verification.cancel" then
    if V.state ~= "done" then
      V.state = "cancelled"
      V.reason = c.reason or c.code
      t = {}
      changed()
    end
  end
end

function V.device() return t.device end

return V
