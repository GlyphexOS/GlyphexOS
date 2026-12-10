# System updates

GlyphexOS updates itself over Wi-Fi from the releases of
[GlyphexOS/GlyphexOS](https://github.com/GlyphexOS/GlyphexOS/releases). Code:
`userspace/system/update.c` (device), `tools/mkrelease.py` (release),
`tools/tests/update_test.c` (host test with a power cut).

## What is "the system" and what is yours

| Replaced by updates | Never touched |
|---|---|
| `/boot/glyphex.bin` and the kernel at sector 2048 | `/home/<user>/…` (books, apps, notes, data of every app) |
| `/usr/…` (Lua toolkit, icons, fonts, dictionary) | `/etc/glyphex.conf` (settings), `/etc/hostname`, `/etc/fstab` |
| `/usr/share/glyphex/packages/` (built-in: Atrium, Lectern, Files, App Store, Setup) | `/var/…` (logs, state, saved Wi-Fi networks) |
| `/etc/os-release`, `/etc/ssl/…` | `/lib/firmware` (Wi-Fi firmware from the stock card) |

Apps are not part of the system: they come from the App Store
(docs/sdk/app-repositories.md) into `~/Apps` and are updated there. A user
copy of a built-in package that is newer than the built-in one wins
(`packages.c`), so a home manager or reading manager can also be updated
from a store.

`/usr/share/glyphex/system-files.txt` lists the files of the installed
system; files of the old list that the new system no longer has are deleted.

## On the device

1. **Check** (once a day while Wi-Fi is connected, setting
   `system.update_auto`; or *App Store › Updates › Check now*): fetch
   `https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini`
   (`update.url` in glyphex.conf overrides it). A newer `version` posts a
   notification; tapping it opens *App Store › Updates*. The same check looks
   at the App Store's sources and notifies about app updates.
2. **Download** (asked by the user): the `.gxu` into `/var/lib/glyphex/update/`,
   checked against the `sha256` of the `.ini`. Needs three times its size free.
3. **Install** (asked by the user; battery ≥ 20 % or charging): every package
   stops, a progress screen shows, and
   - each file is read from the `.gxu`, checked against `manifest.txt`
     (SHA-256 and size), and written next to its target as `<file>.gxnew`;
     paths under `home/`, `var/` and the user's files in `etc/` are refused;
   - the new kernel is checked and staged;
   - the journal `/var/lib/glyphex/update/journal` gets `commit`;
   - the staged files are renamed into place, removed files deleted;
   - the kernel is written last and read back (3 attempts);
   - the journal is deleted and the reader restarts. The next start shows
     "GlyphexOS was updated to …".

A power cut before the commit leaves the old system (staged files are
removed at the next start); after it, the next start finishes the install
from the journal. Only a cut during the kernel write itself (about a second)
can leave the card unbootable: flash it again from a computer
(`tools/flash-sd.sh`), the user's files on the card are not affected by that.

## Making a release

```bash
# 1. version: include/glyphex/kernel.h (GLYPHEX_VERSION, GLYPHEX_CODENAME), rootfs/etc/os-release
# 2. notes: docs/release-notes/<version>.md (first paragraph = the text devices show)
make release
```

`build/release/` then has `glyphexos-<version>.gxu`, `glyphexos-update.ini`
and `release-notes.md`. Create a GitHub release tagged `v<version>`, paste
the notes, attach both `glyphexos-*` files and publish it as the latest
release. `build/apps-repo/` is the App Store's content: copy it into a clone
of GlyphexOS/apps and push.

The update contains only files built from this repository: never the Wi-Fi
firmware, the waveform or anything else from the stock card.
