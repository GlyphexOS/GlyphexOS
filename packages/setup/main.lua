--[[
Setup - the first start of a freshly flashed GlyphexOS (built in).

The system runs it once, before the home manager, on a card that has never
been set up (init.c). The pages:

  language   the language of everything that follows, readable without English;
             the front light is here too, with pictures instead of words
  light      the front light: on, brightness and colour
  you        your name; your home folder is named after it
  lock       none, a PIN (round number pad) or a password; asked when the
             reader starts and, if you want, after sleep
  crypt      with a lock: encrypt your home folder (gocryptfs format,
             AES-256), so nobody can read your books and notes without your
             PIN or password, not even with the card in a computer
  zone       time zone: region and city, 24-hour clock
  battery    charge up to 80 % (the battery stays good for longer) or 100 %
  sleep      when it goes to sleep, the sleep cover, what the sleep screen shows
  wifi       connect now or later
  share      files over Wi-Fi (FTP server and its password), USB, updates for
             GlyphexOS and apps
  ready      a summary; Start applies it (gx.users.setup) and the system
             encrypts the home folder if asked, on its own screen

Only a new page redraws the whole screen, and without a flash; a choice
redraws just its cards with the fast black-and-white refresh.

When it exits the system marks the setup done and starts the home manager.
]]

local ui = require("ui")
local S = gx.screen
local W, H = ui.W, ui.H
local M = 56

local ORDER = { "language", "light", "you", "lock", "crypt", "zone", "battery", "sleep", "wifi", "share", "ready" }
local page = 1
local PAGES = #ORDER
-- changing the language starts the setup again in it, on the page after
local RESUME = gx.package.data_dir .. "/page"
do
  local saved = tonumber(gx.fs.read(RESUME) or "")
  if saved then page = math.max(1, math.min(PAGES, saved)); gx.fs.remove(RESUME) end
end
local name = (gx.paths and gx.paths.user) or "reader"
local display = ""
local lock_kind, secret = "none", nil
local encrypt = false
local name_custom = false        -- the folder name was typed (not made from the name)
local root

-- the light is on while the user sets up (they can switch it off on page 1)
do
  local L = gx.light.get()
  if not L.on then gx.light.set{ on = true, brightness = math.max(L.brightness or 0, 30) } end
end

local show                       -- forward: show(refresh)
local function go(d)
  page = math.max(1, math.min(PAGES, page + d))
  if ORDER[page] == "crypt" and lock_kind == "none" then page = page + d end     -- nothing to protect without a lock
  show()
end

-- ---------------------------------------------------------------- frame

local function frame(title, text)
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(0, 0, W, self.h, ui.WHITE)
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
    local b = v:add(ui.Button{ x = M, y = y, w = 260, h = bh, label = tr("Back") })
    b.on_tap = function() go(-1) end
  end
  if extra then
    local e = v:add(ui.Button{ x = back and (M + 260 + 24) or M, y = y, w = 260, h = bh, label = extra.label, style = "flat" })
    e.on_tap = extra.fn
  end
  local n = v:add(ui.Button{ x = W - M - 340, y = y, w = 340, h = bh, label = next_label, style = "filled" })
  n.on_tap = on_next
end

-- a big choice card: title, line, selected or not
-- The cards of a page know each other: choosing one redraws them all at once,
-- in black and white (about 120 ms), nothing else.
local function card(v, x, y, w, h, title, sub, selected, fn)
  v.cards = v.cards or {}
  local C = ui.class(ui.View)
  local c = v:add(C{ x = x, y = y, w = w, h = h })
  v.cards[#v.cards + 1] = c
  function C:draw_self()
    local on = selected()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.rrect(self.x, self.y, self.w, self.h, 22, on and ui.BLACK or ui.WHITE)
    S.rrect_outline(self.x, self.y, self.w, self.h, 22, 4, ui.BLACK)
    local fg = on and ui.WHITE or ui.BLACK
    S.text(self.x + 32, self.y + 24, title, ui.font(34, true), fg)
    S.text_wrap(self.x + 32, self.y + 24 + ui.font(34, true):height() + 8, sub, ui.font(24), self.w - 64, 2, 2, fg)
  end
  function C:on_tap()
    fn()
    if root ~= v then return end                 -- it opened another page
    for _, o in ipairs(v.cards) do o:draw() end
    S.refresh("fast")
  end
  return c
end

local function toggle_row(v, y, label, sub, get, set)
  local R = ui.class(ui.View)
  local r = v:add(R{ x = 0, y = y, w = W, h = 110 })
  function R:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text(M, y + 16, label, ui.font(30, true))
    S.text_wrap(M, y + 60, sub, ui.font(22), W - 2 * M - 150, 2, 2, ui.DARK)
    S.fill(M, y + 109, W - 2 * M, 1, ui.LIGHT)
  end
  local t = v:add(ui.Toggle{ x = W - M - 96, y = y + 28, value = get() })
  t.on_change = function(_, val) set(val) end
end

-- The first page is for people who may not read English: the question and the
-- button are written in the language that is chosen right now, so these texts
-- are here for every language instead of in the translations.
local ASK = {
  en = { "Choose your language", "Continue" }, ar = { "اختر لغتك", "متابعة" }, cs = { "Vyberte jazyk", "Pokračovat" },
  de = { "Sprache wählen", "Weiter" }, el = { "Επιλέξτε γλώσσα", "Συνέχεια" }, es = { "Elige tu idioma", "Continuar" },
  fa = { "زبان خود را انتخاب کنید", "ادامه" }, fr = { "Choisissez votre langue", "Continuer" }, he = { "בחרו שפה", "המשך" },
  hi = { "अपनी भाषा चुनें", "आगे बढ़ें" }, id = { "Pilih bahasa", "Lanjutkan" }, it = { "Scegli la lingua", "Continua" },
  ja = { "言語を選んでください", "続ける" }, ko = { "언어를 선택하세요", "계속" }, nl = { "Kies je taal", "Doorgaan" },
  pl = { "Wybierz język", "Dalej" }, pt = { "Escolha o idioma", "Continuar" }, ru = { "Выберите язык", "Продолжить" },
  sv = { "Välj språk", "Fortsätt" }, th = { "เลือกภาษา", "ดำเนินการต่อ" }, tr = { "Dilinizi seçin", "Devam" },
  uk = { "Виберіть мову", "Продовжити" }, vi = { "Chọn ngôn ngữ", "Tiếp tục" }, zh = { "选择语言", "继续" },
}
local WORDS = "Language · Idioma · Langue · Sprache · Язык · 语言 · 言語 · اللغة · भाषा · 언어"

local function language_page()
  local v = ui.View{ x = 0, y = 0, w = W, h = H, bg = ui.WHITE }
  local cur = gx.i18n.code
  local picked = cur
  local langs = gx.i18n.languages()
  local function ask() return ASK[picked] or ASK.en end
  local Head = ui.class(ui.View)
  function Head:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    ui.draw_icon("globe", M, self.y + 18, 104, 104, 96, ui.BLACK)
    local f = ui.font(48, true)
    S.text_ellipsis(M + 132, self.y + 14, ask()[1], f, W - 2 * M - 132)
    S.text_ellipsis(M + 132, self.y + 84, WORDS, ui.font(24), W - 2 * M - 132, ui.DARK)
  end
  local head = v:add(Head{ x = 0, y = 40, w = W, h = 150 })
  local cols = 2
  local rows = (#langs + 1) // cols
  local top, gap = 210, 14
  local cw, ch = (W - 2 * M - gap) // cols, 72
  local G = ui.class(ui.View)
  local g = v:add(G{ x = M, y = top, w = W - 2 * M, h = rows * ch })
  function G:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    for i, l in ipairs(langs) do
      local x, y = self.x + ((i - 1) // rows) * (cw + gap), self.y + ((i - 1) % rows) * ch
      local on = l.code == picked
      if on then S.rrect(x, y + 3, cw, ch - 6, 16, ui.BLACK) else S.rrect_outline(x, y + 3, cw, ch - 6, 16, 2, ui.BLACK) end
      local f = ui.font(30, on)
      S.text_ellipsis(x + 26, y + (ch - f:height()) // 2, l.name, f, cw - 52, on and ui.WHITE or ui.BLACK)
    end
  end
  -- the front light, with pictures instead of words: off .. a small sun, a slider, a big sun
  local ly = top + rows * ch + 28
  local L = gx.light.get()
  local Suns = ui.class(ui.View)
  function Suns:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    ui.draw_icon("sun", M, self.y, 72, 72, 36, ui.BLACK)
    ui.draw_icon("sun", W - M - 96 - 100, self.y, 72, 72, 60, ui.BLACK)
  end
  v:add(Suns{ x = 0, y = ly, w = W, h = 72 })
  local toggle = v:add(ui.Toggle{ x = W - M - 96, y = ly + 10, value = L.on })
  local bright = v:add(ui.Slider{ x = M + 80, y = ly, w = W - 2 * M - 96 - 110 - 80, min = 1, max = 100, value = math.max(1, L.brightness or 30) })
  toggle.on_change = function(_, on) gx.light.set{ on = on } end
  bright.on_preview = function(_, val) gx.light.preview(val) end
  bright.on_change = function(_, val) gx.light.set{ brightness = val, on = true }; toggle.value = true; toggle:redraw("fast") end
  local bh = 110
  local n = v:add(ui.Button{ x = M, y = H - bh - 40, w = W - 2 * M, h = bh, label = ask()[2], style = "filled", font = ui.font(36, true) })
  n.on_tap = function()
    if picked == cur then go(1) return end
    gx.fs.mkdir(gx.package.data_dir)
    gx.fs.write(RESUME, tostring(page + 1))
    gx.settings.set("system.language", picked)       -- the system starts the setup again
  end
  function G:on_tap(x, y)
    local i = ((x - self.x) // (cw + gap)) * rows + (y - self.y) // ch + 1
    if not langs[i] or langs[i].code == picked then return end
    picked = langs[i].code
    self:draw()
    S.refresh("fast")
    n.label = ask()[2]
    head:draw()
    n:redraw("text")
  end
  return v
end

local function battery_page()
  local v = frame(tr("How should it charge?"),
    tr("A battery that is always charged to the top wears out sooner. If you can plug the reader in now and then, 80 % is the better choice. You can change it any time by tapping the battery at the top of the screen."))
  local cw, ch = W - 2 * M, 150
  local function limit() return tostring(gx.settings.get("battery.charge_limit")) end
  card(v, M, 560, cw, ch, tr("Up to 80 %"), tr("The battery stays good for more years"), function() return limit() == "80" end,
       function() gx.settings.set("battery.charge_limit", "80") end)
  card(v, M, 560 + ch + 24, cw, ch, tr("Up to 100 %"), tr("The longest time between charges"), function() return limit() ~= "80" end,
       function() gx.settings.set("battery.charge_limit", "100") end)
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

local function light_page()
  local v = frame(tr("Welcome to GlyphexOS"),
    tr("How bright and how warm should the front light be? Switch it off if the room is bright. You can change it any time with the sun at the top of the screen."))
  local L = gx.light.get()
  local y = 560
  local Row = ui.class(ui.View)
  function Row:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text(M, self.y + 10, self.label, ui.font(32, true))
  end
  v:add(Row{ x = 0, y = y, w = W, h = 72, label = tr("Front light") })
  local toggle = v:add(ui.Toggle{ x = W - M - 96, y = y + 6, value = L.on })
  v:add(Row{ x = 0, y = y + 120, w = W, h = 60, label = tr("Brightness") })
  local b = v:add(ui.Slider{ x = M - 20, y = y + 180, w = W - 2 * M + 40, min = 1, max = 100, value = math.max(1, L.brightness or 30) })
  v:add(Row{ x = 0, y = y + 300, w = W, h = 60, label = tr("Colour") })
  local wm = v:add(ui.Slider{ x = M - 20, y = y + 360, w = W - 2 * M + 40, min = 0, max = 100, step = 5, value = L.warmth or 0 })
  local Ends = ui.class(ui.View)
  function Ends:draw_self()
    local f = ui.font(24)
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    S.text(M, self.y, tr("Cool (white)"), f, ui.DARK)
    S.text(W - M - f:width(tr("Warm (amber)")), self.y, tr("Warm (amber)"), f, ui.DARK)
  end
  v:add(Ends{ x = 0, y = y + 440, w = W, h = 40 })
  toggle.on_change = function(_, on) gx.light.set{ on = on } end
  b.on_preview = function(_, val) gx.light.preview(val) end
  b.on_change = function(_, val) gx.light.set{ brightness = val, on = true }; toggle.value = true; toggle:redraw("fast") end
  wm.on_preview = function(_, val) gx.light.preview(gx.light.get().brightness, val) end
  wm.on_change = function(_, val) gx.light.set{ warmth = val, on = true }; toggle.value = true; toggle:redraw("fast") end
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

-- ---------------------------------------------------------------- 2: name

-- ---------------------------------------------------------------- 2: you

local function valid_name(n)
  return #n >= 1 and #n <= 32 and n:match("^[a-z0-9_][a-z0-9._-]*$") ~= nil
end

local function folder_from(d)
  local f = (d or ""):lower():gsub("[^a-z0-9]", ""):sub(1, 24)
  return f ~= "" and f or "reader"
end

local function you_page()
  local v = frame(tr("What is your name?"),
    tr("It is shown on the lock screen and in your settings. Your books, notes and apps are kept in a folder named after you, which you see when you copy books from a computer."))
  local Field = ui.class(ui.View)
  function Field:draw_self()
    S.fill(self.x, self.y, self.w, self.h + 120, ui.WHITE)
    S.rrect_outline(self.x, self.y, self.w, self.h, 18, 3, ui.BLACK)
    local f = ui.font(40, true)
    local t = display ~= "" and display or tr("Tap to type your name")
    S.text_ellipsis(self.x + 28, self.y + (self.h - f:height()) // 2, t, f, self.w - 56, display ~= "" and ui.BLACK or ui.GRAY)
    local fs = ui.font(24)
    S.text(self.x, self.y + self.h + 24, trf("Folder: /home/%s", name), fs, ui.DARK)
    S.text(self.x + self.w - fs:width(tr("Change the folder name")), self.y + self.h + 24, tr("Change the folder name"), fs, ui.BLACK)
  end
  local field = v:add(Field{ x = M, y = 600, w = W - 2 * M, h = 110 })
  function field:on_tap(x, y)
    if y > self.y + self.h then
      ui.ask_text{ title = tr("Folder name"), text = name, placeholder = tr("reader"), done_label = tr("OK"), max_len = 32,
        hint = tr("Small letters and digits; '.', '-' and '_' too. No spaces."),
        validate = function(t) if not valid_name(t:lower()) then return tr("Use small letters and digits (no spaces)") end end,
        on_done = function(t) name = t:lower(); name_custom = true; show() end }
      return
    end
    ui.ask_text{ title = tr("Your name"), text = display, placeholder = tr("Your name"), done_label = tr("OK"), max_len = 40,
      on_done = function(t) display = t; if not name_custom then name = folder_from(t) end; show() end }
  end
  nav(v, tr("Next"), function()
    if display == "" then display = name:sub(1, 1):upper() .. name:sub(2) end
    go(1)
  end, true)
  return v
end

-- ---------------------------------------------------------------- 3: lock

local function lock_page()
  local v = frame(tr("Lock your reader?"),
    tr("Asked when the reader starts and, if you want, when it wakes up. Each person who uses this reader can have their own."))
  local cw, ch = W - 2 * M, 150
  local y = 520
  local function pick(kind)
    if kind == "none" then lock_kind, secret, encrypt = "none", nil, false return end
    ui.ask_secret{ title = kind == "pin" and tr("Choose a PIN") or tr("Choose a password"), kind = kind, confirm = true,
      hint = kind == "pin" and tr("4 to 12 digits (6 or more is safer)") or tr("At least 4 characters"),
      on_done = function(s) lock_kind, secret = kind, s; show() end }
  end
  card(v, M, y, cw, ch, tr("No lock"), tr("Anyone can open the reader"), function() return lock_kind == "none" end, function() pick("none") end)
  card(v, M, y + ch + 24, cw, ch, "PIN" .. (lock_kind == "pin" and tr("  ·  set") or ""), tr("Digits on a round number pad, quick to type"),
       function() return lock_kind == "pin" end, function() pick("pin") end)
  card(v, M, y + 2 * (ch + 24), cw, ch, trf("Password%s", (lock_kind == "password" and tr("  ·  set") or "")), tr("Letters, digits and symbols: the strongest"),
       function() return lock_kind == "password" end, function() pick("password") end)
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

-- ---------------------------------------------------------------- 4: encryption

local function crypt_page()
  local v = frame(tr("Encrypt your home folder?"),
    trf("Your books, notes and app data are encrypted (AES-256, in the open gocryptfs format). Without your %s nobody can read them, not even with the card in a computer. On your own computer you can open them with gocryptfs and the same %s.", (lock_kind == "pin" and "PIN" or "password"), (lock_kind == "pin" and "PIN" or "password")))
  local cw, ch = W - 2 * M, 150
  local short = lock_kind == "pin" and secret and #secret < 6
  card(v, M, 620, cw, ch, tr("Encrypt it"), trf("Recommended with a lock. If you forget the %s, the files are lost: Settings shows a recovery key to write down.", (lock_kind == "pin" and "PIN" or "password")), function() return encrypt end, function() encrypt = true; if short then show("text") end end)
  card(v, M, 620 + ch + 24, cw, ch, tr("Do not encrypt"), tr("The lock keeps people out of the reader, but the files on the card stay readable"),
       function() return not encrypt end, function() encrypt = false; if short then show("text") end end)
  if lock_kind == "pin" and secret and #secret < 6 and encrypt then
    local N = ui.class(ui.View)
    local n = v:add(N{ x = M, y = 620 + 2 * (ch + 24), w = W - 2 * M, h = 110 })
    function N:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      S.text_wrap(self.x, self.y, tr("A short PIN can be guessed by a computer that has the card. Use 6 or more digits, or a password, for strong protection."),
                  ui.font(24, true), self.w, 3, 4)
    end
  end
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

-- ---------------------------------------------------------------- 5: time zone

local function zone_page()
  local cur = gx.settings.get("time.zone") or ""
  local d = gx.settings.describe("time.zone") or {}
  local label = cur
  for _, o in ipairs(d.options or {}) do if o.value == cur then label = (o.group and (o.group .. " · ") or "") .. o.label end end
  local t = gx.time.localtime()
  local now = t and gx.time.clock() or "--:--"
  local v = frame(tr("Where are you?"), tr("The clock, reading statistics and alarms follow your time zone."))
  local Z = ui.class(ui.View)
  local z = v:add(Z{ x = M, y = 520, w = W - 2 * M, h = 170 })
  function Z:draw_self(pressed)
    S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
    S.rrect_outline(self.x, self.y, self.w, self.h, 18, 3, ui.BLACK)
    S.text_ellipsis(self.x + 28, self.y + 24, label ~= "" and label or tr("Choose your city"), ui.font(34, true), self.w - 56)
    S.text(self.x + 28, self.y + 90, trf("It is %s there now · tap to change", now), ui.font(26), ui.DARK)
  end
  function Z:on_tap()
    self:draw_self(true); S.refresh_sync("fast")
    local groups, seen = {}, {}
    for _, o in ipairs(d.options or {}) do
      local g = o.group or tr("Other")
      if not seen[g] then seen[g] = true; groups[#groups + 1] = g end
    end
    local items = {}
    for _, g in ipairs(groups) do
      items[#items + 1] = { title = g, fn = function()
        local cities = {}
        for _, o in ipairs(d.options or {}) do
          if (o.group or tr("Other")) == g then
            cities[#cities + 1] = { title = o.label, sub = o.detail, check = o.value == cur, fn = function()
              local ok, err = gx.settings.set("time.zone", o.value)
              if ok == false or ok == nil and err then ui.toast(trf("Could not set the time zone: %s", tostring(err))) end
              ui.pop_screen(); ui.pop_screen(); show() end }
          end
        end
        ui.list_screen{ title = g, items = cities }
      end }
    end
    ui.list_screen{ title = tr("Region"), items = items }
  end
  toggle_row(v, 730, tr("24-hour clock"), tr("13:00 instead of 1:00 PM"), function() return gx.settings.get("time.24h") ~= false end,
             function(val) gx.settings.set("time.24h", val); show("text") end)
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

local function updates_page_rows(v, y)
  toggle_row(v, y, tr("Update GlyphexOS automatically"), tr("Look for new versions and download them; you choose when to install"),
    function() return gx.settings.get("system.update_auto") ~= false end,
    function(val) gx.settings.set("system.update_auto", val) end)
  toggle_row(v, y + 110, tr("Update apps automatically"), tr("App Store apps update by themselves"),
    function() return gx.settings.get("update.apps_install") == "auto" end,
    function(val) gx.settings.set("update.apps_install", val and "auto" or "ask") end)
end


local pending_ssid
local wifi_list

local function wifi_page_inner()
  local v = frame(tr("Connect to Wi-Fi"),
    tr("Wi-Fi lets you get apps from the App Store and GlyphexOS updates, and some apps need it (Browser, Matrix chat, Downloads). It also lets you copy books from a computer over FTP. You can skip this and connect later in Settings > Wi-Fi & FTP; Wi-Fi off saves battery."))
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
  local list_h = H - 48 - 110 - 24 - list_y - 236          -- the update choices go under the list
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
      local sub = nw.connected and tr("Connected") or (pending_ssid == nw.ssid and tr("Connecting…")) or
                  (nw.saved and tr("Saved")) or (nw.secure and tr("Needs a password") or tr("Open network"))
      S.text(M + 76, y + 58, sub, ui.font(22), ui.DARK)
      if nw.secure then ui.draw_icon("lock", w - M - 44, y + 30, 40, 40, 32, ui.DARK, false) end
      S.fill(M, y + h - 1, w - 2 * M, 1, ui.LIGHT)
    end,
    on_item = function(_, nw)
      if nw.connected then return end
      local function join(pw)
        pending_ssid = nw.ssid
        local ok, err = gx.wifi.join(nw.ssid, pw, true)
        if not ok then pending_ssid = nil; ui.toast(err or tr("Could not connect"), 3000) end
        wifi_list:redraw("text")
      end
      if nw.secure and not nw.saved then
        ui.ask_text{ title = nw.ssid, mask = true, placeholder = tr("Password"), done_label = tr("Connect"), max_len = 63,
          hint = trf("The password of “%s”. It is saved on this Kobo.", nw.ssid),
          validate = function(t) if #t < 8 then return tr("Wi-Fi passwords have at least 8 characters") end end,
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
  updates_page_rows(v, list_y + list_h + 10)
  nav(v, connected and tr("Next") or tr("Skip"), function() go(1) end, true,
      { label = tr("Scan again"), fn = function() gx.wifi.scan(); ui.toast(tr("Looking for networks…"), 1500) end })
  if st.enabled then gx.wifi.scan() end
  return v
end


-- Wi-Fi with the update choices under it
local function wifi_page()
  local v = wifi_page_inner()
  return v
end

-- ---------------------------------------------------------------- sleep (0.14)

local function sleep_page()
  local v = frame(tr("When you put it down"),
    tr("The reader sleeps by itself when you stop using it, and wakes with the power button. Sleeping uses almost no battery."))
  local cw = (W - 2 * M - 2 * 20) // 3
  for i, o in ipairs({ { "5", tr("5 minutes") }, { "10", tr("10 minutes") }, { "30", tr("30 minutes") } }) do
    card(v, M + (i - 1) * (cw + 20), 470, cw, 130, o[2], tr("then sleep"), function() return tostring(gx.settings.get("power.sleep_after")) == o[1] end,
         function() gx.settings.set("power.sleep_after", o[1]) end)
  end
  toggle_row(v, 640, tr("Sleep cover"), tr("Sleep when a magnetic cover is closed, wake when it opens"),
             function() return gx.settings.get("power.sleep_cover") ~= false end,
             function(val) gx.settings.set("power.sleep_cover", val) end)
  local sw = (W - 2 * M - 2 * 20) // 3
  local R = ui.class(ui.View)
  local r = v:add(R{ x = 0, y = 770, w = W, h = 60 })
  function R:draw_self() S.fill(self.x, self.y, self.w, self.h, ui.WHITE); S.text(M, self.y + 10, tr("The sleep screen shows"), ui.font(30, true)) end
  for i, o in ipairs({ { "logo", tr("The logo") }, { "current", tr("The page") }, { "blank", tr("Nothing") } }) do
    card(v, M + (i - 1) * (sw + 20), 840, sw, 130, o[2], "", function() return gx.settings.get("power.sleep_screen") == o[1] end,
         function() gx.settings.set("power.sleep_screen", o[1]) end)
  end
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

-- ---------------------------------------------------------------- share (0.14)

local function share_page()
  local v = frame(tr("Files and updates"),
    tr("With Wi-Fi on, a computer in your network can copy books to the reader and back (FTP), and the GlyphexOS desktop program can set it up. You can change all of this later in Settings."))
  local y = 470
  toggle_row(v, y, tr("Files over Wi-Fi (FTP)"), tr("On while Wi-Fi is on; the address is in Settings > Wi-Fi & FTP"),
             function() return gx.settings.get("ftp.enabled") ~= false and gx.settings.get("ftp.mode") ~= "never" end,
             function(val) gx.settings.set("ftp.mode", val and "follow" or "never"); gx.settings.set("ftp.enabled", val) end)
  local P = ui.class(ui.View)
  local pw = v:add(P{ x = 0, y = y + 110, w = W, h = 110 })
  function P:draw_self(pressed)
    S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
    local has = (gx.settings.get("ftp.password") or "") ~= ""
    S.text(M, self.y + 16, tr("FTP password"), ui.font(30, true))
    S.text_wrap(M, self.y + 60, has and tr("Set · tap to change it") or tr("None: anyone in your network can connect · tap to set one"), ui.font(22), W - 2 * M, 2, 2, ui.DARK)
    S.fill(M, self.y + 109, W - 2 * M, 1, ui.LIGHT)
  end
  function P:on_tap()
    ui.ask_text{ title = tr("FTP password"), mask = true, max_len = 63, allow_empty = true, done_label = tr("Save"),
      on_done = function(t) gx.settings.set("ftp.password", t); show("text") end }
  end
  toggle_row(v, y + 220, tr("Ask before sharing over USB"), tr("When a computer is plugged in. Off: the card is shared at once"),
             function() return gx.settings.get("usb.ask") ~= false end, function(val) gx.settings.set("usb.ask", val) end)
  toggle_row(v, y + 330, tr("Check for updates on waking"), tr("Also looks when the reader wakes up"),
             function() return gx.settings.get("update.on_wake") ~= false end, function(val) gx.settings.set("update.on_wake", val) end)
  nav(v, tr("Next"), function() go(1) end, true)
  return v
end

-- ---------------------------------------------------------------- 7: ready

local function ready_page()
  local online = gx.wifi.status().state == "connected"
  local lines = {
    trf("Name: %s  (folder /home/%s)", (display ~= "" and display or name), name),
    trf("Lock: %s", (lock_kind == "pin" and "PIN" or lock_kind == "password" and tr("Password") or tr("none"))),
    trf("Home folder: %s", (encrypt and tr("encrypted after you tap Start (a few seconds)") or tr("not encrypted"))),
    trf("Wi-Fi: %s", (online and tr("connected") or tr("not connected yet"))),
    trf("Files over Wi-Fi: %s", ((gx.settings.get("ftp.enabled") ~= false and gx.settings.get("ftp.mode") ~= "never") and
        ((gx.settings.get("ftp.password") or "") ~= "" and tr("on, with a password") or tr("on, without a password")) or tr("off"))),
  }
  local v = frame(tr("Ready"),
    tr("Copy books into the Books folder from a computer (USB cable or FTP), or open the App Store for apps like the Browser, a dictionary, games or Hardcover.\n\nPress the power button briefly to let the reader sleep; hold it to switch it off."))
  local L = ui.class(ui.View)
  local l = v:add(L{ x = M, y = 640, w = W - 2 * M, h = 300 })
  function L:draw_self()
    S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
    for i, t in ipairs(lines) do S.text_ellipsis(self.x, self.y + (i - 1) * 60, t, ui.font(28, true), self.w) end
  end
  nav(v, tr("Start"), function()
    local ok, err = gx.users.setup{ name = name, display = display ~= "" and display or name, lock = lock_kind,
                                    secret = secret or "", encrypt = encrypt }
    if not ok then
      ui.dialog{ title = tr("Could not finish"), text = tostring(err), buttons = { { label = tr("OK") } } }
      return
    end
    secret = nil
    gx.light.set{ on = gx.light.get().on }
    gx.exit("done")
  end, true)
  return v
end

-- ---------------------------------------------------------------- run

local PAGE_FN = { language = language_page, light = light_page, you = you_page, lock = lock_page, crypt = crypt_page, zone = zone_page,
                  battery = battery_page, sleep = sleep_page, wifi = wifi_page, share = share_page, ready = ready_page }

local shown = 0
function show(kind)
  ui.wifi_quiet = ORDER[page] == "wifi"
  root = PAGE_FN[ORDER[page]]()
  root._themed = true
  ui.app.root, ui.app.overlays = root, {}
  -- a cleaning flash only now and then: pages of text leave little behind
  shown = shown + 1
  ui.redraw_all(kind or (shown % 4 == 1 and "full" or "text"))
end

show()
ui.run{
  on_wifi = function(ev)
    if ORDER[page] == "wifi" and root and root.refresh_wifi then
      local st = gx.wifi.status()
      if pending_ssid and (st.state == "connected" or st.state == "failed") then
        if st.state == "connected" then ui.toast(trf("Connected to %s", (st.ssid or "Wi-Fi")), 2000); show(); pending_ssid = nil; return
        else ui.toast(trf("Could not connect: %s", (st.error or "?")), 3500) end
        pending_ssid = nil
      end
      root.refresh_wifi()
    end
  end,
  on_resume = function() show() end,
}
