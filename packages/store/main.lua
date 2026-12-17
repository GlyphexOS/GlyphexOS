--[[
App Store - apps for GlyphexOS (built in).

  Apps        everything in the catalogue (GlyphexOS/apps on GitHub: index.ini,
              apps/<id>.gxa, icons/<id>.png), by category, with search; choose
              several to install them in one go
  Installed   the apps on this Kobo: open, update, remove
  Updates     the apps that have a newer version, one by one or all of them.
              GlyphexOS itself is updated in Settings > Updates

Sources (docs/sdk/app-repositories.md): the official GlyphexOS repository
is always first; anyone can host another one (a folder with index.ini on
any HTTPS server, e.g. a GitHub repository) and the user adds it under
Sources. If two sources offer the same app id, the first one wins; an
installed app is only updated from the source it came from. The list is
kept in repos.ini in this app's data folder, which the system's daily
update check reads too.

Downloads use the system's HTTPS client (gx.net) and are checked against the
SHA-256 in the catalogue before they replace anything. Apps go into
~/Apps/<id>.gxa; removing one never touches its data unless asked.

Arguments: "updates" (from the update notifications) opens the Updates tab,
"installed" the Installed tab, "show <id>" the page of one app, "whatsnew" shows what is new in GlyphexOS.

Catalogue keys read since 0.8: changes (what is new in this version: shown
on the app's page and in the "updated" notification), requires (apps
installed with it), min_system (oldest GlyphexOS it runs on).
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local OFFICIAL = (os.getenv and os.getenv("GXSIM_STORE_URL")) or "https://raw.githubusercontent.com/GlyphexOS/apps/main/"
local DATA = gx.package.data_dir
local ICONS = gx.package.cache_dir .. "/icons"
local APPS = gx.paths.apps
gx.fs.mkdir(DATA)
gx.fs.mkdir(gx.package.cache_dir)
gx.fs.mkdir(ICONS)

local catalog, by_id = {}, {}
local loading, load_error = false, nil
local ARG = gx.package.arg or ""
local tab = ARG:match("^updates") and 3 or ARG:match("^installed") and 2 or ARG:match("^whatsnew") and 3 or 1
local API = gx.api or 2
local category = "All"
local jobs = {}                  -- net job id -> function(status)
local root, tabs, list
local show_tab, refresh_list, sources_screen   -- forward

-- ---------------------------------------------------------------- network jobs

local function fetch(url, opts, cb)
  local id, err = gx.net.get(url, opts)
  if not id then cb({ state = "failed", error = err }) return end
  jobs[id] = cb
  return id
end

local function on_async(ev)
  if ev.key ~= "net" then return end
  local cb = jobs[ev.id]
  if not cb then return end
  local st = gx.net.status(ev.id)
  if not st or st.state == "running" then return end
  jobs[ev.id] = nil
  gx.net.forget(ev.id)
  cb(st)
end

-- ---------------------------------------------------------------- sources

local repos = {}                 -- { name, url, enabled, official, apps (count), error, info }

local function key_of(url)       -- a file name for a source's cached index
  local h = 0
  for i = 1, #url do h = (h * 31 + url:byte(i)) % 4294967296 end
  return string.format("%08x", h)
end

local function norm_url(u)
  u = (u or ""):gsub("^%s+", ""):gsub("%s+$", "")
  -- "owner/repo" or "owner/repo/branch": a GitHub repository
  local o, r, b = u:match("^([%w%-_.]+)/([%w%-_.]+)/?([%w%-_.]*)$")
  if o and not u:find("^https?:") then u = "https://raw.githubusercontent.com/" .. o .. "/" .. r .. "/" .. (b ~= "" and b or "main") .. "/" end
  u = u:gsub("/index%.ini$", "/")
  if not u:find("/$") then u = u .. "/" end
  return u
end

local function save_repos()
  local t = { "# App Store sources (App Store > Sources; docs/sdk/app-repositories.md)" }
  for _, r in ipairs(repos) do
    if not r.official or not r.enabled then
      t[#t + 1] = ""
      t[#t + 1] = "[" .. r.name:gsub("[%[%]\n]", "") .. "]"
      t[#t + 1] = "url = " .. r.url
      t[#t + 1] = "enabled = " .. (r.enabled and "yes" or "no")
      if r.official then t[#t + 1] = "official = yes" end
    end
  end
  gx.fs.write(DATA .. "/repos.ini", table.concat(t, "\n") .. "\n")
end

local function load_repos()
  repos = { { name = "GlyphexOS", url = OFFICIAL, enabled = true, official = true } }
  local text = gx.fs.read(DATA .. "/repos.ini") or ""
  local cur
  for line in text:gmatch("[^\r\n]+") do
    local sec = line:match("^%s*%[(.-)%]%s*$")
    if sec then cur = { name = sec, enabled = true }
    elseif cur and not line:match("^%s*[#;]") then
      local k, v = line:match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
      if k == "url" then cur.url = norm_url(v)
      elseif k == "enabled" then cur.enabled = not (v == "no" or v == "false" or v == "0")
      elseif k == "official" then cur.official = true end
      if cur.url and not cur.added then
        cur.added = true
        if cur.official then repos[1].enabled = cur.enabled
        else repos[#repos + 1] = cur end
      end
    end
  end
end

-- which source each installed app came from (id -> url)
local origins = {}
local function load_origins()
  origins = {}
  for line in (gx.fs.read(DATA .. "/origins.tsv") or ""):gmatch("[^\n]+") do
    local id, url = line:match("^([^\t]+)\t(.+)$")
    if id then origins[id] = url end
  end
end
local function save_origin(id, url)
  origins[id] = url
  local t = {}
  for k, v in pairs(origins) do t[#t + 1] = k .. "\t" .. v end
  table.sort(t)
  gx.fs.write(DATA .. "/origins.tsv", table.concat(t, "\n") .. "\n")
end

-- ---------------------------------------------------------------- catalogue

-- index.ini: an optional [repository] section (name, description, maintainer,
-- homepage), then one [app id] section per app
local function parse_index(text, repo)
  local out, cur, info = {}, nil, {}
  for line in (text or ""):gmatch("[^\r\n]+") do
    local sec = line:match("^%s*%[([^%]]+)%]%s*$")
    if sec then
      if sec == "repository" then cur = info else cur = { id = sec }; out[#out + 1] = cur end
    elseif cur and not line:match("^%s*[#;]") then
      local k, v = line:match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
      if k then cur[k] = v end
    end
  end
  local ok = {}
  for _, a in ipairs(out) do
    a.size = tonumber(a.size) or 0
    a.api = tonumber(a.api) or 1
    a.category = a.category or "Tools"
    a.repo = repo
    if a.name and a.version and a.file and a.sha256 and #a.sha256 == 64 and a.id:find("%.") and not a.file:find("%.%.") then
      ok[#ok + 1] = a
    end
  end
  return ok, info
end

-- all enabled sources together: the first source that lists an id wins,
-- except that an installed app is shown from the source it came from
local function merge()
  catalog, by_id = {}, {}
  for _, r in ipairs(repos) do
    if r.enabled and r.apps_list then
      for _, a in ipairs(r.apps_list) do
        local o = origins[a.id]
        local have = by_id[a.id]
        if not have or (o and o == r.url and have.repo.url ~= o) then
          if have then for i, x in ipairs(catalog) do if x == have then table.remove(catalog, i) break end end end
          by_id[a.id] = a
          catalog[#catalog + 1] = a
        end
      end
    end
  end
  table.sort(catalog, function(a, b) return a.name:lower() < b.name:lower() end)
end

local function set_repo_index(r, text)
  local list_, info = parse_index(text, r)
  r.apps_list = list_
  r.apps = #list_
  r.info = info
  if r.official and info.name then r.title = info.name end
end

local function installed()
  local t = {}
  for _, p in ipairs(gx.packages.list()) do t[p.id] = p end
  return t
end

local function newer(a, b) return gx.update.compare(a or "0", b or "0") > 0 end

local is_installing               -- fn(id), set below
local function app_state(a, inst)
  inst = inst or installed()
  local p = inst[a.id]
  if is_installing(a.id) then return "installing" end
  if not p then return "get" end
  -- updates only from the source the app came from (or the official one)
  local from = origins[a.id] or OFFICIAL
  if newer(a.version, p.version) and not p.system and a.repo.url == from then return "update" end
  return "open"
end

local want_app                     -- an app to open once the catalogue is there
local show_app                     -- fn(a), set below
local function load_catalog(quiet)
  if loading then return end
  for _, r in ipairs(repos) do
    if not r.apps_list then
      local cached = gx.fs.read(DATA .. "/index-" .. key_of(r.url) .. ".ini")
      if cached then set_repo_index(r, cached) end
    end
  end
  merge()
  if not gx.net.online() then
    load_error = #catalog == 0 and tr("Connect to Wi-Fi to see the apps (Settings > Wi-Fi & FTP).") or nil
    if not quiet and #catalog > 0 then ui.toast(tr("Offline: showing the apps from last time"), 2500) end
    refresh_list()
    return
  end
  loading = true
  load_error = nil
  refresh_list()
  local pending = 0
  for _, r in ipairs(repos) do
    if r.enabled then
      pending = pending + 1
      fetch(r.url .. "index.ini", { max = 2097152 }, function(st)
        pending = pending - 1
        if st.state == "done" and st.body and #st.body > 0 then
          set_repo_index(r, st.body)
          r.error = (r.apps == 0) and "No apps in its index.ini" or nil
          if r.apps > 0 then gx.fs.write(DATA .. "/index-" .. key_of(r.url) .. ".ini", st.body) end
        else
          r.error = st.error or tr("not reachable")
        end
        if pending == 0 then
          loading = false
          merge()
          if #catalog == 0 then load_error = trf("Could not load the apps: %s", (repos[1].error or "?"))
          elseif not quiet then
            for _, x in ipairs(repos) do if x.enabled and x.error then ui.toast(x.name .. ": " .. x.error, 3000) break end end
          end
          refresh_list()
          if want_app and by_id[want_app] then
            local a = by_id[want_app]
            want_app = nil
            show_app(a)
          end
        end
      end)
    end
  end
  if pending == 0 then loading = false; refresh_list() end
end

-- ---------------------------------------------------------------- icons

local icon_cache, icon_wanted = {}, {}

local function icon_of(a, size)
  local k = a.id .. "@" .. size
  if icon_cache[k] ~= nil then return icon_cache[k] or nil end
  local img
  local p = installed()[a.id]
  if p then img = gx.image.icon(a.id, size) end
  if not img then
    local f = ICONS .. "/" .. a.id .. ".png"
    local full = gx.fs.stat(f) and gx.image.load(f)
    img = full and full:fit(size, size)
    if not full and a.icon and not icon_wanted[a.id] and gx.net.online() then
      icon_wanted[a.id] = true
      fetch(a.repo.url .. a.icon, { to = f }, function(st)
        if st.state == "done" then
          for key in pairs(icon_cache) do if key:find("^" .. a.id:gsub("%p", "%%%0") .. "@") then icon_cache[key] = nil end end
          ui.after(30, function() if list then list:redraw("text") end end)
        end
      end)
      return nil
    end
  end
  icon_cache[k] = img or false
  return img
end

-- ---------------------------------------------------------------- installing
--
-- Q is everything the user asked for since the queue was last empty: one app
-- or forty. One is downloaded at a time. Its screen (installs_screen) shows
-- every app with its state; the lists show a line at the bottom while it runs.
-- There is one message at the end, not one per app.

local Q = { items = {}, running = nil }
local in_background = false
local installs_view                  -- the open progress screen
local page_view                      -- the open app page: { id = , update = fn() }
local strip                          -- the line at the bottom of the lists

local function q_find(id)
  for i = #Q.items, 1, -1 do if Q.items[i].a.id == id then return Q.items[i] end end
end
local function q_open(it) return it.state == "waiting" or it.state == "loading" end
local function q_active() return Q.running ~= nil end
function is_installing(id) local it = q_find(id) return it ~= nil and q_open(it) end
local function q_counts()
  local c = { total = #Q.items, done = 0, failed = 0, stopped = 0, left = 0, bytes = 0, size = 0 }
  for _, it in ipairs(Q.items) do
    local size = math.max(it.total or 0, it.a.size or 0, 1)
    c.size = c.size + size
    if it.state == "done" then c.done = c.done + 1; c.bytes = c.bytes + size
    elseif it.state == "failed" then c.failed = c.failed + 1
    elseif it.state == "stopped" then c.stopped = c.stopped + 1
    else c.left = c.left + 1; c.bytes = c.bytes + math.min(size, it.got or 0) end
  end
  return c
end
local function item_pct(it) return math.floor(100 * math.min(1, (it.got or 0) / math.max(it.total or 0, it.a.size or 0, 1))) end

local function progress_text(a)
  local it = q_find(a.id)
  if not it or not q_open(it) then return "" end
  return it.state == "waiting" and tr("Waiting") or item_pct(it) .. "%"
end

local function q_changed(what)           -- "tick": only numbers moved; "state": an app began or ended
  if in_background then return end
  if installs_view then installs_view:update(what) return end
  if page_view then page_view.update(what) return end
  if ui.screen_depth() > 0 or not root then return end
  if what == "state" then show_tab(tab, "keep")
  elseif strip then
    strip:redraw("text")
    for _, it in ipairs(list and list.items or {}) do
      if it.app and it.state == "installing" then it.right = progress_text(it.app) end
    end
    list:redraw("text")
  end
end

local function names_of(state, max)
  local t = {}
  for _, it in ipairs(Q.items) do if it.state == state then t[#t + 1] = it.a.name end end
  if #t > max then return table.concat(t, ", ", 1, max) .. "…" end
  return table.concat(t, ", ")
end

local function q_finished()
  if Q.timer then ui.cancel(Q.timer); Q.timer = nil end
  local c = q_counts()
  if in_background then                  -- nobody saw it: one notification for all of them, then close
    local title = c.done == 0 and tr("The apps could not be installed") or
                  c.done == 1 and trf("%s is installed", names_of("done", 1)) or trn("%s app installed", "%s apps installed", c.done)
    local body = c.done > 1 and names_of("done", 8) or ""
    if c.failed > 0 then body = body .. (body ~= "" and ". " or "") .. trf("Not installed: %s", names_of("failed", 4)) end
    if c.done + c.failed > 0 then gx.notify.send{ title = title, body = body, action = "app:org.glyphex.store installed" } end
    gx.exit()
    return
  end
  if not installs_view and c.total > 0 then
    if c.failed > 0 then ui.toast(trf("Not installed: %s", names_of("failed", 4)), 4000)
    elseif c.done == 0 then                                -- the user stopped it: no message
    elseif c.total == 1 then ui.toast(trf("%s is installed", Q.items[1].a.name), 2500)
    else ui.toast(trn("%s app installed", "%s apps installed", c.done), 2500) end
  end
  q_changed("state")
end

local function q_next()
  if Q.running then return end
  local it
  for _, x in ipairs(Q.items) do if x.state == "waiting" then it = x break end end
  if not it then q_finished() return end
  it.state, it.got, it.total = "loading", 0, it.a.size
  Q.running = it
  local a = it.a
  local was = installed()[a.id]
  it.from = was and was.version or nil
  it.job = fetch(a.repo.url .. a.file, { to = APPS .. "/" .. a.id .. ".gxa", sha256 = a.sha256 }, function(st)
    it.job = nil
    Q.running = nil
    if st.state == "done" then
      save_origin(a.id, a.repo.url)
      gx.packages.rescan()               -- a copy that runs in the background starts again with the new version
      for key in pairs(icon_cache) do if key:find(a.id, 1, true) == 1 then icon_cache[key] = nil end end
      it.state = "done"
    elseif it.state ~= "stopped" then
      it.state, it.err = "failed", st.error or tr("the download failed")
    end
    q_changed("state")
    q_next()
  end)
  if not it.job and it.state == "loading" and Q.running == it then       -- it did not even begin
    Q.running = nil
    it.state, it.err = "failed", it.err or tr("the download failed")
    q_next()
    return
  end
  if not Q.timer then
    Q.timer = ui.every(1000, function()
      local r = Q.running
      local st = r and r.job and gx.net.status(r.job)
      if not st then return end
      local before = item_pct(r)
      r.got = st.done
      if st.total > 0 then r.total = st.total end
      if item_pct(r) ~= before then q_changed("tick") end
    end)
  end
  q_changed("state")
end

local function q_stop(it)                -- one app, or everything that is left
  for _, x in ipairs(Q.items) do
    if (it == nil or x == it) and q_open(x) then
      local job = x.job
      x.state = "stopped"
      if job then gx.net.cancel(job) end
    end
  end
  q_changed("state")
end

local function too_new(a) return a.api > API or (a.min_system and a.min_system ~= "" and gx.update.compare(gx.version, a.min_system) < 0) end

local function confirm_source(a, go)
  ui.dialog{ title = trf("Install from “%s”?", a.repo.name),
    text = trf("%s comes from a source you added (%s), not from GlyphexOS. Apps run with the same rights as the built-in ones: only install apps from people you trust.", a.name, a.repo.url),
    buttons = { { label = tr("Cancel") }, { label = tr("Install"), on_tap = function() a.repo.trusted_once = true; go() end } } }
end

local installs_screen                    -- below

--- Install or update apps, one after the other. Returns true when it began.
local function install(apps)
  if #apps == 0 then return end
  if not gx.net.online() then ui.toast(tr("Connect to Wi-Fi first"), 2500) return end
  for _, a in ipairs(apps) do            -- ask once per source, then install them all
    if not a.repo.official and not a.repo.trusted_once then confirm_source(a, function() install(apps) end) return end
  end
  if #apps == 1 and too_new(apps[1]) then
    local a = apps[1]
    ui.dialog{ title = a.name, text = trf("This version of %s needs GlyphexOS %s or newer. Update GlyphexOS first (Settings > Updates).", a.name, ((a.min_system and a.min_system ~= "") and a.min_system or (trf("with API level %s", a.api)))), buttons = { { label = tr("OK") } } }
    return
  end
  if not q_active() then Q.items = {} end                 -- a new round
  local inst = installed()
  local function add(a, for_app)
    local have = q_find(a.id)
    if have and q_open(have) then return end
    if too_new(a) then
      Q.items[#Q.items + 1] = { a = a, state = "failed", err = tr("needs a newer GlyphexOS") }
      return
    end
    for id in (a.requires or ""):gmatch("[^,%s]+") do     -- apps it needs, first
      local dep = by_id[id]
      if dep and dep ~= a and not inst[id] then add(dep, a.name) end
    end
    Q.items[#Q.items + 1] = { a = a, state = "waiting", for_app = for_app }
  end
  for _, a in ipairs(apps) do add(a) end
  q_next()
  return true
end

-- The progress screen: a bar for all of them, and one row per app.
function installs_screen()
  if installs_view then return end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local header = scr:add(ui.Header{ title = "", subtitle = "", back = function()
    installs_view = nil
    ui.pop_screen()
    show_tab(tab, "keep")
  end })
  local Total = ui.class(ui.View)
  function Total:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local c = q_counts()
    local frac = c.bytes / math.max(1, c.size)
    local f = ui.font(34, true)
    local t = math.floor(frac * 100 + 0.5) .. "%"
    local bw = self.w - 2 * M - f:width("100%") - 24
    local by = self.y + 34
    S.rrect_outline(M, by, bw, 28, 14, 2, ui.BLACK)
    if frac > 0 then S.rrect(M, by, math.max(28, math.floor(bw * frac)), 28, 14, ui.BLACK) end
    S.text(self.w - M - f:width(t), by + 14 - f:height() // 2, t, f)
    S.fill(0, self.y + self.h - 2, self.w, 2, ui.LIGHT)
  end
  local total = scr:add(Total{ x = 0, y = 112, w = W, h = 96 })
  local TOP, FOOT, RH = 208, 150, 128
  local function state_text(it)
    if it.state == "waiting" then return it.for_app and trf("Waiting  ·  needed by %s", it.for_app) or tr("Waiting") end
    if it.state == "loading" then
      return trf("Downloading  ·  %s of %s", ui.size_text(it.got or 0), ui.size_text(math.max(it.total or 0, it.a.size)))
    end
    if it.state == "done" then return it.from and trf("Updated from %s to %s", it.from, it.a.version) or trf("Installed  ·  version %s", it.a.version) end
    if it.state == "stopped" then return tr("Stopped") end
    return trf("Not installed: %s", tostring(it.err))
  end
  local rows = scr:add(ui.Pager{ x = 0, y = TOP, w = W, h = H - TOP - FOOT, item_h = RH, items = Q.items,
    draw_item = function(_, it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local ic = icon_of(it.a, 80)
      if ic then S.image(ic, M, y + (h - 80) // 2, ui.BLACK) else S.rrect_outline(M, y + (h - 80) // 2, 80, 80, 16, 2, ui.LIGHT) end
      local tx, tw = M + 106, w - 2 * M - 106 - 90
      local f, fs = ui.font(30, it.state == "loading"), ui.font(22)
      S.text_ellipsis(tx, y + 18, it.a.name, f, tw)
      S.text_ellipsis(tx, y + 60, state_text(it), fs, tw, it.state == "failed" and ui.BLACK or ui.DARK)
      local cx, cy = w - M - 26, y + h // 2
      if it.state == "done" then
        S.circle(cx, cy, 24, ui.BLACK)
        S.line(cx - 11, cy, cx - 3, cy + 9, 5, ui.WHITE); S.line(cx - 3, cy + 9, cx + 12, cy - 9, 5, ui.WHITE)
      elseif it.state == "failed" then
        S.circle(cx, cy, 24, ui.BLACK, 3)
        S.fill(cx - 2, cy - 13, 5, 17, ui.BLACK); S.fill(cx - 2, cy + 9, 5, 5, ui.BLACK)
      elseif it.state == "loading" then
        local t = item_pct(it) .. "%"
        local fb = ui.font(26, true)
        S.text(w - M - fb:width(t), cy - fb:height() // 2, t, fb)
        S.rrect(tx, y + 96, tw, 10, 5, ui.LIGHT)
        if (it.got or 0) > 0 then S.rrect(tx, y + 96, math.max(10, tw * item_pct(it) // 100), 10, 5, ui.BLACK) end
      elseif it.state == "waiting" then
        ui.draw_icon("close", cx - 30, cy - 30, 60, 60, 36, ui.GRAY)
      end
      S.fill(tx, y + h - 1, w - tx - M, 1, ui.LIGHT)
    end })
  local tap = rows.on_tap
  function rows:on_tap(x, y) self.tap_x = x; return tap(self, x, y) end
  function rows.on_item(p, it)
    if it.state == "waiting" and (p.tap_x or 0) > W - M - 90 then q_stop(it) return end
    if it.state == "done" and it.a.changes and it.a.changes ~= "" then
      ui.dialog{ title = trf("What's new in %s", it.a.version), text = it.a.changes, buttons = { { label = tr("Close") },
        { label = tr("Open"), on_tap = function() ui.launch(it.a.id) end } } }
    elseif it.state == "failed" then
      ui.dialog{ title = trf("Could not install %s", it.a.name), text = tostring(it.err), buttons = { { label = tr("OK") } } }
    end
  end
  local bw = (W - 2 * M - 24) // 2
  local left = scr:add(ui.Button{ x = M, y = H - 128, w = bw, h = 104, label = "" })
  local right = scr:add(ui.Button{ x = W - M - bw, y = H - 128, w = bw, h = 104, label = "", style = "filled" })
  function left:on_tap()
    if q_active() then q_stop() return end
    local again = {}
    for _, it in ipairs(Q.items) do if it.state == "failed" or it.state == "stopped" then again[#again + 1] = it.a end end
    install(again)
    rows:set_items(Q.items)
    scr:update("state")
  end
  function right:on_tap() header.back() end
  local last_running
  function scr:update(what)
    local c = q_counts()
    local at = math.min(c.total, c.total - c.left + 1)
    if q_active() then
      header.title = c.total == 1 and trf("Installing %s", Q.items[1].a.name) or trf("Installing %s of %s", at, c.total)
      header.subtitle = trf("%s of %s", ui.size_text(c.bytes), ui.size_text(c.size))
    else
      header.title = c.failed > 0 and trn("%s app was not installed", "%s apps were not installed", c.failed) or
                     c.stopped > 0 and tr("Stopped") or tr("All done")
      header.subtitle = trn("%s app installed", "%s apps installed", c.done)
    end
    left.hidden = not q_active() and c.failed + c.stopped == 0
    left.label = q_active() and (c.left > 1 and tr("Stop all") or tr("Stop")) or tr("Try again")
    right.label = q_active() and tr("Hide") or tr("Done")
    -- keep the app that is loading in sight
    if Q.running and Q.running ~= last_running then
      last_running = Q.running
      for i, it in ipairs(Q.items) do if it == Q.running then rows.page = (i - 1) // rows:per_page() + 1 end end
    end
    if ui.is_covered(scr) then return end
    if what == "tick" then header:redraw("text"); total:redraw("text"); rows:redraw("text")
    else scr:redraw("text") end
  end
  installs_view = scr
  scr:update("tick")
  ui.push_screen(scr)
end

--- Start installing and show how it goes.
local function install_and_show(apps)
  if install(apps) then installs_screen() end
end

-- Back in the top bar while apps are being installed: go on in the background
-- and say it once when everything is there.
ui.on_exit = function()
  if not q_active() then return end
  in_background = true
  if gx.system.background() then return false end
  in_background = false
  ui.dialog{ title = tr("Apps are being installed"), text = tr("Too many apps run in the background for the App Store to go on there. Closing it now stops the installation."),
    buttons = { { label = tr("Stay here"), }, { label = tr("Stop and close"), on_tap = function() q_stop(); gx.exit() end } } }
  return false
end

local function remove(p)
  ui.dialog{ title = trf("Remove %s?", p.name),
    text = tr("The app is removed from this Kobo. You can keep its data (downloads, settings, chats) in case you install it again, or delete it too."),
    buttons = {
      { label = tr("Cancel") },
      { label = tr("Delete all"), on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, true)
          if ok then ui.toast(trf("%s and its data were removed", p.name), 2500) else ui.toast(tostring(err), 3000) end
          page_view = nil; ui.pop_screen(); show_tab(tab)
        end },
      { label = tr("Remove app"), on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, false)
          if ok then ui.toast(trf("%s was removed", p.name), 2500) else ui.toast(tostring(err), 3000) end
          page_view = nil; ui.pop_screen(); show_tab(tab)
        end },
    } }
end

-- ---------------------------------------------------------------- app page

--- What changed in every version (the app's CHANGELOG.md in the catalogue).
local function history(a)
  local t = ui.toast(tr("Loading…"), 20000)
  fetch(a.repo.url .. a.changelog, { max = 262144 }, function(st)
    ui.close_overlay(t)
    if st.state ~= "done" or not st.body then ui.toast(trf("Could not load it: %s", st.error or "?"), 3000) return end
    local items, cur = {}, nil
    for line in st.body:gmatch("[^\r\n]+") do
      local v = line:match("^##%s+(.+)$")
      if v then cur = { title = (v:gsub("[%[%]]", "")), text = {} }; items[#items + 1] = cur
      elseif cur and line:match("^[%-%*]%s") then cur.text[#cur.text + 1] = "•  " .. line:sub(3)
      elseif cur and line:match("^%s+%S") and #cur.text > 0 then cur.text[#cur.text] = cur.text[#cur.text] .. " " .. line:gsub("^%s+", "")
      elseif cur and not line:match("^#") then cur.text[#cur.text + 1] = line end
    end
    local f, ft = ui.font(26), ui.font(30, true)
    local p = installed()[a.id]
    local blocks = {}
    for i, e in ipairs(items) do
      local v = e.title:match("^(%S+)")
      blocks[#blocks + 1] = { text = e.title .. (p and p.version == v and ("  ·  " .. tr("installed")) or ""), font = ft, before = i > 1 and 30 or 0, after = 8, keep = true }
      for _, x in ipairs(e.text) do blocks[#blocks + 1] = { text = x, font = f, after = 6 } end
    end
    if #blocks == 0 then blocks[1] = { text = tr("Nothing is written here yet."), font = f } end
    local flow = require("flow")
    flow.screen{ title = a.name, subtitle = tr("What changed"), blocks = blocks }
  end)
end

local app_page
function app_page(a, p)
  -- a: catalogue entry (or nil for apps that are not in it), p: installed package (or nil)
  local name = (a and a.name) or (p and p.name) or "?"
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = name, back = function() page_view = nil; ui.pop_screen(); show_tab(tab, "keep") end })
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local ic = (a and icon_of(a, 160)) or (p and gx.image.icon(p.id, 160))
    if ic then S.image(ic, M, self.y + 30, ui.BLACK) end
    local x = M + 200
    S.text_ellipsis(x, self.y + 40, name, ui.font(40, true), W - x - M)
    local by = (a and a.author) or (p and p.author) or ""
    if by ~= "" then S.text_ellipsis(x, self.y + 100, trf("by %s", by), ui.font(26), W - x - M, ui.DARK) end
    local facts = {}
    if a then facts[#facts + 1] = tr(a.category) end
    local v = (p and p.version) or (a and a.version)
    if p and a and newer(a.version, p.version) then v = p.version .. " → " .. a.version end
    if v then facts[#facts + 1] = trf("Version %s", v) end
    local size = (a and a.size) or (p and p.size)
    if size and size > 0 then facts[#facts + 1] = ui.size_text(size) end
    if a then
      S.text_ellipsis(x, self.y + 186, trf("From %s", (a.repo.official and "GlyphexOS" or (trf("“%s” (not from GlyphexOS)", a.repo.name)))),
                      ui.font(22), W - x - M - (a.changelog and 320 or 0), ui.DARK)
    end
    S.text_ellipsis(x, self.y + 146, table.concat(facts, "  ·  "), ui.font(24), W - x - M, ui.DARK)
    local desc = (a and a.description) or (p and p.description) or ""
    local fy = self.y + 260
    S.text_wrap(M, fy, desc, ui.font(28), W - 2 * M, 14, 6, ui.BLACK)
    local perms = (a and a.permissions) or (p and p.permissions) or ""
    if perms ~= "" then
      local lines = ui.font(28):lines(desc, W - 2 * M, 14)
      local py = fy + lines * (ui.font(28):height() + 6) + 30
      S.text(M, py, tr("Uses"), ui.font(24, true), ui.DARK)
      S.text_wrap(M, py + 36, perms, ui.font(24), W - 2 * M, 2, 4, ui.DARK)
    end
    if a and a.changes and a.changes ~= "" then
      local lines = ui.font(28):lines(desc, W - 2 * M, 14)
      local py = fy + lines * (ui.font(28):height() + 6) + 30
      if perms ~= "" then py = py + 36 + 2 * (ui.font(24):height() + 4) + 24 end
      S.text(M, py, trf("What's new in %s", a.version), ui.font(24, true), ui.DARK)
      S.text_wrap(M, py + 36, a.changes, ui.font(24), W - 2 * M, 8, 4, ui.BLACK)
    end
    if p and p.system then
      S.text_wrap(M, self.y + self.h - 300, tr("Part of GlyphexOS: it is updated with the system and cannot be removed."),
                  ui.font(24), W - 2 * M, 2, 4, ui.DARK)
    end
  end
  scr:add(Body{ x = 0, y = 112, w = W, h = H - 112 - 170 })
  local by = H - 150
  local bw = (W - 2 * M - 24) // 2
  local inst = installed()
  p = p or (a and inst[a.id])
  local state = a and app_state(a, inst) or "open"
  local main = scr:add(ui.Button{ x = W - M - bw, y = by, w = bw, h = 110, style = "filled", label = "" })
  local function label()
    state = a and app_state(a) or "open"
    local it = a and q_find(a.id)
    main.label = state == "get" and (trf("Get  ·  %s", ui.size_text(a.size))) or state == "update" and tr("Update") or
                 state == "installing" and (it.state == "waiting" and tr("Waiting…") or trf("Installing… %s%%", item_pct(it))) or tr("Open")
    main.style = state == "installing" and "outline" or "filled"
  end
  label()
  main.on_tap = function()
    if state == "open" and (p or installed()[a.id]) then ui.launch(p and p.id or a.id)
    elseif state == "installing" then page_view = nil; ui.pop_screen(); installs_screen()
    elseif install({ a }) then label(); main:redraw("text") end
  end
  if p and not p.system then
    local rm = scr:add(ui.Button{ x = M, y = by, w = bw, h = 110, label = tr("Remove") })
    rm.on_tap = function() remove(p) end
  end
  if a and a.changelog then
    local all = scr:add(ui.Button{ x = W - M - 300, y = 112 + 186, w = 300, h = 56, style = "outline", radius = 28, font = ui.font(22, true), label = tr("All versions") })
    all.on_tap = function() history(a) end
  end
  page_view = { id = a and a.id or p.id, update = function(what)
    local before = state
    label()
    if state == before then
      if state == "installing" then main:redraw("text") end
    elseif what == "state" and before == "installing" then     -- installed: the page with its new state
      page_view = nil
      ui.pop_screen()
      app_page(a, installed()[a.id])
    else main:redraw("text") end
  end }
  ui.push_screen(scr)
end

show_app = function(a) app_page(a, installed()[a.id]) end

-- ---------------------------------------------------------------- lists

local function draw_row(it, x, y, w, h)
  S.fill(x, y, w, h, ui.WHITE)
  local ic = it.app and icon_of(it.app, 88) or (it.pkg and gx.image.icon(it.pkg.id, 88)) or
             nil
  if it.mark ~= nil then                        -- choosing several
    local cx, cy = x + M + 20, y + h // 2
    S.circle(cx, cy, 22, ui.BLACK, 3)
    if it.mark then
      S.circle(cx, cy, 22, ui.BLACK)
      S.line(cx - 10, cy, cx - 3, cy + 8, 5, ui.WHITE); S.line(cx - 3, cy + 8, cx + 11, cy - 8, 5, ui.WHITE)
    end
    x, w = x + 64, w - 64
  end
  if ic then S.image(ic, x + M, y + (h - 88) // 2, ui.BLACK)
  else S.rrect_outline(x + M, y + (h - 88) // 2, 88, 88, 18, 2, ui.LIGHT) end
  local tx = x + M + 88 + 28
  local right = it.right or ""
  local fr = ui.font(24, true)
  local rw = right ~= "" and (fr:width(right) + 44) or 0
  S.text_ellipsis(tx, y + 24, it.title, ui.font(30, true), w - tx - M - rw - 16)
  S.text_ellipsis(tx, y + 70, it.sub or "", ui.font(22), w - tx - M - rw - 16, ui.DARK)
  if right ~= "" then
    local bx, bh = x + w - M - rw, 56
    if it.filled then S.rrect(bx, y + (h - bh) // 2, rw, bh, 28, ui.BLACK)
    else S.rrect_outline(bx, y + (h - bh) // 2, rw, bh, 28, 2, ui.BLACK) end
    S.text(bx + 22, y + (h - fr:height()) // 2, right, fr, it.filled and ui.WHITE or ui.BLACK)
  end
  S.fill(tx, y + h - 1, w - tx - M, 1, ui.LIGHT)
end

-- search: every word of the query in the name, the description, the author or
-- the category; names first
local query = ""
local chosen                        -- choosing several: id -> true, or nil
local function score(a)
  if query == "" then return 1 end
  local name = (a.name or ""):lower()
  local all = (name .. " " .. (a.description or "") .. " " .. (a.author or "") .. " " .. a.category .. " " .. a.id):lower()
  local n = 0
  for w in query:lower():gmatch("%S+") do
    if not all:find(w, 1, true) then return nil end
    if name:find(w, 1, true) == 1 then n = n + 4 elseif name:find(w, 1, true) then n = n + 3 else n = n + 1 end
  end
  return n
end

local function apps_items()
  local inst = installed()
  local items = {}
  for _, a in ipairs(catalog) do
    local n = score(a)
    if n and (category == "All" or a.category == category) then
      local st = app_state(a, inst)
      items[#items + 1] = { app = a, title = a.name, sub = tr(a.category) .. "  ·  " .. (a.description or ""),
        right = st == "get" and tr("Get") or st == "update" and tr("Update") or st == "installing" and progress_text(a) or tr("Open"),
        filled = st == "update", state = st, n = n }
      if chosen then items[#items].mark = chosen[a.id] == true end
    end
  end
  if query ~= "" then table.sort(items, function(x, y) if x.n ~= y.n then return x.n > y.n end return x.title:lower() < y.title:lower() end) end
  return items
end

local function installed_items()
  local items = {}
  local inst = installed()
  for _, p in ipairs(gx.packages.list()) do
    if (p.type == "app" or p.type == "files") and p.id ~= gx.package.id and p.id ~= "org.glyphex.setup" then
      local a = by_id[p.id]
      local st = a and app_state(a, inst) or "open"
      local upd = st == "update"
      items[#items + 1] = { pkg = p, app = a, title = p.name,
        sub = (p.system and tr("Built in") or (trf("Version %s", p.version))) .. (upd and (trf("  ·  %s available", a.version)) or ""),
        right = st == "installing" and progress_text(a) or upd and tr("Update") or tr("Open"), filled = upd, state = st }
    end
  end
  table.sort(items, function(x, y) return x.title:lower() < y.title:lower() end)
  return items
end

-- Updates tab: the apps (GlyphexOS itself is updated in Settings > Updates)
local function update_items()
  local items = {}
  local inst = installed()
  for _, a in ipairs(catalog) do
    local p = inst[a.id]
    local st = p and app_state(a, inst)
    if st == "update" or (st == "installing" and newer(a.version, p.version)) then
      local needs = too_new(a)
      items[#items + 1] = { app = a, pkg = p, title = a.name,
        sub = p.version .. " → " .. a.version .. "  ·  " .. (needs and tr("needs a newer GlyphexOS") or
              ((a.changes and a.changes ~= "") and a.changes or ui.size_text(a.size))),
        right = st == "installing" and progress_text(a) or tr("Update"), filled = st ~= "installing", state = st }
    end
  end
  return items
end

-- ---------------------------------------------------------------- sources screen

sources_screen = function()
  local scr
  local function items()
    local t = {}
    for i, r in ipairs(repos) do
      local status = not r.enabled and tr("Off") or r.error and (trf("Not reachable: %s", r.error)) or
                     r.apps and (trn("%s app", "%s apps", r.apps)) or tr("Not loaded yet")
      t[#t + 1] = { title = (r.official and tr("GlyphexOS (official)") or r.name), sub = status .. "  ·  " .. r.url,
        right = r.enabled and tr("On") or tr("Off"), repo = r, index = i,
        fn = function()
          local menu = {
            { label = r.enabled and tr("Turn off") or tr("Turn on"), fn = function()
                r.enabled = not r.enabled; save_repos(); merge(); scr:set_items(items()); scr:redraw("text") end },
            { label = tr("Refresh"), fn = function() r.apps_list = nil; load_catalog(false); ui.toast(tr("Refreshing…"), 1200) end },
          }
          if r.info and (r.info.description or r.info.maintainer or r.info.homepage) then
            table.insert(menu, 1, { label = tr("About this source"), fn = function()
              ui.dialog{ title = r.info.name or r.name, text = (r.info.description or "") ..
                (r.info.maintainer and (trf("\n\nMaintained by %s", r.info.maintainer)) or "") ..
                (r.info.homepage and ("\n" .. r.info.homepage) or ""), buttons = { { label = tr("Close") } } } end })
          end
          if not r.official then
            menu[#menu + 1] = { label = tr("Remove"), danger = true, fn = function()
              table.remove(repos, i); save_repos(); merge(); scr:set_items(items()); scr:redraw("text")
              ui.toast(trf("“%s” removed. Apps you installed from it stay.", r.name), 3000)
            end }
          end
          ui.menu{ title = r.official and tr("GlyphexOS (official)") or r.name, items = menu }
        end }
    end
    return t
  end
  local function add()
    if not gx.net.online() then ui.toast(tr("Connect to Wi-Fi first"), 2500) return end
    ui.ask_text{ title = tr("Add a source"), placeholder = "https://… or owner/repository", done_label = tr("Add"), max_len = 300,
      hint = tr("The address of an app repository (the folder with its index.ini), or a GitHub repository as owner/name."),
      on_done = function(text)
        local url = norm_url(text)
        if not url:find("^https://") and not url:find("^file://") then ui.toast(tr("Sources must use https://"), 3000) return end
        for _, r in ipairs(repos) do if r.url == url then ui.toast(tr("This source is already in the list"), 2500) return end end
        ui.toast(trf("Reading %sindex.ini…", url), 2000)
        fetch(url .. "index.ini", { max = 2097152 }, function(st)
          if st.state ~= "done" or not st.body then
            ui.dialog{ title = tr("Not an app repository"), text = trf("Could not read %sindex.ini: %s", url, (st.error or "?")),
                       buttons = { { label = tr("OK") } } }
            return
          end
          local r = { url = url, enabled = true }
          set_repo_index(r, st.body)
          if r.apps == 0 then
            ui.dialog{ title = tr("No apps found"), text = trf("%sindex.ini has no apps in the GlyphexOS format (docs/sdk/app-repositories.md).", url), buttons = { { label = tr("OK") } } }
            return
          end
          r.name = (r.info and r.info.name) or url:match("^%a+://([^/]+)") or url
          ui.dialog{ title = trf("Add “%s”?", r.name),
            text = trf("%s. %s\n\nApps from added sources are not checked by GlyphexOS. Add only sources you trust.", trn("%s app", "%s apps", r.apps), (r.info and r.info.description or "")),
            buttons = { { label = tr("Cancel") }, { label = tr("Add"), on_tap = function()
              repos[#repos + 1] = r
              gx.fs.write(DATA .. "/index-" .. key_of(url) .. ".ini", st.body)
              save_repos(); merge()
              scr:set_items(items()); scr:redraw("text")
              ui.toast(trf("“%s” added", r.name), 2500)
            end } } }
        end)
      end }
  end
  scr = ui.list_screen{ title = tr("Sources"), subtitle = tr("Where apps come from"), items = items(), item_h = 130,
    actions = { { label = tr("Add"), filled = true, fn = add } },
    on_back = function() ui.pop_screen(); show_tab(tab, "keep") end }
end

-- ---------------------------------------------------------------- the screen

-- names for the translators (the catalogue has them in English)
local _ = { tr("All"), tr("Reading"), tr("Internet"), tr("Writing"), tr("Drawing"), tr("Pictures"), tr("Games"), tr("Tools"), tr("Faith") }

local function choose_category()
  local count = {}
  for _, a in ipairs(catalog) do count[a.category] = (count[a.category] or 0) + 1 end
  local names = {}
  for c in pairs(count) do names[#names + 1] = c end
  table.sort(names, function(a, b) return tr(a):lower() < tr(b):lower() end)
  local opts = { { id = "All", label = tr("All"), sub = trn("%s app", "%s apps", #catalog) } }
  for _, c in ipairs(names) do opts[#opts + 1] = { id = c, label = tr(c), sub = trn("%s app", "%s apps", count[c]) } end
  ui.choose{ title = tr("Category"), options = opts, selected = category, on_choose = function(c) category = c; show_tab(1, "full") end }
end

-- Where each list was left: opening an app and going back shows the same page.
local page_of = {}
local function page_key() return tab .. "|" .. (tab == 1 and category .. "|" .. query or "") end

local Tabs = ui.class(ui.View)
local NAMES = { tr("Apps"), tr("Installed"), tr("Updates"), tr("Sources") }
function Tabs:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local tw = self.w // 4
  for i, n in ipairs(NAMES) do
    local f = ui.font(28, i == tab)
    local label = n
    if i == 3 then
      local c = #update_items()
      if c > 0 then label = n .. " (" .. c .. ")" end
    end
    S.text((i - 1) * tw + (tw - f:width(label)) // 2, self.y + 22, label, f, i == tab and ui.BLACK or ui.DARK)
    if i == tab then S.fill((i - 1) * tw + 30, self.y + self.h - 8, tw - 60, 6, ui.BLACK) end
  end
  S.fill(0, self.y + self.h - 2, self.w, 2, ui.LIGHT)
end
function Tabs:on_tap(x)
  local i = math.min(4, x // (self.w // 4) + 1)
  if i == 4 then sources_screen() elseif i ~= tab then show_tab(i, "text") end
end

local Empty = ui.class(ui.View)
function Empty:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local t = self.text or ""
  S.text_wrap(M, self.y + 80, t, ui.font(28), W - 2 * M, 8, 6, ui.DARK)
end

local function current_items()
  if tab == 1 then return apps_items() elseif tab == 2 then return installed_items() else return update_items() end
end

function refresh_list()
  if not list then return end
  local want = page_of[page_key()] or list.page       -- a list that is still loading has one page
  list:set_items(current_items())
  list.page = math.max(1, math.min(want, list:pages()))
  if list.empty then
    local msg
    if tab == 1 and #catalog == 0 then msg = loading and tr("Loading the apps…") or load_error or tr("No apps found.")
    elseif tab == 1 then msg = query ~= "" and trf("Nothing found for “%s”.", query) or trf("No apps in “%s”.", tr(category))
    elseif tab == 3 then msg = tr("Every app is up to date.") end
    list.empty.text = msg
    list.empty.hidden = not msg or #list.items > 0
  end
  if not root or ui.app.root ~= root then return end
  -- "Update all" appears when there is something to update (the catalogue came after the tab)
  if tab == 3 and not q_active() and (root.bar ~= nil) ~= (#list.items > 1) then show_tab(3, "text") return end
  root:draw()
  ui.request_refresh("text")
end

function show_tab(i, kind)
  tab = i
  local CAT_H = tab == 1 and 84 or 0
  root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  tabs = root:add(Tabs{ x = 0, y = 0, w = W, h = 84 })
  local top = 84
  if tab == 1 then
    local Tools = ui.class(ui.View)
    function Tools:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local f = ui.font(24, true)
      self.rects = {}
      local x = M
      local function chip(text, id, on, icon)
        local w = math.min(self.w // 2, f:width(text) + 44 + (icon and 36 or 0))
        if on then S.rrect(x, self.y + 14, w, 56, 28, ui.BLACK) else S.rrect_outline(x, self.y + 14, w, 56, 28, 2, ui.BLACK) end
        local tx = x + 22
        if icon then
          local ic = ui.icon(icon, 30)
          if ic then S.image(ic, tx - 4, self.y + 27, on and ui.WHITE or ui.BLACK) end
          tx = tx + 36
        end
        S.text_ellipsis(tx, self.y + 14 + (56 - f:height()) // 2, text, f, w - (tx - x) - 18, on and ui.WHITE or ui.BLACK)
        self.rects[#self.rects + 1] = { x = x, w = w, id = id }
        x = x + w + 14
      end
      chip(query == "" and tr("Search") or ("“" .. query .. "”  ✕"), "search", query ~= "", "search")
      chip(category == "All" and tr("Category") or tr(category), "cat", category ~= "All", "tag")
      ui.draw_icon("refresh", W - M - 64, self.y + 10, 64, 64, 40, loading and ui.GRAY or ui.BLACK)
      self.rects[#self.rects + 1] = { x = W - M - 64, w = 64, id = "refresh" }
      chip(chosen and tr("Cancel") or tr("Choose several"), "select", chosen ~= nil, "select")
    end
    function Tools:on_tap(x)
      for _, r in ipairs(self.rects or {}) do
        if x >= r.x and x < r.x + r.w then
          if r.id == "refresh" then load_catalog()
          elseif r.id == "cat" then choose_category()
          elseif r.id == "select" then chosen = not chosen and {} or nil; show_tab(1, "text")
          elseif query ~= "" then query = ""; show_tab(1, "text")
          else
            ui.ask_text{ title = tr("Search the App Store"), placeholder = tr("Name or what it does"), done_label = tr("Search"), allow_empty = true,
              on_done = function(t) query = (t or ""):gsub("^%s+", ""):gsub("%s+$", ""); category = "All"; show_tab(1, "text") end }
          end
          return
        end
      end
    end
    root:add(Tools{ x = 0, y = top, w = W, h = CAT_H })
  end
  top = top + CAT_H
  local key = page_key()
  local items = current_items()
  -- the bar at the bottom: the chosen apps, or "Update all"
  local bar
  local function chosen_apps()
    local t, bytes = {}, 0
    for _, a in ipairs(catalog) do if chosen and chosen[a.id] then t[#t + 1] = a; bytes = bytes + a.size end end
    return t, bytes
  end
  local function bar_label()
    if tab == 3 then return trn("Update %s app", "Update all %s apps", #items) end
    local t, bytes = chosen_apps()
    return #t == 0 and tr("Tap the apps you want") or trn("Install %s app", "Install %s apps", #t) .. "  ·  " .. ui.size_text(bytes)
  end
  local BAR = (q_active() or (tab == 3 and #items > 1) or (tab == 1 and chosen)) and 130 or 0
  strip = nil
  if q_active() then
    -- what is being installed right now; a tap shows all of it
    local Strip = ui.class(ui.View)
    function Strip:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.rrect(M, self.y + 12, self.w - 2 * M, 100, 22, ui.BLACK)
      local it, c = Q.running, q_counts()
      if not it then return end
      local f, fs = ui.font(26, true), ui.font(22)
      local pct = math.floor(100 * c.bytes / math.max(1, c.size) + 0.5) .. "%"
      S.text(self.w - M - 30 - f:width(pct), self.y + 26, pct, f, ui.WHITE)
      S.text_ellipsis(M + 30, self.y + 26, c.total > 1 and trf("Installing %s  ·  %s of %s", it.a.name, c.total - c.left + 1, c.total) or
                      trf("Installing %s", it.a.name), f, self.w - 2 * M - 90 - f:width(pct), ui.WHITE)
      local bw = self.w - 2 * M - 60
      S.rrect_outline(M + 30, self.y + 78, bw, 16, 8, 2, ui.WHITE)
      S.rrect(M + 30, self.y + 78, math.max(16, math.floor(bw * c.bytes / math.max(1, c.size))), 16, 8, ui.WHITE)
    end
    function Strip:on_tap() installs_screen() end
    strip = root:add(Strip{ x = 0, y = H - BAR, w = W, h = BAR })
  elseif BAR > 0 then
    root.bar = true
    bar = root:add(ui.Button{ x = M, y = H - 118, w = W - 2 * M, h = 100, style = "filled", label = bar_label() })
    function bar:on_tap()
      if tab == 3 then
        local t = {}
        for _, it in ipairs(items) do if not too_new(it.app) then t[#t + 1] = it.app end end
        if #t == 0 then ui.toast(tr("These updates need a newer GlyphexOS (Settings > Updates)."), 3500) return end
        install_and_show(t)
        return
      end
      local t = chosen_apps()
      if #t == 0 then return end
      chosen = nil
      install_and_show(t)
    end
  end
  list = root:add(ui.Pager{ x = 0, y = top, w = W, h = H - top - BAR, item_h = 140, items = items, page = page_of[key],
    draw_item = function(_, it, x, y, w, h)
      if it.system then return end
      draw_row(it, x, y, w, h)
    end,
    on_item = function(_, it)
      if chosen then
        if it.state ~= "get" and it.state ~= "update" then ui.toast(tr("Already installed"), 1200) return end
        chosen[it.app.id] = not chosen[it.app.id] or nil
        it.mark = chosen[it.app.id] == true
        list:redraw("fast")
        bar.label = bar_label()
        bar:redraw("text")
        return
      end
      if it.state == "installing" then installs_screen() return end
      -- the button at the right does what it says, the rest of the row opens the app's page
      if (list.tap_x or 0) > W - M - 190 then
        if it.state == "get" or it.state == "update" then install({ it.app }) return end
        if it.state == "open" then ui.launch(it.pkg and it.pkg.id or it.app.id) return end
      end
      app_page(it.app, it.pkg)
    end })
  list.page = math.max(1, math.min(list.page, list:pages()))
  local row_tap = list.on_tap
  function list:on_tap(x, y) self.tap_x = x; return row_tap(self, x, y) end
  local flip = list.flip
  function list:flip(d) local r = flip(self, d); page_of[key] = self.page; return r end
  list.empty = root:add(Empty{ x = 0, y = top, w = W, h = 400, hidden = true })
  refresh_list()
  -- replace the screen in place: "full" only for a new start, else a calm update
  ui.app.root = root
  root._themed = true
  ui.redraw_all(kind == nil and "full" or (kind == "keep" and "text") or kind)
end


load_repos()
load_origins()
show_tab(tab)
load_catalog(true)
-- "show <id>": the page of one app (from a notification, the calendar, ...)
local function open_arg(arg)
  local id = arg:match("^show%s+(%S+)")
  if not id then return false end
  local p = installed()[id]
  if by_id[id] or p then app_page(by_id[id], p) return true end
  want_app = id
  return true
end
open_arg(ARG)
if ARG:match("^whatsnew") then
  -- old (0.8.0) "updated" notifications pointed here
  if not ui.check_whats_new() then ui.whats_new{ to = gx.version, only = true } end
end

ui.run{
  on_async = on_async,
  on_setting = function(ev)
    if ev.key == "system.update" and ui.screen_depth() == 0 then show_tab(tab, "keep") end
  end,
  on_packages = function() if ui.screen_depth() == 0 and not q_active() then show_tab(tab, "keep") end end,
  on_wifi = function(ev)
    ui.wifi_event(ev.what)
    if gx.net.online() and #catalog == 0 and not loading then load_catalog(true) end
  end,
  on_resume = function(ev)
    local arg = (ev.result or ""):match("^launch:(.*)$")
    if arg and in_background then        -- opened again while it installs
      in_background = false
      if q_active() then
        if installs_view then installs_view:update("state") else installs_screen() end
        return
      end
    end
    if arg then while ui.screen_depth() > 0 do ui.pop_screen() end; installs_view, page_view = nil, nil end
    if arg and arg:match("^updates") then tab = 3 end
    if ui.screen_depth() == 0 then show_tab(tab, "full") end
    if arg then open_arg(arg) end
  end,
}
