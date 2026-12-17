--[[
Lectern - the GlyphexOS reading manager.

Opens every format the system's document engines support:
  books      EPUB, KEPUB, MOBI/AZW, AZW3, FB2, TXT, HTML, RTF   (reflow.lua + typeset.lua)
  comics     CBZ, CBR, pictures                                   (paged.lua)
  documents  PDF                                                  (paged.lua)

It is started by the system with the book's path (gx.reader.book()), saves
the reading position with gx.reader.save, and follows series: at the end of
a manga chapter it opens the next chapter (gx.reader.open), at the end of a
book it offers the next book in the series.

Gestures: tap the right side (or swipe left) for the next page, the left
side for the previous page, the middle for the menu. Comics read
right-to-left swap the sides. Hold a word to highlight it, add a note or
look it up; hold the top-right corner to bookmark the page.
See docs/sdk/lectern.md.
]]

local ui = require("ui")
local chrome = require("chrome")
local marks = require("marks")
local timer = require("timer")
local ann = require("annotations")
local pace_of = require("pace")
local S = gx.screen
local W, H = ui.W, ui.H

local book = gx.reader.book()
local doc, view, kind
local opts = {}
local night = false
local history = {}             -- link jumps, for "Back"
local last_input = gx.uptime()
local pace                     -- pace.lua: what is really read, and how fast
local save_timer, relayout_timer, prefetch_timer
local root
local data = gx.package.data_dir
local hash

-- ---------------------------------------------------------------- helpers

local function setting(k, d)
  local v = gx.settings.get(k)
  if v == nil then return d end
  return v
end

local function str_hash(s)
  local h = 5381
  for i = 1, #s do h = (h * 33 + s:byte(i)) % 4294967296 end
  return string.format("%08x", h)
end

local function read_file(p) return gx.fs.read(p) end
local function write_file(p, s) return gx.fs.write(p, s) end

-- Lectern's own settings (settings.ini; shown in Settings > Reading)
local prefs = {}
local function load_prefs()
  -- 0.3.0 kept two switches in prefs.lua: carry them over once
  local old = read_file(data .. "/prefs.lua")
  if old then
    local ok, t = pcall(load("return " .. old, "prefs", "t", {}))
    if ok and type(t) == "table" then
      if t.flash_comics ~= nil then gx.package.set_setting("flash_comics", t.flash_comics) end
      if t.crop ~= nil then gx.package.set_setting("crop_pdf", t.crop) end
    end
    gx.fs.remove(data .. "/prefs.lua")
  end
  prefs.flash_comics = gx.package.setting("flash_comics", true)
  prefs.crop = gx.package.setting("crop_pdf", true)
end
local function save_prefs()
  gx.package.set_setting("flash_comics", prefs.flash_comics)
  gx.package.set_setting("crop_pdf", prefs.crop)
end

local function read_opts()
  load_prefs()
  local pt = tonumber(setting("reading.font_size", 9)) or 9
  local dir = setting("reading.comic_direction", "auto")
  local rtl
  if dir == "rtl" then rtl = true elseif dir == "ltr" then rtl = false
  else rtl = (book.rtl or book.manga) and true or false end
  return {
    family = setting("reading.font", "Noto Serif"),
    px = pt * 300 / 72,
    pt = pt,
    spacing = (tonumber(setting("reading.line_spacing", "130")) or 130) / 100,
    margins = setting("reading.margins", "normal"),
    justify = setting("reading.justify", true),
    hyphenate = setting("reading.hyphenation", true),
    publisher = setting("reading.publisher_styles", true),
    darken = tonumber(setting("reading.font_weight", 1)) or 1,
    taps = setting("reading.tap_zones", "sides"),
    show_progress = setting("reading.show_progress", true),
    fit = setting("reading.comic_fit", "page"),
    rtl = rtl,
    continue_series = setting("reading.continue_series", true),
    crop = prefs.crop,
    night = setting("reading.night_mode", false),
  }
end

local function full_opts()
  local o = read_opts()
  chrome.read_opts(o)
  return o
end

-- ---------------------------------------------------------------- progress

local function chapter_label()
  return view.chapter_title and view:chapter_title() or nil
end

local function save_now()
  if not view then return end
  local p, n = view:book_pages()
  local words, words_left
  if view.words_left then words, words_left = view:words_left() end
  gx.reader.save{
    position = view:position(),
    progress = view:progress(),
    chapter = chapter_label() or "",
    page = p, pages = n,
    read = pace and pace:take(words, words_left) or nil,
  }
end

local function schedule_save()
  if save_timer then ui.cancel(save_timer) end
  save_timer = ui.after(1500, function() save_timer = nil; save_now() end)
end

-- page-count cache for reflowable books (per book and layout)
local function counts_path() return data .. "/pages-" .. hash .. ".txt" end
local function load_counts()
  if kind ~= "reflow" then return end
  local s = read_file(counts_path())
  if not s then return end
  local sig, rest, words = s:match("^([^\n]*)\n([^\n]*)\n?([^\n]*)")
  local i = 0
  for n in (words or ""):gmatch("%d+") do i = i + 1; view.word_counts[i] = tonumber(n) end
  if i ~= #view.spine then view.word_counts = {} end
  if sig ~= view.signature then return end
  i = 0
  for n in rest:gmatch("%d+") do i = i + 1; view.page_counts[i] = tonumber(n) end
end
local function save_counts()
  if kind ~= "reflow" then return end
  local t, w = {}, {}
  for i = 1, #view.spine do t[i] = tostring(view.page_counts[i] or 0); w[i] = tostring(view.word_counts[i] or 0) end
  write_file(counts_path(), view.signature .. "\n" .. table.concat(t, " ") .. "\n" .. table.concat(w, " "))
end

-- ---------------------------------------------------------------- page chrome

-- R: the reader state shared with chrome.lua and marks.lua
local R = { book = book, history = history, data = data }

local function draw_page(extra_mark)
  -- a panel over the page (menu, dictionary): the clock waits
  if pace and ui.top_overlay() then pace:pause() end
  R.view, R.kind, R.opts, R.night = view, kind, opts, night
  if kind == "reflow" then view:draw(night, marks.marks(extra_mark)) else view:draw(night) end
  chrome.draw(R)
  if marks.bookmark_here() then
    local x = W - 70
    S.fill(x, 0, 36, 56, night and 255 or 0)
    S.triangle(x, 56, x + 36, 56, x + 18, 40, night and 0 or 255)
  end
end
R.draw_page = draw_page
R.chapter_label = chapter_label
R.save_now = save_now

--- The clock of the page on the screen: started for a new page, kept when
--- the same page is drawn again (a menu closed, a setting changed).
local timed
local function time_page()
  if not pace or not view then return end
  local key = view:position()
  if key == timed and pace.page then pace:resume() return end
  timed = key
  pace:show(key, kind == "reflow" and view:words_here() or nil)
end
R.time_page = time_page

--- Seconds left in the chapter and in the book (nil: not known yet).
function R.time_left(what)
  if not pace then return nil end
  if kind == "reflow" then
    if what == "chapter" then return pace:time_for(view:chapter_words_left()) end
    local total, left = view:words_left()
    return total and pace:time_for(left)
  end
  local p, n = view:book_pages()
  return pace:time_for(nil, n - p + 1)
end
R.schedule_save = schedule_save

-- ---------------------------------------------------------------- views

local ReaderView = ui.class(ui.View)

function ReaderView:draw_self()
  if view then draw_page(); if not ui.top_overlay() then time_page() end end
end

local menu_open        -- forward
local function refresh_kind_for_turn()
  if kind == "paged" and (book.kind == "comic" or view.is_pdf == false) and prefs.flash_comics then return "full" end
  return "text"
end

local function show_page(kind_of_refresh)
  draw_page()
  time_page()
  ui.request_refresh(kind_of_refresh or refresh_kind_for_turn())
  schedule_save()
  if kind == "paged" then
    if prefetch_timer then ui.cancel(prefetch_timer) end
    prefetch_timer = ui.after(80, function() prefetch_timer = nil; view:prefetch() end)
  end
end

-- the end of the book / chapter
local function at_end()
  if pace then pace:leave(); save_now() end
  gx.reader.save{ position = view:position(), progress = 1, chapter = chapter_label() or "", finished = true }
  local nxt = gx.reader.next(1)
  if nxt and opts.continue_series and book.kind == "comic" then
    gx.reader.open(nxt.path)
    return
  end
  local buttons = { { label = tr("Library"), on_tap = function() gx.exit() end } }
  local text = trf("You have finished %s.", (book.title or tr("this book")))
  if nxt and opts.continue_series then
    text = trf("%s\n\nNext in %s: %s%s", text, (book.series or tr("the series")), (nxt.number and (nxt.number .. " - ") or ""), nxt.title)
    buttons[#buttons + 1] = { label = tr("Read next"), on_tap = function() gx.reader.open(nxt.path) end }
  else
    buttons[1] = { label = tr("Stay here") }
    buttons[2] = { label = tr("Library"), on_tap = function() gx.exit() end }
  end
  ui.dialog{ title = tr("The end"), text = text, buttons = buttons }
end

local function at_start()
  local prv = gx.reader.next(-1)
  if prv and opts.continue_series and book.kind == "comic" then
    write_file(data .. "/handoff", prv.path .. "\nend")
    if pace then pace:leave(); save_now() end
    gx.reader.open(prv.path)
    return
  end
  ui.toast(tr("This is the first page"))
end

local function turn(dir)
  last_input = gx.uptime()
  local moved
  if dir > 0 then moved = view:next() else moved = view:prev() end
  if moved then show_page(); timer.on_page_turn()
  elseif dir > 0 then at_end()
  else at_start() end
end

function ReaderView:on_tap(x, y)
  last_input = gx.uptime()
  if kind == "reflow" then
    local wd = view:word_at(x, y, 0)
    local hl = wd and marks.highlight_at(wd.word)
    if hl then marks.open_highlight(hl); return end
    local link = view:link_at(x, y)
    if link then
      local before = view:position()
      if view:goto_href(link) then
        history[#history + 1] = before
        show_page("text")
        return
      end
    end
  end
  local zones = opts.taps
  local rtl = kind == "paged" and opts.rtl
  local dir
  if zones == "bottom" then
    if y < H * 0.15 and x > W * 0.25 and x < W * 0.75 then dir = 0
    else dir = x < W / 2 and -1 or 1 end
  elseif zones == "swipe" then
    dir = 0
  else
    if x < W * 0.3 then dir = -1 elseif x > W * 0.7 then dir = 1 else dir = 0 end
    if y > H * 0.88 and dir == 0 then dir = 1 end            -- bottom middle also turns forward
  end
  if dir == 0 then menu_open(); return end
  if rtl then dir = -dir end
  turn(dir)
end

function ReaderView:on_swipe(dir)
  last_input = gx.uptime()
  local rtl = kind == "paged" and opts.rtl
  if dir == "left" then turn(rtl and -1 or 1)
  elseif dir == "right" then turn(rtl and 1 or -1)
  elseif dir == "up" then turn(1)
  elseif dir == "down" then turn(-1) end
end

function ReaderView:on_long_press(x, y)
  last_input = gx.uptime()
  if x > W - 160 and y < 160 then
    marks.toggle_bookmark()
    return
  end
  if kind == "reflow" and marks.start_selection(x, y) then return end
  if kind == "paged" then
    ui.dialog{ title = tr("This page"), text = tr("Bookmark it or write a note about it."),
      buttons = { { label = marks.bookmark_here() and tr("Remove bookmark") or tr("Bookmark"), on_tap = marks.toggle_bookmark },
                  { label = tr("Note"), on_tap = function() marks.add_note("page") end }, { label = tr("Close") } } }
  end
end

-- ---------------------------------------------------------------- relayout

local function same(a, b)
  if type(a) == "table" and type(b) == "table" then
    for k, v in pairs(a) do if b[k] ~= v then return false end end
    for k, v in pairs(b) do if a[k] ~= v then return false end end
    return true
  end
  return a == b
end

local function apply_settings()
  local new = full_opts()
  local changed = false
  for k, v in pairs(new) do if not same(opts[k], v) then changed = true end end
  opts = new
  night = opts.night
  ui.dark = night                 -- menus, dialogs and lists of the reader too
  if not changed then return end
  if kind == "reflow" then
    view:relayout(opts)
    load_counts()
  else
    view:set_opts(opts)
  end
  ui.redraw_all("full")
end

-- ---------------------------------------------------------------- menu

local Contents        -- forward

local function cycle(list, cur, d)
  local idx = 1
  for i, v in ipairs(list) do if v == cur then idx = i end end
  idx = (idx - 1 + d) % #list + 1
  return list[idx]
end

local SPACINGS = { "100", "115", "130", "150", "175", "200" }
local SPACING_NAMES = { ["100"] = tr("Tight"), ["115"] = tr("Compact"), ["130"] = tr("Normal"), ["150"] = tr("Relaxed"),
                        ["175"] = tr("Loose"), ["200"] = tr("Double") }
local MARGIN_LIST = { "narrow", "normal", "wide" }

local WEIGHT_NAMES = { [0] = tr("Light"), tr("Normal"), tr("Dark"), tr("Darker"), tr("Darkest") }

-- a list of choices under an anchor (the font picker)
local function choice_popover(anchor, title, list, current, on_pick)
  local RH = 84
  local h = 24 + 50 + #list * RH + 16
  ui.popover{
    anchor = anchor, w = 600, h = h,
    draw = function(r) S.text(r.x + 32, r.y + 24, title, ui.font(26, true), ui.DARK) end,
    views = function(r)
      local vs = {}
      for i, v in ipairs(list) do
        local b = ui.Button{ x = r.x + 24, y = r.y + 24 + 50 + (i - 1) * RH, w = r.w - 48, h = RH - 12, label = v,
                             style = v == current and "filled" or "outline", font = ui.font(28, v == current) }
        b.on_tap = function() ui.close_overlay(ui.top_overlay()); on_pick(v) end
        vs[#vs + 1] = b
      end
      return vs
    end,
  }
end

local function text_popover(anchor)
  local families = {}
  for _, f in ipairs(gx.font.families()) do
    if not f.name:find("Mono") then families[#families + 1] = f.name end
  end
  local function spacing_idx()
    local cur = tostring(math.floor(opts.spacing * 100 + 0.5))
    for i, v in ipairs(SPACINGS) do if v == cur then return i end end
    return 3
  end
  -- sliders: drag (or tap anywhere on the track) instead of stepping with arrows
  local sliders = {
    { label = tr("Size"), min = 5, max = 24, get = function() return opts.pt end,
      text = function(v) return trf("%s pt", v) end,
      set = function(v) gx.settings.set("reading.font_size", v) end },
    { label = tr("Darkness"), min = 0, max = 4, get = function() return opts.darken end,
      text = function(v) return WEIGHT_NAMES[v] or tostring(v) end,
      set = function(v) gx.settings.set("reading.font_weight", v) end },
    { label = tr("Line spacing"), min = 1, max = #SPACINGS, get = spacing_idx,
      text = function(v) return SPACING_NAMES[SPACINGS[v]] or "" end,
      set = function(v) gx.settings.set("reading.line_spacing", SPACINGS[v]) end },
  }
  local toggles = {
    { label = tr("Justify"), key = "reading.justify", get = function() return opts.justify end },
    { label = tr("Hyphenation"), key = "reading.hyphenation", get = function() return opts.hyphenate end },
    { label = tr("Publisher styles"), key = "reading.publisher_styles", get = function() return opts.publisher end },
    { label = tr("Dark mode"), get = function() return night end, set = function(v) gx.settings.set("reading.night_mode", v) end },
  }
  local RH, LW = 104, 250                       -- row height, label column
  local Y_FONT, Y_MARG = 24, 24 + RH
  local Y_SL = 24 + 2 * RH
  local Y_TG = Y_SL + #sliders * RH
  local h = Y_TG + #toggles * 84 + 16
  local preview = {}                            -- slider value while dragging
  local pop
  pop = ui.popover{
    anchor = anchor, w = 800, h = h,
    draw = function(r)
      local f, fv = ui.font(28, true), ui.font(24)
      S.text(r.x + 32, r.y + Y_FONT + 24, tr("Font"), f)
      S.text(r.x + 32, r.y + Y_MARG + 24, tr("Margins"), f)
      for i, sl in ipairs(sliders) do
        local y = r.y + Y_SL + (i - 1) * RH
        S.text(r.x + 32, y + 8, sl.label, f)
        S.fill(r.x + 32, y + 48, LW - 40, fv:height() + 4, ui.WHITE)
        S.text(r.x + 32, y + 48, sl.text(preview[i] or sl.get()), fv, ui.DARK)
      end
      for i, t in ipairs(toggles) do
        S.text(r.x + 32, r.y + Y_TG + (i - 1) * 84 + 22, t.label, f)
      end
    end,
    views = function(r)
      local vs = {}
      local cx, cw = r.x + LW, r.w - LW - 32
      -- font: the current family; tap for the list
      local fontb = ui.Button{ x = cx, y = r.y + Y_FONT + 8, w = cw, h = 76, label = opts.family .. "  ›",
                               style = "outline", font = ui.font(28) }
      fontb.on_tap = function()
        choice_popover({ x = fontb.x, y = fontb.y, w = fontb.w, h = fontb.h }, tr("Font"), families, opts.family,
          function(v) gx.settings.set("reading.font", v) end)
      end
      vs[#vs + 1] = fontb
      -- margins: three choices side by side
      local mw = (cw - 2 * 12) // 3
      for i, m in ipairs(MARGIN_LIST) do
        local b = ui.Button{ x = cx + (i - 1) * (mw + 12), y = r.y + Y_MARG + 8, w = mw, h = 76,
                             label = (m:gsub("^%l", string.upper)), style = opts.margins == m and "filled" or "outline",
                             font = ui.font(26, true) }
        b.on_tap = function()
          gx.settings.set("reading.margins", m)
          for j = 1, 3 do vs[1 + j].style = MARGIN_LIST[j] == m and "filled" or "outline" end
          pop.draw(); ui.request_refresh("fast")
        end
        vs[#vs + 1] = b
      end
      for i, sl in ipairs(sliders) do
        local y = r.y + Y_SL + (i - 1) * RH
        local v = ui.Slider{ x = cx, y = y + 14, w = cw, min = sl.min, max = sl.max, value = sl.get() }
        v.on_preview = function(_, val) preview[i] = val; pop.draw(); ui.request_refresh("fast") end
        v.on_change = function(_, val)
          preview[i] = nil
          if val ~= sl.get() then sl.set(val) else pop.draw(); ui.request_refresh("fast") end
        end
        vs[#vs + 1] = v
      end
      for i, t in ipairs(toggles) do
        local tg = ui.Toggle{ x = r.x + r.w - 32 - 96, y = r.y + Y_TG + (i - 1) * 84 + 14, value = t.get() }
        tg.on_change = function(_, v) if t.set then t.set(v) else gx.settings.set(t.key, v) end end
        vs[#vs + 1] = tg
      end
      return vs
    end,
  }
  return pop
end

local function view_popover(anchor)
  local toggles = {
    { label = tr("Read right to left (manga)"), get = function() return opts.rtl end,
      set = function(v) gx.settings.set("reading.comic_direction", v and "rtl" or "ltr") end },
    { label = tr("Fit page width (scroll down)"), get = function() return opts.fit == "width" end,
      set = function(v) gx.settings.set("reading.comic_fit", v and "width" or "page") end },
    { label = tr("Flash every page (no ghosting)"), get = function() return prefs.flash_comics end,
      set = function(v) prefs.flash_comics = v; save_prefs() end },
    { label = tr("Dark mode"), get = function() return night end, set = function(v) gx.settings.set("reading.night_mode", v) end },
  }
  if view.is_pdf then
    table.insert(toggles, 2, { label = tr("Trim white margins"), get = function() return prefs.crop end,
      set = function(v) prefs.crop = v; save_prefs(); opts.crop = v; view:set_opts(opts); ui.redraw_all("full") end })
  end
  local h = 24 + #toggles * 88 + 16
  ui.popover{
    anchor = anchor, w = 800, h = h,
    draw = function(r)
      local f = ui.font(28, true)
      for i, t in ipairs(toggles) do
        S.text(r.x + 32, r.y + 24 + (i - 1) * 88 + 24, t.label, f)
      end
    end,
    views = function(r)
      local vs = {}
      for i, t in ipairs(toggles) do
        local tg = ui.Toggle{ x = r.x + r.w - 32 - 96, y = r.y + 24 + (i - 1) * 88 + 18, value = t.get() }
        tg.on_change = function(_, v) t.set(v) end
        vs[#vs + 1] = tg
      end
      return vs
    end,
  }
end

-- One tool of the reading menu: an icon over its name, no box around it
-- (0.8.2: six outlined boxes of ~160 px cut every label short). Pressed, it
-- flashes black before acting.
local Tool = ui.class(ui.View)
function Tool:draw_self(pressed)
  local x, y, w, h = self.x, self.y, self.w, self.h
  S.fill(x, y, w, h, ui.WHITE)
  if pressed then S.rrect(x + 6, y + 4, w - 12, h - 8, 18, ui.BLACK) end
  local fg = pressed and ui.WHITE or ui.BLACK
  local ic = ui.icon(self.icon, 50)
  if ic then S.image(ic, x + (w - ic:width()) // 2, y + 12 + (52 - ic:height()) // 2, fg) end
  local f = ui.font(24, self.active == true)
  local t = self.label or ""
  S.text_ellipsis(x + math.max(6, (w - f:width(t)) // 2), y + h - f:height() - 12, t, f, w - 12, fg)
end
function Tool:on_tap()
  self:draw_self(true)
  S.refresh_sync("fast")
  self:draw_self(false)
  self.fn(self)
end

menu_open = function()
  local TOP1, TOP2, BOT = 104, 124, 270
  local TOP = TOP1 + TOP2
  local ov = { x = 0, y = 0, w = W, h = H, kind = "popover" }
  local ft, fs = ui.font(30, true), ui.font(24)
  local slider_label
  local is_series = book.series ~= nil
  local function bottom_text()
    if slider_label then return slider_label end
    local p, n = view:book_pages()
    if kind == "paged" then return trf("Page %d of %d", p, n) end
    if p then return trf("Page %d of %d  ·  %d%%", p, n, math.floor(view:progress() * 100 + 0.5)) end
    return trf("%d%% read", math.floor(view:progress() * 100 + 0.5))
  end
  local views = {}
  -- row 1: Back · title · clock, Wi-Fi, light, battery
  local BACK_W = 150
  local back = ui.Button{ x = 20, y = 14, w = BACK_W, h = TOP1 - 28, label = tr("Back"), icon = ui.icon("back", 30),
                          style = "filled", font = ui.font(28, true) }
  back.on_tap = function() ui.close_overlay(ov); pace:leave(); save_now(); gx.exit() end
  local status = ui.StatusCluster{ x = W // 2 + 20, y = 4, w = W // 2 - 20 - 20, h = TOP1 - 8,
                                   system = true }
  -- row 2: five tools (the sleep timer is in the bottom bar)
  local tools = {}
  local function tool(label, icon, fn, active)
    tools[#tools + 1] = { label = label, icon = icon, fn = fn, active = active }
  end
  tool(tr("Contents"), "contents", function() ui.close_overlay(ov); Contents() end)
  tool(tr("Notes"), "note", function() ui.close_overlay(ov); marks.notes_screen() end)
  local bm = marks.bookmark_here()
  tool(tr("Bookmark"), bm and "bookmark" or "bookmark_outline", function()
    marks.toggle_bookmark(); ui.close_overlay(ov) end, bm)
  tool(kind == "reflow" and tr("Text") or tr("View"), "text", function(b)
    if kind == "reflow" then text_popover({ x = b.x, y = b.y, w = b.w, h = b.h })
    else view_popover({ x = b.x, y = b.y, w = b.w, h = b.h }) end
  end)
  tool(tr("Look up"), "dictionary", function() ui.close_overlay(ov); marks.search() end)
  local tw = (W - 32) // #tools
  for i, t in ipairs(tools) do
    views[#views + 1] = Tool{ x = 16 + (i - 1) * tw, y = TOP1 + 4, w = tw, h = TOP2 - 10, label = t.label, icon = t.icon,
                              fn = t.fn, active = t.active }
  end
  views[#views + 1] = status
  views[#views + 1] = back
  function ov.draw()
    S.fill(0, 0, W, TOP, ui.WHITE)
    S.fill(0, TOP1, W, 1, ui.LIGHT)
    S.fill(0, TOP - 3, W, 3, ui.BLACK)
    local title = book.title or ""
    if book.kind == "comic" and book.series then title = book.series .. (book.number and (" · " .. book.number) or "")
    elseif book.number then title = book.number .. " · " .. title end
    local tx = 20 + BACK_W + 24
    S.text_ellipsis(tx, (TOP1 - ft:height()) // 2, title, ft, status.x - tx - 16)
    -- bottom bar
    S.fill(0, H - BOT, W, BOT, ui.WHITE)
    S.fill(0, H - BOT, W, 3, ui.BLACK)
    local ch = chapter_label()
    S.text_ellipsis(40, H - BOT + 24, ch or (book.series or ""), fs, W - 80 - 300, ui.DARK)
    local bt = bottom_text()
    S.text(W - 40 - ft:width(bt), H - BOT + 22, bt, ft)
    for _, v in ipairs(ov.views) do v:draw() end
  end
  -- progress slider
  local smax = kind == "paged" and view.n or 1000
  local sval = kind == "paged" and view.cur or math.floor(view:progress() * 1000 + 0.5)
  local sl = ui.Slider{ x = 24, y = H - BOT + 70, w = W - 48, min = 1, max = math.max(2, smax), value = math.max(1, sval) }
  sl.on_preview = function(_, v)
    if kind == "paged" then slider_label = trf("Page %d of %d", v, view.n)
    else slider_label = string.format("%d%%", v // 10) end
    ov.draw(); ui.request_refresh("fast")
  end
  sl.on_change = function(_, v)
    slider_label = nil
    history[#history + 1] = view:position()
    if kind == "paged" then view:goto_page(v) else view:goto_fraction((v - 1) / 999) end
    draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
  end
  views[#views + 1] = sl
  -- bottom buttons: previous chapter · sleep timer · next chapter (or series entry)
  local TW = 230
  local bw = (W - 48 - 2 * 16 - TW) // 2
  local bfont = ui.font(28, true)
  local prevb = ui.Button{ x = 24, y = H - 112, w = bw, h = 88, label = tr("‹ Previous"), style = "outline", font = bfont }
  local timerb = ui.Button{ x = 24 + bw + 16, y = H - 112, w = TW, h = 88, label = timer.label() or tr("Timer"),
                            icon = ui.icon("timer", 34), style = timer.label() and "filled" or "outline", font = ui.font(26, true) }
  timerb.on_tap = function() ui.close_overlay(ov); timer.open() end
  local nextb = ui.Button{ x = 24 + bw + 16 + TW + 16, y = H - 112, w = bw, h = 88, label = tr("Next ›"), style = "outline", font = bfont }
  local function jump_chapter(d)
    if kind == "reflow" then
      local k = view:toc_index() or 0
      local target = view.toc[k + d]
      if d < 0 and k > 0 then
        local cur = view.toc[k]
        local ch = view:chapter(view.cur.spine)
        local aw = cur.anchor and ch.flow.anchors[cur.anchor] or 0
        local pw = ch.pages[view.cur.page] and ch.pages[view.cur.page].word or 0
        if cur.spine == view.cur.spine and pw > aw + 5 then target = cur end
      end
      if target and target.spine then
        history[#history + 1] = view:position()
        view:goto_spine(target.spine, target.anchor)
        return true
      end
      return view:goto_spine(view.cur.spine + d)
    else
      local entry = gx.reader.next(d)
      if entry then
        if d < 0 then write_file(data .. "/handoff", entry.path .. "\nstart") end
        pace:leave(); save_now()
        gx.reader.open(entry.path)
      end
      return false
    end
  end
  prevb.on_tap = function()
    if jump_chapter(-1) then draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
    elseif kind == "paged" and not gx.reader.next(-1) then ui.toast(is_series and tr("This is the first chapter") or tr("No previous chapter")) end
  end
  nextb.on_tap = function()
    if jump_chapter(1) then draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
    elseif kind == "paged" and not gx.reader.next(1) then ui.toast(is_series and tr("This is the last chapter") or tr("No next chapter")) end
  end
  views[#views + 1] = prevb
  views[#views + 1] = timerb
  views[#views + 1] = nextb
  ov.views = views
  function ov.on_tap(x, y)
    if y < TOP or y > H - BOT then return true end
    return false                  -- tap on the page: close the menu
  end
  -- holding a word while the menu is open: close the menu and select it,
  -- as if the menu had not been there
  function ov.on_long_press(x, y)
    if y >= TOP and y <= H - BOT then
      ui.close_overlay(ov)
      root:on_long_press(x, y)
    end
  end
  ov.on_close = function() end
  R.menu = ov
  pace:pause()
  ui.open_overlay(ov)
  ui.request_refresh("fast")
end

-- ---------------------------------------------------------------- contents / series / bookmarks

Contents = function()
  local tab = (kind == "reflow" and #view.toc > 0) and "contents" or (book.series and "series" or "contents")
  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local TOP = 120
  local pager
  local function items_for(t)
    local items = {}
    if t == "contents" then
      local cur = view:toc_index()
      for k, e in ipairs(view.toc) do
        items[#items + 1] = { title = e.title, level = e.level or 0, current = k == cur, toc = e }
      end
      if #items == 0 and kind == "paged" then
        for p = 1, view.n, math.max(1, view.n // 50) do items[#items + 1] = { title = trf("Page %s", p), page = p, level = 0, current = p == view.cur } end
      end
    elseif t == "series" then
      local s = book.series and gx.books.series_of(book.path)
      for _, b in ipairs(s and s.books or {}) do
        local status = ""
        items[#items + 1] = { title = (b.number and (b.number .. " · ") or "") .. b.title, sub = status ..
          (b.status == "reading" and trf("%d%% read", math.floor(b.progress * 100)) or b.status == "finished" and tr("Finished") or tr("Unread")),
          level = 0, current = b.path == book.path, path = b.path }
      end
    end
    return items
  end
  local tabs = { { id = "contents", label = tr("Contents") } }
  if book.series then tabs[#tabs + 1] = { id = "series", label = book.kind == "comic" and tr("Chapters") or tr("Series") } end
  tabs[#tabs + 1] = { id = "notes", label = tr("Notes") }
  local Header = ui.class(ui.View)
  function Header:draw_self()
    S.fill(0, 0, W, TOP, ui.WHITE)
    local fa = ui.font(48, true)
    S.text(28, (TOP - fa:height()) // 2, "‹", fa)
    local tw = (W - 120) // #tabs
    for i, t in ipairs(tabs) do
      local x = 100 + (i - 1) * tw
      local f = ui.font(30, t.id == tab)
      S.text(x + (tw - f:width(t.label)) // 2, (TOP - f:height()) // 2, t.label, f, t.id == tab and ui.BLACK or ui.DARK)
      if t.id == tab then S.fill(x + 20, TOP - 10, tw - 40, 6, ui.BLACK) end
    end
    S.fill(0, TOP - 3, W, 3, ui.BLACK)
  end
  function Header:on_tap(x)
    if x < 100 then ui.set_root(root); return end
    local tw = (W - 120) // #tabs
    local i = math.floor((x - 100) / tw) + 1
    if tabs[i] and tabs[i].id == "notes" then ui.set_root(root); marks.notes_screen(); return end
    if tabs[i] and tabs[i].id ~= tab then
      tab = tabs[i].id
      pager:set_items(items_for(tab))
      ui.redraw_all("text")
    end
  end
  screen:add(Header{ x = 0, y = 0, w = W, h = TOP })
  pager = screen:add(ui.Pager{
    x = 0, y = TOP, w = W, h = H - TOP, item_h = 104, items = items_for(tab),
    draw_item = function(_, it, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local f = ui.font(28, it.current)
      local ind = 40 + math.min(4, it.level) * 36
      if it.current then S.fill(x + 14, y + 24, 8, h - 48, ui.BLACK) end
      if it.sub then
        S.text_ellipsis(ind, y + 18, it.title, f, w - ind - 40)
        S.text_ellipsis(ind, y + 18 + f:height() + 4, it.sub, ui.font(22), w - ind - 40, ui.DARK)
      else
        S.text_ellipsis(ind, y + (h - f:height()) // 2, it.title, f, w - ind - 40)
      end
      S.fill(40, y + h - 1, w - 80, 1, ui.LIGHT)
    end,
    on_item = function(_, it)
      if it.path then
        if it.path ~= book.path then pace:leave(); save_now(); gx.reader.open(it.path) end
        ui.set_root(root)
        return
      end
      history[#history + 1] = view:position()
      if it.toc then
        if it.toc.page then view:goto_page(it.toc.page)
        elseif it.toc.spine then view:goto_spine(it.toc.spine, it.toc.anchor)
        elseif it.toc.href then view:goto_href(it.toc.href) end
      elseif it.page then view:goto_page(it.page)
      elseif it.pos then view:goto_position(it.pos) end
      schedule_save()
      ui.set_root(root)
    end,
  })
  function pager:on_long_press(x, y)
    local per = self:per_page()
    local i = (self.page - 1) * per + (y - self.y) // self.item_h + 1
    local it = self.items[i]
    if not it or not it.toc then return end
    ui.dialog{ title = it.title, text = tr("Favourite chapters and chapter notes appear in Notes (here and in the Notes app)."),
      buttons = { { label = tr("Favourite"), on_tap = function() marks.favorite_chapter(it.toc) end },
                  { label = tr("Add note"), on_tap = function()
                      history[#history + 1] = view:position()
                      if it.toc.spine then view:goto_spine(it.toc.spine, it.toc.anchor) end
                      ui.set_root(root)
                      marks.add_note("chapter") end },
                  { label = tr("Close") } } }
  end
  -- start on the page with the current entry
  for i, it in ipairs(pager.items) do
    if it.current then
      local per = pager:per_page()
      pager.page = (i - 1) // per + 1
      break
    end
  end
  ui.set_root(screen)
end

-- ---------------------------------------------------------------- startup

local function fatal(msg)
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Msg = ui.class(ui.View)
  function Msg:draw_self()
    S.fill(0, 0, W, H, ui.WHITE)
    S.text(60, 200, tr("Cannot open this book"), ui.font(40, true))
    S.text_wrap(60, 290, book and book.title or "", ui.font(28, true), W - 120, 3, 2)
    S.text_wrap(60, 420, msg or "", ui.font(28), W - 120, 12, 4, ui.DARK)
  end
  v:add(Msg{ x = 0, y = 0, w = W, h = H - 200 })
  local b = v:add(ui.Button{ x = 60, y = H - 200, w = W - 120, h = 100, label = tr("Back to the library"), style = "filled" })
  b.on_tap = function() gx.exit() end
  ui.run{ root = v }
end

if not book or not book.path or book.path == "" then
  fatal(tr("Lectern is a reading manager: open a book from your library."))
  return
end

hash = str_hash(book.path)
R.hash = hash
opts = full_opts()
night = opts.night
ui.dark = night

-- splash while the first chapter is laid out
S.clear(ui.WHITE)
local ft = ui.font(40, true)
S.text_wrap(80, H // 2 - 120, book.title or "", ft, W - 160, 3, 4)
S.text(80, H // 2 + 60, tr("Opening…"), ui.font(28), ui.DARK)
S.refresh("fast")

local err
doc, err = gx.doc.open(book.path)
if not doc then fatal(err); return end
local info = doc:info()
if info.kind == "fixed" then
  kind = "paged"
  view = require("paged").new(doc, opts)
else
  kind = "reflow"
  view = require("reflow").new(doc, opts)
  view.info.title = book.title or view.info.title       -- the library's (curated) title
  load_counts()
end

-- where to start: hand-off from the previous chapter, else the saved position
local start_at
local handoff = read_file(data .. "/handoff")
if handoff then
  gx.fs.remove(data .. "/handoff")
  local p, where = handoff:match("^([^\n]*)\n(%a+)")
  if p == book.path then start_at = where end
end
local state = gx.reader.state()
local requested = ann.take_open_request(book.path)      -- from the Notes app ("Go to")
local ok_pos = pcall(function()
  if requested then view:goto_position(requested)
  elseif start_at == "end" then view:goto_end()
  elseif start_at == "start" then view:goto_start()
  elseif state and state.position ~= "" and state.status ~= "finished" then view:goto_position(state.position)
  else view:goto_start() end
end)
if not ok_pos then view:goto_start() end

if book.kind == "comic" and book.series and book.number and not start_at then
  ui.after(50, function() ui.toast(book.number, 1400) end)
end

pace = pace_of.new{ path = book.path, kind = kind == "reflow" and "text" or (book.kind == "comic" and "comic" or "document") }

root = ReaderView{ x = 0, y = 0, w = W, h = H, no_dark = true }   -- the page does its own night mode
R.view, R.kind, R.opts, R.night, R.root = view, kind, opts, night, root
marks.init(R)
timer.init(R)
R.redraw_reader = function() ui.set_root(root) end

-- the status bar's clock and battery: redraw only that strip
local function status_tick()
  if ui.top_overlay() or ui.screen_depth() > 0 or ui.app.root ~= root then return end
  if chrome.refresh_status(R) then ui.request_refresh("text") end
end
ui.every_minute(function() if chrome.has_live(opts) then status_tick() end end)

-- background: count the pages of the whole book while the reader is idle
local counter
counter = ui.every(700, function()
  if gx.uptime() - last_input < 2500 then return end
  if ui.top_overlay() then return end
  local done = view:count_step()
  if done then
    ui.cancel(counter)
    save_counts()
    if kind == "reflow" then status_tick() end
  end
end)

ui.run{
  root = root,
  on_battery = function() status_tick() end,
  on_wifi = function(ev) ui.wifi_event(ev.what); if R.menu and ui.top_overlay() == R.menu then R.menu.draw(); ui.request_refresh("text") end end,
  on_setting = function(ev)
    if ev.key and (ev.key:find("^reading%.") or ev.key == "time.24h" or ev.key:find("^pkg%.org%.glyphex%.lectern%.")) then
      if relayout_timer then ui.cancel(relayout_timer) end
      relayout_timer = ui.after(150, function() relayout_timer = nil; apply_settings() end)
    end
  end,
  on_quit = function() pace:leave(); save_now(); timer.on_close() end,
  on_pause = function() pace:pause(); save_now() end,
  on_sleep = function() pace:pause(); save_now(); timer.on_sleep() end,
  on_resume = function() time_page() end,
}
save_now()
