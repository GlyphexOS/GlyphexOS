/*
 * GlyphexOS web engine: layout.
 *
 * Turns the styled DOM into a display list (struct layout) in device pixels
 * for one viewport width:
 *   - block flow with sibling margin collapsing, auto margins, min/max sizes,
 *     box-sizing, floats (left/right, clear, text flowing around them);
 *   - inline flow: words, collapsible spaces, white-space modes, line
 *     breaking (long words split), text-align incl. justify, vertical-align
 *     sub/super/middle, inline-blocks / images / form controls as atoms;
 *   - lists (bullets, numbers, letters, roman), tables (auto column widths
 *     from min/max content, colspan), flexbox (row/column, wrap, grow/shrink,
 *     justify-content, align-items center/end, gap), simple grids (N equal
 *     columns), absolute positioning against the nearest positioned
 *     ancestor, overflow clipping, ::before/::after text.
 * Fixed / sticky boxes are dropped when the "hide fixed bars" option is on
 * (cookie banners and app bars waste e-ink space).
 *
 * Atoms (inline-blocks, flex items, table cells needing alignment) are laid
 * out at a provisional position and then moved with translate(), which
 * shifts the display items, line marks and clip rectangles they produced.
 */
#include "web_internal.h"
#include <glyphex/ttf.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ fonts */

struct fkey { uint8_t fam, bold, italic; uint16_t px; struct tfont *f; };
static struct fkey fcache[160];
static int nfc;

static const char *family_name(int f)
{
    return f == FF_SERIF ? "Noto Serif" : f == FF_MONO ? "Liberation Mono" : "Noto Sans";
}

struct tfont *web_font(int family, float px, bool bold, bool italic)
{
    uint16_t p = (uint16_t)(px < 12 ? 12 : px > 200 ? 200 : px + 0.5f);
    for (int i = 0; i < nfc; i++)
        if (fcache[i].fam == family && fcache[i].px == p && fcache[i].bold == bold && fcache[i].italic == italic)
            return fcache[i].f;
    struct tfont *f = ttf_family_font(family_name(family), p, bold, italic, 1);
    if (!f && family != FF_SANS) f = ttf_family_font("Noto Sans", p, bold, italic, 1);
    if (!f) return NULL;
    if (nfc == (int)(sizeof(fcache) / sizeof(fcache[0]))) {          /* full: reuse the oldest slot (fonts are never freed while pages may use them) */
        memmove(fcache, fcache + 1, sizeof(fcache[0]) * (size_t)(--nfc));
    }
    fcache[nfc++] = (struct fkey){ (uint8_t)family, bold, italic, p, f };
    return f;
}

/* ------------------------------------------------------------ context */

struct flt { int x, y, w, h; uint8_t side; };
struct bfc { struct flt f[48]; int n; };

struct pend { struct node *n; int sx, sy; };
struct cb {
    int x, y, w, h;
    struct pend pending[48];
    int n;
    struct cb *up;
};

struct mkey { const struct node *n; int mn, mx; };

struct anchor { struct node *n; int item; int y; };

struct lctx {
    struct web_page *p;
    struct layout *L;
    float Z;
    int vw, vh;
    struct bfc *bfc;
    int clip;                     /* index + 1 into L->clips, 0 = none */
    struct node *link;
    uint8_t bg;
    struct cb *cb;
    struct mkey *mc;
    int mcap;
    struct anchor *anchors;
    int nanch, canch;
    int depth;
    int font_override;            /* 0 site, 1 sans, 2 serif */
    bool reader;
};

#define Z(c, v) ((int)lroundf((v) * (c)->Z))

static int L(const struct lctx *c, struct len l, int ref) { return (int)lroundf(l.px * c->Z + l.pct * (float)ref / 100.0f); }

static struct ditem *emit(struct lctx *c, uint8_t kind)
{
    struct layout *L = c->L;
    if (L->nitems == L->cap) {
        int nc = L->cap ? L->cap * 2 : 1024;
        struct ditem *ni = realloc(L->items, sizeof(*ni) * (size_t)nc);
        if (!ni) return NULL;
        L->items = ni;
        L->cap = nc;
    }
    struct ditem *d = &L->items[L->nitems++];
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    d->clip = (uint8_t)c->clip;
    d->link = c->link;
    return d;
}

static void mark_line(struct lctx *c, int top, int bottom)
{
    struct layout *L = c->L;
    if (L->nlines == L->lcap) {
        int nc = L->lcap ? L->lcap * 2 : 512;
        int *a = realloc(L->line_tops, sizeof(int) * (size_t)nc), *b = a ? realloc(L->line_bottoms, sizeof(int) * (size_t)nc) : NULL;
        if (!a || !b) { if (a) L->line_tops = a; return; }
        L->line_tops = a; L->line_bottoms = b; L->lcap = nc;
    }
    L->line_tops[L->nlines] = top;
    L->line_bottoms[L->nlines++] = bottom;
}

static void add_anchor(struct lctx *c, struct node *n, int y)
{
    if (!n->id && !node_attr(n, "name")) return;
    if (c->nanch == c->canch) {
        c->canch = c->canch ? c->canch * 2 : 64;
        struct anchor *na = realloc(c->anchors, sizeof(*na) * (size_t)c->canch);
        if (!na) return;
        c->anchors = na;
    }
    c->anchors[c->nanch++] = (struct anchor){ n, c->L->nitems, y };
}

struct mark { int items, lines, clips, anch, boxes; };
static struct mark mark_now(struct lctx *c) { return (struct mark){ c->L->nitems, c->L->nlines, c->L->nclips, c->nanch, c->L->nboxes }; }

static void translate(struct lctx *c, struct mark m, int dx, int dy)
{
    if (!dx && !dy) return;
    struct layout *L = c->L;
    for (int i = m.items; i < L->nitems; i++) {
        L->items[i].x = (int16_t)(L->items[i].x + dx);
        L->items[i].y += dy;
        if (L->items[i].kind == DI_TEXT) L->items[i].u.text.x += (float)dx;
    }
    for (int i = m.lines; i < L->nlines; i++) { L->line_tops[i] += dy; L->line_bottoms[i] += dy; }
    for (int i = m.clips; i < L->nclips; i++) { L->clips[i].x += dx; L->clips[i].y += dy; }
    for (int i = m.anch; i < c->nanch; i++) c->anchors[i].y += dy;
    /* the element boxes too: hit tests (taps on buttons) and getBoundingClientRect
     * of inline-blocks used their provisional position (0, 0) before 0.6.2 */
    for (int i = m.boxes; i < L->nboxes; i++) { L->boxes[i].x += dx; L->boxes[i].y += dy; }
}

/* text gray on the current background (E Ink: keep body text dark) */
static uint8_t text_gray(const struct lctx *c, uint8_t g)
{
    if (c->bg < 0x70) return g > 0x90 ? 0xFF : (uint8_t)(g < 0x50 ? 0xFF : g);    /* dark background: light text */
    if (g >= 0xE0) return 0x60;                    /* white text on a light background we did not draw */
    return g < 0x40 ? 0 : (uint8_t)(g * 0.6f);
}

static struct tfont *font_of(const struct lctx *c, const struct style *st)
{
    int fam = st->family;
    if (c->font_override && fam != FF_MONO) fam = c->font_override == 2 ? FF_SERIF : FF_SANS;
    float px = st->font_size * c->Z;
    if (px < 18) px = 18;                          /* below ~4.3 pt nothing is readable on paper */
    return web_font(fam, px, st->weight >= 600, st->italic);
}

static int line_height_of(const struct lctx *c, const struct style *st, struct tfont *f)
{
    float fs = (float)ttf_ascent(f) + (float)ttf_descent(f);
    float lh = st->line_height < 0 ? -st->line_height * st->font_size * c->Z : st->line_height * c->Z;
    if (lh < fs * 1.05f) lh = fs * 1.05f;
    return (int)lroundf(lh);
}

static bool is_block_level(const struct style *st)
{
    switch (st->display) {
    case D_BLOCK: case D_LIST_ITEM: case D_TABLE: case D_FLEX: case D_GRID: case D_ROW_GROUP: case D_ROW: case D_CELL:
    case D_CAPTION: return true;
    default: return false;
    }
}

static bool out_of_flow(const struct lctx *c, const struct style *st)
{
    (void)c;
    return st->fl != FL_NONE || st->position == P_ABSOLUTE || st->position == P_FIXED;
}

/* an inline element containing blocks is laid out as a block (block-in-inline) */
static bool has_block_child(const struct node *n, int depth)
{
    for (struct node *k = n->first; k; k = k->next) {
        if (k->type != N_ELEM || !k->st || k->st->display == D_NONE) continue;
        if (is_block_level(k->st) && !out_of_flow(NULL, k->st)) return true;
        if (depth < 4 && (k->st->display == D_INLINE || k->st->display == D_CONTENTS) && has_block_child(k, depth + 1)) return true;
    }
    return false;
}

/* replaced elements: whatever their display, they are one box we draw ourselves */
static bool replaced(const struct node *n)
{
    const char *t = n->tag;
    return t && (!strcmp(t, "img") || !strcmp(t, "input") || !strcmp(t, "select") || !strcmp(t, "textarea") ||
                 !strcmp(t, "iframe"));
}

static bool inline_level(const struct node *n)
{
    if (n->type == N_TEXT) return true;
    if (n->type != N_ELEM || !n->st) return false;
    const struct style *st = n->st;
    if (st->display == D_NONE) return false;
    if (out_of_flow(NULL, st)) return false;
    if (replaced(n)) return true;
    if (st->display == D_INLINE || st->display == D_CONTENTS) return !has_block_child(n, 0);
    return st->display == D_INLINE_BLOCK || st->display == D_INLINE_TABLE || st->display == D_INLINE_FLEX;
}

static bool is_atom(const struct node *n)
{
    if (n->type != N_ELEM) return false;
    const char *t = n->tag;
    if (!strcmp(t, "img") || !strcmp(t, "input") || !strcmp(t, "select") || !strcmp(t, "textarea") ||
        !strcmp(t, "iframe") || !strcmp(t, "br") || !strcmp(t, "wbr")) return true;
    uint8_t d = n->st->display;
    return d == D_INLINE_BLOCK || d == D_INLINE_TABLE || d == D_INLINE_FLEX || !strcmp(t, "button");
}

/* ------------------------------------------------------------ images */

static bool skip_type(const char *ty) { return ty && (strstr(ty, "webp") || strstr(ty, "avif") || strstr(ty, "jxl") || strstr(ty, "svg")); }

/* best candidate of a srcset for 'want' device px */
static const char *from_srcset(struct lctx *c, const char *ss, int want, char *out, size_t n)
{
    float best_w = 0, best_over = 1e9f;
    const char *best = NULL;
    size_t best_l = 0;
    for (const char *s = ss; s && *s;) {
        while (isspace((unsigned char)*s) || *s == ',') s++;
        if (!*s) break;
        const char *u = s;
        while (*s && !isspace((unsigned char)*s) && !(*s == ',' && (isspace((unsigned char)s[1]) || !s[1]))) s++;
        size_t ul = (size_t)(s - u);
        if (ul && u[ul - 1] == ',') ul--;
        while (*s == ' ') s++;
        float w = 0;
        if (isdigit((unsigned char)*s)) {
            float x = strtof(s, (char **)&s);
            if (*s == 'w') w = x; else if (*s == 'x') w = x * 400;
            while (*s && *s != ',') s++;
        }
        if (!w) w = 400;
        if (ul && strncmp(u, "data:", 5) && !skip_type(strrchr(u, '.') && ul > 5 ? (char[8]){0} : NULL)) {
            bool webp = ul > 5 && (!strncmp(u + ul - 5, ".webp", 5) || !strncmp(u + ul - 5, ".avif", 5));
            float over = w >= want ? w - (float)want : 1e6f + ((float)want - w);
            if (!webp && (over < best_over || (over == best_over && w < best_w))) { best = u; best_l = ul; best_over = over; best_w = w; }
        }
    }
    (void)c;
    if (!best) return NULL;
    snprintf(out, n, "%.*s", (int)best_l, best);
    return out;
}

static const char *image_src(struct lctx *c, struct node *n, int want, char *out, size_t on)
{
    char buf[2048];
    /* <picture><source srcset media type> */
    if (n->parent && node_is(n->parent, "picture")) {
        for (struct node *s = n->parent->first; s; s = s->next) {
            if (!node_is(s, "source") || skip_type(node_attr(s, "type"))) continue;
            const char *m = node_attr(s, "media");
            if (m && !css_media_matches(m, (float)c->vw / c->Z, (float)c->vh / c->Z)) continue;
            const char *ss = node_attr(s, "srcset");
            if (!ss) ss = node_attr(s, "data-srcset");
            if (ss && from_srcset(c, ss, want, buf, sizeof(buf))) goto found;
        }
    }
    {
        const char *lazy[] = { "data-src", "data-lazy-src", "data-original", "data-url", "data-hi-res-src", "data-full-src", NULL };
        const char *src = node_attr(n, "src");
        bool placeholder = !src || !*src || !strncmp(src, "data:image/gif", 14) || !strncmp(src, "data:image/svg", 14) ||
                           strstr(src, "placeholder") || strstr(src, "blank.") || strstr(src, "spacer") || strstr(src, "lazy");
        const char *ss = node_attr(n, "srcset");
        if (!ss || placeholder) { const char *dss = node_attr(n, "data-srcset"); if (dss) ss = dss; }
        if (ss && from_srcset(c, ss, want, buf, sizeof(buf))) goto found;
        if (placeholder)
            for (int i = 0; lazy[i]; i++) { const char *v = node_attr(n, lazy[i]); if (v && *v) { snprintf(buf, sizeof(buf), "%s", v); goto found; } }
        if (!src || !*src) return NULL;
        snprintf(buf, sizeof(buf), "%s", src);
    }
found:
    if (!strncmp(buf, "data:", 5)) { snprintf(out, on, "%s", buf); return out; }
    url_resolve(c->p->dom->base, buf, out, on);
    return out;
}

/* ------------------------------------------------------------ measuring (min / max content) */

static void measure(struct lctx *c, struct node *n, const struct style *pst, int *mn, int *mx);

static int text_words(struct lctx *c, const struct node *t, const struct style *st, int *maxw)
{
    struct tfont *f = font_of(c, st);
    if (!f) { *maxw = 0; return 0; }
    float sp = ttf_width(f, " ", 1), total = 0, longest = 0;
    const char *s = t->text, *e = t->text + t->tlen;
    bool pre = st->ws == WS_PRE || st->ws == WS_PRE_WRAP;
    bool nowrap = st->ws == WS_NOWRAP || st->ws == WS_PRE;
    float line = 0;
    while (s < e) {
        if (isspace((unsigned char)*s)) {
            if (pre && *s == '\n') { if (line > total) total = line; line = 0; }
            else line += sp;
            s++;
            if (!pre) while (s < e && isspace((unsigned char)*s)) s++;
            continue;
        }
        const char *w = s;
        while (s < e && !isspace((unsigned char)*s)) s++;
        float ww = ttf_width(f, w, (size_t)(s - w));
        if (ww > longest) longest = ww;
        line += ww;
    }
    if (line > total) total = line;
    *maxw = (int)ceilf(total);
    return nowrap ? (int)ceilf(total) : (int)ceilf(longest);
}

static int pads(const struct lctx *c, const struct style *st, bool with_margin)
{
    int v = L(c, st->padding[1], 0) + L(c, st->padding[3], 0) + Z(c, st->border[1]) + Z(c, st->border[3]);
    if (with_margin) v += (st->margin[1].u == U_LEN ? L(c, st->margin[1], 0) : 0) + (st->margin[3].u == U_LEN ? L(c, st->margin[3], 0) : 0);
    return v;
}

__attribute__((noinline)) static int image_width(struct lctx *c, struct node *n)
{
    char u[2048];
    struct web_image *im = NULL;
    if (c->p->opt.images && image_src(c, n, c->vw, u, sizeof(u))) im = page_image(c->p, u);
    int w = im && im->nat_w ? Z(c, im->nat_w) : 0;
    return w > c->vw ? c->vw : w;
}

static void measure(struct lctx *c, struct node *n, const struct style *pst, int *mn, int *mx)
{
    *mn = *mx = 0;
    if (n->type == N_TEXT) { *mn = text_words(c, n, pst, mx); return; }
    if (n->type != N_ELEM || !n->st || n->st->display == D_NONE) return;
    for (int i = 0; i < c->mcap; i++) {
        unsigned h = (unsigned)(((uintptr_t)n >> 4) + (unsigned)i) % (unsigned)c->mcap;
        if (c->mc[h].n == n) { *mn = c->mc[h].mn; *mx = c->mc[h].mx; return; }
        if (!c->mc[h].n) break;
    }
    const struct style *st = n->st;
    int pd = pads(c, st, true);
    if (st->width.u == U_LEN && st->width.pct == 0) {
        int w = Z(c, st->width.px) + (st->border_box ? 0 : pd);
        *mn = *mx = w;
    } else if (node_is(n, "img")) {
        *mn = *mx = image_width(c, n);
    } else if (node_is(n, "input") || node_is(n, "select") || node_is(n, "textarea")) {
        *mn = *mx = Z(c, st->font_size * 8);
    } else if (st->display == D_TABLE || st->display == D_INLINE_TABLE || st->display == D_ROW || st->display == D_ROW_GROUP) {
        /* sum over cells of each row, max over rows */
        int bmn = 0, bmx = 0;
        for (struct node *k = n->first; k; k = k->next) {
            if (k->type != N_ELEM || !k->st) continue;
            int a, b;
            if (k->st->display == D_CELL) { measure(c, k, st, &a, &b); bmn += a; bmx += b; continue; }
            measure(c, k, st, &a, &b);
            if (a > *mn) *mn = a;
            if (b > *mx) *mx = b;
        }
        if (bmn > *mn) *mn = bmn;
        if (bmx > *mx) *mx = bmx;
        *mn += pd; *mx += pd;
    } else {
        int run_mx = 0, run_mn = 0;
        bool row = (st->display == D_FLEX || st->display == D_INLINE_FLEX) && !st->flex_col;
        for (struct node *k = n->first; k; k = k->next) {
            int a, b;
            measure(c, k, st, &a, &b);
            bool inl = inline_level(k) || row;
            if (inl) {
                run_mx += b;
                if (a > run_mn) run_mn = a;
                if (row && !st->flex_wrap) run_mn += 0;
            } else {
                if (run_mx > *mx) *mx = run_mx;
                run_mx = 0;
                if (b > *mx) *mx = b;
                if (a > *mn) *mn = a;
            }
        }
        if (run_mx > *mx) *mx = run_mx;
        if (run_mn > *mn) *mn = run_mn;
        if (st->max_width.u == U_LEN && st->max_width.pct == 0 && *mx > Z(c, st->max_width.px)) *mx = Z(c, st->max_width.px);
        *mn += pd; *mx += pd;
    }
    if (*mn > *mx) *mx = *mn;
    if (c->mcap) {
        for (int i = 0; i < c->mcap; i++) {
            unsigned h = (unsigned)(((uintptr_t)n >> 4) + (unsigned)i) % (unsigned)c->mcap;
            if (!c->mc[h].n) { c->mc[h] = (struct mkey){ n, *mn, *mx }; break; }
        }
    }
}

/* ------------------------------------------------------------ floats */

static void avail_at(const struct lctx *c, int y, int h, int x0, int x1, int *lx, int *rx)
{
    *lx = x0; *rx = x1;
    if (!c->bfc) return;
    for (int i = 0; i < c->bfc->n; i++) {
        const struct flt *f = &c->bfc->f[i];
        if (y + h <= f->y || y >= f->y + f->h) continue;
        if (f->side == FL_LEFT && f->x + f->w > *lx && f->x < x1) *lx = f->x + f->w;
        if (f->side == FL_RIGHT && f->x < *rx && f->x + f->w > x0) *rx = f->x;
    }
}

static int clear_y(const struct lctx *c, int y, int which)
{
    if (!c->bfc) return y;
    for (int i = 0; i < c->bfc->n; i++) {
        const struct flt *f = &c->bfc->f[i];
        if ((which & 1 && f->side == FL_LEFT) || (which & 2 && f->side == FL_RIGHT))
            if (f->y + f->h > y) y = f->y + f->h;
    }
    return y;
}

static int floats_bottom(const struct bfc *b)
{
    int y = 0;
    for (int i = 0; i < b->n; i++) if (b->f[i].y + b->f[i].h > y) y = b->f[i].y + b->f[i].h;
    return y;
}

/* ------------------------------------------------------------ boxes */

static int block_box(struct lctx *c, struct node *n, int x, int y, int cw, int forced_w);
static int flow_children(struct lctx *c, struct node *n, int x, int y, int w);
static void place_float(struct lctx *c, struct node *n, int x0, int x1, int y);
struct iline;
static void atom_box(struct lctx *c, struct iline *l, struct node *n, int cw);
static int inline_layout(struct lctx *c, struct iline *l, int x, int y, int w, const struct style *st);
static int new_ctl(struct lctx *c, struct node *n, uint8_t type);
static void queue_abs(struct lctx *c, struct node *n, int sx, int sy);

static void draw_box_decor(struct lctx *c, const struct style *st, int x, int y, int w, int h, bool no_bg)
{
    if (st->visibility) return;
    if (!no_bg && st->bg_alpha > 60 && st->bg != c->bg && h > 0 && w > 0) {
        struct ditem *d = emit(c, DI_RECT);
        if (d) { d->x = (int16_t)x; d->y = y; d->w = w; d->h = h; d->gray = st->bg; d->link = NULL; }
    }
    for (int s = 0; s < 4; s++) {
        if (!st->border_style[s] || st->border[s] <= 0) continue;
        int t = Z(c, st->border[s]);
        if (t < 1) t = 1;
        if (t > 12) t = 12;
        struct ditem *d = emit(c, DI_BORDER);
        if (!d) return;
        d->gray = st->border_color[s] > 0xE8 && c->bg > 0xE8 ? 0xC0 : st->border_color[s];
        d->u.border.t = t;
        d->u.border.style = st->border_style[s];
        d->link = NULL;
        if (s == 0) { d->x = (int16_t)x; d->y = y; d->w = w; d->h = t; }
        else if (s == 2) { d->x = (int16_t)x; d->y = y + h - t; d->w = w; d->h = t; }
        else if (s == 3) { d->x = (int16_t)x; d->y = y; d->w = t; d->h = h; }
        else { d->x = (int16_t)(x + w - t); d->y = y; d->w = t; d->h = h; }
    }
}

static int push_clip(struct lctx *c, int x, int y, int w, int h)
{
    struct layout *L = c->L;
    if (L->nclips >= 63) return c->clip;
    struct clip r = { x, y, w, h };
    if (c->clip) {                                 /* intersect with the enclosing clip */
        struct clip p = L->clips[c->clip - 1];
        int x0 = r.x > p.x ? r.x : p.x, y0 = r.y > p.y ? r.y : p.y;
        int x1 = (r.x + r.w < p.x + p.w) ? r.x + r.w : p.x + p.w, y1 = (r.y + r.h < p.y + p.h) ? r.y + r.h : p.y + p.h;
        r = (struct clip){ x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
    }
    L->clips[L->nclips++] = r;
    return L->nclips;
}

/* ------------------------------------------------------------ inline layout */

enum { IT_TEXT, IT_SPACE, IT_BREAK, IT_ATOM, IT_FLOAT };

struct iitem {
    uint8_t kind, nowrap, deco, gray, valign;
    const char *s;
    uint16_t n;
    struct tfont *f;
    struct node *link, *owner;
    float w;
    int asc, desc;                 /* line box contribution above / below the baseline */
    struct mark m;                 /* atom: what it emitted (at provisional 0,0) */
    int ah;                        /* atom height */
    uint8_t clip;
};

struct iline { struct iitem *it; int n, cap; bool last_space; struct mark end; };

static struct iitem *iadd(struct iline *l)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        struct iitem *ni = realloc(l->it, sizeof(*ni) * (size_t)nc);
        if (!ni) return NULL;
        l->it = ni;
        l->cap = nc;
    }
    struct iitem *it = &l->it[l->n++];
    memset(it, 0, sizeof(*it));
    return it;
}

static void text_metrics(const struct lctx *c, const struct style *st, struct tfont *f, int *asc, int *desc)
{
    int a = ttf_ascent(f), d = ttf_descent(f);
    int lh = line_height_of(c, st, f);
    int half = (lh - (a + d)) / 2;
    *asc = a + half;
    *desc = lh - *asc;
    if (st->valign == VA_SUPER) { *asc += a / 3; *desc -= a / 3; }
    else if (st->valign == VA_SUB) { *asc -= a / 4; *desc += a / 4; }
}

static bool cjk(uint32_t cp) { return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF); }

static void add_text(struct lctx *c, struct iline *l, const char *s, size_t n, const struct style *st, struct node *owner)
{
    if (st->visibility && !n) return;
    struct tfont *f = font_of(c, st);
    if (!f) return;
    int asc, desc;
    text_metrics(c, st, f, &asc, &desc);
    bool pre = st->ws == WS_PRE || st->ws == WS_PRE_WRAP;
    bool keep_nl = pre || st->ws == WS_PRE_LINE;
    bool nowrap = st->ws == WS_NOWRAP || st->ws == WS_PRE;
    uint8_t gray = text_gray(c, st->color);
    /* deco bit 0x80: visibility:hidden - takes its place, never drawn */
    uint8_t deco = (uint8_t)((st->underline ? 1 : 0) | (st->strike ? 2 : 0) | (st->visibility ? 0x80 : 0));
    float spw = ttf_width(f, " ", 1) + (float)Z(c, st->word_spacing);
    char *tbuf = NULL;
    if (st->tt != TT_NONE && n) {                  /* text-transform: ASCII only, enough in practice */
        tbuf = ar_strndup(&c->L->ar, s, n);
        bool start = true;
        for (size_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)tbuf[i];
            if (st->tt == TT_UPPER || (st->tt == TT_CAPITALIZE && start)) tbuf[i] = (char)toupper(ch);
            else if (st->tt == TT_LOWER) tbuf[i] = (char)tolower(ch);
            start = isspace(ch) || ch == '-';
        }
        s = tbuf;
    }
    const char *e = s + n;
    while (s < e) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '\n' && keep_nl) {
            struct iitem *it = iadd(l);
            if (it) { it->kind = IT_BREAK; it->asc = asc; it->desc = desc; }
            l->last_space = true;
            s++;
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f') {
            if (pre) {
                int cnt = ch == '\t' ? 4 : 1;
                struct iitem *it = iadd(l);
                if (it) { it->kind = IT_SPACE; it->w = spw * (float)cnt; it->f = f; it->nowrap = 1; it->asc = asc; it->desc = desc;
                          it->s = "    "; it->n = (uint16_t)cnt; it->gray = gray; it->link = c->link; it->deco = deco; it->owner = owner; it->clip = (uint8_t)c->clip; }
                s++;
                continue;
            }
            while (s < e && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\f' || (*s == '\n' && !keep_nl))) s++;
            if (!l->last_space) {
                struct iitem *it = iadd(l);
                if (it) { it->kind = IT_SPACE; it->w = spw; it->f = f; it->nowrap = nowrap; it->asc = asc; it->desc = desc;
                          it->s = " "; it->n = 1; it->gray = gray; it->link = c->link; it->deco = deco; it->owner = owner; it->clip = (uint8_t)c->clip; }
                l->last_space = true;
            }
            continue;
        }
        /* a word (CJK characters are words of their own; soft hyphens dropped) */
        const char *w = s;
        const char *t = s;
        uint32_t cp = u8_next(&t, e);
        if (cjk(cp)) s = t;
        else {
            while (s < e && !isspace((unsigned char)*s)) {
                const char *q = s;
                uint32_t k = u8_next(&q, e);
                if (cjk(k) && s > w) break;
                s = q;
                if (k == '-' || k == 0x2014 || k == '/') break;           /* break after hyphens / dashes / slashes */
            }
        }
        size_t wl = (size_t)(s - w);
        /* remove soft hyphens and zero-width spaces */
        char *clean = NULL;
        if (memmem(w, wl, "\xC2\xAD", 2) || memmem(w, wl, "\xE2\x80\x8B", 3)) {
            clean = ar_alloc(&c->L->ar, wl + 1);
            size_t k = 0;
            for (size_t i = 0; i < wl; i++) {
                if ((unsigned char)w[i] == 0xC2 && i + 1 < wl && (unsigned char)w[i + 1] == 0xAD) { i++; continue; }
                if ((unsigned char)w[i] == 0xE2 && i + 2 < wl && (unsigned char)w[i + 1] == 0x80 && (unsigned char)w[i + 2] == 0x8B) { i += 2; continue; }
                clean[k++] = w[i];
            }
            w = clean;
            wl = k;
            if (!wl) continue;
        }
        struct iitem *it = iadd(l);
        if (!it) return;
        it->kind = IT_TEXT;
        it->s = w;
        it->n = (uint16_t)(wl > 65000 ? 65000 : wl);
        it->f = f;
        it->w = ttf_width(f, w, it->n) + (float)Z(c, st->letter_spacing) * (float)it->n;
        it->asc = asc; it->desc = desc;
        it->gray = gray;
        it->deco = deco;
        it->link = c->link;
        it->nowrap = nowrap;
        it->owner = owner;
        it->clip = (uint8_t)c->clip;
        /* words glued to the previous one (no space between) must not break there */
        if (l->n >= 2 && !l->last_space && l->it[l->n - 2].kind == IT_TEXT && !cjk(cp)) {
            const struct iitem *pv = &l->it[l->n - 2];
            uint32_t lastc = 0;
            const char *q = pv->s;
            while (q < pv->s + pv->n) lastc = u8_next(&q, pv->s + pv->n);
            if (lastc != '-' && lastc != '/' && lastc != 0x2014) it->nowrap = 2;       /* 2: glued */
        }
        l->last_space = false;
    }
}

static void control_atom(struct lctx *c, struct iline *l, struct node *n, const struct style *st);
static int new_ctl(struct lctx *c, struct node *n, uint8_t type);
static void collect(struct lctx *c, struct iline *l, struct node *n, const struct style *pst);

/* returns false when nothing was placed (alt text added instead, or no size) */
__attribute__((noinline)) static bool image_atom(struct lctx *c, struct iline *l, struct node *n, int cw, int *pw, int *ph)
{
    const struct style *st = n->st;
    int w = 0, h = 0;
    {
        char u[2048];
        const char *alt = node_attr(n, "alt");
        struct web_image *im = NULL;
        if (c->p->opt.images && image_src(c, n, cw, u, sizeof(u))) im = page_image(c->p, u);
        int nw = im && im->nat_w ? im->nat_w : 0, nh = im && im->nat_w ? im->nat_h : 0;
        bool wset = st->width.u == U_LEN, hset = st->height.u == U_LEN;
        w = wset ? L(c, st->width, cw) : 0;
        h = hset ? L(c, st->height, 0) : 0;
        if (wset && st->width.pct && !st->width.px && cw > 0) w = L(c, st->width, cw);
        if (!wset && !hset) { w = Z(c, nw); h = Z(c, nh); }
        else if (wset && !hset) h = nw ? (int)((float)w * nh / nw) : (h ? h : 0);
        else if (!wset && hset) w = nh ? (int)((float)h * nw / nh) : 0;
        if (st->max_width.u == U_LEN) { int mw = L(c, st->max_width, cw); if (mw > 0 && w > mw) { if (w) h = h * mw / w; w = mw; } }
        if (w > cw && cw > 0) { if (w) h = (int)((float)h * cw / w); w = cw; }          /* never wider than the column */
        if ((!im || im->failed || !c->p->opt.images) && alt && *alt && (w < 4 || h < 4 || !c->p->opt.images)) {
            /* show the alt text instead */
            struct style tmp = *st;
            tmp.italic = 1;
            tmp.color = 0x55;
            char b[300];
            snprintf(b, sizeof(b), "[%s]", alt);
            add_text(c, l, ar_strdup(&c->L->ar, b), strlen(b), &tmp, n);
            return false;
        }
        if (im && !im->nat_w && !(wset && hset)) im->unsized = true;
        if (w <= 1 || h <= 1) { if (im) im->want_w = w > 0 ? w : (cw < c->vw ? cw : c->vw); return false; }
        if (im) {
            if (w > im->want_w) im->want_w = w;
            struct ditem *d = emit(c, DI_IMAGE);
            if (d) { d->x = 0; d->y = 0; d->w = w; d->h = h; d->u.image.im = im; d->src = n; }
        }
    }
    *pw = w;
    *ph = h;
    return true;
}

static void atom_box(struct lctx *c, struct iline *l, struct node *n, int cw)
{
    const struct style *st = n->st;
    struct mark m = mark_now(c);
    int w = 0, h = 0;
    if (node_is(n, "img")) {
        if (!image_atom(c, l, n, cw, &w, &h)) return;
    } else if (node_is(n, "br")) {
        struct tfont *f = font_of(c, st);
        struct iitem *it = iadd(l);
        if (it) { it->kind = IT_BREAK; if (f) text_metrics(c, st, f, &it->asc, &it->desc); }
        l->last_space = true;
        return;
    } else if (node_is(n, "wbr")) {
        return;
    } else if (node_is(n, "input") || node_is(n, "select") || node_is(n, "textarea") || node_is(n, "iframe")) {
        control_atom(c, l, n, st);
        return;
    } else {
        /* inline-block / button / inline-table / inline-flex */
        int mn, mx;
        measure(c, n, st, &mn, &mx);
        int fw = st->width.u == U_LEN ? L(c, st->width, cw) + (st->border_box ? 0 : pads(c, st, false)) : (mx < cw ? mx : (mn > cw ? mn : cw));
        if (fw > cw) fw = cw;
        struct bfc *nb = calloc(1, sizeof(struct bfc)), *ob = c->bfc;
        struct node *olink = c->link;
        if (node_is(n, "button")) {               /* a button: everything inside taps it */
            const char *t = node_attr(n, "type");
            new_ctl(c, n, t && ci_eq(t, "button") ? CT_BUTTON : t && ci_eq(t, "reset") ? CT_RESET : CT_SUBMIT);
            c->link = n;
        }
        if (nb) c->bfc = nb;
        h = block_box(c, n, 0, 0, fw, fw);
        c->bfc = ob;
        free(nb);
        c->link = olink;
        w = fw;
        if (st->margin[3].u == U_LEN) w += L(c, st->margin[3], cw);
        if (st->margin[1].u == U_LEN) w += L(c, st->margin[1], cw);
    }
    struct iitem *it = iadd(l);
    if (!it) return;
    it->kind = IT_ATOM;
    it->w = (float)w;
    it->ah = h;
    it->m = m;
    it->owner = n;
    it->valign = st->valign;
    it->link = c->link;
    it->asc = h;
    it->desc = 0;
    if (st->valign == VA_MIDDLE || st->valign == VA_TOP) {
        struct tfont *f = font_of(c, st);
        int xh = f ? ttf_x_height(f) / 2 : 0;
        it->asc = h / 2 + xh;
        it->desc = h - it->asc;
    }
    l->last_space = false;
}

static void collect(struct lctx *c, struct iline *l, struct node *n, const struct style *pst)
{
    if (n->type == N_TEXT) { add_text(c, l, n->text, n->tlen, pst, n->parent); return; }
    if (n->type != N_ELEM || !n->st || n->st->display == D_NONE) return;
    /* fully transparent controls are CSS tricks (checkbox menus), not something to tap */
    if (n->st->opacity < 0.05f && replaced(n) && !node_is(n, "img")) return;
    const struct style *st = n->st;
    if (out_of_flow(c, st)) {
        struct iitem *it = iadd(l);
        if (it) { it->kind = IT_FLOAT; it->owner = n; }
        return;
    }
    struct node *ol = c->link;
    if (node_is(n, "a") && node_attr(n, "href")) c->link = n;
    if (n->id || node_attr(n, "name")) {
        struct iitem *it = iadd(l);              /* zero-width marker for anchors */
        if (it) { it->kind = IT_TEXT; it->s = ""; it->n = 0; it->owner = n; it->f = font_of(c, st); it->asc = it->desc = 0; it->nowrap = 2; }
    }
    if (is_atom(n)) { atom_box(c, l, n, c->vw); c->link = ol; return; }
    if (st->display == D_INLINE && (st->padding[3].px > 0 || st->margin[3].px > 0 || st->border[3] > 0)) {
        int pl = L(c, st->padding[3], 0) + (st->margin[3].u == U_LEN ? L(c, st->margin[3], 0) : 0) + Z(c, st->border[3]);
        if (pl > 0) { struct iitem *it = iadd(l); if (it) { it->kind = IT_TEXT; it->s = ""; it->w = (float)pl; it->nowrap = 2; it->f = font_of(c, st); } }
    }
    if (n->before) add_text(c, l, n->before, strlen(n->before), st, n);
    for (struct node *k = n->first; k; k = k->next) collect(c, l, k, st);
    if (n->after) add_text(c, l, n->after, strlen(n->after), st, n);
    if (st->display == D_INLINE && (st->padding[1].px > 0 || st->margin[1].px > 0)) {
        int pr = L(c, st->padding[1], 0) + (st->margin[1].u == U_LEN ? L(c, st->margin[1], 0) : 0) + Z(c, st->border[1]);
        if (pr > 0) { struct iitem *it = iadd(l); if (it) { it->kind = IT_TEXT; it->s = ""; it->w = (float)pr; it->nowrap = 2; it->f = font_of(c, st); } }
    }
    c->link = ol;
}

/* emit one line: items [a, b) */
static int emit_line(struct lctx *c, struct iline *l, int a, int b, int x, int y, int w, int align, bool last)
{
    /* trim spaces at both ends */
    while (a < b && l->it[a].kind == IT_SPACE && !l->it[a].nowrap) a++;
    int e = b;
    while (e > a && (l->it[e - 1].kind == IT_SPACE || l->it[e - 1].kind == IT_BREAK)) e--;
    int asc = 0, desc = 0;
    float width = 0;
    int spaces = 0;
    for (int i = a; i < b; i++) {
        const struct iitem *it = &l->it[i];
        if (it->kind == IT_FLOAT) continue;
        if (it->asc > asc) asc = it->asc;
        if (it->desc > desc) desc = it->desc;
        if (i < e) { width += it->w; if (it->kind == IT_SPACE) spaces++; }
    }
    if (asc + desc == 0) return 0;
    float ox = (float)x, extra = 0;
    float free_w = (float)w - width;
    if (align == TA_CENTER && free_w > 0) ox += free_w / 2;
    else if (align == TA_RIGHT && free_w > 0) ox += free_w;
    else if (align == TA_JUSTIFY && !last && spaces && free_w > 0 && free_w < (float)w * 0.35f) extra = free_w / (float)spaces;
    int base = y + asc;
    float cx = ox;
    for (int i = a; i < e; i++) {
        struct iitem *it = &l->it[i];
        if (it->kind == IT_FLOAT) continue;
        if (it->owner && it->n == 0 && it->kind == IT_TEXT && !it->w) {     /* anchor marker */
            add_anchor(c, it->owner, y);
            continue;
        }
        if (it->kind == IT_ATOM) {
            int ty = base - it->asc;
            if (it->valign == VA_TOP) ty = y;
            /* atoms were emitted at (0,0) */
            struct mark m = it->m;
            int ml = it->owner && it->owner->st && it->owner->st->margin[3].u == U_LEN ? L(c, it->owner->st->margin[3], w) : 0;
            /* move only this atom's items: shift everything emitted since, then the later atoms move again (they start at 0 too) */
            struct layout *Lt = c->L;
            int dx = (int)lroundf(cx) + ml, dy = ty;
            int end_items = i + 1 < l->n ? -1 : -1;
            (void)end_items;
            /* atoms are emitted in order; the next atom's mark bounds this one */
            int lim_items = l->end.items, lim_lines = l->end.lines, lim_clips = l->end.clips, lim_anch = l->end.anch,
                lim_boxes = l->end.boxes;
            for (int k = i + 1; k < l->n; k++) if (l->it[k].kind == IT_ATOM) {
                lim_items = l->it[k].m.items; lim_lines = l->it[k].m.lines; lim_clips = l->it[k].m.clips; lim_anch = l->it[k].m.anch;
                lim_boxes = l->it[k].m.boxes;
                break;
            }
            /* element boxes too (taps, getBoundingClientRect): they stayed at (0, 0) before 0.6.2 */
            for (int k = m.boxes; k < lim_boxes; k++) { Lt->boxes[k].x += dx; Lt->boxes[k].y += dy; }
            for (int k = m.items; k < lim_items; k++) {
                Lt->items[k].x = (int16_t)(Lt->items[k].x + dx);
                Lt->items[k].y += dy;
                if (Lt->items[k].kind == DI_TEXT) Lt->items[k].u.text.x += (float)dx;
            }
            for (int k = m.lines; k < lim_lines; k++) { Lt->line_tops[k] += dy; Lt->line_bottoms[k] += dy; }
            for (int k = m.clips; k < lim_clips; k++) { Lt->clips[k].x += dx; Lt->clips[k].y += dy; }
            for (int k = m.anch; k < lim_anch; k++) c->anchors[k].y += dy;
            cx += it->w;
            continue;
        }
        if (it->kind == IT_BREAK) continue;
        /* merge a run of words / spaces with the same font, colour, link */
        int j = i;
        struct buf tb = { 0 };
        float rw = 0;
        while (j < e && (l->it[j].kind == IT_TEXT || l->it[j].kind == IT_SPACE) && l->it[j].f == it->f &&
               l->it[j].gray == it->gray && l->it[j].link == it->link && l->it[j].deco == it->deco &&
               !(l->it[j].n == 0 && l->it[j].owner && !l->it[j].w)) {
            buf_add(&tb, l->it[j].s, l->it[j].n);
            rw += l->it[j].w + (l->it[j].kind == IT_SPACE ? extra : 0);
            j++;
        }
        if (tb.len) {
            struct ditem *d = emit(c, DI_TEXT);
            if (d) {
                d->u.text.s = ar_strndup(&c->L->ar, tb.p, tb.len);
                d->u.text.n = (uint16_t)tb.len;
                d->u.text.font = it->f;
                d->u.text.x = cx;
                d->u.text.ascent = (int16_t)ttf_ascent(it->f);
                d->u.text.spacing = extra;
                d->x = (int16_t)cx;
                d->y = base - ttf_ascent(it->f);
                if (it->asc != asc && it->kind == IT_TEXT) d->y = base - ttf_ascent(it->f);
                d->w = (int)ceilf(rw);
                d->h = ttf_ascent(it->f) + ttf_descent(it->f);
                d->gray = it->gray;
                d->deco = it->deco;
                d->link = it->link;
                d->src = it->owner;
                d->clip = it->clip;
                d->y_lo = 1;
            }
        } else if (it->w) {
            /* padding of inline elements */
        }
        buf_free(&tb);
        cx += rw;
        if (j == i) { cx += it->w; j = i + 1; }
        i = j - 1;
    }
    mark_line(c, y, y + asc + desc);
    return asc + desc;
}

/* lay out inline content (already collected); returns height */
static int inline_layout(struct lctx *c, struct iline *l, int x, int y, int w, const struct style *st)
{
    int y0 = y;
    int i = 0;
    l->end = mark_now(c);                          /* everything collected (atoms) ends here */
    int indent = st->indent ? Z(c, st->indent) : 0;
    bool first = true;
    while (i < l->n) {
        /* floats at the start of a line */
        while (i < l->n && l->it[i].kind == IT_FLOAT) {
            struct node *fn = l->it[i].owner;
            if (fn->st->fl) place_float(c, fn, x, x + w, y);
            else queue_abs(c, fn, x, y);
            i++;
        }
        if (i >= l->n) break;
        while (i < l->n && l->it[i].kind == IT_SPACE && !l->it[i].nowrap) i++;
        if (i >= l->n) break;
        int est = l->it[i].asc + l->it[i].desc;
        if (est <= 0) est = Z(c, st->font_size * 1.2f);
        int lx, rx;
        avail_at(c, y, est, x, x + w, &lx, &rx);
        if (rx - lx < Z(c, 40) && c->bfc && c->bfc->n) {          /* too narrow next to floats: go below them */
            int ny = clear_y(c, y, 3);
            if (ny > y) { y = ny; avail_at(c, y, est, x, x + w, &lx, &rx); }
        }
        if (first) lx += indent;
        int aw = rx - lx;
        float width = 0;
        int j = i, last_break = -1;
        bool forced = false, any = false;
        for (; j < l->n; j++) {
            struct iitem *it = &l->it[j];
            if (it->kind == IT_FLOAT) { if (!any) break; continue; }
            if (it->kind == IT_BREAK) { j++; forced = true; break; }
            if (it->kind == IT_SPACE) {
                if (!it->nowrap) last_break = j;
                width += it->w;
                continue;
            }
            if (width + it->w > (float)aw && any) {
                if (it->nowrap == 2 || (it->nowrap && last_break < 0)) {
                    /* glued to the previous word: break at the last opportunity */
                    if (last_break >= 0) { j = last_break; break; }
                    int k = j - 1;
                    while (k > i && l->it[k].nowrap == 2) k--;
                    if (k > i) { j = k; break; }
                } else {
                    if (last_break >= 0 && last_break > i) { j = last_break; break; }
                    break;
                }
            }
            /* a word longer than the line is split only in real columns (long URLs on a phone
             * screen); in tiny boxes (icons with hidden labels) it overflows like in browsers */
            if (width + it->w > (float)aw && !any && it->kind == IT_TEXT && it->n > 1 &&
                (float)aw > ttf_width(it->f, "mmmm", 4)) {
                /* a word longer than the line: split it */
                size_t fit = ttf_fit(it->f, it->s, it->n, (float)aw - width);
                if (fit == 0) { const char *q = it->s; u8_next(&q, it->s + it->n); fit = (size_t)(q - it->s); }
                if (fit < it->n) {
                    if (l->n == l->cap) { struct iitem *ni = realloc(l->it, sizeof(*ni) * (size_t)(l->cap * 2)); if (!ni) break; l->it = ni; l->cap *= 2; it = &l->it[j]; }
                    memmove(&l->it[j + 2], &l->it[j + 1], sizeof(*it) * (size_t)(l->n - j - 1));
                    l->n++;
                    l->it[j + 1] = *it;
                    l->it[j + 1].s = it->s + fit;
                    l->it[j + 1].n = (uint16_t)(it->n - fit);
                    l->it[j + 1].w = ttf_width(it->f, l->it[j + 1].s, l->it[j + 1].n);
                    l->it[j + 1].nowrap = 0;
                    it->n = (uint16_t)fit;
                    it->w = ttf_width(it->f, it->s, fit);
                    width += it->w;
                    any = true;
                    j++;
                    break;
                }
            }
            width += it->w;
            if (it->w > 0 || it->kind == IT_ATOM) any = true;
        }
        if (j == i) j = i + 1;
        bool last = j >= l->n || forced;
        int align = st->align;
        int lh = emit_line(c, l, i, j, lx, y, rx - lx, align, last);
        if (lh == 0 && forced) {                     /* empty line from <br><br> */
            struct tfont *f = font_of(c, st);
            lh = f ? line_height_of(c, st, f) : Z(c, 20);
        }
        y += lh;
        first = false;
        i = j;
    }
    return y - y0;
}

/* ------------------------------------------------------------ form controls */

static int new_ctl(struct lctx *c, struct node *n, uint8_t type)
{
    struct web_page *p = c->p;
    if (n->form >= 0 && n->form < p->nforms) return n->form;
    struct form_ctl *nf = realloc(p->forms, sizeof(*nf) * (size_t)(p->nforms + 1));
    if (!nf) return -1;
    p->forms = nf;
    struct form_ctl *f = &p->forms[p->nforms];
    memset(f, 0, sizeof(*f));
    f->type = type;
    f->node = n;
    for (struct node *a = n->parent; a; a = a->parent) if (node_is(a, "form")) { f->form = a; break; }
    f->name = node_attr(n, "name");
    const char *v = node_attr(n, "value");
    if (type == CT_TEXTAREA) {
        struct buf b = { 0 };
        node_text(n, &b);
        f->value = strdup(b.p ? b.p : "");
        buf_free(&b);
    } else if (type == CT_SELECT) {
        int k = 0, sel = 0;
        for (struct node *o = n->first; o; o = o->next) {
            if (node_is(o, "optgroup")) { for (struct node *q = o->first; q; q = q->next) if (node_is(q, "option")) { if (node_attr(q, "selected")) sel = k; k++; } }
            else if (node_is(o, "option")) { if (node_attr(o, "selected")) sel = k; k++; }
        }
        f->selected = sel;
        f->value = strdup("");
    } else f->value = strdup(v ? v : (type == CT_CHECKBOX || type == CT_RADIO) ? "on" : "");
    f->checked = node_attr(n, "checked") != NULL;
    n->form = p->nforms;
    return p->nforms++;
}

/* text (and value) of option number idx of a <select> */
static struct node *nth_option(struct node *sel, int idx, int *k)
{
    for (struct node *o = sel->first; o; o = o->next) {
        if (node_is(o, "optgroup")) { struct node *r = nth_option(o, idx, k); if (r) return r; }
        else if (node_is(o, "option")) { if (*k == idx) return o; (*k)++; }
    }
    return NULL;
}

const char *select_option_text(struct node *sel, int idx, const char **value)
{
    int k = 0;
    struct node *q = nth_option(sel, idx, &k);
    if (!q) return NULL;
    static char txt[200];
    struct buf b = { 0 };
    node_text(q, &b);
    snprintf(txt, sizeof(txt), "%s", b.p ? trim_inplace(b.p) : "");
    buf_free(&b);
    if (value) { const char *v = node_attr(q, "value"); *value = v ? v : txt; }
    return txt;
}

int select_option_count(struct node *sel)
{
    int k = 0;
    nth_option(sel, 1 << 30, &k);
    return k;
}

static void control_atom(struct lctx *c, struct iline *l, struct node *n, const struct style *st)
{
    struct tfont *f = font_of(c, st);
    if (!f) return;
    int fh = ttf_ascent(f) + ttf_descent(f);
    int w = 0, h = fh + Z(c, 10);
    uint8_t type = CT_TEXT;
    if (node_is(n, "iframe")) {
        const char *src = node_attr(n, "src");
        if (!src || !*src || !strncmp(src, "about:", 6) || !strncmp(src, "javascript:", 11)) return;
        if (st->width.u == U_LEN && L(c, st->width, c->vw) < Z(c, 20)) return;
        type = CT_BUTTON;
        w = c->vw * 2 / 3;
        h = fh * 2;
    } else if (node_is(n, "select")) { type = CT_SELECT; w = Z(c, 160); }
    else if (node_is(n, "textarea")) {
        type = CT_TEXTAREA;
        int rows = node_attr(n, "rows") ? atoi(node_attr(n, "rows")) : 3;
        if (rows < 2) rows = 2;
        if (rows > 8) rows = 8;
        w = c->vw - Z(c, 20);
        h = fh * rows + Z(c, 10);
    } else {
        const char *t = node_attr(n, "type");
        if (!t) t = "text";
        if (ci_eq(t, "hidden")) { new_ctl(c, n, CT_HIDDEN); return; }
        if (ci_eq(t, "checkbox")) { type = CT_CHECKBOX; w = h = fh; }
        else if (ci_eq(t, "radio")) { type = CT_RADIO; w = h = fh; }
        else if (ci_eq(t, "submit") || ci_eq(t, "button") || ci_eq(t, "reset")) {
            type = ci_eq(t, "submit") ? CT_SUBMIT : ci_eq(t, "reset") ? CT_RESET : CT_BUTTON;
            const char *v = node_attr(n, "value");
            if (!v) v = type == CT_SUBMIT ? "Submit" : type == CT_RESET ? "Reset" : "";
            w = (int)ttf_width(f, v, strlen(v)) + Z(c, 24);
        } else if (ci_eq(t, "image")) { type = CT_IMAGE_SUBMIT; w = Z(c, 60); }
        else if (ci_eq(t, "file")) { type = CT_FILE; w = Z(c, 160); }
        else if (ci_eq(t, "password")) { type = CT_PASSWORD; w = Z(c, 170); }
        else if (ci_eq(t, "search")) { type = CT_SEARCH; w = Z(c, 170); }
        else if (ci_eq(t, "range") || ci_eq(t, "color")) { type = CT_BUTTON; w = Z(c, 100); }
        else { type = CT_TEXT; w = Z(c, 170); }
        const char *sz = node_attr(n, "size");
        if (sz && (type == CT_TEXT || type == CT_PASSWORD || type == CT_SEARCH)) w = (int)(atoi(sz) * ttf_width(f, "n", 1)) + Z(c, 12);
    }
    if (st->width.u == U_LEN && type != CT_CHECKBOX && type != CT_RADIO) {
        int cw = L(c, st->width, c->vw);
        if (cw > Z(c, 10)) w = cw;
    }
    if (st->height.u == U_LEN && type != CT_CHECKBOX && type != CT_RADIO) { int ch = L(c, st->height, 0); if (ch > fh) h = ch; }
    if (w > c->vw - Z(c, 16)) w = c->vw - Z(c, 16);
    int ctl = new_ctl(c, n, type);
    if (ctl < 0) return;
    struct mark m = mark_now(c);
    struct ditem *d = emit(c, DI_CONTROL);
    if (!d) return;
    d->x = 0; d->y = 0; d->w = w; d->h = h;
    d->u.control.ctl = ctl;
    d->link = n;                    /* hit testing: the control itself */
    d->src = n;
    d->gray = text_gray(c, st->color);
    struct iitem *it = iadd(l);
    if (!it) return;
    it->kind = IT_ATOM;
    it->w = (float)w + Z(c, 4);
    it->ah = h;
    it->m = m;
    it->owner = n;
    int a = ttf_ascent(f);
    it->asc = a + (h - fh) / 2;
    it->desc = h - it->asc;
    l->last_space = false;
}

/* ------------------------------------------------------------ out of flow */

static void place_float(struct lctx *c, struct node *n, int x0, int x1, int y)
{
    const struct style *st = n->st;
    int cw = x1 - x0;
    int w;
    if (st->width.u == U_LEN) w = L(c, st->width, cw) + (st->border_box ? 0 : pads(c, st, false));
    else {
        int mn, mx;
        measure(c, n, st, &mn, &mx);
        w = mx < cw ? mx : (mn > cw ? cw : cw);
        if (w > cw) w = cw;
    }
    int ml = st->margin[3].u == U_LEN ? L(c, st->margin[3], cw) : 0, mr = st->margin[1].u == U_LEN ? L(c, st->margin[1], cw) : 0;
    int mt = st->margin[0].u == U_LEN ? L(c, st->margin[0], cw) : 0, mb = st->margin[2].u == U_LEN ? L(c, st->margin[2], cw) : 0;
    int ow = w + ml + mr;
    if (ow > cw) { ow = cw; w = cw - ml - mr; if (w < 1) w = 1; }
    if (st->clear) y = clear_y(c, y, st->clear);
    /* find room */
    int lx, rx;
    for (int guard = 0; guard < 50; guard++) {
        avail_at(c, y, 1, x0, x1, &lx, &rx);
        if (rx - lx >= ow || !c->bfc || !c->bfc->n) break;
        int ny = y;
        for (int i = 0; i < c->bfc->n; i++) {
            const struct flt *f = &c->bfc->f[i];
            if (f->y <= y && f->y + f->h > y && (ny == y || f->y + f->h < ny)) ny = f->y + f->h;
        }
        if (ny == y) break;
        y = ny;
    }
    int fx = st->fl == FL_LEFT ? lx + ml : rx - mr - w;
    struct bfc *nb = calloc(1, sizeof(struct bfc)), *ob = c->bfc;
    if (nb) c->bfc = nb;
    int h = block_box(c, n, fx, y + mt, w, w);
    c->bfc = ob;
        free(nb);
    if (c->bfc && c->bfc->n < 48) c->bfc->f[c->bfc->n++] = (struct flt){ fx - ml, y, ow, h + mt + mb, st->fl };
}

static void queue_abs(struct lctx *c, struct node *n, int sx, int sy)
{
    if (n->st->position == P_FIXED && c->p->opt.hide_fixed) { c->p->fixed_hidden = true; return; }
    struct cb *cb = c->cb;
    if (n->st->position == P_FIXED) while (cb->up) cb = cb->up;
    if (cb->n < 48) cb->pending[cb->n++] = (struct pend){ n, sx, sy };
}

static void run_abs(struct lctx *c, struct cb *cb)
{
    for (int i = 0; i < cb->n; i++) {
        struct node *n = cb->pending[i].n;
        const struct style *st = n->st;
        int cw = cb->w;
        int w;
        bool lset = st->inset[3].u == U_LEN, rset = st->inset[1].u == U_LEN, tset = st->inset[0].u == U_LEN, bset = st->inset[2].u == U_LEN;
        if (st->width.u == U_LEN) w = L(c, st->width, cw) + (st->border_box ? 0 : pads(c, st, false));
        else if (lset && rset) w = cw - L(c, st->inset[3], cw) - L(c, st->inset[1], cw);
        else { int mn, mx; measure(c, n, st, &mn, &mx); w = mx < cw ? mx : cw; if (w < mn) w = mn < cw ? mn : cw; }
        if (w < 1) w = 1;
        int x = lset ? cb->x + L(c, st->inset[3], cw) : rset ? cb->x + cw - L(c, st->inset[1], cw) - w : cb->pending[i].sx;
        int y = tset ? cb->y + L(c, st->inset[0], cb->h) : cb->pending[i].sy;
        struct bfc *nb = calloc(1, sizeof(struct bfc)), *ob = c->bfc;
        if (nb) c->bfc = nb;
        struct mark m = mark_now(c);
        int h = block_box(c, n, x, y, w, w);
        c->bfc = ob;
        free(nb);
        if (!tset && bset) translate(c, m, 0, cb->y + cb->h - L(c, st->inset[2], cb->h) - h - y);
    }
    cb->n = 0;
}

/* ------------------------------------------------------------ tables */

static void table_layout(struct lctx *c, struct node *t, int x, int y, int w, int *out_h)
{
    const struct style *ts = t->st;
    /* rows */
    struct node **rows = malloc(sizeof(*rows) * 512);
    if (!rows) { *out_h = 0; return; }
    int nr = 0;
    struct node *caption = NULL;
    for (struct node *k = t->first; k && nr < 512; k = k->next) {
        if (k->type != N_ELEM || !k->st || k->st->display == D_NONE) continue;
        if (k->st->display == D_ROW) rows[nr++] = k;
        else if (k->st->display == D_ROW_GROUP) {
            for (struct node *r = k->first; r && nr < 512; r = r->next)
                if (r->type == N_ELEM && r->st && r->st->display == D_ROW) rows[nr++] = r;
        } else if (k->st->display == D_CAPTION) caption = k;
    }
    int cy = y;
    if (caption) cy += block_box(c, caption, x, cy, w, w);
    /* columns */
    int ncol = 0;
    for (int r = 0; r < nr; r++) {
        int cnt = 0;
        for (struct node *cell = rows[r]->first; cell; cell = cell->next)
            if (cell->type == N_ELEM && cell->st && cell->st->display == D_CELL) { int s = node_attr(cell, "colspan") ? atoi(node_attr(cell, "colspan")) : 1; cnt += s < 1 ? 1 : s > 50 ? 50 : s; }
        if (cnt > ncol) ncol = cnt;
    }
    if (!ncol || !nr) { *out_h = cy - y; free(rows); return; }
    if (ncol > 64) ncol = 64;
    int cmin[64] = { 0 }, cmax[64] = { 0 };
    int sp = Z(c, 2);
    const char *battr = node_attr(t, "border");
    bool cell_border = battr && atoi(battr) > 0;
    const char *cps = node_attr(t, "cellpadding");
    int cellpad = cps ? Z(c, atoi(cps)) : -1;
    for (int r = 0; r < nr; r++) {
        int col = 0;
        for (struct node *cell = rows[r]->first; cell && col < ncol; cell = cell->next) {
            if (cell->type != N_ELEM || !cell->st || cell->st->display != D_CELL) continue;
            int span = node_attr(cell, "colspan") ? atoi(node_attr(cell, "colspan")) : 1;
            if (span < 1) span = 1;
            if (col + span > ncol) span = ncol - col;
            int mn, mx;
            measure(c, cell, cell->st, &mn, &mx);
            if (cellpad >= 0) { mn += 2 * cellpad; mx += 2 * cellpad; }
            if (cell->st->width.u == U_LEN && cell->st->width.pct > 0) { int pw = L(c, cell->st->width, w); if (pw > mx) mx = pw; }
            for (int k = 0; k < span; k++) {
                if (mn / span > cmin[col + k]) cmin[col + k] = mn / span;
                if (mx / span > cmax[col + k]) cmax[col + k] = mx / span;
            }
            col += span;
        }
    }
    int avail = w - sp * (ncol + 1);
    int smin = 0, smax = 0;
    for (int i = 0; i < ncol; i++) { if (cmax[i] < cmin[i]) cmax[i] = cmin[i]; smin += cmin[i]; smax += cmax[i]; }
    int cw[64];
    bool fixed_w = ts->width.u == U_LEN;
    int target = fixed_w ? avail : (smax < avail ? smax : avail);
    if (smax <= target) {
        for (int i = 0; i < ncol; i++) cw[i] = smax ? cmax[i] + (target - smax) * cmax[i] / smax : target / ncol;
    } else if (smin <= target) {
        int extra = target - smin, range = smax - smin;
        for (int i = 0; i < ncol; i++) cw[i] = cmin[i] + (range ? (int)((long long)extra * (cmax[i] - cmin[i]) / range) : 0);
    } else {
        for (int i = 0; i < ncol; i++) cw[i] = smin ? (int)((long long)target * cmin[i] / smin) : target / ncol;
    }
    int tw = sp;
    for (int i = 0; i < ncol; i++) tw += cw[i] + sp;
    cy += sp;
    for (int r = 0; r < nr; r++) {
        int col = 0, cx = x + sp, rh = 0;
        struct mark rm = mark_now(c);
        struct cellmark { struct mark m; int h; uint8_t va; };
        struct cellmark *cells = malloc(sizeof(*cells) * 64);
        if (!cells) break;
        int ncells = 0;
        draw_box_decor(c, rows[r]->st, x, cy, tw, 0, false);
        for (struct node *cell = rows[r]->first; cell && col < ncol; cell = cell->next) {
            if (cell->type != N_ELEM || !cell->st || cell->st->display != D_CELL) continue;
            int span = node_attr(cell, "colspan") ? atoi(node_attr(cell, "colspan")) : 1;
            if (span < 1) span = 1;
            if (col + span > ncol) span = ncol - col;
            int ww = 0;
            for (int k = 0; k < span; k++) ww += cw[col + k] + (k ? sp : 0);
            struct style *cst = cell->st;
            if (cell_border && !cst->border_style[0]) for (int s = 0; s < 4; s++) { cst->border_style[s] = 1; cst->border[s] = 1; cst->border_color[s] = 0x80; }
            if (cellpad >= 0) for (int s = 0; s < 4; s++) cst->padding[s] = (struct len){ (float)cellpad / c->Z, 0, U_LEN };
            struct bfc *nb = calloc(1, sizeof(struct bfc)), *ob = c->bfc;
            if (nb) c->bfc = nb;
            struct mark m = mark_now(c);
            int h = block_box(c, cell, cx, cy, ww, ww);
            c->bfc = ob;
        free(nb);
            if (ncells < 64) { cells[ncells].m = m; cells[ncells].h = h; cells[ncells].va = cst->valign; ncells++; }
            if (h > rh) rh = h;
            cx += ww + sp;
            col += span;
        }
        (void)rm;
        /* vertical-align: middle in cells shorter than the row */
        for (int i = ncells - 1; i >= 0; i--) {
            if (cells[i].va != VA_MIDDLE || cells[i].h >= rh) continue;
            struct mark end = i + 1 < ncells ? cells[i + 1].m : mark_now(c);
            struct layout *Lt = c->L;
            int dy = (rh - cells[i].h) / 2;
            for (int k = cells[i].m.items; k < end.items; k++) Lt->items[k].y += dy;
        }
        free(cells);
        cy += rh + sp;
    }
    free(rows);
    *out_h = cy - y;
}

/* ------------------------------------------------------------ flex / grid */

/* per-container work arrays live on the heap: flex boxes nest deeply and the
 * loader task's stack is 64 KB */
struct flexwork {
    struct node *items[256];
    int basis[256], minw[256], fw[256], span[256], hs[256];
    float grow[256], shrink[256];
    struct mark marks[256];
};

static int flex_layout_in(struct lctx *c, struct node *n, int x, int y, int w, struct flexwork *F)
{
    const struct style *st = n->st;
    struct node **items = F->items;
    int ni = 0;
    for (struct node *k = n->first; k && ni < 256; k = k->next) {
        if (k->type == N_TEXT) {
            bool blank = true;
            for (uint32_t i = 0; i < k->tlen; i++) if (!isspace((unsigned char)k->text[i])) { blank = false; break; }
            if (!blank) items[ni++] = k;
            continue;
        }
        if (k->type != N_ELEM || !k->st || k->st->display == D_NONE) continue;
        if (k->st->position == P_ABSOLUTE || k->st->position == P_FIXED) { queue_abs(c, k, x, y); continue; }
        items[ni++] = k;
    }
    int gapc = Z(c, st->gap_col), gapr = Z(c, st->gap_row);
    if (!ni) return 0;
    bool grid = st->display == D_GRID;
    if (st->flex_col || (grid && st->grid_cols <= 1)) {
        int cy = y;
        for (int i = 0; i < ni; i++) {
            struct node *k = items[i];
            if (k->type == N_TEXT) {
                struct iline l = { 0 };
                add_text(c, &l, k->text, k->tlen, st, n);
                cy += inline_layout(c, &l, x, cy, w, st);
                free(l.it);
            } else {
                const struct style *ks = k->st;
                int mt = ks->margin[0].u == U_LEN ? L(c, ks->margin[0], w) : 0, mb = ks->margin[2].u == U_LEN ? L(c, ks->margin[2], w) : 0;
                int bw = -1;
                if (st->align_items == 1 || st->align_items == 2) {     /* centred columns shrink to fit */
                    int mn, mx;
                    measure(c, k, ks, &mn, &mx);
                    if (ks->width.u != U_LEN && mx < w) bw = mx;
                }
                struct mark m = mark_now(c);
                int h = block_box(c, k, x, cy + mt, w, bw > 0 ? bw : 0);
                if (bw > 0) translate(c, m, st->align_items == 1 ? (w - bw) / 2 : w - bw, 0);
                cy += mt + h + mb;
            }
            if (i + 1 < ni) cy += gapr;
        }
        return cy - y;
    }
    /* row: bases */
    int *basis = F->basis, *minw = F->minw, *fw = F->fw;
    float *grow = F->grow, *shrink = F->shrink;
    for (int i = 0; i < ni; i++) {
        struct node *k = items[i];
        int mn, mx;
        measure(c, k, k->type == N_TEXT ? st : k->st, &mn, &mx);
        const struct style *ks = k->type == N_ELEM ? k->st : NULL;
        int b = mx;
        if (grid) b = (w - gapc * (st->grid_cols - 1)) / st->grid_cols;
        else if (ks && ks->flex_basis.u == U_LEN) b = L(c, ks->flex_basis, w) + (ks->border_box ? 0 : pads(c, ks, false));
        else if (ks && ks->width.u == U_LEN) b = L(c, ks->width, w) + (ks->border_box ? 0 : pads(c, ks, false));
        if (ks && ks->max_width.u == U_LEN) { int m = L(c, ks->max_width, w); if (b > m) b = m; }
        basis[i] = b;
        minw[i] = grid ? b : (ks && ks->min_width.u == U_LEN && (ks->min_width.px || ks->min_width.pct) ? L(c, ks->min_width, w) : mn);
        if (minw[i] > w) minw[i] = w;
        grow[i] = ks ? ks->flex_grow : 0;
        shrink[i] = ks ? ks->flex_shrink : 1;
    }
    int cy = y;
    int i = 0;
    int cols = grid ? st->grid_cols : 0;
    int *span = F->span;
    if (grid) {
        /* a 12-track desktop grid on a 6" screen: fewer, readable tracks (spans scaled alike) */
        int max_cols = (int)((float)w / c->Z / 150.0f);
        if (max_cols < 1) max_cols = 1;
        float f = cols > max_cols ? (float)max_cols / (float)cols : 1.0f;
        int ncols = cols > max_cols ? max_cols : cols;
        for (int k = 0; k < ni; k++) {
            const struct style *ks = items[k]->type == N_ELEM ? items[k]->st : NULL;
            int sp = ks && ks->grid_span ? ks->grid_span : 1;
            if (sp < 0 || sp > cols) sp = cols;
            sp = (int)lroundf((float)sp * f);
            span[k] = sp < 1 ? 1 : sp > ncols ? ncols : sp;
        }
        cols = ncols;
        int track = (w - gapc * (cols - 1)) / cols;
        for (int k = 0; k < ni; k++) basis[k] = minw[k] = track * span[k] + gapc * (span[k] - 1);
    }
    while (i < ni) {
        /* one line */
        int j = i, sum = 0, used_tracks = 0;
        while (j < ni) {
            int add = basis[j] + (j > i ? gapc : 0);
            if (grid && used_tracks + span[j] > cols && j > i) break;
            if ((st->flex_wrap || grid) && j > i && sum + add > w + 2) break;
            sum += add;
            if (grid) used_tracks += span[j];
            j++;
        }
        int free_sp = w - sum;
        float tg = 0, ts = 0;
        for (int k = i; k < j; k++) { tg += grow[k]; ts += shrink[k] * (float)basis[k]; }
        for (int k = i; k < j; k++) {
            fw[k] = basis[k];
            if (free_sp > 0 && tg > 0) fw[k] += (int)((float)free_sp * grow[k] / tg);
            else if (free_sp < 0 && ts > 0) { fw[k] += (int)((float)free_sp * shrink[k] * (float)basis[k] / ts); if (fw[k] < minw[k]) fw[k] = minw[k]; }
        }
        /* still too wide without wrapping (desktop rows on a phone screen): stack instead */
        int total = 0;
        for (int k = i; k < j; k++) total += fw[k] + (k > i ? gapc : 0);
        /* still too wide without wrapping: a carousel (overflow scroll / hidden) stays a row and is cut at
         * the edge as a browser shows it; anything else (desktop rows on a phone screen) is stacked */
        /* items squeezed below a readable width (one word per line) are no row either */
        bool squeezed = false;
        if (!grid && j - i > 1)
            for (int k = i; k < j; k++) {
                int mn, mx;
                measure(c, items[k], items[k]->type == N_TEXT ? st : items[k]->st, &mn, &mx);
                if (fw[k] < Z(c, 90) && mx > fw[k] + Z(c, 20)) squeezed = true;
            }
        if (squeezed && st->overflow_hidden) {
            /* a carousel: keep a readable card width and let the row run off the edge */
            for (int k = i; k < j; k++) if (fw[k] < Z(c, 160)) fw[k] = basis[k] > Z(c, 160) ? (basis[k] < w * 4 / 5 ? basis[k] : w * 4 / 5) : Z(c, 160);
            total = 0;
            for (int k = i; k < j; k++) total += fw[k] + (k > i ? gapc : 0);
        }
        if (((total > w + Z(c, 8) && !st->overflow_hidden) || (squeezed && !st->overflow_hidden)) && !grid) {
            for (int k = i; k < j; k++) {
                struct node *it = items[k];
                if (it->type == N_TEXT) { struct iline l = { 0 }; add_text(c, &l, it->text, it->tlen, st, n); cy += inline_layout(c, &l, x, cy, w, st); free(l.it); }
                else cy += block_box(c, it, x, cy, w, 0);
                if (k + 1 < j) cy += gapr;
            }
            i = j;
            if (i < ni) cy += gapr;
            continue;
        }
        int lead = 0, between = gapc;
        int used = total;
        if (tg == 0 && used < w) {
            int fs = w - used;
            if (st->justify == 1) lead = fs / 2;
            else if (st->justify == 2) lead = fs;
            else if (st->justify == 3 && j - i > 1) between += fs / (j - i - 1);
            else if (st->justify == 4) { between += fs / (j - i); lead = fs / (j - i) / 2; }
        }
        int cx = x + lead, lh = 0;
        struct mark *marks = F->marks;
        int *hs = F->hs;
        for (int k = i; k < j; k++) {
            struct node *it = items[k];
            marks[k] = mark_now(c);
            struct bfc *nb = calloc(1, sizeof(struct bfc)), *ob = c->bfc;
            if (nb) c->bfc = nb;
            int h;
            if (it->type == N_TEXT) { struct iline l = { 0 }; add_text(c, &l, it->text, it->tlen, st, n); h = inline_layout(c, &l, cx, cy, fw[k], st); free(l.it); }
            else {
                const struct style *ks = it->st;
                int mt = ks->margin[0].u == U_LEN ? L(c, ks->margin[0], w) : 0, mb = ks->margin[2].u == U_LEN ? L(c, ks->margin[2], w) : 0;
                h = block_box(c, it, cx, cy + mt, fw[k], fw[k]) + mt + mb;
            }
            c->bfc = ob;
        free(nb);
            hs[k] = h;
            if (h > lh) lh = h;
            cx += fw[k] + between;
        }
        if (st->align_items == 1 || st->align_items == 2) {
            for (int k = j - 1; k >= i; k--) {
                int dy = st->align_items == 1 ? (lh - hs[k]) / 2 : lh - hs[k];
                if (dy > 0) translate(c, marks[k], 0, dy);
            }
        }
        cy += lh;
        i = j;
        if (i < ni) cy += gapr;
    }
    return cy - y;
}

static int flex_layout(struct lctx *c, struct node *n, int x, int y, int w)
{
    struct flexwork *F = malloc(sizeof(*F));
    if (!F) return flow_children(c, n, x, y, w);
    int h = flex_layout_in(c, n, x, y, w, F);
    free(F);
    return h;
}

/* ------------------------------------------------------------ list markers */

static void roman(int n, bool upper, char *out)
{
    static const struct { int v; const char *s; } t[] = { { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" },
        { 90, "xc" }, { 50, "l" }, { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" } };
    out[0] = 0;
    for (int i = 0; i < 13 && n > 0; i++) while (n >= t[i].v && strlen(out) < 20) { strcat(out, t[i].s); n -= t[i].v; }
    if (upper) for (char *p = out; *p; p++) *p = (char)toupper((unsigned char)*p);
}

static void list_marker(struct lctx *c, struct node *li, int x, struct mark m)
{
    const struct style *st = li->st;
    if (st->list == LS_NONE || st->visibility) return;
    int idx = 1;
    struct node *list = li->parent;
    const char *start = list ? node_attr(list, "start") : NULL;
    if (start) idx = atoi(start);
    for (struct node *s = list ? list->first : NULL; s && s != li; s = s->next)
        if (s->type == N_ELEM && s->st && s->st->display == D_LIST_ITEM) idx++;
    const char *v = node_attr(li, "value");
    if (v) idx = atoi(v);
    char txt[32];
    switch (st->list) {
    case LS_DISC: strcpy(txt, "\xE2\x80\xA2"); break;
    case LS_CIRCLE: strcpy(txt, "\xE2\x97\xA6"); break;
    case LS_SQUARE: strcpy(txt, "\xE2\x96\xAA"); break;
    case LS_DECIMAL: snprintf(txt, sizeof(txt), "%d.", idx); break;
    case LS_LOWER_ALPHA: case LS_UPPER_ALPHA: snprintf(txt, sizeof(txt), "%c.", (st->list == LS_LOWER_ALPHA ? 'a' : 'A') + (idx - 1) % 26); break;
    default: roman(idx, st->list == LS_UPPER_ROMAN, txt); strcat(txt, "."); break;
    }
    /* align with the first text line of the item */
    int y = -1;
    for (int i = m.items; i < c->L->nitems; i++) if (c->L->items[i].kind == DI_TEXT) { y = c->L->items[i].y; break; }
    struct tfont *f = font_of(c, st);
    if (!f || y < 0) return;
    float tw = ttf_width(f, txt, strlen(txt));
    struct ditem *d = emit(c, DI_TEXT);
    if (!d) return;
    d->u.text.s = ar_strdup(&c->L->ar, txt);
    d->u.text.n = (uint16_t)strlen(txt);
    d->u.text.font = f;
    d->u.text.x = (float)x - tw - (float)Z(c, 6);
    d->u.text.ascent = (int16_t)ttf_ascent(f);
    d->x = (int16_t)d->u.text.x;
    d->y = y;
    d->w = (int)tw;
    d->h = ttf_ascent(f) + ttf_descent(f);
    d->gray = text_gray(c, st->color);
    d->link = NULL;
}

/* ------------------------------------------------------------ blocks */

/* a floated / positioned / flex-item image or control: one atom on its own line */
__attribute__((noinline)) static int replaced_box(struct lctx *c, struct node *n, int x, int y, int w)
{
    struct iline l = { 0 };
    l.last_space = true;
    atom_box(c, &l, n, w);
    struct style tmp = *n->st;
    tmp.align = TA_LEFT;
    tmp.indent = 0;
    int h = inline_layout(c, &l, x, y, w, &tmp);
    free(l.it);
    return h;
}

/* Lay out a block-level element with its border box at (x + margin-left, y)
 * inside a containing block of width cw. forced_w > 0: border-box width
 * decided by the caller (cells, flex items). Returns the border-box height. */
static int block_box(struct lctx *c, struct node *n, int x, int y, int cw, int forced_w)
{
    const struct style *st = n->st;
    if (c->depth > 90) return 0;
    if (replaced(n)) return replaced_box(c, n, x, y, forced_w > 0 ? forced_w : cw);
    c->depth++;
    int bt = Z(c, st->border[0]), br = Z(c, st->border[1]), bb = Z(c, st->border[2]), bl = Z(c, st->border[3]);
    int pt = L(c, st->padding[0], cw), pr = L(c, st->padding[1], cw), pb = L(c, st->padding[2], cw), pl = L(c, st->padding[3], cw);
    if (pt < 0) pt = 0;
    if (pr < 0) pr = 0;
    if (pb < 0) pb = 0;
    if (pl < 0) pl = 0;
    int ml = st->margin[3].u == U_LEN ? L(c, st->margin[3], cw) : 0, mr = st->margin[1].u == U_LEN ? L(c, st->margin[1], cw) : 0;
    int bw;                                        /* border-box width */
    if (forced_w > 0) { bw = forced_w; ml = mr = 0; }
    else if (st->width.u == U_LEN) {
        bw = L(c, st->width, cw) + (st->border_box ? 0 : pl + pr + bl + br);
    } else bw = cw - ml - mr;
    if (forced_w <= 0) {
        if (st->max_width.u == U_LEN) { int m = L(c, st->max_width, cw) + (st->border_box ? 0 : pl + pr + bl + br); if (bw > m) bw = m; }
        if (st->min_width.u == U_LEN) { int m = L(c, st->min_width, cw) + (st->border_box ? 0 : pl + pr + bl + br); if (bw < m) bw = m; }
        if (bw > cw && st->width.u == U_LEN && !node_is(n, "table")) bw = cw;   /* fixed widths wider than a phone screen */
        int free_sp = cw - bw - ml - mr;
        bool al = st->margin[3].u == U_AUTO, ar = st->margin[1].u == U_AUTO;
        if (free_sp > 0) {
            if (al && ar) ml += free_sp / 2;
            else if (al) ml += free_sp;
        }
        if (node_is(n, "table") && st->width.u != U_LEN) {
            /* tables shrink to their content */
        }
    }
    if (bw < 0) bw = 0;
    int bx = x + ml;
    int cx = bx + bl + pl, cy = y + bt + pt, cwid = bw - bl - br - pl - pr;
    if (cwid < 1) cwid = 1;
    add_anchor(c, n, y);
    /* background first (painted below the content); height patched afterwards */
    uint8_t obg = c->bg;
    int bg_item = -1;
    if (st->bg_alpha > 60 && st->bg != c->bg && !st->visibility && !st->masked) {
        struct ditem *d = emit(c, DI_RECT);
        if (d) { d->x = (int16_t)bx; d->y = y; d->w = bw; d->gray = st->bg; d->link = NULL; bg_item = c->L->nitems - 1; }
    }
    if (st->bg_alpha > 60 && !st->masked) c->bg = st->bg;
    struct node *ol = c->link;
    if (node_is(n, "a") && node_attr(n, "href")) c->link = n;
    if (node_is(n, "button")) {
        const char *t = node_attr(n, "type");
        new_ctl(c, n, t && ci_eq(t, "button") ? CT_BUTTON : t && ci_eq(t, "reset") ? CT_RESET : CT_SUBMIT);
        c->link = n;
    }
    int oclip = c->clip;
    int myclip = 0;
    /* overflow on the document itself scrolls the page, never clips it */
    bool root = node_is(n, "html") || node_is(n, "body");
    bool pct_h = st->height.u == U_LEN && st->height.pct != 0;
    /* a percentage height only means something against a definite height (the viewport for the root
     * and fixed / absolute boxes); otherwise it is auto */
    bool height_set = st->height.u == U_LEN && (!pct_h || root || st->position == P_ABSOLUTE || st->position == P_FIXED);
    bool clip_y = !root && (st->overflow_hidden & 2) && (height_set || st->max_height.u == U_LEN);
    bool clip_x = !root && (st->overflow_hidden & 1);
    bool clips = clip_x || clip_y;
    if (clips) { myclip = push_clip(c, clip_x ? bx : -(1 << 20), y, clip_x ? bw : (1 << 21), 1 << 28); c->clip = myclip; }
    struct cb *mycb = NULL, *ocb = c->cb;
    bool positioned = st->position == P_RELATIVE || st->position == P_ABSOLUTE || st->position == P_STICKY ||
                      (st->position == P_FIXED && !c->p->opt.hide_fixed);
    if (positioned && (mycb = calloc(1, sizeof(*mycb)))) { mycb->x = bx; mycb->y = y; mycb->w = bw; mycb->up = c->cb; c->cb = mycb; }
    struct bfc *nb = NULL, *ob = c->bfc;
    bool new_bfc = st->overflow_hidden || st->display == D_FLEX || st->display == D_GRID || st->display == D_TABLE ||
                   st->display == D_CELL || (n->parent && n->parent->type == N_DOC);
    if (new_bfc) {
        /* a new formatting context sits beside floats, not under them */
        if (ob && ob->n && forced_w <= 0) {
            int lx, rx;
            avail_at(c, y, Z(c, 20), bx, bx + bw, &lx, &rx);
            if (rx - lx < bw && rx - lx > Z(c, 80)) { int d = lx - bx; bx = lx; cx += d; bw = rx - lx; cwid = bw - bl - br - pl - pr; if (cwid < 1) cwid = 1; }
        }
        nb = calloc(1, sizeof(struct bfc));
        if (nb) c->bfc = nb;
    }
    struct mark start = mark_now(c);
    int ch;
    if (st->display == D_TABLE || st->display == D_INLINE_TABLE) table_layout(c, n, cx, cy, cwid, &ch);
    else if (st->display == D_FLEX || st->display == D_INLINE_FLEX || st->display == D_GRID) ch = flex_layout(c, n, cx, cy, cwid);
    else ch = flow_children(c, n, cx, cy, cwid);
    if (new_bfc) {
        int fb = nb ? floats_bottom(nb) : 0;
        if (fb > cy + ch) ch = fb - cy;
        c->bfc = ob;
        free(nb);
    }
    if (st->display == D_LIST_ITEM) list_marker(c, n, cx, start);
    if (height_set) {
        int h = L(c, st->height, c->vh) - (st->border_box ? bt + bb + pt + pb : 0);
        if (h >= 0 && (h > ch || clip_y)) ch = h;
    }
    if (st->min_height.u == U_LEN) { int h = L(c, st->min_height, 0); if (st->min_height.pct == 0 && h > ch && h < c->vh * 2) ch = h; }
    if (st->max_height.u == U_LEN && clip_y) { int h = L(c, st->max_height, c->vh); if (h >= 0 && ch > h) ch = h; }
    int bh = bt + pt + ch + pb + bb;
    if (clip_y && myclip) c->L->clips[myclip - 1].h = bh;
    c->clip = oclip;
    if (bg_item >= 0) c->L->items[bg_item].h = bh;
    c->bg = obg;
    /* borders on top */
    draw_box_decor(c, st, bx, y, bw, bh, true);
    c->link = ol;
    {
        struct layout *Lb = c->L;
        if (Lb->nboxes == Lb->bcap) {
            int nc = Lb->bcap ? Lb->bcap * 2 : 256;
            struct lbox *nb2 = realloc(Lb->boxes, sizeof(*nb2) * (size_t)nc);
            if (nb2) { Lb->boxes = nb2; Lb->bcap = nc; }
        }
        if (Lb->nboxes < Lb->bcap) Lb->boxes[Lb->nboxes++] = (struct lbox){ n, bx, y, bw, bh };
    }
    if (mycb) {
        mycb->h = bh;
        run_abs(c, mycb);
        c->cb = ocb;
        free(mycb);
    }
    if (st->position == P_RELATIVE) {
        int dx = st->inset[3].u == U_LEN ? L(c, st->inset[3], cw) : st->inset[1].u == U_LEN ? -L(c, st->inset[1], cw) : 0;
        int dy = st->inset[0].u == U_LEN ? L(c, st->inset[0], 0) : st->inset[2].u == U_LEN ? -L(c, st->inset[2], 0) : 0;
        if (dx || dy) translate(c, start, dx, dy);
    }
    c->depth--;
    return bh;
}

static int margin_v(const struct lctx *c, const struct style *st, int side, int cw)
{
    return st->margin[side].u == U_LEN ? L(c, st->margin[side], cw) : 0;
}

/* children of a block container: runs of inline content become lines, blocks stack */
static int flow_children(struct lctx *c, struct node *n, int x, int y, int w)
{
    const struct style *st = n->st;
    int cy = y;
    int prev_mb = 0;
    bool any_block = false;
    struct iline l = { 0 };
    bool run_open = false;
    l.last_space = true;
    if (n->before) { add_text(c, &l, n->before, strlen(n->before), st, n); run_open = true; }
    for (struct node *k = n->first;; k = k->next) {
        bool flush = !k;
        bool inl = k && inline_level(k);
        if (k && k->type == N_ELEM && k->st && k->st->display != D_NONE && out_of_flow(c, k->st) && !run_open) inl = false;
        if (!inl && run_open) flush = true;
        if (flush && run_open) {
            if (!k && n->after) add_text(c, &l, n->after, strlen(n->after), st, n);
            bool content = false;
            for (int i = 0; i < l.n; i++) if (l.it[i].kind != IT_SPACE) { content = true; break; }
            if (content) {
                cy += prev_mb > 0 ? prev_mb : 0;
                prev_mb = 0;
                cy += inline_layout(c, &l, x, cy, w, st);
            }
            l.n = 0;
            l.last_space = true;
            run_open = false;
        }
        if (!k) break;
        if (inl) { collect(c, &l, k, st); run_open = true; continue; }
        if (k->type != N_ELEM || !k->st || k->st->display == D_NONE) continue;
        const struct style *ks = k->st;
        if (ks->display == D_CONTENTS) {
            /* children take its place: lay them out as a nested flow without a box */
            int h = flow_children(c, k, x, cy + (prev_mb > 0 ? prev_mb : 0), w);
            if (h) { cy += (prev_mb > 0 ? prev_mb : 0) + h; prev_mb = 0; }
            continue;
        }
        if (ks->fl) { place_float(c, k, x, x + w, cy + (prev_mb > 0 ? prev_mb : 0)); continue; }
        if (ks->position == P_ABSOLUTE || ks->position == P_FIXED) { queue_abs(c, k, x, cy + prev_mb); continue; }
        if (ks->display == D_COLUMN) continue;
        any_block = true;
        int mt = margin_v(c, ks, 0, w), mb = margin_v(c, ks, 2, w);
        int gap = prev_mb > mt ? prev_mb : mt;
        if (prev_mb < 0 || mt < 0) gap = prev_mb + mt;
        if (cy == y && gap > 0 && st->padding[0].px == 0 && st->border[0] == 0 && n->parent && n->parent->type == N_ELEM && !node_is(n, "body")) {
            /* first child's top margin collapses through its parent (kept small) */
        }
        int by = cy + gap;
        if (ks->clear) by = clear_y(c, by, ks->clear);
        int h = block_box(c, k, x, by, w, 0);
        cy = by + h;
        prev_mb = mb;
        (void)any_block;
    }
    free(l.it);
    cy += prev_mb > 0 ? prev_mb : 0;
    return cy - y;
}

/* ------------------------------------------------------------ entry */

struct layout *layout_page(struct web_page *p)
{
    struct layout *Lt = calloc(1, sizeof(*Lt));
    if (!Lt) return NULL;
    Lt->zoom = p->zoom;
    Lt->width = p->width;
    struct lctx c = { .p = p, .L = Lt, .Z = p->zoom, .vw = p->width, .vh = p->height, .bg = 255,
                      .font_override = p->opt.font, .reader = p->opt.reader };
    c.mcap = 4096;
    while (c.mcap < p->dom->nelems * 2) c.mcap *= 2;
    c.mc = calloc((size_t)c.mcap, sizeof(*c.mc));
    if (!c.mc) c.mcap = 0;
    struct bfc root_bfc = { .n = 0 };
    c.bfc = &root_bfc;
    struct cb icb = { .x = 0, .y = 0, .w = p->width, .h = p->height };
    c.cb = &icb;
    struct node *html = p->dom->html;
    int h = 0;
    if (html && html->st && html->st->display != D_NONE) {
        if (html->st->bg_alpha > 60) c.bg = html->st->bg;
        struct node *body = p->dom->body;
        if (body && body->st && body->st->bg_alpha > 60 && c.bg == 255) c.bg = body->st->bg;
        if (c.bg != 255) {                         /* page background */
            struct ditem *d = emit(&c, DI_RECT);
            if (d) { d->x = 0; d->y = 0; d->w = p->width; d->h = 1 << 26; d->gray = c.bg; d->link = NULL; }
        }
        h = block_box(&c, html, 0, 0, p->width, 0);
    }
    run_abs(&c, &icb);
    int fb = floats_bottom(&root_bfc);
    if (fb > h) h = fb;
    /* the document height: whatever was drawn lowest (absolute boxes included) */
    for (int i = 0; i < Lt->nitems; i++) {
        struct ditem *d = &Lt->items[i];
        if (d->h < (1 << 25) && d->y + d->h > h && d->y + d->h < (1 << 24)) h = d->y + d->h;
    }
    Lt->height = h;
    /* anchors */
    for (int i = 0; i < c.nanch; i++) {
        struct anchor *a = &c.anchors[i];
        a->n->y_anchor = a->item < Lt->nitems && Lt->items[a->item].kind != DI_RECT ? Lt->items[a->item].y : a->y;
        if (a->n->y_anchor < 0) a->n->y_anchor = 0;
    }
    /* control rectangles */
    for (int i = 0; i < Lt->nitems; i++) {
        struct ditem *d = &Lt->items[i];
        if (d->kind != DI_CONTROL || d->u.control.ctl < 0 || d->u.control.ctl >= p->nforms) continue;
        struct form_ctl *f = &p->forms[d->u.control.ctl];
        f->x = d->x; f->y = d->y; f->w = d->w; f->h = d->h;
    }
    /* sort line marks (atoms and floats add them out of order) */
    for (int i = 1; i < Lt->nlines; i++) {
        int t = Lt->line_tops[i], b = Lt->line_bottoms[i], j = i;
        while (j > 0 && Lt->line_tops[j - 1] > t) { Lt->line_tops[j] = Lt->line_tops[j - 1]; Lt->line_bottoms[j] = Lt->line_bottoms[j - 1]; j--; }
        Lt->line_tops[j] = t; Lt->line_bottoms[j] = b;
    }
    free(c.mc);
    free(c.anchors);
    return Lt;
}

static bool is_inside(const struct node *n, const struct node *anc)
{
    for (; n; n = n->parent) if (n == anc) return true;
    return false;
}

bool layout_node_rect(struct layout *Lt, const struct node *n, int *x, int *y, int *w, int *h)
{
    if (!Lt || !n) return false;
    for (int i = 0; i < Lt->nboxes; i++)
        if (Lt->boxes[i].n == n) { *x = Lt->boxes[i].x; *y = Lt->boxes[i].y; *w = Lt->boxes[i].w; *h = Lt->boxes[i].h; return true; }
    /* inline: the union of what it produced */
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < Lt->nitems; i++) {
        const struct ditem *d = &Lt->items[i];
        if (!d->src || !is_inside(d->src, n)) continue;
        if (d->x < x0) x0 = d->x;
        if (d->y < y0) y0 = d->y;
        if (d->x + d->w > x1) x1 = d->x + d->w;
        if (d->y + d->h > y1) y1 = d->y + d->h;
    }
    if (x1 < x0) return false;
    *x = x0; *y = y0; *w = x1 - x0; *h = y1 - y0;
    return true;
}

struct node *layout_node_at(struct layout *Lt, int x, int y)
{
    if (!Lt) return NULL;
    struct node *item = NULL;
    for (int i = Lt->nitems - 1; i >= 0; i--) {
        const struct ditem *d = &Lt->items[i];
        if (d->src && x >= d->x && x < d->x + d->w && y >= d->y && y < d->y + d->h) {
            item = d->src->type == N_TEXT ? d->src->parent : d->src;
            break;
        }
    }
    struct node *best = NULL;
    long long area = 1LL << 62;
    for (int i = 0; i < Lt->nboxes; i++) {
        const struct lbox *b = &Lt->boxes[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h && (long long)b->w * b->h <= area) {
            area = (long long)b->w * b->h;
            best = b->n;
        }
    }
    /* The painted item under the finger may be a container's background while
     * the finger is on a button inside it, just off the label's text (0.6.1:
     * taps on buttons went to the surrounding div). Prefer the smallest box
     * when it lies inside the item's element. */
    if (item && best && best != item)
        for (struct node *n = best->parent; n; n = n->parent)
            if (n == item) return best;
    return item ? item : best;
}

void layout_free(struct layout *Lt)
{
    if (!Lt) return;
    free(Lt->boxes);
    free(Lt->items);
    free(Lt->line_tops);
    free(Lt->line_bottoms);
    ar_free(&Lt->ar);
    free(Lt);
}
