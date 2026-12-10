# Matrix for GlyphexOS

A small Matrix client made for E Ink. It is an ordinary package: Lua for the
interface and the protocol, and `lib/matrix.so` (built from `native/`) for
HTTPS, JSON and the cryptography. Nothing of it is in the kernel.

| File | |
|---|---|
| `main.lua` | the screens: sign-in, chats, a conversation, room info, verification, settings |
| `client.lua` | login, `/sync`, rooms and timelines, sending, media, profile, sessions, notifications |
| `crypto.lua` | end-to-end encryption: device keys, Olm, Megolm, key sharing, key requests, key backup, secret storage, cross-signing |
| `verify.lua` | emoji verification (SAS) with another of your devices |
| `api.lua`, `store.lua` | the client-server API over the native worker; what is kept on the card |
| `native/mx_http.c` | HTTPS in two background tasks (long-poll `/sync` never blocks sending) |
| `native/mx_json.c` | JSON ⇄ Lua, canonical JSON for signatures |
| `native/mx_crypto.c` | libolm (`third_party/olm`, 3.2.16, Apache-2.0) and mbedTLS bindings |

## What it does

- Sign in with a password on any homeserver (`.well-known` discovery), or with
  a login token for single-sign-on servers.
- Rooms and direct messages, invitations (join / decline), unread counts,
  avatars, member lists, new chats, joining by address, leaving.
- Conversations page by page (swipe right for older), pictures inline,
  files saved to `~/Downloads`, replies, edits, reactions, deleting your
  messages; sending text, `/me`, pictures and files (picked with the file
  manager), encrypted attachments in encrypted rooms.
- End-to-end encryption on by default. **Verify this device** with another
  of your devices (compare emoji; the emoji are shown by name since E Ink has
  no colour emoji font) or with your **recovery key / security passphrase**,
  which signs this device with your cross-signing key and restores room keys
  from the server-side key backup. After an emoji verification the other
  device is asked for the secrets, so the backup works there too. Missing
  keys are requested from your other devices; your own verified devices get
  keys they ask for.
- Notifications for new messages (the server's push rules decide which), per
  chat mute, optional message text; with **Keep running in the background**
  (on by default) the app stays connected after you leave it.
- Settings: display name, profile picture, read receipts, sessions (rename,
  sign out others), security, sign out.

## Not (yet) done

- Uploading this device's new room keys to the key backup (other devices get
  them through key sharing instead).
- Verifying other people (only your own devices), QR-code verification.
- Voice, video, threads (shown as normal messages), polls, spaces.

## Where the data is

`/home/reader/.local/share/org.glyphex.matrix/`: `session.json` (server, user,
device, access token, settings), `crypto.json` (pickled Olm/Megolm state,
encrypted with `pickle.key`, device lists, secrets), `rooms.json` (a cache of
the chat list). Thumbnails are cached in `/home/reader/.cache/org.glyphex.matrix`.
Signing out deletes all of it.
