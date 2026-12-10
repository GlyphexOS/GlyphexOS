--[[
Matrix client: the client-server API over the native HTTPS worker.

  api.call(method, path, body, cb, opts)   cb(ok, data | err, status)
      path: "/_matrix/client/v3/..." (or a full URL); body: table (JSON) or
      opts.raw_body (string, opts.content_type); opts.query = { k = v }
      opts.long_poll = true for /sync; opts.raw = true returns bytes
  api.on_async(ev)                         call from ui.run's on_async
  api.mxc_url(mxc, w, h)                   thumbnail / download URL of an mxc:// URI
  api.discover(server, cb)                 .well-known: the real homeserver URL
]]

local mx = require("matrix")
local api = { hs = nil, token = nil, pending = {}, on_logout = nil }

local function urlencode(s)
  return (tostring(s):gsub("[^%w%-%._~]", function(c) return string.format("%%%02X", c:byte()) end))
end
api.urlencode = urlencode

local function query_string(q)
  if not q then return "" end
  local t = {}
  for k, v in pairs(q) do t[#t + 1] = urlencode(k) .. "=" .. urlencode(v) end
  table.sort(t)
  return #t > 0 and ("?" .. table.concat(t, "&")) or ""
end

function api.call(method, path, body, cb, opts)
  opts = opts or {}
  local url = path:match("^https?://") and path or ((api.hs or "") .. path)
  url = url .. query_string(opts.query)
  local headers = {}
  if api.token and not opts.no_auth then headers["Authorization"] = "Bearer " .. api.token end
  local data
  if opts.raw_body then
    data = opts.raw_body
    headers["Content-Type"] = opts.content_type or "application/octet-stream"
  elseif body ~= nil then
    data = mx.tojson(body)
    headers["Content-Type"] = "application/json"
  end
  local id, err = mx.request{ method = method, url = url, headers = headers, body = data, tag = opts.tag or "api",
                              timeout = opts.timeout or 60000, long_poll = opts.long_poll }
  if not id then if cb then cb(false, err or "request failed", 0) end return nil end
  api.pending[id] = { cb = cb, raw = opts.raw, path = path }
  return id
end

function api.cancel(id)
  if id and api.pending[id] then api.pending[id] = nil; mx.cancel(id) end
end

function api.on_async(ev)
  local p = api.pending[ev.id]
  if not p then return false end
  local r = mx.result(ev.id)
  if not r then return true end                     -- not finished (should not happen)
  api.pending[ev.id] = nil
  if r.error then
    if p.cb then p.cb(false, r.error, 0) end
    return true
  end
  local ok = r.status >= 200 and r.status < 300
  if p.raw then
    if p.cb then p.cb(ok, ok and r.body or ("HTTP " .. r.status), r.status, r.headers) end
    return true
  end
  local data = r.body ~= "" and mx.json(r.body) or {}
  if not ok then
    local msg = type(data) == "table" and (data.error or data.errcode) or ("HTTP " .. r.status)
    if type(data) == "table" and data.errcode == "M_UNKNOWN_TOKEN" and api.on_logout then api.on_logout(data) end
    if p.cb then p.cb(false, msg, r.status, data) end
    return true
  end
  if p.cb then p.cb(true, data or {}, r.status) end
  return true
end

-- mxc://server/id -> an HTTP URL (authenticated media, Matrix 1.11)
function api.mxc_url(mxc, w, h, method)
  local server, id = (mxc or ""):match("^mxc://([^/]+)/([^/?#]+)")
  if not server then return nil end
  if w then
    return string.format("%s/_matrix/client/v1/media/thumbnail/%s/%s?width=%d&height=%d&method=%s", api.hs, server, id,
      w, h or w, method or "crop")
  end
  return string.format("%s/_matrix/client/v1/media/download/%s/%s", api.hs, server, id)
end

-- legacy unauthenticated media (servers without Matrix 1.11)
function api.mxc_url_legacy(mxc, w, h)
  local server, id = (mxc or ""):match("^mxc://([^/]+)/([^/?#]+)")
  if not server then return nil end
  if w then return string.format("%s/_matrix/media/v3/thumbnail/%s/%s?width=%d&height=%d&method=crop", api.hs, server, id, w, h or w) end
  return string.format("%s/_matrix/media/v3/download/%s/%s", api.hs, server, id)
end

function api.discover(server, cb)
  server = server:gsub("%s", ""):gsub("/+$", "")
  if server:match("^https?://") then
    api.call("GET", server .. "/_matrix/client/versions", nil, function(ok) cb(ok and server or nil) end, { no_auth = true })
    return
  end
  local host = server
  api.call("GET", "https://" .. host .. "/.well-known/matrix/client", nil, function(ok, data)
    local base = ok and type(data) == "table" and data["m.homeserver"] and data["m.homeserver"].base_url
    base = base and base:gsub("/+$", "") or ("https://" .. host)
    api.call("GET", base .. "/_matrix/client/versions", nil, function(ok2)
      cb(ok2 and base or nil)
    end, { no_auth = true })
  end, { no_auth = true })
end

return api
