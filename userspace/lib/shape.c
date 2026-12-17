/*
 * GlyphexOS - complex text layout (include/glyphex/shape.h).
 */
#define LOG_TAG "shape"
#include <glyphex/shape.h>
#include <glyphex/gfx.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>

#include "ttf_internal.h"

#include <stdlib.h>
#include <string.h>

#include "hb.h"
#include <SheenBidi/SheenBidi.h>

static bool complex_cp(uint32_t c)
{
    if (c < 0x300) return false;
    if (c < 0x370) return true;                         /* combining accents */
    if (c < 0x483) return false;
    if (c < 0x48A) return true;                         /* Cyrillic marks */
    if (c < 0x591) return false;
    if (c < 0x1100) return true;                        /* Hebrew, Arabic, Indic, Thai, Lao, Tibetan, Burmese */
    if (c >= 0x1780 && c < 0x1800) return true;         /* Khmer */
    if (c == 0x200E || c == 0x200F || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) return true;
    if (c >= 0x20D0 && c < 0x20E3) return true;
    if (c >= 0xFB1D && c < 0xFE00) return true;
    return c >= 0xFE70 && c < 0xFEFF;
}

static int strong(uint32_t c)                            /* 1 rtl, -1 ltr, 0 neither */
{
    if (c == 0x200F) return 1;
    if (c == 0x200E) return -1;
    if (c < 0x41) return 0;
    if (c < 0x590) return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && !(c >= 0x300 && c < 0x370)) ? -1 : 0;
    if (c < 0x900) return (c >= 0x591 && c < 0x5BE) || (c >= 0x610 && c < 0x61B) || (c >= 0x64B && c < 0x66E) || (c >= 0x600 && c < 0x608) ? 0 : 1;
    if (c >= 0xFB1D && c < 0xFE00) return 1;
    if (c >= 0xFE70 && c < 0xFEFF) return 1;
    if (c >= 0x2000 && c < 0x2C00) return 0;
    if (c >= 0x3000 && c < 0x3005) return 0;
    if (c >= 0x1F000) return c < 0x20000 ? 0 : -1;
    return -1;
}

bool shape_needed(const char *s, size_t n)
{
    const char *end = s + n;
    while (s < end && *s) {
        if ((uint8_t)*s < 0xCC) { s++; continue; }       /* below U+0300 */
        if (complex_cp(utf8_next(&s))) return true;
    }
    return false;
}

bool shape_is_rtl(const char *s, size_t n)
{
    const char *end = s + n;
    while (s < end && *s) {
        int d = strong(utf8_next(&s));
        if (d) return d > 0;
    }
    return false;
}

bool shape_has_rtl(const char *s, size_t n)
{
    const char *end = s + n;
    while (s < end && *s) {
        if ((uint8_t)*s < 0xD6) { s++; continue; }       /* below U+0590 */
        if (strong(utf8_next(&s)) > 0) return true;
    }
    return false;
}

/* ------------------------------------------------------------ cache
 *
 * Every piece of UI text is measured and then drawn, some of it three times:
 * the last few dozen lines are kept. */
#define CACHE 48
static struct entry {
    struct tfont *f;
    uint32_t hash, len, used;
    struct shaped r;
} cache[CACHE];
static uint32_t tick;

static uint32_t hash_text(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

void shape_forget(struct tfont *f)
{
    for (int i = 0; i < CACHE; i++)
        if (cache[i].f == f) { free(cache[i].r.g); memset(&cache[i], 0, sizeof(cache[i])); }
}

/* ------------------------------------------------------------ shaping */

static struct shaped_glyph *grow(struct shaped *r, int *cap, int more)
{
    if (r->n + more <= *cap) return r->g;
    int nc = (r->n + more) * 3 / 2 + 16;
    struct shaped_glyph *g = realloc(r->g, (size_t)nc * sizeof(*g));
    if (!g) return NULL;
    r->g = g;
    *cap = nc;
    return g;
}

/* one run of one direction in one font */
static bool shape_run(struct shaped *r, int *cap, struct tfont *font, const char *s, size_t n, size_t from, size_t to, bool rtl,
                      float *pen)
{
    hb_font_t *hf = tfont_hb(font);
    static hb_buffer_t *buf;
    if (!buf) buf = hb_buffer_create();
    if (!hf || !buf) return false;
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, s, (int)n, (unsigned)from, (int)(to - from));
    hb_buffer_set_direction(buf, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
    hb_buffer_guess_segment_properties(buf);
    hb_shape(hf, buf, NULL, 0);
    unsigned cnt;
    hb_glyph_info_t *gi = hb_buffer_get_glyph_infos(buf, &cnt);
    hb_glyph_position_t *gp = hb_buffer_get_glyph_positions(buf, &cnt);
    if (!grow(r, cap, (int)cnt)) return false;
    float scale = tfont_scale(font), bold = tfont_bold_extra(font);
    for (unsigned i = 0; i < cnt; i++) {
        struct shaped_glyph *g = &r->g[r->n++];
        g->font = font;
        g->glyph = (int)gi[i].codepoint;
        g->cluster = gi[i].cluster;
        g->x = *pen + (float)gp[i].x_offset * scale;
        g->y = (float)gp[i].y_offset * scale;
        g->advance = (float)gp[i].x_advance * scale + (gp[i].x_advance ? bold : 0);
        *pen += g->advance;
    }
    return true;
}

/* is this character drawn as part of the one before it (font choice follows) */
static bool joins_previous(uint32_t c)
{
    return (c >= 0x300 && c < 0x370) || (c >= 0x591 && c < 0x5C8 && c != 0x5BE && c != 0x5C0 && c != 0x5C3 && c != 0x5C6) ||
           (c >= 0x610 && c < 0x61B) || (c >= 0x64B && c < 0x660) || c == 0x670 || (c >= 0x6D6 && c < 0x6EE && c != 0x6DD && c != 0x6DE && c != 0x6E9) ||
           (c >= 0x8D3 && c < 0x900) || c == 0x200C || c == 0x200D || (c >= 0xFE00 && c < 0xFE10);
}

/* a run of one direction: split where the font changes */
static bool shape_level(struct shaped *r, int *cap, struct tfont *f, const char *s, size_t n, size_t from, size_t to, bool rtl, float *pen)
{
    struct { size_t a, b; struct tfont *f; } part[32];
    int np = 0;
    const char *p = s + from, *end = s + to;
    while (p < end) {
        size_t at = (size_t)(p - s);
        uint32_t c = utf8_next(&p);
        struct tfont *use;
        /* Spaces and marks stay with their word, if its font has them: the CJK
         * font has no space (until 0.13 a box was drawn after Chinese words). */
        if (np && joins_previous(c)) use = part[np - 1].f;
        else if (np && c == ' ' && tfont_for(part[np - 1].f, c) == part[np - 1].f) use = part[np - 1].f;
        else use = tfont_for(f, c);
        if (np && (part[np - 1].f == use || np == (int)ARRAY_SIZE(part))) part[np - 1].b = (size_t)(p - s);
        else { part[np].a = at; part[np].b = (size_t)(p - s); part[np].f = use; np++; }
    }
    for (int k = 0; k < np; k++) {
        int i = rtl ? np - 1 - k : k;
        if (!shape_run(r, cap, part[i].f, s, n, part[i].a, part[i].b, rtl, pen)) return false;
    }
    return true;
}

static bool layout(struct shaped *r, struct tfont *f, const char *s, size_t n)
{
    int cap = 0;
    float pen = 0;
    bool ok = true;
    r->rtl = shape_is_rtl(s, n);
    SBCodepointSequence seq = { SBStringEncodingUTF8, (void *)s, n };
    SBAlgorithmRef alg = SBAlgorithmCreate(&seq);
    SBParagraphRef par = alg ? SBAlgorithmCreateParagraph(alg, 0, n, r->rtl ? 1 : 0) : NULL;
    SBLineRef line = par ? SBParagraphCreateLine(par, 0, SBParagraphGetLength(par)) : NULL;
    if (line) {
        SBUInteger runs = SBLineGetRunCount(line);
        const SBRun *run = SBLineGetRunsPtr(line);
        for (SBUInteger i = 0; i < runs && ok; i++)
            ok = shape_level(r, &cap, f, s, n, run[i].offset, run[i].offset + run[i].length, (run[i].level & 1) != 0, &pen);
        SBLineRelease(line);
    } else {
        ok = shape_level(r, &cap, f, s, n, 0, n, r->rtl, &pen);
    }
    if (par) SBParagraphRelease(par);
    if (alg) SBAlgorithmRelease(alg);
    r->width = pen;
    return ok;
}

const struct shaped *shape_line(struct tfont *f, const char *s, size_t n)
{
    n = strnlen(s, n);
    const char *nl = memchr(s, '\n', n);
    if (nl) n = (size_t)(nl - s);
    uint32_t h = hash_text(s, n);
    struct entry *e = &cache[0];
    for (int i = 0; i < CACHE; i++) {
        if (cache[i].f == f && cache[i].hash == h && cache[i].len == n) { cache[i].used = ++tick; return &cache[i].r; }
        if (cache[i].used < e->used) e = &cache[i];
    }
    free(e->r.g);
    memset(e, 0, sizeof(*e));
    if (!layout(&e->r, f, s, n)) { free(e->r.g); memset(e, 0, sizeof(*e)); return NULL; }
    e->f = f; e->hash = h; e->len = (uint32_t)n; e->used = ++tick;
    return &e->r;
}
