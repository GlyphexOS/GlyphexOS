--[[
GlyphexOS UI toolkit: "What's new" and notices from GlyphexOS (loaded by
ui.lua; use it through `ui`).

  ui.whats_new{ from=, to=, only=, on_close=fn }
      a whole screen: the version the reader runs now, then the release
      notes of every version after `from` up to `to`, newest first, page by
      page (/usr/share/glyphex/release-notes/<version>.md, shipped with the
      system). Swipe or tap the arrows to turn pages.
  ui.check_whats_new()
      shows it once after GlyphexOS was updated (gx.update.whats_new) and
      marks it as seen. Home managers call it when their first screen is up.
  ui.show_notices()
      important and urgent notices from GlyphexOS that wait for the user
      (gx.update.notices): one card at a time; OK removes it for good.
]]

local ui = package.loaded.ui
local S = gx.screen
local M = 48
local NOTES = "/usr/share/glyphex/release-notes"

-- ---------------------------------------------------------------- release notes

local function versions_between(from, to)
  local list = {}
  for _, e in ipairs(gx.fs.list(NOTES) or {}) do
    local v = e.name:match("^(.+)%.md$")
    if v and gx.update.compare(v, to) <= 0 and (from == "" or from == nil or gx.update.compare(v, from) > 0) then
      list[#list + 1] = v
    end
  end
  table.sort(list, function(a, b) return gx.update.compare(a, b) > 0 end)
  if #list == 0 then list = { to } end
  return list
end

local function plain(s)
  s = s:gsub("%*%*(.-)%*%*", "%1"):gsub("`(.-)`", "%1"):gsub("%[(.-)%]%((.-)%)", "%1")
  return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

-- Markdown, the small part release notes use: "# title", "## heading",
-- "- item" (continued by indented lines), paragraphs, <!-- comments -->.
local function blocks_of(text, version)
  local out = {}
  text = (text or ""):gsub("<!%-%-.-%-%->", "")
  local para
  local function flush()
    if para then out[#out + 1] = para; para = nil end
  end
  for line in (text .. "\n"):gmatch("([^\n]*)\n") do
    local h1 = line:match("^#%s+(.+)")
    local h2 = line:match("^##+%s+(.+)")
    local item = line:match("^%s*[-*]%s+(.+)")
    if h2 then flush(); out[#out + 1] = { kind = "h2", text = plain(h2) }
    elseif h1 then flush(); out[#out + 1] = { kind = "h1", text = plain(h1) }
    elseif item then flush(); para = { kind = "item", text = plain(item) }
    elseif line:match("^%s*$") then flush()
    elseif para then para.text = para.text .. " " .. plain(line)
    else para = { kind = "p", text = plain(line) } end
  end
  flush()
  if #out == 0 then out[1] = { kind = "p", text = trf("GlyphexOS %s.", version) } end
  return out
end

-- ---------------------------------------------------------------- the screen

function ui.whats_new(o)
  local W, H = ui.W, ui.H
  local info = gx.system.info()
  local to = o.to or info.version
  local from = o.from or ""
  local HEAD = 300
  local FOOT = 120
  local body_h = H - HEAD - FOOT
  local fh1, fh2, fp = ui.font(34, true), ui.font(30, true), ui.font(27)
  local tw = W - 2 * M

  -- lay every block out once, then cut into pages
  local items = {}
  for _, v in ipairs(o.only and { to } or versions_between(from, to)) do
    local text = gx.fs.read(NOTES .. "/" .. v .. ".md")
    local bl = blocks_of(text, v)
    for _, b in ipairs(bl) do b.version = v end
    -- the version's own title: "GlyphexOS 0.8.0 "keel"" -> a header line per version
    if bl[1] and bl[1].kind == "h1" then bl[1].kind = "version" else table.insert(bl, 1, { kind = "version", text = trf("GlyphexOS %s", v) }) end
    for _, b in ipairs(bl) do items[#items + 1] = b end
  end
  local function height(b)
    if b.kind == "version" then return fh1:height() + 34 end
    if b.kind == "h1" or b.kind == "h2" then return fh2:height() + 26 end
    local w = b.kind == "item" and tw - 44 or tw
    return fp:lines(b.text, w, 40) * (fp:height() + 6) + (b.kind == "item" and 14 or 22)
  end
  local pages, cur, used = {}, {}, 0
  for i, b in ipairs(items) do
    local h = math.min(height(b), body_h - 20)
    -- a heading never ends a page
    local nexth = (b.kind ~= "p" and b.kind ~= "item" and items[i + 1]) and math.min(height(items[i + 1]), body_h // 2) or 0
    if #cur > 0 and used + h + nexth > body_h - 20 then pages[#pages + 1] = cur; cur, used = {}, 0 end
    cur[#cur + 1] = b
    used = used + h
  end
  if #cur > 0 then pages[#pages + 1] = cur end
  if #pages == 0 then pages[1] = {} end
  local page = 1

  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(0, self.y, W, self.h, ui.WHITE)
    local y = self.y + 36
    local tag = from ~= "" and "UPDATED" or tr("WHAT'S NEW")
    local ft = ui.font(22, true)
    local pw = ft:width(tag) + 36
    S.rrect(M, y, pw, 42, 21, ui.BLACK)
    S.text(M + 18, y + (42 - ft:height()) // 2, tag, ft, ui.WHITE)
    y = y + 66
    local big = ui.font(56, true)
    local title = trf("GlyphexOS %s", to)
    S.text(M, y, title, big)
    if info.codename and info.codename ~= "" and to == info.version then
      S.text(M + big:width(title) + 22, y + big:height() - ui.font(34):height() - 4, "“" .. info.codename .. "”", ui.font(34), ui.DARK)
    end
    y = y + big:height() + 14
    local sub = from ~= "" and (trf("You are on the newest version, updated from %s. Your books, apps, notes and settings were kept.", from))
                or tr("The version on this reader and what changed in it.")
    S.text_wrap(M, y, sub, ui.font(26), tw, 2, 4, ui.DARK)
    S.fill(M, self.y + self.h - 3, tw, 3, ui.BLACK)
  end
  local Body = ui.class(ui.View)
  function Body:draw_self()
    S.fill(0, self.y, W, self.h, ui.WHITE)
    local y = self.y + 26
    for _, b in ipairs(pages[page]) do
      if b.kind == "version" then
        S.text_ellipsis(M, y + 8, b.text, fh1, tw)
        y = y + fh1:height() + 34
      elseif b.kind == "h1" or b.kind == "h2" then
        S.text_ellipsis(M, y + 6, b.text, fh2, tw, ui.DARK)
        y = y + fh2:height() + 26
      elseif b.kind == "item" then
        S.circle(M + 12, y + fp:height() // 2 + 2, 6, ui.BLACK)
        local n = S.text_wrap(M + 44, y, b.text, fp, tw - 44, 40, 6, ui.BLACK)
        y = y + n * (fp:height() + 6) + 14
      else
        local n = S.text_wrap(M, y, b.text, fp, tw, 40, 6, ui.BLACK)
        y = y + n * (fp:height() + 6) + 22
      end
      if y > self.y + self.h then break end
    end
  end
  local Foot = ui.class(ui.View)
  function Foot:draw_self()
    S.fill(0, self.y, W, self.h, ui.WHITE)
    S.fill(0, self.y, W, 2, ui.LIGHT)
    local f = ui.font(26)
    local cy = self.y + self.h // 2
    if #pages > 1 then
      local a = ui.font(48, true)
      if page > 1 then S.text(M, cy - a:height() // 2, "‹", a) end
      local t = trf("Page %d of %d", page, #pages)
      S.text(M + 70, cy - f:height() // 2, t, f, ui.DARK)
      if page < #pages then S.text(M + 90 + f:width(t), cy - a:height() // 2, "›", a) end
    end
    local label = page < #pages and tr("Next") or tr("Done")
    local fb = ui.font(30, true)
    local bw = math.max(220, fb:width(label) + 80)
    self.btn = { x = W - M - bw, w = bw }
    S.rrect(W - M - bw, cy - 40, bw, 80, 40, ui.BLACK)
    S.text(W - M - bw + (bw - fb:width(label)) // 2, cy - fb:height() // 2, label, fb, ui.WHITE)
  end
  local head = scr:add(Head{ x = 0, y = 0, w = W, h = HEAD })
  local body = scr:add(Body{ x = 0, y = HEAD, w = W, h = body_h })
  local foot = scr:add(Foot{ x = 0, y = H - FOOT, w = W, h = FOOT })
  local function close()
    ui.pop_screen()
    if o.on_close then o.on_close() end
  end
  local function flip(d)
    local p = math.max(1, math.min(#pages, page + d))
    if p == page then return false end
    page = p
    body:draw(); foot:draw()
    ui.request_refresh("text")
    return true
  end
  function body:on_tap(x) if x < W // 3 then flip(-1) else flip(1) end end
  function body:on_swipe(dir)
    if dir == "left" or dir == "up" then flip(1) elseif dir == "right" or dir == "down" then flip(-1) end
  end
  function foot:on_tap(x)
    if self.btn and x >= self.btn.x - 20 then
      if page < #pages then flip(1) else close() end
    elseif x < M + 60 then flip(-1)
    elseif x < W // 2 then flip(1) end
  end
  ui.push_screen(scr)
  return scr
end

function ui.check_whats_new(on_close)
  if not (gx.update and gx.update.whats_new) then return false end
  local w = gx.update.whats_new()
  if not w then return false end
  gx.update.whats_new_done()
  ui.whats_new{ from = w.from, to = w.to, on_close = on_close }
  return true
end

-- ---------------------------------------------------------------- notices

local showing_notice = false

function ui.show_notices()
  if showing_notice or not (gx.update and gx.update.notices) then return end
  local list = gx.update.notices()
  local n = list[1]
  if not n then return end
  showing_notice = true
  local W, H = ui.W, ui.H
  local urgent = n.level == "urgent"
  local w = W - 2 * 70
  local ft, fb = ui.font(36, true), ui.font(28)
  local lines = fb:lines(n.body or "", w - 80, 14)
  local h = 40 + 46 + 24 + ft:lines(n.title, w - 80, 3) * (ft:height() + 4) + 16 + lines * (fb:height() + 4) + 40 + 96 + 40
  local x, y = 70, math.max(60, (H - h) // 2)
  local ov = { x = x, y = y, w = w, h = h, kind = "dialog", modal = true }
  local buttons = {}
  local bw = n.action ~= "" and (w - 80 - 24) // 2 or w - 80
  local function done()
    gx.update.ack(n.id)
    showing_notice = false
    ui.close_overlay(ov)
    ui.after(400, ui.show_notices)           -- the next one, if any
  end
  if n.action and n.action ~= "" then
    buttons[#buttons + 1] = ui.Button{ x = x + 40, y = y + h - 136, w = bw, h = 96, label = tr("Details"), style = "outline",
      action = function()
        done()
        local id, arg = n.action:match("^app:(%S+)%s*(.*)$")
        if id then ui.launch(id, arg) elseif n.action == "system:update" then ui.software_update() end
      end }
  end
  buttons[#buttons + 1] = ui.Button{ x = x + w - 40 - bw, y = y + h - 136, w = bw, h = 96, label = tr("OK"), style = "filled",
                                     action = done }
  function ov.draw()
    S.rrect(x - 5, y - 5, w + 10, h + 10, 28, ui.BLACK)
    S.rrect(x, y, w, h, 24, ui.WHITE)
    if urgent then S.fill(x, y + 30, 10, h - 60, ui.BLACK) end
    local tag = urgent and tr("URGENT  ·  GLYPHEXOS") or n.level == "important" and tr("IMPORTANT  ·  GLYPHEXOS") or "GLYPHEXOS"
    local fg = ui.font(22, true)
    local pw = fg:width(tag) + 36
    if urgent then S.rrect(x + 40, y + 40, pw, 46, 23, ui.BLACK); S.text(x + 58, y + 40 + (46 - fg:height()) // 2, tag, fg, ui.WHITE)
    else S.rrect_outline(x + 40, y + 40, pw, 46, 23, 2, ui.BLACK); S.text(x + 58, y + 40 + (46 - fg:height()) // 2, tag, fg) end
    local ty = y + 40 + 46 + 24
    local tl = S.text_wrap(x + 40, ty, n.title, ft, w - 80, 3, 4, ui.BLACK)
    ty = ty + tl * (ft:height() + 4) + 16
    S.text_wrap(x + 40, ty, n.body or "", fb, w - 80, 14, 4, ui.BLACK)
    for _, b in ipairs(buttons) do b:draw() end
  end
  function ov.on_tap(tx, ty)
    for _, b in ipairs(buttons) do
      if b:contains(tx, ty) then ui.press_feedback(b); b.action(); return false end
    end
    return true
  end
  ui.open_overlay(ov)
  ui.request_refresh("full")
end
