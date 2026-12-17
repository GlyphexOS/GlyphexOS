# Third-party code

| Directory | Project | Version | License | Used for |
|---|---|---|---|---|
| `lua/` | [Lua](https://www.lua.org) (`src/`, without `lua.c`/`luac.c`) | 5.4.7 | MIT (see `lua/lua.h`) | runtime for apps and home managers |
| `stb/stb_image.h` | [stb_image](https://github.com/nothings/stb) | 2.34 | public domain / MIT | PNG/JPEG decoding, deflate (ZIP) |
| `stb/stb_image_write.h` | [stb_image_write](https://github.com/nothings/stb) | 1.19 | public domain / MIT | PNG encoding (sketches, `gx.screen.save`) |
| `lwip/` | [lwIP](https://savannah.nongnu.org/projects/lwip/) (`src/core` IPv4, `src/api`, `netif/ethernet.c`, headers) | 2.2.1 | BSD 3-clause (`lwip/COPYING`) | TCP/IP for Wi-Fi (DHCP, DNS, sockets for the FTP server) |
| `mbedtls/` | [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (`library/`, `include/`) | 3.6.2 LTS | Apache-2.0 (`mbedtls/LICENSE`) | HTTPS: the system's client (`userspace/net/https.c`: updates, App Store, `gx.net`; configuration `include/glyphex/mbedtls_config.h`) and, statically, the native libraries of some apps |
| `stb/stb_truetype.h` | [stb_truetype](https://github.com/nothings/stb) | 1.28 | public domain / MIT | TrueType/OpenType text for books and PDFs |
| `fonts/Noto*.ttf` | [Noto Serif / Noto Sans](https://notofonts.github.io) | Arch `noto-fonts` 2026 | SIL OFL 1.1 (`fonts/Noto-LICENSE`) | default book fonts, installed to `/usr/share/fonts` |
| `fonts/NotoSans{ArabicUI,Hebrew,DevanagariUI,Thai,Symbols2}*.ttf`, `NotoSansCJK-Subset.otf`, `NotoEmoji` | [Noto](https://notofonts.github.io); the CJK font cut down to common characters by `tools/mkcjk.py` | 2024–2026 | SIL OFL 1.1 | characters the chosen font does not have |
| `harfbuzz/` | [HarfBuzz](https://harfbuzz.github.io) (built with `HB_TINY`) | 15.2.0 | MIT (`harfbuzz/COPYING`) | shaping text: joined Arabic, Hindi, marks, kerning |
| `sheenbidi/` | [SheenBidi](https://github.com/Tehreer/SheenBidi) | 3.1.0 | Apache-2.0 (`sheenbidi/LICENSE`) | the order of right-to-left and mixed text |
| `wireguard-lwip/` | [wireguard-lwip](https://github.com/smartalock/wireguard-lwip) | 2024 | BSD 3-clause (`wireguard-lwip/LICENSE`) | the VPN; changed: `wireguardif_shutdown`, the random source and clock of GlyphexOS |
| `libwebp/` | [libwebp](https://chromium.googlesource.com/webm/libwebp) (decoder) | see `libwebp/` | BSD 3-clause (`libwebp/COPYING`) | WebP pictures (books, web pages, Gallery) |
| `fonts/Liberation*.ttf` | [Liberation](https://github.com/liberationfonts/liberation-fonts) 2.x | Arch `ttf-liberation` | SIL OFL 1.1 (`fonts/Liberation-LICENSE`) | metric-compatible stand-ins for the PDF standard fonts (Times, Helvetica, Courier) and a book font choice |

Except where the table says so, the files are unmodified copies; GlyphexOS-specific behaviour lives in
`userspace/runtime/` (Lua) and `userspace/lib/` (images, ZIP).

`rootfs/etc/ssl/certs/ca-certificates.crt` is the Mozilla CA bundle (MPL 2.0)
as shipped by Arch Linux's `ca-certificates`; refresh it from a current
distribution now and then.

Not stored here but fetched or extracted when the SD image is built:
WordNet 3.1 (Princeton, `tools/mkdict.py`, free with notice) and the
RTL8189FS firmware and init tables from the stock Kobo driver
(`tools/extract-wifi.py`, proprietary, like the E Ink waveform).
