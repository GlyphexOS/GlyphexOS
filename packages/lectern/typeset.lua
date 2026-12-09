--[[
Lectern: the typesetter. Turns one XHTML chapter into pages.

  layout(dom, ctx) -> flow   (boxes: lines, gaps, images, rules, page breaks)
  paginate(flow, page_h) -> pages ({ first = box index, last = box index, word = first word })

ctx = {
  width, height          text area in pixels
  px                     base font size in pixels
  spacing                line height factor (1.3)
  family                 body font family ("Noto Serif")
  darken                 font darkness 0..4
  justify, hyphenate     booleans
  publisher              use the book's CSS
  sheet                  css.lua stylesheet of the book (or nil)
  image_size(href)       -> w, h of an image (natural pixels) or nil
  href                   the chapter's href (to resolve image paths)
}

Positions are word numbers: every word of the chapter gets the next number
while it is read, so a position stays valid when the font size changes.
Element ids become anchors (anchor -> word number) for links and the TOC.
]]

local css = require("css")
local hyph = require("hyph")

local M = {}

-- ---------------------------------------------------------------- fonts

local fonts = {}           -- key -> font
local widths = setmetatable({}, { __mode = "k" })
local font_count = 0

function M.reset_fonts()
  fonts = {}
  widths = setmetatable({}, { __mode = "k" })
  font_count = 0
  collectgarbage()
end

local MONO = "Liberation Mono"

function M.font(family, px, bold, italic, darken)
  px = math.floor(px * 2 + 0.5) / 2
  local key = family .. "|" .. px .. (bold and "b" or "") .. (italic and "i" or "") .. (darken or 0)
  local f = fonts[key]
  if f == nil then
    f = gx.font.family(family, px, { bold = bold, italic = italic, darken = darken or 0 })
      or gx.font.family("Noto Serif", px, { bold = bold, italic = italic, darken = darken or 0 })
      or false
    fonts[key] = f
    font_count = font_count + 1
  end
  return f or nil
end

local function measure(font, text)
  local t = widths[font]
  if not t then t = {}; widths[font] = t end
  local w = t[text]
  if not w then w = font:measure(text); t[text] = w end
  return w
end
M.measure = measure

-- ---------------------------------------------------------------- user agent styles

local UA = [[
h1 { font-size: 1.6em; font-weight: bold; margin-top: 1.2em; margin-bottom: 0.7em; page-break-after: avoid }
h2 { font-size: 1.35em; font-weight: bold; margin-top: 1.1em; margin-bottom: 0.6em }
h3 { font-size: 1.17em; font-weight: bold; margin-top: 1em; margin-bottom: 0.5em }
h4 { font-size: 1em; font-weight: bold; margin-top: 1em; margin-bottom: 0.4em }
h5 { font-size: 0.92em; font-weight: bold; margin-top: 0.8em; margin-bottom: 0.3em }
h6 { font-size: 0.85em; font-weight: bold; margin-top: 0.8em; margin-bottom: 0.3em }
p { margin-top: 0.45em; margin-bottom: 0.45em }
blockquote { margin: 0.6em 1.5em }
pre { white-space: pre; font-family: monospace; font-size: 0.85em; margin: 0.6em 0 }
code, tt, kbd, samp { font-family: monospace; font-size: 0.9em }
b, strong, th { font-weight: bold }
i, em, cite, var, dfn { font-style: italic }
small { font-size: 0.85em }
big { font-size: 1.15em }
sup { vertical-align: super; font-size: 0.7em }
sub { vertical-align: sub; font-size: 0.7em }
ul, ol { margin: 0.5em 0 0.5em 1.6em }
li { margin: 0.15em 0 }
dd { margin-left: 1.5em }
dt { font-weight: bold }
center { text-align: center }
figcaption { text-align: center; font-size: 0.9em; margin-bottom: 0.6em }
hr { margin: 0.8em 0 }
table { margin: 0.5em 0 }
td, th { margin: 0.1em 0 }
.empty { margin: 0 }
.epigraph { margin: 0.8em 0 0.8em 3em; font-style: italic }
.poem { margin: 0.6em 0 0.6em 2em }
.verse { margin: 0; text-align: left }
.author { text-align: right; font-style: italic }
]]

local ua_sheet

local BLOCK = {
  p = 1, div = 1, h1 = 1, h2 = 1, h3 = 1, h4 = 1, h5 = 1, h6 = 1, blockquote = 1, pre = 1, ul = 1, ol = 1,
  li = 1, dl = 1, dt = 1, dd = 1, table = 1, tr = 1, td = 1, th = 1, caption = 1, thead = 1, tbody = 1,
  tfoot = 1, section = 1, article = 1, aside = 1, header = 1, footer = 1, nav = 1, figure = 1,
  figcaption = 1, address = 1, center = 1, body = 1, html = 1, main = 1, hr = 1, form = 1, fieldset = 1,
  svg = 1, hgroup = 1, details = 1, summary = 1,
}
local SKIP = { head = 1, script = 1, style = 1, title = 1, meta = 1, link = 1, noscript = 1, iframe = 1,
               object = 1, video = 1, audio = 1, button = 1, input = 1, select = 1, textarea = 1, rt = 1, rp = 1 }

-- ---------------------------------------------------------------- styles

local function new_node(el, parent, index)
  local n = { tag = el.tag, attr = el.attr or {}, parent = parent, elem_index = index }
  local cl = n.attr.class
  if cl then
    n.classes = {}
    for c in cl:gmatch("%S+") do n.classes[c] = true end
  end
  return n
end

local function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi end return v end

-- computed style: inherited fields copied from the parent, then CSS applied
local function compute(node, ps, ctx)
  local s = {
    px = ps.px, bold = ps.bold, italic = ps.italic, mono = ps.mono, align = ps.align, indent = ps.indent,
    pre = ps.pre, upper = ps.upper, smallcaps = ps.smallcaps, valign = nil, rise = ps.rise or 0,
    list = ps.list, link = ps.link,
  }
  if node.tag == "a" and node.attr.href and not node.attr.href:find("^%a+:") then s.link = node.attr.href end
  local d = ua_sheet:compute(node) or {}
  if ctx.publisher and ctx.sheet then
    local b = ctx.sheet:compute(node)
    if b then for k, v in pairs(b) do d[k] = v end end
  end
  if ctx.publisher and node.attr.style then css.parse_decls(node.attr.style, d) end
  if node.attr.align then d["text-align"] = d["text-align"] or node.attr.align end
  local disp = d.display
  if disp == "none" then s.hidden = true; return s, d end
  if d.visibility == "hidden" then s.invisible = true end
  s.block = disp == "block" or disp == "list-item" or disp == "table" or disp == "table-row"
            or disp == "table-cell" or (not disp and BLOCK[node.tag] ~= nil)
  if disp == "inline" or disp == "inline-block" then s.block = false end
  -- font size relative to the parent, kept within sane bounds of the body size
  local f = css.font_size_factor(d["font-size"])
  if f then s.px = clamp(ps.px * f, ctx.px * 0.55, ctx.px * 2.6) end
  local fw = d["font-weight"]
  if fw then
    local n = tonumber(fw)
    if fw == "bold" or fw == "bolder" or (n and n >= 600) then s.bold = true
    elseif fw == "normal" or fw == "lighter" or (n and n < 600) then s.bold = false end
  end
  local fs = d["font-style"]
  if fs then s.italic = fs == "italic" or fs == "oblique" end
  local ff = d["font-family"]
  if ff then
    local l = ff:lower()
    s.mono = l:find("mono") ~= nil or l:find("courier") ~= nil or l:find("consol") ~= nil
  end
  local ta = d["text-align"]
  if ta then
    ta = ta:lower()
    if ta == "center" or ta == "right" or ta == "end" then s.align = ta == "end" and "right" or ta
    elseif ta == "justify" then s.align = "justify"
    elseif ta == "left" or ta == "start" then s.align = "start" end
  end
  local ti = d["text-indent"]
  if ti then
    local v = ti:find("%%") and (tonumber(ti:match("[%d%.%-]+")) or 0) / 100 * ctx.width / s.px or css.length_em(ti, 16)
    if v then s.indent = clamp(v, -3, 4) * s.px end
  end
  local ws = d["white-space"]
  if ws then s.pre = ws:find("^pre") ~= nil end
  local tt = d["text-transform"]
  if tt then s.upper = tt == "uppercase" end
  local fv = d["font-variant"] or d["font-variant-caps"]
  if fv then s.smallcaps = fv:find("small%-caps") ~= nil end
  local va = d["vertical-align"]
  if va == "super" or va == "sub" then
    s.valign = va
    s.rise = (s.rise or 0) + (va == "super" and 0.38 or -0.18) * ps.px
  end
  local lst = d["list-style-type"] or d["list-style"]
  if lst then s.list = lst:match("^(%S+)") end
  return s, d
end

local function margin_px(v, s, ctx, horizontal)
  if not v or v == "auto" then return 0 end
  local e
  if tostring(v):find("%%") then
    e = (tonumber(tostring(v):match("[%d%.%-]+")) or 0) / 100 * ctx.width
    return clamp(e, 0, ctx.width * 0.3)
  end
  e = css.length_em(v, 16)
  if not e then return 0 end
  local px = e * s.px
  if horizontal then return clamp(px, 0, ctx.width * 0.3) end
  return clamp(px, 0, 4 * ctx.px)
end

-- "margin: 1em 2em" shorthand -> top, right, bottom, left
local function margins(d, s, ctx)
  local t, r, b, l
  if d.margin then
    local p = {}
    for v in d.margin:gmatch("%S+") do p[#p + 1] = v end
    t = p[1]; r = p[2] or p[1]; b = p[3] or p[1]; l = p[4] or p[2] or p[1]
  end
  t = d["margin-top"] or t; r = d["margin-right"] or r; b = d["margin-bottom"] or b; l = d["margin-left"] or l
  return margin_px(t, s, ctx), margin_px(r, s, ctx, true), margin_px(b, s, ctx), margin_px(l, s, ctx, true)
end

-- ---------------------------------------------------------------- layout

local function resolve(base, rel)
  if not rel or rel == "" then return nil end
  if rel:find("^%a+:") then return nil end
  rel = rel:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end)
  local dir = base:match("^(.*)/[^/]*$")
  local path = rel:sub(1, 1) == "/" and rel:sub(2) or (dir and (dir .. "/" .. rel) or rel)
  local parts = {}
  for seg in path:gmatch("[^/]+") do
    if seg == ".." then parts[#parts] = nil elseif seg ~= "." then parts[#parts + 1] = seg end
  end
  return table.concat(parts, "/")
end
M.resolve = resolve

local function utf8_upper(s) return (s:gsub("%l", string.upper)) end

--[[ Layout state for one chapter. ]]
function M.layout(dom, ctx)
  ua_sheet = ua_sheet or (function() local s = css.new(); s:add(UA); return s end)()
  local flow = { boxes = {}, anchors = {}, words = 0, images = {} }
  local boxes = flow.boxes
  local word_no = 0
  local base_style = { px = ctx.px, bold = false, italic = false, align = ctx.justify and "justify" or "start",
                       indent = 0, rise = 0 }
  local pending_gap = 0
  local pending_break = false
  local pending_anchors = {}

  local function add_gap(px) if px > pending_gap then pending_gap = px end end
  local function flush_gap()
    if pending_gap >= 1 then boxes[#boxes + 1] = { kind = "gap", h = math.floor(pending_gap + 0.5) } end
    pending_gap = 0
  end
  local function add_break()
    pending_break = true
    pending_gap = 0
  end
  local function emit(box)
    if pending_break then
      if #boxes > 0 then boxes[#boxes + 1] = { kind = "break" } end
      pending_break = false
      pending_gap = 0
    end
    flush_gap()
    boxes[#boxes + 1] = box
  end

  -- current paragraph: list of atoms { text=, style= } | { br = true } | { anchor = id }
  local para, para_style, para_ml, para_mr, para_marker, para_keep = {}, nil, 0, 0, nil, false

  local function font_of(st)
    local px = st.px
    if st.smallcaps then px = px * 0.82 end
    return M.font(st.mono and MONO or ctx.family, px, st.bold, st.italic, ctx.darken)
  end

  -- Break a paragraph into lines.
  local function set_paragraph()
    if #para == 0 then
      if para_marker then para[1] = { text = "", style = para_style } else return end
    end
    local st = para_style
    local avail = ctx.width - para_ml - para_mr
    if avail < ctx.width * 0.4 then avail = ctx.width * 0.4; para_ml = 0 end
    -- 1. words: sequences of pieces without spaces between
    local items = {}
    local cur = nil
    local pending_space = false
    local function push_piece(text, style, font)
      if not cur then cur = { parts = {}, w = 0, word = word_no }; word_no = word_no + 1 end
      local w = measure(font, text)
      cur.parts[#cur.parts + 1] = { text = text, font = font, w = w, rise = style.rise or 0, style = style }
      cur.w = cur.w + w
    end
    local function end_word(space_font)
      if cur then
        cur.sp = space_font and measure(space_font, " ") or 0
        items[#items + 1] = cur
        cur = nil
      end
    end
    local leading = true
    for _, a in ipairs(para) do
      if a.br then
        end_word(nil)
        items[#items + 1] = { br = true }
        leading = true
      elseif a.anchor then
        if cur then flow.anchors[a.anchor] = cur.word else flow.anchors[a.anchor] = word_no end
      elseif a.text then
        local style = a.style
        local font = font_of(style)
        if font then
          local text = a.text
          if style.upper or style.smallcaps then text = utf8_upper(text) end
          if style.pre then
            -- keep spaces; newlines are hard breaks
            local first = true
            for line in (text .. "\n"):gmatch("(.-)\n") do
              if not first then end_word(nil); items[#items + 1] = { br = true } end
              first = false
              if line ~= "" then
                line = line:gsub("\t", "    ")
                for chunk, sp in line:gmatch("(%S*)(%s*)") do
                  if chunk ~= "" then push_piece(chunk, style, font) end
                  if sp ~= "" then
                    if cur then end_word(font); cur = nil end
                    local last = items[#items]
                    if last and not last.br then last.sp = measure(font, sp) end
                  end
                end
              end
            end
          else
            for chunk, sp in text:gmatch("([^%s]*)(%s*)") do
              if chunk ~= "" then
                -- allow a break after hyphens and en/em dashes inside long words
                local s, from = 1, 1
                while true do
                  local a1 = chunk:find("[%-\226]", from)
                  if not a1 then break end
                  local dash_end
                  if chunk:sub(a1, a1) == "-" then dash_end = a1
                  else
                    local c3 = chunk:sub(a1, a1 + 2)
                    if c3 == "\226\128\148" or c3 == "\226\128\147" then dash_end = a1 + 2 end
                  end
                  if dash_end and dash_end > s and dash_end < #chunk then
                    push_piece(chunk:sub(s, dash_end), style, font)
                    cur.sp = 0
                    items[#items + 1] = cur
                    cur = nil
                    s = dash_end + 1
                  end
                  from = (dash_end or a1) + 1
                end
                if s <= #chunk then push_piece(chunk:sub(s), style, font) end
                leading = false
              end
              if sp ~= "" and not leading then end_word(font) end
              if chunk == "" and sp == "" then break end
            end
          end
        end
      end
    end
    end_word(nil)
    if #items == 0 and not para_marker then para = {}; return end

    -- 2. lines (greedy, with hyphenation of the word that does not fit)
    local align = st.align
    if align == "start" then align = "left" end
    if align == "justify" and not ctx.justify then align = "left" end
    local first_indent = st.indent or 0
    if align == "center" then first_indent = 0 end
    -- Paragraphs that touch (no spacing) and have no indent would run
    -- together (common in converted books): indent their first line.
    if first_indent == 0 and align ~= "center" and align ~= "right" and pending_gap < 1 and not pending_break
       and not para_marker then
      local prev = boxes[#boxes]
      -- prose, not verse: this paragraph is long, or the previous one wrapped
      if prev and prev.kind == "line" and prev.para_last and not prev.keep
         and (#items > 8 or (prev.para_lines or 1) >= 2) then
        first_indent = st.px * 1.2
      end
    end
    local lines = {}
    local line = { items = {}, w = 0 }
    local function close_line(last, hard)
      line.last = last
      line.hard = hard
      lines[#lines + 1] = line
      line = { items = {}, w = 0 }
    end
    local function avail_for(n) return avail - (n == 0 and first_indent or 0) end
    local i = 1
    while i <= #items do
      local it = items[i]
      if it.br then
        close_line(false, true)
        i = i + 1
      else
        local room = avail_for(#lines)
        local prev = line.items[#line.items]
        local need = line.w + (prev and prev.sp or 0) + it.w
        if need <= room or #line.items == 0 and it.w <= room then
          line.items[#line.items + 1] = it
          line.w = need
          i = i + 1
        else
          -- try to hyphenate it into the remaining room
          local done = false
          if ctx.hyphenate and #it.parts == 1 and #line.items > 0 then
            local p = it.parts[1]
            local word, punct = p.text:match("^(%a+)(%p*)$")
            local pts = word and hyph.points(word)
            if pts then
              local left_room = room - line.w - (prev and prev.sp or 0)
              for k = #pts, 1, -1 do
                local head = word:sub(1, pts[k]) .. "-"
                local hw = measure(p.font, head)
                if hw <= left_room then
                  local tail = word:sub(pts[k] + 1) .. punct
                  local a = { parts = { { text = head, font = p.font, w = hw, rise = p.rise, style = p.style } },
                              w = hw, sp = 0, word = it.word }
                  local tw = measure(p.font, tail)
                  items[i] = { parts = { { text = tail, font = p.font, w = tw, rise = p.rise, style = p.style } },
                               w = tw, sp = it.sp, word = it.word, cont = true }
                  line.items[#line.items + 1] = a
                  line.w = line.w + (prev and prev.sp or 0) + hw
                  close_line(false, false)
                  done = true
                  break
                end
              end
            end
          end
          if not done then
            if #line.items == 0 then
              -- a single word wider than the line: cut it by characters
              local p = it.parts[1]
              local cut = 0
              local acc = ""
              for ch in p.text:gmatch("[%z\1-\127\194-\244][\128-\191]*") do
                if measure(p.font, acc .. ch) > room then break end
                acc = acc .. ch
                cut = #acc
              end
              if cut == 0 then cut = #(p.text:match("^[%z\1-\127\194-\244][\128-\191]*") or p.text) end
              local head = p.text:sub(1, cut)
              local hw = measure(p.font, head)
              line.items[1] = { parts = { { text = head, font = p.font, w = hw, rise = p.rise, style = p.style } },
                                w = hw, sp = 0, word = it.word }
              line.w = hw
              local tail = p.text:sub(cut + 1)
              if tail ~= "" then
                local tw = measure(p.font, tail)
                local rest = { { text = tail, font = p.font, w = tw, rise = p.rise, style = p.style } }
                for k = 2, #it.parts do rest[#rest + 1] = it.parts[k] end
                local total = 0
                for _, q in ipairs(rest) do total = total + q.w end
                items[i] = { parts = rest, w = total, sp = it.sp, word = it.word, cont = true }
              else
                i = i + 1
              end
              close_line(false, false)
            else
              close_line(false, false)
            end
          end
        end
      end
    end
    if #line.items > 0 or #lines == 0 then close_line(true, false) else lines[#lines].last = true end

    -- 3. line boxes with positioned fragments
    local nlines = #lines
    for li, ln in ipairs(lines) do
      local maxpx, asc, desc = st.px, 0, 0
      for _, it in ipairs(ln.items) do
        for _, p in ipairs(it.parts) do
          local a = p.font:ascent() + math.max(0, p.rise)
          local dsc = p.font:descent() - math.min(0, p.rise)
          if a > asc then asc = a end
          if dsc > desc then desc = dsc end
          local fpx = p.font:size()
          if fpx > maxpx and p.rise == 0 then maxpx = fpx end
        end
      end
      if asc == 0 then
        local f = font_of(st)
        asc, desc = f:ascent(), f:descent()
      end
      local lh = math.max(math.floor(maxpx * ctx.spacing + 0.5), asc + desc)
      local base = math.floor((lh - (asc + desc)) / 2 + asc + 0.5)
      local indent = (li == 1) and first_indent or 0
      local room = avail - indent
      local natural = ln.w
      local gaps = #ln.items - 1
      local extra = 0
      local x = para_ml + indent
      local justify = align == "justify" and not ln.last and not ln.hard and gaps > 0
      if justify then
        extra = (room - natural) / gaps
        if extra > st.px * 1.2 then extra = st.px * 1.2 end           -- avoid rivers on very short lines
      elseif align == "center" then x = x + (room - natural) / 2
      elseif align == "right" then x = x + (room - natural) end
      local frags = {}
      for k, it in ipairs(ln.items) do
        for _, p in ipairs(it.parts) do
          frags[#frags + 1] = { x = x, w = p.w, text = p.text, font = p.font, rise = p.rise,
                                invisible = p.style.invisible, link = p.style.link, word = it.word }
          x = x + p.w
        end
        if k < #ln.items then x = x + (it.sp or 0) + extra end
      end
      local box = { kind = "line", h = lh, base = base, frags = frags, word = ln.items[1] and ln.items[1].word or word_no,
                    para_first = li == 1, para_last = li == nlines, para_lines = nlines, keep = para_keep }
      if li == 1 and para_marker then
        local f = font_of(st)
        local mw = measure(f, para_marker)
        table.insert(frags, 1, { x = para_ml + first_indent - mw - st.px * 0.45, text = para_marker, font = f, rise = 0 })
      end
      emit(box)
    end
    para = {}
    para_marker = nil
  end

  local function image_box(href, w_css, s, d)
    local src = resolve(ctx.href, href)
    if not src then return end
    local nw, nh = ctx.image_size(src)
    if not nw or nw < 2 or nh < 2 then return end
    local maxw, maxh = ctx.width, ctx.height
    local w = math.min(maxw, nw * 1.5)
    local pw = d and (d.width or (w_css and w_css .. ""))
    if pw then
      local pct = tostring(pw):match("^([%d%.]+)%%")
      if pct then w = maxw * math.min(100, tonumber(pct)) / 100 end
    end
    if nw < 60 and nh < 60 then w = nw * 1.5 end                  -- decorative / inline icons
    local h = nh * w / nw
    if h > maxh then h = maxh; w = nw * h / nh end
    w, h = math.floor(w), math.floor(h)
    local align = s.align == "center" and "center" or s.align == "right" and "right" or "center"
    emit({ kind = "image", href = src, w = w, h = h, x = align == "center" and (ctx.width - w) // 2 or
           align == "right" and ctx.width - w or 0, word = word_no })
    flow.images[#flow.images + 1] = src
  end

  local list_stack = {}

  local function walk(el, parent_node, ps, ml, mr)
    local elem_index = 0
    for _, child in ipairs(el) do
      if type(child) == "string" then
        if not ps.hidden then
          if para_style == nil then para_style = ps end
          para[#para + 1] = { text = child, style = ps }
        end
      else
        elem_index = elem_index + 1
        local tag = child.tag
        if SKIP[tag] then goto continue end
        local node = new_node(child, parent_node, elem_index)
        local s, d = compute(node, ps, ctx)
        if s.hidden then goto continue end
        local id = child.attr and (child.attr.id or (tag == "a" and child.attr.name))
        if tag == "br" then
          para[#para + 1] = { br = true }
          goto continue
        end
        if tag == "img" or tag == "image" then
          local href = child.attr.src or child.attr.href
          if id then pending_anchors[#pending_anchors + 1] = id end
          if #para > 0 then set_paragraph() end
          for _, a in ipairs(pending_anchors) do flow.anchors[a] = word_no end
          pending_anchors = {}
          image_box(href, child.attr.width, s, d)
          goto continue
        end
        if tag == "hr" then
          if #para > 0 then set_paragraph() end
          add_gap(ctx.px * 0.6)
          emit({ kind = "rule", h = math.max(2, ctx.px // 14), x = ctx.width // 4, w = ctx.width // 2, word = word_no })
          add_gap(ctx.px * 0.6)
          goto continue
        end
        if s.block then
          if #para > 0 then set_paragraph() end
          local mt, mrr, mb, mll = margins(d, s, ctx)
          local brk = d["page-break-before"] or d["break-before"]
          if brk and (brk == "always" or brk == "page" or brk == "left" or brk == "right") then add_break() end
          add_gap(mt)
          if id then flow.anchors[id] = word_no end
          local nml, nmr = ml + mll, mr + mrr
          local marker
          if tag == "ul" or tag == "ol" then
            list_stack[#list_stack + 1] = { ordered = tag == "ol", n = tonumber(child.attr.start or "1") - 1 }
          elseif tag == "li" then
            local L = list_stack[#list_stack]
            if L then
              L.n = L.n + 1
              local lt = s.list
              if lt == "none" then marker = nil
              elseif L.ordered or lt == "decimal" then marker = L.n .. "."
              elseif lt == "square" then marker = "\226\150\170"
              elseif lt == "circle" then marker = "\226\151\166"
              else marker = "\226\128\162" end
            end
          end
          local keep = tag:match("^h%d$") ~= nil
          -- children
          local saved_style, saved_ml, saved_mr, saved_marker, saved_keep = para_style, para_ml, para_mr, para_marker, para_keep
          para_style, para_ml, para_mr, para_marker, para_keep = s, nml, nmr, marker, keep
          walk(child, node, s, nml, nmr)
          if #para > 0 or para_marker then set_paragraph() end
          para_style, para_ml, para_mr, para_marker, para_keep = saved_style, saved_ml, saved_mr, saved_marker, saved_keep
          if tag == "ul" or tag == "ol" then list_stack[#list_stack] = nil end
          add_gap(mb)
          local brk2 = d["page-break-after"] or d["break-after"]
          if brk2 and (brk2 == "always" or brk2 == "page") then add_break() end
        else
          if id then para[#para + 1] = { anchor = id } end
          if para_style == nil then para_style = ps end
          walk(child, node, s, ml, mr)
        end
      end
      ::continue::
    end
  end

  local root_node = { tag = "#root", attr = {} }
  para_style = base_style
  -- start at <body> if present
  local function find_body(el)
    for _, c in ipairs(el) do
      if type(c) == "table" then
        if c.tag == "body" then return c end
        if c.tag == "html" then local b = find_body(c); if b then return b end end
      end
    end
  end
  local body = find_body(dom) or dom
  local body_node = new_node(body, root_node, 1)
  local bs = compute(body_node, base_style, ctx)
  if bs.hidden then bs = base_style end
  para_style = bs
  walk(body, body_node, bs, 0, 0)
  if #para > 0 then set_paragraph() end
  flow.words = word_no
  return flow
end

-- ---------------------------------------------------------------- pagination

function M.paginate(flow, page_h)
  local pages = {}
  local boxes = flow.boxes
  local n = #boxes
  local i = 1
  while i <= n do
    -- skip gaps / breaks at the top of a page
    while i <= n and (boxes[i].kind == "gap" or boxes[i].kind == "break") do i = i + 1 end
    if i > n then break end
    local first, y, last = i, 0, i - 1
    while i <= n do
      local b = boxes[i]
      if b.kind == "break" then i = i + 1; break end
      if y + b.h > page_h then
        if last < first then last = i; i = i + 1 end           -- taller than a page: alone
        break
      end
      y = y + b.h
      last = i
      i = i + 1
    end
    -- orphans / widows / headings at the bottom
    if i <= n and last > first then
      local b = boxes[last]
      -- a heading (keep with next) at the end: move it to the next page
      local k = last
      while k > first and (boxes[k].kind == "gap" or (boxes[k].kind == "line" and boxes[k].keep)) do k = k - 1 end
      if k < last and k >= first and k > first then
        last = k; i = k + 1
      elseif b.kind == "line" and b.para_first and not b.para_last and last > first then
        -- orphan: first line of a paragraph alone at the bottom
        last = last - 1; i = last + 1
      else
        local nb = boxes[i]
        if nb and nb.kind == "line" and nb.para_last and not nb.para_first and b.kind == "line"
           and not b.para_first and (b.para_lines or 0) >= 3 and last - 1 > first then
          -- widow: the last line of a paragraph alone at the top of the next page
          last = last - 1; i = last + 1
        end
      end
    end
    local word = nil
    for k = first, last do if boxes[k].word then word = boxes[k].word; break end end
    pages[#pages + 1] = { first = first, last = last, word = word or 0 }
  end
  if #pages == 0 then pages[1] = { first = 1, last = 0, word = 0 } end
  return pages
end

return M
