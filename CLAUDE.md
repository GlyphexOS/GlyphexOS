# CLAUDE.md — GlyphexOS for Kobo Clara HD (N249)

You are building **GlyphexOS**, a complete custom operating system for the **Kobo Clara HD model N249**. It is **not based on Linux**.

**Foundation**: FreeRTOS + Newlib (or newlib-nano). Everything FreeRTOS and Newlib do not provide is written in C or C++ (choose whichever is clearer or more performant for the specific component).

**GlyphexOS is Unix-like.** It is not Linux, but it should feel familiar to anyone who develops for Linux, BSD or macOS (see "Unix-like Design" below). When in doubt, do what a Unix system would do.

The goal is an OS that matches or exceeds the stock Kobo firmware in hardware support, battery life, page-turn speed, front-light quality, touch responsiveness, Wi-Fi reliability, and overall polish for an e-reader, while providing a clean application API so others can build apps for it.

## Hardware Facts

Verified against the device's own stock device tree and kernel (`stock-firmware/`, see `docs/hardware.md`).

- **SoC**: NXP i.MX6SLL (SoloLite), single Cortex-A9 @ 1 GHz, ARMv7-A, VFPv3-D32 + NEON
- **RAM**: 512 MB at 0x80000000
- **Storage**: Internal microSD on uSDHC2. The unpartitioned start of the card holds U-Boot (sector 2), NTX HW CONFIG (sector 1024), MCU firmware (1030), the DTB (1286), the U-Boot env (1536), the kernel (2048) and the panel-specific E-Ink waveform (sector 14336, already in i.MX EPDC format).
- **Display**: 6" E Ink Carta, 1448×1072 @ 300 ppi, 16 levels of gray, on-chip EPDC. Stock panel mode "PENG060D": 80 MHz pixel clock, 85 Hz.
- **Display power**: TI TPS65185 E-Ink PMIC on I2C2 @ 0x68.
- **Touch**: Cypress TT21000 (cyttsp5 family) on I2C2 @ 0x24, IRQ GPIO5_IO06, reset GPIO5_IO13.
- **Front light**: ComfortLight PRO (warm + cold LEDs) via TI LM3630A on I2C1 @ 0x36 (bank A = warm, bank B = cold), enable GPIO2_IO10. There is no MSP430 on this board.
- **Main PMIC**: Ricoh RC5T619 on I2C3 @ 0x32 (regulators, charger, fuel gauge, RTC, power-off).
- **Wi-Fi**: Realtek RTL8189FS on SDIO (uSDHC3), power GPIO4_IO29, reset GPIO5_IO00.
- **USB**: Micro-USB OTG1 (device mode for charging + file transfer).
- **Other**: Power button GPIO5_IO08, Hall sensor GPIO5_IO12, white LED GPIO5_IO07 (all active low). No page-turn buttons.
- **Board marking**: 37NB-E60K00+4A4 (or +4B0). Serial numbers often start with E60K02.

Different board revisions have different regulator wiring. Detect and handle both.

## Unix-like Design

GlyphexOS follows Unix conventions so that development feels like Linux/BSD/macOS:

- **One file tree.** A VFS with mount points. The root (`/`) is an ext2 filesystem on the SD card (readable and writable from any Linux PC). Virtual filesystems are mounted at `/dev` (devices) and `/proc` (kernel/process info).
- **Standard layout.** `/bin`, `/boot`, `/dev`, `/etc`, `/home`, `/lib`, `/mnt`, `/proc`, `/tmp`, `/usr`, `/var/log`, …
- **Everything is a file.** Devices appear under `/dev` (`console`, `null`, `zero`, `kmsg`, `mmcblk0`, `mmcblk0p1`, `fb0`, `input/touch0`, …).
- **POSIX-style API.** Programs use `open/read/write/close/lseek/stat/mkdir/unlink`, file descriptors 0/1/2, `opendir/readdir`, `printf`, `fopen`, errno. Newlib's syscalls are routed to the VFS.
- **Text configuration** in `/etc` (e.g. `/etc/glyphex.conf`, `/etc/fstab`, `/etc/hostname`).
- **Logging like syslog/dmesg.** A kernel log ring (`/dev/kmsg`) with `[seconds.micros] subsystem: message` lines, persisted to `/var/log/`.
- New subsystems should expose themselves through files (`/dev`, `/proc`) rather than ad-hoc APIs where reasonable.

## Logging Is Mandatory

Bring-up happens without a serial console (the SD card is moved between the Kobo and a PC), so the log on the card is the main debugging tool.

- Every driver logs what it detects, register values that matter, and every failure with enough detail to diagnose it remotely.
- The log is written to `/var/log/boot-NNNN.log` (with `/var/log/latest.log` pointing at the newest) and flushed after every line during boot, so a hang still leaves a trace.
- Crashes (data/prefetch abort, undefined instruction, asserts) dump registers and the log ring to the card before halting.
- Never wait on hardware without a timeout; log the timeout.

## Critical Non-Negotiables

1. **Waveform data is mandatory**. Without the correct panel-specific waveform the display will ghost, refresh slowly, or fail. Extract it from the original microSD before writing any display code.
2. The EPDC must be driven correctly (partial updates, full refreshes, proper timing, waveform selection).
3. Front-light color temperature and brightness must be controllable independently and smoothly (including very low levels).
4. Power management must put the system into deep sleep with near-zero draw when idle (stock achieves weeks of standby).
5. Touch must be low-latency and accurate.
6. Boot must be fast and reliable (U-Boot or custom bootloader → FreeRTOS kernel → userspace).

## Repository Structure

```
glyphexos/
├── CLAUDE.md
├── README.md
├── Makefile                 ← `make` builds the kernel, `make image` the SD card image
├── brand/                   ← the logo (SVG and PNG) and how to use it
├── docs/                    ← hardware.md, overview.md, waveform.md, known-issues.md, building.md
├── hardware/                ← pinmux.md, board-revisions.md, serial-console.md
├── boot/                    ← startup assembly, vectors, linker script
├── kernel/                  ← FreeRTOS (vendored), arch (MMU/caches/exceptions), core, VFS + filesystems
├── drivers/                 ← soc/ uart/ i2c/ mmc/ epdc/ touch/ frontlight/ power/ usb/ wifi/
├── include/glyphex/         ← kernel and driver API headers
├── packages/                ← built-in packages only: atrium, lectern, store, setup
├── userspace/               ← init, UI, app API
├── rootfs/                  ← skeleton of the ext2 root filesystem (/etc, /var, …)
├── tools/                   ← host tools (font generator, SD image builder, flasher, tests)
├── stock-firmware/          ← copy of the original Kobo card (proprietary, git-ignored)
└── waveforms/               ← extracted EPDC waveforms (proprietary, git-ignored)
```

`stock-firmware/` and `waveforms/` are proprietary and must never be committed (enforced by `.gitignore`). The image builder reads the stock boot area from `stock-firmware/raw/boot-area.img`.

## Coding Rules

- Primary language: C. C++ is acceptable (and preferred) where it improves clarity or performance without heavy runtime cost.
- FreeRTOS for scheduling, tasks, queues, semaphores, timers, and tickless idle.
- Newlib / newlib-nano for the C library.
- Everything else (drivers, EPDC engine, UI, EPUB rendering, app API, etc.) is custom C or C++.
- Every driver must be written against the actual register map from the i.MX6SLL Reference Manual and the pinmux from the device tree (the stock DTB in `stock-firmware/` is authoritative for this board; mainline `imx6sll-kobo-clarahd.dts` agrees).
- Power management is a first-class citizen from the start.
- Test what can be tested off-device: host unit tests (e.g. ext2 against `e2fsck`) and QEMU `sabrelite` (same UART, GIC, GPT/EPIT and uSDHC addresses as the i.MX6SLL).
- The final image must be flashable by a normal user (replace the internal microSD or provide a recovery path).

## Success Criteria

- Boot to a usable home screen quickly from cold power-on.
- Multi-week standby battery life with Wi-Fi and front light off.
- Full and partial screen updates with quality equal to or better than stock.
- Accurate, low-latency touch.
- Correct ComfortLight PRO control (brightness + color temperature).
- Support for the major ebook formats the stock firmware supports.
- Clean suspend/resume.
- Recoverable if a bad image is flashed.
- Clean application API so third parties can write apps.

Start with the ordered overview in `docs/overview.md` and the hardware documentation. Do not skip waveform extraction or serial console bring-up.

## Texts and languages

Every text a user sees goes through `tr("...")` (Lua), `T("...")` (C) or a
manifest field, in plain English. Translations are gettext files
(`rootfs/usr/share/glyphex/locale/<lang>.po`, `locale/<lang>.po` in packages);
`tools/i18n.py` collects, updates and checks them. See docs/sdk/translations.md.

**Every new or changed text is translated by hand into every supported language, in the
same change.** This holds for everything that is not code itself: the kernel, the toolkit, the
built-in packages, every app in GlyphexOS-apps, setup, error messages, settings and their
help. Languages: `ar cs de el es fa fr he hi id it ja ko nl pl pt ru sv th tr uk vi zh` (plus
English in the source).

- "By hand" means: you write each translation yourself, knowing where the text stands on the
  screen. No translation model, no service, no copying the English. Short words are the ones
  that go wrong ("Play" a game, "Open" network, "Back"), so look at the code first.
- Use the words the catalogue already uses for the same thing (search the `.po` files),
  keep `%s`/`%d` (numbered when the order changes) and fill every plural form.
- Never glue sentences from pieces; use `trn` for numbers.
- After a change: `tools/i18n.py update [app folder]`, then `tools/i18n.py missing [app folder]`
  must print nothing. `tools/publish.sh` refuses to go on otherwise.
- Look at one right-to-left (ar) and one wide-script (ja or zh) screen in gxsim when the
  layout changed. Boards, clocks, English words and ticks are not mirrored (`no_mirror`, `ui.tick`).
- Scripture and literature are never translated by you.
- Names, descriptions and changelogs of apps, release notes and the website are in plain English.
Right-to-left languages mirror the whole interface: never assume left to right.

## Releases, updates and the App Store (how to ship)

GlyphexOS updates itself from GitHub; apps come from the App Store. Details:
docs/updates.md and docs/sdk/app-repositories.md.

- **GitHub**: system releases go to **GlyphexOS/GlyphexOS** (releases tagged
  `v<version>`); the official app repository is **GlyphexOS/apps**, kept locally
  next to this repository in `../GlyphexOS-apps` (remote `origin` =
  GlyphexOS/apps). Devices read
  `https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini`
  and `https://raw.githubusercontent.com/GlyphexOS/apps/main/index.ini`.
- **Desktop app**: **GlyphexOS/desktop**, kept locally in `../GlyphexOS-desktop`
  (Rust): backup, install, repair, books, settings and encrypted homes from a
  PC. Its own ext2 and install code must keep matching `tools/mksdimage.py`
  and `kernel/vfs/ext2.c`. Pushing a tag `v<version>` there builds a release.
- **Website**: **GlyphexOS/glyphexos.github.io** (https://glyphexos.github.io), kept locally
  in `../glyphexos.github.io`. `./build.py` there turns `pages/` and the guides of this
  repository, GlyphexOS-apps and the desktop app into `docs/…`; the result is committed
  and served by GitHub Pages. Guides are only edited in their own repository. Run it and push
  after a release or when a guide changed.
- **Organisation**: **GlyphexOS/.github** holds the profile page, SECURITY.md and
  CODE_OF_CONDUCT.md, kept locally in `../GlyphexOS-org`.
- **Built in** (in the image and in updates, `/usr/share/glyphex/packages`):
  atrium, lectern, store, setup (`SYSTEM_PACKAGES` in tools/mksdimage.py), the
  only packages in this repository (`packages/`). The user decided: the home
  manager, the reading manager and the App Store (plus the first-start setup).
  **Every other package is an app** (Files included): its source lives in
  GlyphexOS-apps (`src/<app>`, with its own Makefile, QuickJS and libolm) and
  it ships only through the App Store. Never put app sources, app builds or
  preinstalled apps into this repository or the image.
- **Changing an app**: edit it in `GlyphexOS-apps/src/<app>`, bump `version`
  in its `manifest.ini` (devices only see newer versions) and say what changed
  at the top of its `CHANGELOG.md` (`## 1.2.0 (2026-01-31)` and a list, for the people who
  use it); `python3 tools/check_apps.py` must find no problems; if it needs a newer GlyphexOS raise `api` and set
  `min_system`. Then run `tools/publish.sh`.
- **New GlyphexOS version**: bump `GLYPHEX_VERSION` (include/glyphex/kernel.h) and `rootfs/etc/os-release`, write
  `docs/release-notes/<version>.md` (first paragraph = text shown on the
  device; only what changed in the kernel and the built-in managers, no app
  changes, no code names), run `make test` (includes the updater
  test), then `tools/publish.sh`; commit the `releases.ini` it writes. Afterwards rebuild and push the website.
- **tools/publish.sh** builds the kernel, `build/release/` (the `.gxu` + `.ini`)
  and runs `make repo` in GlyphexOS-apps (native libraries checked against the
  kernel's exports, catalogue regenerated) and commits it. It prints the two
  publishing commands (`git push` of the apps repo, `gh release create ...`).
- **Notices** (news/warnings to every reader without a release): add a section
  to `notices.ini` in this repository and push (docs/updates.md "Notices").

### Publishing is your job (standing permission from the user)

You are allowed **and expected** to push and publish in the user's name with
`git` and `gh`: commit and push this repository, push GlyphexOS-apps, create
GitHub releases on GlyphexOS/GlyphexOS. Do it as part of finishing the work,
without asking each time. Rules:

- **Keep the remotes current**: when a piece of work is done and builds, commit
  it and push it, so GitHub always has the code that is on the device.
- **Every new image is also an update**: whenever you build an image for the
  user to flash with a new version, also bump the version properly (kernel.h,
  os-release, docs/release-notes/<version>.md), run `make test`, run
  `tools/publish.sh` and publish the release (`gh release create v<version> ...`
  with the `.gxu`, `glyphexos-update.ini` and the release notes), so cards
  already in use get the same system over Wi-Fi. Never reuse a version number
  that is already released: bump it.
- **Every app change goes to the store**: when you change an app or add a new
  one, bump its `version` in `manifest.ini` (new apps: `tools/new_app.py`, a unique id, an
  icon, a `category =` in the manifest, a `CHANGELOG.md`), follow POLICIES.md there, then `tools/publish.sh` and
  push GlyphexOS-apps. A built-in package (SYSTEM_PACKAGES) ships with the
  next system update instead.
- **Do not screw anything up**: never force-push, never rewrite or delete
  published history, tags or releases, never push secrets, `stock-firmware/`,
  `waveforms/` or anything proprietary. Check `git status` / `git diff --stat`
  before committing, build and test before publishing, and verify the result
  after (`gh release view`, `git log origin/main -1`). If something looks wrong
  (unexpected files, a failing test, a diverged branch), stop and tell the user
  instead of pushing.
- **Never** put proprietary files in a release or the apps repo (Wi-Fi
  firmware, waveforms, anything from stock-firmware/). mkrelease only packs
  system files built from this repository.
- **Flashing**: the user flashes cards themselves. Give them the full command:
  `sudo <this repository>/tools/flash-sd.sh /dev/sda` (written out in full)
  (check `lsblk` first: the card is a 7.4 GB removable disk in a USB reader).
  Before flashing over a used card, back up its /var/log into
  build/device-logs/<date>/. `make image` = system only (apps via the store).
  The user prefers updates over flashing: release a new version instead of
  handing out an image whenever the device can update itself.

