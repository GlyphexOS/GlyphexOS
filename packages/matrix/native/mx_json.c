/*
 * Matrix client: JSON <-> Lua.
 *
 * Decoding: objects become tables with string keys, arrays become sequences
 * with a metatable marking them as arrays (so an empty array encodes back as
 * []), null becomes matrix.null (a light userdata), integers stay integers.
 * Encoding: tables with keys 1..n are arrays; canonical = sorted keys and no
 * spaces (the Matrix spec's canonical JSON, needed for signatures).
 */
#include "mx.h"
#include "lauxlib.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_MT "matrix.json.array"
#define MAX_DEPTH 200

struct jp { const char *s, *e; const char *err; int depth; };

static void ws(struct jp *p) { while (p->s < p->e && (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')) p->s++; }

static void put_utf8(luaL_Buffer *b, unsigned cp)
{
    char t[4];
    int n;
    if (cp < 0x80) { t[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { t[0] = (char)(0xC0 | cp >> 6); t[1] = (char)(0x80 | (cp & 63)); n = 2; }
    else if (cp < 0x10000) { t[0] = (char)(0xE0 | cp >> 12); t[1] = (char)(0x80 | (cp >> 6 & 63)); t[2] = (char)(0x80 | (cp & 63)); n = 3; }
    else { t[0] = (char)(0xF0 | cp >> 18); t[1] = (char)(0x80 | (cp >> 12 & 63)); t[2] = (char)(0x80 | (cp >> 6 & 63)); t[3] = (char)(0x80 | (cp & 63)); n = 4; }
    luaL_addlstring(b, t, (size_t)n);
}

static int hex4(const char *s)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

static bool value(lua_State *L, struct jp *p);

static bool string(lua_State *L, struct jp *p)
{
    p->s++;                                           /* opening quote */
    const char *start = p->s;
    while (p->s < p->e && *p->s != '"' && *p->s != '\\') p->s++;
    if (p->s < p->e && *p->s == '"') {                /* fast path: no escapes */
        lua_pushlstring(L, start, (size_t)(p->s - start));
        p->s++;
        return true;
    }
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    luaL_addlstring(&b, start, (size_t)(p->s - start));
    while (p->s < p->e && *p->s != '"') {
        char c = *p->s++;
        if (c != '\\') { luaL_addchar(&b, c); continue; }
        if (p->s >= p->e) break;
        c = *p->s++;
        switch (c) {
        case 'n': luaL_addchar(&b, '\n'); break;
        case 't': luaL_addchar(&b, '\t'); break;
        case 'r': luaL_addchar(&b, '\r'); break;
        case 'b': luaL_addchar(&b, '\b'); break;
        case 'f': luaL_addchar(&b, '\f'); break;
        case 'u': {
            if (p->e - p->s < 4) { p->err = "bad \\u escape"; return false; }
            int cp = hex4(p->s);
            if (cp < 0) { p->err = "bad \\u escape"; return false; }
            p->s += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && p->e - p->s >= 6 && p->s[0] == '\\' && p->s[1] == 'u') {
                int lo = hex4(p->s + 2);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p->s += 6; }
            }
            put_utf8(&b, (unsigned)cp);
            break;
        }
        default: luaL_addchar(&b, c);
        }
    }
    if (p->s >= p->e) { p->err = "unterminated string"; return false; }
    p->s++;
    luaL_pushresult(&b);
    return true;
}

static bool value(lua_State *L, struct jp *p)
{
    ws(p);
    if (p->s >= p->e) { p->err = "unexpected end"; return false; }
    if (++p->depth > MAX_DEPTH) { p->err = "too deeply nested"; return false; }
    luaL_checkstack(L, 4, "json");
    char c = *p->s;
    bool ok = true;
    if (c == '{') {
        p->s++;
        lua_newtable(L);
        ws(p);
        if (p->s < p->e && *p->s == '}') { p->s++; goto out; }
        for (;;) {
            ws(p);
            if (p->s >= p->e || *p->s != '"') { p->err = "expected a key"; return false; }
            if (!string(L, p)) return false;
            ws(p);
            if (p->s >= p->e || *p->s != ':') { p->err = "expected ':'"; return false; }
            p->s++;
            if (!value(L, p)) return false;
            lua_rawset(L, -3);
            ws(p);
            if (p->s < p->e && *p->s == ',') { p->s++; continue; }
            if (p->s < p->e && *p->s == '}') { p->s++; break; }
            p->err = "expected ',' or '}'";
            return false;
        }
    } else if (c == '[') {
        p->s++;
        lua_newtable(L);
        luaL_setmetatable(L, ARRAY_MT);
        ws(p);
        if (p->s < p->e && *p->s == ']') { p->s++; goto out; }
        for (lua_Integer i = 1;; i++) {
            if (!value(L, p)) return false;
            lua_rawseti(L, -2, i);
            ws(p);
            if (p->s < p->e && *p->s == ',') { p->s++; continue; }
            if (p->s < p->e && *p->s == ']') { p->s++; break; }
            p->err = "expected ',' or ']'";
            return false;
        }
    } else if (c == '"') ok = string(L, p);
    else if (c == 't' && p->e - p->s >= 4 && !memcmp(p->s, "true", 4)) { lua_pushboolean(L, 1); p->s += 4; }
    else if (c == 'f' && p->e - p->s >= 5 && !memcmp(p->s, "false", 5)) { lua_pushboolean(L, 0); p->s += 5; }
    else if (c == 'n' && p->e - p->s >= 4 && !memcmp(p->s, "null", 4)) { lua_pushlightuserdata(L, NULL); p->s += 4; }
    else if (c == '-' || (c >= '0' && c <= '9')) {
        const char *st = p->s;
        bool flt = false;
        if (*p->s == '-') p->s++;
        while (p->s < p->e && ((*p->s >= '0' && *p->s <= '9') || *p->s == '.' || *p->s == 'e' || *p->s == 'E' || *p->s == '+' || *p->s == '-')) {
            if (*p->s == '.' || *p->s == 'e' || *p->s == 'E') flt = true;
            p->s++;
        }
        char tmp[64];
        size_t n = (size_t)(p->s - st);
        if (n >= sizeof(tmp)) { p->err = "number too long"; return false; }
        memcpy(tmp, st, n);
        tmp[n] = 0;
        if (!flt && n < 18) lua_pushinteger(L, (lua_Integer)strtoll(tmp, NULL, 10));
        else lua_pushnumber(L, strtod(tmp, NULL));
    } else { p->err = "unexpected character"; return false; }
out:
    p->depth--;
    return ok;
}

int mx_json_decode(lua_State *L, const char *s, size_t n)
{
    if (luaL_newmetatable(L, ARRAY_MT)) { lua_pushstring(L, "array"); lua_setfield(L, -2, "__name"); }
    lua_pop(L, 1);
    struct jp p = { s, s + n, NULL, 0 };
    int top = lua_gettop(L);
    if (!value(L, &p)) {
        lua_settop(L, top);
        lua_pushnil(L);
        char e[96];
        snprintf(e, sizeof(e), "JSON: %s at byte %ld", p.err ? p.err : "error", (long)(p.s - s));
        lua_pushstring(L, e);
        return 2;
    }
    return 1;
}

/* ------------------------------------------------------------ encoding */

struct sb { char *p; size_t n, cap; };
static void sb_add(struct sb *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 1024;
        while (nc < b->n + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
#undef luaL_addchar
#undef luaL_addstring
#define luaL_Buffer struct sb
#define luaL_addchar(b, c) do { char c_ = (c); sb_add((b), &c_, 1); } while (0)
#define luaL_addstring(b, s) sb_add((b), (s), strlen(s))

static void enc_string(luaL_Buffer *b, const char *s, size_t n)
{
    luaL_addchar(b, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': luaL_addstring(b, "\\\""); break;
        case '\\': luaL_addstring(b, "\\\\"); break;
        case '\n': luaL_addstring(b, "\\n"); break;
        case '\r': luaL_addstring(b, "\\r"); break;
        case '\t': luaL_addstring(b, "\\t"); break;
        case '\b': luaL_addstring(b, "\\b"); break;
        case '\f': luaL_addstring(b, "\\f"); break;
        default:
            if (c < 0x20) { char t[8]; snprintf(t, sizeof(t), "\\u%04x", c); luaL_addstring(b, t); }
            else luaL_addchar(b, (char)c);
        }
    }
    luaL_addchar(b, '"');
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static void enc(lua_State *L, luaL_Buffer *b, int idx, bool canon, int depth)
{
    if (depth > MAX_DEPTH) luaL_error(L, "JSON: too deeply nested");
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
    case LUA_TNIL: case LUA_TLIGHTUSERDATA: luaL_addstring(b, "null"); return;
    case LUA_TBOOLEAN: luaL_addstring(b, lua_toboolean(L, idx) ? "true" : "false"); return;
    case LUA_TNUMBER: {
        char t[40];
        if (lua_isinteger(L, idx)) snprintf(t, sizeof(t), "%lld", (long long)lua_tointeger(L, idx));
        else {
            double d = lua_tonumber(L, idx);
            if (d != d || isinf(d)) strcpy(t, "null");
            else if (d == floor(d) && fabs(d) < 1e15) snprintf(t, sizeof(t), "%.0f", d);
            else snprintf(t, sizeof(t), "%.14g", d);
        }
        luaL_addstring(b, t);
        return;
    }
    case LUA_TSTRING: { size_t n; const char *s = lua_tolstring(L, idx, &n); enc_string(b, s, n); return; }
    case LUA_TTABLE: break;
    default: luaL_error(L, "JSON: cannot encode a %s", luaL_typename(L, idx));
    }
    luaL_checkstack(L, 6, "json");
    /* array? marked by the metatable, or keys exactly 1..n */
    bool marked = false;
    if (lua_getmetatable(L, idx)) {
        luaL_getmetatable(L, ARRAY_MT);
        marked = lua_rawequal(L, -1, -2);
        lua_pop(L, 2);
    }
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    bool is_array = marked || n > 0;
    if (is_array && !marked) {                        /* keys besides 1..n make it an object */
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            lua_pop(L, 1);
            if (!lua_isinteger(L, -1) || lua_tointeger(L, -1) < 1 || lua_tointeger(L, -1) > n) { is_array = false; lua_pop(L, 1); break; }
        }
    }
    if (is_array) {
        luaL_addchar(b, '[');
        for (lua_Integer i = 1; i <= n; i++) {
            if (i > 1) luaL_addchar(b, ',');
            lua_rawgeti(L, idx, i);
            enc(L, b, -1, canon, depth + 1);
            lua_pop(L, 1);
        }
        luaL_addchar(b, ']');
        return;
    }
    /* object: collect string keys (sorted when canonical) */
    int nk = 0, cap = 16;
    const char **keys = malloc(sizeof(*keys) * (size_t)cap);
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) != LUA_TSTRING) continue;
        if (nk == cap) { cap *= 2; keys = realloc(keys, sizeof(*keys) * (size_t)cap); }
        keys[nk++] = lua_tostring(L, -1);              /* the table keeps the strings alive */
    }
    if (canon && nk > 1) qsort(keys, (size_t)nk, sizeof(*keys), cmp_str);
    luaL_addchar(b, '{');
    for (int i = 0; i < nk; i++) {
        if (i) luaL_addchar(b, ',');
        enc_string(b, keys[i], strlen(keys[i]));
        luaL_addchar(b, ':');
        lua_getfield(L, idx, keys[i]);
        enc(L, b, -1, canon, depth + 1);
        lua_pop(L, 1);
    }
    luaL_addchar(b, '}');
    free(keys);
}

int mx_json_encode(lua_State *L, int idx, bool canonical)
{
    if (luaL_newmetatable(L, ARRAY_MT)) { lua_pushstring(L, "array"); lua_setfield(L, -2, "__name"); }
    lua_pop(L, 1);
    idx = lua_absindex(L, idx);
    struct sb b = { 0 };
    enc(L, &b, idx, canonical, 0);
    lua_pushlstring(L, b.p ? b.p : "", b.n);
    free(b.p);
    return 1;
}
