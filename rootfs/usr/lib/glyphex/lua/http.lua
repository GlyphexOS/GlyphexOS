--[[
GlyphexOS: HTTP requests with callbacks (API 8). A thin layer over gx.net:

  local http = require("http")
  http.get(url, [opts], cb(body, err, status))
  http.json(url, [opts], cb(value, err, status))      the body decoded; a status >= 400 is an error
  http.post(url, value_or_text, [opts], cb(value, err, status))   a table is sent and read as JSON
  http.save(url, path, [opts], cb(path, err), [progress(done, total)])
  http.cancel(id)                                      every call returns an id
  http.urlencode(s), http.query{ a = 1 }               "a=1", sorted
  http.resolve(base, href)                             an absolute address

  opts: headers = { name = value }, method, body, content_type, max (bytes),
        retry = n (tries again after a network error or a busy server),
        low = true (pictures and the like: everything else goes first)

ui.run hands it the network's events; nothing else to do. At most four
requests run at a time, the others wait their turn. Programs without ui.run
call http.on_async(ev) for "async" events.
]]

local http = {}
local json = require("json")

http.agent = "GlyphexOS/" .. (gx.version or "")
http.parallel = 4

local running, waiting, count, next_id = {}, {}, 0, 1
local poll

local function start(job)
  local id, err
  if job.to then id, err = gx.net.get(job.url, { to = job.to, max = job.opts.max, headers = job.opts.headers })
  else
    local h = { ["User-Agent"] = http.agent }
    for k, v in pairs(job.opts.headers or {}) do h[k] = v end
    id, err = gx.net.request{ url = job.url, method = job.opts.method, headers = h, body = job.opts.body,
                              content_type = job.opts.content_type, max = job.opts.max or (4 << 20) }
  end
  if not id then job.cb(nil, err or tr("no memory")) return end
  job.net = id
  running[id] = job
  count = count + 1
end

--- the next one to start: the first that is not marked low, else the first
local function pump()
  while #waiting > 0 do
    local at
    for i, j in ipairs(waiting) do if not j.opts.low then at = i break end end
    -- two more at a time for what somebody waits for, so a page of pictures never holds it up
    if count >= http.parallel + (at and 2 or 0) then return end
    local job = table.remove(waiting, at or 1)
    if not job.cancelled then start(job) end
  end
end

local function finish(job, st)
  running[job.net] = nil
  count = count - 1
  gx.net.forget(job.net)
  if job.cancelled then pump() return end
  local failed = st.state == "failed"
  local busy = st.status == 429 or st.status == 502 or st.status == 503
  if (failed or busy) and (job.opts.retry or 0) > 0 and package.loaded.ui then
    job.opts.retry = job.opts.retry - 1
    package.loaded.ui.after(busy and 4000 or 1500, function() waiting[#waiting + 1] = job; pump() end)
    pump()
    return
  end
  pump()
  if failed then job.cb(nil, st.error ~= "" and st.error or tr("no connection"), st.status)
  elseif job.to then job.cb(job.to)
  else job.cb(st.body or "", nil, st.status, st.headers) end
end

--- an "async" event; true if it was one of ours
function http.on_async(ev)
  if ev.key ~= "net" then return false end
  local job = running[ev.id]
  if not job then return false end
  local st = gx.net.status(ev.id) or { state = "failed", error = tr("the request was lost") }
  if st.state == "running" then return true end
  finish(job, st)
  return true
end

local function submit(job)
  job.id = next_id
  next_id = next_id + 1
  waiting[#waiting + 1] = job
  pump()
  return job.id
end

function http.get(url, opts, cb)
  if type(opts) == "function" then opts, cb = {}, opts end
  return submit{ url = url, opts = opts or {}, cb = cb }
end

local function message(v, body)
  -- what went wrong, in the server's own words when there are any
  if type(v) == "table" then
    local e = v.error or v.message or v.detail or (type(v.errors) == "table" and v.errors[1])
    if type(e) == "table" then e = e.message or e.description end
    if type(e) == "string" then return e end
  end
  return nil
end

local function decoded(cb)
  return function(body, err, status)
    if not body then return cb(nil, err, status) end
    local v, e = json.decode(body)
    if status and status >= 400 then return cb(nil, message(v) or trf("the server answered %d", status), status) end
    if v == nil then return cb(nil, e or tr("the answer is not readable"), status) end
    cb(v, nil, status)
  end
end

function http.json(url, opts, cb)
  if type(opts) == "function" then opts, cb = {}, opts end
  opts = opts or {}
  opts.headers = opts.headers or {}
  opts.headers.Accept = opts.headers.Accept or "application/json"
  return http.get(url, opts, decoded(cb))
end

function http.post(url, value, opts, cb)
  if type(opts) == "function" then opts, cb = {}, opts end
  opts = opts or {}
  opts.method = opts.method or "POST"
  opts.body = type(value) == "table" and json.encode(value) or value
  return http.json(url, opts, cb)
end

function http.save(url, path, opts, cb, progress)
  if type(opts) == "function" then opts, cb, progress = {}, opts, cb end
  local job = { url = url, opts = opts or {}, cb = cb, to = path, progress = progress }
  local id = submit(job)
  if progress and package.loaded.ui and not poll then
    local ui = package.loaded.ui
    poll = ui.every(1000, function()
      local any = false
      for net, j in pairs(running) do
        if j.progress then
          any = true
          local st = gx.net.status(net)
          if st and st.state == "running" then j.progress(st.done or 0, st.total or 0) end
        end
      end
      for _, j in ipairs(waiting) do if j.progress then any = true end end
      if not any then ui.cancel(poll); poll = nil end
    end)
  end
  return id
end

function http.cancel(id)
  for _, j in ipairs(waiting) do if j.id == id then j.cancelled = true end end
  for net, j in pairs(running) do
    if j.id == id and not j.cancelled then
      j.cancelled = true
      gx.net.cancel(net)
    end
  end
end

--- requests running or waiting
function http.busy() return count + #waiting end

function http.urlencode(s)
  return (tostring(s):gsub("[^%w%-%._~]", function(c) return ("%%%02X"):format(c:byte()) end))
end
function http.query(t)
  local keys, out = {}, {}
  for k in pairs(t) do keys[#keys + 1] = k end
  table.sort(keys)
  for _, k in ipairs(keys) do out[#out + 1] = http.urlencode(k) .. "=" .. http.urlencode(t[k]) end
  return table.concat(out, "&")
end

--- href as seen from the page at base
function http.resolve(base, href)
  if not href or href == "" then return base end
  if href:match("^%a[%w+.-]*:") then return href end
  local scheme, host, path = (base or ""):match("^(%a+)://([^/?#]+)([^?#]*)")
  if not scheme then return href end
  if href:sub(1, 2) == "//" then return scheme .. ":" .. href end
  if href:sub(1, 1) == "/" then return scheme .. "://" .. host .. href end
  if href:sub(1, 1) == "?" then return scheme .. "://" .. host .. path .. href end
  local parts = {}
  for p in (path:match("^(.*/)") or "/"):gmatch("[^/]+") do parts[#parts + 1] = p end
  local tail = href:match("[?#].*$") or ""
  local rel = href:gsub("[?#].*$", "")
  for p in rel:gmatch("[^/]+") do
    if p == ".." then table.remove(parts) elseif p ~= "." then parts[#parts + 1] = p end
  end
  return scheme .. "://" .. host .. "/" .. table.concat(parts, "/") .. (rel:sub(-1) == "/" and #parts > 0 and "/" or "") .. tail
end

return http
