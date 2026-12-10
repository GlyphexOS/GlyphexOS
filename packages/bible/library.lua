--[[
Bible: the library - your translations, and every public-domain Bible of
eBible.org to download (the list is bundled: catalog.tsv, and can be
refreshed). Study tools: Strong's dictionaries (Open Scriptures, CC BY-SA)
and cross references (openbible.info, CC BY).
]]

local ui = require("ui")
local store = require("store")
local C = require("core")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40

local L = {}
local DATA = store.DATA
local EBIBLE = "https://ebible.org/Scriptures/"

-- ---------------------------------------------------------------- the catalog

local function parse_catalog(text)
  local out = {}
  for line in text:gmatch("[^\n]+") do
    if not line:match("^#") then
      local f = store.split(line)
      if f[1] and f[1] ~= "" then
        out[#out + 1] = { id = f[1], language = f[2], title = f[3], ot = tonumber(f[4]) or 0, nt = tonumber(f[5]) or 0,
                          dc = tonumber(f[6]) or 0, format = f[7] or "vpl" }
      end
    end
  end
  return out
end

function L.catalog()
  local t = gx.fs.read("catalog.tsv") or gx.package.read("catalog.tsv") or ""
  return parse_catalog(t)
end

local function contents(e)
  local p = {}
  if e.ot > 0 then p[#p + 1] = e.ot == 39 and "Old Testament" or (e.ot .. " OT books") end
  if e.nt > 0 then p[#p + 1] = e.nt == 27 and "New Testament" or (e.nt .. " NT books") end
  if e.dc > 0 then p[#p + 1] = e.dc .. " deuterocanonical" end
  return table.concat(p, " + ")
end

-- ---------------------------------------------------------------- downloading

--[[ a download with a progress screen; then fn(path) ]]
local function fetch(url, path, title, after)
  local id = C.bc.download(url, path)
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = "Downloading", back = false })
  local st = { state = "running", done = 0, size = -1 }
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f, fb = ui.font(28), ui.font(32, true)
    S.text_wrap(M, self.y + 60, title, fb, W - 2 * M, 3, 6)
    local y = self.y + 200
    S.rrect_outline(M, y, W - 2 * M, 40, 20, 2, ui.BLACK)
    local frac = st.size and st.size > 0 and st.done / st.size or 0
    if frac > 0 then S.rrect(M + 3, y + 3, math.max(34, math.floor((W - 2 * M - 6) * frac)), 34, 17, ui.BLACK) end
    local t = ui.size_text(st.done) .. (st.size and st.size > 0 and (" of " .. ui.size_text(st.size)) or "")
    S.text(M, y + 60, st.state == "importing" and "Preparing it…" or t, f, ui.DARK)
    S.text_wrap(M, y + 140, "From " .. url:match("^https?://([^/]+)"), ui.font(22), W - 2 * M, 2, 4, ui.GRAY)
  end
  local body = scr:add(Body{ x = 0, y = 112, w = W, h = H - 112 })
  ui.push_screen(scr)
  local t
  t = ui.every(700, function()
    local state, done, size, err = C.bc.status(id)
    st.state, st.done, st.size = state, done or 0, size
    if state == "running" then body:redraw("fast") return end
    ui.cancel(t)
    if state == "failed" then
      ui.pop_screen()
      ui.dialog{ title = "Download failed", text = (err or "?") .. "\n\nIs Wi-Fi on?", buttons = { { label = "OK" } } }
      return
    end
    st.state = "importing"
    body:redraw("text")
    ui.after(50, function()
      local function finish(ok, e2)
        if e2 ~= "keep" then gx.fs.remove(path) end
        ui.pop_screen()
        if not ok then ui.dialog{ title = "Could not install it", text = tostring(e2), buttons = { { label = "OK" } } } end
      end
      -- after(path, finish) may finish later (an import on a worker thread): it returns "async"
      local ok, e2 = after(path, finish)
      if ok ~= "async" then finish(ok, e2) end
    end)
  end)
end

--[[ Import on the library's worker thread, then cb(count) or cb(nil, err).
     A whole Bible takes many seconds on the Kobo: done on the app's own
     thread, it made the app "not responding" and the system stopped it. ]]
local function import_async(kind, src, out, cb)
  local jid = C.bc.import_start(kind, src, out)
  local t
  t = ui.every(400, function()
    local state, n, _, err = C.bc.status(jid)
    if state == "running" then return end
    ui.cancel(t)
    if state == "done" then cb(n) else cb(nil, err) end
  end)
  return "async"
end

function L.install(e, done)
  local zip = DATA .. "/tmp/" .. e.id .. ".zip"
  local url = EBIBLE .. e.id .. (e.format == "usfm" and "_usfm.zip" or "_vpl.zip")
  fetch(url, zip, e.title .. " (" .. e.language .. ")", function(path, finish)
    local out = DATA .. "/bibles/" .. e.id .. ".txt"
    return import_async(e.format == "usfm" and "usfm" or "vpl", path, out, function(n, err)
      if not n then finish(false, err) return end
      C.forget(e.id)
    local b, i = store.find_installed(e.id)
    if not b then store.installed[#store.installed + 1] = { id = e.id } ; b = store.installed[#store.installed] end
    b.title, b.language, b.format = e.title, e.language, e.format
    local st = gx.fs.stat(out)
    b.size = st and st.size or 0
    store.save_installed()
    if store.cfg.translation == "" or not store.find_installed(store.cfg.translation) then store.cfg.translation = e.id; store.save_cfg() end
      ui.toast(e.title .. ": " .. n .. " verses", 2500)
      finish(true)
      if done then done() end
    end)
  end)
end

function L.remove(id)
  C.forget(id)
  gx.fs.remove(DATA .. "/bibles/" .. id .. ".txt")
  local _, i = store.find_installed(id)
  if i then table.remove(store.installed, i) end
  store.save_installed()
  if store.cfg.translation == id then store.cfg.translation = store.installed[1] and store.installed[1].id or ""; store.save_cfg() end
  if store.cfg.parallel == id then store.cfg.parallel = ""; store.cfg.parallel_on = false; store.save_cfg() end
end

-- ---------------------------------------------------------------- screens

function L.browse(done)
  local cat = L.catalog()
  local lang = "English"
  local scr
  local function items()
    local out = {}
    for _, e in ipairs(cat) do
      if lang == "*" or e.language == lang then
        local have = store.find_installed(e.id)
        out[#out + 1] = { title = e.title, sub = (lang == "*" and (e.language .. "  ·  ") or "") .. contents(e) ..
          (e.format == "usfm" and "  ·  Strong's numbers" or ""), right = have and "installed" or nil, e = e }
      end
    end
    return out
  end
  scr = ui.list_screen{ title = "Get a Bible", subtitle = "Public domain translations from eBible.org", items = items(), item_h = 120,
    actions = { { label = "Language", fn = function()
      local seen, opts = {}, { { id = "*", label = "All languages" } }
      for _, e in ipairs(cat) do if not seen[e.language] then seen[e.language] = true; opts[#opts + 1] = { id = e.language, label = e.language } end end
      table.sort(opts, function(a, b) if a.id == "*" then return true elseif b.id == "*" then return false end return a.label < b.label end)
      ui.choose{ title = "Language", options = opts, selected = lang, on_choose = function(id) lang = id; scr:set_items(items()); scr.pager.page = 1; scr:redraw("text") end }
    end }, { icon = "refresh", fn = function() L.refresh_catalog(function() cat = L.catalog(); scr:set_items(items()); scr:redraw("text") end) end } } }
  scr.pager.on_item = function(_, it)
    local e = it.e
    if store.find_installed(e.id) then ui.toast("Already installed") return end
    ui.dialog{ title = e.title, text = e.language .. "\n" .. contents(e) ..
      (e.format == "usfm" and "\n\nThis edition has Strong's numbers on its words: tap a word to see the Hebrew or Greek behind it." or "") ..
      "\n\nPublic domain, from eBible.org (" .. e.id .. "). About 2–6 MB.",
      buttons = { { label = "Cancel" }, { label = "Download", on_tap = function()
        L.install(e, function() scr:set_items(items()); scr:redraw("text"); if done then done() end end)
      end } } }
  end
end

function L.refresh_catalog(after)
  local path = DATA .. "/tmp/translations.csv"
  fetch(EBIBLE .. "translations.csv", path, "The list of translations", function(p)
    local t = gx.fs.read(p)
    if not t then return false, "empty" end
    -- CSV with quotes: id, language in English, title, books, copyright, downloadable
    local out = { "# from translations.csv" }
    local header
    for line in t:gmatch("[^\r\n]+") do
      local f, i = {}, 1
      while i <= #line do
        if line:sub(i, i) == '"' then
          local j, v = i + 1, {}
          while j <= #line do
            local c = line:sub(j, j)
            if c == '"' and line:sub(j + 1, j + 1) == '"' then v[#v + 1] = '"'; j = j + 2
            elseif c == '"' then break
            else v[#v + 1] = c; j = j + 1 end
          end
          f[#f + 1] = table.concat(v)
          i = j + 2
        else
          local j = line:find(",", i, true) or (#line + 1)
          f[#f + 1] = line:sub(i, j - 1)
          i = j + 1
        end
      end
      if not header then header = {} for k, n in ipairs(f) do header[n] = k end
      else
        local function g(n) return f[header[n] or 0] or "" end
        if g("Copyright"):lower():match("^public domain") and g("downloadable") == "True" then
          out[#out + 1] = table.concat({ g("translationId"), g("languageNameInEnglish"), (g("shortTitle") ~= "" and g("shortTitle") or g("title")),
            g("OTbooks"), g("NTbooks"), g("DCbooks"), g("translationId") == "eng-kjv2006" and "usfm" or "vpl" }, "\t")
        end
      end
    end
    if #out < 5 then return false, "the list could not be read" end
    gx.fs.write("catalog.tsv", table.concat(out, "\n") .. "\n")
    ui.toast((#out - 1) .. " public-domain translations")
    if after then after() end
    return true
  end)
end

function L.study_tools()
  local scr
  local function items()
    local has_x = gx.fs.stat(DATA .. "/study/xrefs.bin")
    local has_s = gx.fs.stat(DATA .. "/study/strongs.tsv")
    return {
      { title = "Cross references", sub = has_x and "Installed  ·  openbible.info, CC BY (from the Treasury of Scripture Knowledge)" or
          "About 340,000 links between verses, ranked by votes. 2 MB.", check = has_x ~= nil, fn = function()
        if has_x then ui.toast("Installed") return end
        fetch("https://a.openbible.info/data/cross-references.zip", DATA .. "/tmp/xrefs.zip", "Cross references (openbible.info)", function(p, finish)
          return import_async("xrefs", p, "", function(n, err)
            if not n then finish(false, err) return end
            finish(true)
            ui.toast(n .. " cross references")
            scr:set_items(items()); scr:redraw("text")
          end)
        end)
      end },
      { title = "Strong's dictionaries", sub = has_s and "Installed  ·  Open Scriptures, CC BY-SA (Strong, 1890/1894)" or
          "Every Hebrew and Greek word of the Bible explained. 3 MB.", check = has_s ~= nil, fn = function()
        if has_s then ui.toast("Installed") return end
        local base = "https://raw.githubusercontent.com/openscriptures/strongs/master/"
        local g, h = DATA .. "/tmp/greek.js", DATA .. "/tmp/hebrew.js"
        fetch(base .. "greek/strongs-greek-dictionary.js", g, "Strong's Greek dictionary", function()
          ui.after(100, function()
            fetch(base .. "hebrew/strongs-hebrew-dictionary.js", h, "Strong's Hebrew dictionary", function(_, finish)
              return import_async("strongs", g .. "|" .. h, "", function(n, err)
                gx.fs.remove(g)
                if not n then finish(false, err) return end
                finish(true)
                ui.toast(n .. " entries")
                scr:set_items(items()); scr:redraw("text")
              end)
            end)
          end)
          return true, "keep"
        end)
      end },
      { title = "King James Version with Strong's numbers", sub = store.find_installed("eng-kjv2006") and "Installed" or
          "Tap any word to see its Hebrew or Greek; find every use of a word.", check = store.find_installed("eng-kjv2006") ~= nil,
        fn = function()
          if store.find_installed("eng-kjv2006") then ui.toast("Installed") return end
          for _, e in ipairs(L.catalog()) do if e.id == "eng-kjv2006" then L.install(e, function() scr:set_items(items()); scr:redraw("text") end) return end end
          L.install({ id = "eng-kjv2006", title = "King James Version", language = "English", format = "usfm", ot = 39, nt = 27, dc = 0 })
        end },
    }
  end
  scr = ui.list_screen{ title = "Study tools", items = items(), item_h = 140 }
end

function L.screen(done)
  local scr
  local function items()
    local out = {}
    for _, b in ipairs(store.installed) do
      out[#out + 1] = { title = b.title, sub = b.language .. "  ·  " .. C.short(b.id) .. "  ·  " .. ui.size_text(b.size or 0) ..
        (b.id == store.cfg.translation and "  ·  reading" or ""), check = b.id == store.cfg.translation,
        fn = function() store.cfg.translation = b.id; store.save_cfg(); scr:set_items(items()); scr:redraw("text"); if done then done() end end,
        long = function(_, r)
          ui.menu{ anchor = r, items = { { label = "Remove " .. b.title, danger = true, fn = function()
            ui.confirm{ title = "Remove " .. b.title .. "?", text = "Your highlights and notes stay.", ok = "Remove", on_ok = function()
              L.remove(b.id); scr:set_items(items()); scr:redraw("text") end }
          end } } }
        end }
    end
    out[#out + 1] = { title = "Get a Bible…", sub = "Over 100 public-domain translations, many languages", icon = "download",
      fn = function() L.browse(function() scr:set_items(items()); scr:redraw("text") end) end }
    out[#out + 1] = { title = "Study tools…", sub = "Strong's dictionaries, cross references", icon = "book", fn = L.study_tools }
    return out
  end
  scr = ui.list_screen{ title = "Library", subtitle = "Tap to read it; hold to remove", items = items(), item_h = 120 }
end

return L
