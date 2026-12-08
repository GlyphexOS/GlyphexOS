--[[
Lectern: reflowable books (EPUB, KEPUB, MOBI, AZW3, FB2, TXT, HTML, RTF).

The document engine (gx.doc) hands out XHTML chapters; this module lays
them out with typeset.lua, keeps a few chapters in memory, maps positions
(chapter + word number) to pages, draws pages, and counts the pages of the
whole book in the background so "page 12 of 340" can be shown.
]]

local css = require("css")
local T = require("typeset")
local S = gx.screen

local R = {}
R.__index = R

local W, H = S.width(), S.height()
local MARGINS = { narrow = 36, normal = 64, wide = 112 }
local HEADER, FOOTER = 72, 76

function R.new(doc, opts)
  local self = setmetatable({ doc = doc, opts = opts }, R)
  self.info = doc:info()
  self.spine = {}
  local all = doc:spine()
  for _, it in ipairs(all) do if it.linear then self.spine[#self.spine + 1] = it end end
  if #self.spine == 0 then self.spine = all end
  self.index_of = {}
  local total = 0
  for i, it in ipairs(self.spine) do
    self.index_of[it.href] = i
    it.size = math.max(1, it.size or 1)
    it.before = total
    total = total + it.size
  end
  self.total_size = math.max(1, total)
  self.toc = doc:toc()
  for _, t in ipairs(self.toc) do
    if t.href then
      local file, frag = t.href:match("^([^#]*)#?(.*)$")
      t.spine = self.index_of[file]
      t.anchor = frag ~= "" and frag or nil
    end
  end
  self.sheets = {}
  self.chapters = {}           -- spine index -> { flow, pages }
  self.images = {}             -- href -> { w, h } natural sizes
  self.decoded = {}            -- href@wxh -> image (small LRU)
  self.decoded_order = {}
  self.page_counts = {}        -- spine index -> pages (for the book total)
  self.cur = { spine = 1, page = 1 }
  self:set_geometry()
  return self
end

function R:set_geometry()
  local o = self.opts
  local m = MARGINS[o.margins] or MARGINS.normal
  self.x0 = m
  self.y0 = HEADER
  self.tw = W - 2 * m
  self.th = H - HEADER - FOOTER
  self.ctx = {
    width = self.tw, height = self.th, px = o.px, spacing = o.spacing, family = o.family, darken = o.darken,
    justify = o.justify, hyphenate = o.hyphenate, publisher = o.publisher,
    image_size = function(href) return self:image_size(href) end,
  }
  self.signature = table.concat({ o.family, o.px, o.spacing, o.margins, tostring(o.justify), tostring(o.hyphenate),
                                  tostring(o.publisher), o.darken }, "|")
end

-- ---------------------------------------------------------------- resources

function R:image_size(href)
  local s = self.images[href]
  if s == nil then
    local img = self.doc:image(href)
    if img then s = { img:width(), img:height() } else s = false end
    self.images[href] = s
  end
  if s then return s[1], s[2] end
end

function R:image(href, w, h)
  local key = href .. "@" .. w .. "x" .. h
  local img = self.decoded[key]
  if img then return img end
  img = self.doc:image(href)
  if not img then return nil end
  if img:width() ~= w or img:height() ~= h then img = img:scale(w, h) end
  self.decoded[key] = img
  table.insert(self.decoded_order, key)
  if #self.decoded_order > 6 then
    self.decoded[table.remove(self.decoded_order, 1)] = nil
  end
  return img
end

function R:sheet_for(href, dom)
  -- stylesheets linked from this chapter + its <style> blocks
  local links, inline = {}, {}
  local function scan(el)
    for _, c in ipairs(el) do
      if type(c) == "table" then
        if c.tag == "link" and c.attr and (c.attr.rel or ""):lower():find("stylesheet") and c.attr.href then
          links[#links + 1] = T.resolve(href, c.attr.href)
        elseif c.tag == "style" then
          for _, t in ipairs(c) do if type(t) == "string" then inline[#inline + 1] = t end end
        elseif c.tag == "head" or c.tag == "html" then
          scan(c)
        end
      end
    end
  end
  scan(dom)
  local key = table.concat(links, ";") .. "#" .. #table.concat(inline)
  local sh = self.sheets[key]
  if sh then return sh end
  sh = css.new()
  for _, l in ipairs(links) do
    local text = self.doc:read(l)
    if text then sh:add(text) end
  end
  for _, t in ipairs(inline) do sh:add(t) end
  self.sheets[key] = sh
  return sh
end

-- ---------------------------------------------------------------- chapters

function R:chapter(i)
  local ch = self.chapters[i]
  if ch then ch.used = gx.uptime(); return ch end
  local item = self.spine[i]
  local html = item and self.doc:read(item.href)
  local flow
  if html then
    local dom = gx.xml.parse(html)
    html = nil
    self.ctx.href = item.href
    self.ctx.sheet = self.opts.publisher and self:sheet_for(item.href, dom) or nil
    local ok, res = pcall(T.layout, dom, self.ctx)
    if ok then flow = res else gx.warn("layout of " .. item.href .. " failed: " .. tostring(res)) end
  end
  flow = flow or { boxes = {}, anchors = {}, words = 0 }
  local pages = T.paginate(flow, self.th)
  ch = { flow = flow, pages = pages, used = gx.uptime() }
  self.chapters[i] = ch
  self.page_counts[i] = #pages
  -- keep at most 4 chapters
  local n, oldest, ok_i = 0, nil, nil
  for k, c in pairs(self.chapters) do
    n = n + 1
    if k ~= i and (not oldest or c.used < oldest) then oldest = c.used; ok_i = k end
  end
  if n > 4 and ok_i then self.chapters[ok_i] = nil end
  return ch
end

function R:relayout(opts)
  local pos = self:position()
  self.opts = opts
  self:set_geometry()
  self.chapters = {}
  self.page_counts = {}
  self.sheets = {}
  self.decoded, self.decoded_order = {}, {}
  T.reset_fonts()
  self:goto_position(pos)
end

-- ---------------------------------------------------------------- positions

local function page_for_word(pages, w)
  local best = 1
  for k, p in ipairs(pages) do
    if p.word <= w then best = k else break end
  end
  return best
end

function R:position()
  local ch = self:chapter(self.cur.spine)
  local p = ch.pages[self.cur.page]
  return string.format("r1:%d:%d", self.cur.spine, p and p.word or 0)
end

function R:goto_position(pos)
  local s, w = (pos or ""):match("^r1:(%d+):(%d+)$")
  s, w = tonumber(s), tonumber(w)
  if not s or s < 1 or s > #self.spine then self.cur = { spine = 1, page = 1 }; return end
  local ch = self:chapter(s)
  self.cur = { spine = s, page = page_for_word(ch.pages, w) }
end

function R:goto_start() self.cur = { spine = 1, page = 1 } end

function R:goto_end()
  local s = #self.spine
  self.cur = { spine = s, page = #self:chapter(s).pages }
end

function R:goto_spine(i, anchor)
  if i < 1 or i > #self.spine then return false end
  local ch = self:chapter(i)
  local page = 1
  if anchor and ch.flow.anchors[anchor] then page = page_for_word(ch.pages, ch.flow.anchors[anchor]) end
  self.cur = { spine = i, page = page }
  return true
end

-- href relative to the current chapter ("ch2.xhtml#n12", "#n12")
function R:goto_href(href)
  local file, frag = href:match("^([^#]*)#?(.*)$")
  local i
  if file == "" then i = self.cur.spine
  else i = self.index_of[T.resolve(self.spine[self.cur.spine].href, file)] or self.index_of[file] end
  if not i then return false end
  return self:goto_spine(i, frag ~= "" and frag or nil)
end

function R:goto_fraction(f)
  f = math.max(0, math.min(1, f))
  local target = f * self.total_size
  for i, it in ipairs(self.spine) do
    if target < it.before + it.size or i == #self.spine then
      local ch = self:chapter(i)
      local within = (target - it.before) / it.size
      self.cur = { spine = i, page = math.max(1, math.min(#ch.pages, math.floor(within * #ch.pages) + 1)) }
      return
    end
  end
end

function R:next()
  local ch = self:chapter(self.cur.spine)
  if self.cur.page < #ch.pages then self.cur.page = self.cur.page + 1; return true end
  for i = self.cur.spine + 1, #self.spine do
    local c = self:chapter(i)
    if #c.flow.boxes > 0 then self.cur = { spine = i, page = 1 }; return true end
  end
  return false
end

function R:prev()
  if self.cur.page > 1 then self.cur.page = self.cur.page - 1; return true end
  for i = self.cur.spine - 1, 1, -1 do
    local c = self:chapter(i)
    if #c.flow.boxes > 0 then self.cur = { spine = i, page = #c.pages }; return true end
  end
  return false
end

function R:at_end()
  local ch = self:chapter(self.cur.spine)
  if self.cur.page < #ch.pages then return false end
  for i = self.cur.spine + 1, #self.spine do if (self.spine[i].size or 0) > 600 then return false end end
  return true
end

function R:progress()
  local it = self.spine[self.cur.spine]
  local ch = self:chapter(self.cur.spine)
  local within = #ch.pages > 0 and (self.cur.page - 1) / #ch.pages or 0
  if self:at_end() then return 1 end
  return (it.before + within * it.size) / self.total_size
end

-- current TOC entry (deepest whose start is at or before the current page)
function R:toc_index()
  local ch = self:chapter(self.cur.spine)
  local word = ch.pages[self.cur.page] and ch.pages[self.cur.page].word or 0
  local best
  for k, t in ipairs(self.toc) do
    if t.spine then
      if t.spine < self.cur.spine then best = k
      elseif t.spine == self.cur.spine then
        local aw = t.anchor and ch.flow.anchors[t.anchor] or 0
        if aw <= word then best = k end
      end
    end
  end
  return best
end

function R:chapter_title()
  local k = self:toc_index()
  return k and self.toc[k].title or self.info.title or ""
end

function R:chapter_pages()
  local ch = self:chapter(self.cur.spine)
  return self.cur.page, #ch.pages
end

-- whole-book page numbers, once every chapter has been counted
function R:book_pages()
  local total, before = 0, 0
  for i = 1, #self.spine do
    local n = self.page_counts[i]
    if not n then return nil end
    if i < self.cur.spine then before = before + n end
    total = total + n
  end
  return before + self.cur.page, total
end

-- Count the pages of one more chapter (background work). Returns true when done.
function R:count_step()
  for i = 1, #self.spine do
    if not self.page_counts[i] then
      local flow_ok, err = pcall(function()
        local had = self.chapters[i]
        self:chapter(i)
        if not had and i ~= self.cur.spine then self.chapters[i] = nil end
      end)
      if not flow_ok then self.page_counts[i] = 1; gx.warn(tostring(err)) end
      return false
    end
  end
  return true
end

-- ---------------------------------------------------------------- drawing

function R:draw(night)
  local fg, bg = night and 255 or 0, night and 0 or 255
  S.fill(0, 0, W, H, bg)
  local ch = self:chapter(self.cur.spine)
  local page = ch.pages[self.cur.page]
  self.hit = {}
  if page then
    local boxes = ch.flow.boxes
    local y = self.y0
    for k = page.first, page.last do
      local b = boxes[k]
      if b.kind == "line" then
        for _, f in ipairs(b.frags) do
          if not f.invisible then
            local fy = math.floor(y + b.base - f.font:ascent() - f.rise + 0.5)
            S.text(self.x0 + f.x, fy, f.text, f.font, fg)
            if f.link then
              S.fill(math.floor(self.x0 + f.x), y + b.base + 3, math.floor(f.w + 0.5), 2, night and 200 or 90)
              self.hit[#self.hit + 1] = { x = self.x0 + f.x, y = y, w = f.w, h = b.h, link = f.link }
            end
          end
        end
      elseif b.kind == "image" then
        local img = self:image(b.href, b.w, b.h)
        if img then
          if night then img:invert() end
          S.image(img, math.floor(self.x0 + b.x), math.floor(y))
          if night then img:invert() end
        end
      elseif b.kind == "rule" then
        S.fill(math.floor(self.x0 + b.x), math.floor(y + b.h // 2), b.w, math.max(2, b.h // 2), night and 200 or 60)
      end
      y = y + b.h
    end
  end
end

-- the link under (x, y), with some slack for fingers
function R:link_at(x, y)
  for _, h in ipairs(self.hit or {}) do
    if x >= h.x - 20 and x <= h.x + h.w + 20 and y >= h.y - 12 and y <= h.y + h.h + 12 then
      return h.link
    end
  end
end

R.HEADER, R.FOOTER = HEADER, FOOTER
return R
