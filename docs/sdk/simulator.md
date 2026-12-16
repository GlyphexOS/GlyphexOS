# gxsim: packages on a PC

`gxsim` runs a GlyphexOS package on a Linux PC with the **same code as the
device**: Lua 5.4, the `gx` API (`userspace/runtime/lapi*.c`), fonts and
graphics, settings, packages and the library. Only the hardware is
simulated: the battery reads 58 % and the display "refreshes" instantly.

```bash
make sim                                     # -> build/sim/gxsim
tools/sim/mksysroot.py build/sim/sysroot     # rootfs + bundled packages + your stock books
build/sim/gxsim <sysroot> <package.gxa> <script.txt> <screenshot-dir> [arg]   # arg: gx.package.arg ("background")
build/sim/gxsim <sysroot> --bootmenu <text.txt> <dir>    # boot menu preview
```

Device paths (`/home/reader/...`, `/etc/...`, `/usr/...`, `/var/...`) are
mapped into the sysroot. Settings you change in the simulator are saved in
the sysroot's `/etc/glyphex.conf`.

## Scripts

One command per line, `#` for comments:

| Command | |
|---|---|
| `wait <ms>` | let time pass; timers fire in order (simulated time: instant) |
| `sleep <ms>` | the same, but real time passes too, so network requests (made with curl in the simulator) can finish |
| `tap <x> <y>` | tap (portrait coordinates, 1072 × 1448) |
| `long <x> <y>` | long press |
| `swipe left\|right\|up\|down` | swipe across the middle |
| `drag <x0> <y0> <x1> <y1>` | down, 8 moves, up (sliders, drawing) |
| `battery` | toggle charging and send a `battery` event |
| `shot <name>` | write `<dir>/<name>.pgm` |
| `library files` | send a `library` event (what the FTP server sends after uploads) |
| `sh <command>` | run a host shell command (e.g. copy a book into the sysroot) |
| `wake` | the reader woke from sleep (`on_wake`) |
| `resume launch:<arg>` | the app is opened again (from the background); `<arg>` as in `gx.package.arg` |

Wi-Fi goes through the same states as on the device in simulated time:
switching on takes ~0.8 s, a scan ~1.8 s, connecting ~2.5 s (with the
`step` texts), so use `wait` to capture each screen. `GXSIM_WIFI_INSTANT=1`
restores the old instant behaviour.

When the script ends, the package gets `quit`. Exit status 1 means the
package stopped with an error (printed with a traceback).

`--bootmenu`: line 1 of the text file is the countdown line, line 2 an
error message (may be empty).

## Not simulated

App launching (logged, not started), sleep, the boot menu's input, real
refresh timing, and memory limits.
