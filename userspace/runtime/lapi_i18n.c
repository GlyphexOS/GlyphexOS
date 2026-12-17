/*
 * GlyphexOS - Lua API: gx.i18n and the global tr / trf / trn
 * (docs/sdk/translations.md).
 */
#define LOG_TAG "lapi"
#include "runtime_internal.h"
#include <glyphex/i18n.h>
#include <glyphex/shape.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <stdlib.h>
#include <string.h>

#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

/* the package's own catalog first, then the system's */
static const char *lookup(lua_State *L, const char *id, int plural)
{
    struct gx_proc *p = proc_of(L);
    const char *t = i18n_find(p->catalog, id, plural);
    return t ? t : i18n_find(i18n_system(), id, plural);
}

static int l_tr(lua_State *L)
{
    if (lua_type(L, 1) != LUA_TSTRING) { lua_settop(L, 1); return 1; }
    const char *t = lookup(L, lua_tostring(L, 1), 0);
    if (t) lua_pushstring(L, t); else lua_settop(L, 1);
    return 1;
}

/* string.format with the arguments on the stack from 'first'. A translation
 * may use them in another order: %2$s. */
static int format_args(lua_State *L, const char *fmt, int first)
{
    int nargs = lua_gettop(L) - first + 1;
    luaL_Buffer b;
    int order[16], n = 0;
    bool positional = strchr(fmt, '$') != NULL;
    if (positional) {
        luaL_buffinit(L, &b);
        for (const char *c = fmt; *c; c++) {
            luaL_addchar(&b, *c);
            if (*c != '%') continue;
            if (c[1] == '%') { luaL_addchar(&b, '%'); c++; continue; }
            char *end;
            long k = strtol(c + 1, &end, 10);
            if (*end == '$' && k >= 1 && n < 16) { order[n++] = (int)k; c = end; }
            else if (n < 16) { order[n] = n + 1; n++; }
        }
        luaL_pushresult(&b);
    } else {
        lua_pushstring(L, fmt);
        for (; n < nargs && n < 16; n++) order[n] = n + 1;
    }
    int f = lua_gettop(L);
    lua_getglobal(L, "string");
    lua_getfield(L, -1, "format");
    lua_remove(L, -2);
    lua_pushvalue(L, f);
    luaL_checkstack(L, n + 2, NULL);
    for (int i = 0; i < n; i++) {
        if (order[i] <= nargs) lua_pushvalue(L, first + order[i] - 1); else lua_pushnil(L);
    }
    lua_call(L, n + 1, 1);
    return 1;
}

static int l_trf(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    const char *t = lookup(L, id, 0);
    return format_args(L, t ? t : id, 2);
}

/* trn(one, many, n, ...): the right plural form, formatted with n, ... */
static int l_trn(lua_State *L)
{
    const char *one = luaL_checkstring(L, 1), *many = luaL_checkstring(L, 2);
    long n = (long)luaL_checknumber(L, 3);
    const char *t = lookup(L, one, i18n_plural(n));
    return format_args(L, t ? t : n == 1 ? one : many, 3);
}

static void push_lang(lua_State *L, const struct i18n_lang *l)
{
    lua_createtable(L, 0, 5);
    SETF_S("code", l->code);
    SETF_S("name", l->name);
    SETF_S("english", l->english);
    SETF_B("rtl", l->rtl);
    SETF_I("first_day", l->first_day);
}

/* gx.i18n.is_rtl(text): is its first letter Arabic, Hebrew, ...? */
static int l_is_rtl(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    lua_pushboolean(L, shape_is_rtl(s, n));
    return 1;
}

static int l_languages(lua_State *L)
{
    lua_createtable(L, i18n_count(), 0);
    for (int i = 0; i < i18n_count(); i++) { push_lang(L, i18n_at(i)); lua_rawseti(L, -2, i + 1); }
    return 1;
}

/* Expects the gx table on top of the stack. */
void lapi_i18n_open(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    const struct i18n_lang *l = i18n_current();
    if (strcmp(l->code, "en")) {
        char name[32];
        size_t len;
        ksnprintf(name, sizeof(name), "locale/%s.po", l->code);
        char *d = p->zip ? zip_read_name(p->zip, name, &len) : NULL;
        if (d) p->catalog = i18n_parse(d, len);
        free(d);
    }
    /* Right-to-left languages mirror the whole screen: for what is
     * translated. An app without Arabic texts stays left to right. */
    p->mirror = l->rtl && (p->pkg.system || p->catalog) ? 1 : 0;
    p->mirror_dx = 0;
    push_lang(L, l);
    SETF_B("mirrored", p->mirror != 0);
    SETF_B("translated", p->catalog != NULL || p->pkg.system || !strcmp(l->code, "en"));
    static const luaL_Reg fns[] = { { "tr", l_tr }, { "trf", l_trf }, { "trn", l_trn }, { "languages", l_languages }, { "is_rtl", l_is_rtl }, { NULL, NULL } };
    luaL_setfuncs(L, fns, 0);
    lua_setfield(L, -2, "i18n");
    lua_pushcfunction(L, l_tr); lua_setglobal(L, "tr");
    lua_pushcfunction(L, l_trf); lua_setglobal(L, "trf");
    lua_pushcfunction(L, l_trn); lua_setglobal(L, "trn");
}
