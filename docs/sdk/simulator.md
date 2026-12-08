# gxsim: packages on a PC

`gxsim` runs a GlyphexOS package on a Linux PC with the **same code as the
device**: Lua 5.4, the `gx` API (`userspace/runtime/lapi*.c`), fonts and
graphics, settings, packages and the library. Only the hardware is
simulated: the battery reads 58 % and the display "refreshes" instantly.

```bash
make sim                                     # -> build/sim/gxsim
tools/sim/mksysroot.py build/sim/sysroot     # rootfs + bundled packages + your stock books
build/sim/gxsim <sysroot> <package.gxa> <script.txt> <screenshot-dir>
build/sim/gxsim <sysroot> --bootmenu <text.txt> <dir>    # boot menu preview
```

Device paths (`/home/reader/...`, `/etc/...`, `/usr/...`, `/var/...`) are
mapped into the sysroot. Settings you change in the simulator are saved in
the sysroot's `/etc/glyphex.conf`.

## Scripts

One command per line, `#` for comments:

| Command | |
|---|---|
| `wait <ms>` | let time pass; timers fire in order |
| `tap <x> <y>` | tap (portrait coordinates, 1072 × 1448) |
| `long <x> <y>` | long press |
| `swipe left\|right\|up\|down` | swipe across the middle |
| `drag <x0> <y0> <x1> <y1>` | down, 8 moves, up (sliders, drawing) |
| `battery` | toggle charging and send a `battery` event |
| `shot <name>` | write `<dir>/<name>.pgm` |

When the script ends, the package gets `quit`. Exit status 1 means the
package stopped with an error (printed with a traceback).

`--bootmenu`: line 1 of the text file is the countdown line, line 2 an
error message (may be empty).

## Not simulated

App launching (logged, not started), sleep, the boot menu's input, real
refresh timing, and memory limits.
