--[[
GlyphexOS UI toolkit: entering a PIN or a password (loaded by ui.lua).

  ui.ask_secret{ title = "Your new PIN", kind = "pin" | "password",
                 hint = "4 to 12 digits", confirm = true,      -- ask twice
                 on_done = function(secret) end, on_cancel = fn }

A PIN gets a pad of round buttons (1-9, delete, 0, OK) and dots, like the
lock screen; a password gets the on-screen keyboard with the text hidden
(Show reveals it). With confirm, the second entry must match the first.
]]

local ui = package.loaded.ui
local S = gx.screen

--[[ The PIN pad works like the lock screen's: it answers when the finger goes
down, and everything that changes while typing (the dots, the OK button) is
pure black and white, so each digit needs only the fastest waveform (~120 ms)
on a small area. ]]
local LABELS = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "del", "0", "ok" }
local R, GX, GY = 78, 230, 178

local function pin_screen(o, step, first)
  local W, H = ui.W, ui.H
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local usual = step == 2 and tr("Enter it once more") or (o.hint or tr("4 to 12 digits"))
  local text, msg, bad = "", usual, false
  scr:add(ui.Header{ title = step == 2 and tr("Confirm") or (o.title or tr("PIN")), back = function()
    ui.pop_screen(); if o.on_cancel then o.on_cancel() end end })
  local Pad = ui.class(ui.View)
  local pad = Pad{ x = 0, y = 112, w = W, h = H - 112, no_mirror = true }
  local top = pad.y + (pad.h - (4 * GY + 260)) // 2
  local y_msg, y_dots, y_pad = top, top + 90, top + 260

  local function center(i) return W // 2 + ((i - 1) % 3 - 1) * GX, y_pad + R + ((i - 1) // 3) * GY end
  local function draw_msg()
    S.fill(40, y_msg - 6, W - 80, 60, ui.WHITE)
    local f = ui.font(28, bad)
    S.text_ellipsis(40 + math.max(0, (W - 80 - f:width(msg)) // 2), y_msg, msg, f, W - 80, bad and ui.BLACK or ui.DARK)
  end
  local function draw_dots()
    S.fill(40, y_dots, W - 80, 60, ui.WHITE)
    local n, gap = math.max(4, #text), 68
    local x0 = W // 2 - (n - 1) * gap // 2
    for i = 1, n do
      if i <= #text then S.circle(x0 + (i - 1) * gap, y_dots + 30, 20, ui.BLACK)
      else S.circle(x0 + (i - 1) * gap, y_dots + 30, 20, ui.BLACK, 3) end
    end
  end
  local function draw_key(i)
    local l = LABELS[i]
    local cx, cy = center(i)
    local ready = #text >= 4
    local on = l == "ok" and ready
    local was = S.set_mono(true)
    S.fill(cx - R - 2, cy - R - 2, 2 * R + 5, 2 * R + 5, ui.WHITE)
    if on then S.circle(cx, cy, R, ui.BLACK) else S.circle(cx, cy, R, ui.BLACK, (l == "ok") and 2 or 4) end
    local g = on and ui.WHITE or ui.BLACK
    if l == "del" then
      S.line(cx - 34, cy, cx - 14, cy - 26, 5, g); S.line(cx - 34, cy, cx - 14, cy + 26, 5, g)
      S.line(cx - 14, cy - 26, cx + 36, cy - 26, 5, g); S.line(cx - 14, cy + 26, cx + 36, cy + 26, 5, g)
      S.line(cx + 36, cy - 26, cx + 36, cy + 26, 5, g)
      S.line(cx - 2, cy - 12, cx + 22, cy + 12, 5, g); S.line(cx + 22, cy - 12, cx - 2, cy + 12, 5, g)
    else
      local lab = l == "ok" and "OK" or l
      local f = ui.font(l == "ok" and 40 or 64, true)
      S.text(cx - f:width(lab) // 2, cy - f:height() // 2, lab, f, g)
    end
    S.set_mono(was)
  end

  function pad:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    draw_msg()
    draw_dots()
    for i = 1, 12 do draw_key(i) end
  end

  local msg_timer
  local function say(t, is_bad)
    msg, bad = t, is_bad
    ui.unmirrored(pad, draw_msg)
    ui.request_refresh("text")
  end
  function pad:on_tap() end
  function pad:on_drag(phase, x, y)
    if phase ~= "down" then return end
    local key
    for i = 1, 12 do
      local cx, cy = center(i)
      if math.abs(x - cx) <= R + 12 and math.abs(y - cy) <= R + 10 then key = i end
    end
    if not key then return end
    local l, was_ready = LABELS[key], #text >= 4
    if l == "ok" then
      if #text < 4 then say(tr("A PIN has at least 4 digits"), true) return end
      if step == 2 and text ~= first then
        text = ""
        say(tr("They do not match. Try again."), true)
        ui.unmirrored(pad, function() draw_dots(); draw_key(12) end)
        return
      end
      local t = text
      text = ""
      ui.app.drag = nil
      ui.pop_screen()
      if o.confirm and step == 1 then pin_screen(o, 2, t) else o.on_done(t) end
      return
    end
    if l == "del" then text = text:sub(1, -2)
    elseif #text < 12 then text = text .. l end
    ui.unmirrored(pad, function()
      draw_dots()
      if (#text >= 4) ~= was_ready then draw_key(12) end
    end)
    S.refresh("fast")                          -- now, not after the rest of the event
    if bad then                                -- the gray message goes when typing pauses
      if msg_timer then ui.cancel(msg_timer) end
      msg_timer = ui.after(700, function() msg_timer = nil; if ui.app.root == scr then say(usual, false) end end)
    end
  end
  scr:add(pad)
  ui.push_screen(scr)
end

local function password_screen(o, step, first)
  ui.edit_text{ title = step == 2 and tr("Confirm the password") or (o.title or tr("Password")), multiline = false, mask = true,
    placeholder = step == 2 and tr("The same password again") or tr("Password"), hint = step == 1 and (o.hint or tr("At least 4 characters")) or nil,
    allow_empty = false, max_len = 128, done_label = step == 2 and tr("OK") or (o.confirm and tr("Next") or tr("OK")),
    on_cancel = o.on_cancel,
    on_done = function(t)
      if step == 1 and #t < 4 then ui.toast(tr("Use at least 4 characters"), 2000); ui.after(10, function() password_screen(o, 1) end) return end
      if step == 2 and t ~= first then ui.toast(tr("The passwords do not match"), 2500); ui.after(10, function() password_screen(o, 1) end) return end
      if o.confirm and step == 1 then ui.after(10, function() password_screen(o, 2, t) end) else o.on_done(t) end
    end }
end

function ui.ask_secret(o)
  if o.kind == "pin" then pin_screen(o, 1) else password_screen(o, 1) end
end
