--[[
Browser: everything around the page - the start page, the menu, tabs,
bookmarks, history, settings, error and notice screens, downloads, and
<select> pickers.
]]

local ui = require("ui")
local web = require("web")
local S = gx.screen

local L = {}
local W, H = ui.W, ui.H
local M = 24

-- ---------------------------------------------------------------- list screens

local Header = ui.class(ui.View)
function Header:draw_self()
  S.fill(0, 0, W, self.h, ui.WHITE)
  S.fill(0, self.h - 2, W, 2, ui.BLACK)
  ui.draw_icon("back", 8, 14, 92, 84, 52, ui.BLACK)
  local f = ui.font(36, true)
  S.text_ellipsis(110, (self.h - f:height()) // 2, self.title, f, W - 130 - (self.action and 220 or 0))
  if self.action then
    local fa = ui.font(26, true)
    local aw = fa:width(self.action.label) + 40
    self.ax = W - M - aw
    S.rrect_outline(self.ax, 26, aw, 60, 30, 2, ui.BLACK)
    S.text(self.ax + 20, 26 + (60 - fa:height()) // 2, self.action.label, fa)
  end
end
function Header:on_tap(x)
  if self.action and self.ax and x >= self.ax then self.action.fn(); return end
  if x < 300 then ui.pop_screen() end
end

--[[ A full-screen list: items = { {title=, sub=, fn=, long=, check=bool|nil, right=} } ]]
function L.list_screen(title, items, action, empty)
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  v:add(Header{ x = 0, y = 0, w = W, h = 112, title = title, action = action })
  if #items == 0 then
    local msg = v:add(ui.View{ x = 0, y = 112, w = W, h = H - 112 })
    function msg:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(M + 20, self.y + 200, empty or "Nothing here yet.", ui.font(30), W - 2 * M - 40, 6, 4, ui.DARK)
    end
  else
    local pager = v:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, item_h = 120, items = items, footer = true,
      draw_item = function(p, it, x, y, w, h, i)
        S.fill(x, y, w, h, ui.WHITE)
        local tx = M
        if it.check ~= nil then
          S.circle(M + 22, y + h // 2, 22, ui.BLACK, 3)
          if it.check then S.circle(M + 22, y + h // 2, 12, ui.BLACK) end
          tx = M + 66
        end
        local f, fs = ui.font(30, it.bold), ui.font(22)
        local rw = it.right and (ui.font(24, true):width(it.right) + 20) or 0
        if it.sub and it.sub ~= "" then
          S.text_ellipsis(tx, y + 20, it.title, f, w - tx - M - rw)
          S.text_ellipsis(tx, y + 24 + f:height(), it.sub, fs, w - tx - M - rw, ui.DARK)
        else
          S.text_ellipsis(tx, y + (h - f:height()) // 2, it.title, f, w - tx - M - rw)
        end
        if it.right then local fr = ui.font(24, true); S.text(w - M - fr:width(it.right), y + (h - fr:height()) // 2, it.right, fr, ui.DARK) end
        S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
      end })
    pager.press_item = function(p, it, x, y, w, h) S.fill(x, y, w, h, ui.LIGHT) end
    pager.on_item = function(p, it) if it.fn then it.fn() end end
    pager.on_long_press = function(p, x, y)
      local first = (p.page - 1) * p:per_page()
      for i = 1, p:per_page() do
        local cx, cy, cw, ch = p:cell(i)
        local it = p.items[first + i]
        if it and y >= cy and y < cy + ch and it.long then it.long(); return end
      end
    end
    v.pager = pager
  end
  ui.push_screen(v)
  return v
end

local function menu_popover(anchor, acts, w)
  ui.popover{
    anchor = anchor, w = w or 560, h = 20 + #acts * 84,
    views = function(r)
      local vs = {}
      for i, a in ipairs(acts) do
        local btn = ui.Button{ x = r.x + 16, y = r.y + 10 + (i - 1) * 84, w = r.w - 32, h = 80, label = a.label, style = "flat",
                               font = ui.font(28, a.bold) }
        btn.on_tap = function() ui.close_overlay(ui.top_overlay()); a.fn() end
        vs[#vs + 1] = btn
      end
      return vs
    end,
  }
end

-- ---------------------------------------------------------------- the menu

function L.menu(B, anchor)
  local St = B.St
  local e = B.entry()
  local p = B.page()
  local st = p and p:status()
  local onpage = e and e.url ~= "about:start" and st and (st.state == "ready" or st.state == "done")
  local acts = {}
  local function add(label, fn, bold) acts[#acts + 1] = { label = label, fn = fn, bold = bold } end
  add("New tab", function() B.new_tab() end)
  add("Tabs (" .. #B.tabs() .. ")", function() L.tabs(B) end)
  add("Bookmarks", function() L.bookmarks(B) end)
  add("History", function() L.history(B) end)
  if onpage then
    local url = st.url
    add(St.bookmark_index(url) and "Remove bookmark" or "Bookmark this page", function()
      local on = St.toggle_bookmark(url, st.title)
      ui.toast(on and "Bookmarked" or "Bookmark removed")
      B.redraw("text")
    end)
    add(e.reader and "Leave reader view" or "Reader view", function()
      e.reader = not e.reader
      B.load_entry(e)
    end, not e.reader and st.reader_ok)
    add((e.light ~= nil and e.light or St.prefs.light) and "Full page (styles, pictures)" or "Light mode (text only, faster)", function()
      local was = e.light ~= nil and e.light or St.prefs.light
      e.light = not was
      B.load_entry(e, true)
    end)
    add("Text size…", function() L.text_size(B) end)
    add("Find in page…", function() L.find(B) end)
    local host = web.host(url)
    local on = web.adblock_site(host)
    add(on and ("Allow ads on " .. host:gsub("^www%.", "")) or ("Block ads on " .. host:gsub("^www%.", "")), function()
      web.adblock_site(host, not on)
      ui.toast(on and "Ads allowed on this site; reloading" or "Blocking ads again; reloading")
      B.reload()
    end)
  end
  add("Settings", function() L.settings(B) end)
  add("Close browser", function() gx.exit() end)
  menu_popover(anchor, acts, 620)
end

-- ---------------------------------------------------------------- start page

local function start_items(B)
  local St = B.St
  local items = {}
  for i = 1, math.min(#St.bookmarks, 6) do items[#items + 1] = { kind = "bm", b = St.bookmarks[i] } end
  local recent = {}
  for i = 1, math.min(#St.history, 5) do recent[#recent + 1] = { kind = "hist", b = St.history[i] } end
  return items, recent
end

function L.draw_start(B, view, y0, h)
  local St = B.St
  view.start_rows = {}
  local y = y0 + 40
  -- search box
  local f = ui.font(32)
  S.rrect(M, y, W - 2 * M, 110, 55, 0xEE)
  S.rrect_outline(M, y, W - 2 * M, 110, 55, 2, ui.BLACK)
  ui.draw_icon("search", M + 30, y + 27, 56, 56, 44, ui.DARK, false)
  S.text_ellipsis(M + 100, y + (110 - f:height()) // 2, "Search with " .. St.engine().name .. " or type an address", f, W - 2 * M - 130, ui.DARK)
  view.search_box = { y = y, h = 110 }
  y = y + 110 + 30
  if St.prefs.private then
    S.text(M, y, "Private browsing: no history is kept and cookies are forgotten when you close the browser.", ui.font(22), ui.DARK)
    y = y + 40
  end
  local bms, recent = start_items(B)
  local function section(title)
    local fs = ui.font(24, true)
    S.text(M, y + 20, title:upper(), fs, ui.DARK)
    S.fill(M, y + 20 + fs:height() + 6, W - 2 * M, 3, ui.BLACK)
    y = y + 20 + fs:height() + 14
  end
  local function row(it)
    local rh = 96
    if y + rh > y0 + h then return end
    local ft, fs = ui.font(28, true), ui.font(22)
    S.text_ellipsis(M, y + 14, it.b.title or it.b.url, ft, W - 2 * M)
    S.text_ellipsis(M, y + 18 + ft:height(), (it.b.url:gsub("^https?://", ""):gsub("/$", "")), fs, W - 2 * M, ui.DARK)
    S.fill(M, y + rh - 1, W - 2 * M, 1, ui.LIGHT)
    view.start_rows[#view.start_rows + 1] = { y = y, h = rh, url = it.b.url, b = it.b, kind = it.kind }
    y = y + rh
  end
  if #bms > 0 then section("Bookmarks"); for _, it in ipairs(bms) do row(it) end end
  if #recent > 0 then section("Recently visited"); for _, it in ipairs(recent) do row(it) end end
end

function L.start_tap(B, x, y)
  local v = B.content
  if v.search_box and y >= v.search_box.y and y < v.search_box.y + v.search_box.h then B.ask_address(); return end
  for _, r in ipairs(v.start_rows or {}) do
    if y >= r.y and y < r.y + r.h then
      S.fill(0, r.y, W, r.h, ui.LIGHT); S.refresh_sync("fast")
      B.go(r.url)
      return
    end
  end
end

-- ---------------------------------------------------------------- errors and notices

local function button(view, x, y, w, h, label, fn, filled)
  if filled then S.rrect(x, y, w, h, h // 2, ui.BLACK) else S.rrect_outline(x, y, w, h, h // 2, 3, ui.BLACK) end
  local f = ui.font(28, true)
  S.text_ellipsis(x + (w - math.min(w - 30, f:width(label))) // 2, y + (h - f:height()) // 2, label, f, w - 30, filled and ui.WHITE or ui.BLACK)
  view.buttons[#view.buttons + 1] = { x = x, y = y, w = w, h = h, fn = fn }
end

local function archive_url(url) return "https://web.archive.org/web/2/" .. url end

function L.draw_error(B, view, st, e, y0)
  local y = y0 + 120
  local ft, f = ui.font(40, true), ui.font(28)
  local title, text
  local err = st.error or "Unknown error"
  local wifi = gx.wifi and gx.wifi.status()
  if wifi and not wifi.connected then
    title = "No internet connection"
    text = "Wi-Fi is " .. (wifi.enabled and "on but not connected" or "off") .. ". Connect to a network in Settings > Wi-Fi & FTP, then tap Try again."
  elseif st.cert_error then
    title = "This connection is not secure"
    text = err .. "\n\nSomeone could be pretending to be this site. If you trust it (for example a device on your own network), you can continue anyway."
  elseif err:find("DNS") or err:find("find the server") then
    title = "Site not found"
    text = err .. "\n\nCheck the address for typing mistakes."
  elseif err == "Stopped" then
    title = "Stopped"
    text = "Loading was stopped."
  else
    title = "This page could not be loaded"
    text = err
  end
  S.text_wrap(M + 20, y, title, ft, W - 2 * M - 40, 3, 4)
  y = y + ft:lines(title, W - 2 * M - 40, 3) * (ft:height() + 4) + 24
  S.text_wrap(M + 20, y, text, f, W - 2 * M - 40, 12, 4, ui.DARK)
  y = y + f:lines(text, W - 2 * M - 40, 12) * (f:height() + 4) + 50
  local bw = W - 2 * M - 40
  button(view, M + 20, y, bw, 96, "Try again", function() B.reload() end, true)
  y = y + 120
  if st.cert_error then
    button(view, M + 20, y, bw, 96, "Continue anyway (not secure)", function()
      web.allow_insecure(web.host(e.url)); B.reload() end)
    y = y + 120
  end
  if not st.cert_error and not (wifi and not wifi.connected) and e.url:match("^https?://") then
    button(view, M + 20, y, bw, 96, "Open an archived copy (Wayback Machine)", function() B.go(archive_url(e.url)) end)
    y = y + 120
  end
  if wifi and not wifi.connected then
    button(view, M + 20, y, bw, 96, wifi.enabled and "How to connect" or "Turn Wi-Fi on", function()
      if wifi.enabled then ui.toast("Hold the Wi-Fi icon on the home screen to choose a network", 4000)
      else ui.wifi_toggle(); ui.after(1500, function() B.redraw("text") end) end
    end)
  end
end

function L.draw_notice(B, view, st, e, y0)
  local f, fb = ui.font(24), ui.font(26, true)
  local title, text
  if st.cf_challenge then
    title = "The site is checking for a full browser"
    text = st.js and "This site checks the browser before it opens. The check runs here and usually takes a few seconds; " ..
           "if it keeps coming back, the site does not accept this browser." or
           "This site checks the browser with JavaScript, which is turned off in the browser settings."
  else
    title = st.js and "This page is still building itself" or "This page may need JavaScript"
    text = st.js and "Its scripts are running. If nothing appears, try Reader view or an archived copy." or
           "Little content arrived without scripts. Turn JavaScript on in the browser settings, or try Reader view."
  end
  local bh = 100
  local th = fb:height() + 10 + f:lines(text, W - 2 * M - 60, 4) * (f:height() + 2) + 30 + bh + 20
  local y = y0 + 10
  S.rrect(M, y, W - 2 * M, th, 20, ui.BLACK)
  S.rrect(M + 3, y + 3, W - 2 * M - 6, th - 6, 18, ui.WHITE)
  S.text(M + 30, y + 22, title, fb)
  S.text_wrap(M + 30, y + 22 + fb:height() + 10, text, f, W - 2 * M - 60, 4, 2, ui.DARK)
  local by = y + th - bh - 22
  local bw = (W - 2 * M - 60 - 40) // 3
  button(view, M + 30, by, bw, bh - 10, "Archived copy", function() B.go(archive_url(st.url)) end, true)
  button(view, M + 30 + bw + 20, by, bw, bh - 10, st.cf_challenge and "Try again" or "Reader view", function()
    if st.cf_challenge then B.reload() else e.reader = true; B.load_entry(e) end end)
  button(view, M + 30 + 2 * (bw + 20), by, bw, bh - 10, "Close", function() e.notice_closed = true; B.redraw("text") end)
end

-- ---------------------------------------------------------------- link menu, downloads, selects

function L.link_menu(B, h, anchor)
  local acts = {}
  if h.kind == "link" then
    acts[#acts + 1] = { label = "Open", fn = function() B.go(h.url, { referer = B.entry() and B.entry().url }) end }
    acts[#acts + 1] = { label = "Open in a new tab", fn = function() B.go(h.url, { new_tab = true }) end }
    acts[#acts + 1] = { label = "Bookmark link", fn = function() B.St.toggle_bookmark(h.url, h.text); ui.toast("Bookmarked") end }
    acts[#acts + 1] = { label = "Archived copy", fn = function() B.go(archive_url(h.url)) end }
    if h.url:match("^https?://") and gx.packages.get("org.glyphex.downloads") then
      acts[#acts + 1] = { label = "Download with Downloads", fn = function()
        gx.packages.launch("org.glyphex.downloads", "add:" .. h.url) end }
    end
  else
    acts[#acts + 1] = { label = "Open picture", fn = function() B.go(h.url) end }
  end
  local title = h.text ~= "" and h.text or h.url
  ui.popover{ anchor = anchor, w = 640, h = 90 + #acts * 84,
    draw = function(r) S.text_ellipsis(r.x + 30, r.y + 24, title, ui.font(24, true), r.w - 60, ui.DARK) end,
    views = function(r)
      local vs = {}
      for i, a in ipairs(acts) do
        local btn = ui.Button{ x = r.x + 16, y = r.y + 76 + (i - 1) * 84, w = r.w - 32, h = 80, label = a.label, style = "flat" }
        btn.on_tap = function() ui.close_overlay(ui.top_overlay()); a.fn() end
        vs[#vs + 1] = btn
      end
      return vs
    end }
end

local BOOK_EXT = { epub = true, kepub = true, mobi = true, azw = true, azw3 = true, fb2 = true, pdf = true, cbz = true,
                   cbr = true, txt = true, rtf = true, html = false }

function L.download(B, e)
  local st = e.page:status()
  local name = (st.filename or "download"):gsub("[/\\:*?\"<>|]", "_")
  local ext = (name:match("%.([%w]+)$") or ""):lower()
  local to_books = BOOK_EXT[ext]
  local dir = to_books and (gx.paths.books .. "/Downloads") or (gx.paths.home .. "/Downloads")
  local where = to_books and "Books/Downloads (it appears in your library)" or "the Downloads folder"
  local url = st.url or (e.url ~= "" and e.url) or nil
  local use_app = url and url:match("^https?://") and gx.packages.get("org.glyphex.downloads")
  ui.dialog{ title = "Save this file?", text = name .. "\n" .. ui.size_text(st.size) ..
      "\n\nIt is saved to " .. where .. "." ..
      (use_app and "\n\n“Downloads” fetches it in the background and can resume it (links that need you to be signed in only work with Save)." or ""),
    buttons = (function()
      local b = { { label = "Cancel", on_tap = function() B.back() end } }
      if use_app then
        b[#b + 1] = { label = "Downloads", on_tap = function()
          gx.packages.launch("org.glyphex.downloads", "add:" .. url)
          B.back()
        end }
      end
      b[#b + 1] = { label = "Save", on_tap = function()
          local path = dir .. "/" .. name
          if gx.fs.stat(path) then
            local base, x = name:match("^(.*)(%.[^.]+)$")
            for i = 2, 99 do
              path = dir .. "/" .. (base or name) .. " (" .. i .. ")" .. (x or "")
              if not gx.fs.stat(path) then break end
            end
          end
          gx.fs.mkdir(dir)
          local ok, err = e.page:save(path)
          if ok then
            if to_books then gx.books.changed() end
            local fname = path:gsub("^.*/", "")
            -- a notification (falls back to a toast when notifications are off)
            if not (gx.notify and gx.notify.send{ title = "Download complete",
                body = fname .. " (" .. ui.size_text(st.size) .. ") is in " .. (to_books and "Books/Downloads" or "Downloads"),
                action = "app:" .. (gx.files and gx.files.manager() or "org.glyphex.files") .. " " .. path }) then
              ui.toast("Saved: " .. fname, 3000)
            end
          else ui.toast(err or "Could not save the file", 3000) end
          B.back()
        end }
      return b
    end)() }
end

function L.choose_option(B, ctl)
  local p = B.page()
  local labels, sel = p:form_options(ctl)
  local items = {}
  for i, l in ipairs(labels) do
    items[#items + 1] = { title = l ~= "" and l or "(empty)", check = (i - 1) == sel, fn = function()
      p:form_select(ctl, i - 1)
      ui.pop_screen()
    end }
  end
  L.list_screen("Choose", items)
end

-- ---------------------------------------------------------------- tabs, bookmarks, history

function L.tabs(B)
  local items = {}
  for i, t in ipairs(B.tabs()) do
    local e = t.hist[t.idx]
    local st = e and e.page and e.page:status()
    local title = st and st.title ~= "" and st.title or (e and e.url ~= "about:start" and e.url or "Start page")
    items[#items + 1] = { title = title, sub = e and e.url ~= "about:start" and e.url or "", bold = t == B.current_tab(),
      right = "✕", fn = function() ui.pop_screen(); B.switch_tab(t) end,
      long = function() ui.pop_screen(); B.close_tab(t); L.tabs(B) end }
  end
  L.list_screen("Tabs (hold one to close it)", items, { label = "Close all", fn = function()
    ui.pop_screen()
    for i = #B.tabs(), 1, -1 do B.close_tab(B.tabs()[i]) end
  end })
end

function L.bookmarks(B)
  local St = B.St
  local items = {}
  for _, b in ipairs(St.bookmarks) do
    items[#items + 1] = { title = b.title, sub = b.url, fn = function() ui.pop_screen(); B.go(b.url) end,
      long = function()
        ui.dialog{ title = b.title, text = b.url, buttons = {
          { label = "Remove", on_tap = function() St.toggle_bookmark(b.url); ui.pop_screen(); L.bookmarks(B) end },
          { label = "Open in new tab", on_tap = function() ui.pop_screen(); B.go(b.url, { new_tab = true }) end } } }
      end }
  end
  L.list_screen("Bookmarks (hold to remove)", items, nil, "No bookmarks yet. Open the menu on a page and choose “Bookmark this page”.")
end

function L.history(B)
  local St = B.St
  local items = {}
  for _, h in ipairs(St.history) do
    items[#items + 1] = { title = h.title, sub = h.url, fn = function() ui.pop_screen(); B.go(h.url) end }
  end
  L.list_screen("History", items, { label = "Clear", fn = function()
    ui.dialog{ title = "Clear history?", text = "Every visited page is forgotten.", buttons = {
      { label = "Cancel" }, { label = "Clear", on_tap = function() St.clear_history(); ui.pop_screen(); L.history(B) end } } }
  end }, St.prefs.private and "Private browsing is on: no history is kept." or "No pages visited yet.")
end

function L.tab_history(B)
  local t = B.current_tab()
  local items = {}
  for i = #t.hist, 1, -1 do
    local e = t.hist[i]
    if e.url ~= "about:start" then
      items[#items + 1] = { title = e.title or e.url, sub = e.url, bold = i == t.idx, fn = function()
        ui.pop_screen()
        local cur = t.hist[t.idx]
        if cur then cur.scroll = t.scroll end
        t.idx = i
        local ne = t.hist[i]
        if ne.page then t.scroll = ne.scroll or 0; B.redraw("full") else B.load_entry(ne, true); t.scroll = ne.scroll or 0 end
      end }
    end
  end
  L.list_screen("Back and forward", items)
end

-- ---------------------------------------------------------------- page tools

function L.text_size(B)
  local St = B.St
  local items = {}
  local names = { "Smallest", "Small", "Normal", "Large", "Larger", "Largest" }
  for i, z in ipairs(St.ZOOMS) do
    items[#items + 1] = { title = names[i], check = St.prefs.zoom == i, fn = function()
      St.prefs.zoom = i
      St.save_prefs()
      ui.pop_screen()
      local p = B.page()
      if p then p:relayout(z); B.redraw("full") end
    end }
  end
  L.list_screen("Text size", items)
end

function L.find(B)
  ui.ask_text{ title = "Find in page", placeholder = "Word or phrase", done_label = "Find", max_len = 100,
    on_done = function(t)
      local p = B.page()
      if not p then return end
      local y = p:find(t, B.current_tab().scroll + 10)
      if not y then y = p:find(t, -1) end
      if y then B.scroll_to(y - 20); ui.toast("Found “" .. t .. "”. Use Find again for the next one.", 2500)
      else ui.toast("“" .. t .. "” is not on this page") end
    end }
end

-- ---------------------------------------------------------------- settings

local function choose(title, options, current, fn)
  local items = {}
  for _, o in ipairs(options) do
    items[#items + 1] = { title = o.name, sub = o.detail, check = o.id == current, fn = function() fn(o.id); ui.pop_screen() end }
  end
  L.list_screen(title, items)
end

function L.settings(B)
  local St = B.St
  local p = St.prefs
  local function onoff(v) return v and "On" or "Off" end
  local function toggle(key, after)
    return function()
      p[key] = not p[key]
      St.save_prefs()
      St.apply()
      if after then after() end
      ui.pop_screen()
      L.settings(B)
    end
  end
  local fonts = { [0] = "The site's", [1] = "Always sans-serif", [2] = "Always serif" }
  local items = {
    { title = "Search engine", sub = St.engine().name, fn = function()
        choose("Search engine", St.ENGINES, p.engine, function(id) p.engine = id; St.save_prefs(); ui.pop_screen(); L.settings(B) end) end },
    { title = "Private browsing", sub = "No history; cookies forgotten when the browser closes", right = onoff(p.private), fn = toggle("private") },
    { title = "Block ads and trackers", sub = "Turn off for one site from the page menu", right = onoff(p.adblock), fn = toggle("adblock") },
    { title = "Hide sticky bars and cookie banners", sub = "Fixed headers, pop-ups and consent banners", right = onoff(p.hide_fixed), fn = toggle("hide_fixed") },
    { title = "Ask sites not to track (DNT, GPC)", right = onoff(p.dnt), fn = toggle("dnt") },
    { title = "Block third-party cookies", sub = "Stops most cross-site tracking", right = onoff(p.third_party), fn = toggle("third_party") },
    { title = "Accept cookies", sub = "Needed to stay logged in", right = onoff(p.cookies), fn = toggle("cookies") },
    { title = "JavaScript", sub = "Needed by many sites and browser checks; off: faster, quieter pages", right = onoff(p.javascript ~= false),
      fn = function() p.javascript = p.javascript == false; St.save_prefs(); St.apply(); ui.pop_screen(); L.settings(B) end },
    { title = "Use secure connections first (HTTPS)", right = onoff(p.https), fn = toggle("https") },
    { title = "Light mode for every site", sub = "Text only: no page styles or pictures, much faster", right = onoff(p.light), fn = toggle("light") },
    { title = "Load pictures", right = onoff(p.images), fn = toggle("images") },
    { title = "Font", sub = fonts[p.font or 0], fn = function()
        choose("Font", { { id = 0, name = fonts[0] }, { id = 1, name = fonts[1] }, { id = 2, name = fonts[2] } }, p.font or 0,
          function(id) p.font = id; St.save_prefs(); ui.pop_screen(); L.settings(B) end) end },
    { title = "Text size", sub = ({ "Smallest", "Small", "Normal", "Large", "Larger", "Largest" })[p.zoom or 3], fn = function() ui.pop_screen(); L.text_size(B) end },
    { title = "Identify as", sub = St.agent().name, fn = function()
        choose("Identify as", St.AGENTS, p.agent, function(id) p.agent = id; St.save_prefs(); St.apply(); ui.pop_screen(); L.settings(B) end) end },
    { title = "Clear cookies", sub = web.prefs().cookie_count .. " stored · logs you out of sites", fn = function()
        ui.dialog{ title = "Clear cookies?", text = "You will be logged out of every site.", buttons = {
          { label = "Cancel" }, { label = "Clear", on_tap = function() web.clear_cookies(); ui.toast("Cookies cleared"); ui.pop_screen(); L.settings(B) end } } } end },
    { title = "Clear history", fn = function() St.clear_history(); ui.toast("History cleared") end },
    { title = "Reload blocking lists", sub = "After adding rules to /etc/glyphex/adblock.txt", fn = function() web.adblock_reload(); ui.toast("Blocking lists reloaded") end },
    { title = "About this browser", sub = "What works and what does not", fn = function()
        ui.dialog{ title = "About the browser", text = "GlyphexOS's own web engine: HTML, CSS (including flexbox, media queries and " ..
          "variables), pictures (JPEG, PNG, GIF), secure connections (TLS 1.2), cookies, forms, ad blocking and a reader view.\n\n" ..
          "It runs JavaScript (QuickJS: modern JavaScript, the DOM, fetch, WebSockets, canvas, storage), so most sites and " ..
          "browser checks work. There is no WebGL, video or audio, and pages redraw at most twice a second on E Ink. " ..
          "Turn JavaScript off in these settings for faster, quieter reading.",
          buttons = { { label = "Close" } } } end },
  }
  L.list_screen("Browser settings", items)
end

return L
