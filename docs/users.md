# Users and the lock screen

`userspace/system/users.c`, `userspace/ui/lockscreen.c`, Settings > Users & lock
(Atrium `usersui.lua`), `gx.users` (docs/sdk/lua-api.md).

## Users

Each person has a home folder `/home/<name>`: books, apps from the App Store,
notes and highlights, app data, reading statistics. Settings, Wi-Fi networks
and GlyphexOS itself are shared. The registry is `/etc/glyphex/users.conf`
(display name, lock, verifier, encrypted, admin). The first user (the one
from the setup, or the existing user of a card from before 0.9) is the
admin: it may remove other users without their PIN.

Switching users stops every app, closes the other users' encrypted homes,
makes the new home current (`system.user`, the `/home/reader` alias), and
restarts the home manager on the new library.

## Locks

None, a PIN (4-12 digits) or a password (4-128 characters). Unencrypted
homes keep `scrypt(secret, salt, N=2^14, r=8, p=1)`; encrypted homes are
checked by opening their volume (docs/encryption.md). After 5 wrong tries in
a row the lock waits 30 s, doubling up to 15 min; the count survives
restarts (`/var/lib/glyphex/lock-fails`).

The lock screen is drawn by the system (no app can draw over it or get
input). It is shown:

- when the reader starts (a locked user, an encrypted home, or several
  users and `users.ask_at_start`);
- when it wakes (`lock.on_wake`, only after `lock.after_min` minutes asleep;
  `runtime_set_wake_guard`);
- on "Lock now" (`gx.users.lock()`).

PIN: round buttons 1-9, delete, 0, OK. Password: a keyboard with letters,
capitals, digits and symbols, Show/Hide. "Switch user" lists every user.
Without a touch for 1 minute after waking the reader goes back to sleep; at
start it powers off after 5 minutes.

- from the top bar's "you" button (0.11, `gx.users.choose()`): "Who is reading?"
  with Cancel.

## Pictures and the user's own screens (0.11)

A person's picture is `/etc/glyphex/avatars/<name>.png` (256 x 256 gray); the
pictures of the sleep, power-off, restart and lock screens are
`/etc/glyphex/screens/<sleep|off|restart|lock>.png` with their texts in the
settings `screens.<name>.text`. They are outside the home folders on purpose:
the lock screen needs them before an encrypted home is open, so **they are not
encrypted**, even when the home folder is. Code: `userspace/system/avatar.c`,
`userspace/ui/screens.c`.

## What to look for in the logs

`users: user <name> (...)` at start, `lock screen (start|wake, user ...)`,
`<name> unlocked`, `wrong pin for <name> (n in a row)`, `switching to user`,
`encrypted home of <name> opened/closed`.
