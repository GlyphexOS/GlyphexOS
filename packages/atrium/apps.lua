--[[
Atrium: the Apps tab. The apps installed in ~/Apps (.gxa packages), arranged
by the reader:

  Order    hold an app > Move. Move mode stays on until Done: tap an app to
           lift it (or several, with "Several"), tap the place it should go,
           then the next one. Lifted apps can go into a folder too.
  Size     large (3 per row), medium (4) or small (5): the header's size
           button. Names can be hidden for an even tighter grid.
  Folders  hold an app > Folder (a new one or an existing one). A folder
           shows its first four icons and opens as a card over the page, or
           as a page of its own (Settings > Customize). Its + lists every
           app to tick what belongs in it.
  Remove   hold an app > Remove (its data can be kept or deleted too).
           Apps built into GlyphexOS cannot be removed.

Tap opens an app. Apps that cannot run are shown greyed out with the reason.
The arrangement is kept in Atrium's config folder (apps.lua, a Lua table).
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A, pager
local icons = {}

local CONF_DIR = gx.package.config_dir
local CONF = CONF_DIR .. "/apps.lua"
local SIZES = {
  large = { cols = 3, icon = 136, h = 300, font = 28 },
  medium = { cols = 4, icon = 104, h = 236, font = 24 },
  small = { cols = 5, icon = 80, h = 188, font = 20 },
}

-- arrangement: order = { "app:<id>" | "folder:<name>", ... }, folders = { [name] = { id, ... } }
local conf = { size = "large", labels = true, order = {}, folders = {} }
local moving                    -- move mode: { picked = { key, ... }, several = bool } or nil
local open_folder               -- name of the folder whose page is open (or nil)

local function ser(v, ind)
  ind = ind or ""
  if type(v) == "table" then
    local out, n = { "{\n" }, #v
    for i = 1, n do out[#out + 1] = ind .. "  " .. ser(v[i], ind .. "  ") .. ",\n" end
    local keys = {}
    for k in pairs(v) do if not (type(k) == "number" and k >= 1 and k <= n and k % 1 == 0) then keys[#keys + 1] = k end end
    table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
    for _, k in ipairs(keys) do out[#out + 1] = ind .. "  [" .. string.format("%q", k) .. "] = " .. ser(v[k], ind .. "  ") .. ",\n" end
    return table.concat(out) .. ind .. "}"
  elseif type(v) == "string" then return string.format("%q", v)
  else return tostring(v) end
end

local function save()
  gx.fs.mkdir(CONF_DIR)
  gx.fs.write(CONF, "-- Atrium apps: order, folders, size\nreturn " .. ser(conf) .. "\n")
end

do
  local text = gx.fs.read(CONF)
  local fn = text and load(text, "apps.lua", "t", {})
  local ok, t = pcall(fn or function() end)
  if ok and type(t) == "table" then
    if SIZES[t.size] then conf.size = t.size end
    if type(t.labels) == "boolean" then conf.labels = t.labels end
    for _, k in ipairs(type(t.order) == "table" and t.order or {}) do
      if type(k) == "string" then conf.order[#conf.order + 1] = k end
    end
    for name, ids in pairs(type(t.folders) == "table" and t.folders or {}) do
      if type(name) == "string" and type(ids) == "table" then
        local l = {}
        for _, id in ipairs(ids) do if type(id) == "string" then l[#l + 1] = id end end
        conf.folders[name] = l
      end
    end
  end
end

local function sz() return SIZES[conf.size] or SIZES.large end

local function icon_of(p, size)
  local k = p.id .. "@" .. size
  if icons[k] == nil then icons[k] = p.valid and gx.image.icon(p.id, size) or false end
  return icons[k] or nil
end

-- ---------------------------------------------------------------- the arrangement

local function installed()
  local list, by_id = {}, {}
  for _, p in ipairs(gx.packages.list("app")) do
    if p.id ~= "org.glyphex.setup" then list[#list + 1] = p; by_id[p.id] = p end
  end
  return list, by_id
end

local function folder_of(id)
  for name, ids in pairs(conf.folders) do
    for i, x in ipairs(ids) do if x == id then return name, i end end
  end
end

--- Bring the saved arrangement in line with what is installed: new apps go
--- to the end (the App Store first on a new card), removed ones disappear.
local function sync()
  local list, by_id = installed()
  local seen, order = {}, {}
  for _, k in ipairs(conf.order) do
    local kind, v = k:match("^(%a+):(.+)$")
    if kind == "app" and by_id[v] and not seen[k] and not folder_of(v) then order[#order + 1] = k; seen[k] = true
    elseif kind == "folder" and conf.folders[v] and not seen[k] then order[#order + 1] = k; seen[k] = true end
  end
  for name, ids in pairs(conf.folders) do
    local keep = {}
    for _, id in ipairs(ids) do if by_id[id] then keep[#keep + 1] = id end end
    conf.folders[name] = keep
    if not seen["folder:" .. name] then order[#order + 1] = "folder:" .. name; seen["folder:" .. name] = true end
  end
  local new = {}
  for _, p in ipairs(list) do
    if not seen["app:" .. p.id] and not folder_of(p.id) then new[#new + 1] = p end
  end
  table.sort(new, function(x, y)
    if (x.id == "org.glyphex.store") ~= (y.id == "org.glyphex.store") then return x.id == "org.glyphex.store" end
    return x.name:lower() < y.name:lower()
  end)
  for _, p in ipairs(new) do order[#order + 1] = "app:" .. p.id end
  conf.order = order
  return by_id
end

local function entries(by_id, folder)
  local items = {}
  if folder then
    for _, id in ipairs(conf.folders[folder] or {}) do
      if by_id[id] then items[#items + 1] = { kind = "app", key = "app:" .. id, p = by_id[id] } end
    end
    return items
  end
  for _, k in ipairs(conf.order) do
    local kind, v = k:match("^(%a+):(.+)$")
    if kind == "app" and by_id[v] then items[#items + 1] = { kind = "app", key = k, p = by_id[v] }
    elseif kind == "folder" then
      local ps = {}
      for _, id in ipairs(conf.folders[v] or {}) do if by_id[id] then ps[#ps + 1] = by_id[id] end end
      items[#items + 1] = { kind = "folder", key = k, name = v, apps = ps }
    end
  end
  return items
end

-- ---------------------------------------------------------------- drawing

-- ---------------------------------------------------------------- wallpaper (0.11)

-- Settings > Customize > Wallpaper: a picture behind the apps, lightened
-- (ui.wallpaper_fade %) so names stay readable. Made once per change.
local wall, wall_key
local function wallpaper()
  local path = gx.settings.get("ui.wallpaper") or ""
  local fade = tonumber(gx.settings.get("ui.wallpaper_fade")) or 60
  local key = path .. "@" .. fade
  if key ~= wall_key then
    wall_key, wall = key, false
    if path ~= "" then
      local img = gx.image.load(path)
      local c = img and img:cover(A.CONTENT.w, A.CONTENT.h)
      if c then c:fade(fade); wall = c end
    end
  end
  return wall or nil
end

-- the background of a part of the Apps page: the wallpaper's piece, or white
local function paint_bg(x, y, w, h)
  local wp = not open_folder and wallpaper()          -- a folder's own page stays white
  if wp then
    -- the picture itself is never mirrored (right-to-left languages)
    local px = S.set_mirror() == true and A.W - x - w or x
    local part = wp:crop(px - A.CONTENT.x, y - A.CONTENT.y, w, h)
    if part then S.image(part, x, y) return end
  end
  S.fill(x, y, w, h, ui.WHITE)
end

function M.on_wallpaper()
  wall_key = nil
  if A and A.current_module() == M and ui.screen_depth() == 0 then M.reload() end
end

local function draw_label(text, sub, x, y, w, gray)
  if not conf.labels then return end
  local s = sz()
  local f = ui.font(s.font, true)
  local name_w = math.min(f:width(text), w - 24)
  local on_wall = not open_folder and wallpaper()
  if on_wall then                                    -- readable over the wallpaper
    local fs = ui.font(22, false)
    local lh = f:height() + ((sub and conf.size == "large") and (fs:height() + 4) or 0)
    local bw = math.max(name_w, sub and conf.size == "large" and fs:width(sub) or 0) + 24
    S.rrect(x + (w - bw) // 2, y - 4, bw, lh + 8, 12, ui.WHITE)
  end
  S.text_ellipsis(x + (w - name_w) // 2, y, text, f, w - 24, gray and ui.GRAY or ui.BLACK)
  if sub and conf.size == "large" then
    local fs = ui.font(22, false)
    S.text(x + (w - fs:width(sub)) // 2, y + f:height() + 4, sub, fs, ui.MID)
  end
end

local function lifted(key)
  for i, k in ipairs(moving and moving.picked or {}) do if k == key then return i end end
end

local function draw_app(it, x, y, w, h, pressed)
  local p = it.p
  local s = sz()
  local ICON = s.icon
  paint_bg(x, y, w, h)
  local ix, iy = x + (w - ICON) // 2, y + (conf.labels and 24 or (h - ICON) // 2)
  if pressed then S.rrect(x + 10, y + 8, w - 20, h - 16, 24, ui.LIGHT) end
  if lifted(it.key) then S.rrect_outline(x + 8, y + 6, w - 16, h - 12, 24, 5, ui.BLACK) end
  if not open_folder and wallpaper() and not pressed then S.rrect(ix - 10, iy - 10, ICON + 20, ICON + 20, ICON // 5 + 6, ui.WHITE) end
  local ic = icon_of(p, ICON)
  if ic then
    S.image(ic, ix + (ICON - ic:width()) // 2, iy + (ICON - ic:height()) // 2, not p.valid and ui.GRAY or nil)
  else
    S.rrect_outline(ix, iy, ICON, ICON, ICON // 5, 4, ui.GRAY)
    local f = ui.font(ICON // 2, true)
    local l = p.name:sub(1, 1):upper()
    S.text(ix + (ICON - f:width(l)) // 2, iy + (ICON - f:height()) // 2, l, f, ui.GRAY)
  end
  draw_label(p.name, p.valid and ("v" .. p.version) or tr("cannot start"), x, iy + ICON + 14, w, not p.valid)
end

local function draw_folder(it, x, y, w, h, pressed)
  local s = sz()
  local ICON = s.icon
  paint_bg(x, y, w, h)
  local ix, iy = x + (w - ICON) // 2, y + (conf.labels and 24 or (h - ICON) // 2)
  if pressed then S.rrect(x + 10, y + 8, w - 20, h - 16, 24, ui.LIGHT) end
  if lifted(it.key) then S.rrect_outline(x + 8, y + 6, w - 16, h - 12, 24, 5, ui.BLACK) end
  -- white, not a pale gray: the panel drives a pixel through black on its way
  -- to any gray, so a gray tile flashed black on every page turn
  S.rrect(ix, iy, ICON, ICON, ICON // 5, ui.WHITE)
  S.rrect_outline(ix, iy, ICON, ICON, ICON // 5, 3, ui.BLACK)
  local pad = ICON // 10
  local mini = (ICON - 3 * pad) // 2
  for i = 1, math.min(4, #it.apps) do
    local mx = ix + pad + ((i - 1) % 2) * (mini + pad)
    local my = iy + pad + ((i - 1) // 2) * (mini + pad)
    local ic = icon_of(it.apps[i], mini)
    if ic then S.image(ic, mx + (mini - ic:width()) // 2, my + (mini - ic:height()) // 2)
    else S.rrect_outline(mx, my, mini, mini, mini // 5, 2, ui.GRAY) end
  end
  draw_label(it.name, trn("%s app", "%s apps", #it.apps), x, iy + ICON + 14, w)
end

local function draw_entry(_, it, x, y, w, h, _, pressed)
  if it.kind == "folder" then draw_folder(it, x, y, w, h, pressed) else draw_app(it, x, y, w, h, pressed) end
end

-- ---------------------------------------------------------------- actions

local function details(p)
  local text = (p.description ~= "" and (p.description .. "\n\n") or "") .. trf("Version %s", p.version) .. (p.author ~= "" and (trf(" by %s", p.author)) or "") .. "\nID: " .. p.id .. "\n" ..
    trf("Size: %s", ui.size_text(p.size)) .. (p.system and tr("\nBuilt into GlyphexOS") or "")
  if not p.valid then text = trf("%s\n\nCannot start: %s", text, (p.error or tr("unknown problem"))) end
  local buttons = { { label = tr("Close") } }
  if p.valid then buttons[2] = { label = tr("Open"), on_tap = function() ui.launch(p.id) end } end
  ui.dialog{ title = p.name, text = text, buttons = buttons }
end

local function remove_app(p)
  if p.system then
    ui.dialog{ title = p.name, text = trf("The %s is part of GlyphexOS and cannot be removed.", p.name),
               buttons = { { label = tr("OK") } } }
    return
  end
  ui.dialog{ title = trf("Remove %s?", p.name),
    text = tr("The app is removed from this Kobo. Keep its data (downloads, settings, chats) in case you install it again from the App Store, or delete it too."),
    buttons = {
      { label = tr("Cancel") },
      { label = tr("Delete all"), on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, true)
          ui.toast(ok and (trf("%s and its data were removed", p.name)) or tostring(err), 2500)
          M.reload()
        end },
      { label = tr("Remove"), on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, false)
          ui.toast(ok and (trf("%s was removed", p.name)) or tostring(err), 2500)
          M.reload()
        end },
    } }
end

local function take_out(key)
  for i, k in ipairs(conf.order) do if k == key then table.remove(conf.order, i) return i end end
  local id = key:match("^app:(.+)$")
  if id then
    local name, i = folder_of(id)
    if name then table.remove(conf.folders[name], i); return nil, name end
  end
end

local function add_to_folder(id, name)
  take_out("app:" .. id)
  if not conf.folders[name] then
    conf.folders[name] = {}
    conf.order[#conf.order + 1] = "folder:" .. name
  end
  local f = conf.folders[name]
  for _, x in ipairs(f) do if x == id then return end end
  f[#f + 1] = id
  save()
end

local function new_folder_for(id, after)
  ui.ask_text{ title = tr("New folder"), text = "", placeholder = tr("Name, e.g. Reading, Tools, Games"),
    on_done = function(name)
      name = (name or ""):gsub("^%s+", ""):gsub("%s+$", ""):gsub("[:]", "")
      if name == "" then return end
      if conf.folders[name] then ui.toast(trf("There is already a folder called %s", name), 2500) return end
      -- the folder takes the app's place
      local pos
      for i, k in ipairs(conf.order) do if k == "app:" .. id then pos = i end end
      conf.folders[name] = {}
      if pos then conf.order[pos] = "folder:" .. name else conf.order[#conf.order + 1] = "folder:" .. name end
      add_to_folder(id, name)
      ui.toast(trf("Folder “%s” created", name), 2000)
      if after then after() end
      M.reload()
    end }
end

local function choose_folder(p)
  local items = {}
  local names = {}
  for name in pairs(conf.folders) do names[#names + 1] = name end
  table.sort(names, function(a, b) return a:lower() < b:lower() end)
  for _, name in ipairs(names) do
    items[#items + 1] = { label = name, sub = trf("%s apps", #conf.folders[name]),
                          fn = function() add_to_folder(p.id, name); ui.toast(trf("Moved to “%s”", name), 2000); M.reload() end }
  end
  items[#items + 1] = { label = tr("New folder…"), bold = true, fn = function() new_folder_for(p.id) end }
  ui.menu{ title = trf("Add %s to", p.name), items = items, w = 600 }
end

local function rename_folder(name)
  ui.ask_text{ title = tr("Rename folder"), text = name, on_done = function(new)
    new = (new or ""):gsub("^%s+", ""):gsub("%s+$", ""):gsub("[:]", "")
    if new == "" or new == name then return end
    if conf.folders[new] then ui.toast(tr("That name is taken"), 2000) return end
    conf.folders[new] = conf.folders[name]
    conf.folders[name] = nil
    for i, k in ipairs(conf.order) do if k == "folder:" .. name then conf.order[i] = "folder:" .. new end end
    if open_folder == name then open_folder = new end
    save()
    M.reload()
  end }
end

local function dissolve_folder(name)
  ui.confirm{ title = trf("Remove the folder “%s”?", name), ok = tr("Remove folder"),
    text = tr("Its apps go back to the Apps page; nothing is uninstalled."),
    on_ok = function()
      local pos
      for i, k in ipairs(conf.order) do if k == "folder:" .. name then pos = i end end
      local ids = conf.folders[name] or {}
      conf.folders[name] = nil
      if pos then table.remove(conf.order, pos) else pos = #conf.order + 1 end
      for j, id in ipairs(ids) do table.insert(conf.order, math.min(pos + j - 1, #conf.order + 1), "app:" .. id) end
      if open_folder == name then open_folder = nil; ui.pop_screen() end
      save()
      M.reload()
    end }
end

local function start_move(key)
  if open_folder then open_folder = nil end
  moving = { picked = key and { key } or {}, several = false }
  M.reload()
end

--- Put the lifted entries in front of 'target' (an entry key, nil: the end)
--- or, when it is a folder, into it. Move mode goes on.
local function drop(target)
  local picked = moving.picked
  moving.picked = {}
  moving.several = false
  if target and target:match("^folder:") then
    local name = target:match("^folder:(.+)$")
    local n = 0
    for _, key in ipairs(picked) do
      local id = key:match("^app:(.+)$")
      if id then add_to_folder(id, name); n = n + 1 end
    end
    if n > 0 then
      ui.toast(trf("Moved to “%s”", name), 1800)
      M.reload()
      return
    end
  end
  for _, key in ipairs(picked) do take_out(key) end
  local pos = #conf.order + 1
  for i, k in ipairs(conf.order) do if k == target then pos = i end end
  for i, key in ipairs(picked) do table.insert(conf.order, pos + i - 1, key) end
  save()
  M.reload()
end

--- A tap on an entry while moving: lift it, or put the lifted ones there.
local function move_tap(key)
  local i = lifted(key)
  if i then table.remove(moving.picked, i)
  elseif moving.several or #moving.picked == 0 then table.insert(moving.picked, key)
  else drop(key) return end
  M.reload("fast")
end

--- A folder made of the lifted apps.
local function folder_of_picked()
  local ids = {}
  for _, key in ipairs(moving.picked) do ids[#ids + 1] = key:match("^app:(.+)$") end
  if #ids == 0 then ui.toast(tr("Tap the apps for the folder first"), 2200) return end
  new_folder_for(ids[1], function()
    local name = folder_of(ids[1])
    for k = 2, #ids do add_to_folder(ids[k], name) end
    if moving then moving.picked, moving.several = {}, false end
  end)
end

--- Every app with a tick for the ones in the folder: tap to add or take out.
local function choose_members(name)
  local scr
  local list = installed()
  table.sort(list, function(a, b) return a.name:lower() < b.name:lower() end)
  local function items()
    local t = {}
    for _, p in ipairs(list) do
      local f = folder_of(p.id)
      t[#t + 1] = { title = p.name, check = f == name, sub = f and f ~= name and trf("in “%s”", f) or nil,
        fn = function(it)
          if folder_of(p.id) == name then
            take_out("app:" .. p.id)
            conf.order[#conf.order + 1] = "app:" .. p.id
            save()
          else add_to_folder(p.id, name) end
          local page = scr.pager.page
          scr:set_items(items())
          scr.pager.page = page
          scr.pager:redraw("text")
        end }
    end
    return t
  end
  scr = ui.list_screen{ title = name, subtitle = tr("Tick the apps that belong in this folder"), items = items(), item_h = 100,
    actions = { { label = tr("Done"), filled = true, fn = function() ui.pop_screen(); M.reload() end } },
    on_back = function() ui.pop_screen(); M.reload() end }
end

local function app_actions(it, in_folder)
  local p = it.p
  local items = {}
  if in_folder then
    items[#items + 1] = { label = trf("Take out of “%s”", in_folder), icon = "up", fn = function()
      take_out(it.key)
      conf.order[#conf.order + 1] = it.key
      save()
      if #(conf.folders[in_folder] or {}) == 0 then conf.folders[in_folder] = nil; take_out("folder:" .. in_folder); save(); if open_folder then ui.pop_screen(); open_folder = nil end end
      M.reload()
    end }
  end
  if not p.system then items[#items + 1] = { label = tr("Remove…"), icon = "trash", danger = true, sub = tr("Uninstall it (you can keep its data)"), fn = function() remove_app(p) end } end
  local quick = {
    { label = tr("Open"), icon = "play", disabled = not p.valid, fn = function() ui.launch(p.id) end },
  }
  if not in_folder then
    quick[#quick + 1] = { label = tr("Move"), icon = "sort", fn = function() start_move(it.key) end }
    quick[#quick + 1] = { label = tr("Folder"), icon = "folder", fn = function() choose_folder(p) end }
  end
  quick[#quick + 1] = { label = tr("Details"), icon = "info", fn = function() details(p) end }
  local sub = { p.valid and (trf("Version %s", tostring(p.version))) or tr("cannot start") }
  if p.size and p.size > 0 then sub[#sub + 1] = ui.size_text(p.size) end
  if p.system then sub[#sub + 1] = tr("built in") end
  if p.description and p.description ~= "" then sub[#sub + 1] = p.description end
  local ok, icon = pcall(gx.image.icon, p.id, 132)
  ui.action_sheet{ title = p.name, subtitle = table.concat(sub, " · "), image = ok and icon or nil, quick = quick, items = items }
end

local function folder_actions(it)
  local n = #(conf.folders[it.name] or {})
  ui.action_sheet{ title = it.name, subtitle = tr("Folder") .. " · " .. trn("%s app", "%s apps", n),
    quick = {
      { label = tr("Open"), icon = "folder", fn = function() M.open_folder(it.name) end },
      { label = tr("Add apps"), icon = "plus", fn = function() choose_members(it.name) end },
      { label = tr("Move"), icon = "sort", fn = function() start_move(it.key) end },
      { label = tr("Rename"), icon = "edit", fn = function() rename_folder(it.name) end },
    },
    items = { { label = tr("Remove folder"), sub = tr("The apps go back to the main page"), icon = "trash", danger = true,
                fn = function() dissolve_folder(it.name) end } } }
end

-- ---------------------------------------------------------------- pages

local HEAD_H = 84

local Head = ui.class(ui.View)
function Head:draw_self()
  paint_bg(self.x, self.y, self.w, self.h)
  local f, fb = ui.font(26), ui.font(26, true)
  local bh, by = self.h - 28, self.y + 14
  self.zones = {}
  if moving then
    local n = #moving.picked
    local x = self.w - A.M
    for _, z in ipairs({ { tr("Done"), "done", true }, { tr("New folder"), "newfolder" },
                         { moving.several and tr("Several: on") or tr("Several: off"), "several", moving.several } }) do
      local w = fb:width(z[1]) + 40
      x = x - w
      if z[3] then S.rrect(x, by, w, bh, bh // 2, ui.BLACK) else S.rrect(x, by, w, bh, bh // 2, ui.WHITE); S.rrect_outline(x, by, w, bh, bh // 2, 2, ui.BLACK) end
      S.text(x + 20, self.y + (self.h - fb:height()) // 2, z[1], fb, z[3] and ui.WHITE or ui.BLACK)
      self.zones[#self.zones + 1] = { x = x, w = w, id = z[2] }
      x = x - 12
    end
    local t = n == 0 and tr("Tap an app to move it") or (moving.several and trn("%s lifted", "%s lifted", n) or tr("Tap its new place"))
    S.text_ellipsis(A.M, self.y + (self.h - fb:height()) // 2, t, fb, x - A.M)
    return
  end
  S.text(A.M, self.y + (self.h - f:height()) // 2, trn("%s app", "%s apps", self.count), f, ui.DARK)
  local x = self.w - A.M
  local labels = { large = tr("Large"), medium = tr("Medium"), small = tr("Small") }
  for _, z in ipairs({ { trf("Size: %s", labels[conf.size]), "size" }, { conf.labels and tr("Names: on") or tr("Names: off"), "labels" } }) do
    local w = fb:width(z[1]) + 44
    x = x - w
    S.rrect_outline(x, by, w, bh, bh // 2, 2, ui.BLACK)
    S.text(x + 22, self.y + (self.h - fb:height()) // 2, z[1], fb)
    self.zones[#self.zones + 1] = { x = x, w = w, id = z[2] }
    x = x - 14
  end
end
function Head:on_tap(x)
  for _, z in ipairs(self.zones or {}) do
    if x >= z.x - 6 and x < z.x + z.w + 6 then
      if z.id == "done" then moving = nil; M.reload()
      elseif z.id == "several" then
        moving.several = not moving.several
        if not moving.several and #moving.picked > 1 then ui.toast(tr("Now tap where they should go"), 1800) end
        self:redraw("text")
      elseif z.id == "newfolder" then folder_of_picked()
      elseif z.id == "size" then
        conf.size = conf.size == "large" and "medium" or conf.size == "medium" and "small" or "large"
        icons = {}
        save()
        M.reload()
      elseif z.id == "labels" then conf.labels = not conf.labels; save(); M.reload() end
      return
    end
  end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local ic = A.icon("apps", 160)
  local cy = self.y + self.h // 2 - 200
  if ic then S.image(ic, (self.w - 160) // 2, cy, ui.GRAY) end
  local fb, f = ui.font(40, true), ui.font(28, false)
  local t = tr("No apps installed")
  S.text((self.w - fb:width(t)) // 2, cy + 200, t, fb)
  S.text_wrap(A.M + 60, cy + 270, trf("Get apps in the App Store, or copy app packages (.gxa files) into %s on the SD card.", ((gx.paths and gx.paths.apps) or tr("Apps"))), f, self.w - 2 * A.M - 120, 4, 4, ui.DARK)
end

local function make_pager(x, y, w, h, items, folder)
  local s = sz()
  local item_h = conf.labels and s.h or (s.icon + 60)
  local p = ui.Pager{ x = x + 16, y = y, w = w - 32, h = h, cols = s.cols, item_h = item_h,
                      items = items, draw_item = draw_entry, page = folder and 1 or M.page or 1 }
  if not folder and wallpaper() then p.paint_bg = paint_bg end
  p.press_item = function(pg, it, cx, cy, cw, ch) draw_entry(pg, it, cx, cy, cw, ch, 0, true) end
  p.on_item = function(pg, it)
    if not folder then M.page = pg.page end
    if moving and not folder then move_tap(it.key) return end
    if it.kind == "folder" then pg:draw(); M.open_folder(it.name) return end
    if not it.p.valid then pg:redraw("text"); details(it.p) return end
    if not ui.launch(it.p.id) then pg:redraw("text") end
  end
  p.on_long_press = function(pg, lx, ly)
    local first = (pg.page - 1) * pg:per_page()
    for i = 1, pg:per_page() do
      local cx, cy, cw, ch = pg:cell(i)
      local it = pg.items[first + i]
      if it and lx >= cx and lx < cx + cw and ly >= cy and ly < cy + ch then
        if moving and not folder then                     -- holding lifts one more
          if not lifted(it.key) then table.insert(moving.picked, it.key) end
          moving.several = #moving.picked > 1
          M.reload("fast")
          return
        end
        if it.kind == "folder" then folder_actions(it) else app_actions(it, folder) end
        return
      end
    end
  end
  if not folder then
    -- a tap on empty space while moving: to the end
    local tap = p.on_tap
    function p:on_tap(tx, ty)
      if moving and ty < self.y + self.h - self:footer_h() then
        local first = (self.page - 1) * self:per_page()
        for i = 1, self:per_page() do
          local cx, cy, cw, ch = self:cell(i)
          if tx >= cx and tx < cx + cw and ty >= cy and ty < cy + ch and self.items[first + i] then return tap(self, tx, ty) end
        end
        if #moving.picked > 0 then drop(nil) end
        return
      end
      return tap(self, tx, ty)
    end
    local flip = p.flip
    p.flip = function(pg, d) local r = flip(pg, d); M.page = pg.page; return r end
  end
  return p
end

local function build()
  local c = A.CONTENT
  local by_id = sync()
  save()
  local items = entries(by_id)
  M.view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = not wallpaper() and ui.WHITE or nil }
  if wallpaper() then function M.view:draw_self() paint_bg(self.x, self.y, self.w, self.h) end end
  if #items == 0 then
    M.view:add(Empty{ x = c.x, y = c.y, w = c.w, h = c.h })
    pager = nil
    return
  end
  local count = 0
  for _, it in ipairs(items) do count = count + (it.kind == "folder" and #it.apps or 1) end
  M.view:add(Head{ x = c.x, y = c.y, w = c.w, h = HEAD_H, count = count })
  pager = make_pager(c.x, c.y + HEAD_H + 8, c.w, c.h - HEAD_H - 8, items)
  M.view:add(pager)
end

-- A folder as a card over the Apps page, like on a phone: its apps, + to add
-- more. Tapping beside it closes it.
function M.folder_card(name, page)
  local by_id = sync()
  local items = entries(by_id, name)
  local cols = math.min(4, math.max(3, #items < 9 and 3 or 4))
  local W = A.W - 2 * 70
  local cw = (W - 40) // cols
  local s = sz()
  local ICON = math.min(s.icon, 112)
  local ch = ICON + 84
  local rows = math.max(1, math.min(4, (#items + cols - 1) // cols))
  local per = cols * rows
  local pages = math.max(1, (#items + per - 1) // per)
  page = math.max(1, math.min(page or 1, pages))
  local HEAD_C, FOOT_C = 100, pages > 1 and 64 or 16
  local H = HEAD_C + rows * ch + FOOT_C
  local x0, y0 = 70, A.CONTENT.y + (A.CONTENT.h - H) // 2
  local ov = { x = x0, y = y0, w = W, h = H, kind = "popover" }
  local function cell(i) return x0 + 20 + ((i - 1) % cols) * cw, y0 + HEAD_C + ((i - 1) // cols) * ch end
  local function draw_one(i, pressed)
    local it = items[(page - 1) * per + i]
    if not it then return end
    local x, y = cell(i)
    local p = it.p
    S.fill(x, y, cw, ch, ui.WHITE)
    if pressed then S.rrect(x + 8, y + 4, cw - 16, ch - 12, 22, ui.LIGHT) end
    local ic = icon_of(p, ICON)
    local ix = x + (cw - ICON) // 2
    if ic then S.image(ic, ix + (ICON - ic:width()) // 2, y + 14 + (ICON - ic:height()) // 2, not p.valid and ui.GRAY or nil)
    else S.rrect_outline(ix, y + 14, ICON, ICON, ICON // 5, 4, ui.GRAY) end
    local f = ui.font(24, true)
    local nw = math.min(f:width(p.name), cw - 16)
    S.text_ellipsis(x + (cw - nw) // 2, y + 14 + ICON + 12, p.name, f, cw - 16)
  end
  function ov.draw()
    S.rrect(x0 - 4, y0 - 4, W + 8, H + 8, 40, ui.BLACK)
    S.rrect(x0, y0, W, H, 36, ui.WHITE)
    local f = ui.font(34, true)
    S.text_ellipsis(x0 + 36, y0 + (HEAD_C - f:height()) // 2, name, f, W - 260)
    ui.draw_icon("edit", x0 + W - 200, y0 + 14, 72, 72, 44, ui.BLACK)
    ui.draw_icon("plus", x0 + W - 110, y0 + 14, 72, 72, 48, ui.BLACK)
    if #items == 0 then
      S.text_wrap(x0 + 40, y0 + HEAD_C + 30, tr("This folder is empty. Tap + to add apps."), ui.font(28), W - 80, 3, 4, ui.DARK)
    end
    for i = 1, per do draw_one(i) end
    if pages > 1 then
      for k = 1, pages do
        S.circle(x0 + W // 2 + (k * 2 - pages - 1) * 16, y0 + H - 34, 8, ui.BLACK, k ~= page and 2 or nil)
      end
    end
  end
  local function index_at(x, y)
    if y < y0 + HEAD_C then return nil end
    for i = 1, per do
      local cx, cy = cell(i)
      if x >= cx and x < cx + cw and y >= cy and y < cy + ch and items[(page - 1) * per + i] then return i end
    end
  end
  function ov.on_tap(x, y)
    if y < y0 + HEAD_C then
      if x > x0 + W - 120 then ui.close_overlay(ov); choose_members(name)
      elseif x > x0 + W - 215 then
        ui.close_overlay(ov)
        folder_actions{ name = name, key = "folder:" .. name }
      end
      return true
    end
    if pages > 1 and y > y0 + H - FOOT_C then
      page = x < x0 + W // 2 and math.max(1, page - 1) or math.min(pages, page + 1)
      ov.draw(); ui.request_refresh("text")
      return true
    end
    local i = index_at(x, y)
    if not i then return true end
    local it = items[(page - 1) * per + i]
    draw_one(i, true)
    S.refresh_sync("fast")
    if not it.p.valid then draw_one(i); details(it.p) return true end
    ui.close_overlay(ov)
    ui.launch(it.p.id)
    return true
  end
  function ov.on_long_press(x, y)
    local i = index_at(x, y)
    if i then
      local it = items[(page - 1) * per + i]
      ui.close_overlay(ov)
      app_actions(it, name)
    end
  end
  function ov.on_swipe(dir)
    local np = math.max(1, math.min(pages, page + (dir == "left" and 1 or dir == "right" and -1 or 0)))
    if np ~= page then page = np; ov.draw(); ui.request_refresh("text") end
  end
  ui.open_overlay(ov)
end

-- A folder's own page (a screen over the home manager, with Back)
function M.open_folder(name)
  if gx.settings.get("home.folder_popup") ~= false then M.folder_card(name) return end
  open_folder = name
  local by_id = sync()
  local items = entries(by_id, name)
  local W, H = ui.W, ui.H
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = name, subtitle = trn("%s app", "%s apps", #items),
    back = function() open_folder = nil; ui.pop_screen(); M.reload() end,
    actions = { { label = tr("Add apps"), fn = function() open_folder = nil; ui.pop_screen(); choose_members(name) end },
                { label = tr("Rename"), fn = function() rename_folder(name) end },
                { label = tr("Remove folder"), fn = function() dissolve_folder(name) end } } })
  if #items == 0 then
    local E = ui.class(ui.View)
    function E:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(A.M + 20, self.y + 200, tr("This folder is empty. Hold an app on the Apps page and choose “Add to folder”."),
                  ui.font(30), W - 2 * A.M - 40, 6, 4, ui.DARK)
    end
    scr:add(E{ x = 0, y = 112, w = W, h = H - 112 })
  else
    scr:add(make_pager(0, 112 + 16, W, H - 112 - 16, items, name))
  end
  ui.push_screen(scr)
end

function M.reload(kind)
  if open_folder then
    ui.pop_screen()
    local name = open_folder
    if conf.folders[name] then M.open_folder(name) else open_folder = nil end
  end
  if A and A.current_module() == M then
    build()
    A.set_content(M.view, tr("Apps"), kind or "text")
  end
end

function M.show(a)
  A = a
  moving = nil
  build()
  A.set_content(M.view, tr("Apps"))
end

function M.on_reselect()
  if moving then moving = nil end
  gx.packages.rescan()
  icons = {}
  M.page = 1
  M.show(A)
  ui.toast(tr("App list updated"))
end

function M.on_packages()
  icons = {}
  if A and A.current_module() == M and ui.screen_depth() == 0 then M.reload() end
end

function M.on_swipe(dir)
  if pager then pager:on_swipe(dir) end
end

return M
