/*
 * GlyphexOS - PDF rendering: rasteriser, content stream interpreter, pages,
 * text extraction, and the doc engine glue (doc_pdf_ops). See pdf.h.
 */
#define LOG_TAG "pdf"
#include "pdf.h"
#include "../doc_internal.h"
#include <glyphex/ttf.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <glyphex/kernel.h>

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------ canvas & rasteriser */

struct canvas { uint8_t *px; int w, h; };

struct path {
    float *pt;               /* x, y pairs in device space */
    int *start;              /* index of each contour's first point */
    int npt, cap, nsub, subcap;
    float cx, cy;            /* current point (device) */
    float sx, sy;            /* subpath start */
};

static void path_reset(struct path *p) { p->npt = 0; p->nsub = 0; }

static void path_pt(struct path *p, float x, float y)
{
    if (p->npt == p->cap) {
        int nc = p->cap ? p->cap * 2 : 256;
        float *n = realloc(p->pt, sizeof(float) * 2 * (size_t)nc);
        if (!n) return;
        p->pt = n; p->cap = nc;
    }
    p->pt[2 * p->npt] = x; p->pt[2 * p->npt + 1] = y;
    p->npt++;
    p->cx = x; p->cy = y;
}

static void path_move(struct path *p, float x, float y)
{
    if (p->nsub == p->subcap) {
        int nc = p->subcap ? p->subcap * 2 : 32;
        int *n = realloc(p->start, sizeof(int) * (size_t)nc);
        if (!n) return;
        p->start = n; p->subcap = nc;
    }
    /* drop an empty previous contour */
    if (p->nsub && p->start[p->nsub - 1] == p->npt) p->nsub--;
    p->start[p->nsub++] = p->npt;
    path_pt(p, x, y);
    p->sx = x; p->sy = y;
}

static void path_line(struct path *p, float x, float y)
{
    if (!p->nsub) path_move(p, p->cx, p->cy);
    path_pt(p, x, y);
}

static void path_curve(struct path *p, float x1, float y1, float x2, float y2, float x3, float y3)
{
    if (!p->nsub) path_move(p, p->cx, p->cy);
    float x0 = p->cx, y0 = p->cy;
    float d = fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1) + fabsf(x3 - x2) + fabsf(y3 - y2);
    int n = (int)(sqrtf(d) * 1.2f) + 2;
    if (n > 64) n = 64;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, e = t * t * t;
        path_pt(p, a * x0 + b * x1 + c * x2 + e * x3, a * y0 + b * y1 + c * y2 + e * y3);
    }
}

static void path_close(struct path *p)
{
    if (p->nsub && p->npt > p->start[p->nsub - 1]) { path_pt(p, p->sx, p->sy); }
}

struct clip { float x0, y0, x1, y1; };

/* Accumulation rasteriser (signed area / coverage, as in font-rs): exact
 * anti-aliased coverage of non-overlapping polygons; overlaps saturate,
 * which approximates the non-zero rule. */
struct acc { float *a; int w, h, x0, y0; };

static void acc_line(struct acc *r, float px0, float py0, float px1, float py1)
{
    px0 -= (float)r->x0; px1 -= (float)r->x0; py0 -= (float)r->y0; py1 -= (float)r->y0;
    if (fabsf(py0 - py1) < 1e-6f) return;
    float dir = 1;
    if (py0 > py1) { float t = px0; px0 = px1; px1 = t; t = py0; py0 = py1; py1 = t; dir = -1; }
    float wmax = (float)r->w;
    float dxdy = (px1 - px0) / (py1 - py0);
    float x = px0;
    if (py0 < 0) { x -= py0 * dxdy; py0 = 0; }
    int y0 = (int)py0, yend = (int)ceilf(py1);
    if (yend > r->h) yend = r->h;
    int stride = r->w + 2;
    for (int y = y0; y < yend; y++) {
        float *row = r->a + (size_t)y * (size_t)stride;
        float dy = fminf((float)(y + 1), py1) - fmaxf((float)y, py0);
        float xnext = x + dxdy * dy;
        float d = dy * dir;
        float xa = x < xnext ? x : xnext, xb = x < xnext ? xnext : x;
        if (xa < 0) xa = 0;
        if (xb < 0) xb = 0;
        if (xa > wmax) xa = wmax;
        if (xb > wmax) xb = wmax;
        float x0f = floorf(xa);
        int x0i = (int)x0f;
        float x1c = ceilf(xb);
        int x1i = (int)x1c;
        if (x1i <= x0i + 1) {
            float xmf = 0.5f * (xa + xb) - x0f;
            row[x0i] += d - d * xmf;
            row[x0i + 1] += d * xmf;
        } else {
            float s = 1.0f / (xb - xa);
            float xf0 = xa - x0f;
            float a0 = 0.5f * s * (1 - xf0) * (1 - xf0);
            float xf1 = xb - x1c + 1;
            float am = 0.5f * s * xf1 * xf1;
            row[x0i] += d * a0;
            if (x1i == x0i + 2) {
                row[x0i + 1] += d * (1 - a0 - am);
            } else {
                float a1 = s * (1.5f - xf0);
                row[x0i + 1] += d * (a1 - a0);
                for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += d * s;
                float a2 = a1 + (float)(x1i - x0i - 3) * s;
                row[x1i - 1] += d * (1 - a2 - am);
            }
            row[x1i] += d * am;
        }
        x = xnext;
    }
}

static void blend_span(struct canvas *c, int x, int y, int n, const float *cov, uint8_t gray, float alpha)
{
    uint8_t *p = c->px + (size_t)y * (size_t)c->w + x;
    for (int i = 0; i < n; i++) {
        float a = cov[i] * alpha;
        if (a <= 0.004f) continue;
        if (a >= 0.996f) p[i] = gray;
        else p[i] = (uint8_t)(p[i] + ((int)gray - (int)p[i]) * a);
    }
}

static void fill_path(struct canvas *c, struct path *p, const struct clip *cl, uint8_t gray)
{
    if (p->npt < 3) return;
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    for (int i = 0; i < p->npt; i++) {
        float x = p->pt[2 * i], y = p->pt[2 * i + 1];
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    int x0 = (int)floorf(fmaxf(minx, cl->x0)), y0 = (int)floorf(fmaxf(miny, cl->y0));
    int x1 = (int)ceilf(fminf(maxx, cl->x1)), y1 = (int)ceilf(fminf(maxy, cl->y1));
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x1 <= x0 || y1 <= y0) return;
    /* axis-aligned rectangle: fast path */
    if (p->nsub == 1 && (p->npt == 5 || p->npt == 4)) {
        bool rect = true;
        for (int i = 0; i < 4 && rect; i++) {
            float ax = p->pt[2 * i], ay = p->pt[2 * i + 1], bx = p->pt[2 * ((i + 1) % 4)], by = p->pt[2 * ((i + 1) % 4) + 1];
            if (fabsf(ax - bx) > 0.01f && fabsf(ay - by) > 0.01f) rect = false;
        }
        if (rect) {
            float fx0 = fmaxf(minx, (float)x0), fx1 = fminf(maxx, (float)x1);
            float fy0 = fmaxf(miny, (float)y0), fy1 = fminf(maxy, (float)y1);
            if (fx1 - fx0 < 1 || fy1 - fy0 < 1) goto general;      /* thin: anti-alias it */
            for (int y = (int)floorf(fy0 + 0.5f); y < (int)floorf(fy1 + 0.5f) && y < c->h; y++)
                memset(c->px + (size_t)y * (size_t)c->w + (int)floorf(fx0 + 0.5f), gray,
                       (size_t)((int)floorf(fx1 + 0.5f) - (int)floorf(fx0 + 0.5f)));
            return;
        }
    }
general:;
    struct acc r = { NULL, x1 - x0, y1 - y0, x0, y0 };
    if ((size_t)(r.w + 2) * (size_t)r.h > 12u << 20) return;
    r.a = calloc((size_t)(r.w + 2) * (size_t)r.h, sizeof(float));
    if (!r.a) return;
    for (int s = 0; s < p->nsub; s++) {
        int b = p->start[s], e = s + 1 < p->nsub ? p->start[s + 1] : p->npt;
        if (e - b < 2) continue;
        for (int i = b; i < e - 1; i++) acc_line(&r, p->pt[2 * i], p->pt[2 * i + 1], p->pt[2 * i + 2], p->pt[2 * i + 3]);
        acc_line(&r, p->pt[2 * (e - 1)], p->pt[2 * (e - 1) + 1], p->pt[2 * b], p->pt[2 * b + 1]);   /* implicit close */
    }
    float *cov = malloc(sizeof(float) * (size_t)r.w);
    if (cov) {
        for (int y = 0; y < r.h; y++) {
            float acc = 0;
            const float *row = r.a + (size_t)y * (size_t)(r.w + 2);
            for (int x = 0; x < r.w; x++) {
                acc += row[x];
                float v = fabsf(acc);
                cov[x] = v > 1 ? 1 : v;
            }
            blend_span(c, x0, y0 + y, r.w, cov, gray, 1);
        }
        free(cov);
    }
    free(r.a);
}

/* Stroke: every segment becomes a quad, every joint a small octagon. */
static void stroke_path(struct canvas *c, struct path *p, const struct clip *cl, uint8_t gray, float lw)
{
    if (lw < 1.0f) lw = 1.0f;
    float h = lw / 2;
    struct path q = { 0 };
    for (int s = 0; s < p->nsub; s++) {
        int b = p->start[s], e = s + 1 < p->nsub ? p->start[s + 1] : p->npt;
        for (int i = b; i < e; i++) {
            float x0 = p->pt[2 * i], y0 = p->pt[2 * i + 1];
            if (i + 1 < e) {
                float x1 = p->pt[2 * i + 2], y1 = p->pt[2 * i + 3];
                float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
                if (l > 1e-4f) {
                    float nx = -dy / l * h, ny = dx / l * h;
                    path_move(&q, x0 + nx, y0 + ny);
                    path_line(&q, x1 + nx, y1 + ny);
                    path_line(&q, x1 - nx, y1 - ny);
                    path_line(&q, x0 - nx, y0 - ny);
                }
            }
            if (lw > 2.5f && i > b && i + 1 < e) {          /* joints of thick lines */
                path_move(&q, x0 + h, y0);
                for (int k = 1; k < 8; k++) {
                    float a = (float)k * 0.785398f;
                    path_line(&q, x0 + h * cosf(a), y0 + h * sinf(a));
                }
            }
        }
    }
    /* fill each piece separately so opposite windings never cancel */
    struct path one = { 0 };
    for (int s = 0; s < q.nsub; s++) {
        path_reset(&one);
        int b = q.start[s], e = s + 1 < q.nsub ? q.start[s + 1] : q.npt;
        path_move(&one, q.pt[2 * b], q.pt[2 * b + 1]);
        for (int i = b + 1; i < e; i++) path_line(&one, q.pt[2 * i], q.pt[2 * i + 1]);
        fill_path(c, &one, cl, gray);
    }
    free(one.pt); free(one.start); free(q.pt); free(q.start);
}

/* ------------------------------------------------------------ glyph cache */

struct gkey { const void *face; int gid; int32_t m[5]; };
struct gent { struct gkey k; bool used; int x0, y0, w, h; uint8_t *bm; };
#define GC_SLOTS 2048
static struct gent *gcache;

static uint32_t ghash(const struct gkey *k)
{
    uint32_t h = (uint32_t)(uintptr_t)k->face * 2654435761u ^ (uint32_t)k->gid * 40503u;
    for (int i = 0; i < 5; i++) h = (h ^ (uint32_t)k->m[i]) * 16777619u;
    return h;
}

static kmutex_t gcache_lock;

static void gcache_clear(void)
{
    kmutex_lock(&gcache_lock);
    if (gcache)
        for (int i = 0; i < GC_SLOTS; i++) { free(gcache[i].bm); gcache[i].bm = NULL; gcache[i].used = false; }
    kmutex_unlock(&gcache_lock);
}

static void draw_glyph(struct canvas *c, struct tface *face, int gid, const float m[6], const struct clip *cl, uint8_t gray)
{
    kmutex_lock(&gcache_lock);
    /* integer device origin + the fractional part as part of the key */
    float ox = floorf(m[4]), oy = floorf(m[5]);
    float mm[6] = { m[0], m[1], m[2], m[3], (float)((int)((m[4] - ox) * 4) / 4.0), (float)((int)((m[5] - oy) * 4) / 4.0) };
    struct gkey k = { face, gid, { (int32_t)lrintf(m[0] * 65536 * 1000), (int32_t)lrintf(m[1] * 65536 * 1000),
                                   (int32_t)lrintf(m[2] * 65536 * 1000), (int32_t)lrintf(m[3] * 65536 * 1000),
                                   (int32_t)(mm[4] * 4) * 8 + (int32_t)(mm[5] * 4) } };
    if (!gcache) gcache = calloc(GC_SLOTS, sizeof(struct gent));
    struct gent *e = NULL;
    if (gcache) {
        e = &gcache[ghash(&k) & (GC_SLOTS - 1)];
        if (!(e->used && !memcmp(&e->k, &k, sizeof(k)))) {
            free(e->bm);
            e->bm = ttf_glyph_bitmap(face, gid, mm, &e->x0, &e->y0, &e->w, &e->h);
            e->k = k;
            e->used = true;
        }
    }
    if (!e || !e->bm) { kmutex_unlock(&gcache_lock); return; }
    int gx = (int)ox + e->x0, gy = (int)oy + e->y0;
    for (int y = 0; y < e->h; y++) {
        int Y = gy + y;
        if (Y < (int)cl->y0 || Y >= (int)ceilf(cl->y1) || Y < 0 || Y >= c->h) continue;
        uint8_t *row = c->px + (size_t)Y * (size_t)c->w;
        const uint8_t *src = e->bm + (size_t)y * (size_t)e->w;
        for (int x = 0; x < e->w; x++) {
            int X = gx + x;
            unsigned a = src[x];
            if (a < 6 || X < (int)cl->x0 || X >= (int)ceilf(cl->x1) || X < 0 || X >= c->w) continue;
            row[X] = (uint8_t)(row[X] + ((int)gray - (int)row[X]) * (int)a / 255);
        }
    }
    kmutex_unlock(&gcache_lock);
}

/* ------------------------------------------------------------ interpreter */

static void mat_mul(const float a[6], const float b[6], float out[6])
{
    float r[6] = {
        a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3],
        a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3],
        a[4] * b[0] + a[5] * b[2] + b[4], a[4] * b[1] + a[5] * b[3] + b[5],
    };
    memcpy(out, r, sizeof(r));
}

struct gstate {
    float ctm[6];
    uint8_t fill, stroke;
    int fill_n, stroke_n;            /* components of the current colour spaces */
    pobj *fill_cs, *stroke_cs;
    float lw;
    struct clip clip;
    struct pdf_font *font;
    float fs, tc, tw, th, tl, rise;
    int tr;
};

struct interp {
    struct pdf *pdf;
    struct canvas *c;
    struct gstate gs[32];
    int sp;
    struct path path;
    bool pending_clip;
    float tm[6], tlm[6];
    struct arena *a;
    int depth;
    struct sbuf *text;               /* text extraction (NULL when drawing) */
    float last_x, last_y, last_fs;
    bool draw;
};

#define G (&it->gs[it->sp])

static uint8_t to_gray(const float *v, int n)
{
    float g;
    if (n >= 4) g = 1 - fminf(1, 0.3f * v[0] + 0.59f * v[1] + 0.11f * v[2] + v[3]);
    else if (n == 3) g = 0.299f * v[0] + 0.587f * v[1] + 0.114f * v[2];
    else g = v[0];
    if (g < 0) g = 0;
    if (g > 1) g = 1;
    return (uint8_t)lrintf(g * 255);
}

static int cs_components(struct pdf *pdf, pobj *cs, pobj *res)
{
    cs = pdf_resolve(pdf, cs);
    if (cs && cs->type == P_NAME && res) {
        pobj *dict = pdf_get(pdf, res, "ColorSpace");
        pobj *named = dict ? pdf_get(pdf, dict, cs->u.str.s) : NULL;
        if (named) cs = named;
    }
    if (!cs) return 1;
    if (cs->type == P_NAME) {
        const char *n = cs->u.str.s;
        if (!strcmp(n, "DeviceRGB") || !strcmp(n, "RGB") || !strcmp(n, "CalRGB")) return 3;
        if (!strcmp(n, "DeviceCMYK") || !strcmp(n, "CMYK")) return 4;
        if (!strcmp(n, "Pattern")) return 0;
        return 1;
    }
    if (cs->type == P_ARRAY && cs->u.arr.n) {
        pobj *f = pdf_resolve(pdf, cs->u.arr.v[0]);
        if (pdf_is_name(f, "ICCBased") && cs->u.arr.n > 1) return (int)pdf_int(pdf_get(pdf, pdf_resolve(pdf, cs->u.arr.v[1]), "N"), 3);
        if (pdf_is_name(f, "CalRGB") || pdf_is_name(f, "Lab")) return 3;
        if (pdf_is_name(f, "Indexed") || pdf_is_name(f, "I")) return -1;
        if (pdf_is_name(f, "Separation")) return -2;
        if (pdf_is_name(f, "DeviceN") && cs->u.arr.n > 1) {
            pobj *names = pdf_resolve(pdf, cs->u.arr.v[1]);
            return names && names->type == P_ARRAY ? -100 - names->u.arr.n : -2;
        }
        if (pdf_is_name(f, "Pattern")) return 0;
    }
    return 1;
}

static void run(struct interp *it, const uint8_t *data, size_t len, pobj *res);

static void set_ctm_line(struct interp *it, float lw_user, float *out)
{
    float *m = G->ctm;
    float scale = sqrtf(fabsf(m[0] * m[3] - m[1] * m[2]));
    *out = lw_user * scale;
}

static void dev(struct interp *it, float x, float y, float *ox, float *oy)
{
    const float *m = G->ctm;
    *ox = m[0] * x + m[2] * y + m[4];
    *oy = m[1] * x + m[3] * y + m[5];
}

/* ---- images ---- */

static struct gfx_image *decode_image(struct interp *it, pobj *img, bool *is_mask)
{
    struct pdf *pdf = it->pdf;
    *is_mask = false;
    long w = pdf_int(pdf_get(pdf, img, "Width"), 0), h = pdf_int(pdf_get(pdf, img, "Height"), 0);
    if (!w) w = pdf_int(pdf_get(pdf, img, "W"), 0);
    if (!h) h = pdf_int(pdf_get(pdf, img, "H"), 0);
    if (w <= 0 || h <= 0 || w * h > 40000000) return NULL;
    pobj *im = pdf_get(pdf, img, "ImageMask");
    if (!im) im = pdf_get(pdf, img, "IM");
    *is_mask = im && im->type == P_BOOL && im->u.b;
    size_t len;
    const char *codec;
    uint8_t *data = pdf_stream(pdf, img, &len, &codec);
    if (!data) return NULL;
    if (codec) {
        struct gfx_image *g = NULL;
        if (!strcmp(codec, "DCTDecode") || !strcmp(codec, "DCT")) g = gfx_image_decode(data, len, NULL, 0);
        else LOGD("image codec %s not supported", codec);
        free(data);
        return g;
    }
    long bpc = *is_mask ? 1 : pdf_int(pdf_get(pdf, img, "BitsPerComponent"), pdf_int(pdf_get(pdf, img, "BPC"), 8));
    pobj *cs = pdf_get(pdf, img, "ColorSpace");
    if (!cs) cs = pdf_get(pdf, img, "CS");
    int n = *is_mask ? 1 : cs_components(pdf, cs, NULL);
    pobj *ccs = pdf_resolve(pdf, cs);
    const uint8_t *lut = NULL;
    int lut_n = 0, hival = 0;
    uint8_t *lutbuf = NULL;
    if (n == -1 && ccs && ccs->type == P_ARRAY && ccs->u.arr.n >= 4) {     /* Indexed */
        lut_n = cs_components(pdf, ccs->u.arr.v[1], NULL);
        if (lut_n <= 0) lut_n = 3;
        hival = (int)pdf_int(pdf_resolve(pdf, ccs->u.arr.v[2]), 255);
        pobj *l = pdf_resolve(pdf, ccs->u.arr.v[3]);
        if (l && l->type == P_STRING) lut = (const uint8_t *)l->u.str.s;
        else if (l && l->type == P_STREAM) { size_t ll; lutbuf = pdf_stream(pdf, l, &ll, NULL); lut = lutbuf; }
        n = 1;
    } else if (n == -2) n = 1;
    else if (n <= -100) n = -100 - n;
    else if (n == 0) n = 1;
    pobj *dec = pdf_get(pdf, img, "Decode");
    if (!dec) dec = pdf_get(pdf, img, "D");
    bool invert = dec && dec->type == P_ARRAY && dec->u.arr.n >= 2 && pdf_num(pdf_resolve(pdf, dec->u.arr.v[0]), 0) > 0.5;
    struct gfx_image *g = calloc(1, sizeof(*g));
    if (!g) { free(data); free(lutbuf); return NULL; }
    g->w = (int)w; g->h = (int)h;
    g->gray = malloc((size_t)w * (size_t)h);
    if (!g->gray) { free(g); free(data); free(lutbuf); return NULL; }
    size_t rowbytes = (size_t)((w * n * bpc + 7) / 8);
    int maxv = (1 << (bpc > 8 ? 8 : bpc)) - 1;
    for (long y = 0; y < h; y++) {
        const uint8_t *row = data + (size_t)y * rowbytes;
        uint8_t *out = g->gray + (size_t)y * (size_t)w;
        if ((size_t)(y + 1) * rowbytes > len) { memset(out, 255, (size_t)w); continue; }
        for (long x = 0; x < w; x++) {
            float v[4] = { 0 };
            for (int k = 0; k < n && k < 4; k++) {
                long bit = (x * n + k) * bpc;
                unsigned s;
                if (bpc == 8) s = row[bit / 8];
                else if (bpc == 16) s = row[bit / 8];
                else s = (row[bit / 8] >> (8 - bpc - (bit % 8))) & (unsigned)maxv;
                v[k] = (float)s / (float)maxv;
                if (lut) {
                    int idx = (int)s;
                    if (idx > hival) idx = hival;
                    float lv[4];
                    for (int q = 0; q < lut_n && q < 4; q++) lv[q] = lut[idx * lut_n + q] / 255.0f;
                    out[x] = to_gray(lv, lut_n);
                    goto next;
                }
            }
            if (invert) for (int k = 0; k < n && k < 4; k++) v[k] = 1 - v[k];
            out[x] = to_gray(v, n > 4 ? 4 : n);
        next:;
        }
    }
    free(data);
    free(lutbuf);
    return g;
}

static void draw_image(struct interp *it, struct gfx_image *img, bool mask)
{
    const float *m = G->ctm;
    struct canvas *c = it->c;
    /* device bbox of the unit square */
    float xs[4], ys[4];
    dev(it, 0, 0, &xs[0], &ys[0]); dev(it, 1, 0, &xs[1], &ys[1]);
    dev(it, 0, 1, &xs[2], &ys[2]); dev(it, 1, 1, &xs[3], &ys[3]);
    float minx = xs[0], maxx = xs[0], miny = ys[0], maxy = ys[0];
    for (int i = 1; i < 4; i++) {
        minx = fminf(minx, xs[i]); maxx = fmaxf(maxx, xs[i]); miny = fminf(miny, ys[i]); maxy = fmaxf(maxy, ys[i]);
    }
    int x0 = (int)fmaxf(floorf(minx), fmaxf(0, G->clip.x0)), x1 = (int)fminf(ceilf(maxx), fminf((float)c->w, G->clip.x1));
    int y0 = (int)fmaxf(floorf(miny), fmaxf(0, G->clip.y0)), y1 = (int)fminf(ceilf(maxy), fminf((float)c->h, G->clip.y1));
    if (x1 <= x0 || y1 <= y0) return;
    float det = m[0] * m[3] - m[1] * m[2];
    if (fabsf(det) < 1e-9f) return;
    /* axis aligned and shrinking: pre-scale with area averaging for quality */
    struct gfx_image *src = img, *scaled = NULL;
    bool axis = fabsf(m[1]) < 1e-4f && fabsf(m[2]) < 1e-4f;
    int tw = (int)lrintf(fabsf(m[0])), th = (int)lrintf(fabsf(m[3]));
    if (axis && !mask && tw > 0 && th > 0 && (tw < img->w || th < img->h) && tw < 8000 && th < 8000) {
        scaled = gfx_image_scale(img, tw < img->w ? tw : img->w, th < img->h ? th : img->h);
        if (scaled) src = scaled;
    }
    /* inverse map device -> unit square */
    float ia = m[3] / det, ib = -m[1] / det, ic = -m[2] / det, id = m[0] / det;
    float ie = -(m[4] * ia + m[5] * ic), iff = -(m[4] * ib + m[5] * id);
    for (int y = y0; y < y1; y++) {
        uint8_t *row = c->px + (size_t)y * (size_t)c->w;
        float py = (float)y + 0.5f;
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f;
            float u = px * ia + py * ic + ie, v = px * ib + py * id + iff;
            if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
            int sx = (int)(u * (float)src->w), sy = (int)((1 - v) * (float)src->h);
            if (sx >= src->w) sx = src->w - 1;
            if (sy >= src->h) sy = src->h - 1;
            uint8_t s = src->gray[(size_t)sy * (size_t)src->w + sx];
            if (mask) { if (s < 128) row[x] = G->fill; }
            else row[x] = s;
        }
    }
    gfx_image_free(scaled);
}

static void do_xobject(struct interp *it, pobj *res, const char *name)
{
    struct pdf *pdf = it->pdf;
    pobj *xo = pdf_get(pdf, res, "XObject");
    pobj *x = xo ? pdf_get(pdf, xo, name) : NULL;
    if (!x || x->type != P_STREAM) return;
    pobj *st = pdf_get(pdf, x, "Subtype");
    if (pdf_is_name(st, "Image")) {
        if (!it->draw) return;
        bool mask;
        struct gfx_image *img = decode_image(it, x, &mask);
        if (img) { draw_image(it, img, mask); gfx_image_free(img); }
        else {
            /* unsupported codec: a light box so the reader sees something is there */
            float xa, ya, xb, yb;
            dev(it, 0, 0, &xa, &ya); dev(it, 1, 1, &xb, &yb);
            struct path p = { 0 };
            path_move(&p, xa, ya); path_line(&p, xb, ya); path_line(&p, xb, yb); path_line(&p, xa, yb);
            fill_path(it->c, &p, &G->clip, 235);
            free(p.pt); free(p.start);
        }
    } else if (pdf_is_name(st, "Form") && it->depth < 12) {
        size_t len;
        uint8_t *data = pdf_stream(pdf, x, &len, NULL);
        if (!data) return;
        if (it->sp < 31) { it->gs[it->sp + 1] = it->gs[it->sp]; it->sp++; }
        pobj *mat = pdf_get(pdf, x, "Matrix");
        if (mat && mat->type == P_ARRAY && mat->u.arr.n >= 6) {
            float fm[6];
            for (int k = 0; k < 6; k++) fm[k] = (float)pdf_num(pdf_resolve(pdf, mat->u.arr.v[k]), k == 0 || k == 3);
            mat_mul(fm, G->ctm, G->ctm);
        }
        pobj *bbox = pdf_get(pdf, x, "BBox");
        if (bbox && bbox->type == P_ARRAY && bbox->u.arr.n >= 4) {
            float b[4], xs[4], ys[4];
            for (int k = 0; k < 4; k++) b[k] = (float)pdf_num(pdf_resolve(pdf, bbox->u.arr.v[k]), 0);
            dev(it, b[0], b[1], &xs[0], &ys[0]); dev(it, b[2], b[1], &xs[1], &ys[1]);
            dev(it, b[0], b[3], &xs[2], &ys[2]); dev(it, b[2], b[3], &xs[3], &ys[3]);
            float mnx = xs[0], mxx = xs[0], mny = ys[0], mxy = ys[0];
            for (int k = 1; k < 4; k++) { mnx = fminf(mnx, xs[k]); mxx = fmaxf(mxx, xs[k]); mny = fminf(mny, ys[k]); mxy = fmaxf(mxy, ys[k]); }
            G->clip.x0 = fmaxf(G->clip.x0, mnx - 1); G->clip.y0 = fmaxf(G->clip.y0, mny - 1);
            G->clip.x1 = fminf(G->clip.x1, mxx + 1); G->clip.y1 = fminf(G->clip.y1, mxy + 1);
        }
        pobj *r = pdf_get(pdf, x, "Resources");
        float save_tm[6], save_tlm[6];
        memcpy(save_tm, it->tm, sizeof(save_tm));
        memcpy(save_tlm, it->tlm, sizeof(save_tlm));
        it->depth++;
        run(it, data, len, r ? r : res);
        it->depth--;
        memcpy(it->tm, save_tm, sizeof(save_tm));
        memcpy(it->tlm, save_tlm, sizeof(save_tlm));
        if (it->sp > 0) it->sp--;
        free(data);
    }
}

/* ---- text ---- */

static void text_out(struct interp *it, uint32_t u)
{
    if (!it->text) return;
    char b[8], *o = b;
    put_utf8(&o, b + sizeof(b), u);
    sb_add(it->text, b, (size_t)(o - b));
}

static void show_string(struct interp *it, pobj *res, const uint8_t *s, int n)
{
    struct pdf_font *f = G->font;
    if (!f) return;
    float fs = G->fs, th = G->th;
    for (int i = 0; i < n;) {
        uint32_t code;
        int used = pdf_font_next(f, s + i, n - i, &code);
        i += used;
        float w0 = pdf_font_width(f, code) / 1000.0f;
        /* text rendering matrix */
        float tsm[6] = { fs * th, 0, 0, fs, 0, G->rise };
        float trm[6];
        mat_mul(tsm, it->tm, trm);
        mat_mul(trm, G->ctm, trm);
        if (it->text) {
            float x = trm[4], y = trm[5];
            float em = sqrtf(trm[2] * trm[2] + trm[3] * trm[3]);
            if (it->last_fs > 0) {
                if (fabsf(y - it->last_y) > em * 0.6f) sb_add(it->text, "\n", 1);
                else if (x - it->last_x > em * 0.2f) sb_add(it->text, " ", 1);
            }
            uint32_t u = pdf_font_unicode(f, code);
            if (u) text_out(it, u);
        }
        if (it->draw && G->tr != 3 && G->tr != 7) {
            if (f->type3 && f->t3_procs) {
                /* Type 3: run the glyph procedure with FontMatrix x Trm */
                pobj *enc = pdf_get(it->pdf, f->dict, "Encoding");
                pobj *diff = enc ? pdf_get(it->pdf, enc, "Differences") : NULL;
                const char *gname = NULL;
                if (diff && diff->type == P_ARRAY) {
                    int c = 0;
                    for (int k = 0; k < diff->u.arr.n; k++) {
                        pobj *v = pdf_resolve(it->pdf, diff->u.arr.v[k]);
                        if (v->type == P_INT) c = (int)v->u.i;
                        else if (v->type == P_NAME) { if ((uint32_t)c == code) gname = v->u.str.s; c++; }
                    }
                }
                pobj *proc = gname ? pdf_get(it->pdf, f->t3_procs, gname) : NULL;
                if (proc && it->depth < 8 && it->sp < 31) {
                    size_t pl;
                    uint8_t *pd = pdf_stream(it->pdf, proc, &pl, NULL);
                    if (pd) {
                        it->gs[it->sp + 1] = it->gs[it->sp];
                        it->sp++;
                        float tsm3[6] = { fs * th, 0, 0, fs, 0, G->rise };
                        float m1[6], m2[6];
                        mat_mul(f->t3_matrix, tsm3, m1);
                        mat_mul(m1, it->tm, m2);
                        mat_mul(m2, G->ctm, G->ctm);
                        float stm[6], stlm[6];
                        memcpy(stm, it->tm, sizeof(stm)); memcpy(stlm, it->tlm, sizeof(stlm));
                        it->depth++;
                        run(it, pd, pl, f->t3_res ? f->t3_res : res);
                        it->depth--;
                        memcpy(it->tm, stm, sizeof(stm)); memcpy(it->tlm, stlm, sizeof(stlm));
                        it->sp--;
                        free(pd);
                    }
                }
            } else if (f->face) {
                int gid = pdf_font_glyph(f, code);
                if (gid > 0) {
                    float upem = (float)ttf_face_units_per_em(f->face);
                    float gm[6] = { trm[0] / upem, trm[1] / upem, trm[2] / upem, trm[3] / upem, trm[4], trm[5] };
                    /* glyph units are y-up; device is y-down already through the page matrix */
                    float m[6] = { gm[0], gm[1], gm[2], gm[3], gm[4], gm[5] };
                    draw_glyph(it->c, f->face, gid, m, &G->clip, G->fill);
                }
            }
        }
        float tx = (w0 * fs + G->tc + (used == 1 && code == 32 ? G->tw : 0)) * th;
        float adv[6] = { 1, 0, 0, 1, tx, 0 };
        mat_mul(adv, it->tm, it->tm);
        if (it->text) {
            float tsm2[6] = { 1, 0, 0, 1, 0, 0 }, t2[6];
            mat_mul(tsm2, it->tm, t2);
            mat_mul(t2, G->ctm, t2);
            it->last_x = t2[4];
            it->last_y = t2[5];
            it->last_fs = fs;
        }
    }
}

/* ---- the interpreter ---- */

#define MAXOPS 64

static void run(struct interp *it, const uint8_t *data, size_t len, pobj *res)
{
    struct pdf *pdf = it->pdf;
    struct lex L = { data, data + len, pdf, it->a };
    pobj *ops[MAXOPS];
    int nops = 0;
    for (;;) {
        pobj *o = pdf_parse_obj(&L);
        if (!o) break;
        if (o->type != P_KEYWORD) {
            if (nops < MAXOPS) ops[nops++] = o;
            continue;
        }
        const char *op = o->u.str.s;
#define N(i) ((float)pdf_num(i < nops ? ops[i] : NULL, 0))
        switch (op[0]) {
        case 'q':
            if (!op[1] && it->sp < 31) { it->gs[it->sp + 1] = it->gs[it->sp]; it->sp++; }
            break;
        case 'Q':
            if (!op[1] && it->sp > 0) it->sp--;
            break;
        case 'c':
            if (!strcmp(op, "cm") && nops >= 6) {
                float m[6] = { N(0), N(1), N(2), N(3), N(4), N(5) };
                mat_mul(m, G->ctm, G->ctm);
            } else if (!op[1] && nops >= 6) {
                float x1, y1, x2, y2, x3, y3;
                dev(it, N(0), N(1), &x1, &y1); dev(it, N(2), N(3), &x2, &y2); dev(it, N(4), N(5), &x3, &y3);
                path_curve(&it->path, x1, y1, x2, y2, x3, y3);
            } else if (!strcmp(op, "cs") && nops >= 1) {
                G->fill_cs = ops[0];
                G->fill_n = cs_components(pdf, ops[0], res);
                G->fill = 0;
            }
            break;
        case 'v':
            if (nops >= 4) {
                float x2, y2, x3, y3;
                dev(it, N(0), N(1), &x2, &y2); dev(it, N(2), N(3), &x3, &y3);
                path_curve(&it->path, it->path.cx, it->path.cy, x2, y2, x3, y3);
            }
            break;
        case 'y':
            if (nops >= 4) {
                float x1, y1, x3, y3;
                dev(it, N(0), N(1), &x1, &y1); dev(it, N(2), N(3), &x3, &y3);
                path_curve(&it->path, x1, y1, x3, y3, x3, y3);
            }
            break;
        case 'm':
            if (nops >= 2) { float x, y; dev(it, N(0), N(1), &x, &y); path_move(&it->path, x, y); }
            break;
        case 'l':
            if (nops >= 2) { float x, y; dev(it, N(0), N(1), &x, &y); path_line(&it->path, x, y); }
            break;
        case 'h':
            if (!op[1]) path_close(&it->path);
            break;
        case 'r':
            if (!strcmp(op, "re") && nops >= 4) {
                float x = N(0), y = N(1), w = N(2), h = N(3), dx, dy;
                dev(it, x, y, &dx, &dy); path_move(&it->path, dx, dy);
                dev(it, x + w, y, &dx, &dy); path_line(&it->path, dx, dy);
                dev(it, x + w, y + h, &dx, &dy); path_line(&it->path, dx, dy);
                dev(it, x, y + h, &dx, &dy); path_line(&it->path, dx, dy);
                path_close(&it->path);
            } else if (!strcmp(op, "rg") && nops >= 3) {
                float v[3] = { N(0), N(1), N(2) }; G->fill = to_gray(v, 3); G->fill_n = 3;
            } else if (!strcmp(op, "re")) {}
            break;
        case 'R':
            if (!strcmp(op, "RG") && nops >= 3) { float v[3] = { N(0), N(1), N(2) }; G->stroke = to_gray(v, 3); G->stroke_n = 3; }
            break;
        case 'g':
            if (!op[1] && nops >= 1) { float v = N(0); G->fill = to_gray(&v, 1); G->fill_n = 1; }
            else if (!strcmp(op, "gs") && nops >= 1 && ops[0]->type == P_NAME) {
                pobj *eg = pdf_get(pdf, res, "ExtGState");
                pobj *d = eg ? pdf_get(pdf, eg, ops[0]->u.str.s) : NULL;
                if (d) {
                    pobj *lw = pdf_get(pdf, d, "LW");
                    if (lw) G->lw = (float)pdf_num(lw, 1);
                }
            }
            break;
        case 'G':
            if (!op[1] && nops >= 1) { float v = N(0); G->stroke = to_gray(&v, 1); G->stroke_n = 1; }
            break;
        case 'k':
            if (!op[1] && nops >= 4) { float v[4] = { N(0), N(1), N(2), N(3) }; G->fill = to_gray(v, 4); G->fill_n = 4; }
            break;
        case 'K':
            if (!op[1] && nops >= 4) { float v[4] = { N(0), N(1), N(2), N(3) }; G->stroke = to_gray(v, 4); G->stroke_n = 4; }
            break;
        case 's':
            if (!strcmp(op, "sc") || !strcmp(op, "scn")) {
                int n = G->fill_n;
                if (n == 0) { G->fill = 128; break; }               /* pattern */
                if (n < 0) { float t = N(nops - 1); G->fill = (uint8_t)lrintf((1 - fminf(1, fmaxf(0, t))) * 255); break; }
                float v[4] = { N(0), N(1), N(2), N(3) };
                if (nops >= 1) G->fill = to_gray(v, nops >= 4 ? 4 : nops >= 3 ? 3 : 1);
            } else if (!op[1]) {
                path_close(&it->path);
                goto stroke;
            } else if (!strcmp(op, "sh")) {
                /* shadings are not drawn */
            }
            break;
        case 'S':
            if (!strcmp(op, "SC") || !strcmp(op, "SCN")) {
                int n = G->stroke_n;
                if (n == 0) { G->stroke = 128; break; }
                if (n < 0) { float t = N(nops - 1); G->stroke = (uint8_t)lrintf((1 - fminf(1, fmaxf(0, t))) * 255); break; }
                float v[4] = { N(0), N(1), N(2), N(3) };
                if (nops >= 1) G->stroke = to_gray(v, nops >= 4 ? 4 : nops >= 3 ? 3 : 1);
            } else if (!op[1]) {
            stroke:
                if (it->draw) {
                    float lw;
                    set_ctm_line(it, G->lw, &lw);
                    stroke_path(it->c, &it->path, &G->clip, G->stroke, lw);
                }
                goto endpath;
            }
            break;
        case 'C':
            if (!strcmp(op, "CS") && nops >= 1) { G->stroke_cs = ops[0]; G->stroke_n = cs_components(pdf, ops[0], res); G->stroke = 0; }
            break;
        case 'f': case 'F': case 'B': case 'b':
            if (!strcmp(op, "BT")) {
                float id[6] = { 1, 0, 0, 1, 0, 0 };
                memcpy(it->tm, id, sizeof(id));
                memcpy(it->tlm, id, sizeof(id));
                break;
            }
            if (strcmp(op, "f") && strcmp(op, "f*") && strcmp(op, "F") && strcmp(op, "B") && strcmp(op, "B*") &&
                strcmp(op, "b") && strcmp(op, "b*"))
                break;                         /* BT, BI, BDC, BMC, BX ... */
            if (op[0] == 'b' || op[0] == 'B') {
                if (op[0] == 'b') path_close(&it->path);
                if (it->draw) {
                    fill_path(it->c, &it->path, &G->clip, G->fill);
                    float lw;
                    set_ctm_line(it, G->lw, &lw);
                    stroke_path(it->c, &it->path, &G->clip, G->stroke, lw);
                }
            } else if (it->draw) {
                fill_path(it->c, &it->path, &G->clip, G->fill);
            }
            goto endpath;
        case 'n':
            if (!op[1]) goto endpath;
            break;
        endpath:
            if (it->pending_clip && it->path.npt) {
                float mnx = 1e30f, mny = 1e30f, mxx = -1e30f, mxy = -1e30f;
                for (int i = 0; i < it->path.npt; i++) {
                    mnx = fminf(mnx, it->path.pt[2 * i]); mxx = fmaxf(mxx, it->path.pt[2 * i]);
                    mny = fminf(mny, it->path.pt[2 * i + 1]); mxy = fmaxf(mxy, it->path.pt[2 * i + 1]);
                }
                G->clip.x0 = fmaxf(G->clip.x0, mnx - 0.5f); G->clip.y0 = fmaxf(G->clip.y0, mny - 0.5f);
                G->clip.x1 = fminf(G->clip.x1, mxx + 0.5f); G->clip.y1 = fminf(G->clip.y1, mxy + 0.5f);
            }
            it->pending_clip = false;
            path_reset(&it->path);
            break;
        case 'W':
            if (!op[1] || !strcmp(op, "W*")) it->pending_clip = true;
            break;
        case 'w':
            if (!op[1] && nops >= 1) G->lw = N(0);
            break;
        case 'T':
            switch (op[1]) {
            case 'c': G->tc = N(0); break;
            case 'w': G->tw = N(0); break;
            case 'z': G->th = N(0) / 100.0f; break;
            case 'L': G->tl = N(0); break;
            case 'r': G->tr = (int)N(0); break;
            case 's': G->rise = N(0); break;
            case 'f':
                if (nops >= 2 && ops[0]->type == P_NAME) {
                    pobj *fonts = pdf_get(pdf, res, "Font");
                    pobj *fd = fonts ? pdf_get(pdf, fonts, ops[0]->u.str.s) : NULL;
                    G->font = fd ? pdf_font_load(pdf, fd) : NULL;
                    G->fs = N(1);
                }
                break;
            case 'd': case 'D':
                if (nops >= 2) {
                    if (op[1] == 'D') G->tl = -N(1);
                    float t[6] = { 1, 0, 0, 1, N(0), N(1) };
                    mat_mul(t, it->tlm, it->tlm);
                    memcpy(it->tm, it->tlm, sizeof(it->tm));
                }
                break;
            case 'm':
                if (nops >= 6) {
                    float t[6] = { N(0), N(1), N(2), N(3), N(4), N(5) };
                    memcpy(it->tlm, t, sizeof(t));
                    memcpy(it->tm, t, sizeof(t));
                }
                break;
            case '*': {
                float t[6] = { 1, 0, 0, 1, 0, -G->tl };
                mat_mul(t, it->tlm, it->tlm);
                memcpy(it->tm, it->tlm, sizeof(it->tm));
                break;
            }
            case 'j':
                if (nops >= 1 && ops[0]->type == P_STRING) show_string(it, res, (const uint8_t *)ops[0]->u.str.s, ops[0]->u.str.len);
                break;
            case 'J':
                if (nops >= 1 && ops[0]->type == P_ARRAY) {
                    pobj *a = ops[0];
                    for (int i = 0; i < a->u.arr.n; i++) {
                        pobj *e = a->u.arr.v[i];
                        if (e->type == P_STRING) show_string(it, res, (const uint8_t *)e->u.str.s, e->u.str.len);
                        else {
                            float tx = -(float)pdf_num(e, 0) / 1000.0f * G->fs * G->th;
                            float t[6] = { 1, 0, 0, 1, tx, 0 };
                            mat_mul(t, it->tm, it->tm);
                            if (it->text && tx > G->fs * 0.25f) { sb_add(it->text, " ", 1); it->last_fs = 0; }
                        }
                    }
                }
                break;
            }
            break;
        case '\'':
        case '"': {
            float t[6] = { 1, 0, 0, 1, 0, -G->tl };
            if (op[0] == '"' && nops >= 3) { G->tw = N(0); G->tc = N(1); }
            mat_mul(t, it->tlm, it->tlm);
            memcpy(it->tm, it->tlm, sizeof(it->tm));
            pobj *s = nops ? ops[nops - 1] : NULL;
            if (s && s->type == P_STRING) show_string(it, res, (const uint8_t *)s->u.str.s, s->u.str.len);
            break;
        }
        case 'D':
            if (!strcmp(op, "Do") && nops >= 1 && ops[0]->type == P_NAME) do_xobject(it, res, ops[0]->u.str.s);
            break;
        case 'E':
            if (!strcmp(op, "ET")) {}
            break;
        case 'I':
            if (!strcmp(op, "ID")) {
                /* inline image: the dictionary is in ops (key value pairs) */
                pobj *d = pdf_new(it->a, P_STREAM);
                if (!d) break;
                int np = nops / 2;
                d->u.dict.k = arena_alloc(it->a, sizeof(char *) * (size_t)(np ? np : 1));
                d->u.dict.v = arena_alloc(it->a, sizeof(pobj *) * (size_t)(np ? np : 1));
                for (int i = 0; i + 1 < nops; i += 2)
                    if (ops[i]->type == P_NAME) {
                        d->u.dict.k[d->u.dict.n] = ops[i]->u.str.s;
                        d->u.dict.v[d->u.dict.n] = ops[i + 1];
                        d->u.dict.n++;
                    }
                const uint8_t *p = L.p;
                if (p < L.end && (*p == ' ' || *p == '\n' || *p == '\r')) p++;
                const uint8_t *e = p;
                while (e + 2 < L.end && !((e[0] == 'E' && e[1] == 'I') && (e[2] == ' ' || e[2] == '\n' || e[2] == '\r') &&
                                          (e == p || e[-1] == ' ' || e[-1] == '\n' || e[-1] == '\r')))
                    e++;
                /* the inline image lives in the content buffer, not the file: copy it */
                size_t il = (size_t)(e - p);
                (void)il;
                L.p = e + 2 < L.end ? e + 2 : L.end;
                if (it->draw) {
                    /* map abbreviations to full names handled by decode_image (W, H, BPC, CS, IM, D, F) */
                    uint8_t *saved = pdf->data;
                    size_t saved_len = pdf->len;
                    pdf->data = (uint8_t *)p;
                    pdf->len = (size_t)(e - p);
                    d->stream_off = 0;
                    d->stream_len = (long)(e - p);
                    d->num = 0;
                    for (int k = 0; k < d->u.dict.n; k++) {     /* abbreviated filter keys */
                        if (!strcmp(d->u.dict.k[k], "F")) d->u.dict.k[k] = "Filter";
                        else if (!strcmp(d->u.dict.k[k], "DP")) d->u.dict.k[k] = "DecodeParms";
                    }
                    bool enc = pdf->encrypted;
                    pdf->encrypted = false;
                    bool mask;
                    struct gfx_image *img = decode_image(it, d, &mask);
                    pdf->encrypted = enc;
                    pdf->data = saved;
                    pdf->len = saved_len;
                    if (img) { draw_image(it, img, mask); gfx_image_free(img); }
                }
            }
            break;
        case 'd':
            if (!strcmp(op, "d0") || !strcmp(op, "d1")) {}
            break;
        default:
            break;
        }
#undef N
        nops = 0;
    }
}

/* ------------------------------------------------------------ pages */

static void page_matrix(struct pdf *pdf, int i, float s, float m[6], int *w, int *h)
{
    float *b = pdf->page_box[i];
    float pw = b[2] - b[0], ph = b[3] - b[1];
    int rot = pdf->page_rot[i];
    if (rot == 90 || rot == 270) { *w = (int)lrintf(ph * s); *h = (int)lrintf(pw * s); }
    else { *w = (int)lrintf(pw * s); *h = (int)lrintf(ph * s); }
    float x0 = b[0], y0 = b[1], x1 = b[2], y1 = b[3];
    switch (rot) {
    case 90:  { float t[6] = { 0, s, s, 0, -y0 * s, -x0 * s }; memcpy(m, t, sizeof(t)); break; }
    case 180: { float t[6] = { -s, 0, 0, s, x1 * s, -y0 * s }; memcpy(m, t, sizeof(t)); break; }
    case 270: { float t[6] = { 0, -s, -s, 0, y1 * s, x1 * s }; memcpy(m, t, sizeof(t)); break; }
    default:  { float t[6] = { s, 0, 0, -s, -x0 * s, y1 * s }; memcpy(m, t, sizeof(t)); break; }
    }
}

static uint8_t *page_contents(struct pdf *pdf, int i, size_t *len)
{
    pobj *c = pdf_get(pdf, pdf->pages[i], "Contents");
    if (!c) { *len = 0; return calloc(1, 1); }
    if (c->type == P_STREAM) return pdf_stream(pdf, c, len, NULL);
    if (c->type != P_ARRAY) return NULL;
    struct sbuf b = { 0 };
    for (int k = 0; k < c->u.arr.n; k++) {
        size_t l;
        uint8_t *d = pdf_stream(pdf, c->u.arr.v[k], &l, NULL);
        if (d) { sb_add(&b, (const char *)d, l); sb_addc(&b, '\n'); free(d); }
    }
    return (uint8_t *)sb_finish(&b, len);
}

static void interp_init(struct interp *it, struct pdf *pdf, int page, float s, struct canvas *c)
{
    memset(it, 0, sizeof(*it));
    it->pdf = pdf;
    it->c = c;
    int w, h;
    page_matrix(pdf, page, s, it->gs[0].ctm, &w, &h);
    it->gs[0].fill = it->gs[0].stroke = 0;
    it->gs[0].fill_n = it->gs[0].stroke_n = 1;
    it->gs[0].lw = 1;
    it->gs[0].th = 1;
    it->gs[0].clip = (struct clip){ 0, 0, (float)w, (float)h };
    float id[6] = { 1, 0, 0, 1, 0, 0 };
    memcpy(it->tm, id, sizeof(id));
    memcpy(it->tlm, id, sizeof(id));
    it->a = arena_new();
}

static void interp_free(struct interp *it)
{
    free(it->path.pt);
    free(it->path.start);
    arena_free(it->a);
}

/* ------------------------------------------------------------ doc engine glue */

static int pdf_doc_open(struct doc *d, char *err, size_t errlen)
{
    struct pdf *pdf = calloc(1, sizeof(*pdf));
    if (!pdf) return -1;
    d->priv = pdf;
    d->kind = DOC_FIXED;
    size_t len;
    uint8_t *data = doc_read_file(d->path, &len, 160u << 20);
    if (!data) { ksnprintf(err, errlen, "cannot read the file (too large?)"); return -1; }
    if (pdf_open_mem(pdf, data, len, err, errlen) < 0) return -1;
    /* metadata */
    pobj *info = pdf_get(pdf, pdf->trailer, "Info");
    static const struct { const char *k; size_t off, n; } fields[] = {
        { "Title", offsetof(struct doc_meta, title), sizeof(((struct doc_meta *)0)->title) },
        { "Author", offsetof(struct doc_meta, author), sizeof(((struct doc_meta *)0)->author) },
        { "Subject", offsetof(struct doc_meta, description), sizeof(((struct doc_meta *)0)->description) },
    };
    for (unsigned k = 0; info && k < sizeof(fields) / sizeof(fields[0]); k++) {
        pobj *v = pdf_get(pdf, info, fields[k].k);
        if (!v || v->type != P_STRING) continue;
        char *dst = (char *)&d->meta + fields[k].off;
        const uint8_t *s = (const uint8_t *)v->u.str.s;
        int n = v->u.str.len;
        char *o = dst, *end = dst + fields[k].n - 1;
        if (n >= 2 && s[0] == 0xFE && s[1] == 0xFF) {
            for (int i = 2; i + 1 < n; i += 2) put_utf8(&o, end, (uint32_t)(s[i] << 8 | s[i + 1]));
        } else {
            for (int i = 0; i < n; i++) put_utf8(&o, end, s[i] < 0x80 ? s[i] : s[i]);
        }
        *o = 0;
    }
    /* outline -> table of contents */
    pobj *root = pdf_get(pdf, pdf->trailer, "Root");
    pobj *outlines = root ? pdf_get(pdf, root, "Outlines") : NULL;
    pobj *item = outlines ? pdf_get(pdf, outlines, "First") : NULL;
    int guard = 0, level = 0;
    pobj *stack[16];
    while (item && guard++ < 5000) {
        pobj *title = pdf_get(pdf, item, "Title");
        char t[128] = "";
        if (title && title->type == P_STRING) {
            const uint8_t *s = (const uint8_t *)title->u.str.s;
            int n = title->u.str.len;
            char *o = t, *end = t + sizeof(t) - 1;
            if (n >= 2 && s[0] == 0xFE && s[1] == 0xFF) for (int i = 2; i + 1 < n; i += 2) put_utf8(&o, end, (uint32_t)(s[i] << 8 | s[i + 1]));
            else for (int i = 0; i < n; i++) put_utf8(&o, end, s[i]);
            *o = 0;
        }
        pobj *dest = pdf_get(pdf, item, "Dest");
        if (!dest) {
            pobj *a = pdf_get(pdf, item, "A");
            if (a) dest = pdf_get(pdf, a, "D");
        }
        if (dest && (dest->type == P_STRING || dest->type == P_NAME)) {
            /* named destination */
            pobj *dests = root ? pdf_get(pdf, root, "Dests") : NULL;
            pobj *v = dests && dest->type == P_NAME ? pdf_get(pdf, dests, dest->u.str.s) : NULL;
            if (v && v->type == P_DICT) v = pdf_get(pdf, v, "D");
            dest = v;
        }
        int page = -1;
        if (dest && dest->type == P_ARRAY && dest->u.arr.n) {
            pobj *pg = dest->u.arr.v[0];
            if (pg->type == P_REF) {
                pobj *pd = pdf_resolve(pdf, pg);
                for (int k = 0; k < pdf->npages; k++) if (pdf->pages[k] == pd) { page = k; break; }
            } else if (pg->type == P_INT) page = (int)pg->u.i;
        }
        if (page >= 0 && t[0]) doc_add_toc(d, t, "", page, level);
        pobj *first = pdf_get(pdf, item, "First");
        if (first && level < 15) { stack[level++] = item; item = first; continue; }
        pobj *next = pdf_get(pdf, item, "Next");
        while (!next && level > 0) { item = stack[--level]; next = pdf_get(pdf, item, "Next"); }
        item = next;
    }
    return 0;
}

static void pdf_doc_close(struct doc *d)
{
    struct pdf *pdf = d->priv;
    gcache_clear();                     /* glyphs refer to this document's faces */
    if (pdf->arena) pdf_close_mem(pdf);
    else free(pdf->data);
    free(pdf);
    d->priv = NULL;
}

static int pdf_count(struct doc *d) { return ((struct pdf *)d->priv)->npages; }

static bool pdf_size(struct doc *d, int i, float *w, float *h)
{
    struct pdf *pdf = d->priv;
    if (i < 0 || i >= pdf->npages) return false;
    float *b = pdf->page_box[i];
    float pw = b[2] - b[0], ph = b[3] - b[1];
    if (pdf->page_rot[i] == 90 || pdf->page_rot[i] == 270) { *w = ph; *h = pw; }
    else { *w = pw; *h = ph; }
    return true;
}

static struct gfx_image *pdf_render(struct doc *d, int i, float scale, char *err, size_t errlen)
{
    struct pdf *pdf = d->priv;
    float m[6];
    int w, h;
    page_matrix(pdf, i, scale, m, &w, &h);
    if (w <= 0 || h <= 0 || (size_t)w * (size_t)h > 40u << 20) { ksnprintf(err, errlen, "page too large"); return NULL; }
    struct gfx_image *img = calloc(1, sizeof(*img));
    if (!img) return NULL;
    img->w = w; img->h = h;
    img->gray = malloc((size_t)w * (size_t)h);
    if (!img->gray) { free(img); ksnprintf(err, errlen, "out of memory"); return NULL; }
    memset(img->gray, 255, (size_t)w * (size_t)h);
    struct canvas c = { img->gray, w, h };
    size_t len;
    uint8_t *content = page_contents(pdf, i, &len);
    if (content) {
        struct interp it;
        interp_init(&it, pdf, i, scale, &c);
        it.draw = true;
        run(&it, content, len, pdf->page_res[i]);
        interp_free(&it);
        free(content);
    }
    return img;
}

static char *pdf_text(struct doc *d, int i)
{
    struct pdf *pdf = d->priv;
    if (i < 0 || i >= pdf->npages) return NULL;
    size_t len;
    uint8_t *content = page_contents(pdf, i, &len);
    if (!content) return NULL;
    struct sbuf b = { 0 };
    struct canvas c = { NULL, 1, 1 };
    struct interp it;
    interp_init(&it, pdf, i, 1, &c);
    it.draw = false;
    it.text = &b;
    run(&it, content, len, pdf->page_res[i]);
    interp_free(&it);
    free(content);
    return sb_finish(&b, NULL);
}

const struct doc_ops doc_pdf_ops = {
    .format = "pdf", .open = pdf_doc_open, .close = pdf_doc_close, .page_count = pdf_count,
    .page_size = pdf_size, .render = pdf_render, .page_text = pdf_text,
};
