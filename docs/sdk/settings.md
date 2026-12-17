# Settings

All system settings live in one **registry**
(`userspace/system/settings.c`). Each setting is described by data:

| Field | Meaning |
|---|---|
| `key` | `"light.brightness"` (dot-separated, stored in `/etc/glyphex.conf`) |
| `category` | category id (below) |
| `label`, `help` | text for the user |
| `type` | `bool`, `int`, `enum`, `action`, `info` |
| `min`, `max`, `step`, `unit` | for `int` |
| `options` | for `enum`: `{ {value, label, group, detail}, ... }`. Some are computed, e.g. installed home managers. Options with a `group` are picked in two steps (region → city); `detail` is a second line ("UTC−05:00 · now 13:53") |
| `grouped`, `value_group`, `value_detail` | enums with groups: whether to show a two-step picker; the current option's group and detail |
| `value`, `default`, `value_label` | current value, default, label of the current enum option |
| `restart` | takes effect after a restart |
| `advanced` | hide in simple UIs |
| `future` | stored now, used by a later feature |

Because UIs render settings **from this data**, a home manager that shows
`gx.settings` generically shows every setting, including ones added in
later GlyphexOS versions, without code changes. Atrium's `settingsui.lua`
does exactly that:

| type | Atrium shows |
|---|---|
| `bool` | a switch |
| `int` | a slider if the range has more than 12 steps, otherwise − value + |
| `enum` | the current option; tap opens a list of options with radio buttons |
| `action` | a button (asks for confirmation for power off / restart / boot menu) |
| `info` | label and text, refreshed when shown |

Setting a value (`gx.settings.set(key, value)`) validates it (range, step,
option), saves `/etc/glyphex.conf`, applies it at once (front light, refresh
policy, LED, …) and sends a `setting` event with the key to every running
package. Values are also readable directly in the file, which you can edit
on a PC.

## Categories and settings (API level 1)

### Display & light (`display`)
| Key | Type | Default | |
|---|---|---|---|
| `light.on` | bool | 0 | front light on/off |
| `light.brightness` | int 1–100 % | 30 | stock calibration tables (drivers/frontlight) |
| `light.warmth` | int 0–100 %, step 5 | 30 | 0 cool … 100 warm |
| `display.full_refresh_every` | enum 1,2,3,4,5,6,10,20,0 (never) | 6 | ghost cleaning (docs/display-refresh.md) |
| `display.fast_updates` | bool | 1 | A2/DU for black-and-white updates |
| `display.rotation` | enum cw, ccw | cw | restart |
| `ui.show_battery_percent` | bool | 1 | home managers: number next to the battery icon |
| `display.power_off_delay_ms` | int 200–5000 | 1000 | advanced |

### Reading (`reading`)
Preferences every reading manager should follow (reading-managers.md):
| Key | Type | Default | |
|---|---|---|---|
| `reading.font` | enum of installed font families | Noto Serif | your fonts in `~/Fonts` appear too |
| `reading.font_size` | int 5–24 pt | 9 | 1 pt = 4.17 px at 300 dpi |
| `reading.font_weight` | int 0–4 | 1 | font darkness |
| `reading.line_spacing` | enum 100/115/130/150/175/200 % | 130 | |
| `reading.margins` | enum narrow/normal/wide | normal | |
| `reading.justify`, `reading.hyphenation`, `reading.publisher_styles` | bool | 1 | |
| `reading.tap_zones` | enum sides/bottom/swipe | sides | |
| `reading.show_progress`, `reading.night_mode` | bool | 1, 0 | |
| `reading.comic_direction` | enum auto/ltr/rtl | auto | auto: right-to-left when the comic says it is manga |
| `reading.comic_fit` | enum page/width | page | |
| `reading.continue_series` | bool | 1 | offer / open the next book or chapter at the end |

### Reading managers (`readers`)
| Key | Type | Default | |
|---|---|---|---|
| `reading.managers` | info | | installed reading managers and their formats |
| `reading.manager` | enum of installed reading managers | org.glyphex.lectern | the default |
| `reading.manager.<format>` | enum: `auto` + managers that open the format | auto | one per format: epub, kepub, mobi, azw3, fb2, pdf, cbz, cbr, txt, html, rtf, image |

### Power & battery (`power`)
| Key | Type | Default | |
|---|---|---|---|
| `battery.level`, `battery.status` | info | | e.g. "58%", "On battery, about 10 h 40 min left" |
| `power.sleep_after` | enum minutes: 0,2,5,10,15,30,60 | 10 | auto sleep |
| `power.off_after` | enum hours asleep: 0,1,6,24,72,168 | 0 | auto power off (0 = never; an almost empty battery always switches off) |
| `power.sleep_cover` | bool | 1 | sleep cover (Hall sensor) |
| `power.sleep_screen` | enum logo, current, blank | logo | |
| `battery.details` | info | | advanced: mV, mA, °C, mAh |
| `led.heartbeat` | bool | 1 | advanced |

### Date & time (`time`)
`time.now` (info: "Tuesday, 8 December 2026, 13:53 (UTC−05:00)"), `time.24h`
(bool, 1), **`time.zone`** (enum of about 230 cities grouped by region, plus
fixed UTC offsets; default `Etc/UTC`), and `time.year`, `time.month`,
`time.day`, `time.hour`, `time.minute` (int, *volatile*: they read and set the
real-time clock in local time, nothing is stored).

Time zones are cities, like the stock firmware: the user picks a region,
then the nearest city; each city shows its current time, so it is enough to
pick the one whose clock matches. Every city carries its IANA time zone
rule (userspace/system/timezone.c, POSIX TZ strings checked against the
host's tz database by `make -C tools/tests tz`), so daylight saving time
switches by itself. The value is the IANA zone id (`America/New_York`, or
`America/New_York:Boston` for additional cities). The old `time.utc_offset`
(0.2.0) is migrated to the matching zone on first boot.

### Device (`device`)
| Key | Type | |
|---|---|---|
| `system.home` | enum of installed home managers | default home manager (restart) |
| `system.boot_menu_timeout` | enum s: 0 (default, start at once), 2, 3, 5, 10, -1 (always wait) | boot menu countdown |
| `system.touch_test` | action | touch test and calibration (the system takes over the screen, then sends `resume`) |
| `system.boot_menu` | action | stop all packages, show the boot menu |
| `system.restart`, `system.power_off` | action | |

### Storage (`storage`), Wi-Fi & sync (`network`), About (`about`)
Info only: `storage.space`, `storage.books`, `storage.apps`, `network.wifi`,
`about.version`, `about.build`, `about.device`, `about.display`,
`about.memory`, `about.uptime`, `about.serial` (advanced).

## Adding a setting (C)

Add a row to `table[]` in `userspace/system/settings.c`:

```c
S(.key = "reading.page_animation", .category = "reading", .label = "Page animation",
  .help = "Slide pages when turning.", .type = SETTING_BOOL, .def = "0",
  .apply = apply_page_animation),          /* optional: called at boot and on change */
```

For computed text, use `.type = SETTING_INFO, .info = fn`. For commands,
use `.type = SETTING_ACTION, .action = fn`. For options known only at run
time, use `.options_fn`. New categories go into `categories[]`.

## Package preferences

Settings in the registry are system-wide. A package's own preferences
belong in its folders: `gx.package.config_dir`, or
`gx.fs.write("prefs.txt", ...)` in the data directory.
