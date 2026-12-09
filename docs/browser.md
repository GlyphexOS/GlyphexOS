# The web browser

GlyphexOS 0.5.0 ships **Browser** (`packages/browser`), an ordinary app: a
file in `/home/reader/Apps` like any other. Its web engine is the package's
own native library `lib/web.so` (sources in `packages/browser/native/`,
loaded by the kernel's native library loader on `require("web")`, see
[sdk/native.md](sdk/native.md) and [sdk/web.md](sdk/web.md)); nothing of the
browser is in the kernel. It is made for reading on E Ink: pages are turned
like a book's, the screen is redrawn only when something changes, and the
default settings favour quiet, private, ad-free pages.

## Why not WPE WebKit (or Chromium, Firefox, NetSurf)

WPE WebKit was the first candidate. It cannot run here, and porting it would
mean writing most of a Linux userland first:

| WPE needs | GlyphexOS has |
|---|---|
| separate processes (UI, WebProcess, NetworkProcess) talking over Unix sockets, `fork`/`exec`, `mmap` | one address space, FreeRTOS tasks |
| GLib, libsoup, ICU (≈30 MB of data), HarfBuzz, FreeType, Cairo or Skia, libxml2, SQLite, GStreamer, EGL / OpenGL ES | newlib, lwIP, stb, our own TrueType and gfx code |
| JavaScriptCore (30–60 MB, a JIT or its slow interpreter) | — |

Size is not the problem (packages live on the card's large ext2 partition);
the missing operating-system layer is. Chromium and Gecko need even more.
NetSurf (small, C) was the closest fit, but it needs a curl-style fetcher
and a POSIX layer of its own and still has no usable JavaScript.

So the engine is written for this device: about 7,000 lines of C plus
mbedTLS, built as `lib/web.so` (≈270 KB) inside the Browser package.

## What works

- **HTTP/1.1 and HTTPS** (TLS 1.2: ECDHE with X25519/P-256/P-384, RSA and
  ECDSA certificates, AES-GCM, ChaCha20-Poly1305), checked against the
  Mozilla CA list in `/etc/ssl/certs/ca-certificates.crt`. Keep-alive,
  session resumption, gzip/deflate, redirects, cookies.
- **HTML**: a tolerant HTML5-style parser (implied tags, entities, legacy
  charsets: windows-1252, ISO-8859-1/15, UTF-16). `<noscript>` content is
  shown, as in a browser with scripting off. `<meta http-equiv=refresh>`
  redirects are followed.
- **CSS**: style sheets, `@import`, `@media` (evaluated for a ~430 px wide,
  grayscale touch screen), `@supports`, selectors with combinators,
  attributes, structural pseudo-classes, `:not/:is/:where`, specificity and
  `!important`, custom properties with `var()`, `calc/min/max/clamp`,
  colours mapped to gray, fonts mapped to Noto Sans / Serif / Liberation Mono.
- **Layout**: blocks with margin collapsing, floats, inline text with
  justification, lists, tables (automatic column widths), flexbox (row,
  column, wrap, grow/shrink), grids (with column spans, reduced to readable
  column counts on this screen), absolute positioning, overflow clipping,
  `::before/::after` text. Fixed and sticky bars (cookie banners, app
  headers) are hidden by default.
- **Images**: JPEG, PNG, GIF and BMP, including `srcset`, `<picture>` and the
  usual lazy-loading attributes (`data-src`, ...). They load after the text,
  nearest-to-the-top first.
- **Forms**: text fields, passwords, search boxes, text areas, checkboxes,
  radio buttons, selects, submit buttons; GET and POST. Search fields and
  password fields submit when you press Go.
- **Downloads**: EPUB, KEPUB, MOBI, AZW3, FB2, PDF, CBZ, CBR, TXT and RTF
  files are saved to `Books/Downloads` and appear in the library at once.
  Other files go to `/home/reader/Downloads`.

## Reading features

- **Page turning**: tap the right two thirds or swipe left for the next
  page, tap the left third or swipe right for the previous one. A line of
  text is never cut in half by a page edge. Tap the status bar to jump
  through the page.
- **Reader view** (menu): only the article, in book typography (serif,
  justified, comfortable margins). The extractor scores paragraphs and their
  containers, like Firefox's Readability.
- **Light mode** (menu, or for every site in Settings): no page styles and no
  pictures. Heavy sites load much faster and fit the screen.
- **Text size**: six steps (menu > Text size).
- **Find in page**, **bookmarks**, **history** (hold the back button for this
  tab's history), **tabs** (up to 8).

## Privacy and blocking

Defaults: ad and tracker blocking on, third-party cookies blocked, Do Not
Track and Global Privacy Control sent, HTTPS tried first, the Referer header
reduced to the site's origin, fixed banners hidden.

- **Blocking**: requests to ~200 known ad, tracking and analytics hosts are
  dropped, and a style sheet hides ad slots, cookie/consent banners and
  pop-ups. Add EasyList-style rules (`||host^`, `||host/path`, `@@||host^`,
  `##selector`, `site.com##selector`) to `/etc/glyphex/adblock.txt` or
  `~/.config/org.glyphex.browser/adblock.txt`, then choose Settings > Reload
  blocking lists. Turn blocking off for one site from the page menu (stored in
  `~/.config/org.glyphex.browser/adblock-off.txt`).
- **Private browsing** (Settings): no history is written, cookies stay in
  memory and are gone when the browser closes.
- **Identify as** (Settings): phone (default, Chrome on Android: phone-sized
  layouts), computer (Chrome on Windows) or honest (GlyphexOS). With the
  Chrome identities, the browser sends the same headers in the same order as
  Chrome (`sec-ch-ua`, `Sec-Fetch-*`). Many bot filters compare these with
  the user agent. DuckDuckGo's HTML search, for example, answers this
  browser and refuses `curl`.

Search engines: DuckDuckGo (default; its JavaScript-free HTML version),
DuckDuckGo Lite, Mojeek, Startpage, Brave Search, Wikipedia, Google (basic
HTML) and Bing.

## What does not work, honestly

- **JavaScript is not run.** Single-page apps (maps, web mail, video, many
  shops and social networks) show little or nothing. When a page looks
  script-only, the browser says so and offers reader view or an archived copy
  from the Wayback Machine.
- **Cloudflare's browser check ("Just a moment…") and Turnstile cannot be
  passed.** They are JavaScript programs that also fingerprint graphics and
  timing, and only full browser engines pass them. Even WPE fails some of
  them. The browser detects the check page and offers an archived copy. Sites
  that only check headers (the passive part of most bot filters) do work.
- **WebP and AVIF images** are not decoded yet; many big news sites serve
  only those, so their pictures stay blank. SVG is not drawn.
- **TLS 1.3** needs mbedTLS's PSA core (+200 KB). Every public site still
  offers TLS 1.2.
- No video, audio, web fonts, CSS transforms, animations or `position:
  sticky` behaviour.

## Testing on the PC

The engine builds into gxsim with host sockets and the same mbedTLS, so real
sites can be loaded and screenshotted:

```bash
make sim && tools/sim/mksysroot.py build/sim/sysroot
build/sim/gxsim build/sim/sysroot build/sim/sysroot/home/reader/Apps/browser.gxa script.txt shots/
```

`GXWEB_DUMP=1` prints every display item (position, size, text) after each
layout. `GXWEB_SAVE=file.html` saves the document as received. In gxsim,
pages load synchronously.

## Reading the device log

The engine logs as `web:`:

- `N certificate authorities loaded`, `HTTPS ready in N ms (clock set|NOT set)`:
  with the clock not set, certificate dates are not checked.
- One line per page: `<url>: N bytes, N elements, N style sheets, N scripts
  not run; styles N ms, layout N ms, ready after N ms`.
- `TLS <host>: ...` for every failed handshake, and `style sheet <url>: ...`
  for every sheet that did not load.
