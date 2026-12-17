# Contributing

GlyphexOS is one person's reader that others may use too. Help is welcome; please keep
in mind that everything that goes in has to be tested on real hardware by somebody.

## What goes where

| | |
|---|---|
| the kernel, drivers, home screen, reading app, App Store, setup | here |
| an app, new or existing | [GlyphexOS/apps](https://github.com/GlyphexOS/apps/blob/main/CONTRIBUTING.md), or a [repository of your own](https://github.com/GlyphexOS/apps/blob/main/docs/your-own-repository.md) |
| the program for the computer | [GlyphexOS/desktop](https://github.com/GlyphexOS/desktop) |
| the website | [GlyphexOS/glyphexos.github.io](https://github.com/GlyphexOS/glyphexos.github.io); its guides are the files in `docs/` here |

## Bugs

[Open an issue](https://github.com/GlyphexOS/GlyphexOS/issues/new/choose) and attach
`/var/log/latest.log`, or the `boot-NNNN.log` of the start in which it happened (over FTP, or
*Logs* in GlyphexOS Desktop). Say what time it was: the log has a time on every line. Look
through it first, it can contain the names of your Wi-Fi network and your books.

Security problems go [here](https://github.com/GlyphexOS/.github/blob/main/SECURITY.md).

## Translations

Edit `rootfs/usr/share/glyphex/locale/<language>.po`, in the browser if you like, and send a
pull request. [docs/sdk/translations.md](docs/sdk/translations.md) explains the few rules. You can
try a file on your own reader first, without building anything.

## Code

1. Read [docs/overview.md](docs/overview.md), and [docs/building.md](docs/building.md) to build it.
   For the interface you need no Kobo: `make sim` runs it on your PC.
2. For something bigger open an issue first.
3. One thing per pull request, against `main`.
4. `make test` has to pass.
5. Say in the pull request what you ran it on. A driver change that has never been on a Clara HD
   is fine to send, but say so.

How the code is written:

- C for the system, Lua for the interface. Like the code around it, no reformatting.
- Nothing waits for hardware without a timeout, and every timeout and failure is logged with
  what is needed to understand it from afar.
- Registers and values come from the reference manual or the stock device tree; the comment
  says where from.
- A driver that keeps the reader awake or a rail on longer than needed is a bug.
- App code never goes into the kernel.
- Texts people see are in `tr("…")` (Lua) or `T("…")` (C). Plain English is enough, we add the
  other languages before the release.

Never send anything from your Kobo card: boot loader, waveform, calibration and Wi-Fi
firmware belong to their makers.

## AI

Most of GlyphexOS was written with AI, so using it is fine here. The
[rules](https://github.com/GlyphexOS/apps/blob/main/AI.md) are short: say so, understand what you
send, run it, invent nothing.

## Licence

By sending a change you agree that it is published under the [GNU GPL v3](LICENSE), and you
confirm that you may give it away.
