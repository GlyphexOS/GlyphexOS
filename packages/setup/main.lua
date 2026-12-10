--[[
Setup - the first start of a freshly flashed GlyphexOS (built in).

The system runs it once, before the home manager, on a card that has never
been set up (init.c). Four pages:

  1  Front light   on by default, with brightness and colour (warmth)
  2  Your name     the home folder becomes /home/<name> ("reader" by default)
  3  Wi-Fi         what it is for; connect now, or skip
  4  Done          where to go next

When it exits the system marks the setup done and starts the home manager.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 56

local page = 1
local PAGES = 4
local name = (gx.paths and gx.paths.user) or "reader"
local root

-- the light is on while the user sets up (they can switch it off on page 1)
do
  local L = gx.light.get()
  if not L.on then gx.light.set{ on = true, brightness = math.max(L.brightness or 0, 30) } end
end

local show                       -- forward

-- ---------------------------------------------------------------- frame

local function frame(title, text)
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(0, 0, W, self.h, ui.WHITE)
    -- step dots
    local d, gap = 18, 22
    local x0 = (W - (PAGES * d + (PAGES - 1) * gap)) // 2
    for i = 1, PAGES do
      local x = x0 + (i - 1) * (d + gap)
      if i == page then S.circle(x + d // 2, 70, d // 2, ui.BLACK) else S.circle(x + d // 2, 70, d // 2, ui.BLACK, 3) end
    end
    local ft = ui.font(48, true)
    S.text_wrap(M, 130, title, ft, W - 2 * M, 2, 6, ui.BLACK)
    if text then S.text_wrap(M, 130 + ft:height() + 28, text, ui.font(28), W - 2 * M, 8, 6, ui.DARK) end
  end
  v:add(Head{ x = 0, y = 0, w = W, h = 520 })
  return v
end

local function nav(v, next_label, on_next, back, extra)
  local bh = 110
  local y = H - bh - 48
  if back then
    local b = v:add(ui.Button{ x = M, y = y, w = 260, h = bh, label = "Back" })
    b.on_tap = function() page = page - 1; show() end
  end
  if extra then
    local e = v:add(ui.Button{ x = back and (M + 260 + 24) or M, y = y, w = 260, h = bh, label = extra.label, style = "flat" })
    e.on_tap = extra.fn
  end
  local n = v:add(ui.Button{ x = W - M - 340, y = y, w = 340, h = bh, label = next_label, style = "filled" })
  n.on_tap = on_next
end

-- ---------------------------------------------------------------- 1: front light

local function light_page()
  local v = frame("Welcome to GlyphexOS",
    "First, the front light. It is on so you can see what you are doing; switch it off if the room is bright. " ..
    "You can change it any time with the sun at the top of the screen.")
  local L = gx.light.get()
  local y = 560
  local Row = ui.class(ui.View)
  function Row:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text(M, self.y + 10, self.label, ui.font(32, true))
  end
  v:add(Row{ x = 0, y = y, w = W, h = 72, label = "Front light" })
  local toggle = v:add(ui.Toggle{ x = W - M - 96, y = y + 6, value = L.on })
  v:add(Row{ x = 0, y = y + 120, w = W, h = 60, label = "Brightness" })
  local b = v:add(ui.Slider{ x = M - 20, y = y + 180, w = W - 2 * M + 40, min = 1, max = 100, value = math.max(1, L.brightness or 30) })
  v:add(Row{ x = 0, y = y + 300, w = W, h = 60, label = "Colour" })
  local wm = v:add(ui.Slider{ x = M - 20, y = y + 360, w = W - 2 * M + 40, min = 0, max = 100, step = 5, value = L.warmth or 0 })
  local Ends = ui.class(ui.View)
  function Ends:draw_self()
    local f = ui.font(24)
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text(M, self.y, "Cool (white)", f, ui.DARK)
    S.text(W - M - f:width("Warm (amber)"), self.y, "Warm (amber)", f, ui.DARK)
  end
  v:add(Ends{ x = 0, y = y + 440, w = W, h = 40 })
  toggle.on_change = function(_, on) gx.light.set{ on = on } end
  b.on_preview = function(_, val) gx.light.preview(val) end
  b.on_change = function(_, val) gx.light.set{ brightness = val, on = true }; toggle.value = true; toggle:redraw("fast") end
  wm.on_preview = function(_, val) gx.light.preview(gx.light.get().brightness, val) end
  wm.on_change = function(_, val) gx.light.set{ warmth = val, on = true }; toggle.value = true; toggle:redraw("fast") end
  nav(v, "Next", function() page = 2; show() end, false)
  return v
end

-- ---------------------------------------------------------------- 2: name

local function valid_name(n)
  return #n >= 1 and #n <= 32 and n:match("^[a-z0-9_][a-z0-9._-]*$") ~= nil
end

local function name_page()
  local v = frame("What should we call you?",
    "Your books, notes and apps are kept in a folder named after you: /home/" .. name .. ". " ..
    "You see it when you copy books from a computer (USB or FTP). Most people keep “reader”.")
  local Field = ui.class(ui.View)
  function Field:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.rrect_outline(self.x, self.y, self.w, self.h, 18, 3, ui.BLACK)
    local f = ui.font(40, true)
    S.text_ellipsis(self.x + 28, self.y + (self.h - f:height()) // 2, name, f, self.w - 56)
    local fs = ui.font(22)
    S.text(self.x + self.w - 28 - fs:width("Tap to change"), self.y + self.h + 14, "Tap to change", fs, ui.DARK)
  end
  local field = v:add(Field{ x = M, y = 600, w = W - 2 * M, h = 110 })
  local function edit()
    ui.ask_text{ title = "Your name", text = name, placeholder = "reader", done_label = "OK", max_len = 32,
      hint = "Small letters and digits; '.', '-' and '_' are allowed too. No spaces.",
      validate = function(t)
        t = t:lower()
        if not valid_name(t) then return "Use small letters and digits (no spaces)" end
      end,
      on_done = function(t) name = t:lower(); show() end }
  end
  field.on_tap = edit
  nav(v, "Next", function()
    if name ~= gx.paths.user then
      local ok, err = gx.system.set_user(name)
      if not ok then ui.dialog{ title = "Could not use “" .. name .. "”", text = tostring(err), buttons = { { label = "OK" } } } return end
    end
    page = 3; show()
  end, true)
  return v
end

-- ---------------------------------------------------------------- 3: Wi-Fi

local pending_ssid
local wifi_list

local function wifi_page()
  local v = frame("Connect to Wi-Fi",
    "Wi-Fi lets you get apps from the App Store and GlyphexOS updates, and some apps need it (Browser, " ..
    "Matrix chat, Downloads). It also lets you copy books from a computer over FTP. You can skip this and " ..
    "connect later in Settings > Wi-Fi & FTP; Wi-Fi off saves battery.")
  local top = 610
  local Status = ui.class(ui.View)
  function Status:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    local head, detail = ui.wifi_describe()
    S.text_ellipsis(M + 70, self.y + 8, head, ui.font(30, true), self.w - M - 90)
    if detail and detail ~= "" then S.text_ellipsis(M + 70, self.y + 50, detail, ui.font(22), self.w - M - 90, ui.DARK) end
    ui.draw_wifi(M, self.y + 14, 52)
  end
  local status = v:add(Status{ x = 0, y = top, w = W - M - 120, h = 90 })      -- leaves the switch alone
  local st = gx.wifi.status()
  local toggle = v:add(ui.Toggle{ x = W - M - 96, y = top + 18, value = st.enabled })
  toggle.on_change = function(_, on)
    gx.wifi.set_enabled(on)
    if on then ui.after(1500, function() gx.wifi.scan() end) end
    status:redraw("text")
  end
  local list_y = top + 110
  local list_h = H - 48 - 110 - 24 - list_y
  local function items()
    local s = gx.wifi.status()
    if not s.enabled then return {} end
    local out = {}
    for _, nw in ipairs(gx.wifi.networks()) do out[#out + 1] = nw end
    table.sort(out, function(a, b)
      if a.connected ~= b.connected then return a.connected end
      return (a.signal or 0) > (b.signal or 0)
    end)
    return out
  end
  wifi_list = v:add(ui.Pager{ x = 0, y = list_y, w = W, h = list_h, item_h = 104, items = items(),
    draw_item = function(_, nw, x, y, w, h)
      S.fill(x, y, w, h, ui.WHITE)
      local n = nw.signal and (nw.signal >= 75 and 4 or nw.signal >= 50 and 3 or nw.signal >= 25 and 2 or 1) or 0
      for i = 1, 4 do local bh = 8 + i * 9; S.fill(M + (i - 1) * 13, y + 70 - bh, 9, bh, i <= n and ui.BLACK or ui.LIGHT) end
      S.text_ellipsis(M + 76, y + 18, nw.ssid, ui.font(30, nw.connected), w - 2 * M - 200)
      local sub = nw.connected and "Connected" or (pending_ssid == nw.ssid and "Connecting…") or
                  (nw.saved and "Saved") or (nw.secure and "Needs a password" or "Open network")
      S.text(M + 76, y + 58, sub, ui.font(22), ui.DARK)
      if nw.secure then ui.draw_icon("lock", w - M - 44, y + 30, 40, 40, 32, ui.DARK, false) end
      S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end,
    on_item = function(_, nw)
      if nw.connected then return end
      local function join(pw)
        pending_ssid = nw.ssid
        local ok, err = gx.wifi.join(nw.ssid, pw, true)
        if not ok then pending_ssid = nil; ui.toast(err or "Could not connect", 3000) end
        wifi_list:redraw("text")
      end
      if nw.secure and not nw.saved then
        ui.ask_text{ title = nw.ssid, mask = true, placeholder = "Password", done_label = "Connect", max_len = 63,
          hint = "The password of “" .. nw.ssid .. "”. It is saved on this Kobo.",
          validate = function(t) if #t < 8 then return "Wi-Fi passwords have at least 8 characters" end end,
          on_done = join }
      else
        join(nil)
      end
    end })
  v.refresh_wifi = function()
    wifi_list:set_items(items())
    status:draw(); wifi_list:draw()
    ui.request_refresh("text")
  end
  local connected = st.state == "connected"
  nav(v, connected and "Next" or "Skip", function() page = 4; show() end, true,
      { label = "Scan again", fn = function() gx.wifi.scan(); ui.toast("Looking for networks…", 1500) end })
  if st.enabled then gx.wifi.scan() end
  return v
end

-- ---------------------------------------------------------------- 4: done

local function done_page()
  local online = gx.wifi.status().state == "connected"
  local v = frame("You are all set",
    "Copy books into the Books folder from a computer (USB cable or FTP), or open the App Store to add apps " ..
    "like the Browser, a dictionary or the Bible." ..
    (online and "" or " Connect to Wi-Fi first: Settings > Wi-Fi & FTP.") ..
    "\n\nHold the power button to switch the reader off; press it briefly to let it sleep.")
  nav(v, "Start", function()
    gx.light.set{ on = gx.light.get().on }     -- keep the light as the user left it
    gx.exit("done")
  end, true)
  return v
end

-- ---------------------------------------------------------------- run

function show()
  ui.wifi_quiet = page == 3
  local build = ({ light_page, name_page, wifi_page, done_page })[page] or done_page
  root = build()
  ui.set_root(root)
end

show()
ui.run{
  on_wifi = function(ev)
    if page == 3 and root and root.refresh_wifi then
      local st = gx.wifi.status()
      if pending_ssid and (st.state == "connected" or st.state == "failed") then
        if st.state == "connected" then ui.toast("Connected to " .. (st.ssid or "Wi-Fi"), 2000); show(); pending_ssid = nil; return
        else ui.toast("Could not connect: " .. (st.error or "?"), 3500) end
        pending_ssid = nil
      end
      root.refresh_wifi()
    end
  end,
  on_resume = function() show() end,
}
