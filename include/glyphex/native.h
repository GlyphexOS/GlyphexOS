/*
 * GlyphexOS - native libraries for packages (userspace/runtime/native.c).
 *
 * A package may carry compiled C code next to its Lua files, like a shared
 * library on Linux: lib/<name>.so in the .gxa archive, an ARM ELF shared
 * object built with -fPIC -shared (see docs/sdk/native.md and the Browser's
 * packages/browser/native/). require("<name>") in the package's Lua code
 * loads it and calls its luaopen_<name>(L), exactly like Lua C modules on
 * Linux.
 *
 * The kernel resolves the library's undefined symbols against its export
 * table (g_ksyms: the C library, Lua, FreeRTOS, lwIP sockets, graphics,
 * fonts, files, the system services), applies the relocations, and keeps
 * the code loaded until the next restart (shared by every process that
 * requires it: background tasks of a library may outlive the process).
 */
#ifndef GLYPHEX_NATIVE_H
#define GLYPHEX_NATIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bumped whenever a struct or function a library may use changes shape. A
 * library built for another ABI is refused with a clear message. */
#define GX_NATIVE_ABI 1

/* In a library: make a function visible to the loader (build with
 * -fvisibility=hidden so everything else stays private). */
#define GX_EXPORT __attribute__((visibility("default")))

/* In a library: one line in one source file stamps the ABI it was built for. */
#define GX_NATIVE_LIBRARY GX_EXPORT const int glyphex_native_abi = GX_NATIVE_ABI

struct native_lib;

/* Load (or find already loaded) the library 'name' of package 'owner' from
 * an ELF image in memory. Returns NULL with a message in err. */
struct native_lib *native_load(const char *owner, const char *name, const void *elf, size_t len,
                               char *err, size_t errlen);
/* Address of an exported (default visibility) symbol of the library. */
void *native_sym(struct native_lib *lib, const char *name);
/* /proc/native-style summary: "web.so (org.glyphex.browser) 412 KB at 0x8a400000\n" ... */
int  native_list(char *buf, size_t n);
/* For crash reports: which library holds this address (NULL = none). */
const char *native_owner_of(uintptr_t addr, uintptr_t *offset);

/* The kernel's export table (generated at build time: build/gen/ksyms.c). */
struct ksym { const char *name; const void *addr; };
extern const struct ksym g_ksyms[];
extern const int g_nksyms;
const void *ksym_find(const char *name);

#endif
