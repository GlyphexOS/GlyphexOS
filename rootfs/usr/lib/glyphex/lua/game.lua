--[[
GlyphexOS: what most board games need around the board (API 8).

  local game = require("game")
  local st = game.state({ level = "medium" })      a table kept in game.json; st:save()
  game.setup{ title, values = st, options = { { key, title, choices = { { id, label, sub } }, show = fn(v) }, … }, on_start = fn() }
  game.bar(view, y, { { label, icon, fn, off = fn() }, … })   a row of buttons
  game.think(fn)                                   draw first, then run a slow search
  game.count(st, key, "won"|"lost"|"drawn"), game.record(st, key)  -> "3 won · 1 lost"
  game.over{ title, text, again = fn }
]]

local ui = package.loaded.ui or require("ui")
local json = require("json")
local S = gx.screen
local game = {}

function game.state(defaults, file)
  file = file or "game.json"
  local st = {}
  for k, v in pairs(defaults or {}) do st[k] = v end
  local t = json.decode(gx.fs.read(file) or "")
  if type(t) == "table" then for k, v in pairs(t) do if v ~= json.null then st[k] = v end end end
  return setmetatable(st, { __index = { save = function(self)
    local o = {}
    for k, v in pairs(self) do o[k] = v end
    gx.fs.write(file, json.encode(o))
  end } })
end

function game.setup(o)
  local v = {}
  for _, p in ipairs(o.options) do v[p.key] = o.values[p.key] end
  local scr
  local function label(p) for _, c in ipairs(p.choices) do if c.id == v[p.key] then return c.label end end return tostring(v[p.key]) end
  local function items()
    local out = {}
    for _, p in ipairs(o.options) do
      if not p.show or p.show(v) then
        out[#out + 1] = { title = p.title, sub = p.sub, right = label(p), fn = function()
          local function set(id) v[p.key] = id; scr:set_items(items()); scr:redraw("text") end
          if #p.choices == 2 then set(v[p.key] == p.choices[1].id and p.choices[2].id or p.choices[1].id)
          else ui.choose{ title = p.title, options = p.choices, selected = v[p.key], on_choose = set } end
        end }
      end
    end
    return out
  end
  scr = ui.list_screen{ title = o.title or tr("New game"), items = items(), item_h = 120, actions = { { label = tr("Start"), filled = true, fn = function()
    for k, x in pairs(v) do o.values[k] = x end
    ui.pop_screen()
    o.on_start(v)
  end } } }
  return scr
end

function game.bar(view, y, buttons, h)
  local n = #buttons
  local w = (ui.W - 2 * 30 - (n - 1) * 14) // n
  local out = {}
  for i, b in ipairs(buttons) do
    local x = view:add(ui.Button{ x = 30 + (i - 1) * (w + 14), y = y, w = w, h = h or 88, label = b.label, icon = b.icon and ui.icon(b.icon, 32), style = b.style or "outline", font = ui.font(n > 4 and 22 or 25, true) })
    x.on_tap = function(...) if not (b.off and b.off()) then b.fn(...) end end
    out[i] = x
  end
  return out
end

function game.think(fn)
  S.refresh("text")
  ui.after(60, fn)
end

function game.count(st, key, how)
  st.stats = st.stats or {}
  local s = st.stats[key] or { won = 0, lost = 0, drawn = 0 }
  s[how] = (s[how] or 0) + 1
  st.stats[key] = s
  st:save()
end
function game.record(st, key)
  local s = (st.stats or {})[key]
  if not s then return "" end
  return trf("%d won  ·  %d lost", s.won or 0, s.lost or 0) .. ((s.drawn or 0) > 0 and ("  ·  " .. trf("%d drawn", s.drawn)) or "")
end

function game.over(o)
  return ui.dialog{ title = o.title, text = o.text, buttons = { { label = tr("Look at the board") }, { label = tr("New game"), on_tap = o.again } } }
end

return game
