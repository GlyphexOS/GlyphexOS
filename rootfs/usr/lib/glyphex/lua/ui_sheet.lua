--[[
GlyphexOS UI toolkit: action sheets (loaded by ui.lua; use it through `ui`).

  ui.action_sheet{
    title = "The Hobbit", subtitle = "J. R. R. Tolkien · 45 % read · EPUB",
    image = img,                     -- optional: a cover or an icon (fitted into 132 x 176)
    quick = { { label = "Open", icon = "book", fn = f }, ... },      -- up to 4 big buttons
    items = { { label = "Open with…", icon = "file", sub = "…", fn = f },
              { label = "Delete…", icon = "trash", danger = true, fn = f }, ... },
  }

What a long press on a book, an app or a file shows: a sheet rising from the
bottom edge (where the thumb is), the thing itself at the top so it is clear
what the actions apply to, the most used actions as large icon buttons, the
rest as a list with icons. Tapping outside, the × or Back closes it. The
pressed button flashes black before its action runs, so every tap is
acknowledged on E Ink.
]]

local ui = package.loaded.ui
local S = gx.screen

local ROW = 100
local QUICK_H = 156
local PAD = 36

function ui.action_sheet(o)
  local W, H = ui.W, ui.H
  local items, quick = o.items or {}, o.quick or {}
  local ft, fs, fr, fq = ui.font(34, true), ui.font(26), ui.font(30), ui.font(24)
  local img = o.image
  if img and (img:width() > 132 or img:height() > 176) then img = img:fit(132, 176) end
  local head_h = math.max(img and img:height() + 2 * 32 or 0, 32 + ft:height() + 10 + (o.subtitle and 2 * (fs:height() + 4) or 0) + 28)
  local quick_h = #quick > 0 and QUICK_H or 0
  local avail = H - 140 - head_h - quick_h - 40
  local max_rows = math.max(1, avail // ROW)
  local page, pages = 1, math.max(1, (#items + max_rows - 1) // max_rows)
  local rows = math.min(#items, max_rows)
  local list_h = rows * ROW + (pages > 1 and 80 or 0)
  local h = head_h + quick_h + list_h + 30
  local x, y = 0, H - h
  local ov = { x = x, y = y - 20, w = W, h = h + 20, kind = "sheet" }
  local hits = {}

  local function draw_head()
    local ty = y + 32
    local tx = PAD
    if img then
      local iy = y + (head_h - img:height()) // 2
      S.rect(PAD - 2, iy - 2, img:width() + 4, img:height() + 4, 2, ui.LIGHT)
      S.image(img, PAD, iy)
      tx = PAD + img:width() + 30
    end
    local tw = W - tx - PAD - 90
    local nt = math.min(2, ft:lines(o.title or "", tw, 2))
    S.text_wrap(tx, ty, o.title or "", ft, tw, 2, 2, ui.BLACK)
    ty = ty + nt * (ft:height() + 2) + 8
    if o.subtitle then S.text_wrap(tx, ty, o.subtitle, fs, tw, 2, 4, ui.DARK) end
    -- close
    hits.close = { x = W - 110, y = y, w = 110, h = 100 }
    ui.draw_icon("close", W - 96, y + 22, 64, 64, 44, ui.DARK)
  end

  local function draw_quick(pressed)
    if #quick == 0 then return end
    local qy = y + head_h
    S.fill(PAD, qy, W - 2 * PAD, 2, ui.LIGHT)
    local cw = (W - 2 * PAD) // #quick
    hits.quick = {}
    for i, q in ipairs(quick) do
      local cx = PAD + (i - 1) * cw
      local r = { x = cx + 8, y = qy + 14, w = cw - 16, h = QUICK_H - 28 }
      hits.quick[i] = r
      local on = pressed == i
      S.rrect(r.x, r.y, r.w, r.h, 22, on and ui.BLACK or ui.WHITE)
      S.rrect_outline(r.x, r.y, r.w, r.h, 22, 3, q.disabled and ui.LIGHT or ui.BLACK)
      local fg = on and ui.WHITE or (q.disabled and ui.LIGHT or ui.BLACK)
      if q.icon then ui.draw_icon(q.icon, r.x + (r.w - 60) // 2, r.y + 14, 60, 60, 54, fg, on and ui.BLACK or ui.WHITE) end
      local t = q.label or ""
      S.text_ellipsis(r.x + math.max(8, (r.w - fq:width(t)) // 2), r.y + r.h - fq:height() - 12, t, fq, r.w - 16, fg)
    end
  end

  local function list_top() return y + head_h + quick_h end

  local function draw_row(i, k, pressed)
    local it = items[k]
    local ry = list_top() + (i - 1) * ROW
    local on = pressed == k
    S.fill(0, ry, W, ROW, on and ui.BLACK or ui.WHITE)
    local fg = on and ui.WHITE or (it.disabled and ui.LIGHT or ui.BLACK)
    local lx = PAD
    if it.icon then ui.draw_icon(it.icon, PAD, ry + (ROW - 56) // 2, 56, 56, 48, fg, on and ui.BLACK or ui.WHITE); lx = PAD + 84 end
    local f = (it.danger or it.bold) and ui.font(30, true) or fr
    if it.sub then
      S.text_ellipsis(lx, ry + 14, it.label, f, W - lx - PAD, fg)
      S.text_ellipsis(lx, ry + 20 + f:height(), it.sub, ui.font(22), W - lx - PAD, on and ui.WHITE or ui.DARK)
    else
      S.text_ellipsis(lx, ry + (ROW - f:height()) // 2, it.label, f, W - lx - PAD, fg)
    end
    if it.right then
      local rt = it.right
      S.text(W - PAD - fs:width(rt), ry + (ROW - fs:height()) // 2, rt, fs, on and ui.WHITE or ui.DARK)
    end
    if i < rows and not on then S.fill(lx, ry + ROW - 1, W - lx - PAD, 1, ui.LIGHT) end
  end

  local function draw_list(pressed)
    S.fill(0, list_top(), W, list_h, ui.WHITE)
    if #items == 0 then return end
    S.fill(PAD, list_top(), W - 2 * PAD, 2, ui.LIGHT)
    local first = (page - 1) * max_rows
    for i = 1, rows do
      local k = first + i
      if items[k] then draw_row(i, k, pressed) end
    end
    if pages > 1 then
      local py = list_top() + rows * ROW
      local f = ui.font(26)
      local t = string.format("%d / %d", page, pages)
      S.text((W - f:width(t)) // 2, py + (80 - f:height()) // 2, t, f, ui.DARK)
      local a = ui.font(44, true)
      if page > 1 then S.text(PAD, py + (80 - a:height()) // 2, "‹", a) end
      if page < pages then S.text(W - PAD - a:width("›"), py + (80 - a:height()) // 2, "›", a) end
      hits.prev = { x = 0, y = py, w = W // 3, h = 80 }
      hits.next = { x = W - W // 3, y = py, w = W // 3, h = 80 }
    end
  end

  function ov.draw()
    -- a lifted card: black edge with rounded top corners
    S.rrect(0, y - 4, W, h + 40, 34, ui.BLACK)
    S.rrect(0, y, W, h + 40, 30, ui.WHITE)
    S.fill(0, y + 40, W, h - 40, ui.WHITE)
    S.rrect(W // 2 - 40, y + 10, 80, 8, 4, ui.LIGHT)     -- grab handle
    draw_head()
    draw_quick()
    draw_list()
  end

  local function hit(r, tx, ty) return r and tx >= r.x and tx < r.x + r.w and ty >= r.y and ty < r.y + r.h end

  local function run(fn)
    ui.close_overlay(ov)
    if fn then fn() end
  end

  function ov.on_tap(tx, ty)
    if hit(hits.close, tx, ty) then ui.close_overlay(ov) return true end
    for i, r in ipairs(hits.quick or {}) do
      if hit(r, tx, ty) then
        local q = quick[i]
        if q.disabled then return true end
        draw_quick(i)
        S.refresh_sync("fast")
        run(q.fn)
        return true
      end
    end
    if pages > 1 and hit(hits.prev, tx, ty) and page > 1 then page = page - 1; draw_list(); ui.request_refresh("text") return true end
    if pages > 1 and hit(hits.next, tx, ty) and page < pages then page = page + 1; draw_list(); ui.request_refresh("text") return true end
    local lt = list_top()
    if ty >= lt and ty < lt + rows * ROW then
      local i = (ty - lt) // ROW + 1
      local k = (page - 1) * max_rows + i
      local it = items[k]
      if it and not it.disabled then
        draw_list(k)
        S.refresh_sync("fast")
        run(it.fn)
      end
      return true
    end
    return true
  end

  ui.open_overlay(ov)
  return ov
end
