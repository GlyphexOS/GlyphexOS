--[[
Lectern: the reading timer. "I want to read for 30 minutes, tell me when the
time is up": Timer in the menu starts it; when the time is up a banner (with a
little picture, your own message) covers the page until you close it or ask
for a few more minutes. The timer ends when you close the book or the Kobo
goes to sleep - it is for one sitting.

Settings (Settings > Reading > Reading timer, or the timer screen): usual
length, banner picture, message, second line, "let me finish the page".
]]

local ui = require("ui")
local S = gx.screen
local W, H = S.width(), S.height()

local T = {}
local R
local st = { running = false }        -- end_ms, minutes, started_ms, timer, pages0, due

-- settings: Lectern's declared settings (Settings > Reading > Reading timer); if they are
-- not registered (an older settings.ini), a small file of our own keeps them
local own = {}
do
  local t = gx.fs.read("timer.txt")
  for line in (t or ""):gmatch("[^\n]+") do
    local k, v = line:match("^([%w_]+)=(.*)$")
    if k then
      if v == "true" or v == "false" then own[k] = v == "true" else own[k] = tonumber(v) or v end
    end
  end
end
local function P(k, d)
  if own[k] ~= nil then return own[k] end
  local v = gx.package.setting(k, d)
  if v == nil then return d end
  return v
end
local function set(k, v)
  if gx.package.set_setting(k, v) then own[k] = nil
  else own[k] = v end
  local t = {}
  for kk, vv in pairs(own) do t[#t + 1] = kk .. "=" .. tostring(vv) end
  gx.fs.write("timer.txt", table.concat(t, "\n") .. "\n")
end

-- ---------------------------------------------------------------- history (0.9)
-- Every timer that ended goes into a journal shared with the Clock app, which
-- shows the history and can change the presets (Lectern's own settings):
--   ~/.local/share/glyphex/reading-timers.tsv
--   start(UTC) end(UTC) planned_min read_sec outcome pages title path
-- outcome: done (the banner was closed), stopped, sleep, closed (the book was closed)
local HISTORY = (gx.paths and gx.paths.home or "/home/reader") .. "/.local/share/glyphex/reading-timers.tsv"

local function log_session(outcome)
  if not st.started_utc or st.logged then return end
  st.logged = true
  local now = gx.time.now()
  local secs = math.max(0, now - st.started_utc)
  local p0, p1 = st.pages0, pages_now()
  local pages = (p0 and p1 and p1 > p0) and (p1 - p0) or 0
  local b = R and R.book or {}
  local clean = function(v) return (tostring(v or ""):gsub("[\t\n]", " ")) end
  local line = table.concat({ st.started_utc, now, st.planned or st.minutes or 0, secs, outcome, pages,
                              clean(b.title), clean(b.path) }, "\t") .. "\n"
  gx.fs.mkdir(HISTORY:match("^(.*)/[^/]+$"))
  gx.fs.write(HISTORY, line, true)
end
T.HISTORY = HISTORY

function T.init(r) R = r end
function T.running() return st.running end

function T.left_ms()
  if not st.running then return 0 end
  return math.max(0, st.end_ms - gx.uptime())
end

--- "12 min" (for the menu)
function T.label()
  if not st.running then return nil end
  local s = T.left_ms() // 1000
  if s >= 60 then return trf("%s min", (s // 60 + (s % 60 >= 30 and 1 or 0))) end
  return s .. " s"
end

local function pages_now()
  local p = R.view and R.view:book_pages()
  return p
end

-- ---------------------------------------------------------------- the pictures

local ART = {}

function ART.cat(cx, cy)
  -- a cat asleep on a pile of books
  S.rrect(cx - 190, cy + 70, 380, 44, 8, 0x60)
  S.rrect(cx - 170, cy + 30, 340, 44, 8, 0xA0)
  S.fill(cx - 150, cy + 44, 300, 4, ui.WHITE)
  S.circle(cx + 10, cy - 10, 92, 0x50)                   -- body
  S.fill(cx - 100, cy + 10, 220, 30, 0xA0)               -- flatten the bottom on the book
  S.circle(cx - 80, cy - 20, 60, 0x50)                   -- head
  S.triangle(cx - 128, cy - 52, cx - 118, cy - 112, cx - 82, cy - 74, 0x50)    -- ears
  S.triangle(cx - 70, cy - 76, cx - 36, cy - 108, cx - 30, cy - 50, 0x50)
  S.triangle(cx - 118, cy - 64, cx - 113, cy - 96, cx - 94, cy - 74, 0xC0)
  S.triangle(cx - 60, cy - 76, cx - 42, cy - 94, cx - 40, cy - 62, 0xC0)
  S.line(cx - 108, cy - 22, cx - 88, cy - 18, 5, ui.WHITE)   -- closed eyes
  S.line(cx - 68, cy - 18, cx - 48, cy - 22, 5, ui.WHITE)
  S.circle(cx - 78, cy - 2, 6, 0xE0)                     -- nose
  S.line(cx + 90, cy + 30, cx + 150, cy - 30, 22, 0x50)  -- tail
  S.circle(cx + 150, cy - 30, 11, 0x50)
  local f = ui.font(40, true)
  S.text(cx + 60, cy - 150, "z", f, ui.DARK)
  S.text(cx + 100, cy - 190, "z", ui.font(52, true), ui.DARK)
  S.text(cx + 150, cy - 238, "Z", ui.font(64, true), ui.DARK)
end

local function star(x, y, r, g)
  local q = math.floor(r * 0.3 + 0.5)
  S.triangle(x, y - r, x - q, y, x + q, y, g)
  S.triangle(x, y + r, x - q, y, x + q, y, g)
  S.triangle(x - r, y, x, y - q, x, y + q, g)
  S.triangle(x + r, y, x, y - q, x, y + q, g)
end

function ART.moon(cx, cy)
  S.circle(cx - 30, cy, 120, ui.BLACK)
  S.circle(cx + 30, cy - 40, 112, ui.WHITE)
  -- a sleepy face on the crescent
  S.line(cx - 112, cy - 4, cx - 90, cy + 4, 5, ui.WHITE)
  S.circle(cx - 92, cy + 50, 8, 0x90)
  star(cx + 140, cy - 90, 30, ui.BLACK)
  star(cx + 190, cy + 20, 18, ui.DARK)
  star(cx + 90, cy + 90, 22, ui.BLACK)
  star(cx - 180, cy - 110, 16, ui.DARK)
  star(cx + 40, cy - 160, 12, ui.DARK)
end

function ART.tea(cx, cy)
  S.rrect(cx - 200, cy + 92, 400, 30, 15, 0x60)                 -- saucer
  S.rrect(cx - 130, cy - 40, 220, 140, 40, 0x30)                -- cup
  S.fill(cx - 130, cy - 40, 220, 40, 0x30)
  S.circle(cx + 110, cy + 20, 46, 0x30, 16)                     -- handle
  S.fill(cx - 116, cy - 36, 192, 14, 0x90)                      -- tea
  S.circle(cx - 20, cy + 40, 30, 0x60)                          -- a heart on the cup
  for i = 0, 2 do                                               -- steam
    local x = cx - 80 + i * 60
    S.line(x, cy - 60, x + 18, cy - 100, 7, ui.MID)
    S.line(x + 18, cy - 100, x, cy - 140, 7, ui.MID)
    S.line(x, cy - 140, x + 18, cy - 180, 7, ui.MID)
  end
end

function ART.worm(cx, cy)
  -- an open book
  S.triangle(cx - 220, cy + 110, cx, cy + 130, cx, cy - 30, 0xB0)
  S.triangle(cx - 220, cy + 110, cx - 220, cy - 50, cx, cy - 30, 0xB0)
  S.triangle(cx + 220, cy + 110, cx, cy + 130, cx, cy - 30, 0x90)
  S.triangle(cx + 220, cy + 110, cx + 220, cy - 50, cx, cy - 30, 0x90)
  for i = 0, 3 do
    S.line(cx - 190, cy - 10 + i * 26, cx - 30, cy + i * 26, 3, ui.WHITE)
    S.line(cx + 30, cy + i * 26, cx + 190, cy - 10 + i * 26, 3, ui.WHITE)
  end
  -- the worm, peeking out with glasses
  for i = 0, 4 do S.circle(cx - 40 + i * 34, cy - 60 - (i % 2) * 14, 30, 0x40) end
  S.circle(cx + 130, cy - 110, 48, 0x40)
  S.circle(cx + 112, cy - 116, 17, ui.WHITE)
  S.circle(cx + 152, cy - 116, 17, ui.WHITE)
  S.circle(cx + 112, cy - 116, 17, ui.BLACK, 4)
  S.circle(cx + 152, cy - 116, 17, ui.BLACK, 4)
  S.line(cx + 129, cy - 116, cx + 135, cy - 116, 4, ui.BLACK)
  S.circle(cx + 114, cy - 114, 6, ui.BLACK)
  S.circle(cx + 150, cy - 114, 6, ui.BLACK)
  S.line(cx + 116, cy - 86, cx + 144, cy - 86, 5, ui.WHITE)
end

function ART.sun(cx, cy)
  S.circle(cx, cy, 80, 0x60)
  for k = 0, 11 do
    local a = k * math.pi / 6
    S.line(math.floor(cx + math.cos(a) * 110), math.floor(cy + math.sin(a) * 110),
           math.floor(cx + math.cos(a) * 160), math.floor(cy + math.sin(a) * 160), 12, 0x60)
  end
  S.circle(cx - 28, cy - 14, 9, ui.WHITE)
  S.circle(cx + 28, cy - 14, 9, ui.WHITE)
  S.line(cx - 30, cy + 26, cx, cy + 40, 6, ui.WHITE)
  S.line(cx, cy + 40, cx + 30, cy + 26, 6, ui.WHITE)
end

function ART.plain(cx, cy)
  S.circle(cx, cy, 120, ui.BLACK, 10)
  S.line(cx, cy, cx, cy - 80, 10, ui.BLACK)
  S.line(cx, cy, cx + 56, cy + 30, 10, ui.BLACK)
  S.circle(cx, cy, 12, ui.BLACK)
end

T.STYLES = { { id = "cat", label = tr("Sleepy cat") }, { id = "moon", label = tr("Moon and stars") }, { id = "tea", label = tr("Cup of tea") },
             { id = "worm", label = tr("Bookworm") }, { id = "sun", label = tr("Sunny day") }, { id = "plain", label = tr("Plain") } }

-- ---------------------------------------------------------------- the banner

-- centred, wrapped text; returns the height used
local function center_wrap(x, y, w, text, f, gray, max_lines, gap)
  local lines, cur = {}, ""
  for word in text:gmatch("%S+") do
    local try = cur == "" and word or (cur .. " " .. word)
    if f:width(try) > w and cur ~= "" then lines[#lines + 1] = cur; cur = word else cur = try end
  end
  if cur ~= "" then lines[#lines + 1] = cur end
  local lh = f:height() + (gap or 6)
  for i = 1, math.min(#lines, max_lines or 3) do
    S.text(x + (w - f:width(lines[i])) // 2, y + (i - 1) * lh, lines[i], f, gray)
  end
  return math.min(#lines, max_lines or 3) * lh
end

local function duration_text(min)
  if min < 60 then return trn("%s minute", "%s minutes", min) end
  local h, m = min // 60, min % 60
  return trn("%s hour", "%s hours", h) .. (m > 0 and (trf(" %s min", m)) or "")
end

local function show_banner(preview)
  local style = P("timer_style", "cat")
  local msg = P("timer_message", tr("Time for a break!"))
  if msg == "" then msg = tr("Time for a break!") end
  local note = P("timer_note", "")
  local read_min = preview and (P("timer_minutes", 30)) or math.floor((gx.uptime() - (st.started_ms or gx.uptime())) / 60000 + 0.5)
  if note == "" then
    note = trf("You read for %s", duration_text(math.max(1, read_min)))
    local p0, p1 = st.pages0, pages_now()
    if not preview and p0 and p1 and p1 > p0 then note = note .. " · " .. (p1 - p0) .. (p1 - p0 == 1 and tr(" page") or tr(" pages")) end
    note = note .. "."
  end
  local ov = { x = 0, y = 0, w = W, h = H, kind = "modal", modal = true, views = {} }
  local cw, ch = W - 120, 1000
  local x0, y0 = 60, (H - ch) // 2
  function ov.draw()
    S.fill(0, 0, W, H, ui.WHITE)
    -- a soft frame
    for i = 0, 3 do S.rrect_outline(x0 + i * 10, y0 + i * 10, cw - i * 20, ch - i * 20, 40 - i * 6, 3, i == 0 and ui.BLACK or ui.LIGHT) end
    local art = ART[style] or ART.cat
    art(W // 2, y0 + 330)
    local f, fs = ui.font(52, true), ui.font(30)
    local ty = y0 + 560
    ty = ty + center_wrap(x0 + 60, ty, cw - 120, msg, f, ui.BLACK, 3, 8) + 20
    center_wrap(x0 + 60, ty, cw - 120, note, fs, ui.DARK, 3, 6)
    for _, v in ipairs(ov.views) do v:draw() end
  end
  local bw = (cw - 180) // 2
  local by = y0 + ch - 160
  local more = ui.Button{ x = x0 + 60, y = by, w = bw, h = 100, label = preview and tr("Close") or tr("5 more minutes") }
  local done = ui.Button{ x = x0 + 120 + bw, y = by, w = bw, h = 100, label = preview and tr("OK") or tr("Close"), style = "filled" }
  more.on_tap = function()
    ui.close_overlay(ov)
    if not preview then T.start(5, true) end
    ui.request_refresh("full")
  end
  done.on_tap = function()
    ui.close_overlay(ov)
    if not preview then log_session("done") end
    ui.request_refresh("full")
  end
  ov.views = { more, done }
  ov.on_tap = function() return true end
  ui.open_overlay(ov)
  ui.request_refresh("full")
end
T.preview = function() show_banner(true) end

local function fire()
  st.timer = nil
  if not st.running then return end
  if P("timer_finish_page", false) and not st.due then
    st.due = true                        -- shown at the next page turn (T.on_page_turn)
    return
  end
  st.running = false
  show_banner(false)
end

--- the reader turned a page (for "let me finish the page")
function T.on_page_turn()
  if st.running and st.due then
    st.running, st.due = false, false
    ui.after(30, function() show_banner(false) end)
    return true
  end
  return false
end

function T.start(minutes, extra)
  if st.timer then ui.cancel(st.timer) end
  local now = gx.uptime()
  if not extra or not st.started_ms then
    st.started_ms = now; st.pages0 = pages_now()
    st.started_utc, st.planned, st.logged = gx.time.now(), minutes, false
  else
    st.planned = (st.planned or 0) + minutes
  end
  st.running, st.due, st.minutes = true, false, minutes
  st.end_ms = now + minutes * 60000
  st.timer = ui.after(minutes * 60000, fire)
  ui.toast(extra and (tr("5 more minutes")) or (trf("Reading timer: %s", duration_text(minutes))), 1800)
end

function T.stop(quiet, outcome)
  if st.running then log_session(outcome or (quiet and "sleep" or "stopped")) end
  if st.timer then ui.cancel(st.timer) end
  st.timer, st.running, st.due, st.started_ms = nil, false, false, nil
  if not quiet then ui.toast(tr("Reading timer stopped"), 1500) end
end

--- the Kobo goes to sleep: the timer is for one sitting
function T.on_sleep() if st.running then T.stop(true) elseif st.started_utc and not st.logged then log_session("done") end end
--- the book is closed
function T.on_close()
  if st.running then T.stop(true, "closed") elseif st.started_utc and not st.logged then log_session("done") end
end

-- ---------------------------------------------------------------- the timer screen

function T.open()
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = tr("Reading timer") })
  local minutes = P("timer_minutes", 30)
  local M = 40
  local Info = ui.class(ui.View)
  function Info:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local f, fb, fs = ui.font(28), ui.font(28, true), ui.font(24)
    if st.running then
      S.rrect(M, self.y + 10, W - 2 * M, 150, 24, ui.LIGHT)
      S.text(M + 30, self.y + 30, tr("Running"), fs, ui.DARK)
      S.text(M + 30, self.y + 70, trf("%s left", T.label()), ui.font(48, true))
    end
    local y = self.y + (st.running and 190 or 20)
    S.text(M, y, tr("Read for"), fb)
    S.text_wrap(M, y + 250, tr("When the time is up a banner covers the page until you close it. The timer stops when you close the book or the Kobo goes to sleep."), fs, W - 2 * M, 4, 6, ui.DARK)
  end
  local info = scr:add(Info{ x = 0, y = 112, w = W, h = 520 })
  local y = 112 + (st.running and 190 or 20) + 56
  -- quick choices
  local presets = { 5, 10, 15, 20, 30, 45, 60, 90 }
  local pw = (W - 2 * M - 3 * 16) // 4
  local stepper
  for i, m in ipairs(presets) do
    local b = scr:add(ui.Button{ x = M + ((i - 1) % 4) * (pw + 16), y = y + ((i - 1) // 4) * 86, w = pw, h = 72,
      label = m < 60 and (trf("%s min", m)) or (m // 60 .. " h" .. (m % 60 > 0 and (" " .. m % 60) or "")),
      font = ui.font(26, true) })
    b.on_tap = function()
      minutes = m
      stepper.value = m
      stepper:redraw("fast")
    end
  end
  stepper = scr:add(ui.Stepper{ x = M, y = y + 180, w = W - 2 * M, h = 96, value = minutes, min = 1, max = 240, step = 1,
    unit = "min", on_change = function(_, v) minutes = v end })
  -- banner
  local by = 112 + 540
  local Banner = ui.class(ui.View)
  function Banner:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.fill(M, self.y, W - 2 * M, 1, ui.LIGHT)
    local f, fb, fs = ui.font(26), ui.font(28, true), ui.font(22)
    S.text(M, self.y + 24, tr("Banner"), fb)
    local style = P("timer_style", "cat")
    local name = style
    for _, s in ipairs(T.STYLES) do if s.id == style then name = s.label end end
    local rows = {
      { tr("Picture"), name },
      { tr("Message"), P("timer_message", tr("Time for a break!")) },
      { tr("Second line"), P("timer_note", "") ~= "" and P("timer_note", "") or tr("How long you read") },
      { tr("Let me finish the page"), P("timer_finish_page", false) and tr("On") or tr("Off") },
    }
    self.rows = {}
    local ry = self.y + 76
    for _, r in ipairs(rows) do
      S.text(M, ry + 22, r[1], f, ui.DARK)
      S.text_ellipsis(W // 2 - 40, ry + 22, r[2], ui.font(26, true), W // 2 - M + 40)
      self.rows[#self.rows + 1] = { y = ry, h = 76 }
      ry = ry + 76
      S.fill(M, ry - 1, W - 2 * M, 1, ui.LIGHT)
    end
  end
  local banner = scr:add(Banner{ x = 0, y = by, w = W, h = 400 })
  function banner:on_tap(x, y)
    for i, r in ipairs(self.rows or {}) do
      if y >= r.y and y < r.y + r.h then
        if i == 1 then
          ui.choose{ title = tr("Banner picture"), options = T.STYLES, selected = P("timer_style", "cat"),
            on_choose = function(id) set("timer_style", id) end }
        elseif i == 2 then
          ui.ask_text{ title = tr("Message"), text = P("timer_message", tr("Time for a break!")), max_len = 60,
            on_done = function(t) set("timer_message", t ~= "" and t or tr("Time for a break!")) end }
        elseif i == 3 then
          ui.ask_text{ title = tr("Second line"), text = P("timer_note", ""), placeholder = tr("Empty: how long you read"),
            max_len = 80, on_done = function(t) set("timer_note", t) end }
        else
          set("timer_finish_page", not P("timer_finish_page", false))
          self:redraw("text")
        end
        return
      end
    end
  end
  -- buttons
  local bw = (W - 3 * M) // 2
  scr:add(ui.Button{ x = M, y = H - 130, w = bw, h = 100, label = st.running and tr("Stop timer") or tr("Preview banner"),
    on_tap = function()
      if st.running then T.stop(); ui.pop_screen() else T.preview() end
    end })
  scr:add(ui.Button{ x = 2 * M + bw, y = H - 130, w = bw, h = 100, label = st.running and tr("Restart") or tr("Start"),
    style = "filled", on_tap = function()
      set("timer_minutes", minutes)
      ui.pop_screen()
      T.start(minutes)
    end })
  ui.push_screen(scr)
end

return T
