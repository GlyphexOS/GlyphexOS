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

local function pin_screen(o, step, first)
  local W, H = ui.W, ui.H
  local scr = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local text, msg, bad = "", o.hint or "4 to 12 digits", false
  if step == 2 then msg = "Enter it once more" end
  scr:add(ui.Header{ title = step == 2 and "Confirm" or (o.title or "PIN"), back = function()
    ui.pop_screen(); if o.on_cancel then o.on_cancel() end end })
  local Pad = ui.class(ui.View)
  local pad = Pad{ x = 0, y = 112, w = W, h = H - 112 }
  local LABELS = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "del", "0", "ok" }
  function Pad:draw_self(pressed)
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local y = self.y + 40
    local f = ui.font(32, bad)
    S.text((W - f:width(msg)) // 2, y, msg, f, bad and ui.BLACK or ui.DARK)
    local n = math.max(4, #text)
    local gap = 52
    local x0 = W // 2 - (n - 1) * gap // 2
    for i = 1, n do
      if i <= #text then S.circle(x0 + (i - 1) * gap, y + 110, 16, ui.BLACK) else S.circle(x0 + (i - 1) * gap, y + 110, 16, ui.BLACK, 3) end
    end
    self.keys = {}
    local r, gx_, gy, y0 = 80, 230, 186, y + 300
    for i, l in ipairs(LABELS) do
      local cx, cy = W // 2 + ((i - 1) % 3 - 1) * gx_, y0 + ((i - 1) // 3) * gy
      local ok = l == "ok"
      local on = pressed == i or (ok and #text >= 4)
      S.circle(cx, cy, r, on and ui.BLACK or ui.WHITE)
      S.circle(cx, cy, r, (ok and #text < 4) and ui.LIGHT or ui.BLACK, 4)
      local g = on and ui.WHITE or ((ok and #text < 4) and ui.LIGHT or ui.BLACK)
      local lab = l == "del" and "⌫" or l == "ok" and "OK" or l
      local lf = ui.font(l == "ok" and 40 or 56, true)
      if l == "del" then
        S.line(cx - 34, cy, cx - 14, cy - 26, 5, g); S.line(cx - 34, cy, cx - 14, cy + 26, 5, g)
        S.line(cx - 14, cy - 26, cx + 36, cy - 26, 5, g); S.line(cx - 14, cy + 26, cx + 36, cy + 26, 5, g)
        S.line(cx + 36, cy - 26, cx + 36, cy + 26, 5, g)
        S.line(cx - 2, cy - 12, cx + 22, cy + 12, 5, g); S.line(cx + 22, cy - 12, cx - 2, cy + 12, 5, g)
      else
        S.text(cx - lf:width(lab) // 2, cy - lf:height() // 2, lab, lf, g)
      end
      self.keys[i] = { x = cx - r, y = cy - r, w = 2 * r, h = 2 * r }
    end
  end
  function Pad:on_tap(x, y)
    for i, k in ipairs(self.keys or {}) do
      if x >= k.x and x < k.x + k.w and y >= k.y and y < k.y + k.h then
        local l = LABELS[i]
        self:draw_self(i); S.refresh_sync("fast")
        if l == "del" then text = text:sub(1, -2)
        elseif l == "ok" then
          if #text < 4 then return end
          if step == 2 and text ~= first then
            text, msg, bad = "", "They do not match. Try again.", true
            self:redraw("text")
            return
          end
          local t = text
          text = ""
          ui.pop_screen()
          if o.confirm and step == 1 then pin_screen(o, 2, t) else o.on_done(t) end
          return
        elseif #text < 12 then text = text .. l end
        bad = false
        msg = step == 2 and "Enter it once more" or (o.hint or "4 to 12 digits")
        self:redraw("typing")
        return
      end
    end
  end
  scr:add(pad)
  ui.push_screen(scr)
end

local function password_screen(o, step, first)
  ui.edit_text{ title = step == 2 and "Confirm the password" or (o.title or "Password"), multiline = false, mask = true,
    placeholder = step == 2 and "The same password again" or "Password", hint = step == 1 and (o.hint or "At least 4 characters") or nil,
    allow_empty = false, max_len = 128, done_label = step == 2 and "OK" or (o.confirm and "Next" or "OK"),
    on_cancel = o.on_cancel,
    on_done = function(t)
      if step == 1 and #t < 4 then ui.toast("Use at least 4 characters", 2000); ui.after(10, function() password_screen(o, 1) end) return end
      if step == 2 and t ~= first then ui.toast("The passwords do not match", 2500); ui.after(10, function() password_screen(o, 1) end) return end
      if o.confirm and step == 1 then ui.after(10, function() password_screen(o, 2, t) end) else o.on_done(t) end
    end }
end

function ui.ask_secret(o)
  if o.kind == "pin" then pin_screen(o, 1) else password_screen(o, 1) end
end
