--[[
GlyphexOS: JSON for apps (system module, 0.9):  local json = require("json")

  json.decode(text) -> value | nil, err     objects -> tables, arrays -> tables
                                            with json.is_array(t) true, null -> json.null
  json.encode(value) -> text                tables with only 1..n keys (or marked
                                            with json.array(t)) become arrays
  json.null, json.array(t), json.is_array(t)

Strings are UTF-8; \u escapes (surrogate pairs included) are decoded.
Numbers that are whole stay integers.
]]

local json = {}
local null = setmetatable({}, { __tostring = function() return "null" end })
json.null = null
local ARRAY = setmetatable({}, { __mode = "k" })
function json.array(t) ARRAY[t] = true; return t end
function json.is_array(t) return ARRAY[t] == true end

-- ---------------------------------------------------------------- decode

local byte, sub, find, char = string.byte, string.sub, string.find, string.char

local function utf8_char(c)
  if c < 0x80 then return char(c)
  elseif c < 0x800 then return char(0xC0 | (c >> 6), 0x80 | (c & 0x3F))
  elseif c < 0x10000 then return char(0xE0 | (c >> 12), 0x80 | ((c >> 6) & 0x3F), 0x80 | (c & 0x3F))
  else return char(0xF0 | (c >> 18), 0x80 | ((c >> 12) & 0x3F), 0x80 | ((c >> 6) & 0x3F), 0x80 | (c & 0x3F)) end
end

local ESC = { ['"'] = '"', ["\\"] = "\\", ["/"] = "/", b = "\b", f = "\f", n = "\n", r = "\r", t = "\t" }

local function decode(s)
  local pos = 1
  local function err(m) error({ json = m .. " at " .. pos }) end
  local function ws() pos = find(s, "[^ \t\r\n]", pos) or #s + 1 end
  local value
  local function str()
    pos = pos + 1
    local out, n = {}, 0
    while true do
      local a, b = find(s, '["\\]', pos)
      if not a then err("unterminated string") end
      n = n + 1; out[n] = sub(s, pos, a - 1)
      if byte(s, a) == 34 then pos = a + 1; break end
      local e = sub(s, a + 1, a + 1)
      if e == "u" then
        local c = tonumber(sub(s, a + 2, a + 5), 16) or err("bad \\u escape")
        pos = a + 6
        if c >= 0xD800 and c < 0xDC00 and sub(s, pos, pos + 1) == "\\u" then
          local lo = tonumber(sub(s, pos + 2, pos + 5), 16)
          if lo and lo >= 0xDC00 and lo < 0xE000 then c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00); pos = pos + 6 end
        end
        n = n + 1; out[n] = utf8_char(c)
      else
        n = n + 1; out[n] = ESC[e] or err("bad escape")
        pos = a + 2
      end
    end
    return table.concat(out)
  end
  function value()
    ws()
    local c = sub(s, pos, pos)
    if c == "{" then
      pos = pos + 1
      local t = {}
      ws()
      if sub(s, pos, pos) == "}" then pos = pos + 1; return t end
      while true do
        ws()
        if sub(s, pos, pos) ~= '"' then err("expected a key") end
        local k = str()
        ws()
        if sub(s, pos, pos) ~= ":" then err("expected ':'") end
        pos = pos + 1
        t[k] = value()
        ws()
        local d = sub(s, pos, pos); pos = pos + 1
        if d == "}" then return t elseif d ~= "," then err("expected ',' or '}'") end
      end
    elseif c == "[" then
      pos = pos + 1
      local t = json.array({})
      ws()
      if sub(s, pos, pos) == "]" then pos = pos + 1; return t end
      local n = 0
      while true do
        n = n + 1; t[n] = value()
        ws()
        local d = sub(s, pos, pos); pos = pos + 1
        if d == "]" then return t elseif d ~= "," then err("expected ',' or ']'") end
      end
    elseif c == '"' then return str()
    elseif sub(s, pos, pos + 3) == "true" then pos = pos + 4; return true
    elseif sub(s, pos, pos + 4) == "false" then pos = pos + 5; return false
    elseif sub(s, pos, pos + 3) == "null" then pos = pos + 4; return null
    else
      local a, b = find(s, "^-?%d+%.?%d*[eE]?[-+]?%d*", pos)
      if not a then err("unexpected '" .. c .. "'") end
      local t = sub(s, a, b)
      pos = b + 1
      return math.tointeger(tonumber(t)) or tonumber(t)
    end
  end
  local v = value()
  ws()
  if pos <= #s then err("trailing text") end
  return v
end

function json.decode(s)
  if type(s) ~= "string" then return nil, "not a string" end
  local ok, v = pcall(decode, s)
  if ok then return v end
  return nil, type(v) == "table" and v.json or tostring(v)
end

-- ---------------------------------------------------------------- encode

local function quote(s)
  return '"' .. s:gsub('[%c"\\]', function(c)
    local m = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t", ["\b"] = "\\b", ["\f"] = "\\f" }
    return m[c] or string.format("\\u%04x", byte(c))
  end) .. '"'
end

local function encode(v, out)
  local t = type(v)
  if v == null or v == nil then out[#out + 1] = "null"
  elseif t == "boolean" then out[#out + 1] = v and "true" or "false"
  elseif t == "number" then
    if v ~= v or v == math.huge or v == -math.huge then out[#out + 1] = "null"
    elseif math.type(v) == "integer" then out[#out + 1] = tostring(v)
    else out[#out + 1] = string.format("%.14g", v) end
  elseif t == "string" then out[#out + 1] = quote(v)
  elseif t == "table" then
    local n, count = #v, 0
    for _ in pairs(v) do count = count + 1 end
    local is_arr = ARRAY[v] or (n > 0 and count == n)
    if is_arr then
      out[#out + 1] = "["
      for i = 1, n do if i > 1 then out[#out + 1] = "," end; encode(v[i], out) end
      out[#out + 1] = "]"
    else
      out[#out + 1] = "{"
      local first = true
      local keys = {}
      for k in pairs(v) do keys[#keys + 1] = tostring(k) end
      table.sort(keys)
      for _, k in ipairs(keys) do
        local x = v[k]
        if x == nil then x = v[tonumber(k)] end
        if not first then out[#out + 1] = "," end
        first = false
        out[#out + 1] = quote(k)
        out[#out + 1] = ":"
        encode(x, out)
      end
      out[#out + 1] = "}"
    end
  else
    error("json.encode: cannot encode a " .. t)
  end
end

function json.encode(v)
  local out = {}
  encode(v, out)
  return table.concat(out)
end

return json
