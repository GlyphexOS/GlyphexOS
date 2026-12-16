/*
 * GlyphexOS Lua API: gx.gray - colour pictures to gray ones
 * (docs/sdk/grayscale.md, include/glyphex/grayscale.h).
 *
 *   gx.gray.convert(src, dst [, opts]) -> { path, w, h, bytes_in, bytes_out, already } | nil, error
 *   gx.gray.info(path)                 -> { w, h, gray } | nil, error      (JPEG, PNG and what stb_image reads)
 *   gx.gray.is_book(path)              -> true for EPUB, KEPUB, CBZ, CBR
 *   gx.gray.book(src, dst [, opts])    -> job | nil, error
 *       job:step()   -> { done, total, name, converted, already, kept, bytes_in, bytes_out, finished } | nil, error
 *       job:cancel() -> the unfinished book is deleted (also when the job is collected)
 *   opts = { max_w=, max_h=, quality=85, contrast=false }
 */
#include "runtime_internal.h"
#include <glyphex/grayscale.h>
#include <glyphex/runtime.h>
#include <glyphex/kprintf.h>

#include "lua.h"
#include "lauxlib.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BOOK_MT "gx.gray.book"
#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

int stbi_info_from_memory(const unsigned char *buffer, int len, int *x, int *y, int *comp);

static int fail(lua_State *L, const char *msg) { lua_pushnil(L); lua_pushstring(L, msg[0] ? msg : "failed"); return 2; }

static struct gray_opts opts(lua_State *L, int i)
{
    struct gray_opts o = { 0 };
    if (!lua_istable(L, i)) return o;
    lua_getfield(L, i, "max_w"); o.max_w = (int)luaL_optinteger(L, -1, 0);
    lua_getfield(L, i, "max_h"); o.max_h = (int)luaL_optinteger(L, -1, 0);
    lua_getfield(L, i, "quality"); o.quality = (int)luaL_optinteger(L, -1, 0);
    lua_getfield(L, i, "contrast"); o.contrast = lua_toboolean(L, -1);
    lua_pop(L, 4);
    return o;
}

/* Working, not hung, and no reason to fall asleep in the middle of a book. */
static void busy(void)
{
    runtime_keepalive();
    if (!session_sleeping()) session_note_activity();
}

static int g_convert(lua_State *L)
{
    const char *src = luaL_checkstring(L, 1), *dst = luaL_checkstring(L, 2);
    struct gray_opts o = opts(L, 3);
    struct gray_info in;
    char real[320] = "", err[160] = "";
    busy();
    int r = gray_convert_file(src, dst, &o, &in, real, sizeof(real), err, sizeof(err));
    busy();
    if (r < 0) return fail(L, err);
    lua_newtable(L);
    SETF_S("path", real);
    SETF_I("w", in.w); SETF_I("h", in.h);
    SETF_I("bytes_in", in.bytes_in); SETF_I("bytes_out", in.bytes_out);
    SETF_B("already", r == GRAY_ALREADY);
    return 1;
}

static int g_info(lua_State *L)
{
    /* the start of the file is enough (a JPEG's frame header follows its EXIF data) */
    const char *path = luaL_checkstring(L, 1);
    size_t cap = 256 * 1024;
    uint8_t *b = malloc(cap);
    int fd = b ? open(path, O_RDONLY) : -1;
    if (fd < 0) { free(b); return fail(L, "cannot open the file"); }
    size_t n = 0;
    for (ssize_t r; n < cap && (r = read(fd, b + n, cap - n)) > 0;) n += (size_t)r;
    close(fd);
    int w = 0, h = 0, c = 0;
    bool ok = stbi_info_from_memory(b, (int)n, &w, &h, &c);
    free(b);
    if (!ok) return fail(L, "not a picture this can read the size of");
    lua_newtable(L);
    SETF_I("w", w); SETF_I("h", h);
    SETF_B("gray", c <= 2);
    return 1;
}

static int g_is_book(lua_State *L) { lua_pushboolean(L, gray_book_supported(luaL_checkstring(L, 1))); return 1; }

static struct gray_book **check_book(lua_State *L) { return luaL_checkudata(L, 1, BOOK_MT); }

static int g_book(lua_State *L)
{
    const char *src = luaL_checkstring(L, 1), *dst = luaL_checkstring(L, 2);
    struct gray_opts o = opts(L, 3);
    char err[160] = "";
    struct gray_book **u = lua_newuserdatauv(L, sizeof(*u), 0);
    *u = NULL;
    luaL_setmetatable(L, BOOK_MT);
    *u = gray_book_open(src, dst, &o, err, sizeof(err));
    return *u ? 1 : fail(L, err);
}

static int b_close(lua_State *L)
{
    struct gray_book **u = check_book(L);
    gray_book_close(*u);
    *u = NULL;
    return 0;
}

static int b_step(lua_State *L)
{
    struct gray_book **u = check_book(L);
    if (!*u) return fail(L, "the conversion is over");
    struct gray_book_progress p;
    char err[160] = "";
    busy();
    int r = gray_book_step(*u, &p, err, sizeof(err));
    busy();
    if (r <= 0) b_close(L);
    if (r < 0) return fail(L, err);
    lua_newtable(L);
    SETF_I("done", p.done); SETF_I("total", p.total);
    SETF_S("name", p.name);
    SETF_I("converted", p.converted); SETF_I("already", p.already); SETF_I("kept", p.kept);
    SETF_I("bytes_in", p.bytes_in); SETF_I("bytes_out", p.bytes_out);
    SETF_B("finished", r == 0);
    return 1;
}

void lapi_gray_open(lua_State *L)
{
    static const luaL_Reg methods[] = { { "step", b_step }, { "cancel", b_close }, { NULL, NULL } };
    static const luaL_Reg funcs[] = {
        { "convert", g_convert }, { "info", g_info }, { "is_book", g_is_book }, { "book", g_book }, { NULL, NULL },
    };
    luaL_newmetatable(L, BOOK_MT);
    lua_newtable(L);
    luaL_setfuncs(L, methods, 0);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, b_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    luaL_newlib(L, funcs);
    lua_setfield(L, -2, "gray");
}
