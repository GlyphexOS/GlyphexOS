# People, locks and encryption

## More than one person

*Settings › Users & lock › Users* adds somebody. Everybody gets a library, apps, notes and statistics of their
own. Wi-Fi networks, settings and the system are shared. Tap the round picture in the top bar to change.

Your books are in the folder `home/<name>` on the card.

## PIN or password

Set it in the setup or under *Users*. A PIN has 4 to 12 digits. The reader asks for it when it starts and when it
wakes up; after a short nap it does not, and you can choose how long that may be. Five wrong tries in a row
make it wait, longer each time.

A lock alone keeps curious people out. Somebody who takes the card out can still read the files.

## Encryption

With encryption your books, notes and app data are unreadable without the PIN or password, also with the card in
a computer. Switch it on in the setup or later; files that are already there are moved one after the other.

- **Write down the recovery key** (*Users › Recovery key*) and keep it away from the reader. If you forget the PIN and
  have no recovery key, the files are gone. Nobody can open them, we cannot either.
- Four digits are quickly tried by a computer that has a copy of your card. Use six or more, or a password.
- Wallpapers and the pictures of the lock screen are not encrypted, because they are shown before you unlock.

It is the open format of [gocryptfs](https://nuetzlich.net/gocryptfs/), so you can open your files without
GlyphexOS: with gocryptfs on Linux and macOS, cppcryptfs on Windows, or GlyphexOS Desktop. The details are in
[Encrypted home folders](../encryption.md).

## I forgot my PIN

- **Not encrypted:** put the card into a computer, open it with
  [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop) and take the lock away under *Repair and logs*.
- **Encrypted:** use the recovery key.
