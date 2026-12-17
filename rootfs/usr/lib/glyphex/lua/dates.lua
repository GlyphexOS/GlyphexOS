--[[
GlyphexOS: dates in the user's language (system module).

  local dates = require("dates")
  dates.text(t, "long")        "Tuesday, 16 December 2026"
  dates.text(t, "day")         "Tuesday, 16 December"
  dates.text(t, "medium")      "16 December 2026"
  dates.text(t, "short")       "16 Dec"
  dates.text(t, "month")       "December 2026"
  dates.MONTHS, MONTHS_SHORT   names, 1 = January
  dates.DAYS, DAYS_SHORT, DAYS_MIN   1 = Sunday
  dates.first_day()            first day of the week, 0 = Sunday (Settings > Language & time)
  dates.ago(utc)               "today", "yesterday", "3 days ago", ...
  dates.days(y, m, d)          days since 1 January 1970;  dates.civil(days) -> y, m, d
  dates.month_days(y, m)       28..31
  dates.weekday(days)          0 = Sunday

t: a table { year, month, day } (gx.time.localtime() gives one), or a day
number of dates.days().
]]

local D = {}

D.MONTHS = { tr("January"), tr("February"), tr("March"), tr("April"), tr("May"), tr("June"), tr("July"), tr("August"),
             tr("September"), tr("October"), tr("November"), tr("December") }
-- inside a date many languages write the name differently ("17 декабря", not "декабрь"); English does not
D.MONTHS_DATE = { tr("{month}:January"), tr("{month}:February"), tr("{month}:March"), tr("{month}:April"),
                  tr("{month}:May"), tr("{month}:June"), tr("{month}:July"), tr("{month}:August"),
                  tr("{month}:September"), tr("{month}:October"), tr("{month}:November"), tr("{month}:December") }
for i, v in ipairs(D.MONTHS_DATE) do D.MONTHS_DATE[i] = v:gsub("^{month}:", "") end
D.MONTHS_SHORT = { tr("Jan"), tr("Feb"), tr("Mar"), tr("Apr"), tr("May "), tr("Jun"), tr("Jul"), tr("Aug"), tr("Sep"), tr("Oct"),
                   tr("Nov"), tr("Dec") }
D.MONTHS_SHORT[5] = D.MONTHS_SHORT[5]:gsub("%s+$", "")
D.DAYS = { tr("Sunday"), tr("Monday"), tr("Tuesday"), tr("Wednesday"), tr("Thursday"), tr("Friday"), tr("Saturday") }
D.DAYS_SHORT = { tr("Sun"), tr("Mon"), tr("Tue"), tr("Wed"), tr("Thu"), tr("Fri"), tr("Sat") }
-- one or two letters, over the columns of a calendar
D.DAYS_MIN = { tr("Su"), tr("Mo"), tr("Tu"), tr("We"), tr("Th"), tr("Fr"), tr("Sa") }

-- How a date is written. Translations may reorder the parts and add words.
local PATTERN = {
  long = tr("{weekday}, {day} {month} {year}"),
  day = tr("{weekday}, {day} {month}"),
  medium = tr("{day} {month} {year}"),
  short = tr("{day} {mon}"),
  month = tr("{month} {year}"),
}

function D.days(y, m, d)
  y = m <= 2 and y - 1 or y
  local era = (y >= 0 and y or y - 399) // 400
  local yoe = y - era * 400
  local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + d - 1
  return era * 146097 + yoe * 365 + yoe // 4 - yoe // 100 + doy - 719468
end

function D.civil(z)
  z = z + 719468
  local era = (z >= 0 and z or z - 146096) // 146097
  local doe = z - era * 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local m = mp < 10 and mp + 3 or mp - 9
  return yoe + era * 400 + (m <= 2 and 1 or 0), m, doy - (153 * mp + 2) // 5 + 1
end

function D.weekday(days) return (days + 4) % 7 end

function D.month_days(y, m)
  return m == 12 and 31 or D.days(y, m + 1, 1) - D.days(y, m, 1)
end

function D.today()
  local t = gx.time.localtime()
  return t and D.days(t.year, t.month, t.day) or 0
end

function D.text(t, style)
  if type(t) == "number" then
    local y, m, d = D.civil(t)
    t = { year = y, month = m, day = d }
  end
  local wd = D.weekday(D.days(t.year, t.month, t.day))
  local v = { weekday = D.DAYS[wd + 1], wd = D.DAYS_SHORT[wd + 1], day = t.day, month = (style == "month" and D.MONTHS or D.MONTHS_DATE)[t.month], mon = D.MONTHS_SHORT[t.month],
              year = t.year, num = string.format("%02d", t.month) }
  return (PATTERN[style or "medium"]:gsub("{(%a+)}", function(k) return tostring(v[k] or "") end))
end

function D.first_day()
  local v = gx.settings.get("time.first_day")
  return tonumber(v) or gx.i18n.first_day or 1
end

function D.ago(utc)
  if not utc or utc == 0 or not gx.time.valid() then return nil end
  local lt = gx.time.localtime(utc)
  local d = D.today() - D.days(lt.year, lt.month, lt.day)
  if d < 0 then return nil end
  if d == 0 then return tr("today") elseif d == 1 then return tr("yesterday") elseif d < 30 then return trn("%s day ago", "%s days ago", d)
  elseif d < 365 then return trn("%s month ago", "%s months ago", d // 30) end
  return trn("%s year ago", "%s years ago", d // 365)
end

return D
