--[[
Downloads - a download manager and a BitTorrent client (download only), apart
from the Browser.

  links        http(s) files: resumable, several at a time, kept going after
               the app is closed (the engine, lib/dl.so, lives until restart)
  torrents     .torrent files and magnet links; trackers, the DHT and peer
               exchange find peers; every piece is checked. It never uploads
               or seeds: when a torrent is complete its connections close.
  where        ~/Downloads (Settings: another folder); books go to
               ~/Books/Downloads so they appear in the library
  notified     when a download finishes or fails (also with the app closed)

Started with "add:<link>", a magnet link or the path of a .torrent file (the
file manager, the Browser) it adds that.
]]

local ui = require("ui")
local dl = require("dl")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local filter = "all"
local home, list_view, summary
local refresh_timer

-- ---------------------------------------------------------------- formatting

local function size(n)
  if not n or n < 0 then return "?" end
  return ui.size_text(n)
end

local function speed(n)
  if not n or n <= 0 then return nil end
  if n >= 1048576 then return string.format("%.1f MB/s", n / 1048576) end
  return string.format("%d KB/s", math.max(1, n // 1024))
end

local function eta(j)
  if not j.rate or j.rate <= 0 or not j.size or j.size <= 0 then return nil end
  local s = (j.size - j.done) // j.rate
  if s < 60 then return s .. " s left" end
  if s < 3600 then return (s // 60) .. " min left" end
  if s < 86400 * 2 then return string.format("%d h %02d left", s // 3600, (s % 3600) // 60) end
  return (s // 86400) .. " days left"
end

local function fraction(j)
  if j.size and j.size > 0 then return math.min(1, j.done / j.size) end
  return 0
end

local function status_line(j)
  local st = j.state
  if st == "done" then
    local where = j.path:find("^/home/reader/Books") and "in your library" or ("in " .. (j.path:match("^/home/reader/(.-)/[^/]*$") or "Downloads"))
    return "Done  ·  " .. size(j.size) .. "  ·  " .. where
  end
  if st == "error" then return "Failed: " .. (j.err or "?") end
  if st == "paused" then
    return "Paused" .. (j.size and j.size > 0 and string.format("  ·  %d%%  ·  %s of %s", math.floor(fraction(j) * 100), size(j.done), size(j.size)) or "")
  end
  if st == "queued" then return j.err and ("Waiting: " .. j.err) or "Waiting to start" end
  if st == "connecting" then return "Connecting…" end
  if st == "metadata" then
    return "Getting the file list from peers…" .. ((j.peers or 0) > 0 and ("  ·  " .. j.peers .. " peers") or "")
  end
  if st == "checking" then return "Checking the data on the card…" end
  local parts = {}
  if j.size and j.size > 0 then
    parts[#parts + 1] = string.format("%d%%", math.floor(fraction(j) * 100))
    parts[#parts + 1] = size(j.done) .. " of " .. size(j.size)
  else parts[#parts + 1] = size(j.done) end
  parts[#parts + 1] = speed(j.rate)
  parts[#parts + 1] = eta(j)
  if j.kind == "torrent" then
    parts[#parts + 1] = (j.peers or 0) .. " peers" .. ((j.seeds or 0) > 0 and (" (" .. j.seeds .. " seeds)") or "")
  end
  local out = {}
  for _, p in ipairs(parts) do if p then out[#out + 1] = p end end
  return table.concat(out, "  ·  ")
end

local function progress_bar(x, y, w, h, f, gray)
  S.rrect_outline(x, y, w, h, h // 2, 2, ui.BLACK)
  local fw = math.floor((w - 6) * math.max(0, math.min(1, f)))
  if fw > 0 then S.rrect(x + 3, y + 3, math.max(fw, h - 6), h - 6, (h - 6) // 2, gray or ui.BLACK) end
end

-- ---------------------------------------------------------------- actions

local show_job, open_settings, add_dialog, refresh

local function toast_err(err) ui.toast(err or "That did not work", 3500) end

local function add_link(link)
  link = (link or ""):gsub("^%s+", ""):gsub("%s+$", "")
  if link == "" then return end
  if link:match("^/") and link:lower():match("%.torrent$") then
    local id, err = dl.add_torrent(link)
    if id then ui.toast("Torrent added") else toast_err(err) end
  else
    if not link:match("^%a[%w+.-]*:") then link = "https://" .. link end
    local id, err = dl.add(link)
    if id then ui.toast(link:match("^magnet:") and "Magnet link added: finding peers" or "Download added")
    else toast_err(err) end
  end
  refresh(true)
end

local function job_menu(j, anchor)
  local items = {}
  if j.state ~= "done" then
    if j.paused or j.state == "paused" or j.state == "error" then
      items[#items + 1] = { label = j.state == "error" and "Try again" or "Resume", fn = function() dl.resume(j.id); refresh(true) end }
    else
      items[#items + 1] = { label = "Pause", fn = function() dl.pause(j.id); refresh(true) end }
    end
  else
    items[#items + 1] = { label = "Open", fn = function()
      local ok, err = gx.files.open(j.path)
      if not ok then toast_err(err) end
    end }
    items[#items + 1] = { label = "Show in Files", fn = function()
      gx.packages.launch(gx.files.manager(), j.path)
    end }
  end
  items[#items + 1] = { label = "Details", fn = function() show_job(j.id) end }
  items[#items + 1] = { label = "Remove from the list", fn = function() dl.remove(j.id, false); refresh(true) end }
  items[#items + 1] = { label = "Remove and delete the files", danger = true, fn = function()
    ui.confirm{ title = "Delete the files?", text = j.name .. "\n\nThe downloaded data is deleted from the card.", ok = "Delete",
      danger = true, on_ok = function() dl.remove(j.id, true); refresh(true) end }
  end }
  ui.menu{ title = j.name, anchor = anchor, items = items }
end

-- ---------------------------------------------------------------- the list

local ROW_H = 150

local function visible_jobs()
  local out = {}
  for _, j in ipairs(dl.list()) do
    local active = j.state ~= "done" and j.state ~= "error"
    if filter == "all" or (filter == "active" and active) or (filter == "done" and not active) then out[#out + 1] = j end
  end
  -- newest first
  table.sort(out, function(a, b) return a.id > b.id end)
  return out
end

local function draw_job(_, j, x, y, w, h)
  S.fill(x, y, w, h, ui.WHITE)
  local icon = j.kind == "torrent" and "magnet" or (j.state == "done" and "check" or "download")
  ui.draw_icon(icon, x + M - 6, y + 22, 56, 56, 44, j.state == "error" and ui.GRAY or ui.BLACK)
  local tx = x + M + 70
  local bw = 110
  local f, fs = ui.font(28, true), ui.font(22)
  S.text_ellipsis(tx, y + 18, j.name, f, w - tx - bw - M + x)
  if j.state ~= "done" then
    progress_bar(tx, y + 66, w - tx - bw - M + x, 22, fraction(j), (j.paused or j.state == "paused") and ui.MID or ui.BLACK)
  end
  S.text_ellipsis(tx, y + (j.state == "done" and 66 or 100), status_line(j), fs, w - tx - M + x - (j.state == "done" and 0 or bw),
    j.state == "error" and ui.BLACK or ui.DARK)
  -- pause / resume
  if j.state ~= "done" then
    local paused = j.paused or j.state == "paused" or j.state == "error"
    ui.draw_icon(paused and (j.state == "error" and "refresh" or "play") or "pause", x + w - M - 84, y + (h - 80) // 2, 80, 80, 44, ui.BLACK)
  end
  S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
end

local Summary = ui.class(ui.View)
function Summary:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local st = dl.stats()
  local f = ui.font(24)
  local t
  if st.total == 0 then t = "Nothing downloading"
  else
    t = (st.active > 0 and (st.active .. " active") or "Nothing active") .. "  ·  " .. st.total .. " in the list"
    local sp = speed(st.rate)
    if sp then t = t .. "  ·  " .. sp end
  end
  S.text(M, self.y + 14, t, f, ui.DARK)
  -- filter chips
  local fb = ui.font(22, true)
  local x = W - M
  self.chips = {}
  for i = 3, 1, -1 do
    local c = ({ { "all", "All" }, { "active", "Active" }, { "done", "Finished" } })[i]
    local cw = fb:width(c[2]) + 36
    x = x - cw
    if filter == c[1] then S.rrect(x, self.y + 8, cw, 46, 23, ui.BLACK) else S.rrect_outline(x, self.y + 8, cw, 46, 23, 2, ui.BLACK) end
    S.text(x + 18, self.y + 8 + (46 - fb:height()) // 2, c[2], fb, filter == c[1] and ui.WHITE or ui.BLACK)
    self.chips[i] = { x = x, w = cw, id = c[1] }
    x = x - 10
  end
  S.fill(0, self.y + self.h - 1, W, 1, ui.LIGHT)
end
function Summary:on_tap(x)
  for _, c in pairs(self.chips or {}) do
    if x >= c.x and x < c.x + c.w then filter = c.id; refresh(true) return end
  end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local f = ui.font(28)
  S.text_wrap(M + 20, self.y + 120, "Tap + to download a file from a link, a magnet link or a .torrent file.\n\n" ..
    "Downloads go on when you leave the app; you get a notification when one is done. Books go straight into your library.\n\n" ..
    "Torrents here only download: nothing is uploaded or shared back.", f, W - 2 * M - 40, 12, 6, ui.DARK)
end

local last_sig
function refresh(force)
  if not list_view then return end
  local jobs = visible_jobs()
  -- redraw only what changed
  local sig = {}
  for _, j in ipairs(jobs) do sig[#sig + 1] = j.id .. j.state .. j.done .. (j.rate or 0) .. (j.peers or 0) end
  local s = filter .. table.concat(sig, "|")
  if not force and s == last_sig then return end
  local structure_changed = force or not last_sig or #jobs ~= #list_view.items
  last_sig = s
  list_view:set_items(jobs)
  list_view.hidden = #jobs == 0
  home.empty.hidden = #jobs > 0
  if ui.app.root == home and not ui.top_overlay() then
    summary:draw()
    if #jobs == 0 then home.empty:draw() else list_view:draw() end
    ui.request_refresh(structure_changed and "text" or "fast")
  end
end

-- ---------------------------------------------------------------- adding

function add_dialog(anchor)
  ui.menu{ anchor = anchor, title = "Add a download", items = {
    { label = "A link or magnet link…", sub = "http://, https:// or magnet:", fn = function()
      ui.ask_text{ title = "Download a link", placeholder = "https://… or magnet:?xt=…", done_label = "Download",
        allow_empty = false, max_len = 1400, on_done = add_link }
    end },
    { label = "A .torrent file…", sub = "From your Downloads or anywhere on the card", fn = function()
      gx.files.pick{ title = "Choose a torrent", types = "torrent", multiple = true, dir = "/home/reader/Downloads" }
    end },
  } }
end

-- ---------------------------------------------------------------- details

function show_job(id)
  local j = dl.get(id)
  if not j then return end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local tab = j.kind == "torrent" and "files" or nil
  local header
  local function actions()
    local a = {}
    if j.state ~= "done" then
      local paused = j.paused or j.state == "paused" or j.state == "error"
      a[#a + 1] = { icon = paused and "play" or "pause", fn = function()
        if paused then dl.resume(id) else dl.pause(id) end
        j = dl.get(id) or j
        header.actions = actions()
        scr:redraw("text")
      end }
    end
    a[#a + 1] = { icon = "more", fn = function(r) job_menu(j, r) end }
    return a
  end
  header = scr:add(ui.Header{ title = j.name, actions = actions() })
  local Top = ui.class(ui.View)
  function Top:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local y = self.y + 20
    local f, fb, fs = ui.font(24), ui.font(24, true), ui.font(22)
    if j.state ~= "done" then progress_bar(M, y, W - 2 * M, 30, fraction(j)); y = y + 50 end
    S.text_ellipsis(M, y, status_line(j), fb, W - 2 * M)
    y = y + 44
    local rows = {}
    rows[#rows + 1] = { "Size", j.size and j.size > 0 and size(j.size) or "not known yet" }
    if j.state ~= "done" then rows[#rows + 1] = { "Downloaded", size(j.done) } end
    rows[#rows + 1] = { "Saved to", (j.path ~= "" and j.path or j.dir):gsub("^/home/reader/", "") }
    if j.kind == "http" then rows[#rows + 1] = { "From", j.url } end
    if j.kind == "torrent" then
      local info = dl.info(id) or {}
      if info.pieces then rows[#rows + 1] = { "Pieces", string.format("%d of %d  (%s each)", info.have_pieces, info.pieces, size(info.piece_size)) } end
      rows[#rows + 1] = { "Peers", string.format("%d connected  ·  %d known  ·  DHT %d nodes", info.connections or 0, info.known_peers or 0, info.dht_nodes or 0) }
      if info.private then rows[#rows + 1] = { "Private", "trackers only (no DHT or peer exchange)" } end
      rows[#rows + 1] = { "Hash", info.hash or "" }
    end
    for _, r in ipairs(rows) do
      S.text(M, y, r[1], f, ui.DARK)
      S.text_ellipsis(M + 220, y, r[2], fb, W - 2 * M - 220)
      y = y + 40
    end
    self.tabs_y = nil
    if tab then
      y = y + 10
      self.tabs_y = y
      local tw = (W - 2 * M) // 3
      for i, t in ipairs({ { "files", "Files" }, { "peers", "Peers" }, { "trackers", "Trackers" } }) do
        local x = M + (i - 1) * tw
        if tab == t[1] then S.rrect(x + 4, y, tw - 8, 60, 30, ui.BLACK) else S.rrect_outline(x + 4, y, tw - 8, 60, 30, 2, ui.BLACK) end
        local ft = ui.font(24, true)
        S.text(x + (tw - ft:width(t[2])) // 2, y + (60 - ft:height()) // 2, t[2], ft, tab == t[1] and ui.WHITE or ui.BLACK)
      end
    end
  end
  -- as tall as its lines (see Top:draw_self)
  local nrows = 3 + (j.state ~= "done" and 1 or 0) + (j.kind == "http" and 1 or 0)
  if j.kind == "torrent" then
    local info = dl.info(id) or {}
    nrows = nrows + 2 + (info.pieces and 1 or 0) + (info.private and 1 or 0)
  end
  local top_h = 20 + (j.state ~= "done" and 50 or 0) + 44 + nrows * 40 + (tab and 100 or 20)
  local top = scr:add(Top{ x = 0, y = 112, w = W, h = top_h })
  local pager
  local function tab_items()
    local items = {}
    if tab == "files" then
      for i, f in ipairs(dl.files(id)) do
        items[#items + 1] = { title = f.name, check = f.wanted,
          sub = string.format("%s  ·  %d%%", size(f.size), f.size > 0 and math.floor(100 * f.done / f.size) or 100),
          fn = function()
            dl.set_wanted(id, i, not f.wanted)
            pager:set_items(tab_items()); pager:redraw("text")
          end }
      end
      if #items == 0 then items[1] = { title = "The file list comes from the peers first…", gray = ui.DARK } end
    elseif tab == "peers" then
      for _, p in ipairs(dl.peers(id)) do
        items[#items + 1] = { title = p.client .. (p.seed and "  (seed)" or ""),
          sub = string.format("%s  ·  has %d%%  ·  %s received%s", p.ip, math.floor(p.progress * 100), size(p.got), p.choked and "  ·  waiting for its turn" or ""),
          right = speed(p.rate) }
      end
      if #items == 0 then items[1] = { title = "No peer connected right now", gray = ui.DARK } end
    elseif tab == "trackers" then
      for _, t in ipairs(dl.trackers(id)) do
        local sub = t.status
        if t.seeds and t.seeds >= 0 then sub = sub .. string.format("  ·  %d seeds, %d peers", t.seeds, math.max(0, t.leechers)) end
        if t.next and t.next > 0 then sub = sub .. "  ·  again in " .. (t.next >= 60 and (t.next // 60 .. " min") or (t.next .. " s")) end
        items[#items + 1] = { title = t.url, sub = sub }
      end
      if #items == 0 then items[1] = { title = "No trackers: peers come from the DHT and other peers", gray = ui.DARK } end
    end
    return items
  end
  if tab then
    pager = scr:add(ui.Pager{ x = 0, y = 112 + top_h, w = W, h = H - 112 - top_h, item_h = 100, items = tab_items(),
      draw_item = function(_, it, x, y, w, h) ui.draw_list_row(it, x, y, w, h) end })
    pager.on_item = function(_, it) if it.fn then it.fn() end end
    function top:on_tap(x, y)
      if self.tabs_y and y >= self.tabs_y and y < self.tabs_y + 60 then
        local i = math.max(1, math.min(3, (x - M) // ((W - 2 * M) // 3) + 1))
        tab = ({ "files", "peers", "trackers" })[i]
        pager.page = 1
        pager:set_items(tab_items())
        scr:redraw("text")
      end
    end
  end
  -- keep it current while it is shown
  local t
  t = ui.every(2000, function()
    if ui.app.root ~= scr then ui.cancel(t) return end
    if ui.top_overlay() then return end
    local nj = dl.get(id)
    if not nj then ui.cancel(t) ui.pop_screen() return end
    j = nj
    top:draw()
    if pager then pager:set_items(tab_items()); pager:draw() end
    ui.request_refresh("fast")
  end)
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- settings

function open_settings()
  local scr
  local function items()
    local c = dl.config()
    local limits = { [0] = "No limit", [100] = "100 KB/s", [250] = "250 KB/s", [500] = "500 KB/s", [1000] = "1 MB/s", [2000] = "2 MB/s" }
    return {
      { title = "Save downloads in", sub = c.dir:gsub("^/home/reader/", ""), fn = function()
        local opts = {}
        for _, d in ipairs({ { "/home/reader/Downloads", "Downloads" }, { "/home/reader/Books/Downloads", "Books/Downloads (the library)" },
                             { "/home/reader", "Home" }, { "/home/reader/Documents", "Documents" } }) do
          opts[#opts + 1] = { id = d[1], label = d[2] }
        end
        ui.choose{ title = "Save downloads in", options = opts, selected = c.dir,
          on_choose = function(id) dl.set_config{ dir = id }; scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Put books in the library", sub = "EPUB, PDF, MOBI, comics… go to Books/Downloads", check = c.books_to_library,
        fn = function() dl.set_config{ books_to_library = not c.books_to_library }; scr:set_items(items()); scr:redraw("text") end },
      { title = "Notifications", sub = "When a download is done or fails", check = c.notify,
        fn = function() dl.set_config{ notify = not c.notify }; scr:set_items(items()); scr:redraw("text") end },
      { title = "Stay awake while downloading", sub = "The Kobo does not fall asleep (Wi-Fi stops when it sleeps)", check = c.keep_awake,
        fn = function() dl.set_config{ keep_awake = not c.keep_awake }; scr:set_items(items()); scr:redraw("text") end },
      { title = "Files at the same time", right = tostring(c.max_http), fn = function()
        local opts = {}
        for n = 1, 4 do opts[#opts + 1] = { id = n, label = tostring(n) } end
        ui.choose{ title = "Files at the same time", options = opts, selected = c.max_http,
          on_choose = function(id) dl.set_config{ max_http = id }; scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Torrent connections", right = tostring(c.max_peers), sub = "More can be faster; Wi-Fi has room for about 12", fn = function()
        local opts = {}
        for _, n in ipairs({ 4, 6, 8, 10, 12 }) do opts[#opts + 1] = { id = n, label = n .. " peers" } end
        ui.choose{ title = "Torrent connections", options = opts, selected = c.max_peers,
          on_choose = function(id) dl.set_config{ max_peers = id }; scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Speed limit", right = limits[c.rate_limit_kb] or (c.rate_limit_kb .. " KB/s"), fn = function()
        local opts = {}
        for _, n in ipairs({ 0, 100, 250, 500, 1000, 2000 }) do opts[#opts + 1] = { id = n, label = limits[n] } end
        ui.choose{ title = "Speed limit", options = opts, selected = c.rate_limit_kb,
          on_choose = function(id) dl.set_config{ rate_limit_kb = id }; scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "DHT", sub = "Find peers without trackers (needed by many magnet links)", check = c.dht,
        fn = function() dl.set_config{ dht = not c.dht }; scr:set_items(items()); scr:redraw("text") end },
      { title = "Peer exchange", sub = "Learn about more peers from the connected ones", check = c.pex,
        fn = function() dl.set_config{ pex = not c.pex }; scr:set_items(items()); scr:redraw("text") end },
      { title = "Clear finished downloads", sub = "From the list (the files stay)", fn = function()
        local n = dl.clear_finished()
        ui.toast(n .. " removed from the list")
      end },
      { title = "About", sub = "Download only: torrents never upload or seed", fn = function()
        ui.dialog{ title = "Downloads", text = "A download manager and BitTorrent client for GlyphexOS.\n\n" ..
          "Links: http and https, resumable. Torrents: .torrent files and magnet links, HTTP and UDP trackers, the DHT " ..
          "(read-only) and peer exchange. Every piece is checked against its hash.\n\nTorrents here only download: " ..
          "nothing is offered to other peers, and when a torrent is complete its connections close.\n\n" ..
          "Only download what you are allowed to.", buttons = { { label = "OK" } } }
      end },
    }
  end
  scr = ui.list_screen{ title = "Settings", items = items(), item_h = 116 }
end

-- ---------------------------------------------------------------- home

home = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
home:add(ui.Header{ title = "Downloads", back = false, actions = {
  { icon = "plus", fn = function(r) add_dialog(r) end },
  { icon = "settings", fn = function() open_settings() end } } })
summary = home:add(Summary{ x = 0, y = 112, w = W, h = 64 })
home.empty = home:add(Empty{ x = 0, y = 176, w = W, h = H - 176 })
list_view = home:add(ui.Pager{ x = 0, y = 176, w = W, h = H - 176, item_h = ROW_H, items = {}, draw_item = draw_job })
function list_view:on_item(j, i)
  -- the pause / resume button at the right
  local per = self:per_page()
  local k = (i - 1) % per + 1
  local _, cy = self:cell(k)
  if self.last_tap_x and self.last_tap_x > W - M - 110 and j.state ~= "done" then
    if j.paused or j.state == "paused" or j.state == "error" then dl.resume(j.id) else dl.pause(j.id) end
    refresh(true)
    return
  end
  show_job(j.id)
end
local pager_tap = list_view.on_tap
function list_view:on_tap(x, y) self.last_tap_x = x; pager_tap(self, x, y) end
local pl = list_view.on_long_press
function list_view:on_long_press(x, y)
  local per = self:per_page()
  for k = 1, per do
    local cx, cy, cw, ch = self:cell(k)
    if y >= cy and y < cy + ch then
      local j = self.items[(self.page - 1) * per + k]
      if j then job_menu(j, { x = cx, y = cy, w = cw, h = ch }) end
      return
    end
  end
  if pl then pl(self, x, y) end
end

ui.set_root(home)
refresh(true)
refresh_timer = ui.every(2000, function() refresh(false) end)

-- links given at the start (Browser, file manager)
local function handle_arg(arg)
  if not arg or arg == "" then return end
  local link = arg:match("^add:(.+)$") or arg
  if link:match("^magnet:") or link:match("^https?://") or link:lower():match("%.torrent$") then add_link(link) end
end
handle_arg(gx.package.arg)

ui.run{
  on_resume = function(ev)
    if ev.result == "files:picked" then
      for _, p in ipairs(gx.files.result() or {}) do add_link(p) end
    end
    local a = (ev.result or ""):match("^launch:(.+)$")
    if a then handle_arg(a) end
    refresh(true)
  end,
}
