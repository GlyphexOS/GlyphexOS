--[[
Dictionary - look words up like on a phone, with the dictionaries the system
already uses while reading (gx.dict: StarDict files in /usr/share/dict and
~/Dictionaries; the image includes WordNet).

  home         search box, word of the day, recent searches, favourites,
               words you looked up in your books, flashcards, A-Z, random word
  search       live suggestions while you type, "did you mean" for typos
  definition   laid out by part of speech, senses, examples and synonyms;
               tap ANY word of a definition to look it up; one tab per
               dictionary that knows the word; star it to keep it
  flashcards   review favourites (and words from your books) with spaced
               repetition: a card comes back after 1, 3, 7, 16, 35 days
  A-Z          browse a dictionary in alphabetical order
  dictionaries which ones to search, in which order; how to add more

Started with "word:<word>" (Lectern's "More" button) it opens that word.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 40
local SHARED_LOOKUPS = "/home/reader/.local/share/glyphex/lookups.tsv"

-- ---------------------------------------------------------------- storage

local function read_lines(name)
  local t = gx.fs.read(name)
  local out = {}
  if t then for line in t:gmatch("[^\n]+") do out[#out + 1] = line end end
  return out
end

local function split(line)
  local f = {}
  for v in (line .. "\t"):gmatch("([^\t]*)\t") do f[#f + 1] = v end
  return f
end

local cfg = { size = "m", wotd = true, history = true, book_cards = true, order = "", off = "" }
for _, line in ipairs(read_lines("settings.txt")) do
  local k, v = line:match("^(%w+)=(.*)$")
  if k then
    if v == "true" then v = true elseif v == "false" then v = false end
    cfg[k] = v
  end
end
local function save_cfg()
  local t = {}
  for k, v in pairs(cfg) do t[#t + 1] = k .. "=" .. tostring(v) end
  table.sort(t)
  gx.fs.write("settings.txt", table.concat(t, "\n") .. "\n")
end

-- history: newest first, unique words
local history = {}
for _, line in ipairs(read_lines("history.tsv")) do
  local f = split(line)
  if f[2] and f[2] ~= "" then history[#history + 1] = { time = tonumber(f[1]) or 0, word = f[2] } end
end
local function save_history()
  local t = {}
  for i = 1, math.min(#history, 300) do t[#t + 1] = history[i].time .. "\t" .. history[i].word end
  gx.fs.write("history.tsv", table.concat(t, "\n") .. "\n")
end
local function add_history(word)
  if not cfg.history then return end
  for i = #history, 1, -1 do if history[i].word:lower() == word:lower() then table.remove(history, i) end end
  table.insert(history, 1, { time = gx.time.now(), word = word })
  save_history()
end

-- favourites (also flashcards): word -> { time, box, due }
local favs, fav_list = {}, {}
local function rebuild_favs()
  fav_list = {}
  for w, f in pairs(favs) do fav_list[#fav_list + 1] = { word = w, time = f.time } end
  table.sort(fav_list, function(a, b) return a.time > b.time end)
end
for _, line in ipairs(read_lines("favourites.tsv")) do
  local f = split(line)
  if f[2] and f[2] ~= "" then favs[f[2]] = { time = tonumber(f[1]) or 0 } end
end
rebuild_favs()
local function save_favs()
  local t = {}
  for _, it in ipairs(fav_list) do t[#t + 1] = it.time .. "\t" .. it.word end
  gx.fs.write("favourites.tsv", table.concat(t, "\n") .. "\n")
end
local function is_fav(w) return favs[w] ~= nil end
local function toggle_fav(w)
  if favs[w] then favs[w] = nil else favs[w] = { time = gx.time.now() } end
  rebuild_favs()
  save_favs()
  return favs[w] ~= nil
end

-- words looked up while reading (written by Lectern)
local function book_words()
  local seen, out = {}, {}
  local lines = read_lines(SHARED_LOOKUPS)
  for i = #lines, 1, -1 do
    local f = split(lines[i])
    local w = f[2]
    if w and w ~= "" and not seen[w:lower()] then
      seen[w:lower()] = true
      out[#out + 1] = { word = w, time = tonumber(f[1]) or 0, book = f[3] or "" }
    end
  end
  return out
end

-- flashcards: word -> { box = 0..5, due = day number }
local cards = {}
for _, line in ipairs(read_lines("cards.tsv")) do
  local f = split(line)
  if f[1] and f[1] ~= "" then cards[f[1]] = { box = tonumber(f[2]) or 0, due = tonumber(f[3]) or 0 } end
end
local function save_cards()
  local t = {}
  for w, c in pairs(cards) do t[#t + 1] = w .. "\t" .. c.box .. "\t" .. c.due end
  table.sort(t)
  gx.fs.write("cards.tsv", table.concat(t, "\n") .. "\n")
end

local function today()
  local now = gx.time.now()
  local lt = gx.time.localtime()
  if not lt then return now // 86400 end
  -- days since 1970-01-01 of the local date
  local y, m, d = lt.year, lt.month, lt.day
  y = m <= 2 and y - 1 or y
  local era = (y >= 0 and y or y - 399) // 400
  local yoe = y - era * 400
  local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + d - 1
  local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
  return era * 146097 + doe - 719468
end

local INTERVALS = { [0] = 0, 1, 3, 7, 16, 35 }

local function deck()
  local words, seen = {}, {}
  for _, f in ipairs(fav_list) do words[#words + 1] = f.word; seen[f.word:lower()] = true end
  if cfg.book_cards then
    for _, b in ipairs(book_words()) do
      if not seen[b.word:lower()] then words[#words + 1] = b.word; seen[b.word:lower()] = true end
    end
  end
  local due, t = {}, today()
  for _, w in ipairs(words) do
    local c = cards[w]
    if not c or c.due <= t then due[#due + 1] = w end
  end
  return words, due
end

-- ---------------------------------------------------------------- dictionaries

local function dict_list()
  local all = gx.dict.list() or {}
  local pos = {}
  local i = 0
  for id in (cfg.order or ""):gmatch("[^,]+") do i = i + 1; pos[id] = i end
  table.sort(all, function(a, b)
    local pa, pb = pos[a.id] or 1000, pos[b.id] or 1000
    if pa ~= pb then return pa < pb end
    return a.name < b.name
  end)
  local off = {}
  for id in (cfg.off or ""):gmatch("[^,]+") do off[id] = true end
  for _, d in ipairs(all) do d.enabled = not off[d.id] end
  return all
end

local function enabled_dicts()
  local out = {}
  for _, d in ipairs(dict_list()) do if d.enabled then out[#out + 1] = d end end
  return out
end

local function lookup(word)
  local res = {}
  for _, d in ipairs(enabled_dicts()) do
    for _, r in ipairs(gx.dict.lookup(word, d.id) or {}) do res[#res + 1] = r end
  end
  return res
end

local function suggestions(prefix, max)
  local out, seen = {}, {}
  for _, d in ipairs(enabled_dicts()) do
    for _, w in ipairs(gx.dict.prefix(prefix, max, d.id) or {}) do
      if not seen[w:lower()] then seen[w:lower()] = true; out[#out + 1] = w end
      if #out >= max then return out end
    end
  end
  return out
end

-- edit distance (for "did you mean")
local function distance(a, b)
  -- optimal string alignment: insertions, deletions, substitutions and swaps of two letters
  a, b = a:lower(), b:lower()
  if math.abs(#a - #b) > 3 then return 99 end
  local d = {}
  for i = 0, #a do d[i] = { [0] = i } end
  for j = 0, #b do d[0][j] = j end
  for i = 1, #a do
    for j = 1, #b do
      local cost = a:byte(i) == b:byte(j) and 0 or 1
      local v = math.min(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost)
      if i > 1 and j > 1 and a:byte(i) == b:byte(j - 1) and a:byte(i - 1) == b:byte(j) then
        v = math.min(v, d[i - 2][j - 2] + 1)
      end
      d[i][j] = v
    end
  end
  return d[#a][#b]
end

local function did_you_mean(word, max)
  word = word:lower()
  local cands, seen = {}, {}
  -- words sharing the first one or two letters, then sorted by distance
  local starts = { word:sub(1, 2), word:sub(1, 1) }
  for _, p in ipairs(starts) do
    if #p > 0 then
      for _, d in ipairs(enabled_dicts()) do
        local from = p
        for _ = 1, 6 do
          local list = gx.dict.browse(from, 100, d.id) or {}
          if #list == 0 then break end
          for _, w in ipairs(list) do
            if w:lower():sub(1, #p) ~= p then list = {} break end
            if not seen[w:lower()] and not w:find("[%s%d]") then
              seen[w:lower()] = true
              local dd = distance(word, w)
              if dd <= math.max(1, math.min(3, #word // 3)) then cands[#cands + 1] = { w = w, d = dd } end
            end
          end
          if #list < 100 then break end
          from = list[#list] .. "\1"
        end
      end
    end
    if #cands >= max then break end
  end
  local function lendiff(w) return math.abs(#w - #word) end
  table.sort(cands, function(a, b)
    if a.d ~= b.d then return a.d < b.d end
    if lendiff(a.w) ~= lendiff(b.w) then return lendiff(a.w) < lendiff(b.w) end
    return a.w < b.w
  end)
  local out = {}
  for i = 1, math.min(max, #cands) do out[i] = cands[i].w end
  return out
end

local function first_sense(text)
  for line in text:gmatch("[^\n]+") do
    local s = line:match("^%d+%.%s+(.+)$")
    if s then return s end
  end
  return (text:gsub("\n", " ")):sub(1, 200)
end

local function word_of_the_day()
  local ds = enabled_dicts()
  if #ds == 0 then return nil end
  local t = today()
  for k = 0, 40 do
    local w = gx.dict.word(t * 41 + k, ds[1].id)
    -- a plain word (no phrases, numbers, abbreviations), long enough to be interesting
    if w and #w >= 5 and #w <= 16 and w:match("^%l+$") then
      local r = gx.dict.lookup(w, ds[1].id)
      local fs = r and r[1] and first_sense(r[1].text) or ""
      -- skip taxonomy (genus, family, order...) and very short entries
      if #fs > 25 and not fs:find("^genus") and not fs:find("^family") and not fs:find("^a genus")
         and not fs:find("^order ") and not fs:find("^type genus") and not fs:find("^any of") then
        return w, r[1]
      end
    end
  end
end

local function random_word()
  local ds = enabled_dicts()
  if #ds == 0 then return nil end
  for _ = 1, 30 do
    local w = gx.dict.word(math.random(0, 0x7fffffff), ds[math.random(1, #ds)].id)
    if w and #w >= 3 and w:match("^%a[%a%-]*%a$") then return w end
  end
end

-- ---------------------------------------------------------------- definition layout

local SIZES = { s = 26, m = 30, l = 36 }
local POS = { noun = true, verb = true, adjective = true, adverb = true, pronoun = true, preposition = true,
              conjunction = true, interjection = true, determiner = true, article = true, abbreviation = true,
              ["adjective satellite"] = true, phrase = true, idiom = true, prefix = true, suffix = true }

--[[ Lays a definition out into pages of drawable runs:
     run = { x, y, text, font, gray, word = (tap target) } ]]
local function layout(text, w, page_h)
  local base = SIZES[cfg.size] or 30
  local fbody, fbold = ui.font(base), ui.font(base, true)
  local fsmall, fsmallb = ui.font(base - 4), ui.font(base - 4, true)
  local fhead = ui.font(base + 2, true)
  local pages, runs = {}, {}
  local y = 0
  local function new_page()
    pages[#pages + 1] = runs
    runs, y = {}, 0
  end
  local function need(h) if y + h > page_h and #runs > 0 then new_page() end end
  -- flow words from x0 (first line may start at x1), wrapping to x0
  local function flow(str, font, gray, x0, x1, links, label)
    local lh = font:height() + 8
    local x = x1 or x0
    need(lh)
    if label then
      runs[#runs + 1] = { x = x, y = y, text = label.text, font = label.font, gray = gray }
      x = x + label.font:width(label.text) + 10
    end
    local sp = font:width(" ")
    for token in str:gmatch("%S+") do
      local tw = font:width(token)
      if x + tw > w and x > x0 then
        y = y + lh
        need(lh)
        x = x0
      end
      local core = token:gsub("^[%p“”‘’]+", ""):gsub("[%p“”‘’]+$", "")
      runs[#runs + 1] = { x = x, y = y, text = token, font = font, gray = gray,
                          word = (#core > 1 and core:match("%a")) and core or nil, link = links }
      x = x + tw + sp
    end
    y = y + lh
  end
  local first = true
  for raw in (text .. "\n"):gmatch("([^\n]*)\n") do
    local line = raw:gsub("%s+$", "")
    local trimmed = line:gsub("^%s+", "")
    if trimmed == "" then
      y = y + 12
    elseif POS[trimmed:lower()] then
      if not first then y = y + 16 end
      need(fhead:height() + 60)
      runs[#runs + 1] = { x = 0, y = y, text = trimmed, font = fhead, rule = true }
      y = y + fhead:height() + 14
    else
      local num, rest = trimmed:match("^(%d+)%.%s+(.*)$")
      local also = trimmed:match("^Also:%s*(.*)$") or trimmed:match("^Synonyms?:%s*(.*)$")
      local indent = line:match("^(%s*)")
      if num then
        local nw = fbold:width("88.") + 14
        flow(rest, fbody, nil, nw, 0, false, { text = num .. ".", font = fbold })
        y = y + 4
      elseif also then
        local nw = fbold:width("88.") + 14
        flow(also, fsmall, nil, nw + 30, nw, true, { text = "Also:", font = fsmallb })
        y = y + 6
      elseif trimmed:match("^[“\"]") or #indent >= 2 then
        local nw = fbold:width("88.") + 14
        flow(trimmed, fsmall, ui.DARK, nw + 30, nw + 30, false)
      else
        flow(trimmed, fbody, nil, 0, 0, false)
      end
    end
    first = false
  end
  if #runs > 0 then pages[#pages + 1] = runs end
  if #pages == 0 then pages[1] = {} end
  return pages
end

-- ---------------------------------------------------------------- screens

local define, search_screen, word_list, flashcards, browse, dictionaries, settings_screen

local Body = ui.class(ui.View)

function Body:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  local runs = self.pages and self.pages[self.page] or {}
  for _, r in ipairs(runs) do
    S.text(self.x + M + r.x, self.y + 16 + r.y, r.text, r.font, r.gray)
    if r.link and r.word then
      S.fill(self.x + M + r.x, self.y + 16 + r.y + r.font:height() + 1, r.font:width(r.text:gsub("[,;.]$", "")), 2, ui.DARK)
    end
    if r.rule then S.fill(self.x + M, self.y + 16 + r.y + r.font:height() + 4, self.w - 2 * M, 2, ui.LIGHT) end
  end
  if #self.pages > 1 then
    local f = ui.font(24)
    local t = string.format("%d / %d", self.page, #self.pages)
    S.text(self.x + (self.w - f:width(t)) // 2, self.y + self.h - 44, t, f, ui.DARK)
    local a = ui.font(40, true)
    if self.page > 1 then S.text(self.x + M, self.y + self.h - 54, "‹", a) end
    if self.page < #self.pages then S.text(self.x + self.w - M - a:width("›"), self.y + self.h - 54, "›", a) end
  end
end

function Body:flip(d)
  local p = math.max(1, math.min(#self.pages, self.page + d))
  if p ~= self.page then self.page = p; self:redraw("text") end
end

function Body:on_swipe(dir)
  if dir == "left" or dir == "up" then self:flip(1) else self:flip(-1) end
end

function Body:on_tap(x, y)
  if #self.pages > 1 and y > self.y + self.h - 70 then
    if x < self.x + self.w // 3 then self:flip(-1) elseif x > self.x + self.w * 2 // 3 then self:flip(1) end
    return
  end
  for _, r in ipairs(self.pages[self.page] or {}) do
    local rx, ry = self.x + M + r.x, self.y + 16 + r.y
    if r.word and x >= rx - 4 and x < rx + r.font:width(r.text) + 4 and y >= ry - 6 and y < ry + r.font:height() + 8 then
      S.rect(rx - 4, ry - 2, r.font:width(r.text) + 8, r.font:height() + 6, 2, ui.BLACK)
      S.refresh_sync("fast")
      if self.on_word then self.on_word(r.word) end
      return
    end
  end
end

-- The not-found screen body: suggestions as a list
local function not_found(scr, word, top)
  local items = {}
  local close = did_you_mean(word, 8)
  for _, w in ipairs(close) do items[#items + 1] = { title = w, sub = "Did you mean?", fn = function() define(w, true) end } end
  for _, w in ipairs(suggestions(word:sub(1, math.max(2, #word - 2)), 8)) do
    local dup = false
    for _, c in ipairs(close) do if c:lower() == w:lower() then dup = true end end
    if not dup then items[#items + 1] = { title = w, sub = "Starts like it", fn = function() define(w, true) end } end
  end
  local Msg = ui.class(ui.View)
  function Msg:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f = ui.font(30)
    local n = #enabled_dicts()
    S.text_wrap(M, self.y + 24, "“" .. word .. "” is not in " .. (n == 0 and "any dictionary: none is switched on." or
      (n == 1 and enabled_dicts()[1].name or "your dictionaries") .. "."), f, W - 2 * M, 3, 4, ui.DARK)
  end
  scr:add(Msg{ x = 0, y = top, w = W, h = 120 })
  local p = scr:add(ui.Pager{ x = 0, y = top + 120, w = W, h = H - top - 120, item_h = 110, items = items,
    draw_item = function(_, it, x, y, w, h) ui.draw_list_row(it, x, y, w, h) end })
  p.on_item = function(_, it) it.fn() end
end

function define(word, push_history)
  word = (word or ""):gsub("^%s+", ""):gsub("%s+$", "")
  if word == "" then return end
  local results = lookup(word)
  if results[1] and push_history ~= false then add_history(results[1].word) end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local idx = 1
  local headword = results[1] and results[1].word or word
  local header
  local function star_action()
    return { icon = is_fav(headword) and "star" or "star_outline", fn = function()
      local on = toggle_fav(headword)
      header.actions[1].icon = on and "star" or "star_outline"
      header:redraw("fast")
      ui.toast(on and "Added to favourites" or "Removed from favourites")
    end }
  end
  header = scr:add(ui.Header{ title = headword, actions = results[1] and { star_action(), { icon = "more", fn = function(r)
    local items = {
      { label = "Random word", fn = function() local w = random_word(); if w then define(w) end end },
      { label = "Search", fn = function() search_screen() end },
    }
    if cards[headword] then
      items[#items + 1] = { label = "Reset flashcard progress", fn = function() cards[headword] = nil; save_cards(); ui.toast("Card reset") end }
    end
    ui.menu{ anchor = r, items = items }
  end } } or {} })
  local top = 112
  if not results[1] then
    not_found(scr, word, top)
    ui.push_screen(scr)
    return
  end
  -- tabs: one per dictionary result
  local tabs_h = #results > 1 and 84 or 0
  local sub_h = 60
  local body
  local Info = ui.class(ui.View)
  function Info:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local r = results[idx]
    local f = ui.font(22)
    local t = r.dict .. (r.form_of and ("   ·   “" .. r.form_of .. "” is a form of “" .. r.word .. "”") or "")
    S.text_ellipsis(M, self.y + (self.h - f:height()) // 2, t, f, W - 2 * M, ui.DARK)
  end
  local Tabs = ui.class(ui.View)
  function Tabs:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f = ui.font(24, true)
    local x = M
    self.rects = {}
    for i, r in ipairs(results) do
      local label = r.dict:gsub(" English Dictionary", ""):gsub(" Dictionary", "")
      if #label > 18 then label = label:sub(1, 17) .. "…" end
      local tw = f:width(label) + 40
      if x + tw > W - M then break end
      if i == idx then S.rrect(x, self.y + 12, tw, 60, 30, ui.BLACK) else S.rrect_outline(x, self.y + 12, tw, 60, 30, 2, ui.BLACK) end
      S.text(x + 20, self.y + 12 + (60 - f:height()) // 2, label, f, i == idx and ui.WHITE or ui.BLACK)
      self.rects[i] = { x = x, w = tw }
      x = x + tw + 12
    end
  end
  function Tabs:on_tap(x)
    for i, rr in pairs(self.rects or {}) do
      if x >= rr.x and x < rr.x + rr.w and i ~= idx then
        idx = i
        body.pages = layout(results[idx].text, W - 2 * M, body.h - 90)
        body.page = 1
        scr:redraw("text")
        return
      end
    end
  end
  if tabs_h > 0 then scr:add(Tabs{ x = 0, y = top, w = W, h = tabs_h }) end
  scr:add(Info{ x = 0, y = top + tabs_h, w = W, h = sub_h })
  local by = top + tabs_h + sub_h
  body = scr:add(Body{ x = 0, y = by, w = W, h = H - by, page = 1 })
  body.pages = layout(results[idx].text, W - 2 * M, body.h - 90)
  body.on_word = function(w) define(w) end
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- search

function search_screen(initial)
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local BAR = 112
  local kb_y = H - ui.Keyboard.HEIGHT
  local Bar = ui.class(ui.View)
  function Bar:draw_self()
    S.fill(0, 0, W, BAR, ui.WHITE)
    S.fill(0, BAR - 2, W, 2, ui.BLACK)
    ui.draw_icon("back", 8, 14, 92, 84, 52, ui.BLACK)
  end
  function Bar:on_tap(x) if x < 110 then ui.pop_screen() end end
  scr:add(Bar{ x = 0, y = 0, w = W, h = BAR })
  local edit = scr:add(ui.TextEdit{ x = 110, y = 14, w = W - 130, h = 84, text = initial or "", multiline = false,
                                    placeholder = "Type a word", font = ui.font(36), max_len = 60 })
  local items = {}
  local list = scr:add(ui.Pager{ x = 0, y = BAR, w = W, h = kb_y - BAR, item_h = 92, items = items, footer = false,
    draw_item = function(_, it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local f = ui.font(32, it.bold)
      S.text_ellipsis(x + M, y + (h - f:height()) // 2, it.title, f, w - 2 * M - 200, it.gray)
      if it.right then
        local fr = ui.font(22)
        S.text(x + w - M - fr:width(it.right), y + (h - fr:height()) // 2, it.right, fr, ui.DARK)
      end
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end })
  list.on_item = function(_, it) if it.fn then it.fn() end end
  local pending
  local function refresh()
    if ui.app.root ~= scr then return end        -- another screen is on top now
    local q = edit.text:gsub("^%s+", ""):gsub("%s+$", "")
    local out = {}
    if q == "" then
      for i = 1, math.min(#history, 5) do
        local w = history[i].word
        out[#out + 1] = { title = w, right = "recent", gray = ui.DARK, fn = function() define(w) end }
      end
    else
      local per = list:per_page()
      local sug = suggestions(q, per)
      for _, w in ipairs(sug) do out[#out + 1] = { title = w, bold = w:lower() == q:lower(), fn = function() define(w) end } end
      if #sug == 0 and #q >= 3 then
        for _, w in ipairs(did_you_mean(q, per)) do
          out[#out + 1] = { title = w, right = "did you mean?", fn = function() define(w) end }
        end
        if #out == 0 then out[1] = { title = "No matches", gray = ui.GRAY } end
      end
    end
    list:set_items(out)
    list:redraw("typing")
  end
  edit.on_change = function()
    if pending then ui.cancel(pending) end
    pending = ui.after(250, function() pending = nil; refresh() end)
  end
  scr:add(ui.Keyboard{ y = kb_y, enter_label = "Look up",
    on_text = function(t) edit:insert(t) end,
    on_backspace = function() edit:backspace() end,
    on_delete_word = function() edit:delete_word() end,
    on_move = function(d) edit:move(d) end,
    on_enter = function()
      local q = edit.text:gsub("^%s+", ""):gsub("%s+$", "")
      if q ~= "" then
        if pending then ui.cancel(pending); pending = nil end
        define(q)
      end
    end })
  ui.push_screen(scr)
  refresh()
end

-- ---------------------------------------------------------------- lists

function word_list(kind)
  local function items()
    local out = {}
    if kind == "history" then
      for _, h in ipairs(history) do
        out[#out + 1] = { title = h.word,
          fn = function() define(h.word, false) end }
      end
    elseif kind == "favourites" then
      for _, f in ipairs(fav_list) do
        local c = cards[f.word]
        out[#out + 1] = { title = f.word, right = c and ("box " .. c.box) or nil, fn = function() define(f.word, false) end,
          long = function(_, r) ui.menu{ anchor = r, items = { { label = "Remove from favourites", danger = true,
            fn = function() toggle_fav(f.word); ui.pop_screen(); word_list(kind) end } } } end }
      end
    elseif kind == "books" then
      for _, b in ipairs(book_words()) do
        out[#out + 1] = { title = b.word, sub = b.book ~= "" and ("in " .. b.book) or nil, fn = function() define(b.word, false) end }
      end
    end
    return out
  end
  local titles = { history = "Recent searches", favourites = "Favourites", books = "Words from your books" }
  local empties = { history = "Words you look up appear here.",
    favourites = "Tap the star on a definition to keep the word here. Favourites are also your flashcards.",
    books = "Words you look up while reading in Lectern appear here, with the book they came from." }
  local actions = {}
  if kind == "history" then
    actions[1] = { label = "Clear", fn = function()
      ui.confirm{ title = "Clear recent searches?", ok = "Clear", on_ok = function()
        history = {}; save_history(); ui.pop_screen(); word_list(kind) end } end }
  elseif kind == "books" then
    actions[1] = { label = "Clear", fn = function()
      ui.confirm{ title = "Forget words from your books?", text = "The list of words you looked up while reading is cleared.",
        ok = "Clear", on_ok = function() gx.fs.write(SHARED_LOOKUPS, ""); ui.pop_screen(); word_list(kind) end } end }
  end
  ui.list_screen{ title = titles[kind], items = items(), empty = empties[kind], actions = actions, item_h = 110 }
end

-- ---------------------------------------------------------------- flashcards

function flashcards()
  local all, due = deck()
  if #all == 0 then
    ui.dialog{ title = "Flashcards", text = "Your flashcards are your favourite words" ..
      (cfg.book_cards and " and the words you looked up while reading" or "") ..
      ". Star a word on its definition to add it.", buttons = { { label = "OK" } } }
    return
  end
  if #due == 0 then
    local nxt
    for _, w in ipairs(all) do local c = cards[w]; if c and (not nxt or c.due < nxt) then nxt = c.due end end
    ui.dialog{ title = "All done", text = "No card to review today (" .. #all .. " in your deck)." ..
      (nxt and ("\n\nThe next ones come back in " .. (nxt - today()) .. " day" .. (nxt - today() == 1 and "" or "s") .. ".") or ""),
      buttons = { { label = "Review all anyway", on_tap = function()
        for _, w in ipairs(all) do cards[w] = cards[w] or { box = 0, due = 0 }; cards[w].due = 0 end
        flashcards() end }, { label = "OK" } } }
    return
  end
  -- shuffle
  for i = #due, 2, -1 do local j = math.random(1, i); due[i], due[j] = due[j], due[i] end
  local st = { i = 1, shown = false, right = 0, wrong = 0 }
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local header = scr:add(ui.Header{ title = "Flashcards", subtitle = "" })
  local Card = ui.class(ui.View)
  local buttons = {}
  local function set_buttons()
    for _, b in ipairs(buttons) do b.hidden = true end
    if st.i > #due then return end
    if st.shown then buttons[2].hidden = false; buttons[3].hidden = false else buttons[1].hidden = false end
  end
  function Card:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    if st.i > #due then
      local f = ui.font(40, true)
      local t = "Done for today"
      S.text(self.x + (self.w - f:width(t)) // 2, self.y + 200, t, f)
      local fs = ui.font(30)
      local s = string.format("%d remembered, %d to practise again", st.right, st.wrong)
      S.text(self.x + (self.w - fs:width(s)) // 2, self.y + 280, s, fs, ui.DARK)
      return
    end
    local w = due[st.i]
    S.rrect_outline(M, self.y + 20, self.w - 2 * M, self.h - 40, 24, 3, ui.BLACK)
    local f = ui.font(56, true)
    S.text(self.x + (self.w - f:width(w)) // 2, self.y + 90, w, f)
    local c = cards[w]
    local fs = ui.font(22)
    local tag = c and ("box " .. c.box .. " of 5") or "new card"
    S.text(self.x + (self.w - fs:width(tag)) // 2, self.y + 90 + f:height() + 10, tag, fs, ui.DARK)
    if st.shown then
      local r = lookup(w)[1]
      local text = r and r.text or "(no definition found)"
      local pages = layout(text, self.w - 4 * M, self.h - 300)
      for _, run in ipairs(pages[1]) do
        S.text(self.x + 2 * M + run.x, self.y + 240 + run.y, run.text, run.font, run.gray)
      end
    else
      local hint = "Do you know what it means?"
      local fh = ui.font(30)
      S.text(self.x + (self.w - fh:width(hint)) // 2, self.y + self.h // 2, hint, fh, ui.DARK)
    end
  end
  local card = scr:add(Card{ x = 0, y = 112, w = W, h = H - 112 - 150 })
  local function update_sub()
    header.subtitle = st.i <= #due and string.format("Card %d of %d", st.i, #due) or "Finished"
  end
  local function answer(ok)
    local w = due[st.i]
    local c = cards[w] or { box = 0, due = 0 }
    if ok then c.box = math.min(5, c.box + 1); st.right = st.right + 1 else c.box = 0; st.wrong = st.wrong + 1 end
    c.due = today() + (ok and INTERVALS[c.box] or 0)
    cards[w] = c
    save_cards()
    if not ok then due[#due + 1] = w end           -- again at the end of this round
    st.i = st.i + 1
    st.shown = false
    update_sub()
    set_buttons()
    scr:redraw("text")
  end
  local by = H - 130
  buttons[1] = scr:add(ui.Button{ x = M, y = by, w = W - 2 * M, h = 96, label = "Show the meaning", style = "filled",
    on_tap = function() st.shown = true; set_buttons(); scr:redraw("text") end })
  buttons[2] = scr:add(ui.Button{ x = M, y = by, w = (W - 3 * M) // 2, h = 96, label = "Again",
    on_tap = function() answer(false) end })
  buttons[3] = scr:add(ui.Button{ x = M + (W - 3 * M) // 2 + M, y = by, w = (W - 3 * M) // 2, h = 96, label = "I knew it",
    style = "filled", on_tap = function() answer(true) end })
  update_sub()
  set_buttons()
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- A-Z

function browse(dict_id, from)
  local ds = enabled_dicts()
  if #ds == 0 then ui.toast("No dictionary is switched on") return end
  dict_id = dict_id or ds[1].id
  if not from then
    -- letters
    local items = {}
    for c in ("abcdefghijklmnopqrstuvwxyz"):gmatch(".") do
      items[#items + 1] = { title = c:upper(), fn = function() browse(dict_id, c) end }
    end
    local scr = ui.list_screen{ title = "A–Z", items = items, item_h = 150,
      actions = #ds > 1 and { { label = "Dictionary", fn = function()
        local opts = {}
        for _, d in ipairs(ds) do opts[#opts + 1] = { id = d.id, label = d.name } end
        ui.choose{ title = "Browse which dictionary?", options = opts, selected = dict_id,
          on_choose = function(id) ui.pop_screen(); browse(id) end }
      end } } or nil,
      draw_item = function(it, x, y, w, h)
        S.fill(x, y, w, h, ui.WHITE)
        local f = ui.font(56, true)
        S.rrect_outline(x + 14, y + 14, w - 28, h - 28, 20, 2, ui.BLACK)
        S.text(x + (w - f:width(it.title)) // 2, y + (h - f:height()) // 2, it.title, f)
      end }
    scr.pager.cols = 4
    scr:redraw("full")
    return
  end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local header = scr:add(ui.Header{ title = from:upper() })
  local stack = { from }           -- first word of each page shown so far
  local pager = scr:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, item_h = 96, items = {}, footer = false,
    draw_item = function(_, it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local f = ui.font(32, it.nav)
      if it.nav then
        S.text(x + (w - f:width(it.title)) // 2, y + (h - f:height()) // 2, it.title, f, ui.DARK)
      else
        S.text_ellipsis(x + M, y + (h - f:height()) // 2, it.title, f, w - 2 * M)
      end
      S.fill(x + M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end })
  local per = pager:per_page() - 2
  local function load()
    local start = stack[#stack]
    local words = gx.dict.browse(start, per + 1, dict_id) or {}
    local items = {}
    if #stack > 1 then items[#items + 1] = { nav = -1, title = "‹  Previous" } end
    for i = 1, math.min(per, #words) do
      local w = words[i]
      items[#items + 1] = { title = w, fn = function() define(w) end }
    end
    if #words > per then items[#items + 1] = { nav = 1, title = "Next  ›", next = words[per + 1] } end
    header.title = (words[1] or start) .. "  …"
    pager:set_items(items)
  end
  pager.on_item = function(_, it)
    if it.nav == 1 then stack[#stack + 1] = it.next; load(); scr:redraw("text")
    elseif it.nav == -1 then table.remove(stack); load(); scr:redraw("text")
    elseif it.fn then it.fn() end
  end
  function pager:on_swipe(dir)
    if dir == "left" or dir == "up" then
      local last = self.items[#self.items]
      if last and last.nav == 1 then stack[#stack + 1] = last.next; load(); scr:redraw("text") end
    elseif #stack > 1 then table.remove(stack); load(); scr:redraw("text") end
  end
  load()
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- dictionaries

function dictionaries()
  local scr
  local function items()
    local out = {}
    local list = dict_list()
    for i, d in ipairs(list) do
      out[#out + 1] = { title = d.name, sub = string.format("%s words%s", ui.number and ui.number(d.words) or tostring(d.words),
        d.user and "  ·  your Dictionaries folder" or "  ·  included"), check = d.enabled,
        fn = function()
          local off = {}
          for _, x in ipairs(list) do if not x.enabled then off[#off + 1] = x.id end end
          if d.enabled then off[#off + 1] = d.id else
            for k = #off, 1, -1 do if off[k] == d.id then table.remove(off, k) end end
          end
          cfg.off = table.concat(off, ",")
          save_cfg()
          scr:set_items(items()); scr:redraw("text")
        end,
        long = function(_, r)
          ui.menu{ anchor = r, items = {
            { label = "Move up", disabled = i == 1, fn = function()
              list[i], list[i - 1] = list[i - 1], list[i]
              local ids = {}
              for _, x in ipairs(list) do ids[#ids + 1] = x.id end
              cfg.order = table.concat(ids, ","); save_cfg()
              scr:set_items(items()); scr:redraw("text")
            end },
            { label = "About this dictionary", fn = function()
              ui.dialog{ title = d.name, text = (d.description ~= "" and d.description or "No description.") ..
                "\n\n" .. d.words .. " entries\n" .. d.path, buttons = { { label = "OK" } } }
            end } } }
        end }
    end
    return out
  end
  scr = ui.list_screen{ title = "Dictionaries", items = items(), item_h = 120,
    empty = "No dictionary is installed. Copy a StarDict dictionary (.ifo, .idx and .dict or .dict.dz files) into the " ..
            "Dictionaries folder (/home/reader/Dictionaries) over USB or FTP.",
    actions = { { label = "Help", fn = function()
      ui.dialog{ title = "Adding dictionaries", text = "GlyphexOS reads StarDict dictionaries: copy the .ifo, .idx and " ..
        ".dict (or .dict.dz) files, in a folder or loose, into Dictionaries on the card (/home/reader/Dictionaries) " ..
        "over USB or FTP, then tap Rescan.\n\nTap a dictionary to switch it on or off; hold it to move it up (results " ..
        "are shown in this order). Lectern uses the same dictionaries.", buttons = { { label = "OK" } } }
    end }, { label = "Rescan", fn = function()
      local n = gx.dict.rescan()
      ui.toast(n .. " dictionar" .. (n == 1 and "y" or "ies") .. " found")
      scr:set_items(items()); scr:redraw("text")
    end } } }
end

-- ---------------------------------------------------------------- settings

function settings_screen()
  local scr
  local function items()
    local sz = { s = "Small", m = "Medium", l = "Large" }
    return {
      { title = "Text size", right = sz[cfg.size] or "Medium", fn = function()
        ui.choose{ title = "Text size", selected = cfg.size, options = { { id = "s", label = "Small" },
          { id = "m", label = "Medium" }, { id = "l", label = "Large" } },
          on_choose = function(id) cfg.size = id; save_cfg(); scr:set_items(items()); scr:redraw("text") end }
      end },
      { title = "Word of the day", sub = "On the first screen", check = cfg.wotd, fn = function()
        cfg.wotd = not cfg.wotd; save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Remember searches", sub = "Keep a list of the words you look up", check = cfg.history, fn = function()
        cfg.history = not cfg.history; save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Words from your books in flashcards", sub = "Not only favourites", check = cfg.book_cards, fn = function()
        cfg.book_cards = not cfg.book_cards; save_cfg(); scr:set_items(items()); scr:redraw("text") end },
      { title = "Dictionaries", sub = "Which to search, in which order", fn = dictionaries },
      { title = "Reset flashcard progress", fn = function()
        ui.confirm{ title = "Reset all flashcards?", text = "Every card starts again from the first box.", ok = "Reset",
          on_ok = function() cards = {}; save_cards(); ui.toast("Flashcards reset") end } end },
    }
  end
  scr = ui.list_screen{ title = "Settings", items = items(), item_h = 120 }
end

-- ---------------------------------------------------------------- home

local home = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
local wotd_word, wotd_res
local list_items

local Search = ui.class(ui.View)
function Search:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.rrect_outline(M, self.y + 16, W - 2 * M, self.h - 32, (self.h - 32) // 2, 3, ui.BLACK)
  ui.draw_icon("search", M + 20, self.y + 16 + (self.h - 32 - 48) // 2, 48, 48, 40, ui.DARK)
  local f = ui.font(32)
  S.text(M + 84, self.y + (self.h - f:height()) // 2, "Look up a word", f, ui.DARK)
end
function Search:on_tap() search_screen() end

local Wotd = ui.class(ui.View)
function Wotd:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  if not wotd_word then return end
  S.rrect(M, self.y + 10, W - 2 * M, self.h - 20, 24, ui.LIGHT)
  local fl, fw, fd = ui.font(22, true), ui.font(48, true), ui.font(28)
  S.text(M + 30, self.y + 34, "WORD OF THE DAY", fl, ui.DARK)
  S.text(M + 30, self.y + 34 + fl:height() + 8, wotd_word, fw)
  local def = first_sense(wotd_res.text)
  S.text_wrap(M + 30, self.y + 34 + fl:height() + 16 + fw:height(), def, fd, W - 2 * M - 60, 2, 4, ui.BLACK)
end
function Wotd:on_tap() if wotd_word then define(wotd_word) end end

home:add(ui.Header{ title = "Dictionary", back = false, actions = {
  { icon = "settings", fn = function() settings_screen() end } } })
home:add(Search{ x = 0, y = 112, w = W, h = 124 })
local wotd_view = home:add(Wotd{ x = 0, y = 236, w = W, h = 250, hidden = true })
local list = home:add(ui.Pager{ x = 0, y = 236, w = W, h = H - 236, item_h = 112, items = {},
  draw_item = function(_, it, x, y, w, h) ui.draw_list_row(it, x, y, w, h) end })
list.on_item = function(_, it) if it.fn then it.fn() end end
local base_draw = list.draw_self
function list:draw_self()            -- counts change while other screens are open
  self:set_items(list_items())
  base_draw(self)
end

function list_items()
  local _, due = deck()
  local recent = {}
  for i = 1, math.min(3, #history) do recent[#recent + 1] = history[i].word end
  local bw = book_words()
  return {
    { title = "Recent searches", icon = "refresh", sub = #recent > 0 and table.concat(recent, ", ") or "None yet",
      right = #history > 0 and tostring(#history) or nil, fn = function() word_list("history") end },
    { title = "Favourites", icon = "star", right = #fav_list > 0 and tostring(#fav_list) or nil,
      sub = #fav_list > 0 and fav_list[1].word or "Star words to keep them", fn = function() word_list("favourites") end },
    { title = "Words from your books", icon = "book", right = #bw > 0 and tostring(#bw) or nil,
      sub = #bw > 0 and (bw[1].word .. (bw[1].book ~= "" and ("  ·  " .. bw[1].book) or "")) or "Looked up in Lectern",
      fn = function() word_list("books") end },
    { title = "Flashcards", icon = "check", sub = #due > 0 and (#due .. " to review today") or "Nothing to review",
      fn = flashcards },
    { title = "Browse A–Z", icon = "contents", fn = function() browse() end },
    { title = "Random word", icon = "dictionary", sub = "Learn something new",
      fn = function() local w = random_word(); if w then define(w) else ui.toast("No dictionary") end end },
  }
end

local function refresh_home()
  if cfg.wotd and not wotd_word then wotd_word, wotd_res = word_of_the_day() end
  local show = cfg.wotd and wotd_word ~= nil
  wotd_view.hidden = not show
  list.y = show and 486 or 236
  list.h = H - list.y
  list:set_items(list_items())
end

math.randomseed(gx.time.now() + gx.uptime())
refresh_home()
ui.set_root(home)

local arg = gx.package.arg or ""
local start_word = arg:match("^word:(.+)$")
if start_word then define(start_word) end

ui.run{
  on_resume = function(ev)
    local w = (ev.result or ""):match("^launch:word:(.+)$")
    if w then
      while ui.screen_depth() > 0 do ui.pop_screen() end
      define(w)
    end
    refresh_home()
  end,
}
