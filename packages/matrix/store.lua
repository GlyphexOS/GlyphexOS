--[[
Matrix client: what is kept on the card (in the app's private data folder,
/home/reader/.local/share/org.glyphex.matrix):

  session.json   homeserver, user id, device id, access token, sync token,
                 settings
  crypto.json    the Olm account, Olm and Megolm sessions (each pickled =
                 encrypted with the pickle key), device lists, cross-signing
                 keys, verification state
  rooms.json     a cache of the room list and the last messages of each
                 room (so the app opens instantly; /sync fills in the rest)
  pickle.key     a random key that encrypts the pickles

Writes are atomic (a .tmp file renamed over the old one) and batched.
]]

local mx = require("matrix")
local store = {}

local function read_json(name)
  local t = gx.fs.read(name)
  if not t or t == "" then return nil end
  local v = mx.json(t)
  return type(v) == "table" and v or nil
end

local function write_json(name, value)
  local text = mx.tojson(value)
  gx.fs.write(name .. ".tmp", text)
  if gx.files and gx.files.rename then
    local full = "/home/reader/.local/share/org.glyphex.matrix/"
    gx.fs.remove(full .. name)
    gx.files.rename(full .. name .. ".tmp", full .. name)
  else
    gx.fs.write(name, text)
  end
end

function store.pickle_key()
  local k = gx.fs.read("pickle.key")
  if not k or #k < 32 then
    k = mx.b64(mx.random(32))
    gx.fs.write("pickle.key", k)
  end
  return k
end

store.session = read_json("session.json") or {}
store.crypto = read_json("crypto.json") or {}
store.rooms = read_json("rooms.json") or {}

local dirty = {}
function store.save(which, now)
  dirty[which] = true
  if now then store.flush() end
end

function store.flush()
  if dirty.session then write_json("session.json", store.session) end
  if dirty.crypto then write_json("crypto.json", store.crypto) end
  if dirty.rooms then write_json("rooms.json", store.rooms) end
  dirty = {}
end

function store.wipe()
  for _, n in ipairs({ "session.json", "crypto.json", "rooms.json", "pickle.key" }) do gx.fs.remove(n) end
  store.session, store.crypto, store.rooms = {}, {}, {}
  dirty = {}
end

return store
