# Encrypted home folders

A user with a PIN or password can encrypt their home folder (Settings > Users
& lock > Users, or the first-start setup). Their books, notes and app data
are then unreadable without the PIN or password, also with the card in a
computer.

## Format: gocryptfs

GlyphexOS writes the gocryptfs v2 format (feature flags `HKDF GCMIV128
DirIV EMENames LongNames Raw64`), a well-known, independently audited
format without any backdoor:

| | |
|---|---|
| key from the PIN/password | scrypt, N = 65536, r = 8, p = 1, 32-byte salt |
| master key | 256 random bits (CTR-DRBG seeded from CPU timing jitter), stored encrypted with AES-256-GCM in `gocryptfs.conf` |
| contents | AES-256-GCM, 4 KiB blocks, 128-bit random IV per block, authenticated with the block number and a random 128-bit file id |
| names | EME wide-block AES-256 with a random IV per directory (`gocryptfs.diriv`), base64url |
| keys | HKDF-SHA256 from the master key: one for contents, one for names |

On the card: `home/<name>.crypt` (the encrypted files) and `home/<name>`
(empty until unlocked; then the decrypted view, `userspace/system/cryptfs.c`).
Changing the PIN or password re-encrypts only the master key.

## Opening it on a computer

With the card in a computer (or the files copied off it), and the PIN or
password:

- **Linux, macOS**: `gocryptfs /path/to/card/home/<name>.crypt /mnt/<name>`
- **Windows**: cppcryptfs, folder `home\<name>.crypt`
- **anywhere with Python 3** (`pip install cryptography`):
  `tools/glyphex-crypt.py extract /path/to/card/home/<name>.crypt <output folder>`
  (`list` shows what is inside; nothing is changed)

The recovery key (Settings > Users & lock > Users > Recovery key) is the
master key: `gocryptfs -masterkey=<key> ...` or
`glyphex-crypt.py extract ... --masterkey <key>` opens the folder without
the PIN or password. Keep it safe; anyone with it can read the files.

## Encrypting and decrypting in place

`users_encrypt_home` / `users_decrypt_home` move the home file by file: copy,
read the copy back, compare SHA-256, only then delete the original. The
state is in `/var/lib/glyphex/crypt-<name>`; after a power cut the next
unlock continues. A file that cannot be moved is left where it was, so no
file is ever lost. The card needs room for the largest file (and 16 MiB).

## Limits, honestly

- A short PIN is weak against a computer that has a copy of the card: scrypt
  makes each guess slow, but 10 000 four-digit PINs are still few. Use six
  or more digits, or a password.
- While the reader is unlocked (also asleep, until the lock asks again) the
  key is in its memory, as on phones.
- File sizes, the number of files and the folder layout are visible on the
  card (as with gocryptfs on a computer).

## Tests

`make -C tools/tests crypt`: RFC 7914 scrypt vectors, rfjakob/eme vectors,
gocryptfs's own example file system (password "test"), the file system layer
against a model, end to end on the ext2 driver (e2fsck), in-place
encryption, PIN change and decryption, and every volume decrypted again by
`tools/glyphex-crypt.py`.
