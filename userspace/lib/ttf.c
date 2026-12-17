/*
 * GlyphexOS - TrueType / OpenType text (see include/glyphex/ttf.h).
 *
 * Glyph outlines come from stb_truetype (TrueType quadratic and CFF cubic
 * outlines). Every glyph is rasterised through one path: its outline is
 * transformed to device pixels (scale, optional italic shear, sub-pixel
 * shift, or a PDF text matrix) and filled with stb_truetype's exact-area
 * anti-aliasing rasteriser. Bitmaps are cached per font and sub-pixel phase.
 */
#define LOG_TAG "ttf"
#include <glyphex/ttf.h>
#include <glyphex/shape.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "ttf_internal.h"
#include "hb.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

#define SUBPX         4          /* horizontal sub-pixel phases */
#define GCACHE_SLOTS  1024       /* glyph cache entries per font (power of 2) */
#define KCACHE_SLOTS  2048       /* kerning pairs cached per face (power of 2) */
#define FACE_CACHE    16         /* unreferenced faces kept loaded */
#define ITALIC_SHEAR  0.21f

static kmutex_t lock;            /* recursive, created on first use */

static void lk(void) { kmutex_lock(&lock); }
static void ulk(void) { kmutex_unlock(&lock); }

/* ------------------------------------------------------------ faces */

struct kern_ent { uint32_t key; int16_t value; bool used; };

struct tface {
    int refs;
    uint8_t *data;
    size_t len;
    stbtt_fontinfo info;
    char name[64];
    char path[160];              /* "" for memory faces */
    int upem;
    int asc, desc, gap;          /* font units */
    int x_height;
    struct kern_ent *kern;
    hb_font_t *hb;               /* HarfBuzz view of the same data, made when needed */
    uint32_t last_use;
};

static struct tface *faces[FACE_CACHE * 2];
static uint32_t use_clock;

static struct tface *face_init(void *data, size_t len, int index, const char *name, const char *path,
                               char *err, size_t errlen)
{
    int off = stbtt_GetFontOffsetForIndex(data, index);
    if (off < 0) { ksnprintf(err, errlen, "%s: not a TrueType/OpenType font", name); return NULL; }
    struct tface *f = calloc(1, sizeof(*f));
    if (!f) { ksnprintf(err, errlen, "out of memory"); return NULL; }
    if (!stbtt_InitFont(&f->info, data, off)) {
        ksnprintf(err, errlen, "%s: unsupported or damaged font", name);
        free(f);
        return NULL;
    }
    f->data = data;
    f->len = len;
    f->refs = 1;
    ksnprintf(f->name, sizeof(f->name), "%s", name);
    ksnprintf(f->path, sizeof(f->path), "%s", path ? path : "");
    int x0, y0, x1, y1;
    f->upem = 1000;
    int head = (int)stbtt__find_table(f->info.data, (uint32_t)f->info.fontstart, "head");
    if (head) f->upem = ttUSHORT(f->info.data + head + 18);
    if (f->upem < 16) f->upem = 1000;
    stbtt_GetFontVMetrics(&f->info, &f->asc, &f->desc, &f->gap);
    if (f->asc <= 0 && f->desc == 0) { f->asc = f->upem * 8 / 10; f->desc = -f->upem / 5; }
    if (stbtt_GetCodepointBox(&f->info, 'x', &x0, &y0, &x1, &y1)) f->x_height = y1;
    else f->x_height = f->upem / 2;
    f->kern = calloc(KCACHE_SLOTS, sizeof(struct kern_ent));
    return f;
}

struct tface *ttf_face_from_memory(void *data, size_t len, int index, const char *name, char *err, size_t errlen)
{
    char e[8];
    if (!err) { err = e; errlen = sizeof(e); }
    return face_init(data, len, index, name ? name : "memory", NULL, err, errlen);
}

static void face_destroy(struct tface *f)
{
    if (f->hb) hb_font_destroy(f->hb);
    free(f->kern);
    free(f->data);
    free(f);
}

struct tface *ttf_face_load(const char *path, char *err, size_t errlen)
{
    char e[8];
    if (!err) { err = e; errlen = sizeof(e); }
    lk();
    for (unsigned i = 0; i < ARRAY_SIZE(faces); i++)
        if (faces[i] && !strcmp(faces[i]->path, path)) {
            faces[i]->refs++;
            faces[i]->last_use = ++use_clock;
            struct tface *f = faces[i];
            ulk();
            return f;
        }
    ulk();
    FILE *fp = fopen(path, "rb");
    if (!fp) { ksnprintf(err, errlen, "cannot open %s", path); return NULL; }
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *data = len > 0 && len < 64 * 1024 * 1024 ? malloc((size_t)len) : NULL;
    if (!data || fread(data, 1, (size_t)len, fp) != (size_t)len) {
        fclose(fp);
        free(data);
        ksnprintf(err, errlen, "cannot read %s", path);
        return NULL;
    }
    fclose(fp);
    const char *base = strrchr(path, '/');
    struct tface *f = face_init(data, (size_t)len, 0, base ? base + 1 : path, path, err, errlen);
    if (!f) { free(data); return NULL; }
    lk();
    f->last_use = ++use_clock;
    int slot = -1, unused = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(faces); i++) {
        if (!faces[i]) { if (slot < 0) slot = (int)i; continue; }
        if (faces[i]->refs == 0) unused++;
    }
    /* Evict the least recently used unreferenced face when the cache is full. */
    if (slot < 0 || unused > FACE_CACHE) {
        int victim = -1;
        for (unsigned i = 0; i < ARRAY_SIZE(faces); i++)
            if (faces[i] && faces[i]->refs == 0 && (victim < 0 || faces[i]->last_use < faces[victim]->last_use))
                victim = (int)i;
        if (victim >= 0) {
            face_destroy(faces[victim]);
            faces[victim] = NULL;
            if (slot < 0) slot = victim;
        }
    }
    if (slot >= 0) faces[slot] = f;
    else f->path[0] = '\0';                 /* not cached: freed at the last unref */
    ulk();
    LOGD("loaded %s (%ld bytes, %d units/em)", path, len, f->upem);
    return f;
}

void ttf_face_ref(struct tface *f) { if (f) { lk(); f->refs++; ulk(); } }

void ttf_face_unref(struct tface *f)
{
    if (!f) return;
    lk();
    f->refs--;
    bool cached = false;
    for (unsigned i = 0; i < ARRAY_SIZE(faces); i++) if (faces[i] == f) cached = true;
    bool destroy = f->refs <= 0 && !cached;
    ulk();
    if (destroy) face_destroy(f);
}

const char *ttf_face_name(const struct tface *f) { return f->name; }
bool ttf_face_has(const struct tface *f, uint32_t cp) { return stbtt_FindGlyphIndex(&f->info, (int)cp) != 0; }
int ttf_face_glyph_index(const struct tface *f, uint32_t cp) { return stbtt_FindGlyphIndex(&f->info, (int)cp); }
int ttf_face_glyph_count(const struct tface *f) { return f->info.numGlyphs; }
int ttf_face_units_per_em(const struct tface *f) { return f->upem; }
int ttf_face_glyph_advance(const struct tface *f, int g)
{
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb);
    return adv;
}

static int kern_pair(struct tface *f, int g1, int g2)
{
    if (!f->info.gpos && !f->info.kern) return 0;
    uint32_t key = (uint32_t)g1 << 16 | (uint32_t)g2;
    if (f->kern) {
        uint32_t h = (key * 2654435761u) >> (32 - 11);
        struct kern_ent *e = &f->kern[h & (KCACHE_SLOTS - 1)];
        if (e->used && e->key == key) return e->value;
        int v = stbtt_GetGlyphKernAdvance(&f->info, g1, g2);
        e->used = true; e->key = key; e->value = (int16_t)v;
        return v;
    }
    return stbtt_GetGlyphKernAdvance(&f->info, g1, g2);
}

/* ------------------------------------------------------------ rasterising */

/* Coverage bitmap of glyph g under the affine map m (font units -> device
 * pixels, y down): X = m0*x + m2*y + m4, Y = m1*x + m3*y + m5. */
static uint8_t *raster(struct tface *f, int g, const float m[6], int *ox, int *oy, int *ow, int *oh)
{
    stbtt_vertex *v = NULL;
    int n = stbtt_GetGlyphShape(&f->info, g, &v);
    *ow = *oh = 0;
    if (n <= 0) { if (v) STBTT_free(v, NULL); return NULL; }
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
#define TX(x, y) (m[0] * (x) + m[2] * (y) + m[4])
#define TY(x, y) (m[1] * (x) + m[3] * (y) + m[5])
#define ACC(x, y) do { float X_ = TX(x, y), Y_ = TY(x, y);  \
        if (X_ < minx) { minx = X_; }                          \
        if (X_ > maxx) { maxx = X_; }                          \
        if (Y_ < miny) { miny = Y_; }                          \
        if (Y_ > maxy) { maxy = Y_; } } while (0)
    for (int i = 0; i < n; i++) {
        ACC(v[i].x, v[i].y);
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic) ACC(v[i].cx, v[i].cy);
        if (v[i].type == STBTT_vcubic) ACC(v[i].cx1, v[i].cy1);
    }
    int x0 = (int)floorf(minx), y0 = (int)floorf(miny);
    int x1 = (int)ceilf(maxx) + 1, y1 = (int)ceilf(maxy) + 1;
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > 4000 || h > 4000) { STBTT_free(v, NULL); return NULL; }
    /* Device coordinates relative to (x0, y0), times K, as shorts. */
    float K = 16.0f;
    int ext = w > h ? w : h;
    if (ext * K > 30000) K = 30000.0f / (float)ext;
#define SX(x, y) (short)lrintf((TX(x, y) - x0) * K)
#define SY(x, y) (short)lrintf((TY(x, y) - y0) * K)
    for (int i = 0; i < n; i++) {
        short nx = SX(v[i].x, v[i].y), ny = SY(v[i].x, v[i].y);
        short cx = SX(v[i].cx, v[i].cy), cy = SY(v[i].cx, v[i].cy);
        short cx1 = SX(v[i].cx1, v[i].cy1), cy1 = SY(v[i].cx1, v[i].cy1);
        v[i].x = nx; v[i].y = ny; v[i].cx = cx; v[i].cy = cy; v[i].cx1 = cx1; v[i].cy1 = cy1;
    }
    uint8_t *px = calloc((size_t)w * (size_t)h, 1);
    if (px) {
        stbtt__bitmap bm = { w, h, w, px };
        stbtt_Rasterize(&bm, 0.35f, v, n, 1.0f / K, 1.0f / K, 0, 0, 0, 0, 0, NULL);
    }
    STBTT_free(v, NULL);
    *ox = x0; *oy = y0; *ow = w; *oh = h;
    return px;
#undef TX
#undef TY
#undef ACC
#undef SX
#undef SY
}

uint8_t *ttf_glyph_bitmap(struct tface *face, int glyph, const float m[6], int *x0, int *y0, int *w, int *h)
{
    return raster(face, glyph, m, x0, y0, w, h);
}

int ttf_render_glyph(struct tface *face, int glyph, const float m[6], ttf_span_fn fn, void *ctx)
{
    int x0, y0, w, h;
    uint8_t *px = raster(face, glyph, m, &x0, &y0, &w, &h);
    if (!px) return 0;
    for (int y = 0; y < h; y++) fn(ctx, x0, y0 + y, w, px + (size_t)y * (size_t)w);
    free(px);
    return 1;
}

/* ------------------------------------------------------------ fonts */

struct gent {
    uint32_t key;                /* glyph << 2 | phase, +1 so 0 means empty */
    int16_t  x0, y0;             /* bitmap origin relative to the pen / baseline */
    uint16_t w, h;
    uint8_t *bm;
};

/* Characters a font lacks come from these faces, in order: Latin, Greek,
 * Cyrillic; Arabic, Hebrew, Devanagari, Thai, CJK; symbols (arrows, stars,
 * chess, dingbats), emoji. Monochrome outlines: E Ink is gray. */
#define NFALLBACK 8
#define FB_CJK    5              /* 2.5 MB: only opened for a character that can be in it */

struct tfont {
    struct tface *face;
    float px, scale;
    unsigned synth;
    int darken;
    int asc, desc, gap, xh;
    int bold_r;                  /* synthetic bold: dilation radius in px */
    struct tfont *fallback[NFALLBACK];
    bool fallback_tried[NFALLBACK];
    struct gent *cache;
    int ncache;
    uint8_t gamma[256];
};

static const struct { const char *regular, *bold; uint32_t first, last; } fallback_path[NFALLBACK] = {
    { "/usr/share/fonts/NotoSans-Regular.ttf", "/usr/share/fonts/NotoSans-Bold.ttf", 0, 0x1FFFF },
    { "/usr/share/fonts/NotoSansArabicUI-Regular.ttf", "/usr/share/fonts/NotoSansArabicUI-Bold.ttf", 0x600, 0xFEFF },
    { "/usr/share/fonts/NotoSansHebrew-Regular.ttf", "/usr/share/fonts/NotoSansHebrew-Bold.ttf", 0x591, 0xFB4F },
    { "/usr/share/fonts/NotoSansDevanagariUI-Regular.ttf", "/usr/share/fonts/NotoSansDevanagariUI-Bold.ttf", 0x900, 0xA8FF },
    { "/usr/share/fonts/NotoSansThai-Regular.ttf", "/usr/share/fonts/NotoSansThai-Bold.ttf", 0xE00, 0xE7F },
    { "/usr/share/fonts/NotoSansCJK-Subset.otf", NULL, 0x2E80, 0xFFEF },
    { "/usr/share/fonts/NotoSansSymbols2-Regular.ttf", NULL, 0x2000, 0x1FFFF },
    { "/usr/share/fonts/NotoEmoji-Regular.ttf", NULL, 0x2000, 0x1FFFF },
};
static struct tface *fallback_face[NFALLBACK][2];
static volatile bool fallback_tried[NFALLBACK][2], fallback_ready[NFALLBACK][2];

static struct tface *get_fallback(int i, int bold)
{
    lk();
    bool tried = fallback_tried[i][bold];
    fallback_tried[i][bold] = true;
    ulk();
    if (!tried) {
        const char *path = bold ? fallback_path[i].bold : fallback_path[i].regular;
        fallback_face[i][bold] = ttf_face_load(path, NULL, 0);
        if (!fallback_face[i][bold]) LOGW("fallback font %s not found", path);
        fallback_ready[i][bold] = true;
    }
    return fallback_ready[i][bold] ? fallback_face[i][bold] : NULL;
}

struct tfont *ttf_font(struct tface *face, float px, unsigned synth, int darken)
{
    if (!face || px < 1) return NULL;
    struct tfont *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->cache = calloc(GCACHE_SLOTS, sizeof(struct gent));
    if (!f->cache) { free(f); return NULL; }
    ttf_face_ref(face);
    f->face = face;
    f->px = px;
    f->scale = px / (float)face->upem;
    f->synth = synth;
    f->darken = darken < 0 ? 0 : darken > 4 ? 4 : darken;
    f->asc = (int)lrintf(face->asc * f->scale);
    f->desc = (int)lrintf(-face->desc * f->scale);
    f->gap = (int)lrintf(face->gap * f->scale);
    f->xh = (int)lrintf(face->x_height * f->scale);
    if (synth & TTF_SYNTH_BOLD) f->bold_r = px >= 28 ? (int)lrintf(px / 28.0f) : 1;
    float g = 1.0f + 0.22f * (float)f->darken;
    for (int i = 0; i < 256; i++) f->gamma[i] = (uint8_t)lrintf(255.0f * powf(i / 255.0f, 1.0f / g));
    return f;
}

static void cache_clear(struct tfont *f)
{
    for (int i = 0; i < GCACHE_SLOTS; i++) {
        free(f->cache[i].bm);
        f->cache[i] = (struct gent){ 0 };
    }
    f->ncache = 0;
}

void ttf_font_free(struct tfont *f)
{
    if (!f) return;
    lk();
    shape_forget(f);
    ulk();
    for (int i = 0; i < NFALLBACK; i++) if (f->fallback[i]) ttf_font_free(f->fallback[i]);
    cache_clear(f);
    free(f->cache);
    ttf_face_unref(f->face);
    free(f);
}

float ttf_px(const struct tfont *f) { return f->px; }
bool ttf_has(const struct tfont *f, uint32_t cp) { return stbtt_FindGlyphIndex(&f->face->info, (int)cp) != 0; }
int ttf_ascent(const struct tfont *f) { return f->asc; }
int ttf_descent(const struct tfont *f) { return f->desc; }
int ttf_line_gap(const struct tfont *f) { return f->gap; }
int ttf_x_height(const struct tfont *f) { return f->xh; }

/* A face is bold when its own name or the font's options say so: its fallbacks
 * then use their bold style (a bold title with an Arabic word in it). */
static bool wants_bold(const struct tfont *f)
{
    return (f->synth & TTF_SYNTH_BOLD) || strstr(f->face->path, "-Bold") || strstr(f->face->path, "Bold.");
}

static struct tfont *fallback_of(struct tfont *f, int i)
{
    if (!f->fallback_tried[i]) {
        int bold = fallback_path[i].bold && wants_bold(f);
        struct tface *fb = get_fallback(i, bold);
        if (!fb && !fallback_ready[i][bold]) return NULL;    /* another task is loading it: next time */
        f->fallback_tried[i] = true;
        unsigned synth = f->synth & ~(unsigned)TTF_SYNTH_BOLD;
        if (!fallback_path[i].bold && wants_bold(f) && i == FB_CJK) synth |= TTF_SYNTH_BOLD;
        if (fb && fb != f->face) f->fallback[i] = ttf_font(fb, f->px, synth, f->darken);
    }
    return f->fallback[i];
}

/* Zero-width parts of emoji sequences: variation selectors, skin-tone
 * modifiers (a gray swatch next to the emoji otherwise), tag characters,
 * the combining keycap. The emoji in a ZWJ sequence are drawn one by one. */
static bool emoji_invisible(uint32_t cp)
{
    return (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0x1F3FB && cp <= 0x1F3FF) ||
           (cp >= 0xE0020 && cp <= 0xE007F) || cp == 0x20E3 || (cp >= 0xE0100 && cp <= 0xE01EF);
}

/* Font (this one or its fallback) and glyph for a code point. */
static struct tfont *resolve(struct tfont *f, uint32_t cp, int *g)
{
    if (cp == 0xAD || cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFEFF || emoji_invisible(cp)) { *g = -1; return f; }
    if (cp == 0xA0 || cp == 0x202F) cp = ' ';
    int gi = stbtt_FindGlyphIndex(&f->face->info, (int)cp);
    if (gi) { *g = gi; return f; }
    for (int i = 0; i < NFALLBACK; i++) {
        if (cp < fallback_path[i].first || cp > fallback_path[i].last) continue;
        struct tfont *fb = fallback_of(f, i);
        if (!fb) continue;
        gi = stbtt_FindGlyphIndex(&fb->face->info, (int)cp);
        if (gi) { *g = gi; return fb; }
    }
    *g = 0;                      /* .notdef */
    return f;
}

/* Can this font or one of its fallbacks show the code point (or is it an
 * invisible one, like a variation selector)? For the bitmap UI fonts, which
 * borrow emoji and symbols from here (gfx.c). */
bool ttf_has_any(struct tfont *f, uint32_t cp)
{
    if (!f) return false;
    lk();
    int g;
    resolve(f, cp, &g);
    ulk();
    return g != 0;
}

static float advance(struct tfont *f, int g)
{
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&f->face->info, g, &adv, &lsb);
    return adv * f->scale + (float)f->bold_r;
}

static struct gent *glyph(struct tfont *f, int g, int phase)
{
    uint32_t key = ((uint32_t)g << 2 | (uint32_t)phase) + 1;
    uint32_t h = (key * 2654435761u) >> 22;
    for (int probe = 0; probe < 8; probe++) {
        struct gent *e = &f->cache[(h + (uint32_t)probe) & (GCACHE_SLOTS - 1)];
        if (e->key == key) return e;
        if (!e->key) {
            if (f->ncache > GCACHE_SLOTS * 3 / 4) { cache_clear(f); return glyph(f, g, phase); }
            float sh = (f->synth & TTF_SYNTH_ITALIC) ? ITALIC_SHEAR : 0;
            float m[6] = { f->scale, 0, sh * f->scale, -f->scale, (float)phase / SUBPX, 0 };
            int x0 = 0, y0 = 0, w = 0, hh = 0;
            uint8_t *bm = raster(f->face, g, m, &x0, &y0, &w, &hh);
            if (bm && f->bold_r) {                 /* dilate: max over a (2r+1) x (r+1) window */
                int r = f->bold_r, nw = w + r, nh = hh;
                uint8_t *nb = calloc((size_t)nw * (size_t)nh, 1);
                if (nb) {
                    for (int y = 0; y < hh; y++)
                        for (int x = 0; x < w; x++) {
                            uint8_t v = bm[y * w + x];
                            if (!v) continue;
                            for (int d = 0; d <= r; d++)
                                if (nb[y * nw + x + d] < v) nb[y * nw + x + d] = v;
                        }
                    free(bm);
                    bm = nb; w = nw;
                }
            }
            if (bm && f->darken)
                for (int i = 0; i < w * hh; i++) bm[i] = f->gamma[bm[i]];
            e->key = key;
            e->x0 = (int16_t)x0; e->y0 = (int16_t)y0;
            e->w = (uint16_t)w; e->h = (uint16_t)hh;
            e->bm = bm;
            f->ncache++;
            return e;
        }
    }
    cache_clear(f);
    return glyph(f, g, phase);
}

static void blit(const struct gent *e, int x, int y, uint8_t gray)
{
    if (!e->bm) return;
    for (int r = 0; r < e->h; r++) {
        const uint8_t *row = e->bm + (size_t)r * e->w;
        int Y = y + e->y0 + r;
        for (int c = 0; c < e->w; c++) {
            unsigned a = row[c];
            if (a < 8) continue;
            int X = x + e->x0 + c;
            if (a >= 248) fb_poke(X, Y, gray);
            else {
                int bg = fb_peek(X, Y);
                fb_poke(X, Y, (uint8_t)(bg + ((int)gray - bg) * (int)a / 255));
            }
        }
    }
}

/* ---- what shape.c needs (the lock is held) */
hb_font_t *tfont_hb(struct tfont *f)
{
    struct tface *fc = f->face;
    if (!fc->hb) {
        hb_blob_t *b = hb_blob_create((const char *)fc->data, (unsigned)fc->len, HB_MEMORY_MODE_READONLY, NULL, NULL);
        hb_face_t *face = hb_face_create(b, 0);
        hb_blob_destroy(b);
        fc->hb = hb_font_create(face);
        hb_face_destroy(face);
        if (fc->hb) hb_font_set_scale(fc->hb, fc->upem, fc->upem);
    }
    return fc->hb;
}
float tfont_scale(const struct tfont *f) { return f->scale; }
float tfont_bold_extra(const struct tfont *f) { return (float)f->bold_r; }
struct tfont *tfont_for(struct tfont *f, uint32_t cp) { int g; return resolve(f, cp, &g); }

float ttf_width(struct tfont *f, const char *s, size_t n)
{
    if (!f) return 0;
    if (shape_needed(s, n)) {
        lk();
        const struct shaped *r = shape_line(f, s, n);
        float w = r ? r->width : 0;
        ulk();
        return w;
    }
    const char *end = s + n;
    float w = 0;
    int prev = -1;
    struct tfont *prevf = NULL;
    lk();
    while (s < end && *s) {
        uint32_t cp = utf8_next(&s);
        if (cp == '\n') break;
        int g;
        struct tfont *u = resolve(f, cp, &g);
        if (g < 0) continue;
        if (prevf == u && prev > 0) w += kern_pair(u->face, prev, g) * u->scale;
        w += advance(u, g);
        prev = g; prevf = u;
    }
    ulk();
    return w;
}

float ttf_draw(struct tfont *f, float x, int y, const char *s, size_t n, uint8_t gray)
{
    if (!f) return 0;
    if (shape_needed(s, n)) {
        lk();
        const struct shaped *r = shape_line(f, s, n);
        for (int i = 0; r && i < r->n; i++) {
            const struct shaped_glyph *g = &r->g[i];
            if (g->glyph < 0) continue;
            float px = x + g->x, fl = floorf(px);
            int phase = (int)((px - fl) * SUBPX) & (SUBPX - 1);
            blit(glyph(g->font, g->glyph, phase), (int)fl, y + f->asc - (int)lrintf(g->y), gray);
        }
        float w = r ? r->width : 0;
        ulk();
        /* marks reach above and below the line */
        if (w > 0) fb_damage((int)x - 6, y - f->asc / 2, (int)w + 16, f->asc + f->desc + f->asc);
        return w;
    }
    const char *end = s + n;
    float pen = x;
    int prev = -1;
    struct tfont *prevf = NULL;
    int base = y + f->asc;
    lk();
    while (s < end && *s) {
        uint32_t cp = utf8_next(&s);
        if (cp == '\n') break;
        int g;
        struct tfont *u = resolve(f, cp, &g);
        if (g < 0) continue;
        if (prevf == u && prev > 0) pen += kern_pair(u->face, prev, g) * u->scale;
        if (cp != ' ') {
            float fl = floorf(pen);
            int phase = (int)((pen - fl) * SUBPX) & (SUBPX - 1);
            blit(glyph(u, g, phase), (int)fl, base, gray);
        }
        pen += advance(u, g);
        prev = g; prevf = u;
    }
    ulk();
    if (pen > x) fb_damage((int)x - 4, y - f->asc / 3, (int)(pen - x) + 12, f->asc + f->desc + f->asc / 2);
    return pen - x;
}

/* How much of a shaped line fits, in reading order: the widths of its
 * clusters are added from the start of the text. */
static size_t shaped_fit(struct tfont *f, const char *s, size_t n, float max_w)
{
    size_t fit = 0;
    lk();
    const struct shaped *r = shape_line(f, s, n);
    if (!r) { ulk(); return n; }
    n = strnlen(s, n);
    if (r->width <= max_w) { ulk(); return n; }
    float *w = calloc(n + 1, sizeof(float));
    uint8_t *start = calloc(n + 1, 1);
    if (w && start) {
        for (int i = 0; i < r->n; i++) if (r->g[i].cluster < n) { w[r->g[i].cluster] += r->g[i].advance; start[r->g[i].cluster] = 1; }
        float sum = 0;
        for (size_t i = 0; i <= n; i++) {
            if (i == n || start[i]) { if (sum <= max_w) fit = i; else break; }
            if (i < n) sum += w[i];
        }
    }
    free(w);
    free(start);
    ulk();
    return fit;
}

size_t ttf_fit(struct tfont *f, const char *s, size_t n, float max_w)
{
    if (shape_needed(s, n)) return shaped_fit(f, s, n, max_w);
    const char *start = s, *end = s + n;
    float w = 0;
    int prev = -1;
    struct tfont *prevf = NULL;
    lk();
    while (s < end && *s) {
        const char *at = s;
        uint32_t cp = utf8_next(&s);
        int g;
        struct tfont *u = resolve(f, cp, &g);
        if (g < 0) continue;
        float a = advance(u, g);
        if (prevf == u && prev > 0) a += kern_pair(u->face, prev, g) * u->scale;
        if (w + a > max_w) { s = at; break; }
        w += a;
        prev = g; prevf = u;
    }
    ulk();
    return (size_t)(s - start);
}

/* ------------------------------------------------------------ registry */

#define MAX_FAMILIES 96
static struct ttf_family fams[MAX_FAMILIES];
static int nfams = -1;

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* Read family name, weight and italic flag from the name and OS/2 tables
 * without loading the whole file. */
static bool probe(const char *path, char *family, size_t fn, int *weight, bool *italic)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint8_t hdr[12 + 16 * 40];
    size_t got = fread(hdr, 1, sizeof(hdr), fp);
    bool ok = false;
    uint32_t base = 0;
    if (got >= 12 && !memcmp(hdr, "ttcf", 4)) {               /* collection: first face */
        base = be32(hdr + 12);
        fseek(fp, (long)base, SEEK_SET);
        got = fread(hdr, 1, sizeof(hdr), fp);
    }
    if (got < 12) goto out;
    int ntab = be16(hdr + 4);
    uint32_t name_off = 0, name_len = 0, os2_off = 0;
    for (int i = 0; i < ntab && 12 + 16 * (size_t)(i + 1) <= got; i++) {
        const uint8_t *t = hdr + 12 + 16 * i;
        if (!memcmp(t, "name", 4)) { name_off = be32(t + 8); name_len = be32(t + 12); }
        if (!memcmp(t, "OS/2", 4)) os2_off = be32(t + 8);
    }
    *weight = 400;
    *italic = false;
    if (os2_off) {
        uint8_t os2[64];
        fseek(fp, (long)os2_off, SEEK_SET);
        if (fread(os2, 1, sizeof(os2), fp) == sizeof(os2)) {
            *weight = be16(os2 + 4);
            uint16_t sel = be16(os2 + 62);
            *italic = (sel & 1) != 0;
            if (sel & 0x20) { if (*weight < 600) *weight = 700; }
        }
    }
    if (!name_off || name_len < 6 || name_len > 256 * 1024) goto out;
    uint8_t *nt = malloc(name_len);
    if (!nt) goto out;
    fseek(fp, (long)name_off, SEEK_SET);
    if (fread(nt, 1, name_len, fp) == name_len) {
        int cnt = be16(nt + 2), so = be16(nt + 4);
        int best = -1, best_rank = 99;
        for (int i = 0; i < cnt && 6 + 12 * (uint32_t)(i + 1) <= name_len; i++) {
            const uint8_t *r = nt + 6 + 12 * i;
            int pid = be16(r), eid = be16(r + 2), lang = be16(r + 4), nid = be16(r + 6);
            if (nid != 1 && nid != 16) continue;
            int rank = (nid == 16 ? 0 : 2) + (pid == 3 && (lang == 0x409) ? 0 : 1);
            if (pid == 3 && eid != 1 && eid != 0) continue;
            if (pid != 3 && pid != 1) continue;
            if (rank < best_rank) { best_rank = rank; best = i; }
        }
        if (best >= 0) {
            const uint8_t *r = nt + 6 + 12 * best;
            int pid = be16(r), len = be16(r + 8), off = be16(r + 10);
            if ((uint32_t)(so + off + len) <= name_len) {
                const uint8_t *s = nt + so + off;
                size_t o = 0;
                if (pid == 3) {
                    for (int k = 0; k + 1 < len && o + 1 < fn; k += 2) {
                        uint16_t c = be16(s + k);
                        family[o++] = c < 128 ? (char)c : '?';
                    }
                } else {
                    for (int k = 0; k < len && o + 1 < fn; k++) family[o++] = (char)s[k];
                }
                family[o] = 0;
                ok = o > 0;
            }
        }
    }
    free(nt);
out:
    fclose(fp);
    return ok;
}

static void scan_fonts(const char *dir, bool user)
{
    vfs_dir_t *d;
    if (vfs_opendir(dir, &d) < 0) return;
    struct vfs_dirent de;
    while (vfs_readdir(d, &de) > 0) {
        size_t l = strlen(de.name);
        if (l < 5 || (strcasecmp(de.name + l - 4, ".ttf") && strcasecmp(de.name + l - 4, ".otf") &&
                      strcasecmp(de.name + l - 4, ".ttc")))
            continue;
        char path[160], family[48];
        ksnprintf(path, sizeof(path), "%s/%s", dir, de.name);
        int weight;
        bool italic;
        if (!probe(path, family, sizeof(family), &weight, &italic)) {
            LOGW("font %s: no usable name table, skipped", path);
            continue;
        }
        /* Variable/extra weights (Light, Medium, Black...) are separate faces;
         * only regular (<=500) and bold (600..800) styles are indexed. */
        if (weight > 800 || (weight < 350 && weight != 0)) continue;
        int style = (weight >= 600 ? 1 : 0) + (italic ? 2 : 0);
        struct ttf_family *fam = NULL;
        for (int i = 0; i < nfams; i++)
            if (!strcasecmp(fams[i].name, family)) fam = &fams[i];
        if (!fam) {
            if (nfams >= MAX_FAMILIES) continue;
            fam = &fams[nfams++];
            memset(fam, 0, sizeof(*fam));
            ksnprintf(fam->name, sizeof(fam->name), "%s", family);
            fam->user = user;
        }
        if (!fam->path[style][0]) ksnprintf(fam->path[style], sizeof(fam->path[style]), "%s", path);
    }
    vfs_closedir(d);
}

static int by_fam(const void *a, const void *b)
{
    return strcasecmp(((const struct ttf_family *)a)->name, ((const struct ttf_family *)b)->name);
}

int ttf_registry_scan(void)
{
    lk();
    nfams = 0;
    scan_fonts("/usr/share/fonts", false);
    char uf[96];
    ksnprintf(uf, sizeof(uf), "%s/Fonts", gx_home());
    scan_fonts(uf, true);
    /* A family needs a regular face (or at least something to synthesise from). */
    for (int i = 0; i < nfams; i++) {
        struct ttf_family *f = &fams[i];
        if (!f->path[0][0]) {
            for (int s = 1; s < 4; s++)
                if (f->path[s][0]) { memcpy(f->path[0], f->path[s], sizeof(f->path[0])); break; }
        }
    }
    qsort(fams, (size_t)nfams, sizeof(fams[0]), by_fam);
    int n = nfams;
    ulk();
    LOGI("font registry: %d families", n);
    return n;
}

int ttf_registry_count(void) { if (nfams < 0) ttf_registry_scan(); return nfams; }
const struct ttf_family *ttf_registry_at(int i)
{
    if (nfams < 0) ttf_registry_scan();
    return i >= 0 && i < nfams ? &fams[i] : NULL;
}
const struct ttf_family *ttf_registry_find(const char *name)
{
    if (nfams < 0) ttf_registry_scan();
    for (int i = 0; i < nfams; i++)
        if (!strcasecmp(fams[i].name, name)) return &fams[i];
    return NULL;
}

struct tfont *ttf_family_font(const char *family, float px, bool bold, bool italic, int darken)
{
    const struct ttf_family *fam = ttf_registry_find(family);
    if (!fam) return NULL;
    int want = (bold ? 1 : 0) + (italic ? 2 : 0);
    unsigned synth = 0;
    const char *path = fam->path[want];
    if (!path[0]) {
        /* bold italic -> italic + synthetic bold, or bold + synthetic italic */
        if (want == 3 && fam->path[2][0]) { path = fam->path[2]; synth = TTF_SYNTH_BOLD; }
        else if (want == 3 && fam->path[1][0]) { path = fam->path[1]; synth = TTF_SYNTH_ITALIC; }
        else { path = fam->path[0]; synth = (bold ? TTF_SYNTH_BOLD : 0) | (italic ? TTF_SYNTH_ITALIC : 0); }
    }
    struct tface *face = ttf_face_load(path, NULL, 0);
    if (!face) return NULL;
    struct tfont *f = ttf_font(face, px, synth, darken);
    ttf_face_unref(face);
    return f;
}

/* ------------------------------------------------------------ common interface */

int gxf_height(const struct gxfont *f)
{
    return f->tf ? f->tf->asc + f->tf->desc : gfx_line_height(f->pf);
}
int gxf_ascent(const struct gxfont *f) { return f->tf ? f->tf->asc : f->pf->ascent; }
int gxf_size(const struct gxfont *f) { return f->tf ? (int)lrintf(f->tf->px) : f->pf->size; }
int gxf_width(const struct gxfont *f, const char *s, size_t n)
{
    return f->tf ? (int)lrintf(ttf_width(f->tf, s, n)) : gfx_text_width_n(f->pf, s, n);
}
size_t gxf_fit(const struct gxfont *f, const char *s, int max_w)
{
    return f->tf ? ttf_fit(f->tf, s, strlen(s), (float)max_w) : gfx_text_fit(f->pf, s, max_w);
}
int gxf_text(const struct gxfont *f, int x, int y, const char *s, size_t n, uint8_t gray)
{
    return f->tf ? (int)lrintf(ttf_draw(f->tf, (float)x, y, s, n, gray)) : gfx_text_n(x, y, f->pf, s, n, gray);
}

int gxf_text_ellipsis(const struct gxfont *f, int x, int y, const char *s, int max_w, uint8_t gray)
{
    static const char ell[] = "\xE2\x80\xA6";       /* U+2026 */
    size_t n = strcspn(s, "\n");
    if (gxf_width(f, s, n) <= max_w) return gxf_text(f, x, y, s, n, gray);
    size_t fit = gxf_fit(f, s, max_w - gxf_width(f, ell, 3));
    while (fit > 0 && s[fit - 1] == ' ') fit--;
    char tmp[512];
    if (fit > sizeof(tmp) - 4) fit = sizeof(tmp) - 4;
    memcpy(tmp, s, fit);                             /* one string: the dots belong at the end in reading order */
    memcpy(tmp + fit, ell, 4);
    return gxf_text(f, x, y, tmp, fit + 3, gray);
}

/* Where to end a line of which 'fit' bytes fit: after the last space, or
 * between two CJK characters (written without spaces). 0 < result <= fit,
 * except when not even one character fits. */
static bool cjk(uint32_t c)
{
    return (c >= 0x2E80 && c < 0xAC00 && c != 0x3001 && c != 0x3002 && c != 0x300D && c != 0x300F) ||
           (c >= 0xE00 && c < 0xE80) || (c >= 0xF900 && c < 0xFB00);
}
size_t gxf_break(const char *s, size_t fit, size_t avail)
{
    if (fit >= avail) return avail;
    size_t cut = 0;
    uint32_t prev = 0;
    for (const char *p = s; p <= s + fit; ) {
        size_t at = (size_t)(p - s);
        const char *q = p;
        uint32_t c = utf8_next(&q);
        if (at && (c == ' ' || (cjk(c) && prev != 0x300C && prev != 0x300E) || cjk(prev))) {
            uint32_t mark = c;
            bool combining = (mark >= 0xE31 && mark < 0xE3B) || (mark >= 0xE47 && mark < 0xE4F) || mark == 0x3001 || mark == 0x3002 ||
                             mark == 0x300D || mark == 0x300F;
            if (!combining) cut = at;
        }
        prev = c;
        if (q <= p) break;
        p = q;
    }
    if (cut) return cut;
    if (fit) return fit;
    const char *q = s;                        /* too narrow for anything: one character */
    utf8_next(&q);
    return MIN((size_t)(q - s), avail);
}

/* Draw one line of a right-to-left paragraph even if this line happens to
 * start with a Latin word or a number. */
static int draw_line(const struct gxfont *f, int x, int y, const char *s, size_t n, int max_w, bool rtl, bool right, uint8_t gray)
{
    char tmp[1024];
    if (rtl && !shape_is_rtl(s, n) && n + 4 < sizeof(tmp)) {
        memcpy(tmp, "\xE2\x80\x8F", 3);
        memcpy(tmp + 3, s, n);
        tmp[n + 3] = 0;
        s = tmp;
        n += 3;
    }
    if (right || rtl) x += max_w - MIN(max_w, gxf_width(f, s, n));
    return gxf_text(f, x, y, s, n, gray);
}

int gxf_text_wrap_align(const struct gxfont *f, int x, int y, const char *s, int max_w, int max_lines,
                        int line_gap, uint8_t gray, bool draw, bool right)
{
    int lh = gxf_height(f) + line_gap, lines = 0;
    const char *para = s;
    bool rtl = shape_is_rtl(s, strcspn(s, "\n"));
    while (*s && lines < max_lines) {
        while (*s == ' ') s++;
        if (!*s) break;
        size_t avail = strcspn(s, "\n");
        if (s != para && s[-1] == '\n') { para = s; rtl = shape_is_rtl(s, avail); }
        size_t cut = avail ? gxf_break(s, MIN(gxf_fit(f, s, max_w), avail), avail) : 0;
        const char *rest = s + cut;
        while (*rest == ' ' || *rest == '\n') rest++;
        bool last = lines == max_lines - 1 && *rest;
        if (draw && cut) {
            if (last) {
                static const char ell[] = "\xE2\x80\xA6";
                char tmp[1024];
                size_t n = MIN(avail, sizeof(tmp) - 4);
                memcpy(tmp, s, n);
                tmp[n] = 0;
                if (gxf_width(f, tmp, n) > max_w) {
                    n = gxf_fit(f, tmp, max_w - gxf_width(f, ell, 3));
                    while (n && tmp[n - 1] == ' ') n--;
                    memcpy(tmp + n, ell, 4);
                    n += 3;
                }
                draw_line(f, x, y + lines * lh, tmp, n, max_w, rtl, right, gray);
            } else {
                draw_line(f, x, y + lines * lh, s, cut, max_w, rtl, right, gray);
            }
        }
        lines++;
        s += cut;
        if (*s == '\n') s++;
    }
    return lines;
}

int gxf_text_wrap(const struct gxfont *f, int x, int y, const char *s, int max_w, int max_lines,
                  int line_gap, uint8_t gray, bool draw)
{
    return gxf_text_wrap_align(f, x, y, s, max_w, max_lines, line_gap, gray, draw, false);
}
