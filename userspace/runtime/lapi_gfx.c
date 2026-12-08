/*
 * GlyphexOS - Lua API: gx.screen, gx.font, gx.image (docs/sdk/lua-api.md).
 *
 * Drawing calls of a process that is not in the foreground are ignored
 * (they return false), so a paused home manager can never paint over an app.
 */
#define LOG_TAG "lapi"
#include "runtime_internal.h"
#include <glyphex/fb.h>
#include <glyphex/gfx.h>
#include <glyphex/zip.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>

#include <stdlib.h>
#include <string.h>

#define FONT_MT  "gx.font"
#define IMAGE_MT "gx.image"

static bool may_draw(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    if (!proc_is_foreground(p)) return false;
    p->draws++;
    return true;
}

static int gray_arg(lua_State *L, int i, int def)
{
    return (int)CLAMP(luaL_optinteger(L, i, def), 0, 255);
}

/* ------------------------------------------------------------ fonts */

static const struct pfont *check_font(lua_State *L, int i)
{
    const struct pfont **f = luaL_checkudata(L, i, FONT_MT);
    return *f;
}

static int f_get(lua_State *L)
{
    int size = (int)luaL_optinteger(L, 1, 28);
    bool bold = lua_toboolean(L, 2);
    const char *family = luaL_optstring(L, 3, "sans");
    const struct pfont **ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    *ud = gfx_font(family, size, bold);
    luaL_setmetatable(L, FONT_MT);
    return 1;
}

static int f_width(lua_State *L) { lua_pushinteger(L, gfx_text_width(check_font(L, 1), luaL_checkstring(L, 2))); return 1; }
static int f_height(lua_State *L) { lua_pushinteger(L, gfx_line_height(check_font(L, 1))); return 1; }
static int f_ascent(lua_State *L) { lua_pushinteger(L, check_font(L, 1)->ascent); return 1; }
static int f_size(lua_State *L) { lua_pushinteger(L, check_font(L, 1)->size); return 1; }
static int f_bold(lua_State *L) { lua_pushboolean(L, check_font(L, 1)->bold); return 1; }
static int f_fit(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)gfx_text_fit(check_font(L, 1), luaL_checkstring(L, 2),
                                                 (int)luaL_checkinteger(L, 3)));
    return 1;
}
static int f_lines(lua_State *L)
{
    lua_pushinteger(L, gfx_text_wrap(0, 0, check_font(L, 1), luaL_checkstring(L, 2),
                                     (int)luaL_checkinteger(L, 3), (int)luaL_optinteger(L, 4, 1000), 0, 0,
                                     false));
    return 1;
}

static const luaL_Reg font_methods[] = {
    { "width", f_width }, { "height", f_height }, { "ascent", f_ascent }, { "size", f_size },
    { "bold", f_bold }, { "fit", f_fit }, { "lines", f_lines }, { NULL, NULL },
};

/* ------------------------------------------------------------ images */

struct limage { struct gfx_image *img; };

static struct gfx_image *check_image(lua_State *L, int i)
{
    struct limage *li = luaL_checkudata(L, i, IMAGE_MT);
    if (!li->img) luaL_error(L, "image was freed");
    return li->img;
}

int lapi_push_image(lua_State *L, struct gfx_image *img)
{
    if (!img) { lua_pushnil(L); return 1; }
    struct limage *li = lua_newuserdatauv(L, sizeof(*li), 0);
    li->img = img;
    luaL_setmetatable(L, IMAGE_MT);
    return 1;
}

static int i_gc(lua_State *L)
{
    struct limage *li = luaL_checkudata(L, 1, IMAGE_MT);
    gfx_image_free(li->img);
    li->img = NULL;
    return 0;
}
static int i_width(lua_State *L) { lua_pushinteger(L, check_image(L, 1)->w); return 1; }
static int i_height(lua_State *L) { lua_pushinteger(L, check_image(L, 1)->h); return 1; }
static int i_scale(lua_State *L)
{
    return lapi_push_image(L, gfx_image_scale(check_image(L, 1), (int)luaL_checkinteger(L, 2),
                                              (int)luaL_checkinteger(L, 3)));
}
static int i_fit(lua_State *L)
{
    return lapi_push_image(L, gfx_image_fit(check_image(L, 1), (int)luaL_checkinteger(L, 2),
                                            (int)luaL_checkinteger(L, 3)));
}

static const luaL_Reg image_methods[] = {
    { "width", i_width }, { "height", i_height }, { "scale", i_scale }, { "fit", i_fit }, { NULL, NULL },
};

/* gx.image.load(path): "pkg:name" loads from the package archive. */
static int img_load(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    const char *path = luaL_checkstring(L, 1);
    char err[96] = "";
    struct gfx_image *img = NULL;
    if (!strncmp(path, "pkg:", 4)) {
        size_t len;
        void *data = p->zip ? zip_read_name(p->zip, path + 4, &len) : NULL;
        if (data) {
            img = gfx_image_decode(data, len, err, sizeof(err));
            free(data);
        } else {
            ksnprintf(err, sizeof(err), "%s not in the package", path + 4);
        }
    } else {
        img = gfx_image_load(path, err, sizeof(err));
    }
    if (!img) {
        lua_pushnil(L);
        lua_pushstring(L, err);
        return 2;
    }
    return lapi_push_image(L, img);
}

static int img_decode(lua_State *L)
{
    size_t len;
    const char *data = luaL_checklstring(L, 1, &len);
    char err[96];
    struct gfx_image *img = gfx_image_decode(data, len, err, sizeof(err));
    if (!img) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    return lapi_push_image(L, img);
}

/* Copy of a cached image (package icons). */
static struct gfx_image *clone(const struct gfx_image *src)
{
    return src ? gfx_image_scale(src, src->w, src->h) : NULL;
}

static int img_icon(lua_State *L)
{
    return lapi_push_image(L, clone(packages_icon(luaL_checkstring(L, 1), (int)luaL_optinteger(L, 2, 96))));
}

static int img_cover(lua_State *L)
{
    return lapi_push_image(L, books_cover(luaL_checkstring(L, 1), (int)luaL_checkinteger(L, 2),
                                          (int)luaL_checkinteger(L, 3)));
}

/* ------------------------------------------------------------ screen */

#define DRAW_GUARD() do { if (!may_draw(L)) { lua_pushboolean(L, 0); return 1; } } while (0)
#define IARG(i) ((int)luaL_checkinteger(L, (i)))

static int s_width(lua_State *L) { lua_pushinteger(L, fb_width()); return 1; }
static int s_height(lua_State *L) { lua_pushinteger(L, fb_height()); return 1; }

static int s_clear(lua_State *L) { DRAW_GUARD(); fb_clear((uint8_t)gray_arg(L, 1, 255)); lua_pushboolean(L, 1); return 1; }
static int s_fill(lua_State *L)
{
    DRAW_GUARD();
    fb_fill_rect(IARG(1), IARG(2), IARG(3), IARG(4), (uint8_t)gray_arg(L, 5, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_rect(lua_State *L)
{
    DRAW_GUARD();
    fb_rect(IARG(1), IARG(2), IARG(3), IARG(4), (int)luaL_optinteger(L, 5, 1), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_rrect(lua_State *L)
{
    DRAW_GUARD();
    gfx_fill_rrect(IARG(1), IARG(2), IARG(3), IARG(4), IARG(5), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_rrect_outline(lua_State *L)
{
    DRAW_GUARD();
    gfx_rrect(IARG(1), IARG(2), IARG(3), IARG(4), IARG(5), (int)luaL_optinteger(L, 6, 1),
              (uint8_t)gray_arg(L, 7, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_line(lua_State *L)
{
    DRAW_GUARD();
    gfx_line(IARG(1), IARG(2), IARG(3), IARG(4), (int)luaL_optinteger(L, 5, 1), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_circle(lua_State *L)
{
    DRAW_GUARD();
    int t = (int)luaL_optinteger(L, 5, 0);
    if (t > 0) fb_circle(IARG(1), IARG(2), IARG(3), t, (uint8_t)gray_arg(L, 4, 0));
    else fb_fill_circle(IARG(1), IARG(2), IARG(3), (uint8_t)gray_arg(L, 4, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_triangle(lua_State *L)
{
    DRAW_GUARD();
    gfx_fill_triangle(IARG(1), IARG(2), IARG(3), IARG(4), IARG(5), IARG(6), (uint8_t)gray_arg(L, 7, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_text(lua_State *L)
{
    const char *s = luaL_checkstring(L, 3);
    const struct pfont *f = check_font(L, 4);
    if (!may_draw(L)) { lua_pushinteger(L, gfx_text_width(f, s)); return 1; }
    lua_pushinteger(L, gfx_text(IARG(1), IARG(2), f, s, (uint8_t)gray_arg(L, 5, 0)));
    return 1;
}
static int s_text_ellipsis(lua_State *L)
{
    const char *s = luaL_checkstring(L, 3);
    const struct pfont *f = check_font(L, 4);
    int maxw = IARG(5);
    if (!may_draw(L)) { lua_pushinteger(L, MIN(gfx_text_width(f, s), maxw)); return 1; }
    lua_pushinteger(L, gfx_text_ellipsis(IARG(1), IARG(2), f, s, maxw, (uint8_t)gray_arg(L, 6, 0)));
    return 1;
}
static int s_text_wrap(lua_State *L)
{
    const char *s = luaL_checkstring(L, 3);
    const struct pfont *f = check_font(L, 4);
    bool draw = may_draw(L);
    lua_pushinteger(L, gfx_text_wrap(IARG(1), IARG(2), f, s, IARG(5), (int)luaL_optinteger(L, 6, 1000),
                                     (int)luaL_optinteger(L, 7, 0), (uint8_t)gray_arg(L, 8, 0), draw));
    return 1;
}
static int s_image(lua_State *L)
{
    struct gfx_image *img = check_image(L, 1);
    DRAW_GUARD();
    if (lua_isnoneornil(L, 4)) gfx_image_draw(img, IARG(2), IARG(3));
    else gfx_image_draw_tinted(img, IARG(2), IARG(3), (uint8_t)gray_arg(L, 4, 0));
    lua_pushboolean(L, 1);
    return 1;
}

static enum fb_refresh_kind kind_arg(lua_State *L, int i)
{
    static const char *const names[] = { "fast", "text", "full", NULL };
    return (enum fb_refresh_kind)luaL_checkoption(L, i, "text", names);
}
static int s_refresh(lua_State *L)
{
    enum fb_refresh_kind k = kind_arg(L, 1);
    DRAW_GUARD();
    fb_refresh(k);
    lua_pushboolean(L, 1);
    return 1;
}
static int s_refresh_sync(lua_State *L)
{
    enum fb_refresh_kind k = kind_arg(L, 1);
    DRAW_GUARD();
    fb_refresh_sync(k);
    lua_pushboolean(L, 1);
    return 1;
}
static int s_foreground(lua_State *L) { lua_pushboolean(L, proc_is_foreground(proc_of(L))); return 1; }
static int s_peek(lua_State *L) { lua_pushinteger(L, fb_peek(IARG(1), IARG(2))); return 1; }

static const luaL_Reg screen_funcs[] = {
    { "width", s_width }, { "height", s_height }, { "clear", s_clear }, { "fill", s_fill },
    { "rect", s_rect }, { "rrect", s_rrect }, { "rrect_outline", s_rrect_outline }, { "line", s_line },
    { "circle", s_circle }, { "triangle", s_triangle }, { "text", s_text },
    { "text_ellipsis", s_text_ellipsis }, { "text_wrap", s_text_wrap }, { "image", s_image },
    { "refresh", s_refresh }, { "refresh_sync", s_refresh_sync }, { "foreground", s_foreground },
    { "peek", s_peek }, { NULL, NULL },
};

static const luaL_Reg font_funcs[] = { { "get", f_get }, { NULL, NULL } };
static const luaL_Reg image_funcs[] = {
    { "load", img_load }, { "decode", img_decode }, { "icon", img_icon }, { "cover", img_cover },
    { NULL, NULL },
};

static void new_mt(lua_State *L, const char *name, const luaL_Reg *methods, lua_CFunction gc)
{
    luaL_newmetatable(L, name);
    lua_newtable(L);
    luaL_setfuncs(L, methods, 0);
    lua_setfield(L, -2, "__index");
    if (gc) { lua_pushcfunction(L, gc); lua_setfield(L, -2, "__gc"); }
    lua_pop(L, 1);
}

/* Expects the gx table on top of the stack. */
void lapi_gfx_open(lua_State *L)
{
    new_mt(L, FONT_MT, font_methods, NULL);
    new_mt(L, IMAGE_MT, image_methods, i_gc);
    luaL_newlib(L, screen_funcs);
    lua_setfield(L, -2, "screen");
    luaL_newlib(L, font_funcs);
    lua_setfield(L, -2, "font");
    luaL_newlib(L, image_funcs);
    lua_setfield(L, -2, "image");
    static const struct { const char *n; int v; } grays[] = {
        { "BLACK", 0x00 }, { "DARK", 0x55 }, { "GRAY", 0x99 }, { "LIGHT", 0xDD }, { "WHITE", 0xFF },
    };
    for (unsigned i = 0; i < ARRAY_SIZE(grays); i++) {
        lua_pushinteger(L, grays[i].v);
        lua_setfield(L, -2, grays[i].n);
    }
}
