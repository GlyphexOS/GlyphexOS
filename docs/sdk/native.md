# Native libraries in packages

Packages are files on the card, and so is their compiled code. Next to its
Lua files a package may carry native libraries, `lib/<name>.so` in its
`.gxa`, and load them like Lua C modules on Linux:

```lua
local web = require("web")       -- lib/web.so -> luaopen_web(L)
```

The Browser does exactly this: its whole web engine (HTML, CSS, layout, TLS)
is `src/browser/lib/web.so` in the GlyphexOS/apps repository, built from
`src/browser/native/` there.
Nothing of it is in the kernel.

## How loading works

`require("name")` looks for `name.lua` in the package, then in the system Lua
folder, then for `lib/name.so` in the package (`userspace/runtime/native.c`):

1. The ELF file is checked (ARM, 32-bit, shared object) and its segments are
   copied into RAM.
2. Its undefined symbols are resolved against the **kernel's export table**:
   every global function and variable of the kernel (system services,
   graphics, fonts, files, Lua, FreeRTOS, lwIP sockets) plus the C library
   functions in `tools/kernel-exports.txt`. The table is generated at build
   time (`build/gen/ksyms.c`, `tools/mkksyms.py`).
3. Relocations are applied (`R_ARM_RELATIVE`, `ABS32`, `GLOB_DAT`,
   `JUMP_SLOT`), the caches are cleaned, constructors run.
4. `luaopen_<name>(L)` is called; its return value is what `require` returns.

A library is loaded once and stays loaded until restart, shared by every
process that requires it. Its own tasks may run in the background. The log
shows `native: loaded web.so of org.glyphex.browser: 282 KB at 0x...`. A crash
inside a library is reported as `pc is in native library web.so at offset
0x...` (look the offset up in the unstripped `build/native/web.so.full`).

## Building one

```make
CFLAGS  = -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -mno-unaligned-access \
          -O2 -fPIC -fvisibility=hidden -Iinclude -Ithird_party/lua ...
LDFLAGS = -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -shared -nostdlib \
          -Wl,--gc-sections -Wl,--hash-style=sysv -Wl,-z,max-page-size=4096
```

```c
#include <glyphex/native.h>
#include "lua.h"
#include "lauxlib.h"

GX_NATIVE_LIBRARY;                 /* ABI stamp: the loader refuses other ABIs */

static int hello(lua_State *L) { lua_pushstring(L, "hi"); return 1; }

GX_EXPORT int luaopen_mylib(lua_State *L)
{
    static const luaL_Reg f[] = { { "hello", hello }, { NULL, NULL } };
    luaL_newlib(L, f);
    return 1;
}
```

- `-nostdlib`: do not link newlib or libgcc into the library. Their
  functions come from the kernel (one copy, one heap, one `errno`).
- `-fvisibility=hidden` with `GX_EXPORT` on the entry point keeps everything
  else private.
- Use the kernel headers (`include/glyphex/*.h`). Structures shared with the
  kernel must match: `GX_NATIVE_ABI` (in `native.h`) is raised whenever one
  changes shape, and old libraries are then refused with a clear message.
- The official apps are built in their own repository (GlyphexOS/apps:
  its `Makefile` has the Browser, Matrix, Downloads and Bible rules) against
  a GlyphexOS checkout; `gxpack` leaves `native/` source folders out of the
  `.gxa`.
- **The export list is a contract.** Apps are built separately from the
  kernel, so a library may only use what the kernel exports:
  `tools/check-native-syms.py --ksyms build/gen/ksyms.c lib/x.so` checks it
  (the apps repository runs it on every build). C library functions an app
  needs are added to `tools/kernel-exports.txt` - never removed, or apps
  already on readers stop loading.

## In the simulator

gxsim links the bundled libraries' sources directly and registers them in
`package.preload`, so `require("web")` works the same way there.
