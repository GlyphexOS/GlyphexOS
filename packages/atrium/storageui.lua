--[[
Atrium: Settings > Storage > What uses the space (the "@storage" page).

  ┌ summary ─────────────────────────────────────┐
  │ 2.1 GB used · 5.3 GB free of 7.4 GB          │
  │ ███████▓▓▓▓▒▒▒░░░                            │   one bar, the biggest categories
  └──────────────────────────────────────────────┘
  WHAT IS ON THE CARD        every category, biggest first, with its share
  APPS                       each app: the app itself, its data, its cache

A category opens its biggest files (open or delete them) and the clean-up
that fits it: caches, old logs, reading statistics, a downloaded update.
Measuring walks the whole card (gx.storage.usage, a few seconds on a full
card); the result is kept for a minute so going back and forth is instant.
Limits for logs and statistics are in the Storage settings themselves.
]]

local ui = require("ui")
local S = gx.screen

local P = {}
local cache, cache_at, apps_cache = nil, -1e9, nil

-- grays for the bar: distinct on E Ink, darkest for the biggest
local SHADES = { 0x00, 0x44, 0x77, 0xAA, 0xCC }

local HINT = {
  books = "Your books (EPUB, MOBI, FB2, text). Delete what you have read, or keep them on a computer.",
  comics = "Comics and manga (CBZ, CBR, folders of pictures). Pictures take a lot of space.",
  documents = "PDF and other page documents.",
  notes = "Your highlights, notes and their exports. Small, and worth keeping.",
  pictures = "Pictures, screenshots and drawings.",
  downloads = "Files apps downloaded (browser, chat, torrents) that are not in your library.",
  apps = "The apps themselves. Built-in parts of GlyphexOS cannot be removed.",
  app_data = "What apps keep: chat history, offline pages, settings. Clearing it resets the app.",
  dictionaries = "Dictionaries you added, and the built-in English one.",
  fonts = "Fonts you added for reading.",
  stats = "Your reading sessions (calendar, streaks, time read). How long they are kept is a setting below.",
  cache = "Book covers, web pages and other files apps can make again. Safe to clear at any time.",
  logs = "What the system writes about itself, to find problems. Limited by the log settings.",
  updates = "A downloaded GlyphexOS update. Deleted after it is installed; it is downloaded again if needed.",
  system = "GlyphexOS itself: programs, fonts, the built-in packages. Needed to start.",
  other_users = "The home folders of the other people using this reader.",
  other = "Everything else in your home folder.",
}

local function size(n) return ui.size_text(n or 0) end

local function measure(force)
  if not force and cache and gx.uptime() - cache_at < 60000 then return cache end
  cache = gx.storage.usage()
  apps_cache = gx.storage.apps()
  cache_at = gx.uptime()
  return cache
end

function P.invalidate() cache = nil end

local function sorted_cats(u)
  local t = {}
  for _, c in ipairs(u.categories) do if c.bytes > 0 then t[#t + 1] = c end end
  table.sort(t, function(a, b) return a.bytes > b.bytes end)
  return t
end

local function text_row(M, w, text, h)
  local f = ui.font(24)
  local lines = math.min(6, f:lines(text, w - 2 * M, 6))
  h = h or (24 + lines * (f:height() + 2) + 16)
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(M, y + 20, text, f, w - 2 * M, 6, 2, ui.DARK)
    end
  end }
end

local function button_row(w, m, buttons)
  return { h = 128, build = function(parent, y)
    local n = #buttons
    local bw = (w - 2 * m - (n - 1) * 24) // n
    for i, b in ipairs(buttons) do
      local btn = parent:add(ui.Button{ x = m + (i - 1) * (bw + 24), y = y + 20, w = bw, h = 88, label = b.label,
                                        style = b.filled and "filled" or "outline", disabled = b.disabled })
      btn.on_tap = b.fn
    end
  end }
end

-- ---------------------------------------------------------------- the overview

local function summary_row(u, w, m)
  local h = 250
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local used = u.total - u.free
      local fb, fs = ui.font(40, true), ui.font(26)
      S.text(m, y + 24, size(used) .. " used", fb)
      local t = size(u.free) .. " free of " .. size(u.total)
      S.text(w - m - fs:width(t), y + 24 + fb:height() - fs:height() - 4, t, fs, ui.DARK)
      -- the bar
      local bx, by, bw, bh = m, y + 24 + fb:height() + 22, w - 2 * m, 56
      S.rrect(bx, by, bw, bh, 14, 0xEE)
      local x = bx
      for i, c in ipairs(sorted_cats(u)) do
        local cw = math.min(bx + bw - x, math.floor(c.bytes / math.max(1, u.total) * bw + 0.5))
        if cw >= 2 then
          S.fill(x, by, math.min(cw, bx + bw - x), bh, SHADES[math.min(i, #SHADES)])
          x = x + cw
        end
      end
      S.rrect_outline(bx, by, bw, bh, 14, 3, ui.BLACK)
      -- legend: the five biggest
      local lf = ui.font(22)
      local lx, ly = bx, by + bh + 20
      for i, c in ipairs(sorted_cats(u)) do
        if i > 5 then break end
        local label = c.label:gsub(" %(.*%)", "")
        local lw = 30 + lf:width(label) + 30
        if lx + lw > bx + bw then lx = bx; ly = ly + lf:height() + 10 end
        S.fill(lx, ly + 4, 22, 22, SHADES[math.min(i, #SHADES)])
        S.rect(lx, ly + 4, 22, 22, 2, ui.BLACK)
        S.text(lx + 30, ly, label, lf, ui.DARK)
        lx = lx + lw
      end
    end
  end }
end

local function cat_row(c, u, w, m, on_tap)
  local h = 118
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self(pressed)
      S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
      local f, fs = ui.font(30, true), ui.font(22)
      local right = size(c.bytes)
      S.text_ellipsis(m, y + 18, c.label, f, w - 2 * m - f:width(right) - 70)
      S.text(w - m - 50 - f:width(right), y + 18, right, f)
      local pct = math.min(100, c.bytes / math.max(1, u.total) * 100)
      local sub = (c.files == 1 and "1 file" or (c.files .. " files")) ..
                  " · " .. (pct < 0.1 and "< 0.1" or string.format("%.1f", pct)) .. " % of the card"
      S.text(m, y + 18 + f:height() + 6, sub, fs, ui.DARK)
      -- share of the used space
      local used = math.max(1, u.total - u.free)
      local bw = w - 2 * m - 50
      S.fill(m, y + h - 22, bw, 8, 0xEE)
      S.fill(m, y + h - 22, math.max(3, math.min(bw, math.floor(c.bytes / used * bw))), 8, ui.BLACK)
      local fc = ui.font(44, true)
      S.text(w - m - fc:width("›"), y + (h - fc:height()) // 2, "›", fc, ui.DARK)
    end
    function v:on_tap() self:draw_self(true); S.refresh_sync("fast"); on_tap(c) end
  end }
end

local function app_row(a, w, m, on_tap)
  local h = 112
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self(pressed)
      S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
      local ic = gx.image.icon(a.id, 72)
      if ic then S.image(ic, m, y + (h - ic:height()) // 2) end
      local x = m + 96
      local f, fs = ui.font(28, true), ui.font(22)
      local total = a.package + a.data + a.cache
      local right = size(total)
      S.text_ellipsis(x, y + 20, a.name, f, w - x - m - f:width(right) - 60)
      S.text(w - m - 50 - f:width(right), y + 20, right, f)
      local parts = { "app " .. size(a.package) }
      if a.data > 0 then parts[#parts + 1] = "data " .. size(a.data) end
      if a.cache > 0 then parts[#parts + 1] = "cache " .. size(a.cache) end
      if a.system then parts[#parts + 1] = "built in" end
      S.text_ellipsis(x, y + 20 + f:height() + 6, table.concat(parts, " · "), fs, w - x - m - 60, ui.DARK)
      local fc = ui.font(44, true)
      S.text(w - m - fc:width("›"), y + (h - fc:height()) // 2, "›", fc, ui.DARK)
      S.fill(x, y + h - 1, w - x - m, 1, ui.LIGHT)
    end
    function v:on_tap() self:draw_self(true); S.refresh_sync("fast"); on_tap(a) end
  end }
end

local function confirm(title, text, ok, fn)
  ui.dialog{ title = title, text = text, buttons = { { label = "Cancel" }, { label = ok, on_tap = fn } } }
end

local function cleaned(M, freed, msg)
  P.invalidate()
  ui.toast((msg or "Done") .. (freed and freed > 0 and (" · " .. size(freed) .. " freed") or ""), 3000)
  M.rerender("text")
end

local function clean(M, what)
  local freed, msg = gx.storage.clean(what)
  if not freed then ui.toast("Could not clean up: " .. tostring(msg), 3000) return end
  cleaned(M, freed, msg)
end

local function app_actions(M, a)
  local items = {}
  if a.cache > 0 then
    items[#items + 1] = { label = "Clear cache", icon = "refresh", sub = size(a.cache) .. " · the app makes it again",
      fn = function() clean(M, "app_cache:" .. a.id) end }
  end
  if a.data > 0 then
    items[#items + 1] = { label = "Clear data…", icon = "trash", danger = true,
      sub = size(a.data) .. " · settings, history, sign-ins", fn = function()
        confirm("Clear the data of " .. a.name .. "?",
          a.name .. " starts like new: its settings, history and sign-ins are deleted (" .. size(a.data) ..
          "). Your books and files elsewhere are not touched.", "Clear data",
          function() clean(M, "app_data:" .. a.id) end)
      end }
  end
  if not a.system then
    items[#items + 1] = { label = "Remove app…", icon = "trash", danger = true, fn = function()
      confirm("Remove " .. a.name .. "?", "You can install it again from the App Store.", "Remove", function()
        local ok, err = gx.packages.uninstall(a.id, true)
        if ok then cleaned(M, a.package + a.data + a.cache, a.name .. " removed") else ui.toast(tostring(err), 3000) end
      end)
    end }
  end
  local ok, icon = pcall(gx.image.icon, a.id, 132)
  ui.action_sheet{ title = a.name,
    subtitle = string.format("App %s · data %s · cache %s", size(a.package), size(a.data), size(a.cache)),
    image = ok and icon or nil,
    quick = { { label = "Open", icon = "play", fn = function() ui.launch(a.id) end } },
    items = #items > 0 and items or { { label = "Nothing to clean up", disabled = true } } }
end

-- ---------------------------------------------------------------- a category

local function short_path(p)
  local home = gx.paths and gx.paths.home or "/home/reader"
  if p:sub(1, #home + 1) == home .. "/" then return p:sub(#home + 2) end
  return p
end

local function item_row(it, w, m, on_tap)
  local h = 96
  return { h = h, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
    function v:draw_self(pressed)
      S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
      local f, fs = ui.font(26, true), ui.font(20)
      local name = it.path:match("([^/]+)$") or it.path
      local right = size(it.bytes)
      S.text_ellipsis(m, y + 14, name, f, w - 2 * m - f:width(right) - 30)
      S.text(w - m - f:width(right), y + 14, right, f)
      local dir = short_path(it.path):match("^(.*)/[^/]+$") or ""
      S.text_ellipsis(m, y + 18 + f:height(), dir, fs, w - 2 * m, ui.DARK)
      S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
    end
    if on_tap then function v:on_tap() self:draw_self(true); S.refresh_sync("fast"); on_tap(it) end end
  end }
end

local OPENABLE = { books = true, comics = true, documents = true, pictures = true, downloads = true, notes = true }
local DELETABLE = { books = true, comics = true, documents = true, pictures = true, downloads = true, fonts = true,
                    dictionaries = true, other = true }

local function file_actions(M, cat, it)
  local name = it.path:match("([^/]+)$") or it.path
  local quick = {}
  if OPENABLE[cat.id] then
    quick[#quick + 1] = { label = "Open", icon = "book", fn = function()
      local ok, err = gx.files.open(it.path)
      if not ok then ui.toast(tostring(err), 3000) end
    end }
  end
  local items = {}
  if DELETABLE[cat.id] then
    items[#items + 1] = { label = "Delete…", icon = "trash", danger = true, fn = function()
      confirm("Delete “" .. name .. "”?", "It is deleted from the card (" .. size(it.bytes) .. ") and cannot be brought back.",
        "Delete", function()
          if gx.fs.remove(it.path) then
            if cat.id == "books" or cat.id == "comics" or cat.id == "documents" then gx.books.forget(it.path); gx.books.scan() end
            cleaned(M, it.bytes, "Deleted")
          else ui.toast("Could not delete it", 3000) end
        end)
    end }
  end
  ui.action_sheet{ title = name, subtitle = size(it.bytes) .. " · " .. short_path(it.path), quick = quick,
    items = #items > 0 and items or { { label = "This cannot be deleted here", disabled = true } } }
end

local function category_page(M, A, cat)
  return function()
    local w, m = A.CONTENT.w, A.M
    local rows = {}
    local u = measure(false)
    local cur
    for _, c in ipairs(u.categories) do if c.id == cat.id then cur = c end end
    cur = cur or cat
    rows[#rows + 1] = { h = 120, build = function(parent, y)
      local v = parent:add(ui.View{ x = 0, y = y, w = w, h = 120 })
      function v:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        local fb, fs = ui.font(40, true), ui.font(24)
        S.text(m, y + 20, size(cur.bytes), fb)
        S.text(m, y + 20 + fb:height() + 4, (cur.files == 1 and "1 file" or (cur.files .. " files")), fs, ui.DARK)
      end
    end }
    if HINT[cat.id] then rows[#rows + 1] = text_row(m, w, HINT[cat.id]) end
    -- what can be done
    if cat.id == "cache" then
      rows[#rows + 1] = button_row(w, m, { { label = "Clear caches", filled = true, disabled = cur.bytes == 0,
        fn = function() clean(M, "cache") end } })
    elseif cat.id == "logs" then
      rows[#rows + 1] = button_row(w, m, {
        { label = "Delete old logs", filled = true, fn = function()
            confirm("Delete old logs?", "The log of this start is kept. Logs help find problems if something goes wrong.",
              "Delete", function() clean(M, "logs") end) end },
        { label = "Apply limits now", fn = function() gx.storage.apply_limits(); cleaned(M, nil, "Limits applied") end } })
    elseif cat.id == "stats" then
      rows[#rows + 1] = button_row(w, m, { { label = "Delete reading statistics…", filled = true, disabled = cur.bytes == 0,
        fn = function()
          confirm("Delete all reading statistics?",
            "The reading calendar, streaks and time read start from zero. Books keep their progress and finished marks. This cannot be undone.",
            "Delete", function() clean(M, "stats") end)
        end } })
    elseif cat.id == "updates" then
      rows[#rows + 1] = button_row(w, m, { { label = "Delete the downloaded update", filled = true, disabled = cur.bytes == 0,
        fn = function() clean(M, "updates") end } })
    end
    -- the biggest items
    if cat.id == "apps" or cat.id == "app_data" then
      rows[#rows + 1] = M.section_row("Apps, biggest first")
      local list = {}
      for _, a in ipairs(apps_cache or gx.storage.apps()) do list[#list + 1] = a end
      table.sort(list, function(a, b)
        if cat.id == "apps" then return a.package > b.package end
        return a.data + a.cache > b.data + b.cache
      end)
      for _, a in ipairs(list) do rows[#rows + 1] = app_row(a, w, m, function(x) app_actions(M, x) end) end
    elseif cat.id ~= "system" and cur.bytes > 0 then
      rows[#rows + 1] = M.section_row("Biggest files")
      local items = gx.storage.largest(cat.id, 30)
      for _, it in ipairs(items) do rows[#rows + 1] = item_row(it, w, m, function(x) file_actions(M, cur, x) end) end
      if #items == 0 then rows[#rows + 1] = text_row(m, w, "Nothing to show.") end
    end
    return rows, M.HEADER_H, cat.label
  end
end

-- ---------------------------------------------------------------- the page

function P.page(M, A)
  local w, m = A.CONTENT.w, A.M
  local rows = {}
  if not cache or gx.uptime() - cache_at > 60000 then
    -- show "measuring" first: a full card takes a few seconds
    rows[#rows + 1] = text_row(m, w, "Measuring what is on the card…", 160)
    ui.after(50, function() measure(true); M.rerender("text") end)
    return rows, M.HEADER_H, "What uses the space"
  end
  local u = cache
  rows[#rows + 1] = summary_row(u, w, m)
  rows[#rows + 1] = M.section_row("What is on the card")
  for _, c in ipairs(sorted_cats(u)) do
    rows[#rows + 1] = cat_row(c, u, w, m, function(cat) M.push(category_page(M, A, cat), cat.label) end)
  end
  -- quick clean-ups with their size
  local function bytes(id) for _, c in ipairs(u.categories) do if c.id == id then return c.bytes end end return 0 end
  rows[#rows + 1] = M.section_row("Free up space")
  rows[#rows + 1] = button_row(w, m, {
    { label = "Clear caches (" .. size(bytes("cache")) .. ")", disabled = bytes("cache") == 0, fn = function() clean(M, "cache") end },
    { label = "Old logs (" .. size(bytes("logs")) .. ")", fn = function()
        confirm("Delete old logs?", "The log of this start is kept.", "Delete", function() clean(M, "logs") end) end } })
  rows[#rows + 1] = text_row(m, w, string.format("Measured %d files and folders in %.1f s. Limits for logs and reading statistics are on the Storage page.",
    u.scanned or 0, (u.ms or 0) / 1000))
  rows[#rows + 1] = button_row(w, m, { { label = "Measure again", fn = function() measure(true); M.rerender("text") end } })
  return rows, M.HEADER_H, "What uses the space"
end

return P
