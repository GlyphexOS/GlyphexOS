--[[
Lectern: hyphenation with Liang's algorithm (the one TeX uses) and the
American English patterns in hyph/ (see hyph/README).

hyph.points(word) -> list of byte positions after which the word may be
broken, or nil. Only plain letter words of 6+ letters are hyphenated, with
at least 2 letters before and 3 after a break (the patterns' own minimums).
]]

local M = {}
local patterns, exceptions
local LEFT, RIGHT = 2, 3
local cache = setmetatable({}, { __mode = "k" })

local function load()
  patterns, exceptions = {}, {}
  local data = gx.package.read("hyph/en-us.pat.txt")
  if data then
    for pat in data:gmatch("%S+") do
      local letters = pat:gsub("%d", "")
      local points = {}
      local i = 0
      for ch in (pat .. " "):gmatch(".") do
        if ch:match("%d") then points[i] = tonumber(ch)
        else i = i + 1 end
      end
      -- points[k] = value before letter k+1 (k = 0 .. #letters)
      local arr = {}
      for k = 0, #letters do arr[k] = points[k] or 0 end
      patterns[letters] = arr
    end
  end
  local ex = gx.package.read("hyph/en-us.hyp.txt")
  if ex then
    for w in ex:gmatch("%S+") do
      local plain = w:gsub("%-", "")
      local pts, pos = {}, 0
      for part in w:gmatch("[^%-]+") do
        pos = pos + #part
        pts[#pts + 1] = pos
      end
      pts[#pts] = nil
      exceptions[plain:lower()] = pts
    end
  end
end

local memo = {}
local memo_n = 0

function M.points(word)
  if #word < 6 or #word > 40 or word:find("[^%a]") then return nil end
  if not patterns then load() end
  local w = word:lower()
  local m = memo[w]
  if m ~= nil then return m or nil end
  local ex = exceptions[w]
  if ex then memo[w] = ex; return ex end
  local s = "." .. w .. "."
  local n = #s
  local val = {}
  for i = 0, n do val[i] = 0 end
  for i = 1, n do
    for j = i, math.min(n, i + 8) do
      local p = patterns[s:sub(i, j)]
      if p then
        for k = 0, j - i + 1 do
          local v = p[k]
          if v and v > val[i + k - 1] then val[i + k - 1] = v end
        end
      end
    end
  end
  -- val[i] is the value between s[i] and s[i+1]; word letter k = s[k+1]
  local out = {}
  for k = LEFT, #w - RIGHT do
    if val[k + 1] % 2 == 1 then out[#out + 1] = k end
  end
  if memo_n > 20000 then memo = {}; memo_n = 0 end
  memo[w] = #out > 0 and out or false
  memo_n = memo_n + 1
  return #out > 0 and out or nil
end

return M
