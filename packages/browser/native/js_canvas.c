/*
 * GlyphexOS web engine: <canvas> 2D context for scripts.
 *
 * Each canvas has an RGBA bitmap. Paths are flattened to polygons in device
 * space (the current transform applied as they are built) and filled with an
 * anti-aliased scanline rasterizer (4 sub-rows, exact horizontal coverage,
 * nonzero or even-odd). Strokes become polygons. Text uses the system's
 * TrueType fonts. Compositing implements source-over, the other Porter-Duff
 * operators and the separable blend modes. toDataURL() encodes PNG.
 *
 * The bitmap is not shown on the page (the engine paints gray images only);
 * canvases matter for the scripts that draw into them and read them back.
 */
#define LOG_TAG "web"
#include "js_internal.h"
#include <glyphex/ttf.h>
#include <glyphex/gfx.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_DIM 4096

unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len);

struct pt { float x, y; };
struct subpath { struct pt *p; int n, cap; bool closed; };

struct paint {                 /* a fill or stroke style */
    float r, g, b, a;          /* solid colour, 0..1 */
    int   grad;                /* 0 none, 1 linear, 2 radial */
    float g0x, g0y, g0r, g1x, g1y, g1r;
    int   nstops;
    float stop[16][5];         /* offset, r, g, b, a */
};

struct cstate {
    float m[6];                /* a b c d e f */
    struct paint fill, stroke;
    float alpha, line_width;
    int   op;
    char  font[96];
    int   align, baseline;
    float clip[4];             /* device rect x0 y0 x1 y1 */
};

struct canvas {
    struct node *node;
    int w, h;
    uint8_t *px;               /* RGBA, straight alpha */
    struct cstate st, stack[32];
    int sp;
    struct subpath *sub;
    int nsub, capsub;
    struct pt start, cur;
    bool has_cur;
    JSValue ctxobj;
    struct canvas *next;
};

enum { OP_SRC_OVER, OP_DST_OVER, OP_COPY, OP_XOR, OP_DST_OUT, OP_DST_IN, OP_SRC_IN, OP_SRC_OUT, OP_SRC_ATOP,
       OP_DST_ATOP, OP_LIGHTER, OP_MULTIPLY, OP_SCREEN, OP_OVERLAY, OP_DARKEN, OP_LIGHTEN, OP_DIFFERENCE,
       OP_EXCLUSION, OP_HARD_LIGHT, OP_COUNT };
static const char *const op_names[OP_COUNT] = { "source-over", "destination-over", "copy", "xor", "destination-out",
    "destination-in", "source-in", "source-out", "source-atop", "destination-atop", "lighter", "multiply", "screen",
    "overlay", "darken", "lighten", "difference", "exclusion", "hard-light" };

/* ------------------------------------------------------------ colours */

static const struct { const char *n; uint32_t rgb; } named_colors[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "cyan", 0x00FFFF }, { "aqua", 0x00FFFF }, { "magenta", 0xFF00FF }, { "fuchsia", 0xFF00FF },
    { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 }, { "olive", 0x808000 },
    { "lime", 0x00FF00 }, { "navy", 0x000080 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "orange", 0xFFA500 },
    { "pink", 0xFFC0CB }, { "brown", 0xA52A2A }, { "gold", 0xFFD700 }, { "indigo", 0x4B0082 }, { "violet", 0xEE82EE },
    { "lightgray", 0xD3D3D3 }, { "darkgray", 0xA9A9A9 }, { "coral", 0xFF7F50 }, { "tomato", 0xFF6347 },
    { "salmon", 0xFA8072 }, { "khaki", 0xF0E68C }, { "plum", 0xDDA0DD }, { "orchid", 0xDA70D6 }, { "tan", 0xD2B48C },
};

static float hue2(float p, float q, float t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

static bool parse_color(const char *s, float *r, float *g, float *b, float *a)
{
    while (isspace((unsigned char)*s)) s++;
    *a = 1;
    if (*s == '#') {
        s++;
        size_t n = strspn(s, "0123456789abcdefABCDEF");
        unsigned v = (unsigned)strtoul(s, NULL, 16);
        if (n == 3 || n == 4) {
            unsigned k = n == 4 ? v >> 4 : v;
            *r = ((k >> 8) & 15) * 17 / 255.0f; *g = ((k >> 4) & 15) * 17 / 255.0f; *b = (k & 15) * 17 / 255.0f;
            if (n == 4) *a = (v & 15) * 17 / 255.0f;
            return true;
        }
        if (n == 6 || n == 8) {
            unsigned k = n == 8 ? v >> 8 : v;
            *r = ((k >> 16) & 255) / 255.0f; *g = ((k >> 8) & 255) / 255.0f; *b = (k & 255) / 255.0f;
            if (n == 8) *a = (v & 255) / 255.0f;
            return true;
        }
        return false;
    }
    if (!strncasecmp(s, "rgb", 3) || !strncasecmp(s, "hsl", 3)) {
        bool hsl = tolower((unsigned char)s[0]) == 'h';
        const char *p = strchr(s, '(');
        if (!p) return false;
        float v[4] = { 0, 0, 0, 1 };
        int k = 0;
        p++;
        while (k < 4 && *p && *p != ')') {
            while (*p == ' ' || *p == ',' || *p == '/') p++;
            char *e;
            float f = strtof(p, &e);
            if (e == p) break;
            if (*e == '%') { f = k == 3 ? f / 100 : hsl ? f / 100 : f * 2.55f; e++; }
            else if (hsl && k == 0 && !strncasecmp(e, "deg", 3)) e += 3;
            v[k++] = f;
            p = e;
        }
        if (k < 3) return false;
        if (hsl) {
            float h = fmodf(v[0], 360) / 360, sat = v[1], l = v[2];
            if (h < 0) h += 1;
            float q = l < 0.5f ? l * (1 + sat) : l + sat - l * sat, pp = 2 * l - q;
            *r = hue2(pp, q, h + 1.0f / 3); *g = hue2(pp, q, h); *b = hue2(pp, q, h - 1.0f / 3);
        } else { *r = v[0] / 255; *g = v[1] / 255; *b = v[2] / 255; }
        *a = v[3] < 0 ? 0 : v[3] > 1 ? 1 : v[3];
        if (*r > 1) *r = 1;
        if (*g > 1) *g = 1;
        if (*b > 1) *b = 1;
        return true;
    }
    if (!strcasecmp(s, "transparent")) { *r = *g = *b = *a = 0; return true; }
    for (size_t i = 0; i < sizeof(named_colors) / sizeof(named_colors[0]); i++)
        if (!strcasecmp(s, named_colors[i].n)) {
            uint32_t c = named_colors[i].rgb;
            *r = (c >> 16) / 255.0f; *g = ((c >> 8) & 255) / 255.0f; *b = (c & 255) / 255.0f;
            return true;
        }
    return false;
}

/* ------------------------------------------------------------ canvas objects */

static JSClassID ctx_class;

static struct canvas *canvas_for(struct js_page *jp, struct node *n, bool create)
{
    for (struct canvas *c = jp->canvases; c; c = c->next) if (c->node == n) return c;
    if (!create) return NULL;
    struct canvas *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->node = n;
    const char *w = node_attr(n, "width"), *h = node_attr(n, "height");
    c->w = w ? atoi(w) : 300;
    c->h = h ? atoi(h) : 150;
    if (c->w < 0 || c->w > MAX_DIM) c->w = 300;
    if (c->h < 0 || c->h > MAX_DIM) c->h = 150;
    c->px = calloc((size_t)(c->w ? c->w : 1) * (size_t)(c->h ? c->h : 1), 4);
    c->ctxobj = JS_UNDEFINED;
    c->next = jp->canvases;
    jp->canvases = c;
    return c;
}

static void reset_state(struct canvas *c)
{
    memset(&c->st, 0, sizeof(c->st));
    c->st.m[0] = c->st.m[3] = 1;
    c->st.fill.a = 1;
    c->st.stroke.a = 1;
    c->st.alpha = 1;
    c->st.line_width = 1;
    snprintf(c->st.font, sizeof(c->st.font), "10px sans-serif");
    c->st.clip[0] = c->st.clip[1] = 0;
    c->st.clip[2] = (float)c->w;
    c->st.clip[3] = (float)c->h;
    c->sp = 0;
}

static void path_clear(struct canvas *c)
{
    for (int i = 0; i < c->nsub; i++) free(c->sub[i].p);
    c->nsub = 0;
    c->has_cur = false;
}

static void resize(struct canvas *c, int w, int h)
{
    if (w < 0 || w > MAX_DIM) w = 300;
    if (h < 0 || h > MAX_DIM) h = 150;
    free(c->px);
    c->w = w;
    c->h = h;
    c->px = calloc((size_t)(w ? w : 1) * (size_t)(h ? h : 1), 4);
    path_clear(c);
    reset_state(c);
}

static struct canvas *C(JSContext *ctx, JSValueConst v) { return JS_GetOpaque(v, ctx_class); }

#define THIS_C()                                                         \
    struct canvas *c = C(ctx, this_val);                                 \
    if (!c || !c->px) return JS_ThrowTypeError(ctx, "Illegal invocation")

static float argf(JSContext *ctx, int argc, JSValueConst *argv, int i, float def)
{
    double d;
    if (i >= argc || JS_ToFloat64(ctx, &d, argv[i])) return def;
    return (float)d;
}

/* ------------------------------------------------------------ paths */

static void xf(const struct canvas *c, float x, float y, float *ox, float *oy)
{
    const float *m = c->st.m;
    *ox = m[0] * x + m[2] * y + m[4];
    *oy = m[1] * x + m[3] * y + m[5];
}

static struct subpath *cur_sub(struct canvas *c)
{
    if (!c->nsub) return NULL;
    return &c->sub[c->nsub - 1];
}

static void add_pt(struct subpath *s, float x, float y)
{
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 16;
        struct pt *np = realloc(s->p, sizeof(*np) * (size_t)nc);
        if (!np) return;
        s->p = np;
        s->cap = nc;
    }
    s->p[s->n++] = (struct pt){ x, y };
}

static void move_to(struct canvas *c, float x, float y)
{
    if (c->nsub == c->capsub) {
        int nc = c->capsub ? c->capsub * 2 : 8;
        struct subpath *ns = realloc(c->sub, sizeof(*ns) * (size_t)nc);
        if (!ns) return;
        c->sub = ns;
        c->capsub = nc;
    }
    struct subpath *s = &c->sub[c->nsub++];
    memset(s, 0, sizeof(*s));
    float dx, dy;
    xf(c, x, y, &dx, &dy);
    add_pt(s, dx, dy);
    c->start = c->cur = (struct pt){ x, y };
    c->has_cur = true;
}

static void line_to(struct canvas *c, float x, float y)
{
    if (!c->has_cur || !c->nsub || cur_sub(c)->closed) { move_to(c, x, y); return; }
    float dx, dy;
    xf(c, x, y, &dx, &dy);
    add_pt(cur_sub(c), dx, dy);
    c->cur = (struct pt){ x, y };
}

static int curve_steps(struct canvas *c, float len)
{
    float sc = sqrtf(fabsf(c->st.m[0] * c->st.m[3] - c->st.m[1] * c->st.m[2]));
    int n = (int)(len * sc / 3) + 4;
    return n > 200 ? 200 : n;
}

static void arc(struct canvas *c, float cx, float cy, float rx, float ry, float rot, float a0, float a1, bool ccw)
{
    float sweep = a1 - a0;
    const float tau = 6.2831853f;
    if (!ccw) { if (sweep >= tau) sweep = tau; else { sweep = fmodf(sweep, tau); if (sweep < 0) sweep += tau; } }
    else { if (-sweep >= tau) sweep = -tau; else { sweep = fmodf(sweep, tau); if (sweep > 0) sweep -= tau; } }
    int n = curve_steps(c, fabsf(sweep) * (rx > ry ? rx : ry));
    float cr = cosf(rot), sr = sinf(rot);
    for (int i = 0; i <= n; i++) {
        float t = a0 + sweep * (float)i / (float)n;
        float x = rx * cosf(t), y = ry * sinf(t);
        float px = cx + x * cr - y * sr, py = cy + x * sr + y * cr;
        if (i == 0 && (!c->has_cur || !c->nsub)) move_to(c, px, py); else line_to(c, px, py);
    }
}

static void bezier(struct canvas *c, float x1, float y1, float x2, float y2, float x3, float y3, bool quad)
{
    float x0 = c->cur.x, y0 = c->cur.y;
    float len = hypotf(x1 - x0, y1 - y0) + hypotf(x2 - x1, y2 - y1) + (quad ? 0 : hypotf(x3 - x2, y3 - y2));
    int n = curve_steps(c, len);
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t, x, y;
        if (quad) { x = u * u * x0 + 2 * u * t * x1 + t * t * x2; y = u * u * y0 + 2 * u * t * y1 + t * t * y2; }
        else {
            x = u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3;
            y = u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3;
        }
        line_to(c, x, y);
    }
}

/* ------------------------------------------------------------ rasterizer */

struct edge { float x0, y0, x1, y1; int dir; };

static void paint_at(const struct paint *pt, float x, float y, float *r, float *g, float *b, float *a)
{
    if (!pt->grad || pt->nstops == 0) { *r = pt->r; *g = pt->g; *b = pt->b; *a = pt->a; return; }
    float t;
    if (pt->grad == 1) {
        float dx = pt->g1x - pt->g0x, dy = pt->g1y - pt->g0y, l2 = dx * dx + dy * dy;
        t = l2 > 0 ? ((x - pt->g0x) * dx + (y - pt->g0y) * dy) / l2 : 0;
    } else {
        float d = hypotf(x - pt->g1x, y - pt->g1y);
        t = pt->g1r > pt->g0r ? (d - pt->g0r) / (pt->g1r - pt->g0r) : 0;
    }
    if (t <= pt->stop[0][0]) { *r = pt->stop[0][1]; *g = pt->stop[0][2]; *b = pt->stop[0][3]; *a = pt->stop[0][4]; return; }
    for (int i = 1; i < pt->nstops; i++) {
        if (t <= pt->stop[i][0]) {
            float span = pt->stop[i][0] - pt->stop[i - 1][0];
            float f = span > 0 ? (t - pt->stop[i - 1][0]) / span : 1;
            *r = pt->stop[i - 1][1] + (pt->stop[i][1] - pt->stop[i - 1][1]) * f;
            *g = pt->stop[i - 1][2] + (pt->stop[i][2] - pt->stop[i - 1][2]) * f;
            *b = pt->stop[i - 1][3] + (pt->stop[i][3] - pt->stop[i - 1][3]) * f;
            *a = pt->stop[i - 1][4] + (pt->stop[i][4] - pt->stop[i - 1][4]) * f;
            return;
        }
    }
    int l = pt->nstops - 1;
    *r = pt->stop[l][1]; *g = pt->stop[l][2]; *b = pt->stop[l][3]; *a = pt->stop[l][4];
}

static float blend1(int op, float cb, float cs)
{
    switch (op) {
    case OP_MULTIPLY: return cb * cs;
    case OP_SCREEN: return cb + cs - cb * cs;
    case OP_OVERLAY: return cb <= 0.5f ? 2 * cb * cs : 1 - 2 * (1 - cb) * (1 - cs);
    case OP_HARD_LIGHT: return cs <= 0.5f ? 2 * cb * cs : 1 - 2 * (1 - cb) * (1 - cs);
    case OP_DARKEN: return cb < cs ? cb : cs;
    case OP_LIGHTEN: return cb > cs ? cb : cs;
    case OP_DIFFERENCE: return fabsf(cb - cs);
    case OP_EXCLUSION: return cb + cs - 2 * cb * cs;
    default: return cs;
    }
}

/* composite one pixel: source colour (straight) with coverage-scaled alpha as */
static void comp(struct canvas *c, int x, int y, float sr, float sg, float sb, float as)
{
    uint8_t *d = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
    float br = d[0] / 255.0f, bg = d[1] / 255.0f, bb = d[2] / 255.0f, ab = d[3] / 255.0f;
    int op = c->st.op;
    float r, g, b, ao;
    if (op >= OP_MULTIPLY) {
        sr = (1 - ab) * sr + ab * blend1(op, br, sr);
        sg = (1 - ab) * sg + ab * blend1(op, bg, sg);
        sb = (1 - ab) * sb + ab * blend1(op, bb, sb);
        op = OP_SRC_OVER;
    }
    float fs, fb;                                     /* Porter-Duff factors */
    switch (op) {
    case OP_DST_OVER: fs = 1 - ab; fb = 1; break;
    case OP_COPY: fs = 1; fb = 0; break;
    case OP_XOR: fs = 1 - ab; fb = 1 - as; break;
    case OP_DST_OUT: fs = 0; fb = 1 - as; break;
    case OP_DST_IN: fs = 0; fb = as; break;
    case OP_SRC_IN: fs = ab; fb = 0; break;
    case OP_SRC_OUT: fs = 1 - ab; fb = 0; break;
    case OP_SRC_ATOP: fs = ab; fb = 1 - as; break;
    case OP_DST_ATOP: fs = 1 - ab; fb = as; break;
    case OP_LIGHTER: fs = 1; fb = 1; break;
    default: fs = 1; fb = 1 - as; break;
    }
    ao = as * fs + ab * fb;
    if (ao > 1) ao = 1;
    if (ao <= 0) { d[0] = d[1] = d[2] = d[3] = 0; return; }
    r = (sr * as * fs + br * ab * fb) / ao;
    g = (sg * as * fs + bg * ab * fb) / ao;
    b = (sb * as * fs + bb * ab * fb) / ao;
    d[0] = (uint8_t)lroundf((r > 1 ? 1 : r) * 255);
    d[1] = (uint8_t)lroundf((g > 1 ? 1 : g) * 255);
    d[2] = (uint8_t)lroundf((b > 1 ? 1 : b) * 255);
    d[3] = (uint8_t)lroundf(ao * 255);
}

static int cmp_x(const void *a, const void *b)
{
    float x = ((const float *)a)[0], y = ((const float *)b)[0];
    return x < y ? -1 : x > y;
}

/* Fill polygons (given as edges) with a paint. */
static void raster_edges(struct canvas *c, struct edge *e, int ne, bool evenodd, const struct paint *pt)
{
    if (!ne) return;
    float ymin = 1e30f, ymax = -1e30f;
    for (int i = 0; i < ne; i++) {
        float a = e[i].y0 < e[i].y1 ? e[i].y0 : e[i].y1, b = e[i].y0 > e[i].y1 ? e[i].y0 : e[i].y1;
        if (a < ymin) ymin = a;
        if (b > ymax) ymax = b;
    }
    int cy0 = (int)floorf(c->st.clip[1]), cy1 = (int)ceilf(c->st.clip[3]);
    int cx0 = (int)floorf(c->st.clip[0]), cx1 = (int)ceilf(c->st.clip[2]);
    if (cx0 < 0) cx0 = 0;
    if (cx1 > c->w) cx1 = c->w;
    int y0 = (int)floorf(ymin), y1 = (int)ceilf(ymax);
    if (y0 < cy0) y0 = cy0;
    if (y0 < 0) y0 = 0;
    if (y1 > cy1) y1 = cy1;
    if (y1 > c->h) y1 = c->h;
    if (cx1 <= cx0 || y1 <= y0) return;
    float *cov = calloc((size_t)c->w + 2, sizeof(float));
    float (*xs)[2] = malloc(sizeof(*xs) * (size_t)ne);
    if (!cov || !xs) { free(cov); free(xs); return; }
    for (int y = y0; y < y1; y++) {
        bool any = false;
        int minx = c->w, maxx = 0;
        for (int sub = 0; sub < 4; sub++) {
            float sy = (float)y + 0.125f + 0.25f * (float)sub;
            int nx = 0;
            for (int i = 0; i < ne; i++) {
                const struct edge *E = &e[i];
                float a = E->y0, b = E->y1;
                if ((sy < a) == (sy < b)) continue;
                float t = (sy - a) / (b - a);
                xs[nx][0] = E->x0 + (E->x1 - E->x0) * t;
                xs[nx][1] = (float)E->dir;
                nx++;
            }
            if (nx < 2) continue;
            qsort(xs, (size_t)nx, sizeof(xs[0]), cmp_x);
            int wind = 0;
            for (int i = 0; i + 1 < nx; i++) {
                wind += (int)xs[i][1];
                bool in = evenodd ? (wind & 1) : wind != 0;
                if (!in) continue;
                float xa = xs[i][0], xb = xs[i + 1][0];
                if (xa < cx0) xa = (float)cx0;
                if (xb > cx1) xb = (float)cx1;
                if (xb <= xa) continue;
                int ia = (int)floorf(xa), ib = (int)floorf(xb);
                any = true;
                if (ia < minx) minx = ia;
                if (ib > maxx) maxx = ib;
                if (ia == ib) { cov[ia] += (xb - xa) * 0.25f; continue; }
                cov[ia] += ((float)(ia + 1) - xa) * 0.25f;
                for (int k = ia + 1; k < ib; k++) cov[k] += 0.25f;
                if (ib < c->w) cov[ib] += (xb - (float)ib) * 0.25f;
            }
        }
        if (!any) continue;
        if (maxx >= c->w) maxx = c->w - 1;
        for (int x = minx; x <= maxx; x++) {
            float k = cov[x];
            cov[x] = 0;
            if (k <= 0.001f) continue;
            if (k > 1) k = 1;
            float r, g, b, a;
            paint_at(pt, (float)x + 0.5f, (float)y + 0.5f, &r, &g, &b, &a);
            comp(c, x, y, r, g, b, a * k * c->st.alpha);
        }
    }
    free(cov);
    free(xs);
}

static int path_edges(struct canvas *c, struct edge **out)
{
    int n = 0;
    for (int i = 0; i < c->nsub; i++) n += c->sub[i].n;
    struct edge *e = malloc(sizeof(*e) * (size_t)(n + 1));
    if (!e) { *out = NULL; return 0; }
    int k = 0;
    for (int i = 0; i < c->nsub; i++) {
        const struct subpath *s = &c->sub[i];
        for (int j = 0; j < s->n && s->n > 1; j++) {
            struct pt a = s->p[j], b = s->p[(j + 1) % s->n];
            if (a.y == b.y) continue;
            e[k++] = (struct edge){ a.x, a.y, b.x, b.y, b.y > a.y ? 1 : -1 };
        }
    }
    *out = e;
    return k;
}

static void add_quad(struct edge **e, int *n, int *cap, struct pt *q, int np)
{
    for (int j = 0; j < np; j++) {
        struct pt a = q[j], b = q[(j + 1) % np];
        if (a.y == b.y) continue;
        if (*n == *cap) {
            int nc = *cap ? *cap * 2 : 64;
            struct edge *ne = realloc(*e, sizeof(**e) * (size_t)nc);
            if (!ne) return;
            *e = ne;
            *cap = nc;
        }
        (*e)[(*n)++] = (struct edge){ a.x, a.y, b.x, b.y, b.y > a.y ? 1 : -1 };
    }
}

static void stroke_path(struct canvas *c)
{
    float sc = sqrtf(fabsf(c->st.m[0] * c->st.m[3] - c->st.m[1] * c->st.m[2]));
    float hw = c->st.line_width * sc / 2;
    if (hw < 0.3f) hw = 0.3f;
    struct edge *e = NULL;
    int n = 0, cap = 0;
    for (int i = 0; i < c->nsub; i++) {
        const struct subpath *s = &c->sub[i];
        int segs = s->closed ? s->n : s->n - 1;
        for (int j = 0; j < segs; j++) {
            struct pt a = s->p[j], b = s->p[(j + 1) % s->n];
            float dx = b.x - a.x, dy = b.y - a.y, l = hypotf(dx, dy);
            if (l < 1e-4f) continue;
            float nx = -dy / l * hw, ny = dx / l * hw;
            struct pt q[4] = { { a.x + nx, a.y + ny }, { b.x + nx, b.y + ny }, { b.x - nx, b.y - ny }, { a.x - nx, a.y - ny } };
            if (q[0].x * 0 == 0) {
                /* orient consistently so overlaps add up under nonzero */
                float area = 0;
                for (int k = 0; k < 4; k++) area += q[k].x * q[(k + 1) % 4].y - q[(k + 1) % 4].x * q[k].y;
                if (area < 0) { struct pt t = q[1]; q[1] = q[3]; q[3] = t; }
            }
            add_quad(&e, &n, &cap, q, 4);
            if (hw > 1) {                             /* round joins */
                struct pt circ[12];
                for (int k = 0; k < 12; k++) circ[k] = (struct pt){ b.x + hw * cosf(k * 0.5236f), b.y + hw * sinf(k * 0.5236f) };
                add_quad(&e, &n, &cap, circ, 12);
            }
        }
    }
    raster_edges(c, e, n, false, &c->st.stroke);
    free(e);
}

static bool point_in_path(struct canvas *c, float x, float y, bool evenodd)
{
    struct edge *e;
    int n = path_edges(c, &e);
    int wind = 0;
    for (int i = 0; i < n; i++) {
        if ((y < e[i].y0) == (y < e[i].y1)) continue;
        float t = (y - e[i].y0) / (e[i].y1 - e[i].y0);
        if (e[i].x0 + (e[i].x1 - e[i].x0) * t > x) wind += e[i].dir;
    }
    free(e);
    return evenodd ? (wind & 1) : wind != 0;
}

/* ------------------------------------------------------------ text */

static struct tface *faces[4];

static struct tface *face_for(const char *family, bool bold, bool italic)
{
    int slot = (bold ? 1 : 0) | (italic ? 2 : 0);
    bool serif = ci_str(family, "serif") && !ci_str(family, "sans");
    serif = serif || ci_str(family, "times") || ci_str(family, "georgia") || ci_str(family, "garamond");
    const char *fam = serif ? "Noto Serif" : "Noto Sans";
    static bool serif_slot[4];
    if (faces[slot] && serif_slot[slot] == serif) return faces[slot];
    ttf_registry_scan();
    const struct ttf_family *f = ttf_registry_find(fam);
    if (!f) f = ttf_registry_find("Noto Sans");
    if (!f) return NULL;
    const char *path = f->path[slot][0] ? f->path[slot] : f->path[0];
    if (faces[slot]) ttf_face_unref(faces[slot]);
    faces[slot] = ttf_face_load(path, NULL, 0);
    serif_slot[slot] = serif;
    return faces[slot];
}

/* "italic bold 12px/1.2 'Times New Roman', serif" */
static float parse_font(const char *f, bool *bold, bool *italic, const char **family)
{
    *bold = ci_str(f, "bold") != NULL || strstr(f, "700") || strstr(f, "800") || strstr(f, "900");
    *italic = ci_str(f, "italic") || ci_str(f, "oblique");
    float px = 10;
    const char *s = f;
    while (*s) {
        if (isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]))) {
            char *e;
            float v = strtof(s, &e);
            if (!strncasecmp(e, "px", 2)) { px = v; s = e + 2; break; }
            if (!strncasecmp(e, "pt", 2)) { px = v * 4 / 3; s = e + 2; break; }
            if (!strncasecmp(e, "em", 2) || !strncasecmp(e, "rem", 3)) { px = v * 16; s = e + 2; break; }
            if (*e == '%') { px = v * 16 / 100; s = e + 1; break; }
            s = e;
        } else s++;
    }
    if (*s == '/') { s++; while (*s && !isspace((unsigned char)*s)) s++; }
    while (isspace((unsigned char)*s)) s++;
    *family = s;
    return px > 0 && px < 2000 ? px : 10;
}

static float text_run(struct canvas *c, const char *s, size_t n, float x, float y, bool draw, bool stroke, float *asc,
                      float *desc)
{
    bool bold, italic;
    const char *fam;
    float px = parse_font(c->st.font, &bold, &italic, &fam);
    struct tface *face = face_for(fam, bold, italic);
    *asc = px * 0.77f;
    *desc = px * 0.23f;
    if (!face) return (float)n * px * 0.5f;
    float upm = (float)ttf_face_units_per_em(face);
    float sc = px / (upm > 0 ? upm : 1000);
    /* width first (alignment) */
    float w = 0;
    for (const char *q = s, *e = s + n; q < e;) {
        uint32_t cp = u8_next(&q, e);
        int g = ttf_face_glyph_index(face, cp);
        w += g ? (float)ttf_face_glyph_advance(face, g) * sc : px * 0.5f;
    }
    if (!draw) return w;
    int al = c->st.align;                             /* 0 start/left, 1 center, 2 right/end */
    if (al == 1) x -= w / 2;
    else if (al == 2) x -= w;
    int bl = c->st.baseline;                          /* 0 alphabetic, 1 top/hanging, 2 middle, 3 bottom/ideographic */
    if (bl == 1) y += *asc;
    else if (bl == 2) y += (*asc - *desc) / 2;
    else if (bl == 3) y -= *desc;
    const float *m = c->st.m;
    const struct paint *pt = stroke ? &c->st.stroke : &c->st.fill;
    float pen = x;
    for (const char *q = s, *e = s + n; q < e;) {
        uint32_t cp = u8_next(&q, e);
        int g = ttf_face_glyph_index(face, cp);
        if (!g) { pen += px * 0.5f; continue; }
        float gm[6] = { m[0] * sc, m[1] * sc, -m[2] * sc, -m[3] * sc, m[0] * pen + m[2] * y + m[4], m[1] * pen + m[3] * y + m[5] };
        int x0, y0, gw, gh;
        uint8_t *bm = ttf_glyph_bitmap(face, g, gm, &x0, &y0, &gw, &gh);
        if (bm) {
            for (int yy = 0; yy < gh; yy++) {
                int dy = y0 + yy;
                if (dy < 0 || dy >= c->h || dy < c->st.clip[1] || dy >= c->st.clip[3]) continue;
                for (int xx = 0; xx < gw; xx++) {
                    int dx = x0 + xx;
                    uint8_t k = bm[yy * gw + xx];
                    if (!k || dx < 0 || dx >= c->w || dx < c->st.clip[0] || dx >= c->st.clip[2]) continue;
                    float r, gg, b, a;
                    paint_at(pt, (float)dx + 0.5f, (float)dy + 0.5f, &r, &gg, &b, &a);
                    comp(c, dx, dy, r, gg, b, a * (k / 255.0f) * c->st.alpha);
                }
            }
            free(bm);
        }
        pen += (float)ttf_face_glyph_advance(face, g) * sc;
    }
    return w;
}

/* ------------------------------------------------------------ JS: properties */

enum { P_FILL, P_STROKE, P_ALPHA, P_LW, P_OP, P_FONT, P_ALIGN, P_BASELINE, P_CANVAS };

static void paint_to_js(JSContext *ctx, const struct paint *p, char *out, size_t n)
{
    (void)ctx;
    if (p->a >= 0.999f)
        snprintf(out, n, "#%02x%02x%02x", (int)lroundf(p->r * 255), (int)lroundf(p->g * 255), (int)lroundf(p->b * 255));
    else
        snprintf(out, n, "rgba(%d, %d, %d, %g)", (int)lroundf(p->r * 255), (int)lroundf(p->g * 255),
                 (int)lroundf(p->b * 255), (double)p->a);
}

static void set_paint(JSContext *ctx, struct paint *p, JSValueConst v)
{
    if (JS_IsString(v)) {
        const char *s = JS_ToCString(ctx, v);
        float r, g, b, a;
        if (s && parse_color(s, &r, &g, &b, &a)) { memset(p, 0, sizeof(*p)); p->r = r; p->g = g; p->b = b; p->a = a; }
        if (s) JS_FreeCString(ctx, s);
        return;
    }
    if (!JS_IsObject(v)) return;
    /* gradient objects from the prelude: { __grad: [type, x0, y0, r0, x1, y1, r1], __stops: [[off, "color"], ...] } */
    JSValue g = JS_GetPropertyStr(ctx, v, "__grad");
    JSValue st = JS_GetPropertyStr(ctx, v, "__stops");
    if (JS_IsArray(ctx, g) && JS_IsArray(ctx, st)) {
        struct paint np = { 0 };
        double d[7] = { 0 };
        for (int i = 0; i < 7; i++) { JSValue x = JS_GetPropertyUint32(ctx, g, (uint32_t)i); JS_ToFloat64(ctx, &d[i], x); JS_FreeValue(ctx, x); }
        np.grad = d[0] == 2 ? 2 : 1;
        np.g0x = (float)d[1]; np.g0y = (float)d[2]; np.g0r = (float)d[3];
        np.g1x = (float)d[4]; np.g1y = (float)d[5]; np.g1r = (float)d[6];
        JSValue lv = JS_GetPropertyStr(ctx, st, "length");
        int32_t n = 0;
        JS_ToInt32(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        for (int i = 0; i < n && np.nstops < 16; i++) {
            JSValue s = JS_GetPropertyUint32(ctx, st, (uint32_t)i);
            JSValue o = JS_GetPropertyUint32(ctx, s, 0), col = JS_GetPropertyUint32(ctx, s, 1);
            double off = 0;
            JS_ToFloat64(ctx, &off, o);
            const char *cs = JS_ToCString(ctx, col);
            float r, gg, b, a;
            if (cs && parse_color(cs, &r, &gg, &b, &a)) {
                float *sp = np.stop[np.nstops++];
                sp[0] = (float)off; sp[1] = r; sp[2] = gg; sp[3] = b; sp[4] = a;
            }
            if (cs) JS_FreeCString(ctx, cs);
            JS_FreeValue(ctx, o); JS_FreeValue(ctx, col); JS_FreeValue(ctx, s);
        }
        /* the transform at the time of use: gradients are given in user space */
        *p = np;
        if (np.nstops) { p->r = np.stop[0][1]; p->g = np.stop[0][2]; p->b = np.stop[0][3]; p->a = np.stop[0][4]; }
    }
    JS_FreeValue(ctx, g);
    JS_FreeValue(ctx, st);
}

static JSValue c_get(JSContext *ctx, JSValueConst this_val, int magic)
{
    THIS_C();
    char b[100];
    switch (magic) {
    case P_FILL: paint_to_js(ctx, &c->st.fill, b, sizeof(b)); return JS_NewString(ctx, b);
    case P_STROKE: paint_to_js(ctx, &c->st.stroke, b, sizeof(b)); return JS_NewString(ctx, b);
    case P_ALPHA: return JS_NewFloat64(ctx, c->st.alpha);
    case P_LW: return JS_NewFloat64(ctx, c->st.line_width);
    case P_OP: return JS_NewString(ctx, op_names[c->st.op]);
    case P_FONT: return JS_NewString(ctx, c->st.font);
    case P_ALIGN: { static const char *const a[] = { "start", "center", "end" }; return JS_NewString(ctx, a[c->st.align]); }
    case P_BASELINE: { static const char *const a[] = { "alphabetic", "top", "middle", "bottom" }; return JS_NewString(ctx, a[c->st.baseline]); }
    case P_CANVAS: return js_wrap(js_of(ctx), c->node);
    }
    return JS_UNDEFINED;
}

static JSValue c_set(JSContext *ctx, JSValueConst this_val, JSValueConst v, int magic)
{
    THIS_C();
    switch (magic) {
    case P_FILL: set_paint(ctx, &c->st.fill, v); break;
    case P_STROKE: set_paint(ctx, &c->st.stroke, v); break;
    case P_ALPHA: { double d; if (!JS_ToFloat64(ctx, &d, v) && d >= 0 && d <= 1) c->st.alpha = (float)d; break; }
    case P_LW: { double d; if (!JS_ToFloat64(ctx, &d, v) && d > 0 && isfinite(d)) c->st.line_width = (float)d; break; }
    case P_OP: {
        const char *s = JS_ToCString(ctx, v);
        for (int i = 0; s && i < OP_COUNT; i++) if (!strcmp(s, op_names[i])) c->st.op = i;
        if (s) JS_FreeCString(ctx, s);
        break;
    }
    case P_FONT: { const char *s = JS_ToCString(ctx, v); if (s) { snprintf(c->st.font, sizeof(c->st.font), "%s", s); JS_FreeCString(ctx, s); } break; }
    case P_ALIGN: {
        const char *s = JS_ToCString(ctx, v);
        if (s) { c->st.align = !strcmp(s, "center") ? 1 : (!strcmp(s, "right") || !strcmp(s, "end")) ? 2 : 0; JS_FreeCString(ctx, s); }
        break;
    }
    case P_BASELINE: {
        const char *s = JS_ToCString(ctx, v);
        if (s) {
            c->st.baseline = (!strcmp(s, "top") || !strcmp(s, "hanging")) ? 1 : !strcmp(s, "middle") ? 2
                           : (!strcmp(s, "bottom") || !strcmp(s, "ideographic")) ? 3 : 0;
            JS_FreeCString(ctx, s);
        }
        break;
    }
    }
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ JS: methods */

static JSValue c_save(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_C();
    if (c->sp < 32) c->stack[c->sp++] = c->st;
    return JS_UNDEFINED;
}

static JSValue c_restore(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_C();
    if (c->sp > 0) c->st = c->stack[--c->sp];
    return JS_UNDEFINED;
}

enum { T_TRANSLATE, T_SCALE, T_ROTATE, T_TRANSFORM, T_SET, T_RESET };
static JSValue c_xform(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    THIS_C();
    float *m = c->st.m;
    float a = 1, b = 0, cc = 0, d = 1, e = 0, f = 0;
    switch (magic) {
    case T_TRANSLATE: e = argf(ctx, argc, argv, 0, 0); f = argf(ctx, argc, argv, 1, 0); break;
    case T_SCALE: a = argf(ctx, argc, argv, 0, 1); d = argf(ctx, argc, argv, 1, 1); break;
    case T_ROTATE: { float t = argf(ctx, argc, argv, 0, 0); a = cosf(t); b = sinf(t); cc = -b; d = a; break; }
    case T_TRANSFORM: case T_SET:
        if (argc == 1 && JS_IsObject(argv[0])) {      /* setTransform(DOMMatrix) */
            static const char *const k[6] = { "a", "b", "c", "d", "e", "f" };
            float v[6];
            for (int i = 0; i < 6; i++) { JSValue x = JS_GetPropertyStr(ctx, argv[0], k[i]); double dd = i == 0 || i == 3; JS_ToFloat64(ctx, &dd, x); JS_FreeValue(ctx, x); v[i] = (float)dd; }
            a = v[0]; b = v[1]; cc = v[2]; d = v[3]; e = v[4]; f = v[5];
        } else {
            a = argf(ctx, argc, argv, 0, 1); b = argf(ctx, argc, argv, 1, 0); cc = argf(ctx, argc, argv, 2, 0);
            d = argf(ctx, argc, argv, 3, 1); e = argf(ctx, argc, argv, 4, 0); f = argf(ctx, argc, argv, 5, 0);
        }
        if (magic == T_SET) { m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0; }
        break;
    case T_RESET: m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0; return JS_UNDEFINED;
    }
    float n[6] = { m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * cc + m[2] * d, m[1] * cc + m[3] * d,
                   m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5] };
    memcpy(m, n, sizeof(n));
    return JS_UNDEFINED;
}

static JSValue c_get_transform(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_C();
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < 6; i++) JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewFloat64(ctx, c->st.m[i]));
    return a;
}

enum { R_FILL, R_STROKE, R_CLEAR };
static JSValue c_rect_op(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    THIS_C();
    float x = argf(ctx, argc, argv, 0, 0), y = argf(ctx, argc, argv, 1, 0), w = argf(ctx, argc, argv, 2, 0), h = argf(ctx, argc, argv, 3, 0);
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return JS_UNDEFINED;
    /* use a temporary path so the current one is kept */
    struct subpath *saved = c->sub;
    int ns = c->nsub, cs = c->capsub;
    bool hc = c->has_cur;
    struct pt st = c->start, cu = c->cur;
    c->sub = NULL; c->nsub = c->capsub = 0; c->has_cur = false;
    move_to(c, x, y); line_to(c, x + w, y); line_to(c, x + w, y + h); line_to(c, x, y + h);
    if (c->nsub) c->sub[c->nsub - 1].closed = true;
    if (magic == R_CLEAR) {
        int saved_op = c->st.op;
        float sa = c->st.alpha;
        struct paint sf = c->st.fill;
        c->st.op = OP_COPY; c->st.alpha = 1;
        memset(&c->st.fill, 0, sizeof(c->st.fill));
        struct edge *e;
        int n = path_edges(c, &e);
        raster_edges(c, e, n, false, &c->st.fill);
        free(e);
        c->st.op = saved_op; c->st.alpha = sa; c->st.fill = sf;
    } else if (magic == R_FILL) {
        struct edge *e;
        int n = path_edges(c, &e);
        raster_edges(c, e, n, false, &c->st.fill);
        free(e);
    } else stroke_path(c);
    path_clear(c);
    free(c->sub);
    c->sub = saved; c->nsub = ns; c->capsub = cs; c->has_cur = hc; c->start = st; c->cur = cu;
    return JS_UNDEFINED;
}

enum { PA_BEGIN, PA_CLOSE, PA_MOVE, PA_LINE, PA_RECT, PA_ARC, PA_ELLIPSE, PA_QUAD, PA_BEZIER, PA_ARCTO, PA_RRECT };
static JSValue c_path(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    THIS_C();
    float a[8];
    for (int i = 0; i < 8; i++) a[i] = argf(ctx, argc, argv, i, 0);
    for (int i = 0; i < argc && i < 8; i++) if (!isfinite(a[i])) return JS_UNDEFINED;
    switch (magic) {
    case PA_BEGIN: path_clear(c); break;
    case PA_CLOSE:
        if (c->nsub && c->has_cur) { c->sub[c->nsub - 1].closed = true; c->cur = c->start; c->has_cur = false; }
        break;
    case PA_MOVE: move_to(c, a[0], a[1]); break;
    case PA_LINE: line_to(c, a[0], a[1]); break;
    case PA_RECT: case PA_RRECT:
        move_to(c, a[0], a[1]); line_to(c, a[0] + a[2], a[1]); line_to(c, a[0] + a[2], a[1] + a[3]); line_to(c, a[0], a[1] + a[3]);
        if (c->nsub) c->sub[c->nsub - 1].closed = true;
        c->has_cur = false;
        move_to(c, a[0], a[1]);
        break;
    case PA_ARC:
        if (a[2] < 0) return JS_ThrowRangeError(ctx, "IndexSizeError: negative radius");
        arc(c, a[0], a[1], a[2], a[2], 0, a[3], a[4], argc > 5 && JS_ToBool(ctx, argv[5]));
        break;
    case PA_ELLIPSE:
        arc(c, a[0], a[1], a[2], a[3], a[4], a[5], a[6], argc > 7 && JS_ToBool(ctx, argv[7]));
        break;
    case PA_QUAD: if (!c->has_cur) move_to(c, a[0], a[1]); bezier(c, a[0], a[1], a[2], a[3], 0, 0, true); break;
    case PA_BEZIER: if (!c->has_cur) move_to(c, a[0], a[1]); bezier(c, a[0], a[1], a[2], a[3], a[4], a[5], false); break;
    case PA_ARCTO: line_to(c, a[0], a[1]); break;    /* approximation: corner without rounding */
    }
    return JS_UNDEFINED;
}

static bool rule_evenodd(JSContext *ctx, int argc, JSValueConst *argv)
{
    for (int i = 0; i < argc; i++) {
        if (!JS_IsString(argv[i])) continue;
        const char *s = JS_ToCString(ctx, argv[i]);
        bool eo = s && !strcmp(s, "evenodd");
        if (s) JS_FreeCString(ctx, s);
        return eo;
    }
    return false;
}

static JSValue c_fill(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    struct edge *e;
    int n = path_edges(c, &e);
    raster_edges(c, e, n, rule_evenodd(ctx, argc, argv), &c->st.fill);
    free(e);
    return JS_UNDEFINED;
}

static JSValue c_stroke(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_C();
    stroke_path(c);
    return JS_UNDEFINED;
}

static JSValue c_clip(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_C();
    /* bounding box of the path (approximation of an arbitrary clip) */
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (int i = 0; i < c->nsub; i++)
        for (int j = 0; j < c->sub[i].n; j++) {
            struct pt p = c->sub[i].p[j];
            if (p.x < x0) x0 = p.x;
            if (p.y < y0) y0 = p.y;
            if (p.x > x1) x1 = p.x;
            if (p.y > y1) y1 = p.y;
        }
    if (x1 < x0) { x0 = y0 = x1 = y1 = 0; }
    float *cl = c->st.clip;
    if (x0 > cl[0]) cl[0] = x0;
    if (y0 > cl[1]) cl[1] = y0;
    if (x1 < cl[2]) cl[2] = x1;
    if (y1 < cl[3]) cl[3] = y1;
    return JS_UNDEFINED;
}

static JSValue c_in_path(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    float x = argf(ctx, argc, argv, 0, 0), y = argf(ctx, argc, argv, 1, 0);
    return JS_NewBool(ctx, point_in_path(c, x + 0.0f, y + 0.0f, rule_evenodd(ctx, argc, argv)));
}

static JSValue c_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    THIS_C();
    if (argc < 3) return JS_UNDEFINED;
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s) return JS_EXCEPTION;
    float asc, desc;
    text_run(c, s, n, argf(ctx, argc, argv, 1, 0), argf(ctx, argc, argv, 2, 0), true, magic == 1, &asc, &desc);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue c_measure(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    size_t n = 0;
    const char *s = argc ? JS_ToCStringLen(ctx, &n, argv[0]) : NULL;
    float asc, desc;
    float w = text_run(c, s ? s : "", n, 0, 0, false, false, &asc, &desc);
    if (s) JS_FreeCString(ctx, s);
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "width", JS_NewFloat64(ctx, w));
    JS_SetPropertyStr(ctx, o, "actualBoundingBoxLeft", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, o, "actualBoundingBoxRight", JS_NewFloat64(ctx, w));
    JS_SetPropertyStr(ctx, o, "actualBoundingBoxAscent", JS_NewFloat64(ctx, asc));
    JS_SetPropertyStr(ctx, o, "actualBoundingBoxDescent", JS_NewFloat64(ctx, desc));
    JS_SetPropertyStr(ctx, o, "fontBoundingBoxAscent", JS_NewFloat64(ctx, asc * 1.15));
    JS_SetPropertyStr(ctx, o, "fontBoundingBoxDescent", JS_NewFloat64(ctx, desc * 1.15));
    return o;
}

static JSValue c_get_image_data(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    int x = (int)argf(ctx, argc, argv, 0, 0), y = (int)argf(ctx, argc, argv, 1, 0);
    int w = (int)argf(ctx, argc, argv, 2, 0), h = (int)argf(ctx, argc, argv, 3, 0);
    if (w <= 0 || h <= 0 || w > MAX_DIM || h > MAX_DIM) return JS_ThrowRangeError(ctx, "IndexSizeError");
    uint8_t *b = calloc((size_t)w * (size_t)h, 4);
    if (!b) return JS_ThrowOutOfMemory(ctx);
    for (int yy = 0; yy < h; yy++) {
        int sy = y + yy;
        if (sy < 0 || sy >= c->h) continue;
        for (int xx = 0; xx < w; xx++) {
            int sx = x + xx;
            if (sx < 0 || sx >= c->w) continue;
            memcpy(b + ((size_t)yy * w + xx) * 4, c->px + ((size_t)sy * c->w + sx) * 4, 4);
        }
    }
    JSValue ab = JS_NewArrayBufferCopy(ctx, b, (size_t)w * (size_t)h * 4);
    free(b);
    return ab;
}

static JSValue c_put_image_data(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    if (argc < 5) return JS_UNDEFINED;
    size_t n;
    bool mf;
    uint8_t *b = js_bytes_of(ctx, argv[0], &n, &mf);
    int w = (int)argf(ctx, argc, argv, 1, 0), h = (int)argf(ctx, argc, argv, 2, 0);
    int dx = (int)argf(ctx, argc, argv, 3, 0), dy = (int)argf(ctx, argc, argv, 4, 0);
    if (b && w > 0 && h > 0 && n >= (size_t)w * (size_t)h * 4) {
        for (int yy = 0; yy < h; yy++) {
            int ty = dy + yy;
            if (ty < 0 || ty >= c->h) continue;
            for (int xx = 0; xx < w; xx++) {
                int tx = dx + xx;
                if (tx < 0 || tx >= c->w) continue;
                memcpy(c->px + ((size_t)ty * c->w + tx) * 4, b + ((size_t)yy * w + xx) * 4, 4);
            }
        }
    }
    if (mf) free(b);
    return JS_UNDEFINED;
}

/* drawImage(img|canvas, dx, dy[, dw, dh]) or (src, sx, sy, sw, sh, dx, dy, dw, dh) */
static JSValue c_draw_image(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_C();
    struct js_page *jp = js_of(ctx);
    struct node *src = argc ? js_node(jp, argv[0]) : NULL;
    if (!src) return JS_UNDEFINED;
    int sw = 0, sh = 0;
    struct canvas *sc = NULL;
    struct gfx_image *gi = NULL;
    if (node_is(src, "canvas")) { sc = canvas_for(jp, src, true); if (sc) { sw = sc->w; sh = sc->h; } }
    else {
        const char *s = node_attr(src, "src");
        if (s) {
            char u[2048];
            url_resolve(jp->p->dom->base, s, u, sizeof(u));
            for (struct web_image *im = jp->p->images; im; im = im->next)
                if (!strcmp(im->url, u) && im->img) { gi = im->img; sw = gi->w; sh = gi->h; }
        }
    }
    if (sw <= 0 || sh <= 0) return JS_UNDEFINED;
    float sx = 0, sy = 0, sww = (float)sw, shh = (float)sh, dx, dy, dw, dh;
    if (argc >= 9) {
        sx = argf(ctx, argc, argv, 1, 0); sy = argf(ctx, argc, argv, 2, 0); sww = argf(ctx, argc, argv, 3, 0); shh = argf(ctx, argc, argv, 4, 0);
        dx = argf(ctx, argc, argv, 5, 0); dy = argf(ctx, argc, argv, 6, 0); dw = argf(ctx, argc, argv, 7, 0); dh = argf(ctx, argc, argv, 8, 0);
    } else {
        dx = argf(ctx, argc, argv, 1, 0); dy = argf(ctx, argc, argv, 2, 0);
        dw = argc >= 5 ? argf(ctx, argc, argv, 3, 0) : (float)sw;
        dh = argc >= 5 ? argf(ctx, argc, argv, 4, 0) : (float)sh;
    }
    if (dw == 0 || dh == 0) return JS_UNDEFINED;
    /* map destination pixels back (translation + scale of the transform only) */
    const float *m = c->st.m;
    float X0 = m[0] * dx + m[4], Y0 = m[3] * dy + m[5], X1 = m[0] * (dx + dw) + m[4], Y1 = m[3] * (dy + dh) + m[5];
    if (X1 < X0) { float t = X0; X0 = X1; X1 = t; }
    if (Y1 < Y0) { float t = Y0; Y0 = Y1; Y1 = t; }
    for (int y = (int)floorf(Y0); y < (int)ceilf(Y1); y++) {
        if (y < 0 || y >= c->h || y < c->st.clip[1] || y >= c->st.clip[3]) continue;
        for (int x = (int)floorf(X0); x < (int)ceilf(X1); x++) {
            if (x < 0 || x >= c->w || x < c->st.clip[0] || x >= c->st.clip[2]) continue;
            int ix = (int)(sx + ((float)x + 0.5f - X0) / (X1 - X0) * sww);
            int iy = (int)(sy + ((float)y + 0.5f - Y0) / (Y1 - Y0) * shh);
            if (ix < 0 || iy < 0 || ix >= sw || iy >= sh) continue;
            float r, g, b, a;
            if (sc) {
                const uint8_t *p = sc->px + ((size_t)iy * sc->w + ix) * 4;
                r = p[0] / 255.0f; g = p[1] / 255.0f; b = p[2] / 255.0f; a = p[3] / 255.0f;
            } else {
                r = g = b = gi->gray[(size_t)iy * gi->w + ix] / 255.0f;
                a = gi->alpha ? gi->alpha[(size_t)iy * gi->w + ix] / 255.0f : 1;
            }
            if (a > 0) comp(c, x, y, r, g, b, a * c->st.alpha);
        }
    }
    return JS_UNDEFINED;
}

static JSValue c_noop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry ctx_funcs[] = {
    JS_CGETSET_MAGIC_DEF("__fillStyle", c_get, c_set, P_FILL),
    JS_CGETSET_MAGIC_DEF("__strokeStyle", c_get, c_set, P_STROKE),
    JS_CGETSET_MAGIC_DEF("globalAlpha", c_get, c_set, P_ALPHA),
    JS_CGETSET_MAGIC_DEF("lineWidth", c_get, c_set, P_LW),
    JS_CGETSET_MAGIC_DEF("globalCompositeOperation", c_get, c_set, P_OP),
    JS_CGETSET_MAGIC_DEF("font", c_get, c_set, P_FONT),
    JS_CGETSET_MAGIC_DEF("textAlign", c_get, c_set, P_ALIGN),
    JS_CGETSET_MAGIC_DEF("textBaseline", c_get, c_set, P_BASELINE),
    JS_CGETSET_MAGIC_DEF("canvas", c_get, NULL, P_CANVAS),
    JS_CFUNC_DEF("save", 0, c_save),
    JS_CFUNC_DEF("restore", 0, c_restore),
    JS_CFUNC_MAGIC_DEF("translate", 2, c_xform, T_TRANSLATE),
    JS_CFUNC_MAGIC_DEF("scale", 2, c_xform, T_SCALE),
    JS_CFUNC_MAGIC_DEF("rotate", 1, c_xform, T_ROTATE),
    JS_CFUNC_MAGIC_DEF("transform", 6, c_xform, T_TRANSFORM),
    JS_CFUNC_MAGIC_DEF("setTransform", 6, c_xform, T_SET),
    JS_CFUNC_MAGIC_DEF("resetTransform", 0, c_xform, T_RESET),
    JS_CFUNC_DEF("__getTransform", 0, c_get_transform),
    JS_CFUNC_MAGIC_DEF("fillRect", 4, c_rect_op, R_FILL),
    JS_CFUNC_MAGIC_DEF("strokeRect", 4, c_rect_op, R_STROKE),
    JS_CFUNC_MAGIC_DEF("clearRect", 4, c_rect_op, R_CLEAR),
    JS_CFUNC_MAGIC_DEF("beginPath", 0, c_path, PA_BEGIN),
    JS_CFUNC_MAGIC_DEF("closePath", 0, c_path, PA_CLOSE),
    JS_CFUNC_MAGIC_DEF("moveTo", 2, c_path, PA_MOVE),
    JS_CFUNC_MAGIC_DEF("lineTo", 2, c_path, PA_LINE),
    JS_CFUNC_MAGIC_DEF("rect", 4, c_path, PA_RECT),
    JS_CFUNC_MAGIC_DEF("roundRect", 5, c_path, PA_RRECT),
    JS_CFUNC_MAGIC_DEF("arc", 6, c_path, PA_ARC),
    JS_CFUNC_MAGIC_DEF("ellipse", 8, c_path, PA_ELLIPSE),
    JS_CFUNC_MAGIC_DEF("quadraticCurveTo", 4, c_path, PA_QUAD),
    JS_CFUNC_MAGIC_DEF("bezierCurveTo", 6, c_path, PA_BEZIER),
    JS_CFUNC_MAGIC_DEF("arcTo", 5, c_path, PA_ARCTO),
    JS_CFUNC_DEF("fill", 1, c_fill),
    JS_CFUNC_DEF("stroke", 0, c_stroke),
    JS_CFUNC_DEF("clip", 1, c_clip),
    JS_CFUNC_DEF("isPointInPath", 3, c_in_path),
    JS_CFUNC_MAGIC_DEF("fillText", 4, c_text, 0),
    JS_CFUNC_MAGIC_DEF("strokeText", 4, c_text, 1),
    JS_CFUNC_DEF("measureText", 1, c_measure),
    JS_CFUNC_DEF("__getImageData", 4, c_get_image_data),
    JS_CFUNC_DEF("__putImageData", 5, c_put_image_data),
    JS_CFUNC_DEF("drawImage", 9, c_draw_image),
    JS_CFUNC_DEF("setLineDash", 1, c_noop),
    JS_CFUNC_DEF("drawFocusIfNeeded", 1, c_noop),
};

/* ------------------------------------------------------------ element side */

static JSValue n_context(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    struct node *n = argc ? js_node(jp, argv[0]) : NULL;
    if (!n) return JS_NULL;
    struct canvas *c = canvas_for(jp, n, true);
    if (!c) return JS_NULL;
    if (JS_IsUndefined(c->ctxobj)) {
        reset_state(c);
        JSValue proto = argc > 1 ? JS_DupValue(ctx, argv[1]) : JS_GetClassProto(ctx, ctx_class);
        c->ctxobj = JS_NewObjectProtoClass(ctx, proto, ctx_class);
        JS_FreeValue(ctx, proto);
        JS_SetOpaque(c->ctxobj, c);
    }
    return JS_DupValue(ctx, c->ctxobj);
}

static JSValue n_resize(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    struct node *n = argc ? js_node(jp, argv[0]) : NULL;
    if (!n) return JS_UNDEFINED;
    struct canvas *c = canvas_for(jp, n, false);
    const char *w = node_attr(n, "width"), *h = node_attr(n, "height");
    if (c) resize(c, w ? atoi(w) : 300, h ? atoi(h) : 150);
    return JS_UNDEFINED;
}

static JSValue n_data_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    struct node *n = argc ? js_node(jp, argv[0]) : NULL;
    if (!n) return JS_NewString(ctx, "data:,");
    struct canvas *c = canvas_for(jp, n, true);
    if (!c || c->w == 0 || c->h == 0) return JS_NewString(ctx, "data:,");
    int len = 0;
    unsigned char *png = png_encode_gray(c->px, c->w, c->h, c->w * 4, 4, &len);
    if (!png) return JS_NewString(ctx, "data:,");
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t ol = 22 + ((size_t)len + 2) / 3 * 4 + 1;
    char *o = malloc(ol);
    if (!o) { free(png); return JS_ThrowOutOfMemory(ctx); }
    size_t k = (size_t)snprintf(o, ol, "data:image/png;base64,");
    for (int i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)png[i] << 16 | (i + 1 < len ? (uint32_t)png[i + 1] << 8 : 0) | (i + 2 < len ? png[i + 2] : 0);
        o[k++] = t[(v >> 18) & 63];
        o[k++] = t[(v >> 12) & 63];
        o[k++] = i + 1 < len ? t[(v >> 6) & 63] : '=';
        o[k++] = i + 2 < len ? t[v & 63] : '=';
    }
    o[k] = 0;
    free(png);
    JSValue r = JS_NewStringLen(ctx, o, k);
    free(o);
    return r;
}

static JSClassDef ctx_class_def = { "CanvasRenderingContext2D", .finalizer = NULL };

void js_canvas_init(struct js_page *jp, JSValue gx)
{
    JSContext *ctx = jp->ctx;
    if (!ctx_class) JS_NewClassID(&ctx_class);
    jp->ctx2d_class = ctx_class;
    JS_NewClass(jp->rt, ctx_class, &ctx_class_def);
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, ctx_funcs, (int)(sizeof(ctx_funcs) / sizeof(ctx_funcs[0])));
    JS_SetClassProto(ctx, ctx_class, JS_DupValue(ctx, proto));
    JS_SetPropertyStr(ctx, gx, "Context2DProto", proto);
    JS_SetPropertyStr(ctx, gx, "canvasContext", JS_NewCFunction(ctx, n_context, "canvasContext", 2));
    JS_SetPropertyStr(ctx, gx, "canvasResize", JS_NewCFunction(ctx, n_resize, "canvasResize", 1));
    JS_SetPropertyStr(ctx, gx, "canvasDataURL", JS_NewCFunction(ctx, n_data_url, "canvasDataURL", 2));
}

void js_canvas_free(struct js_page *jp)
{
    while (jp->canvases) {
        struct canvas *c = jp->canvases;
        jp->canvases = c->next;
        path_clear(c);
        free(c->sub);
        free(c->px);
        if (!JS_IsUndefined(c->ctxobj)) { JS_SetOpaque(c->ctxobj, NULL); JS_FreeValue(jp->ctx, c->ctxobj); }
        free(c);
    }
}
