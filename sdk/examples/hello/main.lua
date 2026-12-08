-- Hello: the smallest useful GlyphexOS app (see docs/sdk/tutorial.md).
local ui = require("ui")

local taps = 0
local root = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }

local title = root:add(ui.Label{ x = 0, y = 300, w = ui.W, h = 80, align = "center",
                                 font = ui.font(64, true), text = "Hello, GlyphexOS!" })
local count = root:add(ui.Label{ x = 0, y = 420, w = ui.W, h = 50, align = "center",
                                 font = ui.font(32), gray = ui.DARK, text = "Tap the button" })

local button = root:add(ui.Button{ x = (ui.W - 400) // 2, y = 560, w = 400, h = 110, label = "Tap me",
                                   style = "filled" })
function button:on_tap()
  taps = taps + 1
  count.text = "Tapped " .. taps .. (taps == 1 and " time" or " times")
  count:redraw("text")
end

local close = root:add(ui.Button{ x = (ui.W - 400) // 2, y = 720, w = 400, h = 110, label = "Close" })
function close:on_tap() gx.exit() end

ui.run{ root = root }
