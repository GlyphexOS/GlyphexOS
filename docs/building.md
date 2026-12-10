# Building, Testing, Flashing and Reading Logs

## Requirements (host)

- `arm-none-eabi-gcc` + `arm-none-eabi-newlib` (Arch: `arm-none-eabi-gcc arm-none-eabi-newlib`)
- `python3` with Pillow (font generation), `e2fsprogs` (`mke2fs`, `e2fsck`, `debugfs`), `dtc`
- Optional: `qemu-system-arm` for `make qemu` / the regression test
- `stock-firmware/raw/boot-area.img` — the raw start of the original Kobo card
  (`tools/dump-stock-raw.sh`); it provides U-Boot, HW CONFIG, the device tree and the waveform

## Make targets

| Command | Result |
|---|---|
| `make` | `build/glyphex.bin` — the kernel (an ARM zImage the stock U-Boot boots) |
| `make image` | `build/glyphex-sdcard.img` — full SD card image (280 MiB) |
| `make QEMU=1` | QEMU variant in `build/qemu/` (root SD on uSDHC4, which is where QEMU attaches it) |
| `make qemu` | build the QEMU variant and boot it (`tools/run-qemu.sh`) |
| `make test` | host tests: ext2/VFS against `e2fsck`/`debugfs` |
| `tools/tests/qemu_regress.sh` | three QEMU boots: normal, deliberate crash, crash report recovery |

## Packages and the simulator

```bash
make packages                      # build/packages/*.gxa (Atrium, Sketchpad, System Monitor)
make sim                           # build/sim/gxsim: run packages on the PC
```

`make image` packs `packages/*` and installs them into `/home/reader/Homes`
or `/home/reader/Apps` on the card. It also copies the EPUBs from the
original card's user partition (`stock-firmware/user-partition/*.epub`) into
`/home/reader/Books`. See [sdk/README.md](sdk/README.md).

## Flashing the card

Put the microSD card in a USB card reader, find its device name (`lsblk`),
then run (with the full path, from anywhere):

```bash
sudo /home/swight/Documents/GitHub/GlyphexOS/tools/flash-sd.sh /dev/sdX
```

The script refuses non-removable disks and the system disk, asks you to type
`YES`, writes the image and reads it back to verify it.

Flashing replaces the whole root partition, including `/var/log`. Copy the
logs off first if you still need them (`/var/log/*.log`, `power.log`).

## What you should see on the Kobo

1. Press the power button. The stock U-Boot starts GlyphexOS (a few seconds).
2. The white LED turns on as soon as the GlyphexOS kernel runs.
3. The screen is cleared to white (INIT waveform), then the boot screen appears and
   fills in, one line per hardware component: `OK`, `WARN`, `FAIL` or `SKIP`.
4. The front light briefly ramps warm, then cold (self test), then turns off.
5. The **boot menu** appears. On the first boot after flashing it waits: tap
   **Atrium** to start it. It becomes the default, and later boots start it
   after a 3-second countdown (tap to stop). **Hardware status** shows the
   bring-up screen with the **TOUCH TEST**; **Power off** switches off.
6. Atrium: Library, Apps, Settings in the dock; battery and front light in
   the top bar. Press the power button briefly to sleep and again to wake.
7. Hold the power button for 2 seconds to power off (clean shutdown, "Powered off"
   screen stays on the panel). If a home manager crashes, the boot menu comes
   back and shows the error.

**Kernel signature:** right after U-Boot hands over, the LED goes dark for about a second,
flashes 3 times quickly, then stays on. That pattern only comes from the GlyphexOS kernel;
if it never appears, U-Boot did not start GlyphexOS.

LED meaning afterwards: **solid on** = the kernel started but stopped early (before the
LED step); then, repeating every 3 seconds:

| Blinks | Meaning |
|---|---|
| 2 | everything needed for diagnosis works (SD card log + display) |
| 3 | display works, but the SD card / log could not be used (see the screen) |
| 4 | SD card log works, but the display failed (read `/var/log/latest.log`) |
| 5 | neither SD card nor display works |

No light at all after pressing the power button means the GlyphexOS kernel never started.

If the SD card fails, the display still works: the kernel uses the copy of the
waveform the stock U-Boot already loaded into RAM, and the boot screen lists the
last error messages at the bottom.

**Kernel size limit.** The stock U-Boot (`load_ntxkernel`) reads exactly 9216
sectors (4.5 MiB = 4718592 bytes) from sector 2048, whatever the NTX header at
sector 2047 says. A bigger kernel boots cut off. `make` and `mksdimage.py` refuse
such a kernel, and at boot the kernel checks a marker in its last 8 bytes
(`kernel image: N bytes, loaded completely` in the log; otherwise it stops with
"kernel image incomplete"). App code belongs in packages (docs/sdk/native.md),
not in the kernel.

If text never appears but a grid of squares does, the display's text path failed and
GlyphexOS is showing status squares instead: black = OK, dark gray = warning,
light gray = failure, small square = skipped (one square per component, left to
right, top to bottom, in the order of the boot screen).

## Reading the logs on a PC

Partition 1 of the card is plain ext2; Linux mounts it automatically
(label `glyphex-root`). Files:

| File | Content |
|---|---|
| `/var/log/early.log` | the first part of the last boot's log, written straight to the card's sectors from the first lines of the kernel (before the filesystem or SD driver exist) - read this first if `latest.log` is missing |
| `/var/log/latest.log` | kernel log of the last boot (symlink to `boot-NNNN.log`) |
| `/var/log/boot-NNNN.log` | log of boot number NNNN (last 50 kept) |
| `/var/log/hardware.txt` | one-line-per-component summary of the last boot |
| `/var/log/panic.log` | report of the last crash (starts with `GLYPHEXOS PANIC`) |
| `/var/log/crash-NNNN.log` | crash report of boot NNNN, saved on the following boot |
| `/etc/glyphex.conf` | settings (rotation, touch calibration, serial console) |

Crash addresses (`pc=0x808…`) can be resolved with
`arm-none-eabi-addr2line -e build/glyphex.elf -f 0x808…` using the ELF of the same build.

## Settings (`/etc/glyphex.conf`)

```
display.rotation = cw      # cw, ccw, 0, 180 - flip cw/ccw if the screen is upside down
touch.swap_xy = 1          # set by the touch test calibration
touch.invert_x = 1
touch.invert_y = 0
console.uart = 1           # mirror the log to UART1
debug.crash_test = 0       # 1 = deliberately crash after bring-up (tests crash reports)
```

## Images, apps and releases (0.7.0)

- `make image` builds a card with the system and the built-in packages
  (Atrium, Lectern, Files, App Store, Setup). Apps come from the App Store;
  `make image WITH_APPS=1` also puts every app of `packages/` into `~/Apps`
  (development, or before the apps repository is published).
- `make release` builds a system update (`build/release/`, see
  docs/updates.md) and the App Store repository (`build/apps-repo/`, see
  docs/sdk/app-repositories.md).
- `make test` includes the updater test (`tools/tests/update_test.c`).
