# GlyphexOS

**An operating system for the Kobo Clara HD e-reader, written from scratch.**

GlyphexOS replaces the Kobo's stock software (Linux and Nickel) with its own
system. It is not based on Linux: it is a small kernel built on
[FreeRTOS](https://www.freertos.org) and [newlib](https://sourceware.org/newlib/),
with every driver, the file system, the display engine and the user
interface written for this one device. It feels like a Unix system to
develop for (a file tree with `/dev` and `/proc`, file descriptors, `printf`),
and apps are written in Lua with an optional native part in C.

> Status: **0.7.0 "harbor"**, under active development. It boots, reads
> books, runs apps, does Wi-Fi, sleeps and updates itself, but it is young
> software: keep a copy of your Kobo's original SD card.

## What it does

- **Reading**: EPUB/KEPUB, MOBI/AZW3, FB2, PDF, CBZ/CBR, TXT, HTML, RTF and
  images, with the bundled reading manager *Lectern*: fonts, margins,
  hyphenation, highlights, notes, bookmarks, a dictionary, reading
  statistics and a reading timer.
- **The E Ink display driven directly**: the panel's own waveform, partial
  and full refreshes chosen per update, ghosting tracked and cleaned.
- **ComfortLight PRO**: brightness and colour temperature, down to very low
  levels.
- **Home screen** *Atrium*: library with covers and series, reading
  progress, apps, and all settings.
- **App Store** with GlyphexOS updates, and apps from the official
  repository or any repository you add (Browser, Matrix chat, Bible,
  Dictionary, Downloads, Notes, Text Editor, Sketchpad, Gallery, …).
- **Updates over Wi-Fi**: a notification when a new version is out, and an
  install that keeps your books, apps and settings and survives a power cut.
- **Wi-Fi** (RTL8189FS, WPA2), **FTP** file access, **USB** mass storage
  for copying books, **deep sleep** for long standby, touch, power button,
  sleep cover, battery gauge and charging.
- **Robust by design**: every boot leaves a log on the card; a crashing or
  hanging app is stopped without taking the system down and can be reset;
  a kernel panic writes a report and restarts.

## Hardware

Kobo Clara HD (model **N249**, board E60K00): NXP i.MX6SLL, 512 MB RAM,
6" 300 ppi E Ink Carta, internal microSD card. Details in
[docs/hardware.md](docs/hardware.md). No other model is supported.

## Installing

GlyphexOS runs from the Kobo's internal microSD card.

1. Open the Kobo and take out the microSD card.
2. **Make a full copy of it** on your computer. You need it: the image is
   built from the card's own boot area (U-Boot, factory calibration and the
   display waveform, which are specific to your device and not
   redistributable), and it lets you go back to the stock software.
3. Build the image (below) with your card copy in `stock-firmware/`, write
   it with `tools/flash-sd.sh /dev/sdX`, put the card back.
4. On the first start a short setup asks about the front light, your name
   and Wi-Fi.

Later versions arrive over Wi-Fi (*App Store › Updates*). See
[docs/building.md](docs/building.md) and [docs/updates.md](docs/updates.md).

## Building

Needs `arm-none-eabi-gcc`, Python 3 with Pillow, `e2fsprogs` and a copy of
the stock card (see [docs/building.md](docs/building.md)).

```bash
make              # the kernel: build/glyphex.bin
make packages     # all packages (.gxa) into build/packages
make image        # the SD card image: build/glyphex-sdcard.img (the system; apps come from the App Store)
make sim          # gxsim: run packages on a PC (docs/sdk/simulator.md)
make test         # host tests (ext2 vs e2fsck, the updater with a power cut, ...)
make release      # a system update + the App Store repository content
```

## Writing apps

Apps are ZIP packages (`.gxa`) with a `manifest.ini`, Lua code and optional
native libraries, and run in their own process with the `gx` API and the
`ui` toolkit. Start with the [tutorial](docs/sdk/tutorial.md), the
[Lua API](docs/sdk/lua-api.md) and [packages](docs/sdk/packages.md); test
them on a PC with the [simulator](docs/sdk/simulator.md); publish them in
your own [app repository](docs/sdk/app-repositories.md) that anyone can add
to their App Store.

## Repository layout

| Path | |
|---|---|
| `boot/` | startup code, vectors, linker script |
| `kernel/` | FreeRTOS (vendored), MMU/caches/exceptions, core services, VFS, ext2, devfs, procfs |
| `drivers/` | SoC (clocks, pins, GPIO), I2C, SD card, EPDC/PXP display, touch, front light, PMICs, USB, Wi-Fi |
| `userspace/` | init, boot menu, runtime (processes, Lua API), documents, network (lwIP, FTP, HTTPS), system services (settings, packages, updates) |
| `packages/` | Atrium, Lectern, Files, App Store, Setup (built in) and the apps |
| `rootfs/` | skeleton of the root file system, the `ui` toolkit |
| `tools/` | image and release builders, package tool, simulator, host tests |
| `docs/` | hardware, building, display, power, Wi-Fi, updates, known issues; `docs/sdk/` for app developers |
| `third_party/` | upstream libraries and fonts (see below) |

## Credits and licences

GlyphexOS is free software under the **GNU General Public License v3**
([LICENSE](LICENSE)).

It stands on the work of others; each component keeps its own licence
(details and versions in [third_party/README.md](third_party/README.md)):

- [FreeRTOS](https://www.freertos.org) kernel — MIT
- [newlib](https://sourceware.org/newlib/) C library — BSD-style licences
- [Lua](https://www.lua.org) 5.4 — MIT
- [lwIP](https://savannah.nongnu.org/projects/lwip/) TCP/IP stack — BSD 3-clause
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) — Apache 2.0
- [QuickJS](https://bellard.org/quickjs/) JavaScript engine — MIT
- [libolm](https://gitlab.matrix.org/matrix-org/olm) (Matrix encryption) — Apache 2.0
- [libwebp](https://chromium.googlesource.com/webm/libwebp) — BSD 3-clause
- [stb_image, stb_image_write, stb_truetype](https://github.com/nothings/stb) — public domain / MIT
- [Noto](https://notofonts.github.io) and [Liberation](https://github.com/liberationfonts/liberation-fonts) fonts — SIL Open Font License 1.1
- [WordNet 3.1](https://wordnet.princeton.edu) (the bundled English dictionary) — WordNet licence, © Princeton University
- Mozilla's CA certificate bundle — MPL 2.0
- Data the Bible app downloads: [eBible.org](https://ebible.org) public-domain
  translations, cross references from [openbible.info](https://www.openbible.info) (CC BY),
  Strong's dictionaries from [Open Scriptures](https://github.com/openscriptures/strongs) (CC BY-SA)

The register-level knowledge comes from NXP's i.MX6SLL Reference Manual,
the device tree and kernel sources of the stock Kobo firmware, and the
mainline Linux kernel's drivers for these chips, which were read as
documentation.

**Not included, never redistributed**: the Kobo's U-Boot, factory
calibration data, E Ink waveform and Wi-Fi firmware. They are copied from
*your own* card when you build an image and never leave your computer;
system updates contain only files built from this repository.

Kobo and Clara HD are trademarks of Rakuten Kobo Inc. GlyphexOS is an
independent project, not affiliated with or endorsed by Rakuten Kobo, E Ink
or NXP. Installing it is at your own risk.
