--[[
Browser: what is kept on the card - preferences, bookmarks, history -
in the package's data folder (gx.package.data_dir). Private browsing
writes no history.
]]

local web = require("web")

local St = {}

St.ENGINES = {
  { id = "duckduckgo", name = "DuckDuckGo", url = "https://html.duckduckgo.com/html/?q=" },
  { id = "ddg_lite", name = "DuckDuckGo Lite", url = "https://lite.duckduckgo.com/lite/?q=" },
  { id = "mojeek", name = "Mojeek", url = "https://www.mojeek.com/search?q=" },
  { id = "startpage", name = "Startpage", url = "https://www.startpage.com/sp/search?query=" },
  { id = "brave", name = "Brave Search", url = "https://search.brave.com/search?q=" },
  { id = "wikipedia", name = "Wikipedia", url = "https://en.m.wikipedia.org/w/index.php?search=" },
  { id = "google", name = "Google (basic)", url = "https://www.google.com/search?gbv=1&q=" },
  { id = "bing", name = "Bing", url = "https://www.bing.com/search?q=" },
}

St.AGENTS = {
  { id = "mobile", name = "Phone (Chrome on Android)",
    ua = "Mozilla/5.0 (Linux; Android 14; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Mobile Safari/537.36",
    detail = "Phone-sized pages; best layout on this screen" },
  { id = "desktop", name = "Computer (Chrome on Windows)",
    ua = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Safari/537.36",
    detail = "Full desktop pages (small text)" },
  { id = "basic", name = "Honest (GlyphexOS)",
    ua = "Mozilla/5.0 (Linux; GlyphexOS; Kobo Clara HD) GlyphexBrowser/1.0",
    detail = "Says what it is; some sites send simpler pages" },
}

St.ZOOMS = { 1.8, 2.1, 2.5, 2.9, 3.3, 3.8 }

local DEFAULTS = {
  engine = "duckduckgo", agent = "mobile", zoom = 3, images = true, adblock = true, hide_fixed = true,
  font = 0, private = false, dnt = true, third_party = true, cookies = true, https = true, light = false, javascript = true,
  reader_auto = false,
}

St.prefs = {}

local function read_kv(name)
  local t = {}
  local s = gx.fs.read(name)
  if not s then return t end
  for k, v in s:gmatch("([%w_]+)=([^\n]*)") do
    if v == "true" then v = true elseif v == "false" then v = false elseif tonumber(v) then v = tonumber(v) end
    t[k] = v
  end
  return t
end

function St.load()
  gx.fs.mkdir(gx.package.data_dir)
  local p = read_kv("prefs.txt")
  for k, v in pairs(DEFAULTS) do if p[k] == nil then p[k] = v end end
  St.prefs = p
  St.bookmarks = {}
  local b = gx.fs.read("bookmarks.txt")
  if b then
    for line in b:gmatch("[^\n]+") do
      local title, url = line:match("^(.-)\t(.+)$")
      if url then St.bookmarks[#St.bookmarks + 1] = { title = title, url = url } end
    end
  else
    St.bookmarks = {
      { title = "Project Gutenberg (free books)", url = "https://www.gutenberg.org/" },
      { title = "Standard Ebooks", url = "https://standardebooks.org/ebooks" },
      { title = "Wikipedia", url = "https://en.m.wikipedia.org/" },
      { title = "NPR text-only news", url = "https://text.npr.org/" },
      { title = "CNN lite", url = "https://lite.cnn.com/" },
      { title = "Hacker News", url = "https://news.ycombinator.com/" },
    }
    St.save_bookmarks()
  end
  St.history = {}
  local h = gx.fs.read("history.txt")
  if h then
    for line in h:gmatch("[^\n]+") do
      local t, title, url = line:match("^(%d+)\t(.-)\t(.+)$")
      if url then St.history[#St.history + 1] = { time = tonumber(t), title = title, url = url } end
    end
  end
end

function St.save_prefs()
  local t = {}
  for k, v in pairs(St.prefs) do t[#t + 1] = k .. "=" .. tostring(v) end
  table.sort(t)
  gx.fs.write("prefs.txt", table.concat(t, "\n") .. "\n")
end

function St.save_bookmarks()
  local t = {}
  for _, b in ipairs(St.bookmarks) do t[#t + 1] = (b.title:gsub("[\t\n]", " ")) .. "\t" .. b.url end
  gx.fs.write("bookmarks.txt", table.concat(t, "\n") .. "\n")
end

function St.save_history()
  if St.prefs.private then return end
  local t = {}
  for i = 1, math.min(#St.history, 400) do
    local h = St.history[i]
    t[#t + 1] = (h.time or 0) .. "\t" .. (h.title or ""):gsub("[\t\n]", " ") .. "\t" .. h.url
  end
  gx.fs.write("history.txt", table.concat(t, "\n") .. "\n")
end

function St.add_history(url, title)
  if St.prefs.private or not url or url:match("^about:") or url:match("^data:") then return end
  for i, h in ipairs(St.history) do
    if h.url == url then table.remove(St.history, i); break end
  end
  table.insert(St.history, 1, { time = gx.time.now(), title = title ~= "" and title or url, url = url })
  while #St.history > 400 do table.remove(St.history) end
  St.save_history()
end

function St.clear_history()
  St.history = {}
  gx.fs.write("history.txt", "")
end

function St.bookmark_index(url)
  for i, b in ipairs(St.bookmarks) do if b.url == url then return i end end
end

function St.toggle_bookmark(url, title)
  local i = St.bookmark_index(url)
  if i then table.remove(St.bookmarks, i) else table.insert(St.bookmarks, 1, { title = title ~= "" and title or url, url = url }) end
  St.save_bookmarks()
  return not i
end

function St.engine()
  for _, e in ipairs(St.ENGINES) do if e.id == St.prefs.engine then return e end end
  return St.ENGINES[1]
end

function St.agent()
  for _, a in ipairs(St.AGENTS) do if a.id == St.prefs.agent then return a end end
  return St.AGENTS[1]
end

function St.zoom()
  return St.ZOOMS[math.max(1, math.min(#St.ZOOMS, St.prefs.zoom or 3))]
end

--- Push the privacy preferences into the engine.
function St.apply()
  web.prefs{ user_agent = St.agent().ua, do_not_track = St.prefs.dnt, block_third_party_cookies = St.prefs.third_party,
                https_upgrade = St.prefs.https, private_mode = St.prefs.private, cookies = St.prefs.cookies,
                javascript = St.prefs.javascript ~= false }
end

local function urlencode(s)
  return (s:gsub("[^%w%-%._~ ]", function(c) return string.format("%%%02X", c:byte()) end):gsub(" ", "+"))
end
St.urlencode = urlencode

--- What the user typed -> an address. Returns url, is_search.
function St.to_url(text)
  local t = text:gsub("^%s+", ""):gsub("%s+$", "")
  if t == "" then return nil end
  if t:match("^%a[%w+.-]*://") or t:match("^about:") or t:match("^data:") then return t, false end
  local host = t:match("^([^/%s]+)")
  local looks_host = not t:find("%s") and host and (host:match("^[%w-]+%.[%w.-]+$") or host:match("^localhost") or
                     host:match("^%d+%.%d+%.%d+%.%d+"))
  if looks_host and not host:match("%.$") then
    return (St.prefs.https and "https://" or "http://") .. t, false, St.prefs.https
  end
  return St.engine().url .. urlencode(t), true
end

return St
