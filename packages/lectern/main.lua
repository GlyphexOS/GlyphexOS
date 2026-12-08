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
right-to-left swap the sides. Long-press the top-right corner to bookmark.
See docs/sdk/lectern.md.
]]

local ui = require("ui")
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

-- Lectern's own per-device preferences (not system settings)
local prefs = { flash_comics = true, crop = true }
local function load_prefs()
  local s = read_file(data .. "/prefs.lua")
  if s then
    local ok, t = pcall(load("return " .. s, "prefs", "t", {}))
    if ok and type(t) == "table" then for k, v in pairs(t) do prefs[k] = v end end
  end
end
local function save_prefs()
  local parts = {}
  for k, v in pairs(prefs) do parts[#parts + 1] = string.format("%s = %s", k, tostring(v)) end
  write_file(data .. "/prefs.lua", "{ " .. table.concat(parts, ", ") .. " }")
end

local function read_opts()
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

local function draw_chrome()
  if kind ~= "reflow" then return end
  local fg = night and 200 or ui.DARK
  local f = ui.font(24)
  local title = view:chapter_title()
  if title and title ~= "" then
    local tw = math.min(f:width(title), W - 200)
    S.text_ellipsis((W - tw) // 2, 26, title, f, W - 200, fg)
  end
  if opts.show_progress then
    local y = H - 52
    local cp, cn = view:chapter_pages()
    local left = cn - cp
    local ltxt = left == 0 and "Last page in chapter" or left == 1 and "1 page left in chapter"
                 or (left .. " pages left in chapter")
    S.text(view.x0, y, ltxt, f, fg)
    local bp, bn = view:book_pages()
    local rtxt
    if bp then rtxt = string.format("%d of %d", bp, bn)
    else rtxt = string.format("%d%%", math.floor(view:progress() * 100 + 0.5)) end
    S.text(W - view.x0 - f:width(rtxt), y, rtxt, f, fg)
  end
end

local function is_bookmarked()
  if not view then return false end
  local s = read_file(data .. "/bookmarks-" .. hash .. ".txt") or ""
  return s:find(view:position(), 1, true) ~= nil
end

local function draw_page()
  view:draw(night)
  draw_chrome()
  if is_bookmarked() then
    local x = W - 70
    S.fill(x, 0, 36, 56, night and 255 or 0)
    S.triangle(x, 56, x + 36, 56, x + 18, 40, night and 0 or 255)
  end
end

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
  if x > W - 160 and y < 160 then
    local path = data .. "/bookmarks-" .. hash .. ".txt"
    local s = read_file(path) or ""
    local pos = view:position()
    if s:find(pos, 1, true) then
      local out = {}
      for line in s:gmatch("[^\n]+") do if not line:find(pos, 1, true) then out[#out + 1] = line end end
      write_file(path, table.concat(out, "\n") .. (#out > 0 and "\n" or ""))
      ui.toast("Bookmark removed")
    else
      local p = view:book_pages()
      local label = (chapter_label() or "") .. (p and (" - page " .. p) or string.format(" - %d%%", math.floor(view:progress() * 100)))
      write_file(path, s .. pos .. "\t" .. label .. "\n")
      ui.toast("Bookmarked")
    end
    draw_page()
    ui.request_refresh("fast")
  end
end

-- ---------------------------------------------------------------- relayout

local function apply_settings()
  local new = read_opts()
  local changed = false
  for k, v in pairs(new) do if opts[k] ~= v then changed = true end end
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

local function light_popover(anchor)
  local L = gx.light.get()
  ui.popover{
    anchor = anchor, w = 620, h = 400,
    draw = function(r)
      local f = ui.font(28, true)
      S.text(r.x + 32, r.y + 28, "Brightness", f)
      S.text(r.x + 32, r.y + 178, "Color temperature", f)
      S.text(r.x + 32, r.y + 320, "Light", f)
    end,
    views = function(r)
      local b = ui.Slider{ x = r.x + 20, y = r.y + 70, w = r.w - 40, min = 1, max = 100, value = L.brightness }
      b.on_preview = function(_, v) gx.light.preview(v) end
      b.on_change = function(_, v) gx.light.set{ brightness = v, on = true } end
      local w = ui.Slider{ x = r.x + 20, y = r.y + 220, w = r.w - 40, min = 0, max = 100, value = L.warmth }
      w.on_preview = function(_, v) gx.light.preview(gx.light.get().brightness, v) end
      w.on_change = function(_, v) gx.light.set{ warmth = v, on = true } end
      local t = ui.Toggle{ x = r.x + r.w - 130, y = r.y + 312, value = L.on }
      t.on_change = function(_, v) gx.light.set{ on = v } end
      return { b, w, t }
    end,
  }
end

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
  local TOP, BOT = 120, 270
  local ov = { x = 0, y = 0, w = W, h = H, kind = "popover" }
  local fa, ft, fs = ui.font(48, true), ui.font(30, true), ui.font(24)
  local slider_label
  local is_series = book.series ~= nil
  local function bottom_text()
    if slider_label then return slider_label end
    local p, n = view:book_pages()
    if kind == "paged" then return string.format("Page %d of %d", p, n) end
    if p then return string.format("Page %d of %d  ·  %d%%", p, n, math.floor(view:progress() * 100 + 0.5)) end
    return string.format("%d%% read", math.floor(view:progress() * 100 + 0.5))
  end
  function ov.draw()
    -- top bar
    S.fill(0, 0, W, TOP, ui.WHITE)
    S.fill(0, TOP - 3, W, 3, ui.BLACK)
    S.text(28, (TOP - fa:height()) // 2, "‹", fa)
    local title = book.title or ""
    if book.kind == "comic" and book.series then title = book.series .. (book.number and (" · " .. book.number) or "")
    elseif book.number then title = book.number .. " · " .. title end
    S.text_ellipsis(84, (TOP - ft:height()) // 2, title, ft, W - 84 - 420)
    -- bottom bar
    S.fill(0, H - BOT, W, BOT, ui.WHITE)
    S.fill(0, H - BOT, W, 3, ui.BLACK)
    local ch = chapter_label()
    S.text_ellipsis(40, H - BOT + 24, ch or (book.series or ""), fs, W - 80, ui.DARK)
    local bt = bottom_text()
    S.text(W - 40 - ft:width(bt), H - BOT + 22, bt, ft)
    for _, v in ipairs(ov.views) do v:draw() end
  end
  local views = {}
  local back = ui.Button{ x = 0, y = 0, w = 84, h = TOP - 4, label = "", style = "flat" }
  back.on_tap = function() ui.close_overlay(ov); save_now(); gx.exit() end
  views[#views + 1] = back
  local bx = W - 24
  local function topbtn(label, w)
    bx = bx - w
    local b = ui.Button{ x = bx, y = 14, w = w, h = TOP - 32, label = label, style = "outline" }
    bx = bx - 12
    views[#views + 1] = b
    return b
  end
  local light = topbtn("Light", 120)
  light.on_tap = function() light_popover({ x = light.x, y = light.y, w = light.w, h = light.h }) end
  local aa = topbtn(kind == "reflow" and "Aa" or "View", kind == "reflow" and 96 or 120)
  aa.on_tap = function()
    if kind == "reflow" then text_popover({ x = aa.x, y = aa.y, w = aa.w, h = aa.h })
    else view_popover({ x = aa.x, y = aa.y, w = aa.w, h = aa.h }) end
  end
  local toc = topbtn("Contents", 180)
  toc.on_tap = function() ui.close_overlay(ov); Contents() end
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
        -- go to the start of the current chapter first, unless already there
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
      -- no TOC: by spine item
      local ok = view:goto_spine(view.cur.spine + d)
      return ok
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
    else
      local s = read_file(data .. "/bookmarks-" .. hash .. ".txt") or ""
      for line in s:gmatch("[^\n]+") do
        local pos, label = line:match("^([^\t]*)\t?(.*)$")
        items[#items + 1] = { title = label ~= "" and label or pos, level = 0, pos = pos }
      end
    end
    return items
  end
  local tabs = { { id = "contents", label = "Contents" } }
  if book.series then tabs[#tabs + 1] = { id = "series", label = book.kind == "comic" and "Chapters" or "Series" } end
  tabs[#tabs + 1] = { id = "bookmarks", label = "Bookmarks" }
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
load_prefs()
opts = read_opts()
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
local ok_pos = pcall(function()
  if start_at == "end" then view:goto_end()
  elseif start_at == "start" then view:goto_start()
  elseif state and state.position ~= "" and state.status ~= "finished" then view:goto_position(state.position)
  else view:goto_start() end
end)
if not ok_pos then view:goto_start() end

if book.kind == "comic" and book.series and book.number and not start_at then
  ui.after(50, function() ui.toast(book.number, 1400) end)
end

root = ReaderView{ x = 0, y = 0, w = W, h = H }

-- background: count the pages of the whole book while the reader is idle
local counter
counter = ui.every(700, function()
  if gx.uptime() - last_input < 2500 then return end
  if ui.top_overlay() then return end
  local done = view:count_step()
  if done then
    ui.cancel(counter)
    save_counts()
    if kind == "reflow" and opts.show_progress then
      -- update the footer only
      local fy = H - 60
      S.fill(0, fy, W, 60, night and 0 or 255)
      draw_chrome()
      ui.request_refresh("text")
    end
  end
end)

ui.run{
  root = root,
  on_setting = function(ev)
    if ev.key and (ev.key:find("^reading%.") or ev.key == "time.24h") then
      if relayout_timer then ui.cancel(relayout_timer) end
      relayout_timer = ui.after(150, function() relayout_timer = nil; apply_settings() end)
    end
  end,
  on_quit = function() save_now() end,
  on_pause = function() save_now() end,
  on_sleep = function() save_now() end,
}
save_now()
