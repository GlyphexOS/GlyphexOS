--[[
Lectern: how fast the book is really read.

Every page that is shown gets a clock. When it is left, the time decides:

  skipped   gone again faster than anybody reads it (a tap on the way to
            somewhere else, a title page, a jump through the contents): no
            page, no words, no time
  read      it counts. With enough words on it, it also says how fast the
            user reads: words per minute, for this book and overall
  left open much longer than the page needs (the phone rang): it counts with
            a sensible time and says nothing about the speed

Comics have pages instead of words, with their own speed: how long somebody
looks at a picture has nothing to do with how fast they read text.

The time left in the chapter and the book is the words (pages) that are left,
at the speed in this book once there is enough of it, else at the usual speed.
]]

local P = {}
P.__index = P

local FASTEST = 1100          -- words a minute nobody reads at: faster is skipping
local SLOWEST = 55            -- slower: the reader was put down
local TYPICAL = 230           -- before anything is known
local ENOUGH = 1500           -- words (or 25 comic pages) that make a speed of their own

--- P.new{ kind = "text"|"comic"|"document", path =, view = }
function P.new(o)
  local self = setmetatable(o, P)
  self:reset()
  -- what is known from earlier sessions
  self.book = { words = 0, seconds = 0, pages = 0, page_seconds = 0 }
  self.all = { words = 0, seconds = 0, pages = 0, page_seconds = 0 }
  local comics = {}
  if self.kind == "comic" then
    for _, b in ipairs(gx.books.list("comic") or {}) do comics[b.path] = true end
  end
  for _, e in ipairs(gx.books.journal(math.max(0, gx.time.now() - 180 * 86400)) or {}) do
    if e.kind == "session" and e.measured then
      if (e.words or 0) > 0 then
        for _, t in ipairs(e.path == self.path and { self.all, self.book } or { self.all }) do
          t.words = t.words + e.words
          t.seconds = t.seconds + (e.word_seconds or 0)
        end
      end
      local same_kind = self.kind ~= "comic" and not comics[e.path] or comics[e.path]
      if same_kind and e.pages > 0 and (self.kind == "comic" or e.path == self.path) then
        self.all.pages = self.all.pages + e.pages
        self.all.page_seconds = self.all.page_seconds + e.seconds
        if e.path == self.path then
          self.book.pages = self.book.pages + e.pages
          self.book.page_seconds = self.book.page_seconds + e.seconds
        end
      end
    end
  end
  return self
end

function P:reset()
  self.read = { seconds = 0, pages = 0, words = 0, word_seconds = 0 }
end

--- A page is on the screen: `words` on it (nil for comics), `key` says which
--- page it is, so going back to it is not read twice into the speed.
function P:show(key, words)
  self:leave()
  self.page = { key = key, words = words or 0, since = gx.uptime(), seen = self.seen and self.seen[key] }
end

--- The page is covered (menu, sleep) or comes back.
function P:pause()
  local p = self.page
  if p and p.since then p.spent = (p.spent or 0) + (gx.uptime() - p.since); p.since = nil end
end
function P:resume()
  if self.page and not self.page.since then self.page.since = gx.uptime() end
end

--- The page is left: skipped, read, or put down?
function P:leave()
  local p = self.page
  self.page = nil
  if not p then return end
  local s = ((p.spent or 0) + (p.since and gx.uptime() - p.since or 0)) / 1000
  local r = self.read
  if self.kind == "text" and p.words > 0 then
    local least = math.max(1.5, p.words * 60 / FASTEST)
    if s < least then return end
    local most = math.max(20, p.words * 60 / SLOWEST)
    -- put down in the middle of a page: the time the page usually takes
    local took = s <= most and s or p.words * 60 / self:wpm() * 1.3
    r.seconds = r.seconds + took
    r.pages = r.pages + 1
    if not p.seen then
      if s <= most and p.words >= 25 then
        r.words = r.words + p.words
        r.word_seconds = r.word_seconds + took
        self.book.words, self.book.seconds = self.book.words + p.words, self.book.seconds + took
        self.all.words, self.all.seconds = self.all.words + p.words, self.all.seconds + took
      end
      self.seen = self.seen or {}
      self.seen[p.key] = true
    end
    return
  end
  -- pictures, comics, pages of a PDF
  if s < (self.kind == "document" and 2 or 1.2) then return end
  local took = math.min(s, self.kind == "comic" and 120 or 300)
  r.seconds = r.seconds + took
  r.pages = r.pages + 1
  if not p.seen and s <= took then
    self.book.pages, self.book.page_seconds = self.book.pages + 1, self.book.page_seconds + took
    self.all.pages, self.all.page_seconds = self.all.pages + 1, self.all.page_seconds + took
  end
  self.seen = self.seen or {}
  self.seen[p.key] = true
end

--- What was read since the last call (for gx.reader.save), the page on the
--- screen not included.
function P:take(words_total, words_left)
  local r = self.read
  self:reset()
  r.seconds = math.floor(r.seconds + 0.5)
  r.word_seconds = math.floor(r.word_seconds + 0.5)
  r.words_total, r.words_left = words_total or 0, words_left or 0
  return r
end

--- Words a minute in this book, mixed with the usual speed until there is
--- enough of it.
function P:wpm()
  local usual = self.all.words >= ENOUGH and self.all.seconds > 0 and self.all.words * 60 / self.all.seconds or TYPICAL
  local b = self.book
  if b.words <= 0 or b.seconds <= 0 then return usual end
  local own = b.words * 60 / b.seconds
  local w = math.min(1, b.words / ENOUGH)
  return own * w + usual * (1 - w)
end

--- Seconds for a page of a comic or a PDF.
function P:page_seconds()
  local start = self.kind == "comic" and 12 or 90
  local usual = self.all.pages >= 25 and self.all.page_seconds / self.all.pages or start
  local b = self.book
  if b.pages <= 0 then return usual end
  local w = math.min(1, b.pages / 25)
  return b.page_seconds / b.pages * w + usual * (1 - w)
end

--- Seconds for so many words / pages.
function P:time_for(words, pages)
  if self.kind == "text" then return words and words * 60 / self:wpm() end
  return pages and pages * self:page_seconds()
end

return P
