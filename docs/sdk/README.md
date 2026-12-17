# GlyphexOS SDK

GlyphexOS is built to be opened up. The whole user interface — including
the home screen — is made of **packages** that anyone can write, swap and
share. This folder documents everything needed to do that.

| Document | What it covers |
|---|---|
| [architecture.md](architecture.md) | How the system fits together: boot, boot menu, home managers, apps, processes, events, crash handling |
| [filesystem.md](filesystem.md) | Where things live: `/home/reader/Books`, `Apps`, `Homes`, data and settings folders |
| [packages.md](packages.md) | The `.gxa` package format, `manifest.ini`, building and installing |
| [tutorial.md](tutorial.md) | Your first app, step by step |
| [lua-api.md](lua-api.md) | Complete reference of the `gx` API |
| [ui-toolkit.md](ui-toolkit.md) | The `ui` widget library (views, buttons, lists, popovers, the run loop) |
| [home-managers.md](home-managers.md) | Writing your own home screen; what the system expects from it |
| [reading-managers.md](reading-managers.md) | Reading managers: how books are opened, the document engines, series, progress, writing your own |
| [lectern.md](lectern.md) | The bundled reading manager, Lectern: features, typesetting, files |
| [translations.md](translations.md) | Languages: marking texts, correcting translations, right-to-left screens |
| [settings.md](settings.md) | The settings registry: every setting, its type, and how to add new ones |
| [atrium.md](atrium.md) | How the bundled home manager, Atrium, is built (a worked example) |
| [grayscale.md](grayscale.md) | `gx.gray`: turn colour pictures, and the pictures in books, gray |
| [simulator.md](simulator.md) | `gxsim`: run and screenshot packages on a PC |

## Quick start

```bash
make sim                                   # build the simulator (once)
tools/gxpack.py sdk/examples/hello build/packages/hello.gxa
tools/sim/mksysroot.py build/sim/sysroot   # a copy of the device's file system
printf 'wait 300\ntap 536 615\nshot hello\n' > /tmp/hello.txt
build/sim/gxsim build/sim/sysroot build/packages/hello.gxa /tmp/hello.txt /tmp/shots
```

Then copy `hello.gxa` into `/home/reader/Apps` on the SD card. It appears
under **Apps** in Atrium.

## Concepts in one minute

- **Home manager**: the package that *is* the user interface after boot (like
  an Android launcher). Installed in `~/Homes`. The user picks one in the boot
  menu. The bundled one is **Atrium**.
- **App**: any other package, installed in `~/Apps`, started by a home
  manager (or another app) with `gx.packages.launch(id)`.
- **Reading manager**: the package that shows books, comics and documents,
  installed in `~/Readers`. The system picks one per book, per format, or the
  default (Settings → Reading managers). The bundled one is **Lectern**.
- **Package**: a ZIP file with the extension `.gxa` containing
  `manifest.ini`, an icon and Lua code.
- **Runtime**: each running package is a *process*. It has its own Lua 5.4
  state, task, memory limit, event queue and timers. Processes are stacked:
  only the top one draws and receives input.
- **Everything is public**: Atrium uses only the API in this folder. Any
  home manager can do everything Atrium does: library, apps, all settings,
  battery, front light.

API level: **8** (`gx.api`). The runtime refuses packages that need a
newer level than the system provides.
