--[[
App Store - apps for GlyphexOS, and GlyphexOS updates (built in).

  Apps        everything in the catalogue (GlyphexOS/apps on GitHub: index.ini,
              apps/<id>.gxa, icons/<id>.png), by category
  Installed   the apps on this Kobo: open, update, remove
  Updates     GlyphexOS itself (gx.update: check, download, install) and the
              apps that have a newer version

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
"installed" the Installed tab, "whatsnew" shows what is new in GlyphexOS.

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
local installing = {}            -- app id -> { job = id, done, total }
local root, header, tabs, list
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

local function app_state(a, inst)
  inst = inst or installed()
  local p = inst[a.id]
  if installing[a.id] then return "installing" end
  if not p then return "get" end
  -- updates only from the source the app came from (or the official one)
  local from = origins[a.id] or OFFICIAL
  if newer(a.version, p.version) and not p.system and a.repo.url == from then return "update" end
  return "open"
end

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
    load_error = #catalog == 0 and "Connect to Wi-Fi to see the apps (Settings > Wi-Fi & FTP)." or nil
    if not quiet and #catalog > 0 then ui.toast("Offline: showing the apps from last time", 2500) end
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
          r.error = st.error or "not reachable"
        end
        if pending == 0 then
          loading = false
          merge()
          if #catalog == 0 then load_error = "Could not load the apps: " .. (repos[1].error or "?")
          elseif not quiet then
            for _, x in ipairs(repos) do if x.enabled and x.error then ui.toast(x.name .. ": " .. x.error, 3000) break end end
          end
          refresh_list()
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

local function finish_install(a, ok, err)
  installing[a.id] = nil
  if ok then
    gx.packages.rescan()
    for key in pairs(icon_cache) do if key:find(a.id, 1, true) == 1 then icon_cache[key] = nil end end
    ui.toast(a.name .. " is installed", 2500)
  else
    ui.dialog{ title = "Could not install " .. a.name, text = tostring(err), buttons = { { label = "OK" } } }
  end
  if root and ui.screen_depth() == 0 then show_tab(tab, "keep") end
end

local install
local function confirm_source(a, go)
  if a.repo.official or a.repo.trusted_once then return go() end
  ui.dialog{ title = "Install from “" .. a.repo.name .. "”?",
    text = a.name .. " comes from a source you added (" .. a.repo.url .. "), not from GlyphexOS. Apps run with the " ..
           "same rights as the built-in ones: only install apps from people you trust.",
    buttons = { { label = "Cancel" }, { label = "Install", on_tap = function() a.repo.trusted_once = true; go() end } } }
end

install = function(a, on_done)
  if not a.repo.official and not a.repo.trusted_once then
    return confirm_source(a, function() install(a, on_done) end)
  end
  if installing[a.id] then return end
  if not gx.net.online() then ui.toast("Connect to Wi-Fi first", 2500) return end
  if a.api > API or (a.min_system and a.min_system ~= "" and gx.update.compare(gx.version, a.min_system) < 0) then
    ui.dialog{ title = a.name, text = "This version of " .. a.name .. " needs GlyphexOS " ..
               ((a.min_system and a.min_system ~= "") and a.min_system or ("with API level " .. a.api)) ..
               " or newer. Update GlyphexOS first (Updates tab).", buttons = { { label = "OK" } } }
    return
  end
  -- apps it needs (requires = id, id): installed first
  local inst = installed()
  for id in (a.requires or ""):gmatch("[^,%s]+") do
    local dep = by_id[id]
    if not inst[id] and dep and not installing[id] then
      ui.toast(a.name .. " needs " .. dep.name .. ": installing it too", 2500)
      install(dep)
    end
  end
  local was = inst[a.id]
  local dest = APPS .. "/" .. a.id .. ".gxa"
  local job = fetch(a.repo.url .. a.file, { to = dest, sha256 = a.sha256 }, function(st)
    if st.state == "done" then
      save_origin(a.id, a.repo.url)
      -- an update: say what is new (the notification stays in the list)
      if was and not was.system and gx.notify and gx.notify.send then
        gx.notify.send{ title = a.name .. " was updated to " .. a.version,
                        body = (a.changes and a.changes ~= "") and a.changes or ("From version " .. was.version .. "."),
                        action = "app:" .. a.id }
      end
    end
    finish_install(a, st.state == "done", st.error)
    if on_done then on_done(st.state == "done") end
  end)
  if not job then return end
  installing[a.id] = { job = job, done = 0, total = a.size }
  local t
  t = ui.every(800, function()
    local inf = installing[a.id]
    if not inf then ui.cancel(t) return end
    local st = gx.net.status(inf.job)
    if st then inf.done = st.done; inf.total = st.total > 0 and st.total or a.size end
    if list then list:redraw("fast") end
  end)
  if list then list:redraw("text") end
end

local function progress_text(a)
  local inf = installing[a.id]
  if not inf then return "" end
  if inf.total and inf.total > 0 then return math.floor(100 * inf.done / inf.total) .. "%" end
  return "…"
end

local function remove(p)
  ui.dialog{ title = "Remove " .. p.name .. "?",
    text = "The app is removed from this Kobo. You can keep its data (downloads, settings, chats) in case you " ..
           "install it again, or delete it too.",
    buttons = {
      { label = "Cancel" },
      { label = "Delete all", on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, true)
          if ok then ui.toast(p.name .. " and its data were removed", 2500) else ui.toast(tostring(err), 3000) end
          ui.pop_screen(); show_tab(tab)
        end },
      { label = "Remove app", on_tap = function()
          local ok, err = gx.packages.uninstall(p.id, false)
          if ok then ui.toast(p.name .. " was removed", 2500) else ui.toast(tostring(err), 3000) end
          ui.pop_screen(); show_tab(tab)
        end },
    } }
end

-- ---------------------------------------------------------------- app page

local function app_page(a, p)
  -- a: catalogue entry (or nil for apps that are not in it), p: installed package (or nil)
  local name = (a and a.name) or (p and p.name) or "?"
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = name, back = function() ui.pop_screen(); show_tab(tab, "keep") end })
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local ic = (a and icon_of(a, 160)) or (p and gx.image.icon(p.id, 160))
    if ic then S.image(ic, M, self.y + 30, ui.BLACK) end
    local x = M + 200
    S.text_ellipsis(x, self.y + 40, name, ui.font(40, true), W - x - M)
    local by = (a and a.author) or (p and p.author) or ""
    if by ~= "" then S.text_ellipsis(x, self.y + 100, "by " .. by, ui.font(26), W - x - M, ui.DARK) end
    local facts = {}
    if a then facts[#facts + 1] = a.category end
    local v = (p and p.version) or (a and a.version)
    if p and a and newer(a.version, p.version) then v = p.version .. " → " .. a.version end
    if v then facts[#facts + 1] = "Version " .. v end
    local size = (a and a.size) or (p and p.size)
    if size and size > 0 then facts[#facts + 1] = ui.size_text(size) end
    if a then
      S.text_ellipsis(x, self.y + 186, "From " .. (a.repo.official and "GlyphexOS" or ("“" .. a.repo.name .. "” (not from GlyphexOS)")),
                      ui.font(22), W - x - M, ui.DARK)
    end
    S.text_ellipsis(x, self.y + 146, table.concat(facts, "  ·  "), ui.font(24), W - x - M, ui.DARK)
    local desc = (a and a.description) or (p and p.description) or ""
    local fy = self.y + 260
    S.text_wrap(M, fy, desc, ui.font(28), W - 2 * M, 14, 6, ui.BLACK)
    local perms = (a and a.permissions) or (p and p.permissions) or ""
    if perms ~= "" then
      local lines = ui.font(28):lines(desc, W - 2 * M, 14)
      local py = fy + lines * (ui.font(28):height() + 6) + 30
      S.text(M, py, "Uses", ui.font(24, true), ui.DARK)
      S.text_wrap(M, py + 36, perms, ui.font(24), W - 2 * M, 2, 4, ui.DARK)
    end
    if a and a.changes and a.changes ~= "" then
      local lines = ui.font(28):lines(desc, W - 2 * M, 14)
      local py = fy + lines * (ui.font(28):height() + 6) + 30
      if perms ~= "" then py = py + 36 + 2 * (ui.font(24):height() + 4) + 24 end
      S.text(M, py, "What's new in " .. a.version, ui.font(24, true), ui.DARK)
      S.text_wrap(M, py + 36, a.changes, ui.font(24), W - 2 * M, 8, 4, ui.BLACK)
    end
    if p and p.system then
      S.text_wrap(M, self.y + self.h - 300, "Part of GlyphexOS: it is updated with the system and cannot be removed.",
                  ui.font(24), W - 2 * M, 2, 4, ui.DARK)
    end
  end
  scr:add(Body{ x = 0, y = 112, w = W, h = H - 112 - 170 })
  local by = H - 150
  local bw = (W - 2 * M - 24) // 2
  local inst = installed()
  p = p or (a and inst[a.id])
  local state = a and app_state(a, inst) or "open"
  local main = scr:add(ui.Button{ x = W - M - bw, y = by, w = bw, h = 110, style = "filled",
    label = state == "get" and ("Get  ·  " .. ui.size_text(a.size)) or state == "update" and "Update" or
            state == "installing" and "Installing…" or "Open" })
  main.on_tap = function()
    if state == "open" and p then ui.launch(p.id)
    elseif state == "get" or state == "update" then
      install(a, function(ok) if ok then ui.pop_screen(); app_page(a, installed()[a.id]) end end)
      if installing[a.id] then main.label = "Installing…"; main:redraw("text") end
    end
  end
  if p and not p.system then
    local rm = scr:add(ui.Button{ x = M, y = by, w = bw, h = 110, label = "Remove" })
    rm.on_tap = function() remove(p) end
  end
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- lists

local function draw_row(it, x, y, w, h)
  S.fill(x, y, w, h, ui.WHITE)
  local ic = it.app and icon_of(it.app, 88) or (it.pkg and gx.image.icon(it.pkg.id, 88))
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

local function apps_items()
  local inst = installed()
  local items = {}
  for _, a in ipairs(catalog) do
    if category == "All" or a.category == category then
      local st = app_state(a, inst)
      items[#items + 1] = { app = a, title = a.name, sub = a.category .. "  ·  " .. (a.description or ""),
        right = st == "get" and "Get" or st == "update" and "Update" or st == "installing" and progress_text(a) or "Open",
        filled = st == "update", state = st }
    end
  end
  return items
end

local function installed_items()
  local items = {}
  for _, p in ipairs(gx.packages.list()) do
    if (p.type == "app" or p.type == "files") and p.id ~= gx.package.id and p.id ~= "org.glyphex.setup" then
      local a = by_id[p.id]
      local upd = a and app_state(a) == "update"
      items[#items + 1] = { pkg = p, app = a, title = p.name,
        sub = (p.system and "Built in" or ("Version " .. p.version)) .. (upd and ("  ·  " .. a.version .. " available") or ""),
        right = upd and "Update" or "Open", filled = upd }
    end
  end
  table.sort(items, function(x, y) return x.title:lower() < y.title:lower() end)
  return items
end

-- Updates tab: GlyphexOS first, then the apps, then what is new and the settings
local function update_items()
  local items = { { system = true } }
  local inst = installed()
  for _, a in ipairs(catalog) do
    local p = inst[a.id]
    if p and app_state(a, inst) == "update" then
      local needs = a.api > API or (a.min_system and a.min_system ~= "" and gx.update.compare(gx.version, a.min_system) < 0)
      items[#items + 1] = { app = a, pkg = p, title = a.name,
        sub = p.version .. " → " .. a.version .. "  ·  " .. (needs and "needs a newer GlyphexOS" or
              ((a.changes and a.changes ~= "") and a.changes or ui.size_text(a.size))),
        right = installing[a.id] and progress_text(a) or "Update", filled = true }
    end
  end
  items[#items + 1] = { title = "What's new in GlyphexOS " .. gx.version, sub = "The changes of the version you have",
                        right = "Show", whatsnew = true }
  local u = gx.update.status()
  items[#items + 1] = { title = "Automatic updates", sub = (u.summary or "") ~= "" and u.summary or "Settings > Updates",
                        right = "Settings", settings = true }
  return items
end

local function system_card(x, y, w, h)
  S.fill(x, y, w, h, ui.WHITE)
  local u = gx.update.status()
  S.rrect_outline(x + M - 10, y + 14, w - 2 * M + 20, h - 28, 20, 3, ui.BLACK)
  local f, fs = ui.font(32, true), ui.font(24)
  S.text(x + M + 16, y + 36, "GlyphexOS " .. u.current, f)
  local line, sub
  local s = u.state
  if s == "checking" then line = "Looking for a new version…"
  elseif s == "available" then
    line = "GlyphexOS " .. u.latest .. (u.importance == "critical" and " - important update" or
           u.importance == "recommended" and " (recommended)" or "") .. " is available"
    if u.importance == "critical" then line = "Important: GlyphexOS " .. u.latest end
    sub = ((u.backup and "Back up your files first. ") or "") .. ((u.notice ~= "" and u.notice) or u.notes)
  elseif s == "downloading" then
    line = "Downloading " .. u.latest .. "…" .. (u.size > 0 and string.format("  %d%%", math.floor(100 * u.done / u.size)) or "")
  elseif s == "ready" then line = "GlyphexOS " .. u.latest .. " is ready to install"
    sub = (u.backup and "Back up your files first (USB or FTP). " or "") .. ((u.notice ~= "" and u.notice) or
          "Installing takes about a minute; the reader restarts. Books, apps and settings stay.")
  elseif s == "installing" then line = "Installing…"
  elseif s == "up_to_date" then line = "Up to date"; sub = u.last_check > 0 and ("Checked " .. ui.time_ago(u.last_check)) or nil
    if u.wifi_for_check then sub = (sub and (sub .. "  ·  ") or "") .. "Wi-Fi was on for the check" end
  elseif s == "failed" then line = "Could not check for updates"; sub = u.error
  else line = "Tap to check for a new version"; sub = u.last_check > 0 and ("Last checked " .. ui.time_ago(u.last_check)) or nil end
  S.text_ellipsis(x + M + 16, y + 84, line, ui.font(28), w - 2 * M - 300, ui.BLACK)
  if sub and sub ~= "" then S.text_wrap(x + M + 16, y + 124, sub, fs, w - 2 * M - 300, 2, 2, ui.DARK) end
  local label = (s == "available" or (s == "failed" and u.latest ~= "" and gx.update.compare(u.latest, u.current) > 0)) and "Download"
                or s == "ready" and "Install now" or (s == "checking" or s == "downloading" or s == "installing") and ""
                or "Check now"
  if label ~= "" then
    local bw = ui.font(26, true):width(label) + 56
    local bx = x + w - M - 16 - bw
    S.rrect(bx, y + (h - 72) // 2, bw, 72, 36, ui.BLACK)
    S.text(bx + 28, y + (h - ui.font(26, true):height()) // 2, label, ui.font(26, true), ui.WHITE)
  end
  return label
end

local function system_action()
  local u = gx.update.status()
  local s = u.state
  if s == "available" or (s == "failed" and u.latest ~= "" and gx.update.compare(u.latest, u.current) > 0) then
    if not gx.net.online() then ui.toast("Connect to Wi-Fi first", 2500) return end
    gx.update.download()
  elseif s == "ready" then
    ui.dialog{ title = "Install GlyphexOS " .. u.latest .. "?",
      text = (u.backup and ("This release asks you to back up first: connect the reader to a computer (USB) or use " ..
             "FTP and copy your home folder. " .. ((u.notice ~= "" and (u.notice .. " ")) or "")) or "") ..
             "Every app closes, the update is installed (about a minute) and the reader restarts. Your books, apps, " ..
             "notes and settings are kept. Do not switch the reader off while it updates.",
      buttons = { { label = "Later" }, { label = "Install", on_tap = function()
        local ok, err = gx.update.install()
        if not ok then ui.dialog{ title = "Not now", text = tostring(err), buttons = { { label = "OK" } } } end
      end } } }
    return
  elseif s ~= "checking" and s ~= "downloading" and s ~= "installing" then
    if not gx.net.online() then
      -- the system can switch Wi-Fi on for a check (Settings > Updates)
      local ok = gx.settings and gx.settings.action and gx.settings.action("update.check_now")
      ui.toast(ok and "Checking: Wi-Fi is switched on for it" or "Connect to Wi-Fi to check for updates", 2500)
      return
    end
    gx.update.check()
    load_catalog(true)
  end
  ui.after(300, function() show_tab(tab, "keep") end)
end

-- ---------------------------------------------------------------- sources screen

sources_screen = function()
  local scr
  local function items()
    local t = {}
    for i, r in ipairs(repos) do
      local status = not r.enabled and "Off" or r.error and ("Not reachable: " .. r.error) or
                     r.apps and (r.apps .. (r.apps == 1 and " app" or " apps")) or "Not loaded yet"
      t[#t + 1] = { title = (r.official and "GlyphexOS (official)" or r.name), sub = status .. "  ·  " .. r.url,
        right = r.enabled and "On" or "Off", repo = r, index = i,
        fn = function()
          local menu = {
            { label = r.enabled and "Turn off" or "Turn on", fn = function()
                r.enabled = not r.enabled; save_repos(); merge(); scr:set_items(items()); scr:redraw("text") end },
            { label = "Refresh", fn = function() r.apps_list = nil; load_catalog(false); ui.toast("Refreshing…", 1200) end },
          }
          if r.info and (r.info.description or r.info.maintainer or r.info.homepage) then
            table.insert(menu, 1, { label = "About this source", fn = function()
              ui.dialog{ title = r.info.name or r.name, text = (r.info.description or "") ..
                (r.info.maintainer and ("\n\nMaintained by " .. r.info.maintainer) or "") ..
                (r.info.homepage and ("\n" .. r.info.homepage) or ""), buttons = { { label = "Close" } } } end })
          end
          if not r.official then
            menu[#menu + 1] = { label = "Remove", danger = true, fn = function()
              table.remove(repos, i); save_repos(); merge(); scr:set_items(items()); scr:redraw("text")
              ui.toast("“" .. r.name .. "” removed. Apps you installed from it stay.", 3000)
            end }
          end
          ui.menu{ title = r.official and "GlyphexOS (official)" or r.name, items = menu }
        end }
    end
    return t
  end
  local function add()
    if not gx.net.online() then ui.toast("Connect to Wi-Fi first", 2500) return end
    ui.ask_text{ title = "Add a source", placeholder = "https://… or owner/repository", done_label = "Add", max_len = 300,
      hint = "The address of an app repository (the folder with its index.ini), or a GitHub repository as owner/name.",
      on_done = function(text)
        local url = norm_url(text)
        if not url:find("^https://") and not url:find("^file://") then ui.toast("Sources must use https://", 3000) return end
        for _, r in ipairs(repos) do if r.url == url then ui.toast("This source is already in the list", 2500) return end end
        ui.toast("Reading " .. url .. "index.ini…", 2000)
        fetch(url .. "index.ini", { max = 2097152 }, function(st)
          if st.state ~= "done" or not st.body then
            ui.dialog{ title = "Not an app repository", text = "Could not read " .. url .. "index.ini: " .. (st.error or "?"),
                       buttons = { { label = "OK" } } }
            return
          end
          local r = { url = url, enabled = true }
          set_repo_index(r, st.body)
          if r.apps == 0 then
            ui.dialog{ title = "No apps found", text = url .. "index.ini has no apps in the GlyphexOS format " ..
                       "(docs/sdk/app-repositories.md).", buttons = { { label = "OK" } } }
            return
          end
          r.name = (r.info and r.info.name) or url:match("^%a+://([^/]+)") or url
          ui.dialog{ title = "Add “" .. r.name .. "”?",
            text = r.apps .. (r.apps == 1 and " app" or " apps") .. ". " .. (r.info and r.info.description or "") ..
                   "\n\nApps from added sources are not checked by GlyphexOS. Add only sources you trust.",
            buttons = { { label = "Cancel" }, { label = "Add", on_tap = function()
              repos[#repos + 1] = r
              gx.fs.write(DATA .. "/index-" .. key_of(url) .. ".ini", st.body)
              save_repos(); merge()
              scr:set_items(items()); scr:redraw("text")
              ui.toast("“" .. r.name .. "” added", 2500)
            end } } }
        end)
      end }
  end
  scr = ui.list_screen{ title = "Sources", subtitle = "Where apps come from", items = items(), item_h = 130,
    actions = { { label = "Add", filled = true, fn = add } },
    on_back = function() ui.pop_screen(); show_tab(tab, "keep") end }
end

-- ---------------------------------------------------------------- the screen

local CATS = { "All", "Reading", "Internet", "Writing", "Drawing", "Pictures", "Tools" }

local Tabs = ui.class(ui.View)
local NAMES = { "Apps", "Installed", "Updates" }
function Tabs:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local tw = self.w // 3
  for i, n in ipairs(NAMES) do
    local f = ui.font(28, i == tab)
    local label = n
    if i == 3 then
      local c = #update_items() - 1
      local u = gx.update.status()
      if u.state == "available" or u.state == "ready" then c = c + 1 end
      if c > 0 then label = n .. " (" .. c .. ")" end
    end
    S.text((i - 1) * tw + (tw - f:width(label)) // 2, self.y + 22, label, f, i == tab and ui.BLACK or ui.DARK)
    if i == tab then S.fill((i - 1) * tw + 30, self.y + self.h - 8, tw - 60, 6, ui.BLACK) end
  end
  S.fill(0, self.y + self.h - 2, self.w, 2, ui.LIGHT)
end
function Tabs:on_tap(x)
  local i = math.min(3, x // (self.w // 3) + 1)
  if i ~= tab then show_tab(i) end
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
  list:set_items(current_items())
  if list.empty then
    local msg
    if tab == 1 and #catalog == 0 then msg = loading and "Loading the apps…" or load_error or "No apps found."
    elseif tab == 1 then msg = "No apps in “" .. category .. "”." end
    list.empty.text = msg
    list.empty.hidden = not msg or #list.items > 0
  end
  header.subtitle = loading and "Loading…" or (#catalog > 0 and (#catalog .. " apps") or nil)
  if root and ui.app.root == root then root:draw(); ui.request_refresh("text") end
end

function show_tab(i, kind)
  tab = i
  local CAT_H = tab == 1 and 84 or 0
  root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  header = root:add(ui.Header{ title = "App Store", back = false,
    actions = { { label = "Sources", fn = function() sources_screen() end },
                { icon = "refresh", fn = function() load_catalog(); if tab == 3 then system_action() end end } } })
  tabs = root:add(Tabs{ x = 0, y = 112, w = W, h = 76 })
  local top = 112 + 76
  if tab == 1 then
    local Cats = ui.class(ui.View)
    function Cats:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      local f = ui.font(24, true)
      local x = M
      self.rects = {}
      for _, c in ipairs(CATS) do
        local cw = f:width(c) + 40
        if x + cw > W - M then break end
        if c == category then S.rrect(x, self.y + 16, cw, 52, 26, ui.BLACK)
        else S.rrect_outline(x, self.y + 16, cw, 52, 26, 2, ui.BLACK) end
        S.text(x + 20, self.y + 16 + (52 - f:height()) // 2, c, f, c == category and ui.WHITE or ui.BLACK)
        self.rects[#self.rects + 1] = { x = x, w = cw, c = c }
        x = x + cw + 12
      end
    end
    function Cats:on_tap(x)
      for _, r in ipairs(self.rects or {}) do
        if x >= r.x and x < r.x + r.w then category = r.c; show_tab(1, "text") return end
      end
    end
    root:add(Cats{ x = 0, y = top, w = W, h = CAT_H })
  end
  top = top + CAT_H
  list = root:add(ui.Pager{ x = 0, y = top, w = W, h = H - top, item_h = 140, items = current_items(),
    draw_item = function(_, it, x, y, w, h)
      if it.system then return system_card(x, y, w, h) end
      draw_row(it, x, y, w, h)
    end,
    on_item = function(_, it)
      if it.system then system_action() return end
      if it.whatsnew then ui.whats_new{ to = gx.version, only = true } return end
      if it.settings then
        ui.dialog{ title = "Automatic updates", text = (it.sub or "") .. "\n\nHow often GlyphexOS checks, whether it may " ..
          "switch Wi-Fi on for it, after waking up, automatic app updates and notices: Settings > Updates in the home " ..
          "screen.", buttons = { { label = "OK" } } }
        return
      end
      if it.state == "installing" then return end
      if tab == 3 and it.app then install(it.app) return end
      if (it.right == "Update") and it.app and tab ~= 1 then install(it.app) return end
      app_page(it.app, it.pkg)
    end })
  list.empty = root:add(Empty{ x = 0, y = top, w = W, h = 400, hidden = true })
  refresh_list()
  -- replace the screen in place: "full" only for a new start, else a calm update
  ui.app.root = root
  root._themed = true
  ui.redraw_all(kind == nil and "full" or (kind == "keep" and "text") or kind)
end

-- the Updates tab follows a download or install while it is open
ui.every(1500, function()
  local s = gx.update.status().state
  if tab == 3 and (s == "checking" or s == "downloading") and ui.screen_depth() == 0 and list then list:redraw("text") end
end)

load_repos()
load_origins()
show_tab(tab)
load_catalog(true)
if ARG:match("^whatsnew") then
  -- from the "updated" notification: the notes since the version before (if not shown yet), else this version's
  if not ui.check_whats_new() then ui.whats_new{ to = gx.version, only = true } end
end
if tab == 3 and gx.update.status().state == "idle" and gx.net.online() then gx.update.check() end

ui.run{
  on_async = on_async,
  on_setting = function(ev)
    if ev.key == "system.update" and ui.screen_depth() == 0 then show_tab(tab, "keep") end
  end,
  on_packages = function() if ui.screen_depth() == 0 then show_tab(tab, "keep") end end,
  on_wifi = function(ev)
    ui.wifi_event(ev.what)
    if gx.net.online() and #catalog == 0 and not loading then load_catalog(true) end
  end,
  on_resume = function(ev)
    if (ev.result or ""):match("^launch:updates") then tab = 3 end
    show_tab(tab, "full")
  end,
}
