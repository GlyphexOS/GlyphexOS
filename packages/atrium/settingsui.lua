--[[
Atrium: the Settings tab.

Entirely generic: it shows whatever the system's settings registry
(gx.settings) contains - categories, then each setting drawn according to
its type (bool, int, enum, action, info). New settings added to GlyphexOS
appear here without changes to Atrium.
]]

local ui = require("ui")
local S = gx.screen

local M = {}
local A
M.custom = {}               -- "@name" pages, filled below
local stack = {}            -- navigation: { build = fn, title = str, page = n }
local cur_view, cur_pages, cur_page = nil, nil, 1

local HEADER_H = 96
local render                -- forward

-- ---------------------------------------------------------------- shared bits

local function chevron(x, y, h)
  local f = ui.font(44, true)
  S.text(x - f:width("›"), y + (h - f:height()) // 2, "›", f, ui.DARK)
end

--- Header with a back arrow and a title (sub-pages).
local Header = ui.class(ui.View)
function Header:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local back = A.icon("back", 44)
  if back then S.image(back, A.M - 8, self.y + (self.h - 44) // 2) end
  local f = ui.font(34, true)
  S.text_ellipsis(A.M + 52, self.y + (self.h - f:height()) // 2, self.title, f, self.w - 2 * A.M - 60)
  S.fill(A.M, self.y + self.h - 2, self.w - 2 * A.M, 2, ui.LIGHT)
end
function Header:on_tap(x)
  if x < self.w // 2 then M.back() end
end

local function note(s)
  local t = {}
  if s.future then t[#t + 1] = tr("Used by the reader (coming soon).") end
  if s.restart then t[#t + 1] = tr("Takes effect after a restart.") end
  return table.concat(t, " ")
end

local function help_text(s)
  local h = s.help or ""
  local n = note(s)
  if n ~= "" then h = (h ~= "" and (h .. " ") or "") .. n end
  return h
end

-- ---------------------------------------------------------------- rows

-- Each row: height and a function that adds its views at (y).
local function row_for(s, w)
  local m = A.M
  local fl, fh, fv = ui.font(30, true), ui.font(22, false), ui.font(28, false)
  local help = help_text(s)
  local help_lines = help ~= "" and math.min(3, fh:lines(help, w - 2 * m - 140, 3)) or 0
  local help_h = help_lines * (fh:height() + 2)

  if s.type == "bool" then
    local h = 36 + fl:height() + 6 + help_h + 30
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        S.text_ellipsis(m, y + 36, s.label, fl, w - 2 * m - 140)
        if help ~= "" then S.text_wrap(m, y + 36 + fl:height() + 6, help, fh, w - 2 * m - 140, 3, 2, ui.DARK) end
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      local t = row:add(ui.Toggle{ x = w - m - 96, y = y + (h - 52) // 2, value = s.value })
      t.on_change = function(_, v)
        local ok, err = gx.settings.set(s.key, v)
        if not ok then ui.toast(err) end
      end
      function row:on_tap() t:on_tap() end
    end
  elseif s.type == "int" then
    local slider = (s.max - s.min) // (s.step or 1) > 12
    local h = 30 + fl:height() + 14 + 76 + (help ~= "" and (8 + help_h) or 0) + 26
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      local value_x = w - m
      function row:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        S.text_ellipsis(m, y + 30, s.label, fl, w - 2 * m - 200)
        if slider then
          local v = tostring(self.value or s.value) .. (s.unit ~= "" and (" " .. s.unit) or "")
          S.fill(w - m - 200, y + 30, 200, fl:height(), ui.WHITE)
          S.text(value_x - fv:width(v), y + 30, v, fv, ui.DARK)
        end
        if help ~= "" then
          S.text_wrap(m, y + 30 + fl:height() + 14 + 76 + 8, help, fh, w - 2 * m, 3, 2, ui.DARK)
        end
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      local cy = y + 30 + fl:height() + 14
      if slider then
        local sl = row:add(ui.Slider{ x = m - 12, y = cy, w = w - 2 * m + 24, min = s.min, max = s.max,
                                       step = s.step, value = s.value })
        sl.on_preview = function(_, v)
          row.value = v
          row:draw_self(); for _, c in ipairs(row.children) do c:draw() end
          if s.key == "light.brightness" then gx.light.preview(v)
          elseif s.key == "light.warmth" then gx.light.preview(gx.light.get().brightness, v) end
        end
        sl.on_change = function(_, v)
          row.value = v
          local ok, err = gx.settings.set(s.key, v)
          if not ok then ui.toast(err) end
          row:redraw("text")
        end
      else
        local st = row:add(ui.Stepper{ x = m, y = cy, w = math.min(440, w - 2 * m), value = s.value,
                                        min = s.min, max = s.max, step = s.step, unit = s.unit })
        st.on_change = function(_, v)
          local ok, err = gx.settings.set(s.key, v)
          if not ok then ui.toast(err) end
        end
      end
    end
  elseif s.type == "enum" then
    local vd = s.value_detail
    local vd_h = vd and (fh:height() + 4) or 0
    local h = 30 + fl:height() + 6 + fv:height() + vd_h + (help ~= "" and (8 + help_h) or 0) + 28
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self(pressed)
        S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
        S.text_ellipsis(m, y + 30, s.label, fl, w - 2 * m - 60)
        local vl = s.value_label or s.value or ""
        if s.value_group and s.grouped and not s.value_group:find("^Other") then vl = vl .. "  (" .. s.value_group .. ")" end
        S.text_ellipsis(m, y + 30 + fl:height() + 6, vl, fv, w - 2 * m - 60, ui.DARK)
        if vd then S.text_ellipsis(m, y + 30 + fl:height() + 6 + fv:height() + 4, vd, fh, w - 2 * m - 60, ui.DARK) end
        if help ~= "" then
          S.text_wrap(m, y + 30 + fl:height() + 6 + fv:height() + vd_h + 8, help, fh, w - 2 * m - 60, 3, 2, ui.MID)
        end
        chevron(w - m, y, h)
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      function row:on_tap()
        self:draw_self(true); S.refresh_sync("fast")
        M.push(function() return M.options_page(s) end, s.label)
      end
    end
  elseif s.type == "action" then
    local h = 30 + 92 + (help ~= "" and (10 + help_h) or 0) + 26
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        if help ~= "" then S.text_wrap(m, y + 30 + 92 + 10, help, fh, w - 2 * m, 3, 2, ui.DARK) end
      end
      local b = row:add(ui.Button{ x = m, y = y + 30, w = w - 2 * m, h = 92, label = s.label })
      b.on_tap = function()
        local run = function()
          if s.key == "storage.refresh_library" then ui.toast(tr("Looking for new files…"), 800); S.refresh_sync("fast") end
          local ok, err = gx.settings.action(s.key)
          if not ok then ui.toast(err)
          elseif s.key == "update.check_now" then M.watch_update_check()
          elseif s.key == "storage.refresh_library" then
            local n = #gx.books.list()
            render("text")
            ui.toast(trf("Library refreshed: %s", trn("%s file", "%s files", n)), 2500)
          end
        end
        if s.key == "system.power_off" or s.key == "system.restart" or s.key == "system.boot_menu" then
          ui.dialog{ title = s.label, text = s.key == "system.boot_menu"
              and tr("Atrium will close and the GlyphexOS boot menu opens.") or tr("Are you sure?"),
            buttons = { { label = tr("Cancel") }, { label = s.label, on_tap = run } } }
        else
          run()
        end
      end
    end
  elseif s.type == "page" or s.type == "text" then
    local vtext
    if s.type == "text" then
      if s.secret then vtext = (s.value or "") ~= "" and string.rep("•", 8) or tr("Not set")
      else vtext = (s.value or "") ~= "" and s.value or tr("Not set") end
    else
      vtext = s.value ~= "" and s.value or nil
    end
    local vh = vtext and (fv:height() + 6) or 0
    local h = 30 + fl:height() + vh + (help ~= "" and (8 + help_h) or 0) + 28
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self(pressed)
        S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
        S.text_ellipsis(m, y + 30, s.label, fl, w - 2 * m - 60)
        if vtext then S.text_ellipsis(m, y + 30 + fl:height() + 6, vtext, fv, w - 2 * m - 60, ui.DARK) end
        if help ~= "" then S.text_wrap(m, y + 30 + fl:height() + vh + 8, help, fh, w - 2 * m - 60, 3, 2, ui.MID) end
        chevron(w - m, y, h)
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      function row:on_tap()
        self:draw_self(true); S.refresh_sync("fast")
        if s.type == "page" then
          M.open_page(s.page, s.label)
        else
          ui.ask_text{ title = s.label, text = s.secret and "" or (s.value or ""), mask = s.secret, max_len = s.max,
            placeholder = s.secret and tr("Leave empty for no password") or "",
            hint = s.help, done_label = tr("Save"),
            on_done = function(t)
              local ok, err = gx.settings.set(s.key, t)
              if not ok then ui.toast(err) else ui.toast(s.label .. (t == "" and tr(" cleared") or tr(" saved"))) end
              render("full")
            end }
        end
      end
    end
  else -- info
    local lines = math.min(4, fv:lines(tostring(s.value or ""), w - 2 * m, 4))
    local h = 24 + fh:height() + 6 + lines * (fv:height() + 2) + 24
    return h, function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        S.text(m, y + 24, s.label, ui.font(24, true), ui.DARK)
        S.text_wrap(m, y + 24 + fh:height() + 6, tostring(s.value or ""), fv, w - 2 * m, 4, 2, ui.BLACK)
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
    end
  end
end

-- ---------------------------------------------------------------- paged stack of rows

--[[ Build pages from rows of different heights. Returns a view that shows
     page 'page' and flips on swipe / footer taps. ]]
local function paged(rows, top, title, page)
  local c = A.CONTENT
  local area_y = c.y + top
  local area_h = c.h - top - 72
  local pages = { {} }
  local used = 0
  for _, r in ipairs(rows) do
    if used + r.h > area_h and #pages[#pages] > 0 then pages[#pages + 1] = {}; used = 0 end
    table.insert(pages[#pages], r)
    used = used + r.h
  end
  page = math.min(page or 1, #pages)
  local view = ui.View{ x = c.x, y = c.y, w = c.w, h = c.h, bg = ui.WHITE }
  if title then view:add(Header{ x = c.x, y = c.y, w = c.w, h = HEADER_H, title = title }) end
  local y = area_y
  for _, r in ipairs(pages[page]) do
    r.build(view, y)
    y = y + r.h
  end
  if #pages > 1 then
    local foot = view:add(ui.View{ x = c.x, y = c.y + c.h - 72, w = c.w, h = 72 })
    function foot:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local f, a = ui.font(26), ui.font(44, true)
      local t = trf("Page %d of %d", page, #pages)
      S.text((self.w - f:width(t)) // 2, self.y + (self.h - f:height()) // 2, t, f, ui.DARK)
      if page > 1 then S.text(A.M, self.y + (self.h - a:height()) // 2, "‹", a) end
      if page < #pages then S.text(self.w - A.M - a:width("›"), self.y + (self.h - a:height()) // 2, "›", a) end
    end
    function foot:on_tap(x)
      if x < self.w // 3 then M.flip(-1) elseif x > self.w * 2 // 3 then M.flip(1) end
    end
  end
  return view, #pages, page
end

-- ---------------------------------------------------------------- pages

local function categories_page()
  local cats = gx.settings.categories()
  local rows = {}
  local w = A.CONTENT.w
  for _, cat in ipairs(cats) do
    local h = 136
    rows[#rows + 1] = { h = h, build = function(parent, y)
      local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function row:draw_self(pressed)
        S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
        local ic = A.icon(cat.icon, 60)
        if ic then S.image(ic, A.M, y + (h - 60) // 2, ui.BLACK) end
        local x = A.M + 60 + 32
        local fl, fd = ui.font(32, true), ui.font(24, false)
        S.text(x, y + 28, cat.label, fl)
        S.text_ellipsis(x, y + 28 + fl:height() + 4, cat.description, fd, w - x - A.M - 60, ui.DARK)
        chevron(w - A.M, y, h)
        S.fill(x, y + h - 1, w - x - A.M, 1, ui.LIGHT)
      end
      function row:on_tap()
        self:draw_self(true); S.refresh_sync("fast")
        M.push(function() return M.category_page(cat) end, cat.label, cat.id == "network" or cat.id == "usb")
      end
    end }
  end
  return rows, 16, nil
end

local function section_row(title)
  local h = 84
  return { h = h, build = function(parent, y)
    local row = parent:add(ui.View{ x = 0, y = y, w = A.CONTENT.w, h = h })
    function row:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local f = ui.font(24, true)
      S.text(A.M, y + h - f:height() - 12, ui.upper(title), f, ui.DARK)
      S.fill(A.M, y + h - 4, self.w - 2 * A.M, 3, ui.BLACK)
    end
  end }
end

-- "Settings of <reading manager>": the rows below it belong to that package
-- "Check now" (0.11): say clearly what the check found. The notification of a
-- new version comes too; this dialog answers the tap itself, and "Up to date"
-- or an error no longer only changes one gray status line.
local check_watch
function M.watch_update_check()
  if check_watch then ui.cancel(check_watch) end
  local t0 = gx.uptime()
  local toast = ui.toast(tr("Looking for updates…"), 60000)
  check_watch = ui.every(1000, function()
    local u = gx.update and gx.update.status() or {}
    if u.state == "checking" and gx.uptime() - t0 < 120000 then return end
    ui.cancel(check_watch); check_watch = nil
    if toast then ui.close_overlay(toast) end
    render("text")
    if u.state == "available" or u.state == "ready" or u.state == "downloading" then
      local what = u.state == "ready" and tr("is downloaded and ready to install") or tr("is available")
      ui.dialog{ title = trf("GlyphexOS %s %s", (u.latest or ""), what),
        text = trf("%sYou have GlyphexOS %s.", ((u.notes or "") ~= "" and (u.notes .. "\n\n") or ""), (u.current or gx.version)),
        buttons = { { label = tr("Later") }, { label = u.state == "ready" and tr("Install…") or tr("Update…"), on_tap = ui.software_update } } }
    elseif u.state == "up_to_date" then
      local apps = (u.app_updates or 0) > 0 and (trf("\n\nApp updates: %s (App Store > Updates).", u.app_names)) or ""
      ui.dialog{ title = tr("GlyphexOS is up to date"), text = trf("You have the newest version, %s.", (u.current or gx.version)) .. apps,
        buttons = { { label = tr("OK") } } }
    else
      ui.dialog{ title = tr("Could not look for updates"), text = (u.error ~= "" and u.error) or tr("Check Wi-Fi and try again."),
        buttons = { { label = tr("OK") } } }
    end
  end)
end

function M.owner_row(id)
  local p = gx.packages.get(id) or { name = id, version = "" }
  local h = 150
  return { h = h, build = function(parent, y)
    local row = parent:add(ui.View{ x = 0, y = y, w = A.CONTENT.w, h = h })
    function row:draw_self()
      local w = self.w
      S.fill(self.x, self.y, w, h, ui.WHITE)
      S.rrect(A.M, y + 24, w - 2 * A.M, h - 36, 18, ui.LIGHT)
      local ic = gx.image.icon(id, 72)
      local x = A.M + 24
      if ic then S.image(ic, x, y + 24 + (h - 36 - 72) // 2); x = x + 72 + 24 end
      local f, fs = ui.font(30, true), ui.font(22)
      S.text_ellipsis(x, y + 46, trf("%s settings", p.name), f, w - x - A.M - 20)
      S.text_ellipsis(x, y + 46 + f:height() + 4, trf("From the reading manager chosen above %s", (p.version or "")),
                      fs, w - x - A.M - 20, ui.DARK)
    end
  end }
end

function M.category_page(cat)
  local rows = {}
  local section, owner
  for _, s in ipairs(gx.settings.list(cat.id)) do
    if not s.advanced or M.show_advanced then
      if s.owner and s.owner ~= owner then
        owner = s.owner
        rows[#rows + 1] = M.owner_row(s.owner)
        section = nil
      end
      if s.section and s.section ~= section then rows[#rows + 1] = section_row(s.section) end
      section = s.section
      local h, build = row_for(s, A.CONTENT.w)
      rows[#rows + 1] = { h = h, build = build }
    end
  end
  return rows, HEADER_H, cat.label
end

--- Open a page by id: a (hidden) settings category, or "@name" for pages
--- drawn by Atrium itself (e.g. "@wifi": the network list).
function M.open_page(page, title)
  if page == "@whatsnew" then ui.whats_new{ to = gx.version, only = true } return end
  if page:sub(1, 1) == "@" then
    local mod = M.custom[page]
    if mod then M.push(function() return mod.page(M, A) end, title, true); stack[#stack].custom = page end
    return
  end
  for _, c in ipairs(gx.settings.categories(true)) do
    if c.id == page then M.push(function() return M.category_page(c) end, title or c.label); return end
  end
end

--[[ Options of an enum. Options that carry a 'group' (e.g. time zones:
     region -> city) are picked in two steps: first the group, then the
     option. Options may carry a 'detail' second line. ]]
function M.options_page(s, group)
  s = gx.settings.describe(s.key)
  local rows = {}
  local w = A.CONTENT.w

  if s.grouped and not group then
    local groups, count = {}, {}
    for _, o in ipairs(s.options or {}) do
      local g = o.group or tr("Other")
      if not count[g] then groups[#groups + 1] = g; count[g] = 0 end
      count[g] = count[g] + 1
    end
    for _, g in ipairs(groups) do
      local h = 116
      local cur = g == s.value_group
      rows[#rows + 1] = { h = h, build = function(parent, y)
        local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
        function row:draw_self(pressed)
          S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
          local f, fd = ui.font(30, cur), ui.font(22)
          S.text_ellipsis(A.M, y + 22, g, f, w - 2 * A.M - 60)
          local sub = trn("%s choice", "%s choices", count[g])
          if cur then sub = trf("Current: %s", (s.value_label or "")) end
          S.text_ellipsis(A.M, y + 22 + f:height() + 6, sub, fd, w - 2 * A.M - 60, ui.DARK)
          chevron(w - A.M, y, h)
          S.fill(A.M, y + h - 1, w - 2 * A.M, 1, ui.LIGHT)
        end
        function row:on_tap()
          self:draw_self(true); S.refresh_sync("fast")
          M.push(function() return M.options_page(s, g) end, g)
        end
      end }
    end
    return rows, HEADER_H, s.label
  end

  for _, o in ipairs(s.options or {}) do
    if not group or (o.group or tr("Other")) == group then
      local h = o.detail and 124 or 104
      rows[#rows + 1] = { h = h, build = function(parent, y)
        local row = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
        function row:draw_self(pressed)
          local sel = o.value == s.value
          S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
          local r = 22
          local cx, cy = A.M + r, y + h // 2
          S.circle(cx, cy, r, ui.BLACK, 3)
          if sel then S.circle(cx, cy, r - 9, ui.BLACK) end
          local f = ui.font(30, sel)
          local tx = A.M + 2 * r + 28
          if o.detail then
            local fd = ui.font(22)
            local ty = y + (h - f:height() - 6 - fd:height()) // 2
            S.text_ellipsis(tx, ty, o.label, f, w - tx - A.M)
            S.text_ellipsis(tx, ty + f:height() + 6, o.detail, fd, w - tx - A.M, ui.DARK)
          else
            S.text_ellipsis(tx, y + (h - f:height()) // 2, o.label, f, w - tx - A.M)
          end
          S.fill(A.M, y + h - 1, w - 2 * A.M, 1, ui.LIGHT)
        end
        function row:on_tap()
          local ok, err = gx.settings.set(s.key, o.value)
          if not ok then ui.toast(err); return end
          if group then table.remove(stack) end      -- leave both the city and the region page
          M.back()
        end
      end }
    end
  end
  return rows, HEADER_H, group or s.label
end

M.row_for = function(s, w) return row_for(s, w) end
M.section_row = section_row
M.chevron = chevron
M.HEADER_H = HEADER_H
M.rerender = function(kind) render(kind) end

-- ---------------------------------------------------------------- navigation

render = function(kind)
  local top = stack[#stack]
  ui.wifi_quiet = false                 -- the Networks page sets it again while it is shown
  local rows, header_h, title = top.build()
  cur_view, cur_pages, top.page = paged(rows, header_h, title, top.page)
  A.set_content(cur_view, tr("Settings"), kind)
end

function M.push(build, title, wifi_aware)
  stack[#stack + 1] = { build = build, title = title, page = 1, wifi_aware = wifi_aware }
  render("full")
end

function M.back()
  if #stack > 1 then
    table.remove(stack)
    render("full")
  end
end

function M.flip(d)
  local top = stack[#stack]
  local p = math.max(1, math.min(cur_pages, top.page + d))
  if p ~= top.page then
    top.page = p
    render("text")
  end
end

function M.show(a)
  A = a
  M.custom["@wifi"] = M.custom["@wifi"] or require("wifiui")
  M.custom["@storage"] = M.custom["@storage"] or require("storageui")
  M.custom["@users"] = M.custom["@users"] or require("usersui")
  M.custom["@vpn"] = M.custom["@vpn"] or require("vpnui")
  if not M.custom["@battery_usage"] then
    local bu = require("batteryui")
    M.custom["@battery_usage"] = { page = bu.usage }
    M.custom["@running"] = { page = bu.running }
  end
  local cz = require("customizeui")
  M.custom["@topbar"], M.custom["@dock"], M.custom["@wallpaper"], M.custom["@screens"] = cz.topbar, cz.dock, cz.wallpaper, cz.screens
  stack = { { build = categories_page, title = tr("Settings"), page = 1 } }
  render("full")
end

function M.on_wifi(what)
  local top = stack[#stack]
  if not (top and top.wifi_aware) then return end
  local wifi = M.custom["@wifi"]
  if top.custom == "@wifi" and wifi and wifi.on_wifi then wifi.on_wifi(what, M) end
  render("text")
end

function M.on_reselect()
  M.show(A)
end

function M.on_swipe(dir)
  if dir == "left" or dir == "up" then M.flip(1)
  elseif dir == "down" then M.flip(-1)
  elseif dir == "right" then
    local top = stack[#stack]
    if top.page > 1 then M.flip(-1) else M.back() end
  end
end

-- Values shown on the current page changed (e.g. the clock): rebuild it.
function M.on_setting(key)
  if #stack > 1 then render("text") end
end

return M
