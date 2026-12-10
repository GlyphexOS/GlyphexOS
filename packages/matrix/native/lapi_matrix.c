/*
 * Matrix client: require("matrix") - the native library of the Matrix app
 * (lib/matrix.so, docs in packages/matrix/README.md).
 *
 *   matrix.request{ method=, url=, headers={k=v}, body=, tag=, timeout=ms, long_poll=bool } -> id
 *       an "async" event (ev.id, ev.key = tag) says it finished
 *   matrix.result(id) -> { status=, body=, headers=, error= } (nil while it runs)
 *   matrix.cancel(id)
 *   matrix.json(text) -> value | nil, err       matrix.tojson(value [, canonical]) -> text
 *   matrix.null                                  JSON null
 *   crypto: see mx_crypto.c
 */
#include "mx.h"
#include <glyphex/native.h>
#include <glyphex/runtime.h>
#include "lauxlib.h"

#include <stdlib.h>
#include <string.h>

static int l_request(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "method"); const char *method = luaL_optstring(L, -1, "GET"); lua_pop(L, 1);
    lua_getfield(L, 1, "url"); const char *url = luaL_checkstring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "tag"); const char *tag = luaL_optstring(L, -1, ""); lua_pop(L, 1);
    lua_getfield(L, 1, "timeout"); lua_Integer timeout = luaL_optinteger(L, -1, 60000); lua_pop(L, 1);
    lua_getfield(L, 1, "long_poll"); bool lp = lua_toboolean(L, -1); lua_pop(L, 1);
    size_t blen = 0;
    lua_getfield(L, 1, "body");
    const char *body = lua_isstring(L, -1) ? lua_tolstring(L, -1, &blen) : NULL;
    /* headers: { name = value } */
    luaL_Buffer hb;
    lua_getfield(L, 1, "headers");
    int hidx = lua_gettop(L);
    char *headers = NULL;
    if (lua_istable(L, hidx)) {
        size_t cap = 1024, n = 0;
        headers = malloc(cap);
        lua_pushnil(L);
        while (headers && lua_next(L, hidx)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) {
                size_t kl, vl;
                const char *k = lua_tolstring(L, -2, &kl), *v = lua_tolstring(L, -1, &vl);
                if (n + kl + vl + 5 > cap) { cap = (n + kl + vl + 5) * 2; char *nh = realloc(headers, cap); if (!nh) break; headers = nh; }
                memcpy(headers + n, k, kl); n += kl;
                memcpy(headers + n, ": ", 2); n += 2;
                memcpy(headers + n, v, vl); n += vl;
                memcpy(headers + n, "\r\n", 2); n += 2;
            }
            lua_pop(L, 1);
        }
        if (headers) headers[n] = 0;
    }
    (void)hb;
    runtime_keepalive();
    int id = mx_http_submit(method, url, headers, body, blen, tag, (uint32_t)timeout, lp);
    free(headers);
    lua_settop(L, 1);
    if (id < 0) { lua_pushnil(L); lua_pushstring(L, "out of memory"); return 2; }
    lua_pushinteger(L, id);
    return 1;
}

static int l_result(lua_State *L)
{
    int status;
    char *body = NULL, *headers = NULL;
    size_t blen = 0;
    char err[160];
    if (!mx_http_take((int)luaL_checkinteger(L, 1), &status, &body, &blen, &headers, err, sizeof(err))) return 0;
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, status); lua_setfield(L, -2, "status");
    lua_pushlstring(L, body ? body : "", blen); lua_setfield(L, -2, "body");
    lua_pushstring(L, headers ? headers : ""); lua_setfield(L, -2, "headers");
    if (err[0]) { lua_pushstring(L, err); lua_setfield(L, -2, "error"); }
    free(body);
    free(headers);
    return 1;
}

static int l_cancel(lua_State *L) { mx_http_cancel((int)luaL_checkinteger(L, 1)); return 0; }

static int l_json(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    return mx_json_decode(L, s, n);
}

static int l_tojson(lua_State *L)
{
    luaL_checkany(L, 1);
    return mx_json_encode(L, 1, lua_toboolean(L, 2));
}

static int l_array(lua_State *L)
{
    /* mark a table as a JSON array (so {} encodes as []) */
    if (!lua_istable(L, 1)) lua_newtable(L), lua_replace(L, 1);
    luaL_getmetatable(L, "matrix.json.array");
    if (lua_isnil(L, -1)) { lua_pop(L, 1); luaL_newmetatable(L, "matrix.json.array"); }
    lua_setmetatable(L, 1);
    lua_settop(L, 1);
    return 1;
}

#ifndef GLYPHEX_SIM                      /* gxsim links every library into one program */
GX_NATIVE_LIBRARY;
#endif

GX_EXPORT int luaopen_matrix(lua_State *L)
{
    mx_http_init();
    static const luaL_Reg f[] = {
        { "request", l_request }, { "result", l_result }, { "cancel", l_cancel }, { "json", l_json }, { "tojson", l_tojson },
        { "array", l_array }, { NULL, NULL } };
    luaL_newlib(L, f);
    lua_pushlightuserdata(L, NULL);
    lua_setfield(L, -2, "null");
    mx_crypto_open(L);
    return 1;
}
