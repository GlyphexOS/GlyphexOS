# Third-party code

| Directory | Project | Version | License | Used for |
|---|---|---|---|---|
| `lua/` | [Lua](https://www.lua.org) (`src/`, without `lua.c`/`luac.c`) | 5.4.7 | MIT (see `lua/lua.h`) | runtime for apps and home managers |
| `stb/stb_image.h` | [stb_image](https://github.com/nothings/stb) | 2.34 | public domain / MIT | PNG/JPEG decoding, deflate (ZIP) |
| `stb/stb_truetype.h` | [stb_truetype](https://github.com/nothings/stb) | 1.28 | public domain / MIT | TrueType/OpenType text for books and PDFs |
| `fonts/Noto*.ttf` | [Noto Serif / Noto Sans](https://notofonts.github.io) | Arch `noto-fonts` 2026 | SIL OFL 1.1 (`fonts/Noto-LICENSE`) | default book fonts, installed to `/usr/share/fonts` |
| `fonts/Liberation*.ttf` | [Liberation](https://github.com/liberationfonts/liberation-fonts) 2.x | Arch `ttf-liberation` | SIL OFL 1.1 (`fonts/Liberation-LICENSE`) | metric-compatible stand-ins for the PDF standard fonts (Times, Helvetica, Courier) and a book font choice |

The files are unmodified copies; GlyphexOS-specific behaviour lives in
`userspace/runtime/` (Lua) and `userspace/lib/` (images, ZIP).
