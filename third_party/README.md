# Third-party code

| Directory | Project | Version | License | Used for |
|---|---|---|---|---|
| `lua/` | [Lua](https://www.lua.org) (`src/`, without `lua.c`/`luac.c`) | 5.4.7 | MIT (see `lua/lua.h`) | runtime for apps and home managers |
| `stb/stb_image.h` | [stb_image](https://github.com/nothings/stb) | 2.34 | public domain / MIT | PNG/JPEG decoding, deflate (ZIP) |

The files are unmodified copies; GlyphexOS-specific behaviour lives in
`userspace/runtime/` (Lua) and `userspace/lib/` (images, ZIP).
