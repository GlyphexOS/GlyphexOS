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
| `/usr/share/glyphex/packages/` (built-in: Atrium, Lectern, App Store, Setup) | `/var/…` (logs, state, saved Wi-Fi networks) |
| `/etc/os-release`, `/etc/ssl/…` | `/lib/firmware` (Wi-Fi firmware from the stock card) |

Apps are not part of the system: they come from the App Store
(docs/sdk/app-repositories.md) into `~/Apps` and are updated there. A user
copy of a built-in package that is newer than the built-in one wins
(`packages.c`), so a home manager or reading manager can also be updated
from a store.

`/usr/share/glyphex/system-files.txt` lists the files of the installed
system; files of the old list that the new system no longer has are deleted.

## On the device

System updates are the system's job, not an app's (0.8.1): the
**Software update** screen is drawn by GlyphexOS itself
(`userspace/ui/updatescreen.c`, like the boot menu), so it works with any home
manager and even when packages are broken. It opens from *Settings › Updates
› Software update* (setting action `update.open`), from the update
notifications (action `system:update`, `ui.software_update()`), and from the
boot menu's *Update* button. The App Store only manages apps.

1. **Check** (automatic, see below; or *Settings › Updates › Check now*, or
   the Software update screen): fetch
   `https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini`
   (`update.url` in glyphex.conf overrides it). A newer `version` posts a
   notification; tapping it opens the Software update screen. The same check looks
   at the App Store's sources (app updates: a notification, or installed
   right away) and fetches the notices (below).
2. **Download** (by the user, or in the background: setting
   `update.download`): the `.gxu` into `/var/lib/glyphex/update/`, checked
   against the `sha256` of the `.ini`. Needs three times its size free.
   The address is the `.ini`'s `url =` (tools/mkrelease.py always writes the
   versioned release address), else the file next to the address that was
   asked for - **never** derived from where the `.ini` request was
   redirected (GitHub's signed per-file addresses: 0.7.0 failed exactly so,
   `update_resolve_url`, tested in tools/tests/update_test.c). Information
   older than 10 minutes is fetched again first; a failed download is tried
   three times, fetching the information again in between.
   **The state is never left on "downloading" or "checking"** without a task
   behind it (0.8.1-0.9.1 did exactly that: `update_download()` set
   "downloading" and the task, with fresh information, took that for "nothing
   to do" and ended silently). Every end of the download task leaves "ready"
   or "failed" with a reason; `update_tick()` has a watchdog for a state with
   no task and cancels and retries an attempt that gets no data for 120 s.
   `make test` runs check -> automatic download -> install against a fake
   server with a device's timing (tools/tests/update_test.c, mode
   `download`); keep it passing.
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

## Automatic checks (0.8)

*Settings › Updates* (category `updates`, `userspace/system/update.c`):

| Setting | Default | |
|---|---|---|
| `system.update_auto` | on | check at all |
| `update.interval` | 1 | hours between checks while the reader is in use (1, 3, 6, 24, 168) |
| `update.on_wake` | on | also after waking up, if the last check is 30 minutes old |
| `update.wifi` | `auto` | Wi-Fi off: switch it on for the check and off again (`connected`: skip) |
| `update.min_battery` | 15 | no automatic checks below this level unless charging |
| `update.apps` | on | check the App Store's sources too |
| `update.apps_install` | `ask` | `auto`: install app updates at once (not apps that are open) |
| `update.download` | `connected` | fetch a new GlyphexOS in the background when Wi-Fi is on anyway; `always`; `ask` |
| `update.whats_new` | on | the "What's new" screen after an update |
| `update.notices` | `all` | which notices to show: `all`, `important`, `urgent` |

The job runs from the session loop (`update_tick`) and never blocks it:
Wi-Fi on (`wifi_background_on`: the user's switch stays off, FTP does not
start, the UI shows no Wi-Fi messages) → online within 75 s → check (own
task) → maybe download → Wi-Fi off again. Going to sleep stops it. A sleeping
reader never checks (deep sleep wakes only for the power button and the
cover). The first check after power-on comes about 90 s after the start.

After sleep the check waits until Wi-Fi is connected again, and it also runs
while the lock screen is up. New notifications are counted there.

## Several versions behind

`update.path` decides what happens on a reader that missed releases:

- `newest` (the default) goes straight to the latest version.
- `each` installs every version in between, one after the other. Between the steps the
  reader restarts and goes on by itself; the update screen shows the steps and can stop
  after the current one.

The list of versions is `releases.ini` in the root of this repository, written by
`tools/mkrelease.py` (version, address, size, checksum, and `needs =` when a version
cannot be skipped: a step that is needed is taken even with `newest`). It has to be
committed and pushed with every release. The plan survives restarts in
`/var/lib/glyphex/update/continue`.

## New apps

With `update.new_apps` on (the default) the check also looks whether the App Store got
an app that was not there before, and says so once. The known ids are in
`/var/lib/glyphex/update/known-apps`; a reader that just got a new source is not told about
everything in it.

## What's new

The system ships its release notes in
`/usr/share/glyphex/release-notes/<version>.md`. After an update the first
start writes `/var/lib/glyphex/update/whats-new` (`from`, `to`); the home
manager shows the notes of the version that was installed (`ui.check_whats_new`,
`rootfs/usr/lib/glyphex/lua/ui_whatsnew.lua`) and marks them seen. The
notification "GlyphexOS was updated to …" opens the same screen.

## Notices

`notices.ini` in the root of this repository (read from
`https://raw.githubusercontent.com/GlyphexOS/GlyphexOS/main/notices.ini`,
`update.notices_url` overrides it) carries news and warnings without a
release, for example "skip 0.9.1" or "back up before 0.9.0":

```ini
[2027-01-05-skip-091]          ; a unique id: each notice is shown once
level = urgent                 ; info | important | urgent
title = Do not install GlyphexOS 0.9.1
body = It can lose highlights on some cards. 0.9.2 follows this week.\nYour reader is fine as it is.
versions = 0.9.0, <0.9.1       ; which systems it is for: *, 0.9.0, 0.8.0-0.8.9, <0.9.1, >=0.9.0
expires = 2027-02-01           ; optional
action = app:org.glyphex.store updates   ; optional: what "Details" opens
```

Every notice becomes a notification; important and urgent ones also wait
on the home screen as a card until the user taps OK (`gx.update.notices`,
`gx.update.ack`). Notices already seen are listed in
`/var/lib/glyphex/update/notices-seen`.

A release can say how much it matters: an HTML comment in its release
notes (tools/mkrelease.py copies it into `glyphexos-update.ini`):

```
<!--
importance: recommended        ; normal | recommended | critical
backup: yes                    ; ask people to back up before installing
notice: One paragraph shown with the update notification and on the Updates page.
-->
```

Critical releases, and those with a notice or a backup request, also show a
card on the home screen.

## Making a release

```bash
# 1. version: include/glyphex/kernel.h (GLYPHEX_VERSION), rootfs/etc/os-release
# 2. notes: docs/release-notes/<version>.md (first paragraph = the text devices show;
#    optional <!-- importance / backup / notice --> comment, see above). Only the system and the
#    built-in packages: apps have their own notes in the App Store (CHANGELOG.md next to their manifest)
make release
# 3. commit releases.ini with it
```

`build/release/` then has `glyphexos-<version>.gxu`, `glyphexos-update.ini`
and `release-notes.md`. Create a GitHub release tagged `v<version>`, paste
the notes, attach both `glyphexos-*` files and publish it as the latest
release. The App Store's content is the GlyphexOS/apps repository
(`make repo` there; `tools/publish.sh` runs it and commits).

The update contains only files built from this repository: never the Wi-Fi
firmware, the waveform or anything else from the stock card.
