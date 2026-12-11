# The clipboard

GlyphexOS has one clipboard for the whole system, with a history
(`userspace/system/clipboard.c`, `include/glyphex/clipboard.h`).

- **Copying.** Apps put text on it with `gx.clipboard.set` (Lectern: select
  a passage, then the copy button; the Browser: hold a link, "Copy link";
  any text field: hold it, "Copy all"). The KDE Connect app puts there what
  is copied on a paired computer, and texts or links sent with "Share".
- **Pasting.** Every editor of the on-screen keyboard has a Paste button
  next to Done: a tap inserts the newest entry, holding it (or holding the
  text) offers older ones.
- **History.** Newest first, at most `clipboard.history_size` entries (5 to
  200, default 50) plus pinned ones, at most 256 KB per entry and 4 MB in
  all. `clipboard.history = off` keeps only the last copy, in memory only.
  Both are in Settings > Files & apps > Clipboard, and in the Clipboard app
  (App Store), which also shows, copies again, pins, edits and deletes.
- **Where it is kept.** `~/.local/share/glyphex/clipboard` of the person
  using the reader, written after every change (new file, then renamed). An
  encrypted home keeps it encrypted; switching user switches the history.
  Format: a `GXCLIP 1` line, then per entry `id \t unix-ms \t pinned \t
  bytes \t source` and exactly that many bytes of text and a newline.
- **Unix side.** `/dev/clipboard`: reading gives the current text, writing
  replaces it when the file is closed. `/proc/clipboard` lists the history
  (id, size, pinned, source, the start of the text).
- **Events.** Every change sends a `clipboard` event to every app (id,
  `copied` or `changed`). Native libraries call `clipboard_set`,
  `clipboard_get`, `clipboard_seq` (exported by the kernel).
- **Log.** `clipboard: copied N bytes from <source>`, `history of <user>:
  N entries`. The text itself is never logged.

## KDE Connect

The KDE Connect app (GlyphexOS/apps, `src/kdeconnect`) makes the reader a
KDE Connect device (protocol 8, compatible with 7): computers with KDE
Connect or GSConnect in the same Wi-Fi list it. Only the clipboard (both
ways), files (both ways; books go to `~/Books/Received`, other files to
`~/Downloads`) and ping are supported. It starts with the reader
(`background = auto`), keeps its key, certificate and paired devices in
`~/.local/share/org.glyphex.kdeconnect/`, and logs as `kdeconnect:`
(found devices, connections with TLS version and cipher, pairing,
transfers). Tested against KDE Connect 26.08 on Linux.
