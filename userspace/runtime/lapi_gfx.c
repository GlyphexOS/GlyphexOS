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
#include <glyphex/users.h>
#include <glyphex/screens.h>
#include <glyphex/ttf.h>
#include <glyphex/shape.h>
#include <glyphex/zip.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <glyphex/vfs.h>
#include <glyphex/paths.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FONT_MT  "gx.font"
#define IMAGE_MT "gx.image"

static int mx(lua_State *L, int x, int w);

static bool may_draw(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    if (!proc_is_foreground(p)) return false;
    p->draws++;
    return true;
}

/* Colours of drawing calls. With gx.screen.set_invert(true) every colour is
 * mapped to 255 - gray, so menus written for black on white draw dark. */
static int gray_arg(lua_State *L, int i, int def)
{
    int g = (int)CLAMP(luaL_optinteger(L, i, def), 0, 255);
    struct gx_proc *p = proc_of(L);
    return p && p->invert_colors ? 255 - g : g;
}

/* ------------------------------------------------------------ fonts */

/* A font is either a built-in bitmap UI font or a TrueType font (ttf.h). */
struct lfont { struct gxfont f; };

static const struct gxfont *check_font(lua_State *L, int i)
{
    struct lfont *lf = luaL_checkudata(L, i, FONT_MT);
    return &lf->f;
}

static int push_font(lua_State *L, const struct pfont *pf, struct tfont *tf)
{
    struct lfont *lf = lua_newuserdatauv(L, sizeof(*lf), 0);
    lf->f.pf = pf;
    lf->f.tf = tf;
    luaL_setmetatable(L, FONT_MT);
    return 1;
}

static int f_gc(lua_State *L)
{
    struct lfont *lf = luaL_checkudata(L, 1, FONT_MT);
    if (lf->f.tf) ttf_font_free(lf->f.tf);
    lf->f.tf = NULL;
    return 0;
}

/* Options table: { bold =, italic =, darken = 0..4 } */
static void font_opts(lua_State *L, int i, bool *bold, bool *italic, int *darken)
{
    if (!lua_istable(L, i)) return;
    lua_getfield(L, i, "bold"); if (!lua_isnil(L, -1)) *bold = lua_toboolean(L, -1); lua_pop(L, 1);
    lua_getfield(L, i, "italic"); if (!lua_isnil(L, -1)) *italic = lua_toboolean(L, -1); lua_pop(L, 1);
    lua_getfield(L, i, "darken"); if (!lua_isnil(L, -1)) *darken = (int)lua_tointeger(L, -1); lua_pop(L, 1);
}

/* gx.font.get(size, [bold], [family="sans"], [italic]): the built-in UI font,
 * or an installed TrueType family by name ("Noto Serif"). */
static int f_get(lua_State *L)
{
    int size = (int)luaL_optinteger(L, 1, 28);
    bool bold = lua_toboolean(L, 2);
    const char *family = luaL_optstring(L, 3, "sans");
    bool italic = lua_toboolean(L, 4);
    if (strcasecmp(family, "sans") && strcasecmp(family, "ui")) {
        struct tfont *tf = ttf_family_font(family, (float)size, bold, italic, 0);
        if (tf) return push_font(L, NULL, tf);
    }
    return push_font(L, gfx_font("sans", size, bold), NULL);
}

/* gx.font.family(name, px, [opts]) -> font or nil, err */
static int f_family(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    float px = (float)luaL_checknumber(L, 2);
    bool bold = false, italic = false;
    int darken = 0;
    font_opts(L, 3, &bold, &italic, &darken);
    struct tfont *tf = ttf_family_font(name, px, bold, italic, darken);
    if (!tf) { lua_pushnil(L); lua_pushfstring(L, "no font family '%s'", name); return 2; }
    return push_font(L, NULL, tf);
}

/* gx.font.load(path_or_data, px, [opts]): a font file, or font bytes when
 * opts.data is true (e.g. a font embedded in a book). */
static int f_load(lua_State *L)
{
    size_t len;
    const char *src = luaL_checklstring(L, 1, &len);
    float px = (float)luaL_checknumber(L, 2);
    bool bold = false, italic = false, is_data = false;
    int darken = 0;
    font_opts(L, 3, &bold, &italic, &darken);
    if (lua_istable(L, 3)) { lua_getfield(L, 3, "data"); is_data = lua_toboolean(L, -1); lua_pop(L, 1); }
    char err[96] = "";
    struct tface *face;
    if (is_data) {
        void *copy = malloc(len);
        if (!copy) return luaL_error(L, "out of memory");
        memcpy(copy, src, len);
        face = ttf_face_from_memory(copy, len, 0, "embedded", err, sizeof(err));
        if (!face) free(copy);
    } else {
        face = ttf_face_load(src, err, sizeof(err));
    }
    if (!face) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    struct tfont *tf = ttf_font(face, px, (bold ? TTF_SYNTH_BOLD : 0) | (italic ? TTF_SYNTH_ITALIC : 0), darken);
    ttf_face_unref(face);
    if (!tf) { lua_pushnil(L); lua_pushstring(L, "cannot create font"); return 2; }
    return push_font(L, NULL, tf);
}

/* gx.font.families([rescan]) -> { {name, bold, italic, bold_italic, user}, ... } */
static int f_families(lua_State *L)
{
    if (lua_toboolean(L, 1)) ttf_registry_scan();
    int n = ttf_registry_count();
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        const struct ttf_family *fam = ttf_registry_at(i);
        lua_createtable(L, 0, 5);
        lua_pushstring(L, fam->name); lua_setfield(L, -2, "name");
        lua_pushboolean(L, fam->path[1][0] != 0); lua_setfield(L, -2, "bold");
        lua_pushboolean(L, fam->path[2][0] != 0); lua_setfield(L, -2, "italic");
        lua_pushboolean(L, fam->path[3][0] != 0); lua_setfield(L, -2, "bold_italic");
        lua_pushboolean(L, fam->user); lua_setfield(L, -2, "user");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int f_width(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 2, &n);
    lua_pushinteger(L, gxf_width(check_font(L, 1), s, n));
    return 1;
}
/* Exact (fractional) width, for justification. */
static int f_measure(lua_State *L)
{
    size_t n;
    const struct gxfont *f = check_font(L, 1);
    const char *s = luaL_checklstring(L, 2, &n);
    lua_pushnumber(L, f->tf ? ttf_width(f->tf, s, n) : (lua_Number)gxf_width(f, s, n));
    return 1;
}
static int f_height(lua_State *L) { lua_pushinteger(L, gxf_height(check_font(L, 1))); return 1; }
static int f_ascent(lua_State *L) { lua_pushinteger(L, gxf_ascent(check_font(L, 1))); return 1; }
static int f_descent(lua_State *L)
{
    const struct gxfont *f = check_font(L, 1);
    lua_pushinteger(L, f->tf ? ttf_descent(f->tf) : f->pf->descent);
    return 1;
}
static int f_xheight(lua_State *L)
{
    const struct gxfont *f = check_font(L, 1);
    lua_pushinteger(L, f->tf ? ttf_x_height(f->tf) : f->pf->ascent / 2);
    return 1;
}
static int f_size(lua_State *L) { lua_pushinteger(L, gxf_size(check_font(L, 1))); return 1; }
static int f_bold(lua_State *L) { const struct gxfont *f = check_font(L, 1); lua_pushboolean(L, f->pf ? f->pf->bold : 0); return 1; }
static int f_is_ttf(lua_State *L) { lua_pushboolean(L, check_font(L, 1)->tf != NULL); return 1; }
static int f_has(lua_State *L)
{
    const struct gxfont *f = check_font(L, 1);
    const char *s = luaL_checkstring(L, 2);
    uint32_t cp = utf8_next(&s);
    lua_pushboolean(L, f->tf ? ttf_has(f->tf, cp) : cp < 256);
    return 1;
}
static int f_fit(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)gxf_fit(check_font(L, 1), luaL_checkstring(L, 2), (int)luaL_checkinteger(L, 3)));
    return 1;
}
static int f_lines(lua_State *L)
{
    lua_pushinteger(L, gxf_text_wrap(check_font(L, 1), 0, 0, luaL_checkstring(L, 2), (int)luaL_checkinteger(L, 3),
                                     (int)luaL_optinteger(L, 4, 1000), 0, 0, false));
    return 1;
}

static const luaL_Reg font_methods[] = {
    { "width", f_width }, { "measure", f_measure }, { "height", f_height }, { "ascent", f_ascent },
    { "descent", f_descent }, { "xheight", f_xheight }, { "size", f_size }, { "bold", f_bold },
    { "is_ttf", f_is_ttf }, { "has", f_has }, { "fit", f_fit }, { "lines", f_lines }, { NULL, NULL },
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

static struct gfx_image *clone(const struct gfx_image *src);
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

/* img:crop(x, y, w, h) -> new image (clipped to the image) */
static int i_crop(lua_State *L)
{
    struct gfx_image *src = check_image(L, 1);
    int x = (int)luaL_checkinteger(L, 2), y = (int)luaL_checkinteger(L, 3);
    int w = (int)luaL_checkinteger(L, 4), h = (int)luaL_checkinteger(L, 5);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > src->w) w = src->w - x;
    if (y + h > src->h) h = src->h - y;
    if (w <= 0 || h <= 0) return 0;
    struct gfx_image *img = calloc(1, sizeof(*img));
    if (!img) return luaL_error(L, "out of memory");
    img->w = w; img->h = h;
    img->gray = malloc((size_t)w * (size_t)h);
    if (!img->gray) { free(img); return luaL_error(L, "out of memory"); }
    for (int r = 0; r < h; r++) memcpy(img->gray + (size_t)r * w, src->gray + (size_t)(y + r) * src->w + x, (size_t)w);
    if (src->alpha) {
        img->alpha = malloc((size_t)w * (size_t)h);
        if (img->alpha)
            for (int r = 0; r < h; r++) memcpy(img->alpha + (size_t)r * w, src->alpha + (size_t)(y + r) * src->w + x, (size_t)w);
    }
    return lapi_push_image(L, img);
}

/* img:rotate(degrees) -> new image turned clockwise by 90, 180 or 270 degrees */
static int i_rotate(lua_State *L)
{
    struct gfx_image *src = check_image(L, 1);
    int deg = ((int)luaL_checkinteger(L, 2) % 360 + 360) % 360;
    if (deg != 90 && deg != 180 && deg != 270) return luaL_error(L, "rotate: 90, 180 or 270 degrees");
    int w = deg == 180 ? src->w : src->h, h = deg == 180 ? src->h : src->w;
    struct gfx_image *img = calloc(1, sizeof(*img));
    if (!img) return luaL_error(L, "out of memory");
    img->w = w; img->h = h;
    img->gray = malloc((size_t)w * (size_t)h);
    if (src->alpha) img->alpha = malloc((size_t)w * (size_t)h);
    if (!img->gray || (src->alpha && !img->alpha)) { free(img->gray); free(img->alpha); free(img); return luaL_error(L, "out of memory"); }
    for (int y = 0; y < src->h; y++)
        for (int x = 0; x < src->w; x++) {
            int nx, ny;
            if (deg == 90) { nx = src->h - 1 - y; ny = x; }
            else if (deg == 180) { nx = src->w - 1 - x; ny = src->h - 1 - y; }
            else { nx = y; ny = src->w - 1 - x; }
            size_t si = (size_t)y * src->w + x, di = (size_t)ny * w + nx;
            img->gray[di] = src->gray[si];
            if (src->alpha) img->alpha[di] = src->alpha[si];
        }
    return lapi_push_image(L, img);
}

/* img:flip() -> new image, left and right swapped (arrows in right-to-left languages) */
static int i_flip(lua_State *L)
{
    struct gfx_image *img = clone(check_image(L, 1));
    if (!img) return luaL_error(L, "out of memory");
    for (int y = 0; y < img->h; y++)
        for (int a = y * img->w, b = a + img->w - 1; a < b; a++, b--) {
            uint8_t t = img->gray[a]; img->gray[a] = img->gray[b]; img->gray[b] = t;
            if (img->alpha) { t = img->alpha[a]; img->alpha[a] = img->alpha[b]; img->alpha[b] = t; }
        }
    return lapi_push_image(L, img);
}

/* img:bounds([threshold=230]) -> x, y, w, h of the content (pixels darker
 * than threshold), ignoring isolated specks; nil for a blank image. */
static int i_bounds(lua_State *L)
{
    struct gfx_image *im = check_image(L, 1);
    int th = (int)luaL_optinteger(L, 2, 230);
    int x0 = im->w, y0 = im->h, x1 = -1, y1 = -1;
    for (int y = 0; y < im->h; y++) {
        const uint8_t *row = im->gray + (size_t)y * im->w;
        int cnt = 0, first = -1, last = -1;
        for (int x = 0; x < im->w; x++)
            if (row[x] < th) { cnt++; if (first < 0) first = x; last = x; }
        if (cnt < 2) continue;
        if (first < x0) x0 = first;
        if (last > x1) x1 = last;
        if (y < y0) y0 = y;
        y1 = y;
    }
    if (x1 < 0) return 0;
    lua_pushinteger(L, x0); lua_pushinteger(L, y0);
    lua_pushinteger(L, x1 - x0 + 1); lua_pushinteger(L, y1 - y0 + 1);
    return 4;
}

#define IARG(i) ((int)luaL_checkinteger(L, (i)))
unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len);

static int save_png(lua_State *L, const char *path, const uint8_t *gray, int w, int h)
{
    int len = 0;
    unsigned char *png = png_encode_gray(gray, w, h, w, 1, &len);
    if (!png) { lua_pushnil(L); lua_pushstring(L, "PNG encoding failed"); return 2; }
    char full[256];
    if (path[0] != '/') ksnprintf(full, sizeof(full), "%s/.local/share/%s/%s", gx_home(), proc_of(L)->pkg.id, path);
    else ksnprintf(full, sizeof(full), "%s", path);
    int r = vfs_write_file(full, png, (size_t)len, false);
    free(png);
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "cannot write %s", full); return 2; }
    lua_pushinteger(L, len);
    return 1;
}

/* img:save(path) -> bytes : PNG, 8-bit gray (transparent pixels become white) */
static int i_save(lua_State *L)
{
    struct gfx_image *im = check_image(L, 1);
    uint8_t *g = malloc((size_t)im->w * im->h);
    if (!g) return luaL_error(L, "out of memory");
    for (size_t i = 0; i < (size_t)im->w * im->h; i++)
        g[i] = im->alpha ? (uint8_t)(255 - (255 - im->gray[i]) * im->alpha[i] / 255) : im->gray[i];
    int r = save_png(L, luaL_checkstring(L, 2), g, im->w, im->h);
    free(g);
    return r;
}

/* gx.screen.capture(x, y, w, h) -> image of what is on screen */
static int s_capture(lua_State *L)
{
    int x = mx(L, IARG(1), IARG(3)), y = IARG(2), w = IARG(3), h = IARG(4);
    if (w <= 0 || h <= 0 || w > 2000 || h > 2000) return luaL_error(L, "bad size");
    struct gfx_image *img = calloc(1, sizeof(*img));
    if (img) img->gray = malloc((size_t)w * h);
    if (!img || !img->gray) { free(img); return luaL_error(L, "out of memory"); }
    img->w = w; img->h = h;
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) img->gray[(size_t)r * w + c] = fb_peek(x + c, y + r);
    return lapi_push_image(L, img);
}

/* gx.screen.save(path, x, y, w, h) -> bytes : a PNG of part of the screen */
static int s_save(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    int x = mx(L, IARG(2), IARG(4)), y = IARG(3), w = IARG(4), h = IARG(5);
    if (w <= 0 || h <= 0 || w > 2000 || h > 2000) return luaL_error(L, "bad size");
    uint8_t *g = malloc((size_t)w * h);
    if (!g) return luaL_error(L, "out of memory");
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) g[(size_t)r * w + c] = fb_peek(x + c, y + r);
    int ret = save_png(L, path, g, w, h);
    free(g);
    return ret;
}

/* img:invert() in place (night mode) */
static int i_invert(lua_State *L)
{
    struct gfx_image *im = check_image(L, 1);
    for (size_t i = 0; i < (size_t)im->w * im->h; i++) im->gray[i] = (uint8_t)(255 - im->gray[i]);
    return 0;
}

/* img:fade(strength) (0.11): lighten in place towards white, strength 0..100
 * (a wallpaper behind icons and text: 70 keeps the picture, text stays readable).
 * Transparency is flattened onto white first. */
static int i_fade(lua_State *L)
{
    struct gfx_image *im = check_image(L, 1);
    int k = (int)CLAMP(luaL_optinteger(L, 2, 70), 0, 100);
    for (size_t i = 0; i < (size_t)im->w * im->h; i++) {
        int g = im->gray[i];
        if (im->alpha) g = 255 - (255 - g) * im->alpha[i] / 255;
        im->gray[i] = (uint8_t)(g + (255 - g) * k / 100);
    }
    free(im->alpha);
    im->alpha = NULL;
    return 0;
}
/* img:cover(w, h) (0.11) -> new image exactly w x h: scaled to fill, the middle kept */
static int i_cover(lua_State *L)
{
    struct gfx_image *out = gfx_image_cover(check_image(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3));
    if (!out) return 0;
    return lapi_push_image(L, out);
}

static const luaL_Reg image_methods[] = {
    { "width", i_width }, { "height", i_height }, { "scale", i_scale }, { "fit", i_fit }, { "crop", i_crop },
    { "bounds", i_bounds }, { "invert", i_invert }, { "save", i_save }, { "rotate", i_rotate }, { "flip", i_flip },
    { "fade", i_fade }, { "cover", i_cover }, { NULL, NULL },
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

/* Right-to-left languages: the screen is mirrored. A package keeps its
 * coordinates as for English (x = 0 is where a line begins); here every
 * rectangle, text and picture goes to the mirrored place, while letters and
 * pictures themselves stay as they are. Mode 2 only moves (a board or a
 * keyboard inside a mirrored screen, gx.screen.set_mirror). */
static int mx(lua_State *L, int x, int w)
{
    struct gx_proc *p = proc_of(L);
    return !p || !p->mirror ? x : p->mirror == 1 ? fb_width() - x - w : x + p->mirror_dx;
}
static bool mirrored(lua_State *L) { struct gx_proc *p = proc_of(L); return p && p->mirror == 1; }

/* Text of a mirrored screen that starts with a Latin word but has Arabic or
 * Hebrew in it reads from the right; lone arrows point the other way. */
static const char *rtl_text(lua_State *L, const char *s, size_t *n, char *buf, size_t bn)
{
    if (!mirrored(L)) return s;
    if (*n == 3 && (!memcmp(s, "\xE2\x80\xB9", 3) || !memcmp(s, "\xE2\x80\xBA", 3))) return s[2] == '\xB9' ? "\xE2\x80\xBA" : "\xE2\x80\xB9";
    if (*n + 4 > bn || !shape_has_rtl(s, *n) || shape_is_rtl(s, *n)) return s;
    memcpy(buf, "\xE2\x80\x8F", 3);
    memcpy(buf + 3, s, *n + 1);
    *n += 3;
    return buf;
}

/* gx.screen.set_mono(on) -> previous: text without gray edges (built-in UI
 * font), so what is drawn can be shown with the fast two-level waveforms */
static int s_set_mono(lua_State *L) { lua_pushboolean(L, gfx_set_mono(lua_toboolean(L, 1))); return 1; }

/* gx.screen.set_mirror([mode], [dx]) -> previous mode, dx
 * mode: true = mirrored (the language's default), false = left to right,
 * a number = moved by that many pixels. Without arguments: only read it. */
static int s_set_mirror(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    int old = p->mirror, odx = p->mirror_dx;
    if (lua_isboolean(L, 1)) { p->mirror = lua_toboolean(L, 1) ? 1 : 0; p->mirror_dx = 0; }
    else if (lua_isnumber(L, 1)) { p->mirror = 2; p->mirror_dx = (int)lua_tointeger(L, 1); }
    if (old == 2) lua_pushinteger(L, odx); else lua_pushboolean(L, old);
    return 1;
}

#define DRAW_GUARD() do { if (!may_draw(L)) { lua_pushboolean(L, 0); return 1; } } while (0)

static int s_width(lua_State *L) { lua_pushinteger(L, fb_width()); return 1; }
static int s_height(lua_State *L) { lua_pushinteger(L, fb_height()); return 1; }

static int s_clear(lua_State *L) { DRAW_GUARD(); fb_clear((uint8_t)gray_arg(L, 1, 255)); lua_pushboolean(L, 1); return 1; }
static int s_fill(lua_State *L)
{
    DRAW_GUARD();
    fb_fill_rect(mx(L, IARG(1), IARG(3)), IARG(2), IARG(3), IARG(4), (uint8_t)gray_arg(L, 5, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_invert(lua_State *L)
{
    DRAW_GUARD();
    fb_invert_rect(mx(L, IARG(1), IARG(3)), IARG(2), IARG(3), IARG(4));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_set_invert(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    bool old = p && p->invert_colors;
    if (p) p->invert_colors = lua_toboolean(L, 1);
    lua_pushboolean(L, old);
    return 1;
}
static int s_rect(lua_State *L)
{
    DRAW_GUARD();
    fb_rect(mx(L, IARG(1), IARG(3)), IARG(2), IARG(3), IARG(4), (int)luaL_optinteger(L, 5, 1), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_rrect(lua_State *L)
{
    DRAW_GUARD();
    gfx_fill_rrect(mx(L, IARG(1), IARG(3)), IARG(2), IARG(3), IARG(4), IARG(5), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_rrect_outline(lua_State *L)
{
    DRAW_GUARD();
    gfx_rrect(mx(L, IARG(1), IARG(3)), IARG(2), IARG(3), IARG(4), IARG(5), (int)luaL_optinteger(L, 6, 1),
              (uint8_t)gray_arg(L, 7, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_line(lua_State *L)
{
    DRAW_GUARD();
    gfx_line(mx(L, IARG(1), 1), IARG(2), mx(L, IARG(3), 1), IARG(4), (int)luaL_optinteger(L, 5, 1), (uint8_t)gray_arg(L, 6, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_circle(lua_State *L)
{
    DRAW_GUARD();
    int t = (int)luaL_optinteger(L, 5, 0);
    if (t > 0) fb_circle(mx(L, IARG(1), 1), IARG(2), IARG(3), t, (uint8_t)gray_arg(L, 4, 0));
    else fb_fill_circle(mx(L, IARG(1), 1), IARG(2), IARG(3), (uint8_t)gray_arg(L, 4, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_triangle(lua_State *L)
{
    DRAW_GUARD();
    gfx_fill_triangle(mx(L, IARG(1), 1), IARG(2), mx(L, IARG(3), 1), IARG(4), mx(L, IARG(5), 1), IARG(6), (uint8_t)gray_arg(L, 7, 0));
    lua_pushboolean(L, 1);
    return 1;
}
static int s_text(lua_State *L)
{
    size_t n;
    char buf[600];
    const char *s = luaL_checklstring(L, 3, &n);
    const struct gxfont *f = check_font(L, 4);
    if (!may_draw(L)) { lua_pushinteger(L, gxf_width(f, s, n)); return 1; }
    s = rtl_text(L, s, &n, buf, sizeof(buf));
    float x = (float)luaL_checknumber(L, 1);
    if (mirrored(L)) x = (float)fb_width() - x - (float)gxf_width(f, s, n);
    else x += (float)mx(L, 0, 0);
    if (f->tf) {                       /* fractional x for justified text */
        lua_pushinteger(L, (lua_Integer)ttf_draw(f->tf, x, IARG(2), s, n, (uint8_t)gray_arg(L, 5, 0)));
        return 1;
    }
    lua_pushinteger(L, gxf_text(f, (int)x, IARG(2), s, n, (uint8_t)gray_arg(L, 5, 0)));
    return 1;
}
static int s_text_ellipsis(lua_State *L)
{
    size_t n;
    char buf[600];
    const char *s = luaL_checklstring(L, 3, &n);
    const struct gxfont *f = check_font(L, 4);
    int maxw = IARG(5);
    if (!may_draw(L)) { lua_pushinteger(L, MIN(gxf_width(f, s, n), maxw)); return 1; }
    s = rtl_text(L, s, &n, buf, sizeof(buf));
    int x = mx(L, IARG(1), 0);
    if (mirrored(L)) x = x - MIN(gxf_width(f, s, n), maxw);
    lua_pushinteger(L, gxf_text_ellipsis(f, x, IARG(2), s, maxw, (uint8_t)gray_arg(L, 6, 0)));
    return 1;
}
static int s_text_wrap(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 3, &n);
    const struct gxfont *f = check_font(L, 4);
    bool draw = may_draw(L);
    int w = IARG(5);
    char *buf = NULL;
    if (mirrored(L) && shape_has_rtl(s, n) && !shape_is_rtl(s, n) && (buf = malloc(n + 4)) != NULL) s = rtl_text(L, s, &n, buf, n + 4);
    lua_pushinteger(L, gxf_text_wrap_align(f, mx(L, IARG(1), w), IARG(2), s, w, (int)luaL_optinteger(L, 6, 1000),
                                           (int)luaL_optinteger(L, 7, 0), (uint8_t)gray_arg(L, 8, 0), draw, mirrored(L)));
    free(buf);
    return 1;
}
static int s_image(lua_State *L)
{
    struct gfx_image *img = check_image(L, 1);
    DRAW_GUARD();
    int x = mx(L, IARG(2), img->w);
    if (lua_isnoneornil(L, 4)) gfx_image_draw(img, x, IARG(3));
    else gfx_image_draw_tinted(img, x, IARG(3), (uint8_t)gray_arg(L, 4, 0));
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.screen.image_round(img, x, y, size, [ring]) (0.11): the picture as a
 * disc of diameter size at (x, y) (users' pictures); the image should be
 * size x size (img:fit). ring: a black ring of that thickness. */
static int s_image_round(lua_State *L)
{
    struct gfx_image *img = check_image(L, 1);
    DRAW_GUARD();
    int d = IARG(4), x = mx(L, IARG(2), d), y = IARG(3), ring = (int)luaL_optinteger(L, 5, 0);
    users_avatar_draw(img, x + d / 2, y + d / 2, d / 2, ring);
    lua_pushboolean(L, 1);
    return 1;
}

static enum fb_refresh_kind kind_arg(lua_State *L, int i)
{
    static const char *const names[] = { "fast", "text", "full", "typing", "clean", NULL };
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
/* gx.screen.set_viewport(top, [draw_only]) -> previous top
 * Draw (and receive touches) below the first 'top' pixels of the screen:
 * coordinates start at (0, top), gx.screen.height() shrinks and nothing is
 * drawn above. Touches above it arrive with y < 0. 0 or nil = whole screen.
 * draw_only = true changes only the drawing (the UI toolkit draws the system
 * top bar that way) and keeps touch coordinates as they are. */
static int s_set_viewport(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    struct rect r;
    int prev = fb_get_viewport(&r) ? r.y : 0;
    int top = lua_isnoneornil(L, 1) ? 0 : (int)luaL_checkinteger(L, 1);
    bool draw_only = lua_toboolean(L, 2);
    fb_set_viewport(0, 0, 0, 0);                       /* the screen size, not the old viewport's */
    int sw = fb_width(), sh = fb_height();
    top = CLAMP(top, 0, sh / 2);
    if (top > 0) fb_set_viewport(0, top, sw, sh - top);
    if (!draw_only && p) p->touch_dy = top;
    lua_pushinteger(L, prev);
    return 1;
}
static int s_viewport(lua_State *L)
{
    struct rect r;
    fb_get_viewport(&r);
    lua_pushinteger(L, r.x); lua_pushinteger(L, r.y); lua_pushinteger(L, r.w); lua_pushinteger(L, r.h);
    return 4;
}
static int s_foreground(lua_State *L) { lua_pushboolean(L, proc_is_foreground(proc_of(L))); return 1; }
static int s_peek(lua_State *L) { lua_pushinteger(L, fb_peek(mx(L, IARG(1), 1), IARG(2))); return 1; }

static const luaL_Reg screen_funcs[] = {
    { "width", s_width }, { "height", s_height }, { "clear", s_clear }, { "fill", s_fill },
    { "invert", s_invert }, { "set_invert", s_set_invert }, { "rect", s_rect }, { "rrect", s_rrect }, { "rrect_outline", s_rrect_outline }, { "line", s_line },
    { "circle", s_circle }, { "triangle", s_triangle }, { "text", s_text },
    { "text_ellipsis", s_text_ellipsis }, { "text_wrap", s_text_wrap }, { "image", s_image },
    { "refresh", s_refresh }, { "refresh_sync", s_refresh_sync }, { "foreground", s_foreground }, { "image_round", s_image_round },
    { "set_viewport", s_set_viewport }, { "set_mirror", s_set_mirror }, { "set_mono", s_set_mono }, { "viewport", s_viewport },
    { "peek", s_peek }, { "capture", s_capture }, { "save", s_save }, { NULL, NULL },
};

static const luaL_Reg font_funcs[] = {
    { "get", f_get }, { "family", f_family }, { "load", f_load }, { "families", f_families }, { NULL, NULL },
};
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
    new_mt(L, FONT_MT, font_methods, f_gc);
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
