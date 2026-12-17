--[[
Lectern: page-based documents (CBZ, CBR, PDF, pictures).

Two ways to fit a page:
  "page"   the whole page on the screen (comics, most PDFs)
  "width"  the page fills the screen width and is read top to bottom in
           steps of ~90 % of the screen (small print, wide pages)
For PDFs, white page margins can be trimmed automatically ("crop"), which
makes the text noticeably larger on a 6" screen.

Pages are rendered by the C engines (gx.doc) and kept in a small cache; the
next page is rendered in the background right after a page is shown, so
turning pages is instant.
]]

local S = gx.screen
local P = {}
P.__index = P

local W, H = S.width(), S.height()

function P.new(doc, opts)
  local self = setmetatable({ doc = doc, opts = opts }, P)
  self.info = doc:info()
  self.n = math.max(1, doc:pages())
  self.cur = 1
  self.yoff = 0
  self.cache, self.order = {}, {}
  self.toc = doc:toc()
  self.is_pdf = self.info.format == "pdf"
  return self
end

function P:set_opts(opts)
  self.opts = opts
  self.cache, self.order = {}, {}
  self.yoff = 0
end

local function key(self, i)
  return i .. "|" .. self.opts.fit .. "|" .. tostring(self.is_pdf and self.opts.crop)
end

-- Render page i for the screen: returns image (and remembers it).
function P:page_image(i)
  local k = key(self, i)
  local img = self.cache[k]
  if img then return img end
  local pw, ph = self.doc:page_size(i)
  if not pw or pw <= 0 then pw, ph = W, H end
  local cx, cy, cw, chh = 0, 0, pw, ph
  if self.is_pdf and self.opts.crop then
    -- find the content box on a small preview, then render only that part
    local ps = math.min(300 / pw, 400 / ph)
    local preview = self.doc:render(i, ps)
    if preview then
      local bx, by, bw, bh = preview:bounds(235)
      if bx then
        local pad = 6
        cx = math.max(0, (bx - pad) / ps)
        cy = math.max(0, (by - pad) / ps)
        cw = math.min(pw - cx, (bw + 2 * pad) / ps)
        chh = math.min(ph - cy, (bh + 2 * pad) / ps)
        if cw < pw * 0.3 or chh < ph * 0.2 then cx, cy, cw, chh = 0, 0, pw, ph end
      end
    end
  end
  local scale
  if self.opts.fit == "width" then scale = W / cw
  else scale = math.min(W / cw, H / chh) end
  local full, err = self.doc:render(i, scale)
  if not full then
    self.error = err
    return nil
  end
  img = full
  if cx > 0 or cy > 0 or cw < pw or chh < ph then
    img = full:crop(math.floor(cx * scale), math.floor(cy * scale), math.ceil(cw * scale), math.ceil(chh * scale)) or full
  end
  self.cache[k] = img
  self.order[#self.order + 1] = k
  while #self.order > 3 do
    local old = table.remove(self.order, 1)
    if old ~= k then self.cache[old] = nil end
  end
  return img
end

function P:prefetch()
  local nxt = self.cur + 1
  if nxt <= self.n and not self.cache[key(self, nxt)] then self:page_image(nxt) end
end

function P:draw(night)
  local bg = night and 0 or 255
  S.fill(0, 0, W, H, bg)
  self.error = nil
  local img = self:page_image(self.cur)
  if not img then
    local f = gx.font.get(28)
    S.text_wrap(60, H // 2 - 60, trf("This page cannot be shown: %s", (self.error or tr("unknown error"))), f, W - 120, 4, 4,
                night and 255 or 0)
    return
  end
  if night then img:invert() end
  local iw, ih = img:width(), img:height()
  if self.opts.fit == "width" and ih > H then
    local maxoff = ih - H
    if self.yoff > maxoff then self.yoff = maxoff end
    S.image(img, (W - iw) // 2, -self.yoff)
  else
    S.image(img, (W - iw) // 2, (H - ih) // 2)
  end
  if night then img:invert() end
end

function P:image_height()
  local img = self.cache[key(self, self.cur)]
  return img and img:height() or H
end

function P:next()
  if self.opts.fit == "width" then
    local ih = self:image_height()
    if self.yoff + H < ih - 4 then
      self.yoff = math.min(ih - H, self.yoff + math.floor(H * 0.9))
      return true
    end
  end
  if self.cur >= self.n then return false end
  self.cur = self.cur + 1
  self.yoff = 0
  return true
end

function P:prev()
  if self.opts.fit == "width" and self.yoff > 0 then
    self.yoff = math.max(0, self.yoff - math.floor(H * 0.9))
    return true
  end
  if self.cur <= 1 then return false end
  self.cur = self.cur - 1
  if self.opts.fit == "width" then
    self:page_image(self.cur)
    self.yoff = math.max(0, self:image_height() - H)
  else
    self.yoff = 0
  end
  return true
end

function P:goto_page(i)
  self.cur = math.max(1, math.min(self.n, i))
  self.yoff = 0
end

function P:goto_start() self:goto_page(1) end
function P:goto_end() self:goto_page(self.n) end

function P:goto_fraction(f)
  self:goto_page(math.floor(f * (self.n - 1) + 0.5) + 1)
end

function P:position() return string.format("p1:%d:%d", self.cur, self.yoff) end

function P:goto_position(pos)
  local p, y = (pos or ""):match("^p1:(%d+):?(%d*)$")
  self:goto_page(tonumber(p) or 1)
  self.yoff = tonumber(y) or 0
end

function P:at_end() return self.cur >= self.n end

function P:progress()
  if self.n <= 1 then return 1 end
  return (self.cur - 1) / (self.n - 1)
end

function P:toc_index()
  local best
  for k, t in ipairs(self.toc) do if t.page and t.page <= self.cur then best = k end end
  return best
end

function P:chapter_title()
  local k = self:toc_index()
  return k and self.toc[k].title or nil
end

function P:book_pages() return self.cur, self.n end
function P:count_step() return true end

return P
