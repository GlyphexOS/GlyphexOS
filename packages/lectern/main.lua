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
local ann = require("annotations")
local S = gx.screen
local W, H = ui.W, ui.H

local book = gx.reader.book()
local doc, view, kind
local opts = {}
local night = false
local history = {}             -- link jumps, for "Back"
local last_input = gx.uptime()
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
  gx.reader.save{
    position = view:position(),
    progress = view:progress(),
    chapter = chapter_label() or "",
    page = p, pages = n,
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
  local sig, rest = s:match("^([^\n]*)\n(.*)$")
  if sig ~= view.signature then return end
  local i = 0
  for n in rest:gmatch("%d+") do i = i + 1; view.page_counts[i] = tonumber(n) end
end
local function save_counts()
  if kind ~= "reflow" then return end
  local t = {}
  for i = 1, #view.spine do t[i] = tostring(view.page_counts[i] or 0) end
  write_file(counts_path(), view.signature .. "\n" .. table.concat(t, " "))
end

-- ---------------------------------------------------------------- page chrome

-- R: the reader state shared with chrome.lua and marks.lua
local R = { book = book, history = history, data = data }

local function draw_page(extra_mark)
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
R.schedule_save = schedule_save

-- ---------------------------------------------------------------- views

local ReaderView = ui.class(ui.View)

function ReaderView:draw_self()
  if view then draw_page() end
end

local menu_open        -- forward
local function refresh_kind_for_turn()
  if kind == "paged" and (book.kind == "comic" or view.is_pdf == false) and prefs.flash_comics then return "full" end
  return "text"
end

local function show_page(kind_of_refresh)
  draw_page()
  ui.request_refresh(kind_of_refresh or refresh_kind_for_turn())
  schedule_save()
  if kind == "paged" then
    if prefetch_timer then ui.cancel(prefetch_timer) end
    prefetch_timer = ui.after(80, function() prefetch_timer = nil; view:prefetch() end)
  end
end

-- the end of the book / chapter
local function at_end()
  gx.reader.save{ position = view:position(), progress = 1, chapter = chapter_label() or "", finished = true }
  local nxt = gx.reader.next(1)
  if nxt and opts.continue_series and book.kind == "comic" then
    gx.reader.open(nxt.path)
    return
  end
  local buttons = { { label = "Library", on_tap = function() gx.exit() end } }
  local text = "You have finished " .. (book.title or "this book") .. "."
  if nxt and opts.continue_series then
    text = text .. "\n\nNext in " .. (book.series or "the series") .. ": " .. (nxt.number and (nxt.number .. " - ") or "") .. nxt.title
    buttons[#buttons + 1] = { label = "Read next", on_tap = function() gx.reader.open(nxt.path) end }
  else
    buttons[1] = { label = "Stay here" }
    buttons[2] = { label = "Library", on_tap = function() gx.exit() end }
  end
  ui.dialog{ title = "The end", text = text, buttons = buttons }
end

local function at_start()
  local prv = gx.reader.next(-1)
  if prv and opts.continue_series and book.kind == "comic" then
    write_file(data .. "/handoff", prv.path .. "\nend")
    gx.reader.open(prv.path)
    return
  end
  ui.toast("This is the first page")
end

local function turn(dir)
  last_input = gx.uptime()
  local moved
  if dir > 0 then moved = view:next() else moved = view:prev() end
  if moved then show_page()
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
        ui.toast("Tap \"Back\" in the menu to return", 2000)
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
    ui.dialog{ title = "This page", text = "Bookmark it or write a note about it.",
      buttons = { { label = marks.bookmark_here() and "Remove bookmark" or "Bookmark", on_tap = marks.toggle_bookmark },
                  { label = "Note", on_tap = function() marks.add_note("page") end }, { label = "Close" } } }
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
local SPACING_NAMES = { ["100"] = "Tight", ["115"] = "Compact", ["130"] = "Normal", ["150"] = "Relaxed",
                        ["175"] = "Loose", ["200"] = "Double" }
local MARGIN_LIST = { "narrow", "normal", "wide" }

local function text_popover(anchor)
  local families = {}
  for _, f in ipairs(gx.font.families()) do
    if not f.name:find("Mono") then families[#families + 1] = f.name end
  end
  local rows = {
    { label = "Font", get = function() return opts.family end,
      step = function(d) gx.settings.set("reading.font", cycle(families, opts.family, d)) end },
    { label = "Size", get = function() return opts.pt .. " pt" end,
      step = function(d) gx.settings.set("reading.font_size", math.max(5, math.min(24, opts.pt + d))) end },
    { label = "Line spacing", get = function() return SPACING_NAMES[tostring(math.floor(opts.spacing * 100 + 0.5))] or "Normal" end,
      step = function(d) gx.settings.set("reading.line_spacing", cycle(SPACINGS, tostring(math.floor(opts.spacing * 100 + 0.5)), d)) end },
    { label = "Margins", get = function() return (opts.margins:gsub("^%l", string.upper)) end,
      step = function(d) gx.settings.set("reading.margins", cycle(MARGIN_LIST, opts.margins, d)) end },
    { label = "Darkness", get = function() return tostring(opts.darken) end,
      step = function(d) gx.settings.set("reading.font_weight", math.max(0, math.min(4, opts.darken + d))) end },
  }
  local toggles = {
    { label = "Justify", key = "reading.justify", get = function() return opts.justify end },
    { label = "Hyphenation", key = "reading.hyphenation", get = function() return opts.hyphenate end },
    { label = "Publisher styles", key = "reading.publisher_styles", get = function() return opts.publisher end },
    { label = "Dark mode", get = function() return night end, set = function(v) gx.settings.set("reading.night_mode", v) end },
  }
  local RH, VW = 96, 250
  local h = 24 + #rows * RH + #toggles * 84 + 16
  local pop
  pop = ui.popover{
    anchor = anchor, w = 760, h = h,
    draw = function(r)
      local f, fv = ui.font(28, true), ui.font(28)
      for i, row in ipairs(rows) do
        local y = r.y + 24 + (i - 1) * RH
        S.text(r.x + 32, y + 26, row.label, f)
        local v = row.get()
        local xr = r.x + r.w - 32 - 88            -- right arrow
        local a0, a1 = xr - 16 - VW, xr - 16      -- value area
        S.fill(a0, y + 16, VW, 56, ui.WHITE)
        local tw = math.min(fv:width(v), VW)
        S.text_ellipsis(a0 + (VW - tw) // 2, y + 26, v, fv, VW)
      end
      for i, t in ipairs(toggles) do
        local y = r.y + 24 + #rows * RH + (i - 1) * 84
        S.text(r.x + 32, y + 22, t.label, f)
      end
    end,
    views = function(r)
      local vs = {}
      for i, row in ipairs(rows) do
        local y = r.y + 24 + (i - 1) * RH
        local minus = ui.Button{ x = r.x + r.w - 32 - 88 - 16 - VW - 16 - 88, y = y + 8, w = 88, h = 72, label = "‹", style = "outline" }
        local plus = ui.Button{ x = r.x + r.w - 32 - 88, y = y + 8, w = 88, h = 72, label = "›", style = "outline" }
        minus.on_tap = function() row.step(-1) end
        plus.on_tap = function() row.step(1) end
        vs[#vs + 1] = minus
        vs[#vs + 1] = plus
      end
      for i, t in ipairs(toggles) do
        local y = r.y + 24 + #rows * RH + (i - 1) * 84
        local tg = ui.Toggle{ x = r.x + r.w - 32 - 96, y = y + 14, value = t.get() }
        tg.on_change = function(_, v) if t.set then t.set(v) else gx.settings.set(t.key, v) end end
        vs[#vs + 1] = tg
      end
      return vs
    end,
  }
  return pop
end

local function view_popover(anchor)
  local rows = {
    { label = "Page size", get = function() return opts.fit == "width" and "Fit width" or "Whole page" end,
      step = function() gx.settings.set("reading.comic_fit", opts.fit == "width" and "page" or "width") end },
    { label = "Page order", get = function() return opts.rtl and "Right to left" or "Left to right" end,
      step = function() gx.settings.set("reading.comic_direction", opts.rtl and "ltr" or "rtl") end },
  }
  local toggles = {
    { label = "Flash every page (no ghosting)", get = function() return prefs.flash_comics end,
      set = function(v) prefs.flash_comics = v; save_prefs() end },
    { label = "Dark mode", get = function() return night end, set = function(v) gx.settings.set("reading.night_mode", v) end },
  }
  if view.is_pdf then
    table.insert(toggles, 1, { label = "Trim white margins", get = function() return prefs.crop end,
      set = function(v) prefs.crop = v; save_prefs(); opts.crop = v; view:set_opts(opts); ui.redraw_all("full") end })
  end
  local h = 24 + #rows * 96 + #toggles * 84 + 16
  ui.popover{
    anchor = anchor, w = 760, h = h,
    draw = function(r)
      local f, fv = ui.font(28, true), ui.font(28)
      for i, row in ipairs(rows) do
        local y = r.y + 24 + (i - 1) * 96
        S.text(r.x + 32, y + 26, row.label, f)
        S.text(r.x + 300, y + 26, row.get(), fv, ui.DARK)
      end
      for i, t in ipairs(toggles) do
        S.text(r.x + 32, r.y + 24 + #rows * 96 + (i - 1) * 84 + 22, t.label, f)
      end
    end,
    views = function(r)
      local vs = {}
      for i, row in ipairs(rows) do
        local b = ui.Button{ x = r.x + r.w - 32 - 180, y = r.y + 24 + (i - 1) * 96 + 8, w = 180, h = 72, label = "Change", style = "outline" }
        b.on_tap = function() row.step() end
        vs[#vs + 1] = b
      end
      for i, t in ipairs(toggles) do
        local tg = ui.Toggle{ x = r.x + r.w - 32 - 96, y = r.y + 24 + #rows * 96 + (i - 1) * 84 + 14, value = t.get() }
        tg.on_change = function(_, v) t.set(v) end
        vs[#vs + 1] = tg
      end
      return vs
    end,
  }
end

menu_open = function()
  local TOP1, TOP2, BOT = 104, 112, 270
  local TOP = TOP1 + TOP2
  local ov = { x = 0, y = 0, w = W, h = H, kind = "popover" }
  local ft, fs = ui.font(30, true), ui.font(24)
  local slider_label
  local is_series = book.series ~= nil
  local function bottom_text()
    if slider_label then return slider_label end
    local p, n = view:book_pages()
    if kind == "paged" then return string.format("Page %d of %d", p, n) end
    if p then return string.format("Page %d of %d  ·  %d%%", p, n, math.floor(view:progress() * 100 + 0.5)) end
    return string.format("%d%% read", math.floor(view:progress() * 100 + 0.5))
  end
  local views = {}
  -- row 1: title · clock, Wi-Fi, light, battery · Back
  local back = ui.Button{ x = W - 24 - 168, y = 14, w = 168, h = TOP1 - 28, label = "Back", icon = ui.icon("back", 30),
                          style = "filled", font = ui.font(28, true) }
  back.on_tap = function() ui.close_overlay(ov); save_now(); gx.exit() end
  local status = ui.StatusCluster{ x = W // 2 - 60, y = 4, w = W // 2 + 60 - 24 - 168 - 24, h = TOP1 - 8,
                                   items = { "clock", "wifi", "light", "battery" } }
  -- row 2: tools
  local tools = {}
  local function tool(label, icon, fn)
    tools[#tools + 1] = { label = label, icon = icon, fn = fn }
  end
  tool("Contents", "contents", function() ui.close_overlay(ov); Contents() end)
  tool("Notes", "note", function() ui.close_overlay(ov); marks.notes_screen() end)
  local bm = marks.bookmark_here()
  tool(bm and "Marked" or "Bookmark", bm and "bookmark" or "bookmark_outline", function()
    marks.toggle_bookmark(); ui.close_overlay(ov) end)
  tool(kind == "reflow" and "Text" or "View", "text", function(b)
    if kind == "reflow" then text_popover({ x = b.x, y = b.y, w = b.w, h = b.h })
    else view_popover({ x = b.x, y = b.y, w = b.w, h = b.h }) end
  end)
  tool("Look up", "dictionary", function() ui.close_overlay(ov); marks.search() end)
  local tw = (W - 48 - (#tools - 1) * 12) // #tools
  for i, t in ipairs(tools) do
    local b = ui.Button{ x = 24 + (i - 1) * (tw + 12), y = TOP1 + 8, w = tw, h = TOP2 - 22, label = t.label,
                         icon = ui.icon(t.icon, 34), font = ui.font(24, true), radius = 14 }
    b.on_tap = function() t.fn(b) end
    views[#views + 1] = b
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
    S.text_ellipsis(28, (TOP1 - ft:height()) // 2, title, ft, status.x - 40)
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
    if kind == "paged" then slider_label = string.format("Page %d of %d", v, view.n)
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
  -- bottom buttons: previous / next chapter (or series entry), back
  local bw = (W - 48 - 2 * 16) // 3
  local prevb = ui.Button{ x = 24, y = H - 112, w = bw, h = 88, label = "‹ Previous", style = "outline" }
  local backb = ui.Button{ x = 24 + bw + 16, y = H - 112, w = bw, h = 88, label = "Go back", style = "outline" }
  local nextb = ui.Button{ x = 24 + 2 * (bw + 16), y = H - 112, w = bw, h = 88, label = "Next ›", style = "outline" }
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
        gx.reader.open(entry.path)
      end
      return false
    end
  end
  prevb.on_tap = function()
    if jump_chapter(-1) then draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
    elseif kind == "paged" and not gx.reader.next(-1) then ui.toast(is_series and "This is the first chapter" or "No previous chapter") end
  end
  nextb.on_tap = function()
    if jump_chapter(1) then draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
    elseif kind == "paged" and not gx.reader.next(1) then ui.toast(is_series and "This is the last chapter" or "No next chapter") end
  end
  backb.on_tap = function()
    local pos = table.remove(history)
    if pos then view:goto_position(pos); draw_page(); ov.draw(); ui.request_refresh("text"); schedule_save()
    else ui.toast("Nothing to go back to") end
  end
  if kind == "paged" then
    prevb.label = book.kind == "comic" and "‹ Prev. chapter" or "‹ Previous"
    nextb.label = book.kind == "comic" and "Next chapter ›" or "Next ›"
  end
  views[#views + 1] = prevb
  views[#views + 1] = backb
  views[#views + 1] = nextb
  ov.views = views
  function ov.on_tap(x, y)
    if y < TOP or y > H - BOT then return true end
    return false                  -- tap on the page: close the menu
  end
  ov.on_close = function() end
  R.menu = ov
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
        for p = 1, view.n, math.max(1, view.n // 50) do items[#items + 1] = { title = "Page " .. p, page = p, level = 0, current = p == view.cur } end
      end
    elseif t == "series" then
      local s = book.series and gx.books.series_of(book.path)
      for _, b in ipairs(s and s.books or {}) do
        local status = ""
        items[#items + 1] = { title = (b.number and (b.number .. " · ") or "") .. b.title, sub = status ..
          (b.status == "reading" and string.format("%d%% read", math.floor(b.progress * 100)) or b.status == "finished" and "Finished" or "Unread"),
          level = 0, current = b.path == book.path, path = b.path }
      end
    end
    return items
  end
  local tabs = { { id = "contents", label = "Contents" } }
  if book.series then tabs[#tabs + 1] = { id = "series", label = book.kind == "comic" and "Chapters" or "Series" } end
  tabs[#tabs + 1] = { id = "notes", label = "Notes" }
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
        if it.path ~= book.path then save_now(); gx.reader.open(it.path) end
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
    ui.dialog{ title = it.title, text = "Favourite chapters and chapter notes appear in Notes (here and in the Notes app).",
      buttons = { { label = "Favourite", on_tap = function() marks.favorite_chapter(it.toc) end },
                  { label = "Add note", on_tap = function()
                      history[#history + 1] = view:position()
                      if it.toc.spine then view:goto_spine(it.toc.spine, it.toc.anchor) end
                      ui.set_root(root)
                      marks.add_note("chapter") end },
                  { label = "Close" } } }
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
    S.text(60, 200, "Cannot open this book", ui.font(40, true))
    S.text_wrap(60, 290, book and book.title or "", ui.font(28, true), W - 120, 3, 2)
    S.text_wrap(60, 420, msg or "", ui.font(28), W - 120, 12, 4, ui.DARK)
  end
  v:add(Msg{ x = 0, y = 0, w = W, h = H - 200 })
  local b = v:add(ui.Button{ x = 60, y = H - 200, w = W - 120, h = 100, label = "Back to the library", style = "filled" })
  b.on_tap = function() gx.exit() end
  ui.run{ root = v }
end

if not book or not book.path or book.path == "" then
  fatal("Lectern is a reading manager: open a book from your library.")
  return
end

hash = str_hash(book.path)
R.hash = hash
opts = full_opts()
night = opts.night

-- splash while the first chapter is laid out
S.clear(ui.WHITE)
local ft = ui.font(40, true)
S.text_wrap(80, H // 2 - 120, book.title or "", ft, W - 160, 3, 4)
S.text(80, H // 2 + 60, "Opening…", ui.font(28), ui.DARK)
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

root = ReaderView{ x = 0, y = 0, w = W, h = H }
R.view, R.kind, R.opts, R.night, R.root = view, kind, opts, night, root
marks.init(R)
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
  on_quit = function() save_now() end,
  on_pause = function() save_now() end,
  on_sleep = function() save_now() end,
}
save_now()
