--[[
Atrium: Settings > Users & lock > Users (the "@users" page).

  YOU          your picture (0.11: change or remove it) and name, your lock and whether your home folder
               is encrypted; change the PIN or password, encrypt or decrypt
               the home folder, the recovery key, rename, lock now
  OTHER PEOPLE everyone else on this reader: switch to them, remove them
               (the first user, or with their PIN or password)
  [Add a person]

Locks and encryption are done by the system (gx.users); encrypting or
decrypting a home folder runs on a screen of the system with its progress.
]]

local ui = require("ui")
local S = gx.screen

local P = {}

local function initial(u) return ((u.display ~= "" and u.display or u.name):sub(1, 1)):upper() end

local function draw_avatar(cx, cy, r, u, filled)
  if u.avatar and ui.draw_avatar then ui.draw_avatar(u, cx - r, cy - r, 2 * r, filled and 5 or 3) return end
  if filled then S.circle(cx, cy, r, ui.BLACK) else S.circle(cx, cy, r, ui.WHITE); S.circle(cx, cy, r, ui.BLACK, 4) end
  local f = ui.font(r > 50 and 64 or 40, true)
  local t = initial(u)
  S.text(cx - f:width(t) // 2, cy - f:height() // 2, t, f, filled and ui.WHITE or ui.BLACK)
end

local function lock_text(u)
  local t = u.lock == "pin" and "PIN" or u.lock == "password" and tr("Password") or tr("No lock")
  if u.encrypted then t = trf("%s · home folder encrypted", t) end
  if u.converting then t = trf("%s · encryption not finished", t) end
  return t
end

local function kind_label(k) return k == "pin" and "PIN" or k == "password" and "password" or "lock" end

-- ask for the user's current secret (if they have one), then fn(secret)
local function with_secret(u, why, fn)
  if u.lock == "none" then fn("") return end
  ui.ask_secret{ title = why or (trf("Your %s", kind_label(u.lock))), kind = u.lock, hint = trf("Your current %s", kind_label(u.lock)),
    on_done = function(s)
      local ok, wait = gx.users.verify(u.name, s)
      if ok then fn(s)
      else ui.toast(wait and (trf("Too many tries. Wait %s s.", wait)) or (trf("That %s is not right", kind_label(u.lock))), 3000) end
    end }
end

local function choose_lock(title, allow_none, fn)
  local opts = {
    { id = "pin", label = tr("PIN"), sub = tr("4 to 12 digits on a number pad: quick") },
    { id = "password", label = tr("Password"), sub = tr("letters, digits and symbols: stronger") },
  }
  if allow_none then opts[#opts + 1] = { id = "none", label = tr("No lock"), sub = tr("anyone can open the reader") } end
  ui.choose{ title = title, options = opts, on_choose = fn }
end

local function change_lock(M, u)
  with_secret(u, nil, function(old)
    choose_lock(tr("New lock"), not u.encrypted, function(kind)
      if kind == "none" then
        local ok, err = gx.users.set_lock(u.name, old, "none", "")
        ui.toast(ok and tr("Lock removed") or tostring(err), 3000)
        M.rerender("full")
        return
      end
      ui.ask_secret{ title = trf("New %s", kind_label(kind)), kind = kind, confirm = true,
        hint = kind == "pin" and tr("4 to 12 digits") or tr("At least 4 characters"),
        on_done = function(new)
          local ok, err = gx.users.set_lock(u.name, old, kind, new)
          ui.toast(ok and (trf("Your %s is set", kind_label(kind))) or tostring(err), 3000)
          M.rerender("full")
        end }
    end)
  end)
end

local function toggle_encryption(M, u)
  if u.lock == "none" then
    ui.dialog{ title = tr("Set a lock first"), text = tr("An encrypted home folder opens with your PIN or password. Set one first, then turn encryption on."),
      buttons = { { label = tr("Not now") }, { label = tr("Set a lock"), on_tap = function() change_lock(M, u) end } } }
    return
  end
  local on = not u.encrypted
  local text = on and
    (trf("Every file in your home folder (books, notes, app data) is encrypted with AES-256, in the gocryptfs format. Without your %s nobody can read them, not even with the card in a computer. On a computer you can open them with gocryptfs and your %s.\n\nIf you forget it, your files are lost: write down the recovery key afterwards. %sIt takes a few minutes for a big library; keep the reader charged.", kind_label(u.lock), kind_label(u.lock), (u.lock == "pin" and tr("A short PIN can be guessed by a computer: use 6 or more digits, or a password. ") or "")))
    or tr("Your files are decrypted and stored as normal files again. It takes a few minutes for a big library.")
  ui.dialog{ title = on and tr("Encrypt your home folder?") or tr("Turn encryption off?"), text = text,
    buttons = { { label = tr("Cancel") }, { label = on and tr("Encrypt") or tr("Decrypt"), on_tap = function()
      with_secret(u, trf("Your %s", kind_label(u.lock)), function(s)
        local ok, err = gx.users.encrypt(u.name, s, on)
        if not ok then ui.toast(tostring(err), 3000) end
      end)
    end } } }
end

local function recovery(M, u)
  with_secret(u, trf("Your %s", kind_label(u.lock)), function(s)
    local key, err = gx.users.recovery_key(u.name, s)
    if not key then ui.toast(tostring(err), 3000) return end
    ui.dialog{ title = tr("Recovery key"), text = trf("%s\n\nWrite it down and keep it safe: with it your home folder opens even without your %s (on a computer: gocryptfs -masterkey=%s-… home/%s.crypt). Anyone with it can read your files.", key, kind_label(u.lock), key:sub(1, 8), u.name),
      buttons = { { label = tr("Done") } } }
  end)
end

local function add_person(M)
  ui.edit_text{ title = tr("Name of the new person"), placeholder = tr("Name"), multiline = false, max_len = 40, allow_empty = false,
    done_label = tr("Next"), on_done = function(display)
      local base = display:lower():gsub("[^a-z0-9]", ""):sub(1, 24)
      if base == "" then base = "reader" end
      local name, n = base, 2
      local taken = {}
      for _, x in ipairs(gx.users.list()) do taken[x.name] = true end
      while taken[name] do name = base .. n; n = n + 1 end
      choose_lock(trf("Lock for %s", display), true, function(kind)
        local function create(secret)
          local ok, err = gx.users.create{ name = name, display = display, lock = kind, secret = secret }
          if not ok then ui.toast(tostring(err), 3500) return end
          ui.dialog{ title = trf("%s can use this reader now", display),
            text = trf("%s has their own home folder (books, apps, notes) in /home/%s. Encryption can be turned on in their settings.", display, name),
            buttons = { { label = tr("Stay") }, { label = trf("Switch to %s", display), on_tap = function() gx.users.switch(name) end } } }
          M.rerender("full")
        end
        if kind == "none" then create("") else
          ui.ask_secret{ title = display .. "'s " .. kind_label(kind), kind = kind, confirm = true,
            hint = kind == "pin" and tr("4 to 12 digits") or tr("At least 4 characters"), on_done = create }
        end
      end)
    end }
end

-- ---------------------------------------------------------------- the page

function P.page(M, A)
  local w, m = A.CONTENT.w, A.M
  local rows = {}
  local list = gx.users.list()
  local me
  for _, u in ipairs(list) do if u.current then me = u end end
  me = me or list[1]
  if not me then return rows, M.HEADER_H, tr("Users") end
  rows[#rows + 1] = M.section_row(tr("You"))
  rows[#rows + 1] = { h = 200, build = function(parent, y)
    local v = parent:add(ui.View{ x = 0, y = y, w = w, h = 200 })
    function v:draw_self()
      S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
      draw_avatar(m + 80, y + 100, 72, me, true)
      local tx = m + 190
      S.text_ellipsis(tx, y + 40, me.display, ui.font(40, true), w - tx - m)
      S.text_ellipsis(tx, y + 98, "/home/" .. me.name .. (me.admin and tr(" · first user") or ""), ui.font(24), w - tx - m, ui.DARK)
      S.text_ellipsis(tx, y + 136, lock_text(me), ui.font(26, true), w - tx - m)
    end
  end }
  local function action_row(label, sub, fn, disabled)
    local h = sub and 112 or 96
    return { h = h, build = function(parent, y)
      local v = parent:add(ui.View{ x = 0, y = y, w = w, h = h })
      function v:draw_self(pressed)
        S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
        local f = ui.font(30, true)
        S.text_ellipsis(m, y + 18, label, f, w - 2 * m - 60, disabled and ui.LIGHT or ui.BLACK)
        if sub then S.text_ellipsis(m, y + 24 + f:height(), sub, ui.font(22), w - 2 * m - 60, ui.DARK) end
        M.chevron(w - m, y, h)
        S.fill(m, y + h - 1, w - 2 * m, 1, ui.LIGHT)
      end
      function v:on_tap() if disabled then return end self:draw_self(true); S.refresh_sync("fast"); fn() end
    end }
  end
  rows[#rows + 1] = action_row(me.lock == "none" and tr("Set a PIN or password") or tr("Change PIN or password"),
    tr("Asked when the reader starts and, if you want, after sleep"), function() change_lock(M, me) end)
  rows[#rows + 1] = action_row(me.encrypted and tr("Turn encryption off") or tr("Encrypt my home folder"),
    me.encrypted and tr("Your files are encrypted (AES-256, gocryptfs format)") or tr("Nobody can read your files without your PIN or password"),
    function() toggle_encryption(M, me) end)
  if me.encrypted then
    rows[#rows + 1] = action_row(tr("Recovery key"), tr("Opens your files if you forget your PIN or password"), function() recovery(M, me) end)
  end
  rows[#rows + 1] = action_row(me.avatar and tr("Change my picture") or tr("Add a picture"),
    tr("Shown on the lock screen, the list of users and the top bar"), function()
      ui.pick_image{ title = tr("Your picture"), on_pick = function(path)
        local ok, err = gx.users.set_avatar(me.name, path)
        if ui.forget_avatars then ui.forget_avatars() end
        ui.toast(ok and tr("Picture changed") or tostring(err), 2500)
        M.rerender("full")
      end }
    end)
  if me.avatar then
    rows[#rows + 1] = action_row(tr("Remove my picture"), tr("Your initial is shown instead"), function()
      gx.users.set_avatar(me.name, nil)
      if ui.forget_avatars then ui.forget_avatars() end
      M.rerender("full")
    end)
  end
  rows[#rows + 1] = action_row(tr("Change my name"), me.display, function()
    ui.edit_text{ title = tr("Your name"), text = me.display, multiline = false, max_len = 40, allow_empty = false,
      on_done = function(t) gx.users.set_display(me.name, t); M.rerender("full") end }
  end)
  if me.lock ~= "none" then rows[#rows + 1] = action_row(tr("Lock now"), tr("Show the lock screen"), function() gx.users.lock() end) end
  -- other people
  rows[#rows + 1] = M.section_row(tr("Other people"))
  local others = 0
  for _, u in ipairs(list) do
    if not u.current then
      others = others + 1
      rows[#rows + 1] = { h = 130, build = function(parent, y)
        local v = parent:add(ui.View{ x = 0, y = y, w = w, h = 130 })
        function v:draw_self(pressed)
          S.fill(self.x, self.y, self.w, self.h, pressed and ui.LIGHT or ui.WHITE)
          draw_avatar(m + 50, y + 65, 46, u, false)
          local tx = m + 130
          S.text_ellipsis(tx, y + 24, u.display, ui.font(30, true), w - tx - m - 60)
          S.text_ellipsis(tx, y + 70, lock_text(u), ui.font(22), w - tx - m - 60, ui.DARK)
          M.chevron(w - m, y, 130)
          S.fill(tx, y + 129, w - tx - m, 1, ui.LIGHT)
        end
        function v:on_tap()
          self:draw_self(true); S.refresh_sync("fast")
          local items = {
            { label = u.avatar and tr("Change their picture") or tr("Add a picture"), icon = "image", fn = function()
                ui.pick_image{ title = trf("%s's picture", u.display), on_pick = function(path)
                  local ok, err = gx.users.set_avatar(u.name, path)
                  if ui.forget_avatars then ui.forget_avatars() end
                  ui.toast(ok and tr("Picture changed") or tostring(err), 2500)
                  M.rerender("full")
                end }
              end },
            { label = trf("Remove %s…", u.display), icon = "trash", danger = true,
              sub = tr("Deletes their home folder and everything in it"), fn = function()
                local function go(secret)
                  ui.confirm{ title = trf("Remove %s?", u.display), text = tr("Their books, notes and app data are deleted from this reader. This cannot be undone."),
                    ok = tr("Remove"), on_ok = function()
                      local ok, err = gx.users.remove(u.name, secret)
                      ui.toast(ok and (trf("%s removed", u.display)) or tostring(err), 3000)
                      M.rerender("full")
                    end }
                end
                if me.admin or u.lock == "none" then go("") else with_secret(u, u.display .. "'s " .. kind_label(u.lock), go) end
              end },
          }
          ui.action_sheet{ title = u.display, subtitle = trf("%s · /home/%s", lock_text(u), u.name),
            quick = { { label = tr("Switch"), icon = "person", fn = function() gx.users.switch(u.name) end } }, items = items }
        end
      end }
    end
  end
  if others == 0 then
    rows[#rows + 1] = { h = 110, build = function(parent, y)
      local v = parent:add(ui.View{ x = 0, y = y, w = w, h = 110 })
      function v:draw_self()
        S.fill(self.x, self.y, self.w, self.h, ui.WHITE)
        S.text_wrap(m, y + 20, tr("Only you use this reader. Add people so everyone has their own books, apps, notes and lock."), ui.font(24), w - 2 * m, 3, 4, ui.DARK)
      end
    end }
  end
  rows[#rows + 1] = { h = 140, build = function(parent, y)
    local b = parent:add(ui.Button{ x = m, y = y + 24, w = w - 2 * m, h = 92, label = tr("+ Add a person"), style = "filled" })
    b.on_tap = function() add_person(M) end
  end }
  return rows, M.HEADER_H, tr("Users")
end

return P
