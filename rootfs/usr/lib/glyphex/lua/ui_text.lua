--[[
GlyphexOS UI toolkit: text input (loaded by ui.lua; use it through `ui`).

  ui.Keyboard{...}     on-screen keyboard (letters, numbers, symbols, accents)
  ui.TextEdit{...}     a text field / multi-line editor with a cursor
  ui.edit_text{...}    a whole-screen editor: title bar, text, keyboard
  ui.ask_text{...}     same, for one line (names, passwords, search)

E Ink notes: keys and typed text are shown with the 4-level "typing"
refresh (~260 ms); when typing pauses for a moment the text area is
redrawn with the normal 16-level refresh so it is crisp again, and after a
burst of typing the keyboard gets a short flashing clean-up ("clean") so
fast updates never build up into unreadable keys. Keys are pure black and
white (no gray), which the fast waveforms show cleanly.
Full reference: docs/sdk/ui-toolkit.md.
]]

local ui = package.loaded.ui
local S = gx.screen

local function utf8_prev(s, i)          -- byte index of the codepoint before byte i (1-based end)
  if i <= 0 then return 0 end
  local j = i
  repeat j = j - 1 until j <= 0 or (s:byte(j + 1) & 0xC0) ~= 0x80
  return j
end

local function utf8_next(s, i)
  if i >= #s then return #s end
  local j = i + 1
  while j < #s and (s:byte(j + 1) & 0xC0) == 0x80 do j = j + 1 end
  return j
end

-- ---------------------------------------------------------------- Keyboard

local LAYOUTS = {
  abc = {
    { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p" },
    { "a", "s", "d", "f", "g", "h", "j", "k", "l", indent = 0.5 },
    { { "shift", 1.5 }, "z", "x", "c", "v", "b", "n", "m", { "back", 1.5 } },
  },
  ["123"] = {
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" },
    { "-", "/", ":", ";", "(", ")", "€", "&", "@", "\"" },
    { { "#+=", 1.5 }, "?", "!", "'", "%", "+", "=", "*", { "back", 1.5 } },
  },
  ["#+="] = {
    { "[", "]", "{", "}", "#", "^", "_", "\\", "|", "~" },
    { "<", ">", "£", "$", "¥", "•", "°", "§", "©", "®" },
    { { "123", 1.5 }, "…", "–", "—", "«", "»", "¿", "¡", { "back", 1.5 } },
  },
}

-- long-press a key for these
local ACCENTS = {
  a = { "à", "á", "â", "ä", "æ", "ã", "å" }, e = { "è", "é", "ê", "ë" }, i = { "ì", "í", "î", "ï" },
  o = { "ò", "ó", "ô", "ö", "õ", "ø" }, u = { "ù", "ú", "û", "ü" }, c = { "ç" }, n = { "ñ" }, s = { "ß" },
  y = { "ý", "ÿ" }, ["-"] = { "–", "—", "_" }, ["'"] = { "’", "‘", "`" }, ["\""] = { "“", "”", "«", "»" },
  ["."] = { "…", "·" }, [","] = { ";" }, ["?"] = { "¿" }, ["!"] = { "¡" }, ["€"] = { "$", "£", "¥" },
}

-- The second alphabet of the keyboard: the layout of the system's language
-- (ui_layouts.lua). ui.keyboard_alt remembers which one is shown.
local layouts = require("ui_layouts")
local function alt_layout() return layouts[gx.i18n.code] end
local latin_rows, alt_rows
do
  local alt = alt_layout()
  if alt and alt.latin then                              -- a Latin alphabet with letters of its own: replaces QWERTY
    LAYOUTS.abc = { alt.rows[1], alt.rows[2], alt.rows[3] }
    table.insert(LAYOUTS.abc[3], 1, { "shift", 1.5 })
    table.insert(LAYOUTS.abc[3], { "back", 1.5 })
  elseif alt then
    LAYOUTS.alt = { alt.rows[1], alt.rows[2], alt.rows[3] }
    table.insert(LAYOUTS.alt[3], 1, { "shift", 1.5 })
    table.insert(LAYOUTS.alt[3], { "back", 1.5 })
  end
end
if ui.keyboard_alt == nil then ui.keyboard_alt = LAYOUTS.alt ~= nil and not (alt_layout() or {}).romaji end

--[[ Keyboard{ x=0, y=H-height, w=W, on_text=fn(str), on_backspace=fn(), on_enter=fn(),
               on_move=fn(dir) (cursor ‹ ›), enter_label="Done", multiline,
               on_hide=fn() (adds a "hide keyboard" key) }
     Height: ui.Keyboard.HEIGHT. ]]
local Keyboard = ui.class(ui.View)
ui.Keyboard = Keyboard
Keyboard.HEIGHT = 4 * 108 + 24

function Keyboard:init()
  ui.View.init(self)
  self.w = self.w > 0 and self.w or ui.W
  self.h = Keyboard.HEIGHT
  self.y = self.y > 0 and self.y or (ui.H - self.h)
  self.layer = LAYOUTS.alt and ui.keyboard_alt and not self.latin and "alt" or "abc"
  self.no_mirror = true   -- keys stay where they are in right-to-left languages
  self.shift = false      -- one capital
  self.caps = false       -- caps lock (double-tap shift)
  self.keys = {}
  self:layout()
end

function Keyboard:layout()
  local pad, gap, kh = 8, 8, 100
  local unit = (self.w - 2 * pad) / 10
  local keys = {}
  local rows = LAYOUTS[self.layer]
  local widest = 10
  for _, row in ipairs(rows) do
    local n = (row.indent or 0) * 2
    for _, k in ipairs(row) do n = n + (type(k) == "table" and k[2] or 1) end
    widest = math.max(widest, n)
  end
  for r, row in ipairs(rows) do
    local unit = (self.w - 2 * pad) / widest
    local n = 0
    for _, k in ipairs(row) do n = n + (type(k) == "table" and k[2] or 1) end
    local x = self.x + pad + (widest - n) / 2 * unit
    local y = self.y + 12 + (r - 1) * (kh + gap)
    for _, k in ipairs(row) do
      local id, wu = k, 1
      if type(k) == "table" then id, wu = k[1], k[2] end
      keys[#keys + 1] = { id = id, x = math.floor(x + gap / 2), y = y, w = math.floor(wu * unit - gap), h = kh }
      x = x + wu * unit
    end
  end
  -- bottom row: layer | [hide] | ‹ | , | space | . | › | enter
  local y = self.y + 12 + 3 * (kh + gap)
  local x = self.x + pad
  local letters = self.layer == "abc" or self.layer == "alt"
  local bottom = { { letters and "123" or "letters", 1.5 }, { "left", 1 }, { ",", 1 },
                   { "space", 3 }, { ".", 1 }, { "right", 1 }, { "enter", 1.5 } }
  local alt = LAYOUTS.alt and alt_layout()
  if alt and self.layer == "alt" and alt.swap then for _, k in ipairs(bottom) do k[1] = alt.swap[k[1]] or k[1] end end
  local space = 3
  if alt then table.insert(bottom, 2, { "lang", 1 }); space = space - 1 end
  if self.on_hide then table.insert(bottom, 2, { "hide", 1 }); space = space - 1 end
  for _, k in ipairs(bottom) do if k[1] == "space" then k[2] = space end end
  for _, k in ipairs(bottom) do
    keys[#keys + 1] = { id = k[1], x = math.floor(x + gap / 2), y = y, w = math.floor(k[2] * unit - gap), h = kh }
    x = x + k[2] * unit
  end
  self.keys = keys
end

function Keyboard:char_of(id)
  local alt = self.layer == "alt" and alt_layout() or (alt_layout() or {}).latin and alt_layout()
  if alt and #id > 0 and (self.shift or self.caps) and (self.layer == "alt" or self.layer == "abc") then
    if alt.shift then return alt.shift[id] or id end
    return (alt.upper or {})[id] or layouts.upper(id)
  end
  if #id > 0 and utf8.len(id) == 1 and (self.shift or self.caps) and self.layer == "abc" then return id:upper() end
  return id
end

function Keyboard:draw_key(k, pressed)
  local special = not (utf8.len(k.id) == 1 or k.id == "space")
  local filled = pressed or (k.id == "shift" and (self.shift or self.caps))
  S.fill(k.x - 3, k.y - 3, k.w + 6, k.h + 6, ui.WHITE)
  -- black and white only: gray key backgrounds turned into noise under the
  -- fast (DU4) updates, special keys get a thicker frame instead
  if filled then S.rrect(k.x, k.y, k.w, k.h, 14, ui.BLACK)
  else
    S.rrect(k.x, k.y, k.w, k.h, 14, ui.WHITE)
    S.rrect_outline(k.x, k.y, k.w, k.h, 14, special and 4 or 2, ui.BLACK)
  end
  local fg = filled and ui.WHITE or ui.BLACK
  local icons = { shift = self.caps and "shift_on" or "shift", back = "backspace", enter = "enter",
                  hide = "keyboard_hide" }
  if icons[k.id] and not (k.id == "enter" and self.enter_label) then
    local ic = ui.icon(icons[k.id], 52)
    if ic then S.image(ic, k.x + (k.w - ic:width()) // 2, k.y + (k.h - ic:height()) // 2, fg) end
    if k.id == "shift" and self.caps then S.fill(k.x + k.w // 2 - 18, k.y + k.h - 18, 36, 5, fg) end
    return
  end
  local label = k.id
  if k.id == "space" then label = tr("space")
  elseif k.id == "lang" then label = self.layer == "alt" and "ABC" or alt_layout().name
  elseif k.id == "letters" then label = LAYOUTS.alt and ui.keyboard_alt and alt_layout().name or "abc"
  elseif k.id == "left" then label = "‹" elseif k.id == "right" then label = "›"
  elseif k.id == "enter" then label = self.enter_label
  else label = self:char_of(k.id) end
  local f = (special or k.id == "space") and ui.font(28, true) or ui.font(40, false)
  if k.id == "left" or k.id == "right" then f = ui.font(48, true) end
  S.text(k.x + (k.w - f:width(label)) // 2, k.y + (k.h - f:height()) // 2, label, f, fg)
  if self:accents_of(k.id) and not special then S.fill(k.x + k.w - 16, k.y + 10, 6, 6, filled and ui.WHITE or ui.BLACK) end
end

function Keyboard:accents_of(id)
  local alt = alt_layout()
  return self.layer == "alt" and alt and (alt.accents or {})[id] or ACCENTS[id]
end

-- keys are drawn one by one between full draws: always at their own place
local draw_key = Keyboard.draw_key
function Keyboard:draw_key(k, pressed)
  ui.unmirrored(self, draw_key, self, k, pressed)
end

function Keyboard:draw_self()
  ui.unmirrored(self, function()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  S.fill(self.x, self.y, self.w, 2, ui.BLACK)
  for _, k in ipairs(self.keys) do draw_key(self, k) end
  end)
end

-- After a pause in typing: draw the keys again; after a burst of key presses
-- clean the keyboard area with one short flash (fast updates leave ghosts
-- that build up until the keys cannot be read).
Keyboard.CLEAN_AFTER = 20          -- key presses
function Keyboard:typed()
  self.presses = (self.presses or 0) + 1
  if self.pause_timer then ui.cancel(self.pause_timer) end
  local root = ui.app.root
  self.pause_timer = ui.after(1400, function()
    self.pause_timer = nil
    if ui.app.root ~= root or self.hidden or ui.top_overlay() then return end
    self:draw()
    if self.presses >= Keyboard.CLEAN_AFTER then
      self.presses = 0
      ui.request_refresh("clean")
    else
      ui.request_refresh("text")
    end
  end)
end

function Keyboard:key_at(x, y)
  for _, k in ipairs(self.keys) do
    if x >= k.x - 4 and x < k.x + k.w + 4 and y >= k.y - 4 and y < k.y + k.h + 4 then return k end
  end
end

-- Korean letters join into syllables and Latin letters into kana while typing:
-- what was typed last is taken back and written again.
function Keyboard:compose(text)
  local alt = alt_layout()
  if self.layer ~= "alt" or not (alt.hangul or alt.romaji) or not self.on_backspace then return false end
  local function replace(n, s)
    for _ = 1, n do self.on_backspace() end
    if s ~= "" then self.on_text(s) end
  end
  if alt.hangul then
    local out, st, again = layouts.hangul(self.writing, text)
    if not out then self.writing = nil return false end
    replace(again and 1 or 0, out)
    self.writing = st
    return true
  end
  local pend = self.writing or ""
  if not text:match("^%l$") then self.writing = nil return false end
  local out, rest = layouts.romaji(pend, text)
  replace(#pend, out)
  self.writing = rest
  return true
end

function Keyboard:emit(text)
  if not self:compose(text) then
    self.writing = nil
    if self.on_text then self.on_text(text) end
  end
  if self.shift and not self.caps then
    self.shift = false
    self:draw_self()
    ui.request_refresh("text")
  end
end

function Keyboard:press(k)
  self:draw_key(k, true)
  ui.request_refresh("typing")
  self:typed()
  local id = k.id
  -- the key is restored when the typed text is shown (same refresh) or shortly after
  local root = ui.app.root
  ui.after(180, function()
    if ui.app.root == root and not ui.top_overlay() and not self.hidden then
      self:draw_key(self:key_at(k.x + 2, k.y + 2) or k); ui.request_refresh("typing")
    end
  end)
  if id == "shift" then
    local now = gx.uptime()
    if self.last_shift and now - self.last_shift < 450 then self.caps = true; self.shift = false
    elseif self.caps then self.caps = false; self.shift = false
    else self.shift = not self.shift end
    self.last_shift = now
    self:draw_self()
    ui.request_refresh("text")             -- all letters change: 16 levels, readable at once
  elseif id == "hide" then if self.on_hide then self.on_hide() end
  elseif id == "back" then self.writing = nil; if self.on_backspace then self.on_backspace() end
  elseif id == "enter" then if self.on_enter then self.on_enter() end
  elseif id == "space" then self:emit(" ")
  elseif id == "left" or id == "right" then
    self.writing = nil
    local back = id == "left"
    if self.layer == "alt" and alt_layout().rtl then back = not back end       -- text runs to the left
    if self.on_move then self.on_move(back and -1 or 1) end
  elseif id == "123" or id == "letters" or id == "#+=" or id == "lang" then
    self.writing = nil
    if id == "lang" then ui.keyboard_alt = self.layer ~= "alt" end
    if id == "lang" or id == "letters" then id = LAYOUTS.alt and ui.keyboard_alt and "alt" or "abc" end
    self.shift, self.caps = false, false
    self.layer = id
    self:layout()
    self:draw_self()
    ui.request_refresh("text")             -- a whole new layout: not with the fast waveform
  else
    self:emit(self:char_of(id))
  end
end

function Keyboard:on_tap(x, y)
  local k = self:key_at(x, y)
  if k then self:press(k) end
end

-- long press: accents / variants in a small strip above the key
function Keyboard:on_long_press(x, y)
  local k = self:key_at(x, y)
  if not k then return end
  if k.id == "back" then                       -- delete the whole word
    if self.on_delete_word then self.on_delete_word() end
    return
  end
  local list = self:accents_of(k.id)
  if not list then self:press(k); return end
  local f = ui.font(40)
  local cw = 96
  local w = #list * cw + 16
  local ox = math.max(8, math.min(ui.W - w - 8, k.x + k.w // 2 - w // 2))
  local oy = k.y - 120
  local kb = self
  local ov = { x = ox, y = oy, w = w, h = 112, kind = "popover" }
  ov.no_mirror = true
  function ov.draw()
    S.rrect(ox - 3, oy - 3, w + 6, 118, 18, ui.BLACK)
    S.rrect(ox, oy, w, 112, 16, ui.WHITE)
    for i, c in ipairs(list) do
      local t = kb:char_of(c)
      S.text(ox + 8 + (i - 1) * cw + (cw - f:width(t)) // 2, oy + (112 - f:height()) // 2, t, f)
      if i > 1 then S.fill(ox + 8 + (i - 1) * cw, oy + 20, 1, 72, ui.LIGHT) end
    end
  end
  function ov.on_tap(tx)
    local i = math.floor((tx - ox - 8) / cw) + 1
    if list[i] then ui.close_overlay(ov); kb:emit(kb:char_of(list[i])) end
    return false
  end
  ui.open_overlay(ov)
  ui.request_refresh("typing")
end

-- ---------------------------------------------------------------- TextEdit

--[[ TextEdit{ x, y, w, h, text="", font, multiline=true, mask=false (passwords),
               placeholder, on_change=fn(edit, text), line_gap=8 }
     Tap to move the cursor. Use :insert(str), :backspace(), :move(d). ]]
local TextEdit = ui.class(ui.View)
ui.TextEdit = TextEdit

function TextEdit:init()
  ui.View.init(self)
  self.text = self.text or ""
  self.font = self.font or ui.font(32)
  if self.multiline == nil then self.multiline = true end
  self.cursor = #self.text
  self.first = 1
  self.line_gap = self.line_gap or 8
  self.pad = self.pad or 20
  self:wrap()
end

function TextEdit:shown_text()
  if self.mask and not self.reveal then return string.rep("•", utf8.len(self.text) or #self.text) end
  return self.text
end

-- Lines as { s = first byte (1-based), e = last byte } of self.text.
function TextEdit:wrap()
  local t, f = self.text, self.font
  local maxw = self.w - 2 * self.pad
  local lines = {}
  if self.mask and not self.reveal then
    lines[1] = { s = 1, e = #t }
    self.lines = lines
    return
  end
  if not self.multiline then
    lines[1] = { s = 1, e = #t }
    self.lines = lines
    return
  end
  local i = 1
  while i <= #t + 1 do
    local nl = t:find("\n", i, true)
    local para_end = nl and nl - 1 or #t
    if para_end < i then
      lines[#lines + 1] = { s = i, e = i - 1, nl = nl ~= nil }
    else
      local s = i
      while s <= para_end do
        local seg = t:sub(s, para_end)
        local n = f:fit(seg, maxw)
        if n >= #seg then
          lines[#lines + 1] = { s = s, e = para_end }
          break
        end
        n = math.max(1, n)
        -- back up to the last space
        local cut = n
        local sp = seg:sub(1, n):match(".*()%s")
        if sp and sp > 1 then cut = sp end
        while cut < #seg and (seg:byte(cut + 1) & 0xC0) == 0x80 do cut = cut + 1 end
        lines[#lines + 1] = { s = s, e = s + cut - 1 }
        s = s + cut
      end
    end
    if not nl then break end
    i = nl + 1
    if i > #t then lines[#lines + 1] = { s = i, e = i - 1 } break end
  end
  if #lines == 0 then lines[1] = { s = 1, e = 0 } end
  self.lines = lines
end

function TextEdit:line_h() return self.font:height() + self.line_gap end
function TextEdit:visible_lines() return math.max(1, (self.h - 2 * self.pad + self.line_gap) // self:line_h()) end

function TextEdit:cursor_line()
  local c = self.cursor
  for k = 1, #self.lines - 1 do
    if c < self.lines[k + 1].s - 1 then return k end
  end
  return #self.lines
end

function TextEdit:keep_cursor_visible()
  local cl = self:cursor_line()
  local n = self:visible_lines()
  if cl < self.first then self.first = cl
  elseif cl >= self.first + n then self.first = cl - n + 1 end
  self.first = math.max(1, math.min(self.first, math.max(1, #self.lines - n + 1)))
end

function TextEdit:draw_self()
  S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
  if self.frame ~= false then S.rrect_outline(self.x, self.y, self.w, self.h, 16, 2, ui.BLACK) end
  local f, lh = self.font, self:line_h()
  local x0, y0 = self.x + self.pad, self.y + self.pad
  if not self.multiline then y0 = self.y + (self.h - f:height()) // 2 end
  if self.text == "" and self.placeholder then
    S.text_ellipsis(x0, y0, self.placeholder, f, self.w - 2 * self.pad, ui.GRAY)
  end
  local shown = self:shown_text()
  local masked = self.mask and not self.reveal
  local cl = self:cursor_line()
  for k = self.first, math.min(#self.lines, self.first + self:visible_lines() - 1) do
    local l = self.lines[k]
    local y = y0 + (k - self.first) * lh
    local str = masked and shown or self.text:sub(l.s, l.e)
    local ox = 0
    if not self.multiline then          -- single line: scroll horizontally to the cursor
      local before = masked and string.rep("•", utf8.len(self.text:sub(1, self.cursor)) or 0) or self.text:sub(1, self.cursor)
      local cw = f:width(before)
      local room = self.w - 2 * self.pad - 8
      if cw > room then
        local cut = 1
        while f:width(before:sub(cut)) > room and cut < #before do cut = utf8_next(before, cut - 1) + 1 end
        ox = f:width(before:sub(1, cut - 1))
        str = str:sub(cut)
        before = before:sub(cut)
      end
      self._ox = ox
    end
    S.text(x0, y, str, f, ui.BLACK)
    -- text that runs against the screen (an English name in an Arabic one)
    local against = not masked and (gx.i18n.is_rtl(str) ~= (S.set_mirror() == true))
    if k == cl and self.focus ~= false then
      local before
      if masked then before = string.rep("•", utf8.len(self.text:sub(1, self.cursor)) or 0)
      else before = self.text:sub(l.s, self.cursor) end
      local cx = x0 + f:width(before) - ox
      if against then cx = x0 + f:width(str) - f:width(before) + ox end
      S.fill(math.floor(cx), y - 2, 3, f:height() + 4, ui.BLACK)
    end
  end
  -- scroll indicator
  local total, n = #self.lines, self:visible_lines()
  if self.multiline and total > n then
    local bh = self.h - 2 * self.pad
    local th = math.max(40, bh * n // total)
    local ty = self.y + self.pad + (bh - th) * (self.first - 1) // math.max(1, total - n)
    S.fill(self.x + self.w - 10, self.y + self.pad, 4, bh, ui.LIGHT)
    S.fill(self.x + self.w - 12, ty, 8, th, ui.DARK)
  end
end

function TextEdit:changed()
  self:wrap()
  self:keep_cursor_visible()
  self:draw()
  ui.request_refresh("typing")
  if self.on_change then self.on_change(self, self.text) end
  -- crisp redraw when typing pauses
  if self.clean_timer then ui.cancel(self.clean_timer) end
  local root = ui.app.root
  self.clean_timer = ui.after(1100, function()
    self.clean_timer = nil
    if ui.app.root == root then self:draw(); ui.request_refresh("text") end
  end)
end

function TextEdit:insert(str)
  if not self.multiline then str = str:gsub("\n", "") end
  if self.max_len and #self.text + #str > self.max_len then return end
  self.text = self.text:sub(1, self.cursor) .. str .. self.text:sub(self.cursor + 1)
  self.cursor = self.cursor + #str
  self:changed()
end

function TextEdit:backspace()
  if self.cursor <= 0 then return end
  local p = utf8_prev(self.text, self.cursor)
  self.text = self.text:sub(1, p) .. self.text:sub(self.cursor + 1)
  self.cursor = p
  self:changed()
end

function TextEdit:delete_word()
  if self.cursor <= 0 then return end
  local before = self.text:sub(1, self.cursor)
  local cut = before:match("^(.-)%S*%s*$") or ""
  self.text = cut .. self.text:sub(self.cursor + 1)
  self.cursor = #cut
  self:changed()
end

function TextEdit:move(d)
  if d < 0 then self.cursor = utf8_prev(self.text, self.cursor) else self.cursor = utf8_next(self.text, self.cursor) end
  self:keep_cursor_visible()
  self:draw()
  ui.request_refresh("typing")
end

function TextEdit:set_text(t)
  self.text = t or ""
  self.cursor = #self.text
  self:wrap()
  self:keep_cursor_visible()
end

function TextEdit:on_tap(x, y)
  local f, lh = self.font, self:line_h()
  local k
  if self.multiline then k = self.first + math.max(0, (y - self.y - self.pad) // lh) else k = 1 end
  k = math.min(k, #self.lines)
  local l = self.lines[k]
  if self.mask and not self.reveal then self.cursor = #self.text
  else
    local seg = self.text:sub(l.s, l.e)
    local rel = x - self.x - self.pad + (self._ox or 0)
    if gx.i18n.is_rtl(seg) ~= (S.set_mirror() == true) then rel = f:width(seg) - rel end
    local best, bi = math.huge, 0
    local i = 0
    while true do
      local d = math.abs(f:width(seg:sub(1, i)) - rel)
      if d < best then best, bi = d, i end
      if i >= #seg then break end
      i = utf8_next(seg, i)
    end
    self.cursor = l.s - 1 + bi
  end
  self:draw()
  ui.request_refresh("typing")
end

-- Hold the text: paste, paste an older clip, copy or cut everything.
function TextEdit:on_long_press(x, y)
  if self.readonly then return end
  ui.text_menu(self, { x = x - 20, y = y - 20, w = 40, h = 40 })
end

function TextEdit:on_swipe(dir)
  local n = self:visible_lines()
  if dir == "up" then self.first = math.min(math.max(1, #self.lines - n + 1), self.first + n - 1)
  elseif dir == "down" then self.first = math.max(1, self.first - n + 1)
  else return end
  self:draw()
  ui.request_refresh("text")
end

-- ---------------------------------------------------------------- clipboard

local function ago(t)
  local now = gx.time.now()
  if not t or t <= 0 or not gx.time.valid() then return nil end
  local d = math.max(0, now - t)
  if d < 60 then return tr("just now") end
  if d < 3600 then return trf("%s min ago", (d // 60)) end
  if d < 86400 then return trf("%s h ago", (d // 3600)) end
  local days = d // 86400
  return days == 1 and tr("yesterday") or trf("%s days ago", days)
end

--- One line about a clipboard entry: where it came from, when, how long.
function ui.clip_describe(e)
  local parts = {}
  if e.source and e.source ~= "" then parts[#parts + 1] = e.source end
  local a = ago(e.time)
  if a then parts[#parts + 1] = a end
  if e.size > 200 then parts[#parts + 1] = ui.size_text(e.size) end
  if e.pinned then parts[#parts + 1] = "pinned" end
  return table.concat(parts, " · ")
end

--[[ ui.clipboard_picker{ title = "Paste", on_pick = fn(text) }: the clipboard
     history (newest first) as a list; tapping one closes the list and hands
     its text to on_pick. ]]
function ui.clipboard_picker(o)
  local items = {}
  for i, e in ipairs(gx.clipboard.history()) do
    items[#items + 1] = { title = e.preview ~= "" and e.preview or tr("(spaces only)"), sub = ui.clip_describe(e),
      check = i == 1, fn = function()
        local text = gx.clipboard.get(e.id)
        ui.pop_screen()
        if text and o.on_pick then o.on_pick(text) end
      end }
  end
  return ui.list_screen{ title = o.title or tr("Paste"), items = items,
    empty = tr("Nothing copied yet. Copy text in an app, or from a computer with the KDE Connect app.") }
end

-- Insert pasted text: one line for single-line fields, cut to the field's
-- maximum length (whole characters).
local function insert_pasted(edit, text)
  if not edit.multiline then text = text:gsub("[\r\n]+", " ") end
  if edit.max_len and #edit.text + #text > edit.max_len then
    local room = edit.max_len - #edit.text
    if room <= 0 then ui.toast(tr("This field is full")); return end
    while room > 0 and (text:byte(room + 1) or 0) & 0xC0 == 0x80 do room = room - 1 end
    text = text:sub(1, room)
    ui.toast(tr("Only the start fitted into this field"), 2500)
  end
  edit:insert(text)
end

-- ---------------------------------------------------------------- emoji

-- the last emoji picked, newest first (shared by every app of this user)
local RECENT = "/home/reader/.local/share/glyphex/emoji-recent.txt"
local function recent_emoji()
  local t = {}
  for e in ((gx.fs.read(RECENT)) or ""):gmatch("[^\n]+") do t[#t + 1] = e end
  return t
end
local function remember_emoji(e)
  local t = { e }
  for _, x in ipairs(recent_emoji()) do if x ~= e and #t < 32 then t[#t + 1] = x end end
  gx.fs.mkdir("/home/reader/.local/share/glyphex")
  gx.fs.write(RECENT, table.concat(t, "\n") .. "\n")
end

--[[ ui.emoji_picker{ on_pick = fn(emoji) }: a screen of emoji by category
     (Recent first), page by page; a tap picks one and closes the screen. The
     emoji button next to Paste in ui.edit_text opens it. ]]
function ui.emoji_picker(o)
  local W, H = ui.W, ui.H
  local ok, cats = pcall(require, "emoji_list")
  if not ok or type(cats) ~= "table" then ui.toast(tr("No emoji on this system")) return end
  local list = {}
  local rec = recent_emoji()
  if #rec > 0 then list[1] = { name = tr("Recent"), table.unpack(rec) } end
  for _, c in ipairs(cats) do list[#list + 1] = c end
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  scr:add(ui.Header{ title = tr("Emoji"), back = function() ui.pop_screen() end })
  local TOP = 112
  local cur = 1
  -- the categories: two rows of tabs
  local Tabs = ui.class(ui.View)
  local per_row = math.ceil(#list / 2)
  function Tabs:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local tw = self.w // per_row
    local f, fb = ui.font(22), ui.font(22, true)
    for i, c in ipairs(list) do
      local r, col = (i - 1) // per_row, (i - 1) % per_row
      local x, y = self.x + col * tw, self.y + r * 70
      local sel = i == cur
      if sel then S.rrect(x + 4, y + 8, tw - 8, 54, 27, ui.BLACK) end
      local ff = sel and fb or f
      S.text_ellipsis(x + 4 + math.max(0, (tw - 8 - ff:width(c.name)) // 2), y + 8 + (54 - ff:height()) // 2, c.name, ff,
        tw - 8, sel and ui.WHITE or ui.BLACK)
    end
    S.fill(self.x, self.y + self.h - 2, self.w, 2, ui.BLACK)
  end
  local tabs = scr:add(Tabs{ x = 0, y = TOP, w = W, h = 146 })
  local grid
  local function items_of(c)
    local t = {}
    for _, e in ipairs(c) do t[#t + 1] = { e = e } end
    return t
  end
  local fe = ui.font(64)
  grid = scr:add(ui.Pager{ x = 0, y = TOP + 146, w = W, h = H - TOP - 146, item_h = 128, cols = 8, items = items_of(list[1]),
    draw_item = function(p, it, x, y, w, h)
      S.text(x + (w - fe:width(it.e)) // 2, y + (h - fe:height()) // 2, it.e, fe, ui.BLACK)
    end })
  grid.press_item = function(p, it, x, y, w, h) S.rrect_outline(x + 6, y + 6, w - 12, h - 12, 16, 3, ui.BLACK) end
  grid.on_item = function(p, it)
    remember_emoji(it.e)
    ui.pop_screen()
    if o and o.on_pick then o.on_pick(it.e) end
  end
  function tabs:on_tap(x, y)
    local tw = self.w // per_row
    local i = ((y - self.y) // 70) * per_row + (x - self.x) // tw + 1
    if list[i] and i ~= cur then
      cur = i
      grid.page = 1
      grid:set_items(items_of(list[i]))
      scr:redraw("text")
    end
  end
  ui.push_screen(scr)
end

-- Paste into a TextEdit: the current clipboard text.
local function paste_into(edit)
  local text = gx.clipboard.get()
  if not text then ui.toast(tr("Nothing copied yet")); return false end
  insert_pasted(edit, text)
  return true
end

--- The menu a long press on a text field shows: paste, older clips, copy all.
function ui.text_menu(edit, anchor)
  local cur, info = gx.clipboard.get()
  local items = {}
  items[#items + 1] = { label = tr("Paste"), sub = cur and info.preview or tr("Nothing copied yet"), disabled = not cur,
                        fn = function() paste_into(edit) end }
  items[#items + 1] = { label = tr("Paste something copied earlier…"), fn = function()
    ui.clipboard_picker{ on_pick = function(t) insert_pasted(edit, t) end }
  end }
  local masked = edit.mask and not edit.reveal
  if edit.text ~= "" and not masked then
    items[#items + 1] = { label = tr("Copy all"), fn = function()
      gx.clipboard.set(edit.text); ui.toast(tr("Copied"), 1500) end }
    items[#items + 1] = { label = tr("Cut all"), fn = function()
      gx.clipboard.set(edit.text); edit:set_text(""); edit:changed(); ui.toast(tr("Cut"), 1500) end }
  end
  ui.menu{ title = tr("Text"), items = items, anchor = anchor, w = 700 }
end

-- ---------------------------------------------------------------- whole-screen editor

--[[ ui.edit_text{ title, text, placeholder, multiline=true, mask=false, done_label="Done",
                   on_done=fn(text), on_cancel=fn(), extra=fn(screen, rect) (add views above the
                   text), allow_empty=true, hint="...", enter_sends=false }
     Pushes a screen with a title bar (Cancel · title · Done), the text and the keyboard.
     The keyboard's hide key (multi-line) gives the text the whole screen; a tap
     on the text brings the keyboard back. enter_sends = true: the Enter key is
     the Done/Send button (chat messages), not a new line. ]]
function ui.edit_text(o)
  local W, H = ui.W, ui.H
  local BAR = 112
  local screen = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Bar = ui.class(ui.View)
  function Bar:draw_self()
    S.fill(0, 0, W, BAR, ui.WHITE)
    S.fill(0, BAR - 2, W, 2, ui.BLACK)
    local f = ui.font(34, true)
    S.text_ellipsis(220, (BAR - f:height()) // 2, o.title or "", f, W - 440 - (o.mask and 112 or 224))
  end
  screen:add(Bar{ x = 0, y = 0, w = W, h = BAR })
  local cancel = screen:add(ui.Button{ x = 24, y = 18, w = 180, h = BAR - 36, label = tr("Cancel") })
  local done = screen:add(ui.Button{ x = W - 24 - 180, y = 18, w = 180, h = BAR - 36, label = o.done_label or tr("Done"),
                                    style = "filled" })
  -- Paste: the clipboard (a tap pastes the newest, holding it lists older ones)
  local paste = screen:add(ui.Button{ x = W - 24 - 180 - 16 - 96, y = 18, w = 96, h = BAR - 36, label = "",
                                     icon = ui.icon("paste", 44) })
  -- Emoji (0.11): a picker by category, like the clipboard button next to it
  local emoji = not o.mask and screen:add(ui.Button{ x = W - 24 - 180 - 2 * (16 + 96), y = 18, w = 96, h = BAR - 36,
                                                     label = "", icon = ui.icon("emoji", 44) })
  local top = BAR + 24
  local extra_h = o.extra_h or 0
  if o.extra then o.extra(screen, { x = 0, y = top, w = W, h = extra_h }); top = top + extra_h end
  local hint_h = 0
  if o.hint then
    local fh = ui.font(24)
    hint_h = fh:lines(o.hint, W - 80, 3) * (fh:height() + 2) + 16
    local hint = screen:add(ui.Label{ x = 40, y = top, w = W - 80, h = hint_h, text = o.hint, font = fh,
                                      lines = 3, gray = ui.DARK })
    top = top + hint_h
  end
  local multiline = o.multiline ~= false
  local kb_y = H - ui.Keyboard.HEIGHT
  local eh = multiline and (kb_y - top - 24) or 104
  local edit = screen:add(ui.TextEdit{ x = 24, y = top, w = W - 48, h = eh, text = o.text or "",
                                       placeholder = o.placeholder, multiline = multiline, mask = o.mask,
                                       font = o.font or ui.font(multiline and 32 or 36), max_len = o.max_len })
  if o.mask then
    local show = screen:add(ui.Button{ x = W - 24 - 200, y = top + eh + 20, w = 200, h = 72, label = tr("Show"),
                                       font = ui.font(26, true) })
    show.on_tap = function()
      edit.reveal = not edit.reveal
      show.label = edit.reveal and tr("Hide") or tr("Show")
      edit:wrap(); edit:draw(); show:draw()
      ui.request_refresh("text")
    end
  end
  local finished = false
  local function finish(ok)
    if finished then return end
    finished = true
    if edit.clean_timer then ui.cancel(edit.clean_timer) end
    ui.pop_screen()
    if ok then if o.on_done then o.on_done(edit.text) end
    elseif o.on_cancel then o.on_cancel() end
  end
  local function try_done()
    if o.allow_empty == false and edit.text:match("^%s*$") then ui.toast(tr("Please type something first")); return end
    if o.validate then
      local msg = o.validate(edit.text)
      if msg then ui.toast(msg); return end
    end
    finish(true)
  end
  cancel.on_tap = function() finish(false) end
  done.on_tap = try_done
  paste.on_tap = function() paste_into(edit) end
  if emoji then emoji.on_tap = function() ui.emoji_picker{ on_pick = function(e) edit:insert(e) end } end end
  paste.on_long_press = function() ui.text_menu(edit, paste) end
  local enter_done = not multiline or o.enter_sends
  local kb
  -- hide / show the keyboard (multi-line: read back a long text)
  local function set_keyboard(shown)
    if kb.hidden == not shown then return end
    kb.hidden = not shown
    edit.h = shown and eh or (H - top - 24)
    edit:keep_cursor_visible()
    screen:draw()
    ui.request_refresh("text")
  end
  kb = screen:add(ui.Keyboard{ y = kb_y, enter_label = enter_done and (o.done_label or tr("Done")) or nil,
    on_text = function(t) edit:insert(t) end,
    on_backspace = function() edit:backspace() end,
    on_delete_word = function() edit:delete_word() end,
    on_move = function(d) edit:move(d) end,
    on_enter = function() if enter_done then try_done() else edit:insert("\n") end end,
    on_hide = multiline and function() set_keyboard(false) end or nil,
  })
  local edit_tap = edit.on_tap
  edit.on_tap = function(self, x, y)
    if kb.hidden then set_keyboard(true) end
    edit_tap(self, x, y)
  end

  ui.push_screen(screen)
  return edit
end

--- ui.ask_text{title, text, placeholder, mask, on_done, ...}: one-line version.
function ui.ask_text(o)
  o.multiline = false
  return ui.edit_text(o)
end
