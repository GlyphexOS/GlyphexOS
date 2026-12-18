--[[
Atrium: Settings > Wi-Fi & FTP > VPN.

A WireGuard tunnel for everything, or only for the apps the user ticks. The
tunnel is a .conf file, as every WireGuard provider offers it: from the VPN
folder, the Downloads folder, or pasted from the clipboard (KDE Connect).
The system does the rest (userspace/net/vpn.c, docs/vpn.md).
]]

local ui = require("ui")
local S = gx.screen
local cz = require("customizeui")

local function set(k, v)
  local ok, err = gx.settings.set(k, v)
  if not ok then ui.toast(tostring(err), 3000) end
end

local function chosen()
  local t, on = {}, {}
  for id in tostring(gx.settings.get("vpn.apps") or ""):gmatch("[^,]+") do t[#t + 1] = id; on[id] = true end
  return t, on
end

-- .conf files the user may mean
local function find_files()
  local out = {}
  local home = gx.paths.home
  for _, dir in ipairs({ home .. "/VPN", home .. "/Downloads", home, home .. "/Documents" }) do
    for _, e in ipairs(gx.fs.list(dir) or {}) do
      if not e.dir and e.name:lower():match("%.conf$") then
        local text = gx.fs.read(dir .. "/" .. e.name)
        if text and #text < 8192 and text:find("PrivateKey", 1, true) then out[#out + 1] = { path = dir .. "/" .. e.name, name = e.name:gsub("%.[cC][oO][nN][fF]$", ""), text = text } end
      end
    end
  end
  return out
end

local function add(M, name, text, path)
  ui.ask_text{ title = tr("Name of this VPN"), text = name, max_len = 40, done_label = tr("Add"), on_done = function(n)
    local ok, err = gx.vpn.import(n, text)
    if not ok then ui.dialog{ title = tr("This file cannot be used"), text = tostring(err), buttons = { { label = tr("OK") } } } return end
    if (gx.settings.get("vpn.config") or "") == "" then set("vpn.config", n) end
    M.rerender("text")
    if path then
      ui.confirm{ title = tr("Delete the original file?"), ok = tr("Delete"), cancel = tr("Keep"),
        text = tr("It contains the secret key of your VPN. GlyphexOS has its own copy now."),
        on_ok = function() gx.fs.remove(path) end }
    end
  end }
end

local function add_menu(M)
  local items = {}
  for _, f in ipairs(find_files()) do
    items[#items + 1] = { label = f.name, sub = f.path:gsub("^" .. gx.paths.home:gsub("%p", "%%%0") .. "/", ""), icon = "file", fn = function() add(M, f.name, f.text, f.path) end }
  end
  local clip = gx.clipboard.get()
  if clip and clip:find("PrivateKey", 1, true) then
    items[#items + 1] = { label = tr("Paste from the clipboard"), icon = "paste", fn = function() add(M, tr("My VPN"), clip) end }
  end
  if #items == 0 then
    ui.dialog{ title = tr("No VPN file found"), buttons = { { label = tr("OK") } },
      text = tr("Download a WireGuard file (.conf) from your VPN provider or server and copy it into the VPN folder of the reader, over USB or Wi-Fi. Or copy its text on your computer with KDE Connect, then come back here.") }
    gx.fs.mkdir(gx.paths.home .. "/VPN")
    return
  end
  ui.action_sheet{ title = tr("Add a VPN"), subtitle = tr("WireGuard files (.conf)"), items = items }
end

local P = {}
function P.page(M, A)
  local rows = {}
  local st = gx.vpn.status()
  local mode = gx.settings.get("vpn.mode")
  local cur = gx.settings.get("vpn.config") or ""
  local list = gx.vpn.list()

  -- what is going on, and the switch
  local head = st.state == "connected" and tr("Connected") or st.state == "connecting" and tr("Connecting…") or st.state == "failed" and tr("Not connected") or tr("Off")
  local sub = st.state == "failed" and st.error or st.state == "connected" and trf("%s  ·  your address there: %s", st.endpoint or "", st.ip or "") or
              mode == "apps" and tr("It connects when one of your apps opens") or mode == "all" and tr("It connects with Wi-Fi") or tr("Choose below what should go through it")
  rows[#rows + 1] = cz.item_row(M, A, { label = head, sub = sub, icon = ui.icon("vpn", 64),
    buttons = #list > 0 and mode ~= "off" and { { (st.state == "connected" or st.state == "connecting") and tr("Disconnect") or tr("Connect"), function()
      if st.state == "connected" or st.state == "connecting" then gx.vpn.disconnect()
      else
        local ok, err = gx.vpn.connect()
        if not ok then ui.toast(tostring(err), 4000) end
      end
      ui.after(400, function() M.rerender("text") end)
    end } } or nil })

  -- who really uses it: the chosen apps go through, everything else around it
  if st.state == "connected" and gx.vpn.users then
    local through, around = {}, {}
    for _, u in ipairs(gx.vpn.users()) do
      local p = u.id ~= "system" and gx.packages.get(u.id)
      local name = u.id == "system" and tr("The system") or (p and p.name) or u.id
      if u.tunnel > 0 then through[#through + 1] = name end
      if u.direct > 0 then around[#around + 1] = name end
    end
    if #through > 0 then rows[#rows + 1] = cz.note_row(A, trf("Through the VPN now: %s", table.concat(through, ", "))) end
    if #around > 0 and mode == "apps" then rows[#rows + 1] = cz.note_row(A, trf("Directly over Wi-Fi: %s", table.concat(around, ", "))) end
  end

  rows[#rows + 1] = M.section_row(tr("What goes through the VPN"))
  for _, m in ipairs({ { "off", tr("Nothing"), tr("The VPN is off") }, { "apps", tr("Only the apps I choose"), tr("Everything else uses Wi-Fi directly") },
                       { "all", tr("Everything"), tr("Except devices in your own network") } }) do
    rows[#rows + 1] = cz.item_row(M, A, { label = m[2], sub = m[3], toggle = mode == m[1], on_toggle = function()
      if m[1] ~= "off" and #gx.vpn.list() == 0 then ui.toast(tr("Add a VPN file first"), 2500) return end
      set("vpn.mode", m[1]); ui.after(300, function() M.rerender("text") end) end })
  end

  rows[#rows + 1] = M.section_row(tr("VPN files"))
  for _, name in ipairs(list) do
    rows[#rows + 1] = cz.item_row(M, A, { label = name, sub = name == cur and tr("In use") or tr("Tap the switch to use it"), toggle = name == cur,
      on_toggle = function() set("vpn.config", name); M.rerender("text") end,
      buttons = { { tr("Remove"), function()
        ui.confirm{ title = trf("Remove “%s”?", name), ok = tr("Remove"), text = tr("Its secret key is deleted from this reader."), on_ok = function()
          gx.vpn.remove(name)
          if name == cur then set("vpn.config", ""); set("vpn.mode", "off") end
          M.rerender("text")
        end } end } } })
  end
  if #list == 0 then rows[#rows + 1] = cz.note_row(A, tr("GlyphexOS uses WireGuard, which most VPN providers offer (look for “WireGuard” or “router” downloads in your account), or your own server at home.")) end
  rows[#rows + 1] = cz.button_row(A, tr("+ Add a VPN file"), function() add_menu(M) end)

  if mode == "apps" then
    rows[#rows + 1] = M.section_row(tr("Apps that use it"))
    local order, on = chosen()
    local apps = {}
    for _, p in ipairs(gx.packages.list("app")) do
      local perms = (p.permissions or ""):lower()
      if perms:find("network") and p.id ~= "org.glyphex.setup" then apps[#apps + 1] = p end
    end
    table.sort(apps, function(a, b) return a.name:lower() < b.name:lower() end)
    for _, p in ipairs(apps) do
      rows[#rows + 1] = cz.item_row(M, A, { label = p.name, icon = gx.image.icon(p.id, 72), toggle = on[p.id] == true, on_toggle = function()
        local t = {}
        for _, id in ipairs(order) do if id ~= p.id then t[#t + 1] = id end end
        if not on[p.id] then t[#t + 1] = p.id end
        set("vpn.apps", table.concat(t, ","))
        M.rerender("text")
      end })
    end
  end

  if mode ~= "off" then
    rows[#rows + 1] = M.section_row(tr("How"))
    rows[#rows + 1] = cz.item_row(M, A, { label = tr("Connect by itself"), toggle = gx.settings.get("vpn.auto") ~= false,
      sub = mode == "apps" and tr("When a chosen app opens; off again when it closes") or tr("As soon as Wi-Fi is there"),
      on_toggle = function() set("vpn.auto", gx.settings.get("vpn.auto") == false); M.rerender("text") end })
    rows[#rows + 1] = cz.item_row(M, A, { label = tr("Never without the VPN"), toggle = gx.settings.get("vpn.block") ~= false,
      sub = tr("If the VPN is down, these apps get no internet instead of going around it"),
      on_toggle = function() set("vpn.block", gx.settings.get("vpn.block") == false); M.rerender("text") end })
  end
  return rows, M.HEADER_H, "VPN"
end
return P
