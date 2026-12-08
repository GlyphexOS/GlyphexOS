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
| `options` | for `enum`: `{ {value, label}, ... }`. Some are computed, e.g. installed home managers |
| `value`, `default`, `value_label` | current value, default, label of the current enum option |
| `restart` | takes effect after a restart |
| `advanced` | hide in simple UIs |
| `future` | stored now, used by a later feature (the reader) |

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
| `light.brightness` | int 1–100 % | 30 | perceptual curve |
| `light.warmth` | int 0–100 %, step 5 | 30 | 0 cool … 100 warm |
| `display.full_refresh_every` | enum 1,2,3,4,5,6,10,20,0 (never) | 6 | ghost cleaning (docs/display-refresh.md) |
| `display.fast_updates` | bool | 1 | A2/DU for black-and-white updates |
| `display.rotation` | enum cw, ccw | cw | restart |
| `ui.show_battery_percent` | bool | 1 | home managers: number next to the battery icon |
| `display.power_off_delay_ms` | int 200–5000 | 1000 | advanced |

### Reading (`reading`), all `future`
`reading.font` (serif/sans), `reading.font_size` (6–32 pt, 12),
`reading.line_spacing` (100/120/140/170/200 %), `reading.margins`
(narrow/normal/wide), `reading.justify`, `reading.hyphenation`,
`reading.tap_zones` (sides/bottom/swipe), `reading.show_progress`,
`reading.night_mode`.

### Power & battery (`power`)
| Key | Type | Default | |
|---|---|---|---|
| `battery.level`, `battery.status` | info | | e.g. "58%", "On battery, about 10 h 40 min left" |
| `power.sleep_after` | enum minutes: 0,2,5,10,15,30,60 | 10 | auto sleep |
| `power.off_after` | enum hours asleep: 0,1,6,24,72,168 | 24 | auto power off |
| `power.sleep_cover` | bool | 1 | sleep cover (Hall sensor) |
| `power.sleep_screen` | enum logo, current, blank | logo | |
| `battery.details` | info | | advanced: mV, mA, °C, mAh |
| `led.heartbeat` | bool | 1 | advanced |

### Date & time (`time`)
`time.now` (info), `time.24h` (bool, 1), `time.utc_offset` (enum minutes,
0), and `time.year`, `time.month`, `time.day`, `time.hour`, `time.minute`
(int, *volatile*: they read and set the real-time clock in local time,
nothing is stored).

### Device (`device`)
| Key | Type | |
|---|---|---|
| `system.home` | enum of installed home managers | default home manager (restart) |
| `system.boot_menu_timeout` | enum s: 0, 2, 3, 5, 10, -1 (always wait) | boot menu countdown |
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
