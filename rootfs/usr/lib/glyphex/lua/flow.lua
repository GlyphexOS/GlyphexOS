--[[
GlyphexOS: flowing text (API 8). Paragraphs with bold, italics, links,
pictures, in any script and either direction, broken into lines and pages.

  local flow = require("flow")
  local blocks = flow.html(html, { size = 30, family = "Noto Serif", image = fn(src) -> img })
  flow.screen{ title = "Article", blocks = blocks, on_link = fn(href) }     a whole screen to read it

  A block: { text = "…" | runs = { { text, font, gray, link, data }, … }, font, gray,
             align = "left"|"center"|"right"|"justify", indent, before, after,
             leading = 1.25, keep = true (stay with the next block), rule = true (a line),
             img = image, bar = true (a line at the side: quotes), data = anything }
  local lines = flow.layout(blocks, width)          lines with positions
  local pages = flow.paginate(lines, height)        { { first, last, y }, … }
  flow.draw(lines, pages[i], x, y)
  flow.hit(lines, pages[i], x, y)                   -> the word's item, the line
]]

local ui = package.loaded.ui or require("ui")
local S = gx.screen
local flow = {}

-- ---------------------------------------------------------------- lines

local function is_rtl(s) return gx.i18n and gx.i18n.is_rtl and gx.i18n.is_rtl(s) or false end

-- scripts written without spaces: a line may end after any character
local function wide(cp)
  return (cp >= 0x2E80 and cp <= 0x9FFF) or (cp >= 0xAC00 and cp <= 0xD7A3) or (cp >= 0xF900 and cp <= 0xFAFF) or
         (cp >= 0xFF00 and cp <= 0xFFEF) or (cp >= 0x20000 and cp <= 0x3FFFF)
end
local CLOSING = {}
for _, c in utf8.codes("、。，．：；！？）］｝」』】〉》・ー々ぁぃぅぇぉっゃゅょァィゥェォッャュョ,.!?)]}”’%") do CLOSING[c] = true end

--- text -> pieces { text, space = true|nil (a space follows), br = true }
local function pieces(text)
  local out = {}
  if not text:find("[\xE2-\xF4]") then
    for word, sp in text:gmatch("([^%s]*)(%s*)") do
      if word ~= "" or sp ~= "" then
        local br = sp:find("\n", 1, true)
        out[#out + 1] = { text = word, space = sp ~= "" and not br or nil, br = br and true or nil }
      end
    end
    return out
  end
  local cur = {}
  local function flush(space, br)
    if #cur > 0 or br or space then out[#out + 1] = { text = table.concat(cur), space = space, br = br }; cur = {} end
  end
  local prev_wide = false
  for _, cp in utf8.codes(text, true) do
    local c = utf8.char(cp)
    if cp == 10 then flush(nil, true); prev_wide = false
    elseif cp == 32 or cp == 9 or cp == 13 then flush(true); prev_wide = false
    elseif wide(cp) then
      if not (CLOSING[cp] and #cur > 0) then flush() end
      cur[#cur + 1] = c
      prev_wide = true
    else
      if prev_wide and not CLOSING[cp] then flush() end
      cur[#cur + 1] = c
      prev_wide = false
    end
  end
  flush()
  return out
end

local widths = setmetatable({}, { __mode = "k" })
local function width(font, s)
  local t = widths[font]
  if not t then t = { n = 0 }; widths[font] = t end
  local w = t[s]
  if not w then
    if t.n > 4000 then t = { n = 0 }; widths[font] = t end
    w = font:width(s)
    t[s] = w
    t.n = t.n + 1
  end
  return w
end

local function put_paragraph(out, y, b, W)
  local runs = b.runs or { { text = b.text or "", font = b.font, gray = b.gray, link = b.link, data = b.data } }
  local all = {}
  for _, r in ipairs(runs) do all[#all + 1] = r.text or r[1] or "" end
  local rtl = b.rtl
  if rtl == nil then rtl = is_rtl(table.concat(all)) end
  local indent, align = b.indent or 0, b.align
  local left, avail = rtl and 0 or indent, W - indent - (b.indent_end or 0)
  local base = 0                              -- line height: the tallest font of the paragraph
  for _, r in ipairs(runs) do local f = r.font or b.font; if f and not r.img then base = math.max(base, f:height()) end end
  local line, used = {}, 0                    -- words: { text, font, gray, link, w, sp }
  local function flush(last)
    if #line == 0 then
      local f = b.font or ui.font(28)
      out[#out + 1] = { y = y, h = f:height(), items = {}, block = b }
      y = y + math.floor(f:height() * (b.leading or 1.25))
      return
    end
    local asc, desc = 0, 0
    for _, w in ipairs(line) do
      if w.img then asc = math.max(asc, w.img:height())
      else asc = math.max(asc, w.font:ascent()); desc = math.max(desc, w.font:height() - w.font:ascent()) end
    end
    local h = asc + desc
    line[#line].sp = 0
    local total = 0
    for _, w in ipairs(line) do total = total + w.w + w.sp end
    local extra, gaps = 0, 0
    if align == "justify" and not last and not rtl then
      for i = 1, #line - 1 do if line[i].sp > 0 then gaps = gaps + 1 end end
      if gaps > 0 and total > avail * 0.75 then extra = (avail - total) / gaps end
    end
    local items = {}
    local x
    if align == "center" then x = left + (avail - total) / 2
    elseif align == "right" and not rtl then x = left + avail - total
    else x = left end
    -- neighbouring words of one style are drawn together (the shaper joins and orders them)
    local i = 1
    while i <= #line do
      local w = line[i]
      local t, ww, j = w.text, w.w, i
      if not w.img and extra == 0 then
        while line[j + 1] and line[j + 1].run == w.run and not line[j + 1].img do
          t = t .. (line[j].sp > 0 and " " or "") .. line[j + 1].text
          ww = ww + line[j].sp + line[j + 1].w
          j = j + 1
        end
      end
      local iw = ww
      if not w.img and j > i then iw = w.font:width(t) end
      items[#items + 1] = { x = x, w = iw, text = t, font = w.font, gray = w.gray, link = w.link, data = w.data, img = w.img, dy = w.img and (asc - w.img:height()) or (asc - w.font:ascent()) + (w.raise or 0) }
      x = x + iw + line[j].sp + (line[j].sp > 0 and extra or 0)
      i = j + 1
    end
    if rtl then for _, it in ipairs(items) do it.x = avail - it.x - it.w end end
    out[#out + 1] = { y = y, h = h, items = items, block = b, rtl = rtl, words = line }
    y = y + math.max(h, math.floor((base > 0 and base or h) * (b.leading or 1.25)))
    line, used = {}, 0
  end
  for ri, r in ipairs(runs) do
    local font = r.font or b.font or ui.font(28)
    local sw = width(font, " ")
    if r.img then
      local iw = r.img:width()
      if used + iw > avail and #line > 0 then flush() end
      line[#line + 1] = { img = r.img, w = iw, sp = 0, run = ri, link = r.link, data = r.data }
      used = used + iw
    else
      for _, p in ipairs(pieces(r.text or r[1] or "")) do
        if p.text ~= "" then
          local w = width(font, p.text)
          -- a word longer than the line: cut it
          while w > avail and #p.text > 1 do
            if #line > 0 and used > avail * 0.6 then flush() end
            local n = font:fit(p.text, avail - used)
            if n <= 0 then if #line > 0 then flush(); n = font:fit(p.text, avail) else n = #p.text end end
            local part = p.text:sub(1, n)
            line[#line + 1] = { text = part, font = font, gray = r.gray or b.gray, link = r.link, data = r.data, raise = r.raise, w = width(font, part), sp = 0, run = ri }
            used = used + line[#line].w
            p.text = p.text:sub(n + 1)
            w = width(font, p.text)
            if p.text ~= "" then flush() end
          end
          if p.text ~= "" then
            if used + w > avail and #line > 0 then
              -- do not break between two runs without a space ("word" + ",")
              if line[#line].sp == 0 and line[#line].run ~= ri and #line > 1 and w < avail / 2 and not p.text:find("[\xE3-\xE9]") then
                local carry = table.remove(line)
                flush()
                line[1] = carry
                used = carry.w
              else flush() end
            end
            line[#line + 1] = { text = p.text, font = font, gray = r.gray or b.gray, link = r.link, data = r.data, raise = r.raise,
                                w = w, sp = p.space and sw or 0, run = ri }
            used = used + w + (p.space and sw or 0)
          end
        elseif p.space and #line > 0 and line[#line].sp == 0 then
          line[#line].sp = sw
          used = used + sw
        end
        if p.br then flush(true) end
      end
    end
  end
  if #line > 0 then flush(true) end
  return y
end

--- blocks -> lines { y, h, items = { x, w, text, font, … }, block }
function flow.layout(blocks, W)
  local out, y = {}, 0
  for _, b in ipairs(blocks) do
    if y > 0 then y = y + (b.before or 0) end
    if b.rule then
      out[#out + 1] = { y = y, h = 2, rule = true, items = {}, block = b, indent = b.indent or 0 }
      y = y + 2
    elseif b.img then
      out[#out + 1] = { y = y, h = b.img:height(), block = b,
                        items = { { x = (b.align == "left" and (b.indent or 0)) or (W - b.img:width()) / 2, w = b.img:width(), img = b.img, dy = 0, link = b.link, data = b.data } } }
      y = y + b.img:height()
    else
      y = put_paragraph(out, y, b, W)
    end
    y = y + (b.after or 0)
  end
  out.height = y
  return out
end

--- lines -> pages of at most H pixels
function flow.paginate(lines, H)
  local pages = {}
  local i = 1
  while i <= #lines do
    local y0, j = lines[i].y, i
    while lines[j + 1] and lines[j + 1].y + lines[j + 1].h - y0 <= H do j = j + 1 end
    if lines[j + 1] then
      -- a heading does not stay alone at the foot of a page
      local k = j
      while k > i and lines[k].block.keep do k = k - 1 end
      if k > i then j = k end
    end
    pages[#pages + 1] = { first = i, last = j, y = y0 }
    i = j + 1
  end
  if #pages == 0 then pages[1] = { first = 1, last = 0, y = 0 } end
  return pages
end

function flow.draw(lines, page, x, y, fg)
  for i = page.first, page.last do
    local l = lines[i]
    local ly = y + l.y - page.y
    if l.rule then S.fill(x + l.indent, ly, (l.block.w or 400), 2, ui.MID)
    else
      if l.block.bar then
        S.fill(l.rtl and (x + (l.block.full or 0)) or (x + math.max(0, (l.block.indent or 0) - 22)), ly, 4, l.h + 8, ui.MID)
      end
      for _, it in ipairs(l.items) do
        local ix = x + it.x
        if it.img then S.image(it.img, math.floor(ix), ly + it.dy)
        else
          S.text(math.floor(ix + 0.5), ly + it.dy, it.text, it.font, it.gray or fg or ui.BLACK)
          if it.link then S.fill(math.floor(ix), ly + it.dy + it.font:ascent() + 5, math.floor(it.w), 2, ui.GRAY) end
        end
      end
    end
  end
end

function flow.hit(lines, page, px, py)
  for i = page.first, page.last do
    local l = lines[i]
    local top = l.y - page.y
    if py >= top - 6 and py < top + l.h + 10 then
      for _, it in ipairs(l.items) do if px >= it.x - 8 and px < it.x + it.w + 8 then return it, l end end
      return nil, l
    end
  end
end

-- ---------------------------------------------------------------- HTML -> blocks

local HEADING = { h1 = 1.45, h2 = 1.3, h3 = 1.15, h4 = 1.05, h5 = 1, h6 = 1 }
local BLOCK = { p = true, div = true, section = true, article = true, header = true, footer = true, main = true, figure = true, figcaption = true,
                address = true, aside = true, nav = true, ul = true, ol = true, dl = true, dt = true, dd = true, table = true, tr = true, tbody = true,
                thead = true, center = true, details = true, summary = true, form = true, fieldset = true }
local SKIP = { script = true, style = true, head = true, noscript = true, iframe = true, svg = true, video = true, audio = true, button = true,
               input = true, select = true, textarea = true, template = true, object = true }

--- opts: size = 30, family = "Noto Serif", image = fn(src, node) -> img | nil, base (address), justify
function flow.html(html, opts)
  opts = opts or {}
  local size, family = opts.size or 30, opts.family or "Noto Serif"
  local root = type(html) == "table" and html or gx.xml.parse(html or "")
  local blocks, cur = {}, nil
  local fonts = {}
  local function font(st)
    local px = math.floor(size * (st.scale or 1) + 0.5)
    local k = px .. (st.bold and "b" or "") .. (st.italic and "i" or "") .. (st.mono and "m" or "")
    if not fonts[k] then fonts[k] = gx.font.get(px, st.bold or false, st.mono and "Liberation Mono" or family, st.italic or false) or ui.font(px, st.bold) end
    return fonts[k]
  end
  local function open(st, extra)
    if cur and #cur.runs == 0 then for k, v in pairs(extra or {}) do cur[k] = v end return end
    cur = { runs = {}, font = font(st), align = st.align or (opts.justify and "justify") or nil, indent = st.indent, bar = st.bar, after = size // 2 + 2,
            leading = opts.leading or 1.3 }
    for k, v in pairs(extra or {}) do cur[k] = v end
    blocks[#blocks + 1] = cur
  end
  local function close()
    if cur then
      -- trim the spaces at the end
      local r = cur.runs[#cur.runs]
      if r and r.text then r.text = r.text:gsub("%s+$", "") end
      if #cur.runs == 0 or (#cur.runs == 1 and cur.runs[1].text == "") then for i = #blocks, 1, -1 do if blocks[i] == cur then table.remove(blocks, i) break end end end
    end
    cur = nil
  end
  local function text(s, st)
    if not st.pre then s = s:gsub("[ \t\r\n]+", " ") end
    if not cur then
      if s:match("^%s*$") then return end
      open(st)
      s = s:gsub("^%s+", "")
    end
    if #cur.runs == 0 then s = s:gsub("^%s+", "") end
    if s == "" then return end
    cur.runs[#cur.runs + 1] = { text = s, font = font(st), gray = st.gray, link = st.link, raise = st.raise }
  end
  local walk
  local function with(st, t) return setmetatable(t, { __index = st }) end
  walk = function(node, st, depth)
    if depth > 60 then return end
    for _, c in ipairs(node) do
      if type(c) == "string" then text(c, st)
      else
        local t, a = c.tag, c.attr or {}
        if SKIP[t] then -- nothing
        elseif t == "br" then
          if cur and #cur.runs > 0 then cur.runs[#cur.runs + 1] = { text = "\n", font = font(st) } end
        elseif t == "hr" then close(); blocks[#blocks + 1] = { rule = true, before = size // 2, after = size }
        elseif t == "img" then
          local src = a.src or a["data-src"] or (a.srcset and a.srcset:match("^%s*(%S+)"))
          local im = src and opts.image and opts.image(opts.base and require("http").resolve(opts.base, src) or src, c)
          if im then
            if im:height() <= size * 1.6 and cur then cur.runs[#cur.runs + 1] = { img = im, link = st.link }
            else close(); blocks[#blocks + 1] = { img = im, after = size // 2, before = size // 4, link = st.link } end
          elseif opts.image_alt ~= false and a.alt and a.alt:match("%S") then text("[" .. a.alt .. "]", with(st, { italic = true, gray = ui.DARK })) end
        elseif HEADING[t] then
          close()
          local s2 = with(st, { scale = HEADING[t], bold = true })
          open(s2, { before = size // 2, after = size // 3, keep = true, align = st.align or "left", leading = 1.15 })
          walk(c, s2, depth + 1)
          close()
        elseif t == "li" then
          close()
          local n = st.list_n
          local mark = "•"
          if n then mark = n.i .. "."; n.i = n.i + 1 end
          local ind = (st.indent or 0) + math.floor(size * 1.3)
          local s2 = with(st, { indent = ind })
          open(s2, { after = size // 4, marker = mark })
          cur.runs[1] = { text = mark .. " ", font = font(st) }
          walk(c, s2, depth + 1)
          close()
        elseif t == "ul" or t == "ol" then
          close()
          walk(c, with(st, { list_n = t == "ol" and { i = tonumber(a.start) or 1 } or false }), depth + 1)
          close()
          if blocks[#blocks] then blocks[#blocks].after = size // 2 end
        elseif t == "blockquote" then
          close()
          walk(c, with(st, { indent = (st.indent or 0) + size, bar = true }), depth + 1)
          close()
        elseif t == "pre" then
          close()
          local s2 = with(st, { pre = true, mono = true, scale = 0.8, align = "left" })
          open(s2, {})
          walk(c, s2, depth + 1)
          close()
        elseif t == "td" or t == "th" then
          if cur and #cur.runs > 0 then text("   ", with(st, { pre = true })) end
          walk(c, t == "th" and with(st, { bold = true }) or st, depth + 1)
        elseif BLOCK[t] then
          if not (cur and cur.marker and #cur.runs == 1) then close() end      -- <li><p>: the text goes next to the bullet
          local align = (a.align or (a.style or ""):match("text%-align%s*:%s*(%a+)"))
          local s2 = st
          if align == "center" or align == "right" or t == "center" then s2 = with(st, { align = t == "center" and "center" or align }) end
          if t == "figcaption" then s2 = with(st, { scale = 0.8, gray = ui.DARK, align = "center" }) end
          walk(c, s2, depth + 1)
          close()
        elseif t == "b" or t == "strong" then walk(c, with(st, { bold = true }), depth + 1)
        elseif t == "i" or t == "em" or t == "cite" or t == "var" or t == "dfn" then walk(c, with(st, { italic = true }), depth + 1)
        elseif t == "code" or t == "kbd" or t == "tt" or t == "samp" then walk(c, st.pre and st or with(st, { mono = true, scale = (st.scale or 1) * 0.9 }), depth + 1)
        elseif t == "small" then walk(c, with(st, { scale = (st.scale or 1) * 0.8 }), depth + 1)
        elseif t == "sup" or t == "sub" then walk(c, with(st, { scale = (st.scale or 1) * 0.65, raise = t == "sup" and -math.floor(size * 0.3) or math.floor(size * 0.1) }), depth + 1)
        elseif t == "a" and a.href and a.href ~= "" and a.href:sub(1, 1) ~= "#" then
          walk(c, with(st, { link = opts.base and require("http").resolve(opts.base, a.href) or a.href }), depth + 1)
        else walk(c, st, depth + 1) end
      end
    end
  end
  walk(root, { align = opts.align }, 0)
  close()
  return blocks
end

--[[ One paragraph of HTML -> runs: bold, italics, links and sup/sub kept, everything else
     plain. style: { font, bold, italic, gray, small } (fonts; missing ones fall back to font) ]]
function flow.inline(html, style)
  local runs = {}
  local bold, italic, small, link = 0, 0, 0, nil
  local pos = 1
  html = html or ""
  local function put(t)
    if t == "" then return end
    t = gx.xml.text(t):gsub("[ \t\r\n]+", " ")
    local font = small > 0 and style.small or bold > 0 and style.bold or italic > 0 and style.italic or style.font
    local last = runs[#runs]
    if last and last.font == font and last.link == link then last.text = last.text .. t
    else runs[#runs + 1] = { text = t, font = font, gray = small > 0 and ui.DARK or style.gray, link = link, raise = small > 0 and style.raise or nil } end
  end
  while true do
    local a, b, close, tag, attr = html:find("<(/?)([%w]+)([^>]*)>", pos)
    if not a then put(html:sub(pos)) break end
    put(html:sub(pos, a - 1))
    pos = b + 1
    tag = tag:lower()
    local d = close == "/" and -1 or 1
    if tag == "b" or tag == "strong" then bold = math.max(0, bold + d)
    elseif tag == "i" or tag == "em" then italic = math.max(0, italic + d)
    elseif tag == "sup" or tag == "sub" or tag == "small" then small = math.max(0, small + d)
    elseif tag == "a" then link = d > 0 and (attr:match('href="([^"]*)"') or attr:match("href='([^']*)'")) or nil
    elseif tag == "br" or (tag == "p" and d < 0) then runs[#runs + 1] = { text = "\n", font = style.font } end
  end
  return runs
end

--- the plain text of some HTML (summaries)
function flow.plain(html)
  local t = (html or ""):gsub("<[sS][cC][rR][iI][pP][tT].-</[sS][cC][rR][iI][pP][tT]>", ""):gsub("<[sS][tT][yY][lL][eE].-</[sS][tT][yY][lL][eE]>", "")
  t = t:gsub("<[bB][rR]%s*/?>", "\n"):gsub("</[pP]>", "\n"):gsub("<!%-%-.-%-%->", ""):gsub("<[^>]*>", "")
  t = gx.xml.text(t)
  return (t:gsub("[ \t\r]+", " "):gsub(" ?\n[ \n]*", "\n"):gsub("^%s+", ""):gsub("%s+$", ""))
end

-- ---------------------------------------------------------------- the reading view

--[[ flow.View{ x, y, w, h, blocks, margin = 44, page = 1, footer = true, on_link(href, item),
                on_page(page, pages), on_middle(), on_hold(item, line, x, y), on_end(dir), title }
     Tap the sides or swipe to turn pages. ]]
local View = ui.class(ui.View)
flow.View = View

function View:init()
  ui.View.init(self)
  self.margin = self.margin or 44
  self.page = self.page or 1
  self.bg = ui.WHITE
  self:set_blocks(self.blocks or {}, self.page)
end

function View:area() return self.x + self.margin, self.y + 20, self.w - 2 * self.margin, self.h - 20 - (self.footer ~= false and 64 or 12) end

--- new text; page: a number, or "keep" (about the same place)
function View:set_blocks(blocks, page)
  local at = page == "keep" and self.pages and (self.page - 1) / #self.pages
  self.blocks = blocks
  local _, _, w, h = self:area()
  for _, b in ipairs(blocks) do if b.rule and not b.w then b.w = w end end
  self.lines = flow.layout(blocks, w)
  self.pages = flow.paginate(self.lines, h)
  if at then page = math.floor(at * #self.pages + 0.01) + 1 end
  self.page = math.max(1, math.min(tonumber(page) or 1, #self.pages))
end

function View:draw_self()
  local x, y = self:area()
  flow.draw(self.lines, self.pages[self.page], x, y)
  if self.footer ~= false then
    local f = ui.font(22)
    local t = self.footer_text and self.footer_text(self) or trf("Page %d of %d", self.page, #self.pages)
    S.text(self.x + (self.w - f:width(t)) // 2, self.y + self.h - 52, t, f, ui.DARK)
    if self.page > 1 then S.text(self.x + self.margin, self.y + self.h - 58, "‹", ui.font(34, true)) end
    if self.page < #self.pages then S.text(self.x + self.w - self.margin - 14, self.y + self.h - 58, "›", ui.font(34, true)) end
  end
end

--- the page a block is on
function View:page_of(block)
  for pi, p in ipairs(self.pages) do for i = p.first, p.last do if self.lines[i].block == block then return pi end end end
  return 1
end

function View:flip(d)
  local p = self.page + d
  if p < 1 or p > #self.pages then
    if self.on_end then self.on_end(d) end
    return
  end
  self.page = p
  self:redraw("text")
  if self.on_page then self.on_page(p, #self.pages) end
end

function View:on_swipe(dir)
  local rtl = self.rtl
  if dir == "left" then self:flip(rtl and -1 or 1) elseif dir == "right" then self:flip(rtl and 1 or -1) end
end

function View:on_tap(x, y)
  local ax, ay = self:area()
  local it, line = flow.hit(self.lines, self.pages[self.page], x - ax, y - ay)
  if it and it.link and self.on_link then self.on_link(it.link, it) return end
  if it and self.on_word and self.on_word(it, line) then return end
  if x < self.x + self.w // 4 then self:flip(self.rtl and 1 or -1)
  elseif x >= self.x + self.w * 3 // 4 then self:flip(self.rtl and -1 or 1)
  elseif self.on_middle then self.on_middle(it, line)
  else self:flip(self.rtl and -1 or 1) end
end

function View:on_long_press(x, y)
  if not self.on_hold then return end
  local ax, ay = self:area()
  local it, line = flow.hit(self.lines, self.pages[self.page], x - ax, y - ay)
  if line then self.on_hold(it, line, x, y) end
end

--- flow.screen{ title, subtitle, blocks, actions, page, on_link, on_page, on_hold, on_back, margin } -> screen (screen.view)
function flow.screen(o)
  local scr = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
  scr.header = scr:add(ui.Header{ title = o.title, subtitle = o.subtitle, actions = o.actions, back = o.on_back or nil })
  scr.view = scr:add(View{ x = 0, y = 112, w = ui.W, h = ui.H - 112, blocks = o.blocks, margin = o.margin, page = o.page, on_link = o.on_link,
                           on_page = o.on_page, on_hold = o.on_hold, on_end = o.on_end, on_middle = o.on_middle, on_word = o.on_word })
  ui.push_screen(scr)
  return scr
end

--[[ A whole-screen reader like a page of a book (no top bar), with a menu on a tap in the middle:
     Back, the title, your tools, and a slider over the pages.

  local r = flow.reader{ title = "Genesis 1", blocks =, page =, margin =,
                         tools = fn(r) -> { { label, icon, fn(button rect) }, … },
                         on_end = fn(d) (past the last or before the first page),
                         on_page, on_hold, on_link, on_word, on_back, left = fn(r) -> text at the foot, left }
  r:set(title, blocks, page)                 other text; page = "end": its last page
  r.view                                     the flow.View ]]
function flow.reader(o)
  local W, H = ui.SCREEN_W or ui.W, ui.SCREEN_H or ui.H
  local r = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE, fullscreen = true }
  r.title = o.title or ""
  local HEAD, FOOT = 56, 56
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(0, 0, W, HEAD, ui.WHITE)
    local f = ui.font(20)
    local t = r.title
    local tw = math.min(f:width(t), W - 120)
    S.text_ellipsis((W - tw) // 2, 18, t, f, W - 120, ui.DARK)
  end
  local Foot = ui.class(ui.View)
  function Foot:draw_self()
    local y = H - FOOT
    S.fill(0, y, W, FOOT, ui.WHITE)
    local f = ui.font(20)
    local v = r.view
    local left = #v.pages - v.page
    local lt = o.left and o.left(r) or (left == 0 and tr("Last page") or trn("%d page left", "%d pages left", left))
    S.text(44, y + 12, lt, f, ui.DARK)
    local mt = v.page .. " / " .. #v.pages
    S.text((W - f:width(mt)) // 2, y + 12, mt, f, ui.DARK)
    local ct = gx.time.clock()
    S.text(W - 44 - f:width(ct), y + 12, ct, f, ui.DARK)
  end
  r.view = View{ x = 0, y = HEAD, w = W, h = H - HEAD - FOOT, footer = false, blocks = o.blocks or {}, margin = o.margin or 50, page = tonumber(o.page),
                 rtl = o.rtl, on_link = o.on_link, on_hold = o.on_hold, on_word = o.on_word }
  if o.page == "end" then r.view.page = #r.view.pages end
  r:add(r.view)
  r:add(Head{ x = 0, y = 0, w = W, h = HEAD })
  local foot = r:add(Foot{ x = 0, y = H - FOOT, w = W, h = FOOT })
  r.view.on_end = function(d) if o.on_end then o.on_end(d) elseif d > 0 then ui.toast(tr("The last page")) end end
  r.view.on_page = function(p, n)
    foot:draw()
    if o.on_page then o.on_page(p, n) end
  end
  function r:set(title, blocks, page)
    self.title = title or self.title
    self.view:set_blocks(blocks, page == "end" and 1 or page)
    if page == "end" then self.view.page = #self.view.pages end
    if ui.app.root == self then self:redraw("text") end
  end
  function r:back()
    if o.on_back and o.on_back() == false then return end
    if not ui.pop_screen() then ui.exit_app() end
  end
  r.view.on_middle = function() r:menu() end
  function r:menu()
    local TOP1, TOP2, BOT = 104, 112, 150
    local tools = o.tools and o.tools(r) or {}
    local TOP = TOP1 + (#tools > 0 and TOP2 or 0)
    local ov = { x = 0, y = 0, w = W, h = H, kind = "popover" }
    local ft = ui.font(30, true)
    local BACK_W = 150
    local back = ui.Button{ x = 20, y = 14, w = BACK_W, h = TOP1 - 28, label = tr("Back"), icon = ui.icon("back", 30), style = "filled", font = ui.font(28, true) }
    function back:on_tap() ui.close_overlay(ov); r:back() end
    local status = ui.StatusCluster{ x = W // 2 + 20, y = 4, w = W // 2 - 40, h = TOP1 - 8, items = { "clock", "bell", "wifi", "light", "battery" }, system = true }
    local views = { back, status }
    local tw = (W - 48 - (#tools - 1) * 12) // math.max(1, #tools)
    for i, t in ipairs(tools) do
      local btn = ui.Button{ x = 24 + (i - 1) * (tw + 12), y = TOP1 + 8, w = tw, h = TOP2 - 22, label = t.label, icon = t.icon and ui.icon(t.icon, 34),
                             font = ui.font(#tools > 5 and 20 or 24, true), radius = 14 }
      function btn:on_tap()
        if not t.keep then ui.close_overlay(ov) end
        t.fn({ x = btn.x, y = btn.y, w = btn.w, h = btn.h })
      end
      views[#views + 1] = btn
    end
    local v = r.view
    local shown = v.page
    if #v.pages > 1 then
      local sl = ui.Slider{ x = 24, y = H - 84, w = W - 48, min = 1, max = #v.pages, value = v.page }
      sl.on_preview = function(_, n) shown = n; ov.draw(); ui.request_refresh("fast") end
      sl.on_change = function(_, n)
        v.page = n
        ui.close_overlay(ov)
        r:redraw("text")
        if o.on_page then o.on_page(n, #v.pages) end
      end
      views[#views + 1] = sl
    end
    function ov.draw()
      S.fill(0, 0, W, TOP, ui.WHITE)
      if #tools > 0 then S.fill(0, TOP1, W, 1, ui.LIGHT) end
      S.fill(0, TOP - 3, W, 3, ui.BLACK)
      local tx = 20 + BACK_W + 24
      S.text_ellipsis(tx, (TOP1 - ft:height()) // 2, r.title, ft, status.x - tx - 16)
      if #v.pages > 1 then
        S.fill(0, H - BOT, W, BOT, ui.WHITE)
        S.fill(0, H - BOT, W, 3, ui.BLACK)
        S.text(40, H - BOT + 20, trf("Page %d of %d", shown, #v.pages), ui.font(24), ui.DARK)
      end
      for _, x in ipairs(views) do x:draw() end
    end
    ov.views = views
    function ov.on_tap(_, y) return not (y > TOP and y < H - BOT) end
    ui.open_overlay(ov)
    ui.request_refresh("text")
  end
  if not o.no_push then ui.push_screen(r) end
  return r
end

return flow
