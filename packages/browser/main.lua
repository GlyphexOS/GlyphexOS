--[[
Browser - the GlyphexOS web browser.

The pages come from this package's own web engine (lib/web.so, a native library
loaded with require("web"): HTML, CSS, images, HTTPS,
cookies, ad blocking, reader view, JavaScript (QuickJS)). This file is the UI:

  toolbar     back, forward, address (tap to search or type), reload / stop, menu
  page        read page by page like a book: tap the right side or swipe left
              for the next page, the left side or swipe right for the previous;
              tap links and form fields; hold a link for more
  status bar  page number, what is loading, ads blocked

Menu: tabs, bookmarks, history, reader view, light mode, text size, find,
blocking for this site, settings. Files that are not web pages (EPUB, PDF,
CBZ, ...) are saved to Books/Downloads and appear in the library.
]]

local ui = require("ui")
local web = require("web")          -- the engine: lib/web.so in this package (native library)
local St = require("store")
local Lists = require("lists")
local S = gx.screen

local W, H = ui.W, ui.H
local TOP_H, BOT_H = 112, 62
local CONTENT_Y, CONTENT_H = TOP_H, H - TOP_H - BOT_H
local M = 24

local B = { St = St }
local tabs = {}
local cur                         -- current tab
local find_text
local root, toolbar, content, statusbar

-- ---------------------------------------------------------------- tabs and navigation

local function new_tab()
  local t = { hist = {}, idx = 0, scroll = 0 }
  tabs[#tabs + 1] = t
  return t
end

local function entry() return cur and cur.hist[cur.idx] end
local function page() local e = entry(); return e and e.page end

local function close_page(e)
  if e and e.page then e.page:close(); e.page = nil end
end

-- keep at most the current page and the one before it alive per tab
local function trim_pages(t)
  for i, e in ipairs(t.hist) do
    if e.page and i ~= t.idx and i ~= t.idx - 1 then close_page(e) end
  end
end

local function host_of(url) return url and web.host(url) or "" end

local function site_light(url)
  return St.prefs.light
end

local load_entry                  -- forward

function B.status() local p = page(); return p and p:status() end

local function redraw(kind)
  toolbar:draw()
  content:draw()
  statusbar:draw()
  ui.repaint_overlays()
  ui.request_refresh(kind or "text")
end
B.redraw = redraw

function load_entry(e, keep_scroll)
  close_page(e)
  if e.url == "about:start" then cur.scroll = 0; redraw("full"); return end
  local light = e.light ~= nil and e.light or site_light(e.url)
  local opts = {
    zoom = St.zoom(), width = W, height = CONTENT_H, reader = e.reader or false, light = light,
    images = St.prefs.images and not light, adblock = St.prefs.adblock, hide_fixed = St.prefs.hide_fixed,
    font = St.prefs.font, referer = e.referer,
  }
  if e.post then opts.method = e.method or "POST"; opts.body = e.post; opts.content_type = e.content_type or "application/x-www-form-urlencoded" end
  e.loaded_at = gx.uptime()
  e.page = web.open(e.url, opts)
  e.state = "loading"
  if not keep_scroll then cur.scroll = 0 end
  trim_pages(cur)
  redraw("fast")
end

--- Go to an address (or a search). opts: { post =, referer =, new_tab = }
function B.go(url, opts)
  opts = opts or {}
  if not url or url == "" then return end
  if url:match("^javascript:") then
    local p = page()
    if not (p and p:status().js) then ui.toast("This link needs JavaScript (turned off in the browser settings)") end
    return
  end
  if url:match("^mailto:") or url:match("^tel:") then ui.toast("Email and phone links cannot be opened here"); return end
  -- torrents: the Downloads app
  if url:match("^magnet:") then
    if gx.packages.get("org.glyphex.downloads") then gx.packages.launch("org.glyphex.downloads", "add:" .. url)
    else ui.toast("Install the Downloads app to open magnet links") end
    return
  end
  if opts.new_tab then
    if #tabs >= 8 then ui.toast("Close a tab first (8 at most)"); return end
    cur = new_tab()
  end
  -- same page, other fragment: just scroll
  local e = entry()
  if e and e.page and not opts.post then
    local base, frag = url:match("^([^#]*)#(.*)$")
    local cur_base = e.url:match("^([^#]*)")
    if base and frag and base == cur_base then
      local y = e.page:anchor(frag)
      if y then cur.scroll = math.max(0, y - 20); redraw("text"); return end
    end
  end
  if e then e.scroll = cur.scroll end
  for i = #cur.hist, cur.idx + 1, -1 do close_page(cur.hist[i]); table.remove(cur.hist, i) end
  local ne = { url = url, post = opts.post, referer = opts.referer, reader = opts.reader, auto_https = opts.auto_https,
               method = opts.method, content_type = opts.content_type }
  if opts.replace and cur.idx >= 1 and cur.hist[cur.idx] then
    close_page(cur.hist[cur.idx]); table.remove(cur.hist, cur.idx)
  end
  cur.hist[#cur.hist + 1] = ne
  cur.idx = #cur.hist
  load_entry(ne)
end

function B.back()
  if not cur or cur.idx <= 1 then return false end
  local e = entry()
  if e then e.scroll = cur.scroll end
  cur.idx = cur.idx - 1
  local p = entry()
  if p.url == "about:start" or (p.page and p.page:status().state ~= "error") then
    cur.scroll = p.scroll or 0
    redraw("full")
  else
    load_entry(p, true)
    cur.scroll = p.scroll or 0
  end
  return true
end

function B.forward()
  if not cur or cur.idx >= #cur.hist then return end
  local e = entry()
  if e then e.scroll = cur.scroll end
  cur.idx = cur.idx + 1
  local n = entry()
  if n.page then cur.scroll = n.scroll or 0; redraw("full") else load_entry(n, true); cur.scroll = n.scroll or 0 end
end

function B.reload()
  local e = entry()
  if not e then return end
  e.scroll = cur.scroll
  load_entry(e, true)
end

function B.stop()
  local p = page()
  if p then p:stop() end
end

function B.home()
  if cur then
    local e = entry()
    if e then e.scroll = cur.scroll end
    for i = #cur.hist, cur.idx + 1, -1 do close_page(cur.hist[i]); table.remove(cur.hist, i) end
    cur.hist[#cur.hist + 1] = { url = "about:start" }
    cur.idx = #cur.hist
    cur.scroll = 0
  end
  redraw("full")
end

function B.ask_address()
  local e = entry()
  local text = e and e.url ~= "about:start" and e.url or ""
  ui.ask_text{ title = "Search or enter an address", text = text, placeholder = "Search with " .. St.engine().name,
    done_label = "Go", max_len = 2000, allow_empty = false,
    hint = "Type words to search with " .. St.engine().name .. ", or an address such as gutenberg.org.",
    on_done = function(t)
      local url, _, auto = St.to_url(t)
      if url then B.go(url, { auto_https = auto }) end
    end }
end

function B.switch_tab(t)
  if cur and entry() then entry().scroll = cur.scroll end
  cur = t
  local e = entry()
  cur.scroll = e and e.scroll or 0
  if e and not e.page and e.url ~= "about:start" then load_entry(e, true) else redraw("full") end
end

function B.close_tab(t)
  for _, e in ipairs(t.hist) do close_page(e) end
  for i, x in ipairs(tabs) do if x == t then table.remove(tabs, i); break end end
  if #tabs == 0 then cur = new_tab(); B.home(); return end
  if cur == t then B.switch_tab(tabs[#tabs]) end
end

B.tabs = function() return tabs end
function B.new_tab()
  if #tabs >= 8 then ui.toast("Close a tab first (8 at most)"); return end
  if cur and entry() then entry().scroll = cur.scroll end
  cur = new_tab()
  cur.hist[1] = { url = "about:start" }
  cur.idx = 1
  redraw("full")
end
B.current_tab = function() return cur end
B.entry = entry
B.page = page

-- ---------------------------------------------------------------- toolbar

local Toolbar = ui.class(ui.View)

function Toolbar:layout()
  local bw = 92
  self.r_back = { x = 8, w = bw }
  self.r_fwd = { x = 8 + bw, w = bw - 10 }
  self.r_menu = { x = W - 8 - bw, w = bw }
  self.r_reload = { x = W - 8 - 2 * bw, w = bw }
  self.r_addr = { x = 8 + 2 * bw, w = W - 16 - 4 * bw }
end

function Toolbar:draw_self()
  self:layout()
  S.fill(0, 0, W, TOP_H, ui.WHITE)
  S.fill(0, TOP_H - 2, W, 2, ui.BLACK)
  local e = entry()
  local can_back = cur and cur.idx > 1
  local can_fwd = cur and cur.idx < #cur.hist
  ui.draw_icon("back", self.r_back.x, 14, self.r_back.w, 84, 52, can_back and ui.BLACK or ui.LIGHT)
  local fa = ui.font(56, true)
  S.text(self.r_fwd.x + (self.r_fwd.w - fa:width("›")) // 2, (TOP_H - fa:height()) // 2 - 4, "›", fa, can_fwd and ui.BLACK or ui.LIGHT)
  -- address pill
  local a = self.r_addr
  S.rrect(a.x, 18, a.w, 76, 38, 0xEE)
  local st = B.status()
  local f, fs = ui.font(28, true), ui.font(22)
  local x = a.x + 26
  local label, sub
  if not e or e.url == "about:start" then
    label = "Search or enter address"
    ui.draw_icon("search", x - 6, 32, 48, 48, 36, ui.DARK, false)
    x = x + 48
    S.text_ellipsis(x, 18 + (76 - f:height()) // 2, label, ui.font(28), a.w - (x - a.x) - 20, ui.DARK)
    return
  end
  if st and st.https and st.state ~= "error" then
    ui.draw_icon("lock", x - 8, 34, 40, 44, 30, ui.BLACK, false)
    x = x + 36
  end
  label = host_of(st and st.url or e.url):gsub("^www%.", "")
  sub = st and st.title ~= "" and st.title or nil
  if e.reader then label = "Reader · " .. label end
  if sub then
    S.text_ellipsis(x, 24, label, f, a.w - (x - a.x) - 24)
    S.text_ellipsis(x, 24 + f:height(), sub, fs, a.w - (x - a.x) - 24, ui.DARK)
  else
    S.text_ellipsis(x, 18 + (76 - f:height()) // 2, label, f, a.w - (x - a.x) - 24)
  end
  -- reload / stop
  local loading = st and (st.state == "loading" or st.state == "styling")
  ui.draw_icon(loading and "close" or "refresh", self.r_reload.x, 14, self.r_reload.w, 84, 46, ui.BLACK)
  -- menu: three lines
  local mx, my = self.r_menu.x + self.r_menu.w // 2, TOP_H // 2
  for i = -1, 1 do S.fill(mx - 22, my + i * 14 - 3, 44, 6, ui.BLACK) end
  if #tabs > 1 then
    local ft = ui.font(20, true)
    local t = tostring(#tabs)
    S.circle(mx + 26, my - 26, 16, ui.BLACK)
    S.text(mx + 26 - ft:width(t) // 2, my - 26 - ft:height() // 2, t, ft, ui.WHITE)
  end
end

local function in_r(r, x) return x >= r.x and x < r.x + r.w end

function Toolbar:on_tap(x)
  self:layout()
  if in_r(self.r_back, x) then if not B.back() then ui.toast("This is the first page") end
  elseif in_r(self.r_fwd, x) then B.forward()
  elseif in_r(self.r_addr, x) then B.ask_address()
  elseif in_r(self.r_reload, x) then
    local st = B.status()
    if st and (st.state == "loading" or st.state == "styling") then B.stop() else B.reload() end
  elseif in_r(self.r_menu, x) then Lists.menu(B, { x = self.r_menu.x, y = 10, w = self.r_menu.w, h = TOP_H - 20 })
  end
end

function Toolbar:on_long_press(x)
  self:layout()
  if in_r(self.r_back, x) or in_r(self.r_fwd, x) then Lists.tab_history(B) end
end

-- ---------------------------------------------------------------- the page

local Content = ui.class(ui.View)

local function page_count(st)
  local h = math.max(1, st.height or 1)
  return math.max(1, math.ceil(h / CONTENT_H)), math.floor((cur.scroll or 0) / CONTENT_H + 0.5) + 1
end

local function draw_message(y, title, text, buttons_note)
  local ft, f = ui.font(40, true), ui.font(28)
  S.text_wrap(M + 20, y, title, ft, W - 2 * M - 40, 3, 4, ui.BLACK)
  local th = ft:lines(title, W - 2 * M - 40, 3) * (ft:height() + 4)
  if text then S.text_wrap(M + 20, y + th + 24, text, f, W - 2 * M - 40, 16, 4, ui.DARK) end
end

function Content:draw_self()
  self.buttons = {}
  S.fill(0, CONTENT_Y, W, CONTENT_H, ui.WHITE)
  local e = entry()
  if not e or e.url == "about:start" then Lists.draw_start(B, self, CONTENT_Y, CONTENT_H); return end
  local p = e.page
  if not p then return end
  local st = p:status()
  if st.state == "loading" or st.state == "styling" then
    local host = host_of(e.url)
    local kb = st.bytes > 0 and string.format(" · %s", ui.size_text(st.bytes)) or ""
    draw_message(CONTENT_Y + 260, "Loading " .. host .. "…", (st.state == "styling" and "Getting the page's styles" or
      "Waiting for the site") .. kb .. "\n\nTap ✕ at the top to stop.")
    return
  end
  if st.state == "error" then
    Lists.draw_error(B, self, st, e, CONTENT_Y)
    return
  end
  if st.state == "download" then
    draw_message(CONTENT_Y + 200, st.filename or "File", "This is a file, not a web page (" .. (st.content_type ~= "" and st.content_type or "unknown type") ..
      ", " .. ui.size_text(st.size) .. ").")
    return
  end
  p:draw(0, CONTENT_Y, W, CONTENT_H, cur.scroll)
  -- notices the page cannot show itself
  if cur.scroll == 0 and (st.cf_challenge or (st.needs_js and not e.reader)) and not e.notice_closed then
    Lists.draw_notice(B, self, st, e, CONTENT_Y)
  end
end

local function open_hit(h, new_tab)
  local e = entry()
  B.go(h.url, { referer = e and e.url, new_tab = new_tab })
end

local function submit(ctl)
  local p = page()
  if p:submit_js(ctl) then return end          -- the page's scripts get the submit event; "navigate" follows
  local url, method, body = p:submit(ctl)
  if not url then return end
  local e = entry()
  B.go(url, { post = method == "POST" and body or nil, referer = e and e.url })
end
B.submit = submit

local function edit_control(h)
  local p = page()
  local t = h.type
  if t == "checkbox" or t == "radio" then
    p:form_toggle(h.ctl)
    content:draw(); ui.request_refresh("fast")
  elseif t == "select" then
    Lists.choose_option(B, h.ctl)
  elseif t == "submit" or t == "image" then
    submit(h.ctl)
  elseif t == "button" or t == "reset" or t == "file" then
    ui.toast(t == "file" and "Uploading files is not supported yet" or (p:status().js and "This button does nothing here" or "This button needs JavaScript (turned off in the browser settings)"))
  else
    local value = p:form_value(h.ctl)
    local search = t == "search" or (h.name or ""):match("^q$") or (h.name or ""):match("search") or (h.name or ""):match("query")
    local multi = t == "textarea"
    local auto = search or t == "password"
    local edit = multi and ui.edit_text or ui.ask_text
    edit{ title = h.text ~= "" and h.text or (t == "password" and "Password" or "Text"), text = value,
      mask = t == "password", placeholder = p:form_placeholder(h.ctl), max_len = multi and 20000 or 500,
      done_label = auto and "Go" or "Done", allow_empty = true, multiline = multi,
      on_done = function(v)
        p:form_set(h.ctl, v)
        p:form_changed(h.ctl)
        if auto then submit(h.ctl) else content:draw(); ui.request_refresh("text") end
      end }
  end
end

function Content:on_tap(x, y)
  for _, b in ipairs(self.buttons or {}) do
    if x >= b.x and x < b.x + b.w and y >= b.y and y < b.y + b.h then b.fn(); return end
  end
  local e = entry()
  if not e or e.url == "about:start" then Lists.start_tap(B, x, y); return end
  local p = e.page
  if not p then return end
  local st = p:status()
  if st.state ~= "ready" and st.state ~= "done" then return end
  local h = p:hit(x, y - CONTENT_Y + cur.scroll, 22)
  local function default_action()
    if h and h.kind == "link" then
      S.rect(x - 30, y - 30, 60, 60, 3, ui.BLACK)     -- feedback where the finger is
      S.refresh_sync("fast")
      open_hit(h)
      return
    end
    if h and h.kind == "control" then edit_control(h); return end
    if x < W // 3 then B.page_turn(-1) else B.page_turn(1) end
  end
  -- scripts first: the page may handle the tap (menus, buttons); taps on plain
  -- text keep turning pages at once
  if st.js and (h or not e.page_turn_only) and p:click(x, y - CONTENT_Y + cur.scroll) then
    e.pending_tap = { fn = default_action, page = p, at = gx.uptime() }
    ui.after(1500, function()                       -- the page did not answer: act anyway
      if e.pending_tap and e.pending_tap.page == p then local t = e.pending_tap; e.pending_tap = nil; t.fn() end
    end)
    return
  end
  default_action()
end

function Content:on_long_press(x, y)
  local e = entry()
  local p = e and e.page
  if not p then return end
  local h = p:hit(x, y - CONTENT_Y + cur.scroll, 22)
  if h and (h.kind == "link" or h.kind == "image") then Lists.link_menu(B, h, { x = x - 10, y = y - 10, w = 20, h = 20 }) end
end

function B.page_turn(d)
  local p = page()
  if not p then return end
  local st = p:status()
  local h = st.height or 0
  local y
  if d > 0 then
    if cur.scroll + CONTENT_H >= h then ui.toast("End of the page", 900); return end
    y = p:next_page(cur.scroll, CONTENT_H)
  else
    if cur.scroll <= 0 then return end
    y = p:prev_page(cur.scroll, CONTENT_H)
  end
  cur.scroll = math.max(0, y)
  B.turns = (B.turns or 0) + 1
  content:draw()
  statusbar:draw()
  ui.request_refresh("text")
end

function B.scroll_to(y)
  cur.scroll = math.max(0, y)
  redraw("text")
end

-- ---------------------------------------------------------------- status bar

local Status = ui.class(ui.View)

function Status:draw_self()
  local y0 = H - BOT_H
  S.fill(0, y0, W, BOT_H, ui.WHITE)
  S.fill(0, y0, W, 2, ui.BLACK)
  local f = ui.font(24)
  local e = entry()
  local p = e and e.page
  if not p then
    S.text(M, y0 + (BOT_H - f:height()) // 2, St.prefs.private and "Private browsing" or "", f, ui.DARK)
    S.text(W - M - f:width(gx.time.clock()), y0 + (BOT_H - f:height()) // 2, gx.time.clock(), f, ui.DARK)
    return
  end
  local st = p:status()
  local left, mid, right = "", "", ""
  if st.state == "ready" or st.state == "done" then
    local n, i = page_count(st)
    left = string.format("Page %d of %d", math.min(i, n), n)
    if st.state == "ready" and st.images > 0 then mid = string.format("Pictures %d/%d", st.images_loaded, st.images) end
  elseif st.state == "loading" or st.state == "styling" then
    left = "Loading…"
  end
  if st.blocked > 0 then right = st.blocked .. (st.blocked == 1 and " ad blocked" or " ads blocked") end
  if St.prefs.private then right = (right ~= "" and right .. " · " or "") .. "Private" end
  local ty = y0 + (BOT_H - f:height()) // 2
  S.text(M, ty, left, f)
  S.text((W - f:width(mid)) // 2, ty, mid, f, ui.DARK)
  S.text(W - M - f:width(right), ty, right, f, ui.DARK)
  -- progress line through the page
  if st.height and st.height > CONTENT_H then
    local frac = math.min(1, (cur.scroll + CONTENT_H) / st.height)
    S.fill(0, y0 + 2, math.floor(W * frac), 4, ui.BLACK)
  end
end

function Status:on_tap(x)
  local p = page()
  if not p then return end
  local st = p:status()
  local n = page_count(st)
  if n <= 1 then return end
  -- jump to a position through the page
  local target = math.floor((x / W) * n)
  cur.scroll = math.max(0, math.min(st.height - CONTENT_H, target * CONTENT_H))
  redraw("text")
end

-- ---------------------------------------------------------------- events

local function on_web(ev)
  -- find the entry this page belongs to
  local te, tt
  for _, t in ipairs(tabs) do
    for _, e in ipairs(t.hist) do if e.page and e.page:id() == ev.id then te, tt = e, t end end
  end
  if not te then return end
  local visible = tt == cur and te == entry()
  local st = te.page:status()
  if ev.what == "ready" or ev.what == "error" or ev.what == "download" then
    te.title = st.title
    if ev.what == "ready" then
      St.add_history(st.url, st.title)
      te.url = st.url ~= "" and st.url or te.url
      if st.refresh and not te.refreshed then
        te.refreshed = true
        if visible then ui.after(50, function() B.go(st.refresh, { referer = te.url }) end) end
      end
      local frag = te.url:match("#(.+)$")
      if visible and frag then local y = te.page:anchor(frag); if y then cur.scroll = math.max(0, y - 20) end end
      if visible and te.scroll and te.scroll > 0 then cur.scroll = te.scroll end
    end
    if ev.what == "error" and st.error and te.url:match("^https://") and te.auto_https and not te.retried_http then
      te.retried_http = true
      te.url = te.url:gsub("^https://", "http://")
      load_entry(te)
      return
    end
    if visible then redraw("full") end
    if ev.what == "download" and visible then Lists.download(B, te) end
  elseif ev.what == "navigate" then
    if visible and st.nav_url then
      local body, ctype = nil, nil
      if st.nav_method == "POST" then body, ctype = te.page:nav_body() end
      ui.after(10, function() B.go(st.nav_url, { referer = te.url, post = body, content_type = ctype, replace = st.nav_replace }) end)
    end
  elseif ev.what == "clicked" then
    local t = te.pending_tap
    if t and t.page == te.page then
      te.pending_tap = nil
      if st.click_result == 1 and visible then t.fn() end
    end
    if visible then content:draw(); ui.request_refresh("text") end
  elseif ev.what == "title" then
    te.title = st.title
    if visible then toolbar:draw(); ui.request_refresh("text") end
  elseif ev.what == "images" or ev.what == "layout" then
    if visible then content:draw(); statusbar:draw(); ui.repaint_overlays(); ui.request_refresh("text") end
  elseif ev.what == "done" then
    if visible then statusbar:draw(); toolbar:draw(); ui.request_refresh("text") end
  elseif ev.what == "progress" then
    if visible and (st.state == "loading" or st.state == "styling") then content:draw(); ui.request_refresh("fast") end
  end
end

-- ---------------------------------------------------------------- start

St.load()
St.apply()
root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
toolbar = root:add(Toolbar{ x = 0, y = 0, w = W, h = TOP_H })
content = root:add(Content{ x = 0, y = CONTENT_Y, w = W, h = CONTENT_H })
statusbar = root:add(Status{ x = 0, y = H - BOT_H, w = W, h = BOT_H })
B.content = content
B.CONTENT_Y, B.CONTENT_H, B.W, B.H = CONTENT_Y, CONTENT_H, W, H
B.load_entry = load_entry
cur = new_tab()
cur.hist[1] = { url = "about:start" }
cur.idx = 1
ui.set_root(root)
ui.request_refresh("full")

local arg = gx.package.arg
if arg and arg ~= "" then B.go(St.to_url(arg) or arg) end

ui.run{
  on_web = on_web,
  on_swipe = function(dir)
    local e = entry()
    if not e or e.url == "about:start" then return end
    if dir == "left" or dir == "up" then B.page_turn(1) elseif dir == "right" or dir == "down" then B.page_turn(-1) end
  end,
  on_resume = function() redraw("full") end,
  on_wifi = function(ev) ui.wifi_event(ev.what) end,
  on_quit = function()
    for _, t in ipairs(tabs) do for _, e in ipairs(t.hist) do close_page(e) end end
  end,
}
