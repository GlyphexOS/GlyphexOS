<picture><source media="(prefers-color-scheme: dark)" srcset="brand/glyphexos-logo-white.svg"><img src="brand/glyphexos-logo.svg" width="320" alt="GlyphexOS"></picture>

# GlyphexOS

**An operating system for the Kobo Clara HD, written from scratch.**

GlyphexOS replaces everything the Kobo ships with. It is not Linux and not a
skin over the stock software: it is a small kernel on top of
[FreeRTOS](https://www.freertos.org) and [newlib](https://sourceware.org/newlib/),
with its own drivers, file system, display engine and user interface, all for
this one device. If you know Unix you will feel at home: there is one file
tree, `/dev`, `/proc`, text files in `/etc` and logs in `/var/log`. Apps are
written in Lua, with C where it has to be fast.

Guides and screenshots: **[glyphexos.github.io](https://glyphexos.github.io)**

## Before you go on

**This is made with AI.** Most of the code, and a good part of the
documentation and translations, was written with Claude by Anthropic. I decide
what gets built, run it on my own reader and send back what breaks. I made it
largely for myself, because I wanted my Kobo to work this way, and I share it
because somebody else might want that too. If you have a problem with AI, that
is fine: simply don't use it.

**It can go wrong.** It is young software that runs on one person's reader
every day. Keep a full copy of your original SD card. With that copy you can
always go back.

**It only runs on the Kobo Clara HD** (model N249). No other Kobo will work.

## What it does

**Reading.** EPUB, KEPUB, MOBI/AZW3, FB2, PDF, CBZ/CBR, TXT, HTML and RTF.
Fonts, margins, hyphenation, highlights, notes, bookmarks, dictionaries, a
reading timer, and statistics that know how fast *you* read: time left is
worked out from your words per minute, skipped pages do not count, and comics
are counted separately.

**The library.** Covers side by side with what you are reading on top, or a
list, a grid or shelves; series, collections, favourites. Switch off what you
don't need.

**The screen.** The E Ink panel is driven directly with its own waveform.
Every change picks the refresh that suits it, and ghosting is tracked and
cleaned up. Warm and cold light go down to very low levels.

**Updates over Wi-Fi.** For the system and for apps. Books, apps and settings
stay, and a power cut in the middle does not leave you with half a system. If
you are several versions behind, it can go through them one after the other.

**Many languages**, right-to-left ones too, where the whole screen is mirrored.

**The rest.** Several people with a PIN or password and encrypted homes,
alarms, files over USB or FTP, a WireGuard VPN for everything or only for the
apps you choose, notifications, and weeks of standby.

**Apps** come from the built-in App Store: a web browser, Matrix chat,
Hardcover and AniList sync, feeds, a calendar, book catalogues and calibre
servers, manga downloads, the Bible, the Quran, the Sefaria library,
dictionaries, notes, a sketchpad, KDE Connect, chess, go and more. Their code
is in [GlyphexOS/apps](https://github.com/GlyphexOS/apps).

## Installing it

GlyphexOS runs from the microSD card inside the Kobo.

1. Open the case (it is only clipped) and take out the card.
2. **Copy the whole card** to your computer. The image is built with parts of
   it that belong to your reader and that nobody may hand out: the boot
   loader, the factory calibration and the waveform of your panel.
3. Put GlyphexOS on the card. [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop)
   does both, the copy and the installing, with a few clicks on Windows, macOS
   and Linux, and also the way back to the original software. If you would
   rather build the image yourself, read [docs/building.md](docs/building.md).
4. Put the card back and switch on. A short setup asks for the language, the
   light, your name, Wi-Fi and how far to charge the battery.

After that, updates come over the air.

## Building it

You need `arm-none-eabi-gcc` with newlib, Python 3 with Pillow, `e2fsprogs`,
and the copy of your card.

```bash
make              # the kernel
make image        # the card image, build/glyphex-sdcard.img
make sim          # gxsim, runs apps and the whole interface on a PC
make test         # the tests that run on a PC
```

More in [docs/building.md](docs/building.md).

## Writing apps

An app is a zip file with a `manifest.ini`, some Lua and an icon. It runs in
its own process, and `gxsim` runs it on your PC exactly as the reader would.

```lua
local ui = require("ui")
local page = ui.View{ x = 0, y = 0, w = ui.W, h = ui.H, bg = ui.WHITE }
page:add(ui.Label{ x = 40, y = 200, w = ui.W - 80, h = 60, text = "Hello" })
ui.run{ root = page }
```

Start with the [tutorial](docs/sdk/tutorial.md), then the
[Lua API](docs/sdk/lua-api.md), the [toolkit](docs/sdk/ui-toolkit.md) and
[translations](docs/sdk/translations.md). Publish apps in your own
[repository](docs/sdk/app-repositories.md), which anyone can add to their App
Store, or send a pull request to GlyphexOS/apps. Home screens and reading apps
can be replaced the same way.

## Where things are

| | |
|---|---|
| `boot/`, `kernel/` | start-up code, FreeRTOS, memory, files, logs |
| `drivers/` | display, touch, light, power, SD card, USB, Wi-Fi |
| `userspace/` | processes and the Lua API, documents, network, settings, updates |
| `packages/` | what is built in: Atrium (home), Lectern (reading), the App Store, Setup |
| `rootfs/` | the files of the system: toolkit, icons, translations |
| `tools/` | image and release builders, the simulator, tests |
| `docs/` | how it works; `docs/sdk/` is for app writers |

[docs/overview.md](docs/overview.md) is a tour of how the parts fit together, and
[docs/known-issues.md](docs/known-issues.md) is an honest list of what does not work.

## Helping

Bug reports, corrected translations, apps and changes to the system are welcome:
[CONTRIBUTING.md](CONTRIBUTING.md) says how. Attach `/var/log/latest.log` from the card to
a bug report: it says what the hardware did, line by line.

## Licence and thanks

GlyphexOS is free software under the [GNU GPL v3](LICENSE). It contains
FreeRTOS, Lua, lwIP, Mbed TLS, HarfBuzz, SheenBidi, wireguard-lwip, libwebp, stb, the Noto
and Liberation fonts and WordNet; versions and licences are in
[third_party/README.md](third_party/README.md).

What it knows about the hardware comes from NXP's i.MX6SLL manual, the device
tree and kernel of the stock firmware, and the mainline Linux drivers, which
were read as documentation.

The Kobo's boot loader, calibration, waveform and Wi-Fi firmware are not in
this repository and not in any release. They come from your own card and stay
on your computer.

Kobo and Clara are trademarks of Rakuten Kobo Inc. This project has nothing to
do with Rakuten Kobo, E Ink or NXP. You install it at your own risk.
