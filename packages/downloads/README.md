# Downloads for GlyphexOS

A download manager and BitTorrent client, apart from the Browser. The engine
is the package's native library `lib/dl.so` (`native/`); it stays loaded
until restart, so downloads continue after the app is closed and finish with
a notification.

| File | |
|---|---|
| `main.lua` | the list (filters, pause/resume), details (files to download, peers, trackers), settings |
| `native/dl_http.c` | HTTP(S) downloads: resume with `Range`/`If-Range`, redirects, chunked bodies, file names from `Content-Disposition` |
| `native/dl_bt.c` | BitTorrent: .torrent files and magnet links (metadata from peers, BEP 9/10), HTTP and UDP trackers (BEP 3/15/23), the peer wire protocol (rarest first, end game, SHA-1 check of every piece) |
| `native/dl_dht.c` | a read-only DHT client (BEP 5 `get_peers`, BEP 43 `ro`) |
| `native/dl_jobs.c`, `dl_sys.c`, `dl_bencode.c`, `lapi_dl.c` | the job list (`~/.local/share/org.glyphex.downloads`), platform glue, bencoding, `require("dl")` |

**Download only.** Nobody is unchoked, no pieces are announced (no bitfield,
no `have`), metadata requests are rejected, trackers hear `uploaded=0`, and a
complete torrent closes its connections - there is no seeding. Private
torrents (BEP 27) use their trackers only.

Books (EPUB, PDF, MOBI, comics...) go to `~/Books/Downloads` and appear in
the library; everything else to `~/Downloads` (or the folder chosen in
Settings). The Browser hands links and `magnet:` links over; the file
manager opens `.torrent` files with it.

Limits: files over 2 GB (the VFS uses 32-bit offsets); about 12 connections
in all (lwIP has 16 TCP connections for the whole system); no IPv6 peers,
no µTP (TCP only), no encryption (MSE/PE).

Tested in gxsim against aria2 (a seeder) with HTTP and UDP trackers: a
multi-file torrent and a magnet link downloaded byte-identical.
