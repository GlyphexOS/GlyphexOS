/* Test fixture: a minimal native library (docs/sdk/native.md). */
#include <glyphex/native.h>
#include "lua.h"
#include "lauxlib.h"
#include <string.h>

GX_NATIVE_LIBRARY;

static int add(lua_State *L) { lua_pushinteger(L, luaL_checkinteger(L, 1) + luaL_checkinteger(L, 2)); return 1; }
static int len(lua_State *L) { lua_pushinteger(L, (lua_Integer)strlen(luaL_checkstring(L, 1))); return 1; }

GX_EXPORT int luaopen_nativetest(lua_State *L)
{
    static const luaL_Reg f[] = { { "add", add }, { "len", len }, { NULL, NULL } };
    luaL_newlib(L, f);
    return 1;
}
