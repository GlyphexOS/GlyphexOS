/*
 * GlyphexOS - 2D graphics: proportional text, rounded shapes, images.
 */
#define LOG_TAG "gfx"
#include <glyphex/gfx.h>
#include <glyphex/shape.h>
#include <glyphex/fb.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/ttf.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ fonts */

const struct pfont *gfx_font(const char *family, int size, bool bold)
{
    const struct pfont *best = NULL;
    int best_d = 1 << 30;
    for (int i = 0; pfont_table[i]; i++) {
        const struct pfont *f = pfont_table[i];
        if ((family && strcasecmp(f->family, family)) || (bool)f->bold != bold)
            continue;
        int d = abs((int)f->size - size);
        if (d < best_d || (d == best_d && f->size < best->size)) {
            best = f;
            best_d = d;
        }
    }
    return best ? best : pfont_table[0];
}

int gfx_line_height(const struct pfont *f) { return f->ascent + f->descent; }

uint32_t utf8_next(const char **sp)
{
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t c = *s++;
    int extra = 0;
    if (c < 0x80) extra = 0;
    else if ((c & 0xE0) == 0xC0) { c &= 0x1F; extra = 1; }
    else if ((c & 0xF0) == 0xE0) { c &= 0x0F; extra = 2; }
    else if ((c & 0xF8) == 0xF0) { c &= 0x07; extra = 3; }
    else { *sp = (const char *)s; return 0xFFFD; }
    for (int i = 0; i < extra; i++) {
        if ((*s & 0xC0) != 0x80) { *sp = (const char *)s; return 0xFFFD; }
        c = (c << 6) | (*s++ & 0x3F);
    }
    *sp = (const char *)s;
    return c;
}

static const struct pglyph *find_glyph(const struct pfont *f, uint32_t code)
{
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t c = f->glyphs[mid].code;
        if (c == code) return &f->glyphs[mid];
        if (c < code) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

/* Characters the built-in bitmap fonts do not have (emoji, symbols, most
 * scripts) come from the outline fonts: Noto Sans at the same size and its
 * fallbacks (Noto Sans Symbols 2, Noto Emoji). 0.11: before, every emoji in
 * a chat or a notification was a "?". */
#define NXF 24
static struct { const struct pfont *pf; struct tfont *tf; } xf[NXF];
static int nxf;
static kmutex_t xf_lock;
static struct tfont *xfont(const struct pfont *f)
{
    kmutex_lock(&xf_lock);
    for (int i = 0; i < nxf; i++) if (xf[i].pf == f) { struct tfont *t = xf[i].tf; kmutex_unlock(&xf_lock); return t; }
    struct tface *face = ttf_face_load(f->bold ? "/usr/share/fonts/NotoSans-Bold.ttf" : "/usr/share/fonts/NotoSans-Regular.ttf", NULL, 0);
    struct tfont *tf = face ? ttf_font(face, (float)f->size, 0, f->bold ? 1 : 0) : NULL;
    if (face) ttf_face_unref(face);
    if (nxf < NXF) { xf[nxf].pf = f; xf[nxf].tf = tf; nxf++; }
    kmutex_unlock(&xf_lock);
    return tf;
}
/* NULL if the bitmap font has it (or nothing has it: then '?'), else the outline font */
static struct tfont *outline_for(const struct pfont *f, uint32_t c)
{
    if (c < 0x100 || c == 0xFFFD || find_glyph(f, c)) return NULL;
    struct tfont *tf = xfont(f);
    return tf && ttf_has_any(tf, c) ? tf : NULL;
}
static int outline_draw(int x, int y, const struct pfont *f, struct tfont *tf, const char *s, size_t n, uint8_t gray)
{
    return (int)lrintf(ttf_draw(tf, (float)x, y + (int)f->ascent - ttf_ascent(tf), s, n, gray));
}
static int outline_width(struct tfont *tf, const char *s, size_t n) { return (int)lrintf(ttf_width(tf, s, n)); }

static const struct pglyph *glyph(const struct pfont *f, uint32_t code)
{
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t c = f->glyphs[mid].code;
        if (c == code) return &f->glyphs[mid];
        if (c < code) lo = mid + 1; else hi = mid - 1;
    }
    /* Fallbacks: typographic -> ASCII, otherwise '?'. */
    if (code == 0xFFFD || code > 0xFF) {
        if (code != '?') return glyph(f, '?');
    }
    return code == '?' ? &f->glyphs[0] : glyph(f, '?');
}

static bool mono_text;
bool gfx_set_mono(bool on) { bool was = mono_text; mono_text = on; return was; }

static void draw_glyph(int px, int py, const struct pfont *f, const struct pglyph *g, uint8_t gray)
{
    if (!g->w || !g->h) return;
    const unsigned char *bits = f->bits + g->offset;
    int stride = (g->w + 1) / 2;
    int gx0 = px + g->xoff, gy0 = py + g->yoff;
    for (int y = 0; y < g->h; y++) {
        const unsigned char *row = bits + y * stride;
        for (int x = 0; x < g->w; x++) {
            unsigned a = (x & 1) ? (row[x >> 1] & 0xF) : (row[x >> 1] >> 4);
            if (!a) continue;
            if (mono_text) { if (a < 8) continue; a = 15; }
            int X = gx0 + x, Y = gy0 + y;
            if (a == 15) {
                fb_poke(X, Y, gray);
            } else {
                int bg = fb_peek(X, Y);
                fb_poke(X, Y, (uint8_t)(bg + ((int)gray - bg) * (int)a / 15));
            }
        }
    }
}

/* The next piece of s that one font draws: *tf is the outline font for it, or
 * NULL for the bitmap font. Text that needs shaping (Arabic, Hebrew, ...) is
 * one piece: its order and letter forms depend on the whole line. */
static size_t next_piece(const struct pfont *f, const char *s, const char *end, struct tfont **tf)
{
    const char *p = s;
    *tf = NULL;
    if (p >= end || !*p || *p == '\n') return 0;
    while (p < end && *p && *p != '\n') {
        const char *at = p;
        struct tfont *t = outline_for(f, utf8_next(&p));
        if (at == s) *tf = t;
        else if (t != *tf) return (size_t)(at - s);
    }
    return (size_t)(p - s);
}

static size_t line_len(const char *s, size_t n)
{
    n = strnlen(s, n);
    const char *nl = memchr(s, '\n', n);
    return nl ? (size_t)(nl - s) : n;
}

int gfx_text_n(int x, int y, const struct pfont *f, const char *s, size_t n, uint8_t gray)
{
    n = line_len(s, n);
    const char *end = s + n;
    int x0 = x;
    struct tfont *tf;
    if (shape_needed(s, n) && (tf = xfont(f)) != NULL) return outline_draw(x, y, f, tf, s, n, gray);
    for (size_t k; (k = next_piece(f, s, end, &tf)) > 0; s += k) {
        if (tf) { x += outline_draw(x, y, f, tf, s, k, gray); continue; }
        for (const char *p = s; p < s + k; ) {
            const struct pglyph *g = glyph(f, utf8_next(&p));
            draw_glyph(x, y, f, g, gray);
            x += g->advance;
        }
    }
    if (x > x0)
        fb_damage(x0 - 4, y, x - x0 + 8, gfx_line_height(f));
    return x - x0;
}

int gfx_text(int x, int y, const struct pfont *f, const char *s, uint8_t gray)
{
    return gfx_text_n(x, y, f, s, strlen(s), gray);
}

int gfx_text_width_n(const struct pfont *f, const char *s, size_t n)
{
    n = line_len(s, n);
    const char *end = s + n;
    int w = 0;
    struct tfont *tf;
    if (shape_needed(s, n) && (tf = xfont(f)) != NULL) return outline_width(tf, s, n);
    for (size_t k; (k = next_piece(f, s, end, &tf)) > 0; s += k) {
        if (tf) { w += outline_width(tf, s, k); continue; }
        for (const char *p = s; p < s + k; ) w += glyph(f, utf8_next(&p))->advance;
    }
    return w;
}

int gfx_text_width(const struct pfont *f, const char *s)
{
    return gfx_text_width_n(f, s, strlen(s));
}

size_t gfx_text_fit(const struct pfont *f, const char *s, int max_w)
{
    size_t n = line_len(s, strlen(s));
    const char *start = s, *end = s + n;
    struct tfont *tf;
    if (max_w <= 0) return 0;
    if (shape_needed(s, n) && (tf = xfont(f)) != NULL) return ttf_fit(tf, s, n, (float)max_w);
    for (size_t k; (k = next_piece(f, s, end, &tf)) > 0; s += k) {
        if (tf) {
            int w = outline_width(tf, s, k);
            if (w > max_w) return (size_t)(s - start) + ttf_fit(tf, s, k, (float)max_w);
            max_w -= w;
            continue;
        }
        for (const char *p = s; p < s + k; ) {
            const char *at = p;
            max_w -= glyph(f, utf8_next(&p))->advance;
            if (max_w < 0) return (size_t)(at - start);
        }
    }
    return n;
}

int gfx_text_ellipsis(int x, int y, const struct pfont *f, const char *s, int max_w, uint8_t gray)
{
    struct gxfont g = { .pf = f };
    return gxf_text_ellipsis(&g, x, y, s, max_w, gray);
}

int gfx_text_wrap(int x, int y, const struct pfont *f, const char *s, int max_w, int max_lines,
                  int line_gap, uint8_t gray, bool draw)
{
    struct gxfont g = { .pf = f };
    return gxf_text_wrap(&g, x, y, s, max_w, max_lines, line_gap, gray, draw);
}

/* ------------------------------------------------------------------ shapes */

static void hspan(int x0, int x1, int y, uint8_t gray)
{
    if (x1 < x0) return;
    fb_fill_rect(x0, y, x1 - x0 + 1, 1, gray);
}

void gfx_fill_rrect(int x, int y, int w, int h, int r, uint8_t gray)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { fb_fill_rect(x, y, w, h, gray); return; }
    fb_fill_rect(x, y + r, w, h - 2 * r, gray);
    for (int dy = 0; dy < r; dy++) {
        /* inset of the corner arc at this row (pixel-centre test) */
        int yy = r - dy;
        int inset = 0;
        while (inset < r && (r - inset - 0.5f) * (r - inset - 0.5f) + (yy - 0.5f) * (yy - 0.5f) > (float)r * r)
            inset++;
        hspan(x + inset, x + w - 1 - inset, y + dy, gray);
        hspan(x + inset, x + w - 1 - inset, y + h - 1 - dy, gray);
    }
    fb_damage(x, y, w, h);
}

void gfx_rrect(int x, int y, int w, int h, int r, int t, uint8_t gray)
{
    if (w <= 0 || h <= 0 || t <= 0) return;
    if (r <= 0) { fb_rect(x, y, w, h, t, gray); return; }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fb_fill_rect(x + r, y, w - 2 * r, t, gray);
    fb_fill_rect(x + r, y + h - t, w - 2 * r, t, gray);
    fb_fill_rect(x, y + r, t, h - 2 * r, gray);
    fb_fill_rect(x + w - t, y + r, t, h - 2 * r, gray);
    float ro = (float)r, ri = (float)(r - t);
    for (int dy = 0; dy < r; dy++)
        for (int dx = 0; dx < r; dx++) {
            float fx = r - dx - 0.5f, fy = r - dy - 0.5f, d2 = fx * fx + fy * fy;
            if (d2 <= ro * ro && d2 >= ri * ri) {
                fb_poke(x + dx, y + dy, gray);
                fb_poke(x + w - 1 - dx, y + dy, gray);
                fb_poke(x + dx, y + h - 1 - dy, gray);
                fb_poke(x + w - 1 - dx, y + h - 1 - dy, gray);
            }
        }
    fb_damage(x, y, w, h);
}

void gfx_line(int x0, int y0, int x1, int y1, int t, uint8_t gray)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, h = t / 2;
    int minx = MIN(x0, x1) - h, miny = MIN(y0, y1) - h;
    int maxx = MAX(x0, x1) + h, maxy = MAX(y0, y1) + h;
    for (;;) {
        for (int a = -h; a < t - h; a++)
            for (int b = -h; b < t - h; b++)
                fb_poke(x0 + a, y0 + b, gray);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    fb_damage(minx, miny, maxx - minx + 1, maxy - miny + 1);
}

void gfx_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint8_t gray)
{
    int minx = MIN(x0, MIN(x1, x2)), maxx = MAX(x0, MAX(x1, x2));
    int miny = MIN(y0, MIN(y1, y2)), maxy = MAX(y0, MAX(y1, y2));
    for (int y = miny; y <= maxy; y++)
        for (int x = minx; x <= maxx; x++) {
            int w0 = (x1 - x0) * (y - y0) - (y1 - y0) * (x - x0);
            int w1 = (x2 - x1) * (y - y1) - (y2 - y1) * (x - x1);
            int w2 = (x0 - x2) * (y - y2) - (y0 - y2) * (x - x2);
            if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0))
                fb_poke(x, y, gray);
        }
    fb_damage(minx, miny, maxx - minx + 1, maxy - miny + 1);
}

/* ------------------------------------------------------------------ images */

#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ASSERT(x) ((void)0)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow=local"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "stb_image.h"
#pragma GCC diagnostic pop

static struct gfx_image *img_alloc(int w, int h, bool alpha)
{
    struct gfx_image *img = calloc(1, sizeof(*img));
    if (!img) return NULL;
    img->w = w;
    img->h = h;
    img->gray = malloc((size_t)w * h);
    img->alpha = alpha ? malloc((size_t)w * h) : NULL;
    if (!img->gray || (alpha && !img->alpha)) {
        gfx_image_free(img);
        return NULL;
    }
    return img;
}

void gfx_image_free(struct gfx_image *img)
{
    if (!img) return;
    free(img->gray);
    free(img->alpha);
    free(img);
}

/* WebP (libwebp's decoder, BSD, third_party/libwebp) and QOI (MIT): formats stb_image does not read. */
#include "src/webp/decode.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#include "qoi.h"
#pragma GCC diagnostic pop

static struct gfx_image *from_rgba(const uint8_t *rgba, int w, int h, bool alpha)
{
    struct gfx_image *img = img_alloc(w, h, alpha);
    if (!img) return NULL;
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
        const uint8_t *p = rgba + 4 * i;
        img->gray[i] = (uint8_t)((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
        if (alpha) img->alpha[i] = p[3];
    }
    return img;
}

static struct gfx_image *decode_other(const uint8_t *d, size_t len, char *err, size_t errlen)
{
    if (len > 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) {
        WebPBitstreamFeatures ft;
        if (WebPGetFeatures(d, len, &ft) != VP8_STATUS_OK) { if (err) ksnprintf(err, errlen, "WebP: damaged file"); return NULL; }
        if ((int64_t)ft.width * ft.height > 16 * 1024 * 1024) { if (err) ksnprintf(err, errlen, "image too large (%dx%d)", ft.width, ft.height); return NULL; }
        int w, h;
        uint8_t *px = WebPDecodeRGBA(d, len, &w, &h);       /* animated WebP: the first frame */
        if (!px) { if (err) ksnprintf(err, errlen, "WebP: cannot decode"); return NULL; }
        struct gfx_image *img = from_rgba(px, w, h, ft.has_alpha);
        WebPFree(px);
        if (!img && err) ksnprintf(err, errlen, "out of memory");
        return img;
    }
    if (len > 14 && !memcmp(d, "qoif", 4)) {
        qoi_desc desc;
        uint8_t *px = qoi_decode(d, (int)len, &desc, 4);
        if (!px) { if (err) ksnprintf(err, errlen, "QOI: damaged file"); return NULL; }
        struct gfx_image *img = (int64_t)desc.width * desc.height <= 16 * 1024 * 1024
                                ? from_rgba(px, (int)desc.width, (int)desc.height, desc.channels == 4) : NULL;
        free(px);
        if (!img && err) ksnprintf(err, errlen, "image too large or out of memory");
        return img;
    }
    return NULL;
}

/* 32 megapixels: every phone photo except the special high-resolution modes. */
#define GFX_MAX_PIXELS (32 * 1024 * 1024)

/* Phones store photos lying on their side and note in the EXIF data how to
 * hold them. 1 = upright; 2..8 as in the EXIF specification. */
static int exif_orientation(const uint8_t *d, size_t len)
{
    if (len < 4 || d[0] != 0xFF || d[1] != 0xD8) return 1;
    size_t p = 2;
    while (p + 4 <= len && d[p] == 0xFF && d[p + 1] != 0xDA) {
        size_t seg = (size_t)d[p + 2] << 8 | d[p + 3];
        if (seg < 2 || p + 2 + seg > len) return 1;
        const uint8_t *e = d + p + 4;
        if (d[p + 1] == 0xE1 && seg >= 2 + 6 + 8 && !memcmp(e, "Exif\0\0", 6)) {
            const uint8_t *t = e + 6;
            size_t n = seg - 2 - 6;
            bool le = t[0] == 'I';
            #define X16(o) ((unsigned)(le ? t[o] | t[(o) + 1] << 8 : t[o] << 8 | t[(o) + 1]))
            #define X32(o) (le ? X16(o) | (uint32_t)X16((o) + 2) << 16 : (uint32_t)X16(o) << 16 | X16((o) + 2))
            uint32_t ifd = X32(4);
            if (ifd > n - 2) return 1;
            unsigned cnt = X16(ifd);
            for (unsigned i = 0; i < cnt && ifd + 2 + (i + 1) * 12 <= n; i++) {
                size_t o = ifd + 2 + i * 12;
                if (X16(o) == 0x0112) { unsigned v = X16(o + 8); return v >= 1 && v <= 8 ? (int)v : 1; }
            }
            #undef X16
            #undef X32
            return 1;
        }
        p += 2 + seg;
    }
    return 1;
}

static struct gfx_image *turn_upright(struct gfx_image *im, int o)
{
    if (!im || o <= 1 || o > 8) return im;
    int w = o >= 5 ? im->h : im->w, h = o >= 5 ? im->w : im->h;
    uint8_t *g = malloc((size_t)w * (size_t)h);
    if (!g) return im;                                       /* better sideways than not at all */
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int sx, sy;
            switch (o) {
            case 2: sx = w - 1 - x; sy = y; break;
            case 3: sx = w - 1 - x; sy = h - 1 - y; break;
            case 4: sx = x; sy = h - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = w - 1 - x; break;
            case 7: sx = h - 1 - y; sy = w - 1 - x; break;
            default: sx = h - 1 - y; sy = x; break;
            }
            g[(size_t)y * (size_t)w + (size_t)x] = im->gray[(size_t)sy * (size_t)im->w + (size_t)sx];
        }
    free(im->gray);
    im->gray = g; im->w = w; im->h = h;
    return im;
}

struct gfx_image *gfx_image_decode(const void *data, size_t len, char *err, size_t errlen)
{
    int w, h, comp;
    if (len > 12 && (!memcmp(data, "RIFF", 4) || !memcmp(data, "qoif", 4))) {
        struct gfx_image *o = decode_other(data, len, err, errlen);
        if (o) return o;
    }
    if (!stbi_info_from_memory(data, (int)len, &w, &h, &comp)) {
        if (err) ksnprintf(err, errlen, "%s", stbi_failure_reason());
        return NULL;
    }
    if ((int64_t)w * h > GFX_MAX_PIXELS) {
        if (err) ksnprintf(err, errlen, "image too large (%dx%d)", w, h);
        return NULL;
    }
    bool has_alpha = comp == 2 || comp == 4;
    unsigned char *px = stbi_load_from_memory(data, (int)len, &w, &h, &comp, has_alpha ? 2 : 1);
    if (!px) {
        if (err) ksnprintf(err, errlen, "%s", stbi_failure_reason());
        return NULL;
    }
    struct gfx_image *img = img_alloc(w, h, has_alpha);
    if (!img) {
        stbi_image_free(px);
        if (err) ksnprintf(err, errlen, "out of memory");
        return NULL;
    }
    size_t n = (size_t)w * h;
    if (has_alpha) {
        for (size_t i = 0; i < n; i++) {
            img->gray[i] = px[2 * i];
            img->alpha[i] = px[2 * i + 1];
        }
    } else {
        memcpy(img->gray, px, n);
    }
    stbi_image_free(px);
    return turn_upright(img, exif_orientation(data, len));
}

struct gfx_image *gfx_image_load(const char *path, char *err, size_t errlen)
{
    struct stat st;
    if (stat(path, &st) < 0 || st.st_size <= 0 || st.st_size > 32 * 1024 * 1024) {
        if (err) ksnprintf(err, errlen, "cannot read %s", path);
        return NULL;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (err) ksnprintf(err, errlen, "cannot open %s", path);
        return NULL;
    }
    void *buf = malloc((size_t)st.st_size);
    ssize_t got = buf ? read(fd, buf, (size_t)st.st_size) : -1;
    close(fd);
    if (got != st.st_size) {
        free(buf);
        if (err) ksnprintf(err, errlen, "read error on %s", path);
        return NULL;
    }
    struct gfx_image *img = gfx_image_decode(buf, (size_t)got, err, errlen);
    free(buf);
    return img;
}

struct gfx_image *gfx_image_scale(const struct gfx_image *src, int w, int h)
{
    if (!src || w <= 0 || h <= 0) return NULL;
    struct gfx_image *dst = img_alloc(w, h, src->alpha != NULL);
    if (!dst) return NULL;
    for (int y = 0; y < h; y++) {
        int sy0 = y * src->h / h, sy1 = (y + 1) * src->h / h;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        for (int x = 0; x < w; x++) {
            int sx0 = x * src->w / w, sx1 = (x + 1) * src->w / w;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            uint32_t sg = 0, sa = 0, wsum = 0, cnt = 0;
            for (int yy = sy0; yy < sy1; yy++)
                for (int xx = sx0; xx < sx1; xx++) {
                    size_t i = (size_t)yy * src->w + xx;
                    uint32_t a = src->alpha ? src->alpha[i] : 255;
                    sg += src->gray[i] * a;
                    wsum += a;
                    sa += a;
                    cnt++;
                }
            size_t o = (size_t)y * w + x;
            dst->gray[o] = wsum ? (uint8_t)(sg / wsum) : 255;
            if (dst->alpha) dst->alpha[o] = (uint8_t)(sa / cnt);
        }
    }
    return dst;
}

struct gfx_image *gfx_image_fit(const struct gfx_image *src, int w, int h)
{
    if (!src) return NULL;
    int tw = w, th = src->h * w / src->w;
    if (th > h) { th = h; tw = src->w * h / src->h; }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    return gfx_image_scale(src, tw, th);
}

void gfx_image_draw(const struct gfx_image *img, int x, int y)
{
    if (!img) return;
    for (int j = 0; j < img->h; j++)
        for (int i = 0; i < img->w; i++) {
            size_t k = (size_t)j * img->w + i;
            unsigned a = img->alpha ? img->alpha[k] : 255;
            if (a == 0) continue;
            if (a == 255) {
                fb_poke(x + i, y + j, img->gray[k]);
            } else {
                int bg = fb_peek(x + i, y + j);
                fb_poke(x + i, y + j, (uint8_t)(bg + ((int)img->gray[k] - bg) * (int)a / 255));
            }
        }
    fb_damage(x, y, img->w, img->h);
}

void gfx_image_draw_tinted(const struct gfx_image *img, int x, int y, uint8_t gray)
{
    if (!img) return;
    for (int j = 0; j < img->h; j++)
        for (int i = 0; i < img->w; i++) {
            size_t k = (size_t)j * img->w + i;
            /* coverage = alpha x darkness */
            unsigned a = (img->alpha ? img->alpha[k] : 255) * (255u - img->gray[k]) / 255u;
            if (a < 8) continue;
            int bg = fb_peek(x + i, y + j);
            fb_poke(x + i, y + j, (uint8_t)(bg + ((int)gray - bg) * (int)a / 255));
        }
    fb_damage(x, y, img->w, img->h);
}

int gfx_image_save_pgm(const struct gfx_image *img, const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    char hdr[32];
    int n = ksnprintf(hdr, sizeof(hdr), "P5\n%d %d\n255\n", img->w, img->h);
    bool ok = write(fd, hdr, (size_t)n) == n &&
              write(fd, img->gray, (size_t)img->w * img->h) == (ssize_t)((size_t)img->w * img->h);
    close(fd);
    return ok ? 0 : -1;
}
