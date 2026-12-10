--[[
Atrium: the Apps tab. A grid of the apps installed in ~/Apps (.gxa
packages). Tap to open, hold for details. Packages that cannot run are
shown greyed out with the reason.
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A, pager
local icons = {}
local ICON = 136

local function icon_of(p)
  if icons[p.id] == nil then icons[p.id] = p.valid and gx.image.icon(p.id, ICON) or false end
  return icons[p.id] or nil
end

local function draw_app(_, p, x, y, w, h, _, pressed)
  S.fill(x, y, w, h, ui.WHITE)
  local ix, iy = x + (w - ICON) // 2, y + 30
  if pressed then S.rrect(x + 16, y + 10, w - 32, h - 20, 24, ui.LIGHT) end
  local ic = icon_of(p)
  if ic then
    S.image(ic, ix + (ICON - ic:width()) // 2, iy + (ICON - ic:height()) // 2, p.valid and nil or ui.GRAY)
  else
    S.rrect_outline(ix, iy, ICON, ICON, 28, 4, ui.GRAY)
    local f = ui.font(64, true)
    local l = p.name:sub(1, 1):upper()
    S.text(ix + (ICON - f:width(l)) // 2, iy + (ICON - f:height()) // 2, l, f, ui.GRAY)
  end
  local f = ui.font(28, true)
  local ty = iy + ICON + 18
  local name_w = math.min(f:width(p.name), w - 40)
  S.text_ellipsis(x + (w - name_w) // 2, ty, p.name, f, w - 40, p.valid and ui.BLACK or ui.GRAY)
  local fs = ui.font(22, false)
  local sub = p.valid and ("v" .. p.version) or "cannot start"
  S.text(x + (w - fs:width(sub)) // 2, ty + f:height() + 4, sub, fs, ui.MID)
end

local function details(p)
  local text = (p.description ~= "" and (p.description .. "\n\n") or "")
    .. "Version " .. p.version .. (p.author ~= "" and (" by " .. p.author) or "") .. "\n"
    .. "ID: " .. p.id .. "\nSize: " .. ui.size_text(p.size)
  if not p.valid then text = text .. "\n\nCannot start: " .. (p.error or "unknown problem") end
  local buttons = { { label = "Close" } }
  if p.valid then
    buttons[2] = { label = "Open", on_tap = function() ui.launch(p.id) end }
  end
  ui.dialog{ title = p.name, text = text, buttons = buttons }
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local ic = A.icon("apps", 160)
  local cy = self.y + self.h // 2 - 200
  if ic then S.image(ic, (self.w - 160) // 2, cy, ui.GRAY) end
  local fb, f = ui.font(40, true), ui.font(28, false)
  local t = "No apps installed"
  S.text((self.w - fb:width(t)) // 2, cy + 200, t, fb)
  S.text_wrap(A.M + 60, cy + 270, "Get apps in the App Store, or copy app packages (.gxa files) into "
    .. ((gx.paths and gx.paths.apps) or "Apps") .. " on the SD card.", f, self.w - 2 * A.M - 120, 4, 4, ui.DARK)
end

local function build()
  local c = A.CONTENT
  -- every app except the one-time setup; the App Store first (where apps come from)
  local list = {}
  for _, p in ipairs(gx.packages.list("app")) do
    if p.id ~= "org.glyphex.setup" then list[#list + 1] = p end
  end
  table.sort(list, function(x, y)
    if (x.id == "org.glyphex.store") ~= (y.id == "org.glyphex.store") then return x.id == "org.glyphex.store" end
    return x.name:lower() < y.name:lower()
  end)
  M.view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  if #list == 0 then
    M.view:add(Empty{ x = c.x, y = c.y, w = c.w, h = c.h })
    pager = nil
    return
  end
  pager = ui.Pager{ x = c.x + 20, y = c.y + 24, w = c.w - 40, h = c.h - 24, cols = 3, item_h = 300,
                    items = list, draw_item = draw_app }
  pager.press_item = function(p, item, x, y, w, h) draw_app(p, item, x, y, w, h, 0, true) end
  pager.on_item = function(p, item)
    if not item.valid then
      p:redraw("text")
      details(item)
      return
    end
    if not ui.launch(item.id) then p:redraw("text") end
  end
  pager.on_long_press = function(p, x, y)
    local first = (p.page - 1) * p:per_page()
    for i = 1, p:per_page() do
      local cx, cy, cw, ch = p:cell(i)
      if x >= cx and x < cx + cw and y >= cy and y < cy + ch and p.items[first + i] then
        details(p.items[first + i])
        return
      end
    end
  end
  M.view:add(pager)
end

function M.show(a)
  A = a
  build()
  A.set_content(M.view, "Apps")
end

function M.on_reselect()
  gx.packages.rescan()
  icons = {}
  M.show(A)
  ui.toast("App list updated")
end

function M.on_packages()
  icons = {}
end

function M.on_swipe(dir)
  if pager then pager:on_swipe(dir) end
end

return M
