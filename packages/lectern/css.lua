--[[
Lectern: a small CSS engine for book stylesheets.

Supports what ebooks actually use: type, class, id and universal selectors,
compound selectors (p.first, h1#title), descendant and child combinators,
selector lists, :first-child, specificity and source order, !important, and
inline style="" attributes. Properties are kept as strings; typeset.lua
interprets the ones it understands. @-rules (media, font-face, page) are
skipped. Everything else (pseudo-elements, attribute selectors) simply does
not match.
]]

local M = {}

local function trim(s) return (s:gsub("^%s+", ""):gsub("%s+$", "")) end

-- "a:b; c:d" -> { a = "b", c = "d" }, plus a set of !important keys
function M.parse_decls(s, out, imp)
  out = out or {}
  for decl in s:gmatch("[^;]+") do
    local k, v = decl:match("^%s*([%w%-]+)%s*:%s*(.-)%s*$")
    if k then
      k = k:lower()
      local important = false
      if v:find("!%s*important") then v = trim(v:gsub("!%s*important", "")); important = true end
      if important or not (imp and imp[k]) then
        out[k] = v
        if imp and important then imp[k] = true end
      end
    end
  end
  return out
end

-- One compound selector: { tag =, id =, classes = {..}, first_child = bool }
local function parse_compound(s)
  local c = { classes = {} }
  if s:find("%[") or s:find("::") then return nil end            -- not supported
  s = s:gsub(":first%-child", function() c.first_child = true; return "" end)
  if s:find(":") then
    -- other pseudo-classes (:hover, :link, :not ...) never match a printed page,
    -- except :first-of-type, treated like :first-child
    if s:find(":first%-of%-type") then c.first_child = true; s = s:gsub(":first%-of%-type", "")
    else return nil end
  end
  local tag = s:match("^([%w%-_]+)")
  if tag and tag ~= "" then c.tag = tag:lower() end
  for id in s:gmatch("#([%w%-_]+)") do c.id = id end
  for cl in s:gmatch("%.([%w%-_]+)") do c.classes[#c.classes + 1] = cl end
  return c
end

-- "div.x > p span" -> { {compound, comb}, ... } right to left, plus specificity
local function parse_selector(sel)
  sel = trim(sel)
  if sel == "" then return nil end
  local parts = {}
  sel = sel:gsub("%s*>%s*", " > ")
  local list = {}
  for tok in sel:gmatch("%S+") do list[#list + 1] = tok end
  local spec = 0
  local pending = " "
  for _, tok in ipairs(list) do
    if tok == ">" then pending = ">"
    else
      local c = parse_compound(tok == "*" and "" or tok)
      if not c then return nil end
      c.comb = pending
      pending = " "
      parts[#parts + 1] = c
      spec = spec + (c.id and 10000 or 0) + #c.classes * 100 + (c.first_child and 100 or 0) + (c.tag and 1 or 0)
    end
  end
  -- reverse: rightmost first
  local r = {}
  for i = #parts, 1, -1 do r[#r + 1] = parts[i] end
  return r, spec
end

--[[ A stylesheet: M.new() then sheet:add(css_text). Rules are indexed by the
rightmost compound's id / first class / tag for fast matching. ]]
local Sheet = {}
Sheet.__index = Sheet

function M.new()
  return setmetatable({ rules = {}, by_id = {}, by_class = {}, by_tag = {}, any = {}, order = 0 }, Sheet)
end

local function strip_comments(s) return (s:gsub("/%*.-%*/", "")) end

-- remove @media/@supports blocks (nested braces) and other @-rules
local function strip_at_rules(s)
  local out, i, n = {}, 1, #s
  while i <= n do
    local a = s:find("@", i, true)
    if not a then out[#out + 1] = s:sub(i); break end
    out[#out + 1] = s:sub(i, a - 1)
    local semi, brace = s:find(";", a, true), s:find("{", a, true)
    if brace and (not semi or brace < semi) then
      -- skip a balanced block; keep the content of "@media screen/all/amzn-kf8" style blocks? no: skip
      local depth, j = 0, brace
      local head = s:sub(a, brace - 1)
      local keep = head:match("^@media") and not head:find("print") and not head:find("amzn%-mobi")
      while j <= n do
        local ch = s:sub(j, j)
        if ch == "{" then depth = depth + 1 elseif ch == "}" then depth = depth - 1; if depth == 0 then break end end
        j = j + 1
      end
      if keep then out[#out + 1] = strip_at_rules(s:sub(brace + 1, j - 1)) end
      i = j + 1
    else
      i = (semi or n) + 1
    end
  end
  return table.concat(out)
end

function Sheet:add(css)
  if not css or css == "" then return end
  css = strip_at_rules(strip_comments(css))
  for sels, body in css:gmatch("([^{}]+){([^}]*)}") do
    local imp = {}
    local decls = M.parse_decls(body, {}, imp)
    if next(decls) then
      for sel in sels:gmatch("[^,]+") do
        local parts, spec = parse_selector(sel)
        if parts then
          self.order = self.order + 1
          local rule = { parts = parts, spec = spec, order = self.order, decls = decls, imp = imp }
          local key = parts[1]
          if key.id then
            self.by_id[key.id] = self.by_id[key.id] or {}; table.insert(self.by_id[key.id], rule)
          elseif key.classes[1] then
            local c = key.classes[1]
            self.by_class[c] = self.by_class[c] or {}; table.insert(self.by_class[c], rule)
          elseif key.tag then
            self.by_tag[key.tag] = self.by_tag[key.tag] or {}; table.insert(self.by_tag[key.tag], rule)
          else
            table.insert(self.any, rule)
          end
        end
      end
    end
  end
end

-- node = { tag, attr, parent, index (child position among elements) }
local function has_class(node, cls)
  local c = node.classes
  return c and c[cls]
end

local function match_compound(c, node)
  if c.tag and node.tag ~= c.tag then return false end
  if c.id and (not node.attr or node.attr.id ~= c.id) then return false end
  for _, cl in ipairs(c.classes) do if not has_class(node, cl) then return false end end
  if c.first_child and node.elem_index ~= 1 then return false end
  return true
end

local function match_rule(parts, node)
  if not match_compound(parts[1], node) then return false end
  local cur = node
  for i = 2, #parts do
    local comb = parts[i - 1].comb
    local c = parts[i]
    if comb == ">" then
      cur = cur.parent
      if not cur or not match_compound(c, cur) then return false end
    else
      cur = cur.parent
      while cur and not match_compound(c, cur) do cur = cur.parent end
      if not cur then return false end
    end
  end
  return true
end

-- All declarations applying to node, cascaded (specificity, order, !important).
function Sheet:compute(node)
  local cands = {}
  local function consider(list)
    if not list then return end
    for _, r in ipairs(list) do if match_rule(r.parts, node) then cands[#cands + 1] = r end end
  end
  if node.attr and node.attr.id then consider(self.by_id[node.attr.id]) end
  if node.classes then for cl in pairs(node.classes) do consider(self.by_class[cl]) end end
  consider(self.by_tag[node.tag])
  consider(self.any)
  if #cands == 0 then return nil end
  table.sort(cands, function(a, b) if a.spec ~= b.spec then return a.spec < b.spec end return a.order < b.order end)
  local out, imp = {}, {}
  for _, r in ipairs(cands) do
    for k, v in pairs(r.decls) do
      if r.imp[k] or not imp[k] then out[k] = v; if r.imp[k] then imp[k] = true end end
    end
  end
  return out
end

-- CSS length -> em (relative to the parent font size), or nil.
-- base_px: parent font size in px, for absolute units.
function M.length_em(v, base_px, percent_of_em)
  if not v then return nil end
  v = tostring(v):lower()
  if v == "0" then return 0 end
  local n, unit = v:match("^(%-?[%d%.]+)%s*([%a%%]*)$")
  n = tonumber(n)
  if not n then return nil end
  if unit == "em" or unit == "rem" then return n end
  if unit == "ex" then return n * 0.5 end
  if unit == "%" then return n / 100 * (percent_of_em or 1) end
  if unit == "px" then return n / 16 end            -- CSS px at the 16 px default size
  if unit == "pt" then return n / 12 end
  if unit == "pc" then return n / 1 end
  if unit == "in" then return n * 6 end
  if unit == "cm" then return n * 2.36 end
  if unit == "mm" then return n * 0.236 end
  if unit == "" then return n end
  return nil
end

local size_keywords = {
  ["xx-small"] = 0.6, ["x-small"] = 0.75, small = 0.89, medium = 1, large = 1.2, ["x-large"] = 1.5,
  ["xx-large"] = 2, smaller = 0.83, larger = 1.2,
}

-- font-size value -> factor relative to the parent font size
function M.font_size_factor(v)
  if not v then return nil end
  v = v:lower()
  if size_keywords[v] then return size_keywords[v] end
  local n, unit = v:match("^([%d%.]+)%s*([%a%%]*)$")
  n = tonumber(n)
  if not n then return nil end
  if unit == "%" then return n / 100 end
  if unit == "em" or unit == "rem" then return n end
  if unit == "px" then return n / 16 end
  if unit == "pt" then return n / 12 end
  return nil
end

return M
