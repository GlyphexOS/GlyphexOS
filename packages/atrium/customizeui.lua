--[[
Atrium: Settings > Customize (GlyphexOS 0.11).

  @topbar      the top bar's items (clock, notifications, Wi-Fi, light,
               battery, you): show or hide each, move them left or right
  @dock        the home screen's bottom bar: Library, Reading, Apps,
               Settings (always there) and apps of your choice, in your order
  @wallpaper   a picture behind your apps (lightened so names stay readable)
  @screens     your own picture and text on the sleep, power-off, restart and
               lock screens (drawn by the system: gx.system.set_screen_picture
               and the settings screens.<name>.text)

Every page is a list of rows like the rest of Settings (settingsui.lua).
]]

local ui = require("ui")
local S = gx.screen

local C = {}

local function set(key, value)
  local ok, err = gx.settings.set(key, value)
  if not ok then ui.toast(tostring(err), 3000) end
  return ok
end

-- a row: label, a second line, buttons on the right { {label, fn, disabled}, ... }, an optional toggle
local function item_row(M, A, o)
  local w, m = A.CONTENT.w, A.M
  local h = 120
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    local btns = {}
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local x = w - m
      btns = {}
      if o.toggle ~= nil then
        x = x - 96
        local r = 26
        if o.toggle then                               -- locked on (Settings in the bar): gray
          S.rrect(x, y + 34, 96, 52, r, o.toggle_locked and ui.GRAY or ui.BLACK); S.circle(x + 96 - r, y + 34 + r, r - 7, ui.WHITE)
        else
          S.rrect_outline(x, y + 34, 96, 52, r, 3, ui.BLACK); S.circle(x + r, y + 34 + r, r - 9, o.toggle_locked and ui.LIGHT or ui.BLACK)
        end
        btns[#btns + 1] = { x = x - 10, w = 116, fn = o.on_toggle, disabled = o.toggle_locked }
        x = x - 24
      end
      for i = #(o.buttons or {}), 1, -1 do
        local b = o.buttons[i]
        local f = ui.font(32, true)
        local bw = math.max(80, f:width(b[1]) + 36)
        x = x - bw
        S.rrect_outline(x, y + 26, bw, 68, 20, b[3] and 1 or 3, b[3] and ui.LIGHT or ui.BLACK)
        S.text(x + (bw - f:width(b[1])) // 2, y + 26 + (68 - f:height()) // 2, b[1], f, b[3] and ui.LIGHT or ui.BLACK)
        btns[#btns + 1] = { x = x, w = bw, fn = b[2], disabled = b[3] }
        x = x - 14
      end
      local tx = m
      if o.icon then
        if o.icon.draw then o.icon.draw(m, y + 24, 72) else S.image(o.icon, m + (72 - o.icon:width()) // 2, y + 24 + (72 - o.icon:height()) // 2) end
        tx = m + 96
      end
      local fl = ui.font(30, true)
      S.text_ellipsis(tx, y + 24, o.label, fl, x - tx - 10, o.dim and ui.GRAY or ui.BLACK)
      if o.sub then S.text_ellipsis(tx, y + 30 + fl:height(), o.sub, ui.font(22), x - tx - 10, ui.DARK) end
      S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
    end
    function v:on_tap(tx)
      for _, b in ipairs(btns) do
        if tx >= b.x and tx < b.x + b.w then
          if not b.disabled and b.fn then b.fn() end
          return
        end
      end
    end
  end }
end

local function note_row(A, text)
  local w, m = A.CONTENT.w, A.M
  local f = ui.font(24)
  local h = f:lines(text, w - 2 * m, 6) * (f:height() + 4) + 40
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(m, y + 20, text, f, w - 2 * m, 6, 4, ui.DARK)
    end
  end }
end

local function button_row(A, label, fn, filled)
  local w, m = A.CONTENT.w, A.M
  return { h = 130, build = function(parent, y)
    local b = parent:add(ui.Button{ x = m, y = y + 20, w = w - 2 * m, h = 92, label = label, style = filled and "filled" or nil })
    b.on_tap = fn
  end }
end

-- ---------------------------------------------------------------- ordered lists (top bar, dock)

-- shown: ordered ids; all: every possible id; rows for both, with move and show/hide
local function arrange_rows(M, A, o)
  local rows = {}
  local shown, is_shown = o.shown, {}
  for _, id in ipairs(shown) do is_shown[id] = true end
  local function save(list) o.save(list); M.rerender("text") end
  for i, id in ipairs(shown) do
    local copy = {}
    for k, v in ipairs(shown) do copy[k] = v end
    rows[#rows + 1] = item_row(M, A, { label = o.name(id), sub = o.sub and o.sub(id) or nil, icon = o.icon and o.icon(id),
      toggle = true, toggle_locked = o.locked and o.locked(id),
      on_toggle = function() table.remove(copy, i); save(copy) end,
      buttons = { { o.prev or "‹", function() copy[i], copy[i - 1] = copy[i - 1], copy[i]; save(copy) end, i == 1 },
                  { o.next or "›", function() copy[i], copy[i + 1] = copy[i + 1], copy[i]; save(copy) end, i == #shown } } })
  end
  local hidden = {}
  for _, id in ipairs(o.all) do if not is_shown[id] then hidden[#hidden + 1] = id end end
  if #hidden > 0 then
    rows[#rows + 1] = M.section_row(o.hidden_title or tr("Hidden"))
    for _, id in ipairs(hidden) do
      rows[#rows + 1] = item_row(M, A, { label = o.name(id), sub = o.sub and o.sub(id) or nil, icon = o.icon and o.icon(id),
        dim = true, toggle = false,
        on_toggle = function()
          local copy = {}
          for k, v in ipairs(shown) do copy[k] = v end
          copy[#copy + 1] = id
          save(copy)
        end })
    end
  end
  return rows
end

-- ---------------------------------------------------------------- @topbar

C.topbar = {}
function C.topbar.page(M, A)
  local rows = {}
  rows[#rows + 1] = note_row(A, tr("Left to right, as in the top bar above. Switch an item off to hide it; ‹ and › move it. \"You\" is your picture: tap it in the top bar to switch user, lock the reader or change your picture."))
  rows[#rows + 1] = M.section_row(tr("Shown"))
  for _, r in ipairs(arrange_rows(M, A, {
      shown = ui.topbar_items(), all = ui.TOPBAR_ITEMS,
      name = function(id) return ui.TOPBAR_NAMES[id] or id end,
      sub = function(id)
        return ({ clock = tr("The time. Tap: the calendar"), date = tr("The day and month. Tap: the calendar"), bell = tr("Tap for your notifications"),
                  wifi = tr("Tap: on or off. Hold: networks"), light = tr("Tap: brightness and colour"),
                  battery = tr("Tap: level and time left"), user = tr("Your picture: switch user, lock, change picture") })[id]
      end,
      save = function(list) set("ui.topbar", table.concat(list, ",")) end })) do rows[#rows + 1] = r end
  rows[#rows + 1] = button_row(A, tr("Back to the usual top bar"), function() set("ui.topbar", ui.TOPBAR_DEFAULT); M.rerender("text") end)
  return rows, M.HEADER_H, tr("Top bar")
end

-- ---------------------------------------------------------------- @dock

C.SECTIONS = { library = tr("Library"), reading = tr("Reading"), apps = tr("Apps"), settings = tr("Settings") }
C.DOCK_DEFAULT = { "library", "reading", "apps", "settings" }

--- The home screen bar: section ids and "app:<id>", left to right (Settings always in it).
function C.dock_entries()
  local v = gx.settings.get("home.dock")
  local t, seen = {}, {}
  if type(v) == "string" and v ~= "" then
    for e in v:gmatch("[^,]+") do
      e = e:gsub("^%s+", ""):gsub("%s+$", "")
      local app = e:match("^app:(.+)$")
      local ok = (C.SECTIONS[e] ~= nil) or (app and gx.packages.get(app) ~= nil)
      if ok and not seen[e] then t[#t + 1] = e; seen[e] = true end
    end
  end
  if #t == 0 then for _, e in ipairs(C.DOCK_DEFAULT) do t[#t + 1] = e end end
  local has = false
  for _, e in ipairs(t) do if e == "settings" then has = true end end
  if not has then t[#t + 1] = "settings" end          -- always: the way back to these settings
  return t
end

local function dock_name(e)
  local app = e:match("^app:(.+)$")
  if app then local p = gx.packages.get(app); return p and p.name or app end
  return C.SECTIONS[e] or e
end

C.dock = {}
function C.dock.page(M, A)
  local rows = {}
  local shown = C.dock_entries()
  rows[#rows + 1] = note_row(A, tr("Left to right, as at the bottom of the home screen. Settings always stays (so you can come back here). Add your favourite apps: a tap on them in the bar opens them. At most 6."))
  rows[#rows + 1] = M.section_row(tr("Shown"))
  local all = { "library", "reading", "apps", "settings" }
  for _, e in ipairs(shown) do if e:match("^app:") then all[#all + 1] = e end end
  for _, r in ipairs(arrange_rows(M, A, {
      shown = shown, all = all, name = dock_name,
      sub = function(e) return e:match("^app:") and tr("App") or tr("Section of the home screen") end,
      icon = function(e)
        local app = e:match("^app:(.+)$")
        if app then return gx.image.icon(app, 64) end
        return A.icon(e, 64)
      end,
      locked = function(e) return e == "settings" end,
      save = function(list)
        local has = false
        for _, e in ipairs(list) do if e == "settings" then has = true end end
        if not has then ui.toast(tr("Settings stays in the bar"), 2000) return end
        set("home.dock", table.concat(list, ","))
      end })) do rows[#rows + 1] = r end
  if #shown < 6 then
    rows[#rows + 1] = button_row(A, tr("+ Add an app"), function()
      local opts, have = {}, {}
      for _, e in ipairs(shown) do have[e] = true end
      for _, p in ipairs(gx.packages.list("app")) do
        if p.id ~= "org.glyphex.setup" and not have["app:" .. p.id] then opts[#opts + 1] = { id = p.id, label = p.name, sub = p.description } end
      end
      table.sort(opts, function(a, b) return a.label:lower() < b.label:lower() end)
      if #opts == 0 then ui.toast(tr("No more apps to add"), 2000) return end
      ui.choose{ title = tr("Add to the bar"), options = opts, on_choose = function(id)
        local list = C.dock_entries()
        table.insert(list, #list, "app:" .. id)          -- before Settings when it is last
        set("home.dock", table.concat(list, ","))
        M.rerender("text")
      end }
    end, true)
  end
  rows[#rows + 1] = button_row(A, tr("Back to the usual bar"), function() set("home.dock", ""); M.rerender("text") end)
  return rows, M.HEADER_H, tr("Home screen bar")
end

-- ---------------------------------------------------------------- @wallpaper

local function wallpaper_file()
  return (gx.paths and gx.paths.home or "/home/reader") .. "/.local/share/glyphex/wallpaper.png"
end

C.wallpaper = {}
function C.wallpaper.page(M, A)
  local rows = {}
  local cur = gx.settings.get("ui.wallpaper") or ""
  local fade = tonumber(gx.settings.get("ui.wallpaper_fade")) or 60
  local w, m = A.CONTENT.w, A.M
  rows[#rows + 1] = note_row(A, tr("A picture behind your apps on the home screen. It is lightened so the names stay readable; on E Ink a calm picture with few details works best."))
  if cur ~= "" then
    rows[#rows + 1] = { h = 520, build = function(parent, y)
      local v = parent:add(ui.View{ x = 0, y = y, w = w, h = 520 })
      function v:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        local img = gx.image.load(cur)
        if img then
          local pw, ph = 360, 480
          local t = img:cover(pw, ph)
          if t then t:fade(fade); S.image(t, (w - pw) // 2, y + 20); S.rrect_outline((w - pw) // 2 - 3, y + 17, pw + 6, ph + 6, 8, 3, ui.BLACK) end
        end
      end
    end }
    rows[#rows + 1] = item_row(M, A, { label = tr("Brightness"), sub = trf("%s %% lighter", fade), buttons = {
      { tr("Darker"), function() set("ui.wallpaper_fade", tostring(math.max(0, fade - 10))); M.rerender("text") end, fade <= 0 },
      { tr("Lighter"), function() set("ui.wallpaper_fade", tostring(math.min(90, fade + 10))); M.rerender("text") end, fade >= 90 } } })
  end
  rows[#rows + 1] = button_row(A, cur ~= "" and tr("Choose another picture") or tr("Choose a picture"), function()
    ui.pick_image{ title = tr("Wallpaper"), on_pick = function(path)
      local img = gx.image.load(path)
      if not img then ui.toast(tr("Cannot open that picture"), 2500) return end
      local c = img:cover(A.CONTENT.w, A.CONTENT.h)
      local file = wallpaper_file()
      gx.fs.mkdir(file:match("^(.*)/[^/]+$"))
      if not c or not c:save(file) then ui.toast(tr("Could not save the wallpaper"), 2500) return end
      set("ui.wallpaper", file)
      ui.toast(tr("Wallpaper set: see it under Apps"), 2500)
      M.rerender("text")
    end }
  end, true)
  if cur ~= "" then
    rows[#rows + 1] = button_row(A, tr("No wallpaper"), function() set("ui.wallpaper", ""); gx.fs.remove(wallpaper_file()); M.rerender("text") end)
  end
  return rows, M.HEADER_H, tr("Wallpaper")
end

-- ---------------------------------------------------------------- @screens

local SCREENS = {
  { id = "sleep", name = tr("Sleep screen"), hint = tr("While the reader sleeps (unless Settings > Power keeps the current page).") },
  { id = "off", name = tr("Power-off screen"), hint = tr("Stays on the screen after powering off: E Ink needs no power to keep it.") },
  { id = "restart", name = tr("Restart screen"), hint = tr("While GlyphexOS restarts.") },
  { id = "lock", name = tr("Lock screen"), hint = tr("The picture goes behind the PIN or password (lightened); the text shows under the date, e.g. who to call if it is found.") },
}

C.screens = {}
function C.screens.page(M, A)
  local rows = {}
  rows[#rows + 1] = note_row(A, tr("Your own picture and text on each screen. A picture fills the screen; the text shows on a card over it, or alone in the middle. These pictures are not encrypted: they show before an encrypted home folder is open."))
  for _, sc in ipairs(SCREENS) do
    local info = gx.system.screen(sc.id) or {}
    rows[#rows + 1] = M.section_row(sc.name)
    rows[#rows + 1] = note_row(A, sc.hint)
    rows[#rows + 1] = item_row(M, A, { label = tr("Picture"), sub = info.picture and tr("Your picture") or tr("None (the usual screen)"),
      buttons = {
        { info.picture and tr("Change") or tr("Choose"), function()
            ui.pick_image{ title = sc.name, on_pick = function(path)
              local ok, err = gx.system.set_screen_picture(sc.id, path)
              ui.toast(ok and tr("Picture set") or tostring(err), 2500)
              M.rerender("text")
            end }
          end },
        { tr("Remove"), function() gx.system.set_screen_picture(sc.id, nil); M.rerender("text") end, not info.picture } } })
    local key = "screens." .. sc.id .. ".text"
    rows[#rows + 1] = item_row(M, A, { label = tr("Text"), sub = (info.text or "") ~= "" and info.text or tr("None"),
      buttons = {
        { tr("Edit"), function()
            ui.edit_text{ title = trf("%s: text", sc.name), text = info.text or "", multiline = false, max_len = 150,
              placeholder = sc.id == "lock" and tr("If found, please call …") or tr("Your text"),
              on_done = function(t) set(key, (t:gsub("[\r\n\t]", " "))); M.rerender("text") end }
          end },
        { tr("Clear"), function() set(key, ""); M.rerender("text") end, (info.text or "") == "" } } })
  end
  return rows, M.HEADER_H, tr("Screens")
end

C.item_row, C.note_row, C.button_row = item_row, note_row, button_row
return C
