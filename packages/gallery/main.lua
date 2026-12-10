--[[
Gallery - the pictures on the card (opens = image: PNG, JPEG, WebP, BMP,
TGA, PSD, PNM, QOI, ...; animated GIFs are left out on purpose: E Ink cannot
show animation).

  albums    every folder that holds pictures (Pictures, Downloads, Sketches,
            your own folders), newest first, plus "All pictures"
  grid      thumbnails, a page at a time (cached in ~/.cache)
  viewer    whole picture fitted to the screen; tap the sides for the
            previous / next one, the middle for the tools: zoom (2x, 4x:
            swipe to move around), rotate, details, delete

Started by the file manager with a picture's path: opens it in the viewer
with the other pictures of its folder.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 30
local HOME = gx.paths and gx.paths.home or "/home/reader"
local CACHE = "/home/reader/.cache/org.glyphex.gallery"
local THUMB = 320

local EXT = { png = 1, jpg = 1, jpeg = 1, jpe = 1, jfif = 1, bmp = 1, dib = 1, tga = 1, psd = 1, pnm = 1, pgm = 1,
              ppm = 1, pbm = 1, pic = 1, webp = 1, qoi = 1 }
local SKIP = { [".local"] = 1, [".cache"] = 1, [".config"] = 1, Apps = 1, Homes = 1, Readers = 1, Fonts = 1, Dictionaries = 1 }

local function is_picture(name)
  local e = name:match("%.([^%.]+)$")
  return e and EXT[e:lower()] ~= nil
end
local function base(p) return p:match("([^/]+)$") or p end
local function dir_of(p) return p:match("^(.*)/[^/]+$") or "/" end

-- ---------------------------------------------------------------- scanning

local function scan(dir, depth, albums)
  if depth > 6 then return end
  local list = gx.files.list(dir)
  if not list then return end
  local pics = {}
  for _, e in ipairs(list) do
    if e.dir then
      if not SKIP[e.name] and e.name:sub(1, 1) ~= "." then scan(dir .. "/" .. e.name, depth + 1, albums) end
    elseif is_picture(e.name) and e.size > 0 then
      pics[#pics + 1] = { path = dir .. "/" .. e.name, name = e.name, size = e.size, mtime = e.mtime }
    end
  end
  if #pics > 0 then
    table.sort(pics, function(a, b) return a.mtime > b.mtime end)
    albums[#albums + 1] = { dir = dir, name = dir == HOME and "Home" or base(dir), pics = pics, mtime = pics[1].mtime }
  end
end

local function folder_pictures(dir)
  local pics = {}
  for _, e in ipairs(gx.files.list(dir) or {}) do
    if not e.dir and is_picture(e.name) then
      pics[#pics + 1] = { path = dir .. "/" .. e.name, name = e.name, size = e.size, mtime = e.mtime }
    end
  end
  table.sort(pics, function(a, b) return a.name:lower() < b.name:lower() end)
  return pics
end

-- ---------------------------------------------------------------- thumbnails

local function hash(s)
  local h1, h2 = 5381, 52711
  for i = 1, #s do
    local c = s:byte(i)
    h1 = (h1 * 33 + c) % 4294967296
    h2 = (h2 * 31 + c) % 4294967296
  end
  return string.format("%08x%08x", h1, h2)
end

local thumbs = {}            -- path -> image (this session)
local function thumb(pic)
  local t = thumbs[pic.path]
  if t ~= nil then return t or nil end
  local file = CACHE .. "/" .. hash(pic.path .. "|" .. pic.size .. "|" .. pic.mtime) .. ".png"
  local img = gx.fs.stat(file) and gx.image.load(file)
  if not img then
    local full = gx.image.load(pic.path)
    if full then
      img = full:fit(THUMB, THUMB)
      gx.fs.mkdir(CACHE)
      img:save(file)
    end
  end
  thumbs[pic.path] = img or false
  return img
end

-- ---------------------------------------------------------------- viewer

local function viewer(pics, index, exit_on_back)
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local st = { i = index, img = nil, err = nil, zoom = 1, px = 0.5, py = 0.5, rot = 0, tools = false }

  local function load()
    local pic = pics[st.i]
    st.img, st.err = nil, nil
    local img, err = gx.image.load(pic.path)
    if img and st.rot ~= 0 then img = img:rotate(st.rot) end
    st.img, st.err = img, err
    st.zoom, st.px, st.py = 1, 0.5, 0.5
  end

  local View = ui.class(ui.View)
  function View:draw_self()
    S.fill(0, 0, W, H, ui.WHITE)
    local pic = pics[st.i]
    if not st.img then
      local f = ui.font(28)
      local t = "Cannot show this picture: " .. tostring(st.err or "?")
      S.text_wrap(M, H // 2 - 40, t, f, W - 2 * M, 3, 4, ui.DARK)
    else
      local iw, ih = st.img:width(), st.img:height()
      local scale = math.min(W / iw, H / ih)
      if scale > 1 and st.zoom == 1 then scale = math.min(scale, 3) end
      scale = scale * st.zoom
      local dw, dh = math.max(1, math.floor(iw * scale)), math.max(1, math.floor(ih * scale))
      if st.zoom == 1 then
        local im = (dw ~= iw or dh ~= ih) and st.img:scale(dw, dh) or st.img
        S.image(im, (W - dw) // 2, (H - dh) // 2)
      else
        -- crop the visible part from the source, then scale it to the screen
        local vw, vh = math.min(iw, math.floor(W / scale)), math.min(ih, math.floor(H / scale))
        local cx = math.floor(st.px * iw - vw / 2)
        local cy = math.floor(st.py * ih - vh / 2)
        cx = math.max(0, math.min(iw - vw, cx))
        cy = math.max(0, math.min(ih - vh, cy))
        local part = st.img:crop(cx, cy, vw, vh)
        if part then
          local sw, sh = math.floor(vw * scale), math.floor(vh * scale)
          local im = part:scale(sw, sh)
          S.image(im, (W - sw) // 2, (H - sh) // 2)
        end
      end
    end
    if st.tools then
      S.fill(0, 0, W, 112, ui.WHITE)
      S.fill(0, 110, W, 2, ui.BLACK)
      ui.draw_icon("back", 8, 14, 92, 84, 52, ui.BLACK)
      local f, fs = ui.font(30, true), ui.font(22)
      S.text_ellipsis(110, 16, pic.name, f, W - 110 - 30)
      local sub = string.format("%d of %d", st.i, #pics)
      if st.img then sub = sub .. string.format("  ·  %d × %d", st.img:width(), st.img:height()) end
      S.text_ellipsis(110, 22 + f:height(), sub .. "  ·  " .. ui.size_text(pic.size), fs, W - 140, ui.DARK)
      S.fill(0, H - 120, W, 120, ui.WHITE)
      S.fill(0, H - 120, W, 2, ui.BLACK)
      local labels = { st.zoom == 1 and "Zoom 2×" or st.zoom == 2 and "Zoom 4×" or "Fit", "Rotate", "Details", "Delete" }
      local bw = (W - 2 * M - 3 * 16) // 4
      st.buttons = {}
      for k, l in ipairs(labels) do
        local x = M + (k - 1) * (bw + 16)
        S.rrect_outline(x, H - 98, bw, 76, 38, 2, ui.BLACK)
        local fb = ui.font(26, true)
        S.text(x + (bw - fb:width(l)) // 2, H - 98 + (76 - fb:height()) // 2, l, fb)
        st.buttons[k] = { x = x, w = bw }
      end
    end
  end

  local function show(kind) scr:redraw(kind or "full") end
  local function go(d)
    local n = st.i + d
    if n < 1 or n > #pics then ui.toast(d > 0 and "Last picture" or "First picture", 900) return end
    st.i = n
    st.rot = 0
    load()
    show("full")
  end

  local delete_current
  function View:on_tap(x, y)
    if st.tools then
      if y < 112 then
        if x < 300 then if exit_on_back then gx.exit() else ui.pop_screen() end end
        return
      end
      if y > H - 120 then
        for k, b in ipairs(st.buttons or {}) do
          if x >= b.x and x < b.x + b.w then
            if k == 1 then st.zoom = st.zoom == 1 and 2 or st.zoom == 2 and 4 or 1; st.px, st.py = 0.5, 0.5; show("full")
            elseif k == 2 then st.rot = (st.rot + 90) % 360; load(); show("full")
            elseif k == 3 then
              local pic = pics[st.i]
              ui.dialog{ title = pic.name, text = "Folder: " .. dir_of(pic.path) .. "\nSize: " .. ui.size_text(pic.size) ..
                (st.img and string.format("\nPixels: %d × %d", st.img:width(), st.img:height()) or ""), buttons = { { label = "Close" } } }
            elseif k == 4 then delete_current() end
            return
          end
        end
        return
      end
    end
    if st.zoom > 1 and x > W // 3 and x < 2 * W // 3 then st.tools = not st.tools; show("text") return end
    if x < W // 4 then go(-1) elseif x > 3 * W // 4 then go(1) else st.tools = not st.tools; show("text") end
  end
  function View:on_swipe(d)
    if st.zoom > 1 then
      local step = 0.5 / st.zoom
      if d == "left" then st.px = math.min(1, st.px + step) elseif d == "right" then st.px = math.max(0, st.px - step)
      elseif d == "up" then st.py = math.min(1, st.py + step) elseif d == "down" then st.py = math.max(0, st.py - step) end
      show("text")
      return
    end
    if d == "left" then go(1) elseif d == "right" then go(-1) end
  end

  function delete_current()
    local pic = pics[st.i]
    ui.confirm{ title = "Delete “" .. pic.name .. "”?", text = "The picture is deleted from the SD card.", ok = "Delete", on_ok = function()
      if not gx.fs.remove(pic.path) then ui.toast("Could not delete") return end
      table.remove(pics, st.i)
      if #pics == 0 then if exit_on_back then gx.exit() else ui.pop_screen() end return end
      st.i = math.min(st.i, #pics)
      load()
      show("full")
    end }
  end

  scr:add(View{ x = 0, y = 0, w = W, h = H })
  load()
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- grid of an album

local function grid(album)
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = album.name, subtitle = #album.pics .. " picture" .. (#album.pics == 1 and "" or "s") ..
    (album.dir and ("  ·  " .. album.dir) or "") })
  local cols = 3
  local cell = W // cols
  local pager = scr:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, item_h = cell, cols = cols, items = album.pics, footer = true,
    draw_item = function(p, pic, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local t = thumb(pic)
      local pad = 10
      if t then
        local tw, th = t:width(), t:height()
        local s = math.min((w - 2 * pad) / tw, (h - 2 * pad) / th, 1)
        local im = s < 1 and t:scale(math.max(1, math.floor(tw * s)), math.max(1, math.floor(th * s))) or t
        S.image(im, x + (w - im:width()) // 2, y + (h - im:height()) // 2)
      else
        S.rrect_outline(x + pad, y + pad, w - 2 * pad, h - 2 * pad, 8, 2, ui.LIGHT)
        local f = ui.font(20)
        S.text_ellipsis(x + 20, y + h // 2 - 10, pic.name, f, w - 40, ui.GRAY)
      end
    end })
  pager.on_item = function(p, pic, index) viewer(album.pics, index) end
  function scr:on_swipe(d) if d == "left" then pager:flip(1) elseif d == "right" then pager:flip(-1) end end
  ui.push_screen(scr)
end

-- ---------------------------------------------------------------- albums

local albums = {}
local root, albums_pager

local function rescan()
  albums = {}
  gx.fs.mkdir(HOME .. "/Pictures")
  scan(HOME, 0, albums)
  table.sort(albums, function(a, b) return a.mtime > b.mtime end)
  local all = {}
  for _, a in ipairs(albums) do for _, p in ipairs(a.pics) do all[#all + 1] = p end end
  table.sort(all, function(a, b) return a.mtime > b.mtime end)
  if #albums > 1 then table.insert(albums, 1, { name = "All pictures", pics = all, mtime = all[1] and all[1].mtime or 0 }) end
end

local arg = gx.package.arg or ""
if arg ~= "" and not arg:match("^pick") and gx.fs.stat(arg) then
  -- opened with a file: the viewer, with the folder's other pictures
  local pics = folder_pictures(dir_of(arg))
  local idx = 1
  for k, p in ipairs(pics) do if p.path == arg then idx = k end end
  if #pics == 0 then pics = { { path = arg, name = base(arg), size = (gx.fs.stat(arg) or {}).size or 0, mtime = 0 } } end
  root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  ui.after(5, function() viewer(pics, idx, true) end)
  ui.run{ root = root }
  return
end

rescan()
root = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
local header = root:add(ui.Header{ title = "Gallery", back = function() gx.exit() end, actions = {
  { icon = "refresh", fn = function() thumbs = {}; rescan(); albums_pager:set_items(albums); root:redraw("full") end } } })
local Empty = ui.class(ui.View)
function Empty:draw_self()
  if #albums > 0 then return end
  S.text_wrap(M + 20, 400, "No pictures yet. Put pictures in the Pictures folder (with a computer, FTP, or the Browser's downloads) " ..
    "and they appear here.", ui.font(28), W - 2 * M - 40, 6, 4, ui.DARK)
end
root:add(Empty{ x = 0, y = 112, w = W, h = 600 })
albums_pager = root:add(ui.Pager{ x = 0, y = 112, w = W, h = H - 112, item_h = 360, cols = 2, items = albums, footer = true,
  draw_item = function(p, a, x, y, w, h)
    S.fill(x, y, w, h, ui.WHITE)
    local t = a.pics[1] and thumb(a.pics[1])
    local box = h - 90
    if t then
      local s = math.min((w - 40) / t:width(), box / t:height(), 1)
      local im = s < 1 and t:scale(math.max(1, math.floor(t:width() * s)), math.max(1, math.floor(t:height() * s))) or t
      S.image(im, x + (w - im:width()) // 2, y + 16 + (box - im:height()) // 2)
    end
    local f, fs = ui.font(28, true), ui.font(22)
    S.text_ellipsis(x + 24, y + h - 74, a.name, f, w - 48)
    S.text_ellipsis(x + 24, y + h - 74 + f:height() + 2, #a.pics .. " picture" .. (#a.pics == 1 and "" or "s"), fs, w - 48, ui.DARK)
  end })
albums_pager.on_item = function(p, a) grid(a) end

ui.run{
  root = root,
  on_swipe = function(d) if d == "left" then albums_pager:flip(1) elseif d == "right" then albums_pager:flip(-1) end end,
  on_library = function() rescan(); albums_pager:set_items(albums); root:redraw("full") end,
}
