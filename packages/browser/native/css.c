/*
 * GlyphexOS web engine: CSS.
 *
 * Parser for style sheets and style="" attributes: rules, @media (evaluated
 * for this screen: a grayscale, touch, ~430 px wide phone-like viewport),
 * @supports (assumed true), @import, @layer blocks; other at-rules skipped.
 * Selectors: type, universal, #id, .class, attributes ([a], =, ~=, |=, ^=,
 * $=, *=, i flag), combinators (descendant, >, +, ~), the structural
 * pseudo-classes (:first-child ... :nth-last-of-type(an+b), :root, :empty),
 * :not / :is / :where (compound arguments), :link, :checked, :disabled and
 * friends, ::before / ::after; anything else never matches.
 * Values: lengths (px em rem % vw vh vmin vmax pt pc in cm mm ex ch q), calc /
 * min / max / clamp, colors (names, #hex, rgb(a), hsl(a)) mapped to gray,
 * custom properties with var() and fallbacks, shorthands for margin,
 * padding, border, font, background, flex, list-style, inset, gap.
 *
 * Cascade: rules are bucketed by the id / class / tag of their rightmost
 * compound selector (like real browsers), matched right to left, sorted by
 * origin + importance, specificity and source order.
 */
#include "web_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------ properties */

enum {
    PR_NONE, PR_DISPLAY, PR_POSITION, PR_FLOAT, PR_CLEAR, PR_VISIBILITY, PR_WHITE_SPACE, PR_TEXT_ALIGN,
    PR_FONT_FAMILY, PR_FONT_STYLE, PR_FONT_WEIGHT, PR_FONT_SIZE, PR_FONT, PR_LINE_HEIGHT, PR_COLOR, PR_BG_COLOR,
    PR_BG, PR_BG_IMAGE, PR_MARGIN, PR_MT, PR_MR, PR_MB, PR_ML, PR_PADDING, PR_PT, PR_PR, PR_PB, PR_PL, PR_BORDER,
    PR_BT, PR_BR, PR_BB, PR_BL, PR_BORDER_WIDTH, PR_BORDER_STYLE, PR_BORDER_COLOR, PR_BTW, PR_BRW, PR_BBW, PR_BLW,
    PR_BTS, PR_BRS, PR_BBS, PR_BLS, PR_BTC, PR_BRC, PR_BBC, PR_BLC, PR_WIDTH, PR_HEIGHT, PR_MIN_WIDTH, PR_MAX_WIDTH,
    PR_MIN_HEIGHT, PR_MAX_HEIGHT, PR_TOP, PR_RIGHT, PR_BOTTOM, PR_LEFT, PR_INSET, PR_LIST_STYLE_TYPE, PR_LIST_STYLE,
    PR_TEXT_TRANSFORM, PR_TEXT_INDENT, PR_TEXT_DECORATION, PR_VERTICAL_ALIGN, PR_OVERFLOW, PR_BOX_SIZING,
    PR_LETTER_SPACING, PR_WORD_SPACING, PR_OPACITY, PR_FLEX_DIRECTION, PR_FLEX_WRAP, PR_FLEX_FLOW, PR_FLEX,
    PR_FLEX_GROW, PR_FLEX_SHRINK, PR_FLEX_BASIS, PR_JUSTIFY, PR_ALIGN_ITEMS, PR_Z_INDEX, PR_CONTENT, PR_GRID_COLS,
    PR_GAP, PR_ROW_GAP, PR_COL_GAP, PR_MARGIN_INLINE, PR_MARGIN_BLOCK, PR_PADDING_INLINE, PR_PADDING_BLOCK,
    PR_CLIP, PR_OVERFLOW_X, PR_OVERFLOW_Y, PR_GRID_COLUMN, PR_GRID_COL_END, PR_MASK, PR_COUNT
};

static const struct { const char *name; uint8_t id; } props[] = {
    { "align-items", PR_ALIGN_ITEMS }, { "background", PR_BG }, { "background-color", PR_BG_COLOR },
    { "background-image", PR_BG_IMAGE }, { "border", PR_BORDER }, { "border-bottom", PR_BB },
    { "border-bottom-color", PR_BBC }, { "border-bottom-style", PR_BBS }, { "border-bottom-width", PR_BBW },
    { "border-color", PR_BORDER_COLOR }, { "border-left", PR_BL }, { "border-left-color", PR_BLC },
    { "border-left-style", PR_BLS }, { "border-left-width", PR_BLW }, { "border-right", PR_BR },
    { "border-right-color", PR_BRC }, { "border-right-style", PR_BRS }, { "border-right-width", PR_BRW },
    { "border-style", PR_BORDER_STYLE }, { "border-top", PR_BT }, { "border-top-color", PR_BTC },
    { "border-top-style", PR_BTS }, { "border-top-width", PR_BTW }, { "border-width", PR_BORDER_WIDTH },
    { "bottom", PR_BOTTOM }, { "box-sizing", PR_BOX_SIZING }, { "clear", PR_CLEAR }, { "clip", PR_CLIP },
    { "clip-path", PR_CLIP }, { "color", PR_COLOR }, { "column-gap", PR_COL_GAP }, { "content", PR_CONTENT },
    { "display", PR_DISPLAY }, { "flex", PR_FLEX }, { "flex-basis", PR_FLEX_BASIS },
    { "flex-direction", PR_FLEX_DIRECTION }, { "flex-flow", PR_FLEX_FLOW }, { "flex-grow", PR_FLEX_GROW },
    { "flex-shrink", PR_FLEX_SHRINK }, { "flex-wrap", PR_FLEX_WRAP }, { "float", PR_FLOAT }, { "font", PR_FONT },
    { "font-family", PR_FONT_FAMILY }, { "font-size", PR_FONT_SIZE }, { "font-style", PR_FONT_STYLE },
    { "font-weight", PR_FONT_WEIGHT }, { "gap", PR_GAP }, { "grid-gap", PR_GAP },
    { "grid-column", PR_GRID_COLUMN }, { "grid-column-end", PR_GRID_COL_END }, { "grid-template-columns", PR_GRID_COLS },
    { "height", PR_HEIGHT }, { "inset", PR_INSET },
    { "justify-content", PR_JUSTIFY }, { "left", PR_LEFT }, { "letter-spacing", PR_LETTER_SPACING },
    { "line-height", PR_LINE_HEIGHT }, { "list-style", PR_LIST_STYLE }, { "list-style-type", PR_LIST_STYLE_TYPE },
    { "margin", PR_MARGIN }, { "margin-block", PR_MARGIN_BLOCK }, { "margin-block-end", PR_MB },
    { "margin-block-start", PR_MT }, { "margin-bottom", PR_MB }, { "margin-inline", PR_MARGIN_INLINE },
    { "margin-inline-end", PR_MR }, { "margin-inline-start", PR_ML }, { "margin-left", PR_ML },
    { "margin-right", PR_MR }, { "margin-top", PR_MT }, { "mask", PR_MASK }, { "mask-image", PR_MASK },
    { "max-height", PR_MAX_HEIGHT },
    { "max-width", PR_MAX_WIDTH }, { "min-height", PR_MIN_HEIGHT }, { "min-width", PR_MIN_WIDTH },
    { "opacity", PR_OPACITY }, { "overflow", PR_OVERFLOW }, { "overflow-x", PR_OVERFLOW_X }, { "overflow-y", PR_OVERFLOW_Y },
    { "padding", PR_PADDING }, { "padding-block", PR_PADDING_BLOCK }, { "padding-block-end", PR_PB },
    { "padding-block-start", PR_PT }, { "padding-bottom", PR_PB }, { "padding-inline", PR_PADDING_INLINE },
    { "padding-inline-end", PR_PR }, { "padding-inline-start", PR_PL }, { "padding-left", PR_PL },
    { "padding-right", PR_PR }, { "padding-top", PR_PT }, { "position", PR_POSITION }, { "right", PR_RIGHT },
    { "row-gap", PR_ROW_GAP }, { "text-align", PR_TEXT_ALIGN }, { "text-decoration", PR_TEXT_DECORATION },
    { "text-decoration-line", PR_TEXT_DECORATION }, { "text-indent", PR_TEXT_INDENT },
    { "text-transform", PR_TEXT_TRANSFORM }, { "top", PR_TOP }, { "vertical-align", PR_VERTICAL_ALIGN },
    { "visibility", PR_VISIBILITY }, { "white-space", PR_WHITE_SPACE }, { "width", PR_WIDTH },
    { "word-spacing", PR_WORD_SPACING }, { "z-index", PR_Z_INDEX },
};

static uint8_t prop_id(const char *s, size_t n)
{
    int lo = 0, hi = (int)(sizeof(props) / sizeof(props[0])) - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        int c = strncmp(props[m].name, s, n);
        if (c == 0 && props[m].name[n]) c = 1;
        if (c == 0) return props[m].id;
        if (c < 0) lo = m + 1; else hi = m - 1;
    }
    return PR_NONE;
}

/* ------------------------------------------------------------ structures */

enum { AT_EXISTS, AT_EQ, AT_WORD, AT_DASH, AT_PREFIX, AT_SUFFIX, AT_SUB };
struct attrsel { const char *name; const char *val; uint8_t op, ci; };

enum { PS_FIRST_CHILD, PS_LAST_CHILD, PS_ONLY_CHILD, PS_NTH_CHILD, PS_NTH_LAST_CHILD, PS_FIRST_OF_TYPE,
       PS_LAST_OF_TYPE, PS_ONLY_OF_TYPE, PS_NTH_OF_TYPE, PS_NTH_LAST_OF_TYPE, PS_ROOT, PS_EMPTY, PS_LINK, PS_NEVER,
       PS_ALWAYS, PS_NOT, PS_IS, PS_CHECKED, PS_DISABLED, PS_ENABLED, PS_PLACEHOLDER_SHOWN };
struct compound;
struct pseudo { uint8_t kind; int a, b; struct compound *args; int nargs; };

struct compound {
    const char *tag;             /* NULL = any */
    const char *id;
    const char **cls;
    struct attrsel *attrs;
    struct pseudo *ps;
    uint8_t ncls, nattrs, nps;
    uint8_t pe;                  /* 0 none, 1 ::before, 2 ::after, 3 unsupported pseudo-element */
    char comb;                   /* combinator to the compound on the left: ' ', '>', '+', '~' (0 = none) */
};

struct decl { uint8_t prop, important; const char *name; const char *value; };
struct rule { struct decl *d; int nd; };
struct selector { struct compound *c; int n; uint32_t spec; struct rule *rule; int order; uint8_t origin; };

struct sheet {
    struct selector *sel;
    int nsel, cap;
    int origin;
};

struct ctx {
    struct dom *d;
    struct sheet *sh;
    const char *base;
    float vw, vh;
    void (*import_cb)(void *, const char *);
    void *cbctx;
    int depth;
};

static int g_order;

/* ------------------------------------------------------------ media queries */

static float media_len(const char *v, float vw, float vh)
{
    float x = strtof(v, NULL);
    const char *u = v;
    while (*u && (isdigit((unsigned char)*u) || *u == '.' || *u == '-' || *u == '+')) u++;
    if (!strncmp(u, "em", 2) || !strncmp(u, "rem", 3)) return x * 16;
    if (!strncmp(u, "vw", 2)) return x * vw / 100;
    if (!strncmp(u, "vh", 2)) return x * vh / 100;
    if (!strncmp(u, "pt", 2)) return x * 4 / 3;
    return x;
}

static bool feature(const char *f, float vw, float vh)
{
    char buf[160];
    snprintf(buf, sizeof(buf), "%s", f);
    char *s = trim_inplace(buf);
    for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
    /* range syntax: "width >= 600px", "400px <= width <= 700px" */
    const char *ops[] = { ">=", "<=", ">", "<", "=" };
    for (int i = 0; i < 5; i++) {
        char *o = strstr(s, ops[i]);
        if (!o || strchr(s, ':')) continue;
        char lhs[80], rhs[80];
        snprintf(lhs, sizeof(lhs), "%.*s", (int)(o - s), s);
        snprintf(rhs, sizeof(rhs), "%s", o + strlen(ops[i]));
        char *l = trim_inplace(lhs), *r = trim_inplace(rhs);
        /* double range */
        for (int j = 0; j < 5; j++) {
            char *o2 = strstr(r, ops[j]);
            if (o2) {
                char mid[80];
                snprintf(mid, sizeof(mid), "%.*s", (int)(o2 - r), r);
                char a[200], b[200];
                snprintf(a, sizeof(a), "%s %s %s", l, ops[i], trim_inplace(mid));
                snprintf(b, sizeof(b), "%s %s %s", trim_inplace(mid), ops[j], o2 + strlen(ops[j]));
                return feature(a, vw, vh) && feature(b, vw, vh);
            }
        }
        bool feat_left = isalpha((unsigned char)l[0]);
        const char *fname = feat_left ? l : r;
        const char *val = feat_left ? r : l;
        float fv = !strcmp(fname, "width") ? vw : !strcmp(fname, "height") ? vh : !strcmp(fname, "aspect-ratio") ? vw / vh : -1;
        if (fv < 0) return false;
        float x = media_len(val, vw, vh);
        const char *op = ops[i];
        if (!feat_left) {                          /* 600px <= width  ->  width >= 600px */
            if (!strcmp(op, ">=")) op = "<="; else if (!strcmp(op, "<=")) op = ">=";
            else if (!strcmp(op, ">")) op = "<"; else if (!strcmp(op, "<")) op = ">";
        }
        if (!strcmp(op, ">=")) return fv >= x;
        if (!strcmp(op, "<=")) return fv <= x;
        if (!strcmp(op, ">")) return fv > x;
        if (!strcmp(op, "<")) return fv < x;
        return fv == x;
    }
    char *colon = strchr(s, ':');
    char *v = colon ? trim_inplace(colon + 1) : NULL;
    if (colon) *colon = 0;
    char *name = trim_inplace(s);
    if (!v) {
        if (!strcmp(name, "color")) return false;          /* grayscale screen */
        if (!strcmp(name, "monochrome") || !strcmp(name, "grid")) return !strcmp(name, "monochrome");
        if (!strcmp(name, "hover")) return false;
        return !strcmp(name, "orientation") || !strcmp(name, "pointer");
    }
    if (!strcmp(name, "min-width")) return vw >= media_len(v, vw, vh);
    if (!strcmp(name, "max-width")) return vw <= media_len(v, vw, vh);
    if (!strcmp(name, "width")) return fabsf(vw - media_len(v, vw, vh)) < 1;
    if (!strcmp(name, "min-height")) return vh >= media_len(v, vw, vh);
    if (!strcmp(name, "max-height")) return vh <= media_len(v, vw, vh);
    if (!strcmp(name, "min-device-width")) return vw >= media_len(v, vw, vh);
    if (!strcmp(name, "max-device-width")) return vw <= media_len(v, vw, vh);
    if (!strcmp(name, "orientation")) return !strcmp(v, vh >= vw ? "portrait" : "landscape");
    if (!strcmp(name, "prefers-color-scheme")) return !strcmp(v, "light");
    if (!strcmp(name, "prefers-reduced-motion")) return !strcmp(v, "reduce");
    if (!strcmp(name, "prefers-contrast")) return !strcmp(v, "more");
    if (!strcmp(name, "hover") || !strcmp(name, "any-hover")) return !strcmp(v, "none");
    if (!strcmp(name, "pointer") || !strcmp(name, "any-pointer")) return !strcmp(v, "coarse");
    if (strstr(name, "device-pixel-ratio")) {
        float r = strtof(v, NULL);
        return strncmp(name, "max", 3) ? 2.5f >= r : 2.5f <= r;
    }
    if (strstr(name, "resolution")) {
        float r = strtof(v, NULL);
        if (strstr(v, "dpi")) r /= 96;
        return strncmp(name, "max", 3) ? 2.5f >= r : 2.5f <= r;
    }
    if (!strcmp(name, "min-monochrome")) return atoi(v) <= 4;
    if (!strcmp(name, "monochrome")) return true;
    if (!strcmp(name, "min-color") || !strcmp(name, "color")) return false;
    if (!strcmp(name, "display-mode")) return !strcmp(v, "browser");
    if (!strcmp(name, "scripting")) return !strcmp(v, "none");
    if (!strcmp(name, "update")) return !strcmp(v, "slow");
    return false;
}

static bool one_query(const char *q, float vw, float vh)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", q);
    char *s = trim_inplace(buf);
    bool neg = false;
    if (!strncasecmp(s, "not ", 4)) { neg = true; s += 4; }
    else if (!strncasecmp(s, "only ", 5)) s += 5;
    bool ok = true;
    s = trim_inplace(s);
    if (isalpha((unsigned char)*s)) {
        char type[24];
        int i = 0;
        while (isalpha((unsigned char)*s) && i < 23) type[i++] = (char)tolower((unsigned char)*s++);
        type[i] = 0;
        if (strcmp(type, "all") && strcmp(type, "screen")) ok = false;
    }
    /* "and (f) and (g)" / "(f) or (g)" */
    bool any_or = ci_str(s, " or ") != NULL;
    bool or_ok = false;
    for (char *p = s; *p;) {
        char *o = strchr(p, '(');
        if (!o) break;
        int depth = 1;
        char *c = o + 1;
        while (*c && depth) { if (*c == '(') depth++; else if (*c == ')') depth--; c++; }
        char f[200];
        snprintf(f, sizeof(f), "%.*s", (int)(c - o - 2), o + 1);
        bool fv;
        if (f[0] == '(') fv = one_query(f, vw, vh);
        else {
            char *ff = trim_inplace(f);
            bool fneg = !strncasecmp(ff, "not ", 4);
            fv = fneg ? !feature(ff + 4, vw, vh) : feature(ff, vw, vh);
        }
        if (any_or) or_ok |= fv; else ok = ok && fv;
        p = c;
    }
    if (any_or) ok = ok && or_ok;
    return neg ? !ok : ok;
}

bool css_media_matches(const char *media, float vw, float vh)
{
    if (!media) return true;
    while (isspace((unsigned char)*media)) media++;
    if (!*media) return true;
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", media);
    int depth = 0;
    char *start = buf;
    for (char *p = buf;; p++) {
        if (*p == '(') depth++;
        else if (*p == ')') depth--;
        else if ((*p == ',' && depth == 0) || !*p) {
            char save = *p;
            *p = 0;
            if (one_query(start, vw, vh)) return true;
            if (!save) break;
            start = p + 1;
        }
    }
    return false;
}

/* ------------------------------------------------------------ selector parsing */

static const char *skip_ws(const char *s, const char *e) { while (s < e && isspace((unsigned char)*s)) s++; return s; }

static bool ident_char(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || (unsigned char)c >= 0x80 || c == '\\'; }

static const char *read_ident(const char *s, const char *e, char *out, size_t n)
{
    size_t k = 0;
    while (s < e && ident_char(*s)) {
        if (*s == '\\' && s + 1 < e) {
            s++;
            if (isxdigit((unsigned char)*s)) {     /* \31 -> '1' */
                unsigned v = 0;
                int i = 0;
                while (s < e && isxdigit((unsigned char)*s) && i < 6) { v = v * 16 + (unsigned)(isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10)); s++; i++; }
                if (s < e && *s == ' ') s++;
                char tmp[4];
                int w = u8_put(tmp, v);
                for (int j = 0; j < w && k + 1 < n; j++) out[k++] = tmp[j];
                continue;
            }
        }
        if (k + 1 < n) out[k++] = *s;
        s++;
    }
    out[k] = 0;
    return s;
}

/* "2n+1", "odd", "even", "3", "-n+3" */
static void parse_nth(const char *s, int *a, int *b)
{
    while (isspace((unsigned char)*s)) s++;
    if (!strncasecmp(s, "odd", 3)) { *a = 2; *b = 1; return; }
    if (!strncasecmp(s, "even", 4)) { *a = 2; *b = 0; return; }
    const char *n = strpbrk(s, "nN");
    if (!n) { *a = 0; *b = atoi(s); return; }
    if (n == s || (n == s + 1 && (*s == '+'))) *a = 1;
    else if (n == s + 1 && *s == '-') *a = -1;
    else *a = atoi(s);
    const char *r = n + 1;
    while (isspace((unsigned char)*r)) r++;
    if (*r == '+' || *r == '-') {
        int sign = *r == '-' ? -1 : 1;
        r++;
        while (isspace((unsigned char)*r)) r++;
        *b = sign * atoi(r);
    } else *b = 0;
}

static bool parse_compound_list(struct ctx *c, const char *s, const char *e, struct compound **out, int *nout, uint32_t *spec_max);

/* parse one compound selector at s; returns end or NULL if unsupported */
static const char *parse_compound(struct ctx *c, const char *s, const char *e, struct compound *cp, uint32_t *spec)
{
    struct dom *d = c->d;
    char id[256];
    const char *cls[16];
    struct attrsel at[8];
    struct pseudo ps[8];
    int ncls = 0, nat = 0, nps = 0;
    memset(cp, 0, sizeof(*cp));
    const char *start = s;
    if (s < e && *s == '*') { s++; }
    else if (s < e && ident_char(*s)) {
        s = read_ident(s, e, id, sizeof(id));
        cp->tag = atom_lower(&d->atoms, id, strlen(id));
        *spec += 1;
    }
    while (s < e) {
        if (*s == '#') {
            s = read_ident(s + 1, e, id, sizeof(id));
            cp->id = atom(&d->atoms, id, strlen(id));
            *spec += 0x10000;
        } else if (*s == '.') {
            s = read_ident(s + 1, e, id, sizeof(id));
            if (ncls < 16) cls[ncls++] = atom(&d->atoms, id, strlen(id));
            *spec += 0x100;
        } else if (*s == '[') {
            const char *close = memchr(s, ']', (size_t)(e - s));
            if (!close) return NULL;
            const char *p = skip_ws(s + 1, close);
            char nm[64];
            p = read_ident(p, close, nm, sizeof(nm));
            if (strchr(nm, '|')) return NULL;
            p = skip_ws(p, close);
            struct attrsel a = { atom_lower(&d->atoms, nm, strlen(nm)), NULL, AT_EXISTS, 0 };
            if (p < close && *p != ']') {
                char op = *p;
                if (op == '=') { a.op = AT_EQ; p++; }
                else if (p + 1 < close && p[1] == '=') {
                    a.op = op == '~' ? AT_WORD : op == '|' ? AT_DASH : op == '^' ? AT_PREFIX : op == '$' ? AT_SUFFIX
                           : op == '*' ? AT_SUB : 255;
                    if (a.op == 255) return NULL;
                    p += 2;
                } else return NULL;
                p = skip_ws(p, close);
                char val[256];
                if (p < close && (*p == '"' || *p == '\'')) {
                    char q = *p++;
                    const char *ve = p;
                    while (ve < close && *ve != q) ve++;
                    snprintf(val, sizeof(val), "%.*s", (int)(ve - p), p);
                    p = ve + 1;
                } else p = read_ident(p, close, val, sizeof(val));
                a.val = ar_strdup(&d->ar, val);
                p = skip_ws(p, close);
                if (p < close && (*p == 'i' || *p == 'I')) a.ci = 1;
            }
            if (nat < 8) at[nat++] = a;
            *spec += 0x100;
            s = close + 1;
        } else if (*s == ':') {
            bool element = s + 1 < e && s[1] == ':';
            s += element ? 2 : 1;
            char nm[64];
            s = read_ident(s, e, nm, sizeof(nm));
            for (char *q = nm; *q; q++) *q = (char)tolower((unsigned char)*q);
            const char *arg = NULL, *arge = NULL;
            if (s < e && *s == '(') {
                int depth = 1;
                arg = s + 1;
                const char *q = arg;
                while (q < e && depth) { if (*q == '(') depth++; else if (*q == ')') depth--; if (depth) q++; }
                arge = q;
                s = q < e ? q + 1 : e;
            }
            if (!strcmp(nm, "before")) { cp->pe = 1; *spec += 1; continue; }
            if (!strcmp(nm, "after")) { cp->pe = 2; *spec += 1; continue; }
            if (element || !strcmp(nm, "first-line") || !strcmp(nm, "first-letter") || !strcmp(nm, "selection") ||
                !strcmp(nm, "placeholder") || !strcmp(nm, "marker") || !strncmp(nm, "-webkit-", 8) ||
                !strncmp(nm, "-moz-", 5)) { cp->pe = 3; continue; }
            struct pseudo p = { 0 };
            uint32_t sp = 0x100;
            if (!strcmp(nm, "first-child")) p.kind = PS_FIRST_CHILD;
            else if (!strcmp(nm, "last-child")) p.kind = PS_LAST_CHILD;
            else if (!strcmp(nm, "only-child")) p.kind = PS_ONLY_CHILD;
            else if (!strcmp(nm, "first-of-type")) p.kind = PS_FIRST_OF_TYPE;
            else if (!strcmp(nm, "last-of-type")) p.kind = PS_LAST_OF_TYPE;
            else if (!strcmp(nm, "only-of-type")) p.kind = PS_ONLY_OF_TYPE;
            else if (!strcmp(nm, "root")) p.kind = PS_ROOT;
            else if (!strcmp(nm, "empty")) p.kind = PS_EMPTY;
            else if (!strcmp(nm, "link") || !strcmp(nm, "any-link")) p.kind = PS_LINK;
            else if (!strcmp(nm, "checked")) p.kind = PS_CHECKED;
            else if (!strcmp(nm, "disabled")) p.kind = PS_DISABLED;
            else if (!strcmp(nm, "enabled")) p.kind = PS_ENABLED;
            else if (!strcmp(nm, "placeholder-shown")) p.kind = PS_PLACEHOLDER_SHOWN;
            else if (!strncmp(nm, "nth-", 4) && arg) {
                char a[64];
                snprintf(a, sizeof(a), "%.*s", (int)(arge - arg), arg);
                if (strstr(a, " of ")) return NULL;
                parse_nth(a, &p.a, &p.b);
                p.kind = !strcmp(nm, "nth-child") ? PS_NTH_CHILD : !strcmp(nm, "nth-last-child") ? PS_NTH_LAST_CHILD
                         : !strcmp(nm, "nth-of-type") ? PS_NTH_OF_TYPE : !strcmp(nm, "nth-last-of-type")
                         ? PS_NTH_LAST_OF_TYPE : PS_NEVER;
            } else if ((!strcmp(nm, "not") || !strcmp(nm, "is") || !strcmp(nm, "where") || !strcmp(nm, "matches") ||
                        !strcmp(nm, "any")) && arg) {
                uint32_t sm = 0;
                if (!parse_compound_list(c, arg, arge, &p.args, &p.nargs, &sm)) {
                    if (!strcmp(nm, "not")) return NULL;   /* unknown inside :not: be safe */
                    p.kind = PS_NEVER;
                } else p.kind = !strcmp(nm, "not") ? PS_NOT : PS_IS;
                sp = !strcmp(nm, "where") ? 0 : sm;
            } else if (!strcmp(nm, "lang") || !strcmp(nm, "dir") || !strcmp(nm, "defined") || !strcmp(nm, "read-write") ||
                       !strcmp(nm, "optional") || !strcmp(nm, "scope")) p.kind = PS_ALWAYS;
            else p.kind = PS_NEVER;          /* :hover, :focus, :visited, :target, :has(), ... */
            *spec += sp;
            if (nps < 8) ps[nps++] = p;
        } else break;
    }
    if (s == start) return NULL;
    if (ncls) { cp->cls = ar_alloc(&d->ar, sizeof(*cp->cls) * (size_t)ncls); memcpy(cp->cls, cls, sizeof(*cls) * (size_t)ncls); }
    if (nat) { cp->attrs = ar_alloc(&d->ar, sizeof(*at) * (size_t)nat); memcpy(cp->attrs, at, sizeof(*at) * (size_t)nat); }
    if (nps) { cp->ps = ar_alloc(&d->ar, sizeof(*ps) * (size_t)nps); memcpy(cp->ps, ps, sizeof(*ps) * (size_t)nps); }
    cp->ncls = (uint8_t)ncls; cp->nattrs = (uint8_t)nat; cp->nps = (uint8_t)nps;
    return s;
}

/* comma-separated compound selectors (arguments of :not / :is) */
static bool parse_compound_list(struct ctx *c, const char *s, const char *e, struct compound **out, int *nout, uint32_t *spec_max)
{
    struct compound tmp[16];
    int n = 0;
    while (s < e && n < 16) {
        s = skip_ws(s, e);
        uint32_t sp = 0;
        const char *r = parse_compound(c, s, e, &tmp[n], &sp);
        if (!r) return false;
        r = skip_ws(r, e);
        if (r < e && *r != ',') return false;      /* complex selectors inside: unsupported */
        if (sp > *spec_max) *spec_max = sp;
        n++;
        s = r < e ? r + 1 : e;
    }
    *out = ar_alloc(&c->d->ar, sizeof(**out) * (size_t)n);
    memcpy(*out, tmp, sizeof(tmp[0]) * (size_t)n);
    *nout = n;
    return true;
}

static void add_selector(struct ctx *c, const char *s, const char *e, struct rule *r)
{
    struct compound cps[24];
    int n = 0;
    uint32_t spec = 0;
    char comb = 0;
    s = skip_ws(s, e);
    while (s < e && n < 24) {
        const char *q = parse_compound(c, s, e, &cps[n], &spec);
        if (!q) return;
        cps[n].comb = comb;
        n++;
        bool ws = q < e && isspace((unsigned char)*q);
        q = skip_ws(q, e);
        if (q >= e) break;
        if (*q == '>' || *q == '+' || *q == '~') { comb = *q; q = skip_ws(q + 1, e); }
        else if (ws) comb = ' ';
        else return;                                  /* junk */
        s = q;
    }
    if (!n) return;
    for (int i = 0; i < n - 1; i++) if (cps[i].pe) return;     /* pseudo-element not last */
    if (cps[n - 1].pe == 3) return;
    struct sheet *sh = c->sh;
    if (sh->nsel == sh->cap) {
        int nc = sh->cap ? sh->cap * 2 : 128;
        struct selector *ns = realloc(sh->sel, sizeof(*ns) * (size_t)nc);
        if (!ns) return;
        sh->sel = ns;
        sh->cap = nc;
    }
    struct selector *sel = &sh->sel[sh->nsel++];
    sel->c = ar_alloc(&c->d->ar, sizeof(*sel->c) * (size_t)n);
    memcpy(sel->c, cps, sizeof(cps[0]) * (size_t)n);
    sel->n = n;
    sel->spec = spec;
    sel->rule = r;
    sel->order = g_order++;
    sel->origin = (uint8_t)sh->origin;
}

/* ------------------------------------------------------------ declarations */

static int parse_decls(struct ctx *c, const char *s, const char *e, struct decl *out, int max)
{
    int n = 0;
    while (s < e && n < max) {
        s = skip_ws(s, e);
        const char *ne = s;
        while (ne < e && *ne != ':' && *ne != ';') ne++;
        if (ne >= e || *ne == ';') { s = ne + 1; continue; }
        const char *nend = ne;
        while (nend > s && isspace((unsigned char)nend[-1])) nend--;
        const char *v = skip_ws(ne + 1, e);
        const char *ve = v;
        int depth = 0;
        char q = 0;
        while (ve < e) {
            if (q) { if (*ve == q) q = 0; else if (*ve == '\\') ve++; }
            else if (*ve == '"' || *ve == '\'') q = *ve;
            else if (*ve == '(' || *ve == '[' || *ve == '{') depth++;
            else if (*ve == ')' || *ve == ']' || *ve == '}') depth--;
            else if (*ve == ';' && depth <= 0) break;
            ve++;
        }
        const char *vend = ve;
        while (vend > v && isspace((unsigned char)vend[-1])) vend--;
        bool imp = false;
        const char *bang = vend;
        while (bang > v && bang[-1] != '!') bang--;
        if (bang > v && ci_eqn(bang, "important", 9)) {
            imp = true;
            vend = bang - 1;
            while (vend > v && isspace((unsigned char)vend[-1])) vend--;
        }
        size_t nl = (size_t)(nend - s);
        if (nl >= 2 && s[0] == '-' && s[1] == '-') {
            out[n].prop = PR_NONE;
            out[n].name = atom(&c->d->atoms, s, nl);
            out[n].value = ar_strndup(&c->d->ar, v, (size_t)(vend - v));
            out[n].important = imp;
            n++;
        } else {
            char lower[48];
            if (nl < sizeof(lower)) {
                for (size_t i = 0; i < nl; i++) lower[i] = (char)tolower((unsigned char)s[i]);
                const char *pn = lower;
                size_t pl = nl;
                if (!strncmp(lower, "-webkit-", 8)) { pn += 8; pl -= 8; }
                uint8_t id = prop_id(pn, pl);
                if (id) {
                    out[n].prop = id;
                    out[n].name = NULL;
                    out[n].value = ar_strndup(&c->d->ar, v, (size_t)(vend - v));
                    out[n].important = imp;
                    n++;
                }
            }
        }
        s = ve + 1;
    }
    return n;
}

static struct rule *make_rule(struct ctx *c, const char *s, const char *e)
{
    struct decl tmp[128];
    int n = parse_decls(c, s, e, tmp, 128);
    if (!n) return NULL;
    struct rule *r = ar_alloc(&c->d->ar, sizeof(*r));
    r->d = ar_alloc(&c->d->ar, sizeof(*r->d) * (size_t)n);
    memcpy(r->d, tmp, sizeof(tmp[0]) * (size_t)n);
    r->nd = n;
    return r;
}

/* ------------------------------------------------------------ sheet parsing */

static const char *block_end(const char *s, const char *e)   /* s just after '{': returns the matching '}' */
{
    int depth = 1;
    char q = 0;
    for (; s < e; s++) {
        if (q) { if (*s == '\\') s++; else if (*s == q) q = 0; continue; }
        if (*s == '"' || *s == '\'') q = *s;
        else if (*s == '{') depth++;
        else if (*s == '}' && --depth == 0) return s;
    }
    return e;
}

static void parse_rules(struct ctx *c, const char *s, const char *e)
{
    while (s < e) {
        s = skip_ws(s, e);
        if (s >= e) break;
        if (*s == '}' || *s == ';') { s++; continue; }
        if (*s == '<' && e - s >= 4 && !strncmp(s, "<!--", 4)) { s += 4; continue; }
        if (*s == '-' && e - s >= 3 && !strncmp(s, "-->", 3)) { s += 3; continue; }
        if (*s == '@') {
            const char *ke = s + 1;
            while (ke < e && ident_char(*ke)) ke++;
            char kw[32];
            snprintf(kw, sizeof(kw), "%.*s", (int)(ke - s - 1), s + 1);
            for (char *p = kw; *p; p++) *p = (char)tolower((unsigned char)*p);
            const char *brace = ke, *semi = NULL;
            while (brace < e && *brace != '{' && *brace != ';') brace++;
            if (brace < e && *brace == ';') semi = brace;
            if (semi) {
                if (!strcmp(kw, "import") && c->import_cb && c->depth < 3) {
                    char prelude[512];
                    snprintf(prelude, sizeof(prelude), "%.*s", (int)(semi - ke), ke);
                    char *p = trim_inplace(prelude), *u = NULL;
                    if (!strncasecmp(p, "url(", 4)) { u = p + 4; while (*u == ' ' || *u == '"' || *u == '\'') u++; u[strcspn(u, "\"') ")] = 0; }
                    else if (*p == '"' || *p == '\'') { u = p + 1; u[strcspn(u, "\"'")] = 0; }
                    if (u && *u) {
                        char full[2048];
                        url_resolve(c->base, u, full, sizeof(full));
                        c->import_cb(c->cbctx, full);
                    }
                }
                s = semi + 1;
                continue;
            }
            if (brace >= e) break;
            const char *be = block_end(brace + 1, e);
            if (!strcmp(kw, "media")) {
                char q[1024];
                snprintf(q, sizeof(q), "%.*s", (int)(brace - ke), ke);
                if (css_media_matches(q, c->vw, c->vh)) parse_rules(c, brace + 1, be);
            } else if (!strcmp(kw, "supports")) {
                char q[512];
                snprintf(q, sizeof(q), "%.*s", (int)(brace - ke), ke);
                /* we "support" anything plain; skip blocks asking for what we lack */
                bool ok = !ci_str(q, "not (") && !ci_str(q, "selector(:has") && !ci_str(q, "grid-template-areas");
                if (ok) parse_rules(c, brace + 1, be);
            } else if (!strcmp(kw, "layer") || !strcmp(kw, "document") || !strcmp(kw, "-moz-document") ||
                       !strcmp(kw, "container") || !strcmp(kw, "scope") || !strcmp(kw, "starting-style")) {
                if (strcmp(kw, "starting-style")) parse_rules(c, brace + 1, be);
            }
            s = be + 1;
            continue;
        }
        const char *brace = s;
        while (brace < e && *brace != '{') brace++;
        if (brace >= e) break;
        const char *be = block_end(brace + 1, e);
        struct rule *r = make_rule(c, brace + 1, be);
        if (r) {
            /* split the selector list at top-level commas */
            const char *a = s;
            int depth = 0;
            for (const char *p = s; p <= brace; p++) {
                if (p < brace && (*p == '(' || *p == '[')) depth++;
                else if (p < brace && (*p == ')' || *p == ']')) depth--;
                else if (p == brace || (*p == ',' && depth == 0)) {
                    const char *end = p;
                    while (end > a && isspace((unsigned char)end[-1])) end--;
                    if (end > a) add_selector(c, a, end, r);
                    a = p + 1;
                }
            }
        }
        s = be + 1;
    }
}

static char *strip_comments(const char *s, size_t n, size_t *out)
{
    char *o = malloc(n + 1);
    if (!o) return NULL;
    size_t k = 0;
    char q = 0;
    for (size_t i = 0; i < n; i++) {
        if (q) { o[k++] = s[i]; if (s[i] == '\\' && i + 1 < n) o[k++] = s[++i]; else if (s[i] == q) q = 0; continue; }
        if (s[i] == '"' || s[i] == '\'') { q = s[i]; o[k++] = s[i]; continue; }
        if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i++;
            o[k++] = ' ';
            continue;
        }
        o[k++] = s[i];
    }
    o[k] = 0;
    *out = k;
    return o;
}

struct sheet *css_parse(struct dom *d, const char *text, size_t n, const char *base_url, int origin, float vw, float vh,
                        void (*import_cb)(void *ctx, const char *url), void *cbctx)
{
    struct sheet *sh = ar_alloc(&d->ar, sizeof(*sh));
    sh->origin = origin;
    size_t len;
    char *clean = strip_comments(text, n, &len);
    if (!clean) return sh;
    struct ctx c = { .d = d, .sh = sh, .base = base_url, .vw = vw, .vh = vh, .import_cb = import_cb, .cbctx = cbctx };
    parse_rules(&c, clean, clean + len);
    free(clean);
    return sh;
}

void css_sheet_free(struct sheet *s) { if (s) { free(s->sel); s->sel = NULL; s->nsel = s->cap = 0; } }

/* ------------------------------------------------------------ matching */

static bool attr_ok(const struct node *n, const struct attrsel *a)
{
    const char *v = node_attr(n, a->name);
    if (!v) return false;
    if (a->op == AT_EXISTS) return true;
    size_t vl = strlen(v), al = strlen(a->val);
    int (*cmp)(const char *, const char *, size_t) = a->ci ? strncasecmp : strncmp;
    switch (a->op) {
    case AT_EQ: return vl == al && !cmp(v, a->val, al);
    case AT_PREFIX: return al && vl >= al && !cmp(v, a->val, al);
    case AT_SUFFIX: return al && vl >= al && !cmp(v + vl - al, a->val, al);
    case AT_SUB: for (size_t i = 0; al && i + al <= vl; i++) if (!cmp(v + i, a->val, al)) return true; return false;
    case AT_DASH: return (vl == al || (vl > al && v[al] == '-')) && !cmp(v, a->val, al);
    case AT_WORD:
        for (const char *p = v; *p;) {
            while (isspace((unsigned char)*p)) p++;
            const char *q = p;
            while (*q && !isspace((unsigned char)*q)) q++;
            if ((size_t)(q - p) == al && al && !cmp(p, a->val, al)) return true;
            p = q;
        }
        return false;
    }
    return false;
}

static bool nth(int a, int b, int idx)
{
    if (a == 0) return idx == b;
    int k = idx - b;
    return k / a >= 0 && k % a == 0;
}

static bool match_compound(const struct node *n, const struct compound *c);

static bool pseudo_ok(const struct node *n, const struct pseudo *p)
{
    switch (p->kind) {
    case PS_FIRST_CHILD: return n->child_index == 1;
    case PS_LAST_CHILD: return n->child_index == n->sib_count;
    case PS_ONLY_CHILD: return n->sib_count == 1;
    case PS_NTH_CHILD: return nth(p->a, p->b, n->child_index);
    case PS_NTH_LAST_CHILD: return nth(p->a, p->b, n->sib_count - n->child_index + 1);
    case PS_FIRST_OF_TYPE: return n->type_index == 1;
    case PS_LAST_OF_TYPE: return n->type_index == n->type_count;
    case PS_ONLY_OF_TYPE: return n->type_count == 1;
    case PS_NTH_OF_TYPE: return nth(p->a, p->b, n->type_index);
    case PS_NTH_LAST_OF_TYPE: return nth(p->a, p->b, n->type_count - n->type_index + 1);
    case PS_ROOT: return n->parent && n->parent->type == N_DOC;
    case PS_EMPTY:
        for (struct node *c = n->first; c; c = c->next) if (c->type == N_ELEM || c->tlen) return false;
        return true;
    case PS_LINK: return !strcmp(n->tag, "a") && node_attr(n, "href");
    case PS_CHECKED: return (n->flags & NF_CHECKED) || node_attr(n, "checked") || node_attr(n, "selected");
    case PS_DISABLED: return node_attr(n, "disabled") != NULL;
    case PS_ENABLED: return node_attr(n, "disabled") == NULL;
    case PS_PLACEHOLDER_SHOWN: { const char *v = node_attr(n, "value"); return node_attr(n, "placeholder") && (!v || !*v); }
    case PS_ALWAYS: return true;
    case PS_NOT: for (int i = 0; i < p->nargs; i++) if (match_compound(n, &p->args[i])) return false; return true;
    case PS_IS: for (int i = 0; i < p->nargs; i++) if (match_compound(n, &p->args[i])) return true; return false;
    default: return false;
    }
}

static bool match_compound(const struct node *n, const struct compound *c)
{
    if (n->type != N_ELEM) return false;
    if (c->tag && c->tag != n->tag) return false;
    if (c->id && c->id != n->id) return false;
    for (int i = 0; i < c->ncls; i++) {
        bool f = false;
        for (int k = 0; k < n->ncls; k++) if (n->cls[k] == c->cls[i]) { f = true; break; }
        if (!f) return false;
    }
    for (int i = 0; i < c->nattrs; i++) if (!attr_ok(n, &c->attrs[i])) return false;
    for (int i = 0; i < c->nps; i++) if (!pseudo_ok(n, &c->ps[i])) return false;
    return true;
}

static const struct node *prev_elem(const struct node *n)
{
    for (n = n->prev; n; n = n->prev) if (n->type == N_ELEM) return n;
    return NULL;
}

/* match compounds [0..i] ending at node n (compound i matches n already checked by caller) */
static bool match_from(const struct selector *s, int i, const struct node *n)
{
    if (!match_compound(n, &s->c[i])) return false;
    if (i == 0) return true;
    char comb = s->c[i].comb;
    if (comb == '>') return n->parent && n->parent->type == N_ELEM && match_from(s, i - 1, n->parent);
    if (comb == ' ') {
        for (const struct node *a = n->parent; a && a->type == N_ELEM; a = a->parent)
            if (match_from(s, i - 1, a)) return true;
        return false;
    }
    if (comb == '+') { const struct node *p = prev_elem(n); return p && match_from(s, i - 1, p); }
    if (comb == '~') {
        for (const struct node *p = prev_elem(n); p; p = prev_elem(p)) if (match_from(s, i - 1, p)) return true;
        return false;
    }
    return false;
}

/* ------------------------------------------------------------ selectors for scripts (querySelector) */

struct css_selector_list { struct sheet sh; };

struct css_selector_list *css_selector_parse(struct dom *d, const char *text)
{
    struct css_selector_list *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    struct ctx c = { .d = d, .sh = &l->sh };
    const char *s = text, *e = text + strlen(text);
    int parts = 0;
    while (s < e) {
        /* split at top-level commas */
        const char *q = s;
        int depth = 0;
        char quote = 0;
        for (; q < e; q++) {
            if (quote) { if (*q == quote) quote = 0; continue; }
            if (*q == '"' || *q == '\'') quote = *q;
            else if (*q == '(' || *q == '[') depth++;
            else if (*q == ')' || *q == ']') depth--;
            else if (*q == ',' && depth == 0) break;
        }
        int before = l->sh.nsel;
        const char *a = skip_ws(s, q), *b = q;
        while (b > a && isspace((unsigned char)b[-1])) b--;
        if (b > a) add_selector(&c, a, b, NULL);
        if (l->sh.nsel == before) { css_selector_free(l); return NULL; }   /* invalid (SyntaxError) */
        parts++;
        s = q < e ? q + 1 : e;
    }
    if (!parts) { css_selector_free(l); return NULL; }
    return l;
}

bool css_selector_match(const struct css_selector_list *l, const struct node *n)
{
    if (!l || !n || n->type != N_ELEM) return false;
    for (int i = 0; i < l->sh.nsel; i++)
        if (match_from(&l->sh.sel[i], l->sh.sel[i].n - 1, n)) return true;
    return false;
}

void css_selector_free(struct css_selector_list *l)
{
    if (!l) return;
    free(l->sh.sel);
    free(l);
}

/* ------------------------------------------------------------ values */

static const struct { const char *n; uint32_t rgb; } named[] = {
    { "aqua", 0x00FFFF }, { "black", 0 }, { "blue", 0x0000FF }, { "brown", 0xA52A2A }, { "crimson", 0xDC143C },
    { "cyan", 0x00FFFF }, { "darkblue", 0x00008B }, { "darkgray", 0xA9A9A9 }, { "darkgreen", 0x006400 },
    { "darkgrey", 0xA9A9A9 }, { "darkred", 0x8B0000 }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 },
    { "fuchsia", 0xFF00FF }, { "gainsboro", 0xDCDCDC }, { "gold", 0xFFD700 }, { "gray", 0x808080 },
    { "green", 0x008000 }, { "grey", 0x808080 }, { "indigo", 0x4B0082 }, { "lightblue", 0xADD8E6 },
    { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "lightyellow", 0xFFFFE0 }, { "lime", 0x00FF00 },
    { "magenta", 0xFF00FF }, { "maroon", 0x800000 }, { "navy", 0x000080 }, { "olive", 0x808000 },
    { "orange", 0xFFA500 }, { "pink", 0xFFC0CB }, { "purple", 0x800080 }, { "red", 0xFF0000 },
    { "silver", 0xC0C0C0 }, { "steelblue", 0x4682B4 }, { "teal", 0x008080 }, { "tomato", 0xFF6347 },
    { "whitesmoke", 0xF5F5F5 }, { "white", 0xFFFFFF }, { "yellow", 0xFFFF00 }, { "aliceblue", 0xF0F8FF },
    { "ghostwhite", 0xF8F8FF }, { "ivory", 0xFFFFF0 }, { "linen", 0xFAF0E6 }, { "snow", 0xFFFAFA },
    { "beige", 0xF5F5DC }, { "lavender", 0xE6E6FA }, { "slategray", 0x708090 }, { "darkslategray", 0x2F4F4F },
    { "lightslategray", 0x778899 }, { "midnightblue", 0x191970 }, { "royalblue", 0x4169E1 }, { "dodgerblue", 0x1E90FF },
    { "seagreen", 0x2E8B57 }, { "forestgreen", 0x228B22 }, { "firebrick", 0xB22222 }, { "orangered", 0xFF4500 },
};

static uint8_t lum(float r, float g, float b)
{
    float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    return (uint8_t)(l < 0 ? 0 : l > 255 ? 255 : l + 0.5f);
}

static float hue2rgb(float p, float q, float t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

/* returns 1 if parsed; gray in *g, alpha 0..255 in *a */
static int parse_color(const char *s, uint8_t *g, uint8_t *a)
{
    while (isspace((unsigned char)*s)) s++;
    *a = 255;
    if (*s == '#') {
        const char *h = s + 1;
        size_t n = 0;
        while (isxdigit((unsigned char)h[n])) n++;
        unsigned v[8];
        for (size_t i = 0; i < n && i < 8; i++) v[i] = (unsigned)(isdigit((unsigned char)h[i]) ? h[i] - '0' : tolower((unsigned char)h[i]) - 'a' + 10);
        if (n == 3 || n == 4) { *g = lum(v[0] * 17.f, v[1] * 17.f, v[2] * 17.f); if (n == 4) *a = (uint8_t)(v[3] * 17); return 1; }
        if (n == 6 || n == 8) {
            *g = lum(v[0] * 16.f + v[1], v[2] * 16.f + v[3], v[4] * 16.f + v[5]);
            if (n == 8) *a = (uint8_t)(v[6] * 16 + v[7]);
            return 1;
        }
        return 0;
    }
    if (!strncasecmp(s, "rgb", 3) || !strncasecmp(s, "hsl", 3)) {
        bool hsl = tolower((unsigned char)s[0]) == 'h';
        const char *p = strchr(s, '(');
        if (!p) return 0;
        float v[4] = { 0, 0, 0, 1 };
        int k = 0;
        p++;
        while (*p && *p != ')' && k < 4) {
            while (*p == ' ' || *p == ',' || *p == '/') p++;
            if (!strncasecmp(p, "var(", 4)) return 0;
            char *end;
            float x = strtof(p, &end);
            if (end == p) { if (!strncasecmp(p, "none", 4)) { end = (char *)p + 4; x = 0; } else return 0; }
            if (*end == '%') { x = hsl && k > 0 && k < 3 ? x / 100 : k == 3 ? x / 100 : x * 2.55f; end++; }
            else if (hsl && k == 0 && !strncasecmp(end, "deg", 3)) end += 3;
            v[k++] = x;
            p = end;
        }
        if (k < 3) return 0;
        float r = v[0], gg = v[1], b = v[2];
        if (hsl) {
            float h = fmodf(v[0], 360) / 360, sat = v[1], l = v[2];
            if (sat > 1) sat /= 100;
            if (l > 1) l /= 100;
            float q = l < 0.5f ? l * (1 + sat) : l + sat - l * sat, pp = 2 * l - q;
            r = hue2rgb(pp, q, h + 1.0f / 3) * 255; gg = hue2rgb(pp, q, h) * 255; b = hue2rgb(pp, q, h - 1.0f / 3) * 255;
        }
        *g = lum(r, gg, b);
        float al = v[3] > 1 ? v[3] / 255 : v[3];
        *a = (uint8_t)(al < 0 ? 0 : al > 1 ? 255 : al * 255);
        return 1;
    }
    char nm[32];
    size_t i = 0;
    while (isalpha((unsigned char)s[i]) && i < 31) { nm[i] = (char)tolower((unsigned char)s[i]); i++; }
    nm[i] = 0;
    if (!strcmp(nm, "transparent")) { *g = 255; *a = 0; return 1; }
    for (unsigned k = 0; k < sizeof(named) / sizeof(named[0]); k++)
        if (!strcmp(named[k].n, nm)) {
            uint32_t c = named[k].rgb;
            *g = lum((float)(c >> 16), (float)((c >> 8) & 255), (float)(c & 255));
            return 1;
        }
    return 0;
}

uint8_t css_color_gray(const char *s, uint8_t *alpha)
{
    uint8_t g = 0, a = 255;
    parse_color(s, &g, &a);
    if (alpha) *alpha = a;
    return g;
}

struct vctx { float em, rem, vw, vh; };

/* one length token at *ps; percentages are kept as pct */
static bool parse_len_tok(const char **ps, const struct vctx *v, struct len *out);

static bool calc_expr(const char **ps, const struct vctx *v, struct len *out);

static bool parse_len_tok(const char **ps, const struct vctx *v, struct len *out)
{
    const char *s = *ps;
    while (isspace((unsigned char)*s)) s++;
    memset(out, 0, sizeof(*out));
    out->u = U_LEN;
    if (!strncasecmp(s, "calc(", 5) || !strncasecmp(s, "-webkit-calc(", 13)) {
        s = strchr(s, '(') + 1;
        if (!calc_expr(&s, v, out)) return false;
        while (*s && *s != ')') s++;
        if (*s == ')') s++;
        *ps = s;
        return true;
    }
    if (!strncasecmp(s, "min(", 4) || !strncasecmp(s, "max(", 4) || !strncasecmp(s, "clamp(", 6)) {
        int kind = tolower((unsigned char)s[1]) == 'i' ? 0 : tolower((unsigned char)s[1]) == 'a' ? 1 : 2;
        s = strchr(s, '(') + 1;
        struct len vals[3];
        int n = 0;
        while (*s && *s != ')' && n < 3) {
            if (!calc_expr(&s, v, &vals[n])) return false;
            n++;
            while (isspace((unsigned char)*s)) s++;
            if (*s == ',') s++;
        }
        if (*s == ')') s++;
        if (!n) return false;
        /* compare with percentages taken against the viewport width */
        float best = len_of(vals[0], v->vw);
        int bi = 0;
        if (kind == 2 && n == 3) {
            float lo = len_of(vals[0], v->vw), mid = len_of(vals[1], v->vw), hi = len_of(vals[2], v->vw);
            bi = mid < lo ? 0 : mid > hi ? 2 : 1;
        } else for (int i = 1; i < n; i++) {
            float x = len_of(vals[i], v->vw);
            if (kind == 0 ? x < best : x > best) { best = x; bi = i; }
        }
        *out = vals[bi];
        *ps = s;
        return true;
    }
    char *end;
    float x = strtof(s, &end);
    if (end == s) return false;
    s = end;
    if (*s == '%') { out->pct = x; s++; }
    else {
        char u[8];
        int i = 0;
        while (isalpha((unsigned char)*s) && i < 7) u[i++] = (char)tolower((unsigned char)*s++);
        u[i] = 0;
        float px = x;
        if (!u[0] || !strcmp(u, "px")) px = x;
        else if (!strcmp(u, "em")) px = x * v->em;
        else if (!strcmp(u, "rem")) px = x * v->rem;
        else if (!strcmp(u, "ex")) px = x * v->em * 0.5f;
        else if (!strcmp(u, "ch")) px = x * v->em * 0.55f;
        else if (!strcmp(u, "vw")) px = x * v->vw / 100;
        else if (!strcmp(u, "vh") || !strcmp(u, "svh") || !strcmp(u, "dvh") || !strcmp(u, "lvh")) px = x * v->vh / 100;
        else if (!strcmp(u, "vmin")) px = x * (v->vw < v->vh ? v->vw : v->vh) / 100;
        else if (!strcmp(u, "vmax")) px = x * (v->vw > v->vh ? v->vw : v->vh) / 100;
        else if (!strcmp(u, "pt")) px = x * 96 / 72;
        else if (!strcmp(u, "pc")) px = x * 16;
        else if (!strcmp(u, "in")) px = x * 96;
        else if (!strcmp(u, "cm")) px = x * 96 / 2.54f;
        else if (!strcmp(u, "mm")) px = x * 96 / 25.4f;
        else if (!strcmp(u, "q")) px = x * 96 / 101.6f;
        else if (!strcmp(u, "fr")) px = x;          /* grid fractions (only counted) */
        else return false;
        out->px = px;
    }
    *ps = s;
    return true;
}

/* sum / difference of products: "100% - 2 * 1rem" */
static bool calc_term(const char **ps, const struct vctx *v, struct len *out)
{
    const char *s = *ps;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '(') {
        s++;
        if (!calc_expr(&s, v, out)) return false;
        while (*s && *s != ')') s++;
        if (*s) s++;
    } else if (!parse_len_tok(&s, v, out)) return false;
    for (;;) {
        const char *t = s;
        while (isspace((unsigned char)*t)) t++;
        if (*t != '*' && *t != '/') break;
        char op = *t++;
        struct len r;
        if (!calc_term(&t, v, &r)) return false;
        float k = r.px;                            /* unitless factor */
        if (op == '*') { out->px *= k; out->pct *= k; }
        else if (k != 0) { out->px /= k; out->pct /= k; }
        s = t;
    }
    *ps = s;
    return true;
}

static bool calc_expr(const char **ps, const struct vctx *v, struct len *out)
{
    const char *s = *ps;
    if (!calc_term(&s, v, out)) return false;
    for (;;) {
        const char *t = s;
        while (isspace((unsigned char)*t)) t++;
        if ((*t != '+' && *t != '-') || !isspace((unsigned char)t[1])) break;
        char op = *t++;
        struct len r;
        if (!calc_term(&t, v, &r)) return false;
        if (op == '+') { out->px += r.px; out->pct += r.pct; } else { out->px -= r.px; out->pct -= r.pct; }
        s = t;
    }
    *ps = s;
    return true;
}

static bool kw(const char *v, const char *k) { size_t l = strlen(k); return !strncasecmp(v, k, l) && !isalnum((unsigned char)v[l]) && v[l] != '-'; }

static struct len parse_len(const char *v, const struct vctx *vc, bool *ok)
{
    struct len l = { 0, 0, U_LEN };
    while (isspace((unsigned char)*v)) v++;
    *ok = true;
    if (kw(v, "auto") || kw(v, "fit-content") || kw(v, "max-content") || kw(v, "min-content") || kw(v, "stretch") ||
        kw(v, "-webkit-fill-available")) { l.u = U_AUTO; return l; }
    if (kw(v, "none")) { l.u = U_NONE_LEN; return l; }
    if (!parse_len_tok(&v, vc, &l)) *ok = false;
    return l;
}

/* split a value at top-level whitespace into up to max tokens */
static int split_ws(const char *v, char tok[][128], int max)
{
    int n = 0, depth = 0;
    const char *s = v;
    while (*s && n < max) {
        while (isspace((unsigned char)*s)) s++;
        if (!*s) break;
        const char *t = s;
        char q = 0;
        while (*s && (depth || q || !isspace((unsigned char)*s))) {
            if (q) { if (*s == q) q = 0; }
            else if (*s == '"' || *s == '\'') q = *s;
            else if (*s == '(') depth++;
            else if (*s == ')') depth--;
            s++;
        }
        snprintf(tok[n++], 128, "%.*s", (int)(s - t), t);
    }
    return n;
}

/* ------------------------------------------------------------ applying declarations */

static void box4(struct len *dst, const char *v, const struct vctx *vc)
{
    char t[4][128];
    int n = split_ws(v, t, 4);
    if (!n) return;
    struct len l[4];
    for (int i = 0; i < n; i++) { bool ok; l[i] = parse_len(t[i], vc, &ok); if (!ok) return; }
    if (n == 1) l[1] = l[2] = l[3] = l[0];
    else if (n == 2) { l[2] = l[0]; l[3] = l[1]; }
    else if (n == 3) l[3] = l[1];
    for (int i = 0; i < 4; i++) dst[i] = l[i];
}

static float border_width_of(const char *t, const struct vctx *vc, bool *ok)
{
    *ok = true;
    if (kw(t, "thin")) return 1;
    if (kw(t, "medium")) return 3;
    if (kw(t, "thick")) return 5;
    struct len l;
    const char *s = t;
    if (parse_len_tok(&s, vc, &l) && !*s) return l.px;
    *ok = false;
    return 0;
}

static uint8_t border_style_of(const char *t, bool *ok)
{
    static const char *const st[] = { "none", "hidden", "solid", "dotted", "dashed", "double", "groove", "ridge", "inset", "outset", NULL };
    *ok = false;
    for (int i = 0; st[i]; i++) if (kw(t, st[i])) { *ok = true; return (uint8_t)(i <= 1 ? 0 : i == 3 ? 2 : i == 4 ? 3 : 1); }
    return 0;
}

/* "1px solid #ccc" for side i (or all with -1) */
static void border_short(struct style *st, int side, const char *v, const struct vctx *vc)
{
    char t[4][128];
    int n = split_ws(v, t, 4);
    float w = 3;
    uint8_t s = 0, g = st->color, a;
    bool any = false;
    for (int i = 0; i < n; i++) {
        bool ok;
        uint8_t bs = border_style_of(t[i], &ok);
        if (ok) { s = bs; any = true; continue; }
        float bw = border_width_of(t[i], vc, &ok);
        if (ok) { w = bw; continue; }
        if (parse_color(t[i], &g, &a)) { if (a < 40) g = 255; continue; }
    }
    if (kw(v, "none") || kw(v, "0")) { s = 0; any = true; }
    (void)any;
    for (int i = 0; i < 4; i++) if (side < 0 || side == i) {
        st->border_style[i] = s;
        st->border[i] = s ? w : 0;
        st->border_color[i] = g;
    }
}

static uint8_t family_of(const char *v)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", v);
    for (char *p = buf; *p; p++) *p = (char)tolower((unsigned char)*p);
    char *save;
    for (char *f = strtok_r(buf, ",", &save); f; f = strtok_r(NULL, ",", &save)) {
        f = trim_inplace(f);
        if (*f == '"' || *f == '\'') { f++; f[strcspn(f, "\"'")] = 0; }
        if (strstr(f, "mono") || strstr(f, "courier") || strstr(f, "consol") || strstr(f, "menlo") ||
            strstr(f, "code") || strstr(f, "monaco") || !strcmp(f, "ui-monospace")) return FF_MONO;
        if (!strcmp(f, "serif") || strstr(f, "georgia") || strstr(f, "times") || strstr(f, "garamond") ||
            strstr(f, "merriweather") || strstr(f, "palatino") || strstr(f, "baskerville") || strstr(f, "charter") ||
            strstr(f, "cambria") || strstr(f, "lora") || strstr(f, "playfair") || strstr(f, "noto serif") ||
            strstr(f, "pt serif") || strstr(f, "source serif") || strstr(f, "bookerly") || strstr(f, "literata") ||
            strstr(f, "tiempos") || strstr(f, "publico") || strstr(f, "nyt") || !strcmp(f, "ui-serif"))
            return FF_SERIF;
        if (!strcmp(f, "sans-serif") || strstr(f, "arial") || strstr(f, "helvetica") || strstr(f, "sans") ||
            strstr(f, "roboto") || strstr(f, "inter") || strstr(f, "system") || strstr(f, "segoe") ||
            strstr(f, "verdana") || strstr(f, "tahoma") || strstr(f, "apple") || strstr(f, "ubuntu") ||
            strstr(f, "lato") || strstr(f, "montserrat") || strstr(f, "poppins") || strstr(f, "ui-sans"))
            return FF_SANS;
    }
    return 255;                                    /* unknown: keep inherited */
}

static float font_size_of(const char *v, float parent, float rem, const struct vctx *vc, bool *ok)
{
    static const struct { const char *k; float px; } kws[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 },
        { "medium", 16 }, { "large", 18 }, { "x-large", 24 }, { "xx-large", 32 }, { "xxx-large", 48 } };
    *ok = true;
    for (unsigned i = 0; i < sizeof(kws) / sizeof(kws[0]); i++) if (kw(v, kws[i].k)) return kws[i].px;
    if (kw(v, "smaller")) return parent / 1.2f;
    if (kw(v, "larger")) return parent * 1.2f;
    struct vctx pv = *vc;
    pv.em = parent;
    pv.rem = rem;
    struct len l;
    const char *s = v;
    if (!parse_len_tok(&s, &pv, &l)) { *ok = false; return parent; }
    return l.px + l.pct * parent / 100;
}

static uint8_t display_of(const char *v, bool *ok)
{
    static const struct { const char *k; uint8_t d; } t[] = {
        { "none", D_NONE }, { "inline-block", D_INLINE_BLOCK }, { "inline-flex", D_INLINE_FLEX },
        { "inline-grid", D_INLINE_FLEX }, { "inline-table", D_INLINE_TABLE }, { "inline", D_INLINE },
        { "block", D_BLOCK }, { "flow-root", D_BLOCK }, { "list-item", D_LIST_ITEM }, { "table-row-group", D_ROW_GROUP },
        { "table-header-group", D_ROW_GROUP }, { "table-footer-group", D_ROW_GROUP }, { "table-row", D_ROW },
        { "table-cell", D_CELL }, { "table-caption", D_CAPTION }, { "table-column-group", D_COLUMN },
        { "table-column", D_COLUMN }, { "table", D_TABLE }, { "flex", D_FLEX }, { "-webkit-box", D_FLEX },
        { "-webkit-flex", D_FLEX }, { "-ms-flexbox", D_FLEX }, { "grid", D_GRID }, { "-ms-grid", D_GRID },
        { "contents", D_CONTENTS }, { "ruby", D_INLINE }, { "run-in", D_INLINE },
    };
    *ok = true;
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) if (kw(v, t[i].k)) return t[i].d;
    if (ci_str(v, "flex")) return strstr(v, "inline") ? D_INLINE_FLEX : D_FLEX;
    if (ci_str(v, "grid")) return D_GRID;
    if (ci_str(v, "block")) return D_BLOCK;
    *ok = false;
    return D_INLINE;
}

struct apply_ctx { struct style *st; const struct style *parent; struct vctx vc; struct node *n; struct dom *d; };

/* substitute var(--x, fallback) recursively */
static const char *subst_vars(struct apply_ctx *a, const char *v, char *out, size_t n, int depth)
{
    if (!strstr(v, "var(")) return v;
    if (depth > 6) return "";
    size_t k = 0;
    const char *s = v;
    while (*s && k + 1 < n) {
        if (!strncmp(s, "var(", 4)) {
            const char *p = s + 4;
            int dd = 1;
            const char *e = p;
            while (*e && dd) { if (*e == '(') dd++; else if (*e == ')') dd--; if (dd) e++; }
            const char *comma = p;
            int d2 = 0;
            while (comma < e && !(*comma == ',' && d2 == 0)) { if (*comma == '(') d2++; else if (*comma == ')') d2--; comma++; }
            const char *ne = comma;
            while (p < ne && isspace((unsigned char)*p)) p++;
            while (ne > p && isspace((unsigned char)ne[-1])) ne--;
            const char *name = atom_find(&a->d->atoms, p, (size_t)(ne - p));
            const char *val = NULL;
            for (struct custom_prop *cp = a->st->vars; cp && name; cp = cp->next) if (cp->name == name) { val = cp->value; break; }
            char fb[512];
            if (!val && comma < e) { snprintf(fb, sizeof(fb), "%.*s", (int)(e - comma - 1), comma + 1); val = fb; }
            if (val) {
                char inner[1024];
                const char *r = subst_vars(a, val, inner, sizeof(inner), depth + 1);
                size_t rl = strlen(r);
                if (k + rl >= n) rl = n - k - 1;
                memcpy(out + k, r, rl);
                k += rl;
            }
            s = *e ? e + 1 : e;
        } else out[k++] = *s++;
    }
    out[k] = 0;
    return trim_inplace(out);
}

static bool apply_len(struct len *dst, const char *v, const struct vctx *vc)
{
    bool ok;
    struct len l = parse_len(v, vc, &ok);
    if (ok) *dst = l;
    return ok;
}

static void apply(struct apply_ctx *a, uint8_t prop, const char *raw)
{
    struct style *st = a->st;
    const struct style *ps = a->parent;
    char sub[1024];
    const char *v = subst_vars(a, raw, sub, sizeof(sub), 0);
    while (isspace((unsigned char)*v)) v++;
    if (!*v) return;
    bool inherit = kw(v, "inherit");
    bool initial = kw(v, "initial") || kw(v, "unset") || kw(v, "revert") || kw(v, "revert-layer");
    const struct vctx *vc = &a->vc;
    bool ok;
    uint8_t g, al;
    switch (prop) {
    case PR_DISPLAY: if (inherit) st->display = ps->display; else if (initial) st->display = D_INLINE; else { uint8_t d = display_of(v, &ok); if (ok) st->display = d; } break;
    case PR_POSITION:
        st->position = kw(v, "relative") ? P_RELATIVE : kw(v, "absolute") ? P_ABSOLUTE : kw(v, "fixed") ? P_FIXED
                       : kw(v, "sticky") || kw(v, "-webkit-sticky") ? P_STICKY : P_STATIC;
        break;
    case PR_FLOAT: st->fl = kw(v, "left") || kw(v, "inline-start") ? FL_LEFT : kw(v, "right") || kw(v, "inline-end") ? FL_RIGHT : FL_NONE; break;
    case PR_CLEAR: st->clear = kw(v, "left") ? 1 : kw(v, "right") ? 2 : kw(v, "both") ? 3 : 0; break;
    case PR_VISIBILITY: if (inherit) st->visibility = ps->visibility; else st->visibility = kw(v, "hidden") || kw(v, "collapse") ? 1 : 0; break;
    case PR_WHITE_SPACE:
        if (inherit) st->ws = ps->ws;
        else st->ws = kw(v, "pre") ? WS_PRE : kw(v, "nowrap") ? WS_NOWRAP : kw(v, "pre-wrap") || kw(v, "break-spaces")
                      ? WS_PRE_WRAP : kw(v, "pre-line") ? WS_PRE_LINE : WS_NORMAL;
        break;
    case PR_TEXT_ALIGN:
        if (inherit) st->align = ps->align;
        else st->align = kw(v, "right") || kw(v, "end") || kw(v, "-webkit-right") ? TA_RIGHT : kw(v, "center") ||
                         kw(v, "-webkit-center") || kw(v, "-moz-center") ? TA_CENTER : kw(v, "justify") ? TA_JUSTIFY : TA_LEFT;
        break;
    case PR_FONT_FAMILY: { uint8_t f = family_of(v); if (inherit) st->family = ps->family; else if (f != 255) st->family = f; break; }
    case PR_FONT_STYLE: st->italic = inherit ? ps->italic : (kw(v, "italic") || kw(v, "oblique")); break;
    case PR_FONT_WEIGHT:
        if (inherit) st->weight = ps->weight;
        else if (kw(v, "bold")) st->weight = 700;
        else if (kw(v, "bolder")) st->weight = ps->weight >= 600 ? 900 : 700;
        else if (kw(v, "lighter")) st->weight = 300;
        else if (kw(v, "normal")) st->weight = 400;
        else if (isdigit((unsigned char)*v)) st->weight = (uint16_t)atoi(v);
        break;
    case PR_FONT_SIZE: { float f = font_size_of(v, ps->font_size, a->vc.rem, vc, &ok); if (inherit) st->font_size = ps->font_size; else if (ok && f > 0) st->font_size = f; break; }
    case PR_FONT: {
        if (inherit) { st->font_size = ps->font_size; st->family = ps->family; st->weight = ps->weight; st->italic = ps->italic; break; }
        if (kw(v, "caption") || kw(v, "menu") || kw(v, "message-box") || kw(v, "small-caption") || kw(v, "status-bar") || kw(v, "icon")) break;
        char t[12][128];
        int n = split_ws(v, t, 12);
        int i = 0;
        st->italic = 0; st->weight = 400; st->line_height = -1.2f;
        for (; i < n; i++) {
            if (kw(t[i], "italic") || kw(t[i], "oblique")) st->italic = 1;
            else if (kw(t[i], "bold")) st->weight = 700;
            else if (kw(t[i], "normal") || kw(t[i], "small-caps")) {}
            else if (isdigit((unsigned char)t[i][0]) && !strpbrk(t[i], "pxem%rt/") && atoi(t[i]) >= 100) st->weight = (uint16_t)atoi(t[i]);
            else break;
        }
        if (i < n) {
            char *slash = strchr(t[i], '/');
            if (slash) *slash = 0;
            float f = font_size_of(t[i], ps->font_size, a->vc.rem, vc, &ok);
            if (ok) st->font_size = f;
            const char *lh = slash ? slash + 1 : NULL;
            i++;
            if (!lh && i < n && t[i][0] == '/') { lh = t[i][1] ? t[i] + 1 : (i + 1 < n ? t[++i] : NULL); i++; }
            if (lh) apply(a, PR_LINE_HEIGHT, lh);
            char fam[600] = "";
            for (; i < n; i++) { strncat(fam, t[i], sizeof(fam) - strlen(fam) - 2); strcat(fam, " "); }
            uint8_t ff = family_of(fam);
            if (ff != 255) st->family = ff;
        }
        break;
    }
    case PR_LINE_HEIGHT:
        if (inherit) st->line_height = ps->line_height;
        else if (kw(v, "normal")) st->line_height = -1.2f;
        else {
            char *end;
            float x = strtof(v, &end);
            if (end != v && (!*end || isspace((unsigned char)*end))) st->line_height = -x;   /* factor */
            else { struct len l = parse_len(v, vc, &ok); if (ok && l.u == U_LEN) st->line_height = l.px + l.pct * st->font_size / 100; }
        }
        break;
    case PR_COLOR: if (inherit) st->color = ps->color; else if (kw(v, "currentcolor")) {} else if (parse_color(v, &g, &al)) st->color = al < 60 ? st->color : g; break;
    case PR_BG_COLOR: if (parse_color(v, &g, &al)) { st->bg = g; st->bg_alpha = al; } break;
    case PR_BG: {
        if (kw(v, "none") || kw(v, "transparent")) { st->bg_alpha = 0; st->has_bg_image = false; break; }
        if (ci_str(v, "url(") || ci_str(v, "gradient(")) st->has_bg_image = true;
        char t[10][128];
        int n = split_ws(v, t, 10);
        for (int i = 0; i < n; i++) if (parse_color(t[i], &g, &al)) { st->bg = g; st->bg_alpha = al; }
        if (ci_str(v, "gradient(")) {               /* average the colours of a gradient */
            const char *p = v;
            int cnt = 0, sum = 0;
            while ((p = strpbrk(p, "#rh"))) {
                if (parse_color(p, &g, &al) && al > 100) { sum += g; cnt++; }
                p++;
            }
            if (cnt && !st->bg_alpha) { st->bg = (uint8_t)(sum / cnt); st->bg_alpha = 255; }
        }
        break;
    }
    case PR_BG_IMAGE: st->has_bg_image = !kw(v, "none"); break;
    case PR_MARGIN: if (!inherit) box4(st->margin, v, vc); break;
    case PR_MT: apply_len(&st->margin[0], v, vc); break;
    case PR_MR: apply_len(&st->margin[1], v, vc); break;
    case PR_MB: apply_len(&st->margin[2], v, vc); break;
    case PR_ML: apply_len(&st->margin[3], v, vc); break;
    case PR_MARGIN_INLINE: { char t[2][128]; int n = split_ws(v, t, 2); if (n) { apply_len(&st->margin[3], t[0], vc); apply_len(&st->margin[1], t[n - 1], vc); } break; }
    case PR_MARGIN_BLOCK: { char t[2][128]; int n = split_ws(v, t, 2); if (n) { apply_len(&st->margin[0], t[0], vc); apply_len(&st->margin[2], t[n - 1], vc); } break; }
    case PR_PADDING: if (!inherit) box4(st->padding, v, vc); break;
    case PR_PT: apply_len(&st->padding[0], v, vc); break;
    case PR_PR: apply_len(&st->padding[1], v, vc); break;
    case PR_PB: apply_len(&st->padding[2], v, vc); break;
    case PR_PL: apply_len(&st->padding[3], v, vc); break;
    case PR_PADDING_INLINE: { char t[2][128]; int n = split_ws(v, t, 2); if (n) { apply_len(&st->padding[3], t[0], vc); apply_len(&st->padding[1], t[n - 1], vc); } break; }
    case PR_PADDING_BLOCK: { char t[2][128]; int n = split_ws(v, t, 2); if (n) { apply_len(&st->padding[0], t[0], vc); apply_len(&st->padding[2], t[n - 1], vc); } break; }
    case PR_BORDER: border_short(st, -1, v, vc); break;
    case PR_BT: border_short(st, 0, v, vc); break;
    case PR_BR: border_short(st, 1, v, vc); break;
    case PR_BB: border_short(st, 2, v, vc); break;
    case PR_BL: border_short(st, 3, v, vc); break;
    case PR_BORDER_WIDTH: { char t[4][128]; int n = split_ws(v, t, 4); float w[4]; for (int i = 0; i < n; i++) w[i] = border_width_of(t[i], vc, &ok);
        if (n == 1) w[1] = w[2] = w[3] = w[0]; else if (n == 2) { w[2] = w[0]; w[3] = w[1]; } else if (n == 3) w[3] = w[1];
        if (n) for (int i = 0; i < 4; i++) st->border[i] = st->border_style[i] ? w[i] : 0;
        break; }
    case PR_BORDER_STYLE: { char t[4][128]; int n = split_ws(v, t, 4); uint8_t s[4]; for (int i = 0; i < n; i++) s[i] = border_style_of(t[i], &ok);
        if (n == 1) s[1] = s[2] = s[3] = s[0]; else if (n == 2) { s[2] = s[0]; s[3] = s[1]; } else if (n == 3) s[3] = s[1];
        for (int i = 0; i < 4 && n; i++) { if (s[i] && !st->border_style[i] && !st->border[i]) st->border[i] = 3; st->border_style[i] = s[i]; if (!s[i]) st->border[i] = 0; } break; }
    case PR_BORDER_COLOR: if (parse_color(v, &g, &al)) for (int i = 0; i < 4; i++) st->border_color[i] = al < 40 ? 255 : g; break;
    case PR_BTW: case PR_BRW: case PR_BBW: case PR_BLW: { float w = border_width_of(v, vc, &ok); if (ok) st->border[prop - PR_BTW] = w; break; }
    case PR_BTS: case PR_BRS: case PR_BBS: case PR_BLS: { uint8_t s = border_style_of(v, &ok); if (ok) { int i = prop - PR_BTS; if (s && !st->border_style[i] && !st->border[i]) st->border[i] = 3; st->border_style[i] = s; if (!s) st->border[i] = 0; } break; }
    case PR_BTC: case PR_BRC: case PR_BBC: case PR_BLC: if (parse_color(v, &g, &al)) st->border_color[prop - PR_BTC] = al < 40 ? 255 : g; break;
    case PR_WIDTH: apply_len(&st->width, v, vc); break;
    case PR_HEIGHT: apply_len(&st->height, v, vc); break;
    case PR_MIN_WIDTH: apply_len(&st->min_width, v, vc); if (st->min_width.u == U_AUTO) st->min_width = (struct len){ 0, 0, U_LEN }; break;
    case PR_MAX_WIDTH: apply_len(&st->max_width, v, vc); break;
    case PR_MIN_HEIGHT: apply_len(&st->min_height, v, vc); if (st->min_height.u == U_AUTO) st->min_height = (struct len){ 0, 0, U_LEN }; break;
    case PR_MAX_HEIGHT: apply_len(&st->max_height, v, vc); break;
    case PR_TOP: apply_len(&st->inset[0], v, vc); break;
    case PR_RIGHT: apply_len(&st->inset[1], v, vc); break;
    case PR_BOTTOM: apply_len(&st->inset[2], v, vc); break;
    case PR_LEFT: apply_len(&st->inset[3], v, vc); break;
    case PR_INSET: box4(st->inset, v, vc); break;
    case PR_LIST_STYLE_TYPE: case PR_LIST_STYLE:
        if (inherit) { st->list = ps->list; break; }
        if (ci_str(v, "none")) st->list = LS_NONE;
        else if (ci_str(v, "decimal")) st->list = LS_DECIMAL;
        else if (ci_str(v, "lower-alpha") || ci_str(v, "lower-latin")) st->list = LS_LOWER_ALPHA;
        else if (ci_str(v, "upper-alpha") || ci_str(v, "upper-latin")) st->list = LS_UPPER_ALPHA;
        else if (ci_str(v, "lower-roman")) st->list = LS_LOWER_ROMAN;
        else if (ci_str(v, "upper-roman")) st->list = LS_UPPER_ROMAN;
        else if (ci_str(v, "circle")) st->list = LS_CIRCLE;
        else if (ci_str(v, "square")) st->list = LS_SQUARE;
        else if (ci_str(v, "disc")) st->list = LS_DISC;
        break;
    case PR_TEXT_TRANSFORM: st->tt = inherit ? ps->tt : kw(v, "uppercase") ? TT_UPPER : kw(v, "lowercase") ? TT_LOWER : kw(v, "capitalize") ? TT_CAPITALIZE : TT_NONE; break;
    case PR_TEXT_INDENT: { struct len l = parse_len(v, vc, &ok); if (inherit) st->indent = ps->indent; else if (ok) st->indent = l.px; break; }
    case PR_TEXT_DECORATION:
        if (ci_str(v, "none")) { st->underline = 0; st->strike = 0; }
        if (ci_str(v, "underline")) st->underline = 1;
        if (ci_str(v, "line-through")) st->strike = 1;
        break;
    case PR_VERTICAL_ALIGN:
        st->valign = kw(v, "sub") ? VA_SUB : kw(v, "super") ? VA_SUPER : kw(v, "middle") ? VA_MIDDLE : kw(v, "top") || kw(v, "text-top")
                     ? VA_TOP : kw(v, "bottom") || kw(v, "text-bottom") ? VA_BOTTOM : VA_BASELINE;
        break;
    case PR_OVERFLOW: case PR_OVERFLOW_X: case PR_OVERFLOW_Y: {
        /* bit 1: clips horizontally, bit 2: vertically ("overflow: hidden auto" = x y) */
        char t[2][128];
        int n = split_ws(v, t, 2);
        if (!n) break;
        bool cx = kw(t[0], "hidden") || kw(t[0], "clip") || kw(t[0], "auto") || kw(t[0], "scroll");
        bool cy = n == 2 ? (kw(t[1], "hidden") || kw(t[1], "clip") || kw(t[1], "auto") || kw(t[1], "scroll")) : cx;
        if (prop == PR_OVERFLOW_X) st->overflow_hidden = (uint8_t)((st->overflow_hidden & 2) | (cx ? 1 : 0));
        else if (prop == PR_OVERFLOW_Y) st->overflow_hidden = (uint8_t)((st->overflow_hidden & 1) | (cx ? 2 : 0));
        else st->overflow_hidden = (uint8_t)((cx ? 1 : 0) | (cy ? 2 : 0));
        break;
    }
    case PR_CLIP: if (ci_str(v, "rect(0") || ci_str(v, "inset(50%") || ci_str(v, "rect(1px")) { st->overflow_hidden = 3; st->width = (struct len){ 1, 0, U_LEN }; st->height = st->width; st->visibility = 1; } break;
    case PR_BOX_SIZING: st->border_box = kw(v, "border-box"); break;
    case PR_LETTER_SPACING: { struct len l = parse_len(v, vc, &ok); if (inherit) st->letter_spacing = ps->letter_spacing; else st->letter_spacing = ok && l.u == U_LEN ? l.px : 0; break; }
    case PR_WORD_SPACING: { struct len l = parse_len(v, vc, &ok); if (inherit) st->word_spacing = ps->word_spacing; else st->word_spacing = ok && l.u == U_LEN ? l.px : 0; break; }
    case PR_OPACITY: { float o = strtof(v, NULL); if (strchr(v, '%')) o /= 100; st->opacity = o; break; }
    case PR_FLEX_DIRECTION: st->flex_col = kw(v, "column") || kw(v, "column-reverse"); break;
    case PR_FLEX_WRAP: st->flex_wrap = kw(v, "wrap") || kw(v, "wrap-reverse"); break;
    case PR_FLEX_FLOW: st->flex_col = ci_str(v, "column") != NULL; st->flex_wrap = ci_str(v, "wrap") && !ci_str(v, "nowrap"); break;
    case PR_FLEX: {
        if (kw(v, "none")) { st->flex_grow = 0; st->flex_shrink = 0; st->flex_basis.u = U_AUTO; break; }
        if (kw(v, "auto")) { st->flex_grow = 1; st->flex_shrink = 1; st->flex_basis.u = U_AUTO; break; }
        char t[3][128];
        int n = split_ws(v, t, 3);
        int k = 0;
        for (int i = 0; i < n; i++) {
            char *end;
            float x = strtof(t[i], &end);
            if (end != t[i] && !*end && k < 2) { if (k++ == 0) { st->flex_grow = x; st->flex_basis = (struct len){ 0, 0, U_LEN }; } else st->flex_shrink = x; }
            else apply_len(&st->flex_basis, t[i], vc);
        }
        break;
    }
    case PR_FLEX_GROW: st->flex_grow = strtof(v, NULL); break;
    case PR_FLEX_SHRINK: st->flex_shrink = strtof(v, NULL); break;
    case PR_FLEX_BASIS: apply_len(&st->flex_basis, v, vc); break;
    case PR_JUSTIFY: st->justify = ci_str(v, "center") ? 1 : ci_str(v, "end") || ci_str(v, "right") ? 2 : ci_str(v, "between") ? 3 : ci_str(v, "around") || ci_str(v, "evenly") ? 4 : 0; break;
    case PR_ALIGN_ITEMS: st->align_items = ci_str(v, "center") ? 1 : ci_str(v, "end") ? 2 : ci_str(v, "stretch") || ci_str(v, "normal") ? 0 : 3; break;
    case PR_Z_INDEX: st->z_index = atoi(v); break;
    case PR_GRID_COLS: {
        int cols = 0;
        const char *r = ci_str(v, "repeat(");
        if (r) {
            int k = atoi(r + 7);
            cols = k > 0 ? k : 0;
            if (!cols && (ci_str(r, "auto-fill") || ci_str(r, "auto-fit"))) {
                const char *mm = ci_str(r, "minmax(");
                struct len l;
                const char *s = mm ? mm + 7 : NULL;
                if (s && parse_len_tok(&s, vc, &l)) { float w = len_of(l, a->vc.vw); cols = w > 0 ? (int)(a->vc.vw / w) : 1; }
                else cols = 1;
            }
        } else {
            char t[12][128];
            cols = split_ws(v, t, 12);
        }
        st->grid_cols = cols < 1 ? 1 : cols > 12 ? 12 : cols;
        break;
    }
    case PR_GRID_COLUMN: case PR_GRID_COL_END: {
        /* "span 2", "1 / -1", "2 / 4", "1 / span 3" */
        const char *sl = strchr(v, '/');
        const char *sp = ci_str(v, "span");
        if (prop == PR_GRID_COL_END) { if (sp) st->grid_span = (int8_t)atoi(sp + 4); else if (atoi(v) == -1) st->grid_span = -1; break; }
        if (sl) {
            const char *b = sl + 1;
            while (isspace((unsigned char)*b)) b++;
            if (!strncasecmp(b, "span", 4)) st->grid_span = (int8_t)atoi(b + 4);
            else {
                int a0 = atoi(v), b0 = atoi(b);
                if (b0 < 0) st->grid_span = -1;
                else if (b0 > a0 && a0 > 0) st->grid_span = (int8_t)(b0 - a0);
            }
        } else if (sp) st->grid_span = (int8_t)atoi(sp + 4);
        break;
    }
    case PR_MASK: st->masked = !kw(v, "none"); break;
    case PR_GAP: { char t[2][128]; int n = split_ws(v, t, 2); struct len l; if (n && apply_len(&l, t[0], vc)) { st->gap_row = l.px; st->gap_col = l.px; }
        if (n == 2 && apply_len(&l, t[1], vc)) st->gap_col = l.px;
        break; }
    case PR_ROW_GAP: { struct len l; if (apply_len(&l, v, vc)) st->gap_row = l.px; break; }
    case PR_COL_GAP: { struct len l; if (apply_len(&l, v, vc)) st->gap_col = l.px; break; }
    default: break;
    }
}

/* ------------------------------------------------------------ the cascade */

struct match { const struct decl *d; int nd; uint32_t key_hi, key_lo; uint8_t pe; };

struct bucket_ent { const void *key; const struct selector *sel; };

static int cmp_bucket(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const struct bucket_ent *)a)->key, y = (uintptr_t)((const struct bucket_ent *)b)->key;
    return x < y ? -1 : x > y;
}

struct index {
    struct bucket_ent *by_id, *by_cls, *by_tag;
    int nid, ncls, ntag;
    const struct selector **any;
    int nany;
};

static void index_add(struct bucket_ent **arr, int *n, int *cap, const void *key, const struct selector *s)
{
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 256;
        *arr = realloc(*arr, sizeof(**arr) * (size_t)*cap);
    }
    if (*arr) (*arr)[(*n)++] = (struct bucket_ent){ key, s };
}

static void build_index(struct index *ix, struct sheet **sheets, int ns, bool author)
{
    int cid = 0, ccls = 0, ctag = 0, cany = 0;
    memset(ix, 0, sizeof(*ix));
    for (int k = 0; k < ns; k++) {
        struct sheet *sh = sheets[k];
        if (!sh || (!author && sh->origin == ORIGIN_AUTHOR)) continue;
        for (int i = 0; i < sh->nsel; i++) {
            const struct selector *s = &sh->sel[i];
            const struct compound *c = &s->c[s->n - 1];
            if (c->id) index_add(&ix->by_id, &ix->nid, &cid, c->id, s);
            else if (c->ncls) index_add(&ix->by_cls, &ix->ncls, &ccls, c->cls[0], s);
            else if (c->tag) index_add(&ix->by_tag, &ix->ntag, &ctag, c->tag, s);
            else {
                if (ix->nany == cany) { cany = cany ? cany * 2 : 64; ix->any = realloc(ix->any, sizeof(*ix->any) * (size_t)cany); }
                if (ix->any) ix->any[ix->nany++] = s;
            }
        }
    }
    if (ix->by_id) qsort(ix->by_id, (size_t)ix->nid, sizeof(*ix->by_id), cmp_bucket);
    if (ix->by_cls) qsort(ix->by_cls, (size_t)ix->ncls, sizeof(*ix->by_cls), cmp_bucket);
    if (ix->by_tag) qsort(ix->by_tag, (size_t)ix->ntag, sizeof(*ix->by_tag), cmp_bucket);
}

static void free_index(struct index *ix) { free(ix->by_id); free(ix->by_cls); free(ix->by_tag); free(ix->any); }

static struct match *g_m;
static int g_nm, g_cm;

static void consider(const struct selector *s, const struct node *n)
{
    if (!match_from(s, s->n - 1, n)) return;
    if (g_nm == g_cm) { g_cm = g_cm ? g_cm * 2 : 64; g_m = realloc(g_m, sizeof(*g_m) * (size_t)g_cm); if (!g_m) { g_nm = g_cm = 0; return; } }
    g_m[g_nm++] = (struct match){ s->rule->d, s->rule->nd, (uint32_t)s->origin << 24 | (s->spec >> 8), (uint32_t)(s->spec << 24) | (uint32_t)s->order, s->c[s->n - 1].pe };
}

static void lookup(struct bucket_ent *arr, int n, const void *key, const struct node *node)
{
    int lo = 0, hi = n - 1, first = -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if ((uintptr_t)arr[m].key < (uintptr_t)key) lo = m + 1;
        else { if (arr[m].key == key) first = m; hi = m - 1; }
    }
    if (first < 0) return;
    for (int i = first; i < n && arr[i].key == key; i++) consider(arr[i].sel, node);
}

static int cmp_match(const void *a, const void *b)
{
    const struct match *x = a, *y = b;
    if (x->key_hi != y->key_hi) return x->key_hi < y->key_hi ? -1 : 1;
    return x->key_lo < y->key_lo ? -1 : x->key_lo > y->key_lo;
}

static void init_style(struct style *st, const struct style *ps)
{
    memset(st, 0, sizeof(*st));
    /* inherited */
    st->color = ps->color; st->family = ps->family; st->italic = ps->italic; st->weight = ps->weight;
    st->font_size = ps->font_size; st->line_height = ps->line_height; st->align = ps->align; st->ws = ps->ws;
    st->visibility = ps->visibility; st->list = ps->list; st->tt = ps->tt; st->indent = ps->indent;
    st->letter_spacing = ps->letter_spacing; st->word_spacing = ps->word_spacing; st->vars = ps->vars;
    st->underline = ps->underline; st->strike = ps->strike;
    /* initial values */
    st->display = D_INLINE;
    st->bg = 255;
    st->opacity = 1;
    st->flex_shrink = 1;
    for (int i = 0; i < 4; i++) { st->border_color[i] = ps->color; st->inset[i].u = U_AUTO; }
    st->width.u = st->height.u = U_AUTO;
    st->max_width.u = st->max_height.u = U_NONE_LEN;
    st->min_width.u = st->min_height.u = U_LEN;
    st->flex_basis.u = U_AUTO;
    st->margin[0].u = st->margin[1].u = st->margin[2].u = st->margin[3].u = U_LEN;
    st->padding[0].u = st->padding[1].u = st->padding[2].u = st->padding[3].u = U_LEN;
}

static const char *content_string(struct dom *d, struct node *n, const char *v)
{
    if (!v || kw(v, "none") || kw(v, "normal")) return NULL;
    char out[256];
    size_t k = 0;
    for (const char *s = v; *s && k < sizeof(out) - 8;) {
        if (*s == '"' || *s == '\'') {
            char q = *s++;
            while (*s && *s != q && k < sizeof(out) - 8) {
                if (*s == '\\' && isxdigit((unsigned char)s[1])) {
                    unsigned cp = (unsigned)strtoul(s + 1, (char **)&s, 16);
                    if (*s == ' ') s++;
                    if (cp >= 0xE000 && cp <= 0xF8FF) continue;          /* icon fonts */
                    if (cp == 0xA) { out[k++] = '\n'; continue; }
                    k += (size_t)u8_put(out + k, cp);
                    continue;
                }
                if (*s == '\\' && s[1]) s++;
                /* skip private-use characters (icon fonts) */
                const char *t = s;
                uint32_t cp = u8_next(&t, s + 4);
                if (cp >= 0xE000 && cp <= 0xF8FF) { s = t; continue; }
                out[k++] = *s++;
            }
            if (*s) s++;
        } else if (!strncasecmp(s, "attr(", 5)) {
            const char *e = strchr(s, ')');
            if (!e) break;
            char an[64];
            snprintf(an, sizeof(an), "%.*s", (int)(e - s - 5), s + 5);
            const char *av = node_attr(n, trim_inplace(an));
            if (av) { size_t l = strlen(av); if (k + l >= sizeof(out) - 8) l = sizeof(out) - 8 - k; memcpy(out + k, av, l); k += l; }
            s = e + 1;
        } else if (!strncasecmp(s, "open-quote", 10)) { k += (size_t)u8_put(out + k, 0x201C); s += 10; }
        else if (!strncasecmp(s, "close-quote", 11)) { k += (size_t)u8_put(out + k, 0x201D); s += 11; }
        else if (!strncasecmp(s, "counter", 7)) { const char *e = strchr(s, ')'); s = e ? e + 1 : s + 7; }
        else s++;
    }
    out[k] = 0;
    return k ? ar_strdup(&d->ar, out) : NULL;
}

/* the style of one element (not recursive: its frame is big) */
__attribute__((noinline)) static struct style *cascade_one(struct dom *d, struct node *n, const struct style *ps,
                                                          struct index *ix, bool author, float vw, float vh, float rem)
{
    g_nm = 0;
    if (n->id) lookup(ix->by_id, ix->nid, n->id, n);
    for (int i = 0; i < n->ncls; i++) {
        bool dup = false;
        for (int k = 0; k < i; k++) if (n->cls[k] == n->cls[i]) dup = true;
        if (!dup) lookup(ix->by_cls, ix->ncls, n->cls[i], n);
    }
    lookup(ix->by_tag, ix->ntag, n->tag, n);
    for (int i = 0; i < ix->nany; i++) consider(ix->any[i], n);
    if (g_nm > 1) qsort(g_m, (size_t)g_nm, sizeof(*g_m), cmp_match);
    struct decl inl[64];
    int ninl = 0;
    const char *sa = author ? node_attr(n, d->a_style) : NULL;
    if (sa && *sa) {
        struct ctx c = { .d = d };
        ninl = parse_decls(&c, sa, sa + strlen(sa), inl, 64);
    }
    struct style *st = ar_alloc(&d->ar, sizeof(*st));
    init_style(st, ps);
    struct apply_ctx a = { st, ps, { ps->font_size, rem, vw, vh }, n, d };
    /* presentational attributes (lowest author priority) */
    if (author) {
        const char *w = node_attr(n, "width"), *h = node_attr(n, "height");
        if (w && (node_is(n, "img") || node_is(n, "table") || node_is(n, "td") || node_is(n, "th") || node_is(n, "video") || node_is(n, "iframe") || node_is(n, "canvas") || node_is(n, "svg"))) apply_len(&st->width, w, &a.vc);
        if (h && (node_is(n, "img") || node_is(n, "video") || node_is(n, "iframe") || node_is(n, "canvas") || node_is(n, "svg"))) apply_len(&st->height, h, &a.vc);
        const char *al = node_attr(n, "align");
        if (al && (node_is(n, "img") || node_is(n, "table"))) st->fl = ci_eq(al, "left") ? FL_LEFT : ci_eq(al, "right") ? FL_RIGHT : st->fl;
        else if (al && !node_is(n, "table")) apply(&a, PR_TEXT_ALIGN, al);
        const char *bg = node_attr(n, "bgcolor");
        if (bg) apply(&a, PR_BG_COLOR, bg);
        const char *col = node_attr(n, "color");
        if (col && node_is(n, "font")) apply(&a, PR_COLOR, col);
    }
    /* pass 0: custom properties; pass 1: font-size (em base); pass 2: the rest. Normal then important. */
    for (int pass = 0; pass < 3; pass++) {
        for (int imp = 0; imp < 2; imp++) {
            for (int i = 0; i < g_nm + 1; i++) {
                const struct decl *dl = i < g_nm ? g_m[i].d : inl;
                int nd = i < g_nm ? g_m[i].nd : ninl;
                uint8_t pe = i < g_nm ? g_m[i].pe : 0;
                for (int k = 0; k < nd; k++) {
                    const struct decl *x = &dl[k];
                    if (x->important != imp) continue;
                    if (pe) {
                        if (pass == 2 && x->prop == PR_CONTENT) {
                            const char *cs = content_string(d, n, x->value);
                            if (pe == 1) n->before = cs; else n->after = cs;
                        }
                        continue;
                    }
                    if (pass == 0) {
                        if (x->prop != PR_NONE) continue;
                        struct custom_prop *cp = ar_alloc(&d->ar, sizeof(*cp));
                        cp->name = x->name;
                        char sub[1024];
                        cp->value = ar_strdup(&d->ar, subst_vars(&a, x->value, sub, sizeof(sub), 0));
                        cp->next = st->vars;
                        st->vars = cp;
                    } else if (pass == 1) {
                        if (x->prop == PR_FONT_SIZE || x->prop == PR_FONT) apply(&a, x->prop, x->value);
                    } else if (x->prop != PR_NONE && x->prop != PR_FONT_SIZE && x->prop != PR_CONTENT) {
                        if (x->prop == PR_FONT) {          /* only the non-size parts again: size already applied */
                            float fs = st->font_size;
                            apply(&a, x->prop, x->value);
                            st->font_size = fs;
                        } else apply(&a, x->prop, x->value);
                    }
                }
            }
        }
        if (pass == 1) a.vc.em = st->font_size;
    }
    if (st->font_size < 1) st->font_size = 1;
    /* fix-ups */
    if (n->parent && n->parent->type == N_DOC) a.vc.rem = st->font_size;
    if ((st->fl || st->position == P_ABSOLUTE || st->position == P_FIXED) && st->display != D_NONE) {
        if (st->display == D_INLINE || st->display == D_INLINE_BLOCK || st->display == D_CELL || st->display == D_ROW ||
            st->display == D_ROW_GROUP) st->display = D_BLOCK;
        else if (st->display == D_INLINE_FLEX) st->display = D_FLEX;
        else if (st->display == D_INLINE_TABLE) st->display = D_TABLE;
    }
    if (n->flags & NF_HIDDEN) st->display = D_NONE;
    if (node_attr(n, "hidden") && !ci_eq(node_attr(n, "hidden"), "until-found")) st->display = D_NONE;
    return st;
}

static void compute_node(struct dom *d, struct node *n, const struct style *ps, struct index *ix, bool author,
                         float vw, float vh, float rem)
{
    if (n->type != N_ELEM) return;
    struct style *st = cascade_one(d, n, ps, ix, author, vw, vh, rem);
    n->st = st;
    float rem2 = (n->parent && n->parent->type == N_DOC) ? st->font_size : rem;
    for (struct node *c = n->first; c; c = c->next) compute_node(d, c, st, ix, author, vw, vh, rem2);
}

void css_compute(struct dom *d, struct sheet **sheets, int ns, float vw, float vh, bool author)
{
    struct index ix;
    build_index(&ix, sheets, ns, author);
    struct style root = { 0 };
    root.font_size = 16;
    root.line_height = -1.2f;
    root.weight = 400;
    root.color = 0;
    root.family = FF_SANS;
    root.opacity = 1;
    for (struct node *c = d->doc->first; c; c = c->next) compute_node(d, c, &root, &ix, author, vw, vh, 16);
    free_index(&ix);
    free(g_m);
    g_m = NULL;
    g_nm = g_cm = 0;
}

/* ------------------------------------------------------------ user agent sheets */

const char g_ua_css[] =
    "html,address,blockquote,body,dd,div,dl,dt,fieldset,form,frame,frameset,h1,h2,h3,h4,h5,h6,noframes,ol,p,ul,"
    "center,dir,hr,menu,pre,article,aside,footer,header,hgroup,main,nav,section,figure,figcaption,details,summary,"
    "legend,dialog,search,address,listing,xmp,plaintext,optgroup{display:block}"
    "head,script,style,link,meta,title,template,noembed,noframes,param,datalist,area,base,svg,canvas,video,audio,"
    "object,embed,iframe,map,source,track,dialog:not([open]),input[type=hidden],[hidden],picture>source{display:none}"
    "li{display:list-item}table{display:table;border-collapse:separate;border-spacing:2px;text-align:left}caption{display:table-caption;text-align:center}"
    "thead,tbody,tfoot{display:table-row-group}tr{display:table-row}td,th{display:table-cell;padding:1px 4px}"
    "th{font-weight:bold;text-align:center}col,colgroup{display:table-column}"
    "body{margin:8px;line-height:1.4}p{margin:1em 0}h1{font-size:2em;margin:.67em 0;font-weight:bold;line-height:1.2}"
    "h2{font-size:1.5em;margin:.83em 0;font-weight:bold;line-height:1.25}h3{font-size:1.17em;margin:1em 0;font-weight:bold}"
    "h4{margin:1.33em 0;font-weight:bold}h5{font-size:.83em;margin:1.67em 0;font-weight:bold}h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
    "blockquote,figure{margin:1em 40px}ul,ol,menu,dir{margin:1em 0;padding-left:40px}ol{list-style-type:decimal}ul{list-style-type:disc}"
    "ul ul,ol ul{list-style-type:circle}ul ul ul{list-style-type:square}li ul,li ol,ul ul,ol ol{margin-top:0;margin-bottom:0}"
    "dl{margin:1em 0}dd{margin-left:40px}pre,code,kbd,samp,tt,var{font-family:monospace}pre{white-space:pre;margin:1em 0}"
    "b,strong,th{font-weight:bold}i,em,cite,dfn,var,address{font-style:italic}u,ins{text-decoration:underline}"
    "s,strike,del{text-decoration:line-through}small{font-size:.83em}big{font-size:1.17em}sub{vertical-align:sub;font-size:.75em}"
    "sup{vertical-align:super;font-size:.75em}a:link{text-decoration:underline}"
    "hr{border:1px solid #999;margin:.5em 0}center{text-align:center}mark{background:#ddd}"
    "img{display:inline-block}button,input,select,textarea{display:inline-block;font-size:.9em}"
    "fieldset{margin:0 2px;padding:.35em .75em .6em;border:2px groove #ccc}legend{padding:0 2px}"
    "summary{font-weight:bold}details:not([open])>:not(summary){display:none}"
    "abbr[title]{text-decoration:underline}q:before{content:open-quote}q:after{content:close-quote}"
    "ruby>rt,rp{display:none}"
    "noscript{display:block}";

/* reader view: book-like, set on top of the UA sheet (no page styles) */
const char g_reader_css[] =
    "body{margin:0;padding:0 4px;font-family:serif;font-size:19px;line-height:1.55;text-align:justify}"
    "h1{font-size:1.6em;text-align:left;line-height:1.2;margin:.4em 0 .6em}h2{font-size:1.3em;text-align:left}"
    "h3,h4{font-size:1.1em;text-align:left}p{margin:0 0 .8em}img{max-width:100%;height:auto;display:block;margin:.6em auto}"
    "figure{margin:1em 0}figcaption{font-size:.8em;text-align:center;font-style:italic}"
    "blockquote{margin:1em 1.2em;font-style:italic}pre{white-space:pre-wrap;font-size:.8em}"
    "table{font-size:.85em}a:link{text-decoration:underline}"
    ".gx-byline{font-family:sans-serif;font-size:.75em;color:#555;margin-bottom:1.4em;text-align:left}";
