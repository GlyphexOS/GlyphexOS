/*
 * GlyphexOS - document engines: format detection, dispatch and shared
 * helpers (XML pull parser, entities, natural sort). See include/glyphex/doc.h.
 */
#define LOG_TAG "doc"
#include "doc_internal.h"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *const doc_formats[] = {
    "epub", "kepub", "mobi", "azw3", "fb2", "txt", "html", "rtf", "pdf", "cbz", "cbr", "image", NULL,
};

static const struct { const char *ext, *format; } exts[] = {
    { ".kepub.epub", "kepub" }, { ".epub", "epub" }, { ".epub3", "epub" },
    { ".mobi", "mobi" }, { ".prc", "mobi" }, { ".azw", "mobi" }, { ".pdb", "mobi" }, { ".azw3", "azw3" },
    { ".fb2", "fb2" }, { ".fb2.zip", "fb2" }, { ".txt", "txt" }, { ".text", "txt" }, { ".md", "txt" },
    { ".html", "html" }, { ".htm", "html" }, { ".xhtml", "html" }, { ".rtf", "rtf" },
    { ".pdf", "pdf" }, { ".cbz", "cbz" }, { ".cbr", "cbr" },
    { ".jpg", "image" }, { ".jpeg", "image" }, { ".png", "image" }, { ".gif", "image" }, { ".bmp", "image" },
};

static bool ends_with(const char *s, const char *suffix)
{
    size_t l = strlen(s), m = strlen(suffix);
    return l >= m && !strcasecmp(s + l - m, suffix);
}

const char *doc_format_of(const char *path)
{
    const char *f = NULL;
    for (unsigned i = 0; i < ARRAY_SIZE(exts) && !f; i++)
        if (ends_with(path, exts[i].ext)) f = exts[i].format;
    if (!f) return NULL;
    /* Comic archives are often mislabelled: trust the signature. */
    if (!strcmp(f, "cbz") || !strcmp(f, "cbr")) {
        FILE *fp = fopen(path, "rb");
        unsigned char sig[4] = { 0 };
        if (fp) { if (fread(sig, 1, 4, fp) != 4) sig[0] = 0; fclose(fp); }
        if (!memcmp(sig, "PK\3\4", 4)) f = "cbz";
        else if (!memcmp(sig, "Rar!", 4)) f = "cbr";
    }
    return f;
}

const char *doc_format_kind(const char *f)
{
    if (!f) return "document";
    if (!strcmp(f, "cbz") || !strcmp(f, "cbr")) return "comic";
    if (!strcmp(f, "epub") || !strcmp(f, "kepub") || !strcmp(f, "mobi") || !strcmp(f, "azw3") || !strcmp(f, "fb2"))
        return "book";
    return "document";
}

const char *doc_format_label(const char *f)
{
    static const struct { const char *f, *l; } labels[] = {
        { "epub", "EPUB" }, { "kepub", "Kobo EPUB (KEPUB)" }, { "mobi", "Mobipocket / Kindle (MOBI, AZW)" },
        { "azw3", "Kindle KF8 (AZW3)" }, { "fb2", "FictionBook (FB2)" }, { "txt", "Plain text (TXT)" },
        { "html", "Web page (HTML)" }, { "rtf", "Rich Text (RTF)" }, { "pdf", "PDF" },
        { "cbz", "Comic book (CBZ)" }, { "cbr", "Comic book (CBR)" }, { "image", "Image (JPEG, PNG, GIF, BMP)" },
    };
    for (unsigned i = 0; i < ARRAY_SIZE(labels); i++)
        if (f && !strcmp(labels[i].f, f)) return labels[i].l;
    return f ? f : "?";
}

static const struct doc_ops *const engines[] = {
    &doc_epub_ops, &doc_mobi_ops, &doc_fb2_ops, &doc_txt_ops, &doc_html_ops, &doc_rtf_ops,
    &doc_cbz_ops, &doc_cbr_ops, &doc_pdf_ops, &doc_image_ops,
};

static struct doc *open_doc(const char *path, bool probe, char *err, size_t errlen);
struct doc *doc_open(const char *path, char *err, size_t errlen) { return open_doc(path, false, err, errlen); }
struct doc *doc_probe(const char *path, char *err, size_t errlen) { return open_doc(path, true, err, errlen); }

static struct doc *open_doc(const char *path, bool probe, char *err, size_t errlen)
{
    char e[8];
    if (!err) { err = e; errlen = sizeof(e); }
    const char *f = doc_format_of(path);
    if (!f) { ksnprintf(err, errlen, "unsupported file type"); return NULL; }
    const char *eng = !strcmp(f, "kepub") ? "epub" : !strcmp(f, "azw3") ? "mobi" : f;
    const struct doc_ops *ops = NULL;
    for (unsigned i = 0; i < ARRAY_SIZE(engines); i++)
        if (!strcmp(engines[i]->format, eng)) ops = engines[i];
    if (!ops) { ksnprintf(err, errlen, "no engine for %s", f); return NULL; }
    struct doc *d = calloc(1, sizeof(*d));
    if (!d) { ksnprintf(err, errlen, "out of memory"); return NULL; }
    d->ops = ops;
    d->probe = probe;
    doc_set(d->path, sizeof(d->path), path);
    doc_set(d->format, sizeof(d->format), f);
    err[0] = '\0';
    if (ops->open(d, err, errlen) < 0) {
        if (!err[0]) ksnprintf(err, errlen, "cannot open the file");
        LOGW("%s: %s", path, err);
        doc_close(d);
        return NULL;
    }
    if (!d->meta.title[0]) {                      /* title from the file name */
        const char *b = strrchr(path, '/');
        doc_set(d->meta.title, sizeof(d->meta.title), b ? b + 1 : path);
        char *dot = strrchr(d->meta.title, '.');
        if (dot && dot != d->meta.title) *dot = 0;
    }
    return d;
}

void doc_close(struct doc *d)
{
    if (!d) return;
    if (d->ops && d->ops->close && d->priv) d->ops->close(d);
    for (int i = 0; i < d->nspine; i++) free(d->spine[i]);
    free(d->spine);
    free(d->linear);
    free(d->toc);
    free(d);
}

const char *doc_format(const struct doc *d) { return d->format; }
enum doc_kind doc_kind(const struct doc *d) { return d->kind; }
const struct doc_meta *doc_meta(const struct doc *d) { return &d->meta; }
int doc_toc_count(const struct doc *d) { return d->ntoc; }
const struct doc_toc *doc_toc_at(const struct doc *d, int i) { return i >= 0 && i < d->ntoc ? &d->toc[i] : NULL; }
int doc_spine_count(const struct doc *d) { return d->nspine; }
const char *doc_spine_href(const struct doc *d, int i) { return i >= 0 && i < d->nspine ? d->spine[i] : NULL; }
bool doc_spine_linear(const struct doc *d, int i) { return i >= 0 && i < d->nspine ? d->linear[i] : false; }
const char *doc_cover_href(const struct doc *d) { return d->cover[0] ? d->cover : NULL; }
size_t doc_item_size(struct doc *d, const char *href) { return d->ops->item_size ? d->ops->item_size(d, href) : 0; }

void *doc_read(struct doc *d, const char *href, size_t *len)
{
    size_t l = 0;
    if (!len) len = &l;
    *len = 0;
    return d->ops->read ? d->ops->read(d, href, len) : NULL;
}

int doc_page_count(struct doc *d) { return d->ops->page_count ? d->ops->page_count(d) : 0; }
bool doc_page_size(struct doc *d, int i, float *w, float *h)
{
    return d->ops->page_size ? d->ops->page_size(d, i, w, h) : false;
}
struct gfx_image *doc_render(struct doc *d, int i, float scale, char *err, size_t errlen)
{
    char e[8];
    if (!err) { err = e; errlen = sizeof(e); }
    if (!d->ops->render) { ksnprintf(err, errlen, "not a paged document"); return NULL; }
    if (i < 0 || i >= doc_page_count(d)) { ksnprintf(err, errlen, "no page %d", i + 1); return NULL; }
    if (scale <= 0 || scale > 16) { ksnprintf(err, errlen, "bad scale"); return NULL; }
    return d->ops->render(d, i, scale, err, errlen);
}
char *doc_page_text(struct doc *d, int i) { return d->ops->page_text ? d->ops->page_text(d, i) : NULL; }

struct gfx_image *doc_cover(struct doc *d, int max_w, int max_h)
{
    struct gfx_image *full = NULL;
    if (d->kind == DOC_FIXED) {
        float w, h;
        if (doc_page_count(d) > 0 && doc_page_size(d, 0, &w, &h) && w > 0 && h > 0) {
            float s = (float)max_w / w < (float)max_h / h ? (float)max_w / w : (float)max_h / h;
            full = doc_render(d, 0, s, NULL, 0);
        }
    } else if (d->cover[0]) {
        size_t len;
        void *data = doc_read(d, d->cover, &len);
        if (data) {
            full = gfx_image_decode(data, len, NULL, 0);
            free(data);
        }
    }
    if (!full) return NULL;
    if (full->w <= max_w && full->h <= max_h) return full;
    struct gfx_image *fit = gfx_image_fit(full, max_w, max_h);
    gfx_image_free(full);
    return fit;
}

/* ------------------------------------------------------------ helpers for engines */

void doc_set(char *dst, size_t n, const char *src)
{
    if (!n) return;
    size_t l = src ? strlen(src) : 0;
    if (l >= n) {                       /* do not cut a UTF-8 sequence in half */
        l = n - 1;
        while (l > 0 && ((unsigned char)src[l] & 0xC0) == 0x80) l--;
    }
    memmove(dst, src ? src : "", l);
    dst[l] = 0;
}

void doc_add_spine(struct doc *d, const char *href, bool linear)
{
    if (d->nspine == d->spine_cap) {
        int nc = d->spine_cap ? d->spine_cap * 2 : 32;
        char **ns = realloc(d->spine, (size_t)nc * sizeof(*ns));
        bool *nl = ns ? realloc(d->linear, (size_t)nc * sizeof(*nl)) : NULL;
        if (!ns || !nl) { if (ns) d->spine = ns; return; }
        d->spine = ns; d->linear = nl; d->spine_cap = nc;
    }
    d->spine[d->nspine] = strdup(href);
    if (!d->spine[d->nspine]) return;
    d->linear[d->nspine] = linear;
    d->nspine++;
}

void doc_add_toc(struct doc *d, const char *title, const char *href, int page, int level)
{
    if (d->ntoc == d->toc_cap) {
        int nc = d->toc_cap ? d->toc_cap * 2 : 32;
        struct doc_toc *nt = realloc(d->toc, (size_t)nc * sizeof(*nt));
        if (!nt) return;
        d->toc = nt; d->toc_cap = nc;
    }
    struct doc_toc *t = &d->toc[d->ntoc++];
    memset(t, 0, sizeof(*t));
    /* collapse whitespace in titles */
    char *o = t->title, *end = t->title + sizeof(t->title) - 1;
    bool sp = true;
    for (const char *s = title ? title : ""; *s && o < end; s++) {
        bool ws = *s == ' ' || *s == '\n' || *s == '\r' || *s == '\t';
        if (ws) { if (!sp) *o++ = ' '; sp = true; }
        else { *o++ = *s; sp = false; }
    }
    while (o > t->title && o[-1] == ' ') o--;
    *o = 0;
    doc_set(t->href, sizeof(t->href), href ? href : "");
    t->page = page;
    t->level = level;
}

void doc_resolve(char *out, size_t n, const char *base, const char *rel)
{
    char tmp[512];
    if (rel[0] == '/') {
        doc_set(tmp, sizeof(tmp), rel + 1);
    } else {
        const char *slash = base ? strrchr(base, '/') : NULL;
        if (slash) ksnprintf(tmp, sizeof(tmp), "%.*s/%s", (int)(slash - base), base, rel);
        else doc_set(tmp, sizeof(tmp), rel);
    }
    /* URL-decode and normalise "." / ".." segments; keep a #fragment as is. */
    char dec[512], *o = dec;
    const char *frag = strchr(tmp, '#');
    for (const char *s = tmp; *s && o < dec + sizeof(dec) - 1; s++) {
        if (frag && s >= frag) { *o++ = *s; continue; }
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
    char *segs[64];
    int ns = 0;
    char *save = NULL, *frag2 = strchr(dec, '#');
    char fragbuf[192] = "";
    if (frag2) { doc_set(fragbuf, sizeof(fragbuf), frag2); *frag2 = 0; }
    for (char *t = strtok_r(dec, "/", &save); t && ns < 64; t = strtok_r(NULL, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (ns) ns--; continue; }
        segs[ns++] = t;
    }
    size_t l = 0;
    out[0] = 0;
    for (int i = 0; i < ns; i++) {
        int w = ksnprintf(out + l, n - l, "%s%s", i ? "/" : "", segs[i]);
        if (w < 0 || (size_t)w >= n - l) break;
        l += (size_t)w;
    }
    if (fragbuf[0] && l + strlen(fragbuf) < n) strcat(out, fragbuf);
}

bool doc_is_image_name(const char *n)
{
    static const char *const ie[] = { ".jpg", ".jpeg", ".png", ".gif", ".bmp", ".pgm", ".jfif", NULL };
    const char *b = strrchr(n, '/');
    b = b ? b + 1 : n;
    if (b[0] == '.' || !strncmp(n, "__MACOSX", 8)) return false;
    for (int i = 0; ie[i]; i++) if (ends_with(n, ie[i])) return true;
    return false;
}

void *doc_read_file(const char *path, size_t *len, size_t max)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long l = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (l < 0 || (size_t)l > max) { fclose(fp); return NULL; }
    char *b = malloc((size_t)l + 1);
    if (b && fread(b, 1, (size_t)l, fp) != (size_t)l) { free(b); b = NULL; }
    fclose(fp);
    if (b) { b[l] = 0; if (len) *len = (size_t)l; }
    return b;
}

/* ------------------------------------------------------------ natural sort */

int doc_natcmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            const char *ea = a, *eb = b;
            while (isdigit((unsigned char)*ea)) ea++;
            while (isdigit((unsigned char)*eb)) eb++;
            if (ea - a != eb - b) return (int)(ea - a) - (int)(eb - b);
            int c = strncmp(a, b, (size_t)(ea - a));
            if (c) return c;
            a = ea; b = eb;
            continue;
        }
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

/* ------------------------------------------------------------ string buffer */

static bool sb_grow(struct sbuf *b, size_t need)
{
    if (b->oom) return false;
    if (b->len + need + 1 <= b->cap) return true;
    size_t nc = b->cap ? b->cap * 2 : 4096;
    while (nc < b->len + need + 1) nc *= 2;
    char *ns = realloc(b->s, nc);
    if (!ns) { b->oom = true; return false; }
    b->s = ns; b->cap = nc;
    return true;
}
void sb_add(struct sbuf *b, const char *s, size_t n)
{
    if (!sb_grow(b, n)) return;
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
void sb_adds(struct sbuf *b, const char *s) { sb_add(b, s, strlen(s)); }
void sb_addc(struct sbuf *b, char c) { sb_add(b, &c, 1); }
void sb_printf(struct sbuf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) sb_add(b, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1);
}
void sb_esc(struct sbuf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '<') sb_adds(b, "&lt;");
        else if (c == '>') sb_adds(b, "&gt;");
        else if (c == '&') sb_adds(b, "&amp;");
        else sb_addc(b, c);
    }
}
char *sb_finish(struct sbuf *b, size_t *len)
{
    if (b->oom) { free(b->s); b->s = NULL; if (len) *len = 0; return NULL; }
    if (!b->s) { b->s = calloc(1, 1); b->len = 0; }
    if (len) *len = b->len;
    char *s = b->s;
    b->s = NULL;
    b->len = b->cap = 0;
    return s;
}

/* ------------------------------------------------------------ UTF-8 */

void put_utf8(char **o, char *end, uint32_t c)
{
    char *p = *o;
    if (c < 0x80) { if (p < end) *p++ = (char)c; }
    else if (c < 0x800) { if (p + 1 < end) { *p++ = (char)(0xC0 | c >> 6); *p++ = (char)(0x80 | (c & 0x3F)); } }
    else if (c < 0x10000) {
        if (p + 2 < end) { *p++ = (char)(0xE0 | c >> 12); *p++ = (char)(0x80 | ((c >> 6) & 0x3F));
                           *p++ = (char)(0x80 | (c & 0x3F)); }
    } else if (c < 0x110000) {
        if (p + 3 < end) { *p++ = (char)(0xF0 | c >> 18); *p++ = (char)(0x80 | ((c >> 12) & 0x3F));
                           *p++ = (char)(0x80 | ((c >> 6) & 0x3F)); *p++ = (char)(0x80 | (c & 0x3F)); }
    }
    *o = p;
}

static bool valid_utf8(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned c = s[i];
        int k;
        if (c < 0x80) k = 0;
        else if ((c & 0xE0) == 0xC0) k = 1;
        else if ((c & 0xF0) == 0xE0) k = 2;
        else if ((c & 0xF8) == 0xF0) k = 3;
        else return false;
        if (i + (size_t)k >= n && k) return false;
        for (int j = 1; j <= k; j++)
            if ((s[i + (size_t)j] & 0xC0) != 0x80) return false;
        i += (size_t)k + 1;
    }
    return true;
}

static const uint16_t cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,
    0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
    0x0153, 0x9D, 0x017E, 0x0178,
};

char *doc_to_utf8(const char *s, size_t n, size_t *outlen)
{
    const unsigned char *u = (const unsigned char *)s;
    if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) { u += 3; n -= 3; }
    if (n >= 2 && ((u[0] == 0xFF && u[1] == 0xFE) || (u[0] == 0xFE && u[1] == 0xFF))) {   /* UTF-16 */
        bool le = u[0] == 0xFF;
        char *out = malloc(n * 2 + 1), *o = out, *end = out + n * 2;
        if (!out) return NULL;
        for (size_t i = 2; i + 1 < n; i += 2) {
            uint32_t c = le ? (uint32_t)(u[i] | u[i + 1] << 8) : (uint32_t)(u[i] << 8 | u[i + 1]);
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                uint32_t c2 = le ? (uint32_t)(u[i + 2] | u[i + 3] << 8) : (uint32_t)(u[i + 2] << 8 | u[i + 3]);
                c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                i += 2;
            }
            put_utf8(&o, end, c);
        }
        *o = 0;
        if (outlen) *outlen = (size_t)(o - out);
        return out;
    }
    if (valid_utf8(u, n)) {
        char *out = malloc(n + 1);
        if (!out) return NULL;
        memcpy(out, u, n);
        out[n] = 0;
        if (outlen) *outlen = n;
        return out;
    }
    char *out = malloc(n * 3 + 1), *o = out, *end = out + n * 3;
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0x80 && c < 0xA0) c = cp1252[c - 0x80];
        put_utf8(&o, end, c);
    }
    *o = 0;
    if (outlen) *outlen = (size_t)(o - out);
    return out;
}

/* ------------------------------------------------------------ XML */

static const struct { const char *name; uint16_t cp; } entities[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "shy", 0xAD }, { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 }, { "lsquo", 0x2018 },
    { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "sbquo", 0x201A }, { "bdquo", 0x201E },
    { "laquo", 0xAB }, { "raquo", 0xBB }, { "lsaquo", 0x2039 }, { "rsaquo", 0x203A }, { "bull", 0x2022 },
    { "middot", 0xB7 }, { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "deg", 0xB0 },
    { "times", 0xD7 }, { "divide", 0xF7 }, { "plusmn", 0xB1 }, { "frac12", 0xBD }, { "frac14", 0xBC },
    { "frac34", 0xBE }, { "sup1", 0xB9 }, { "sup2", 0xB2 }, { "sup3", 0xB3 }, { "sect", 0xA7 }, { "para", 0xB6 },
    { "dagger", 0x2020 }, { "Dagger", 0x2021 }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "euro", 0x20AC },
    { "pound", 0xA3 }, { "yen", 0xA5 }, { "cent", 0xA2 }, { "iexcl", 0xA1 }, { "iquest", 0xBF },
    { "thinsp", 0x2009 }, { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "zwnj", 0x200C }, { "zwj", 0x200D },
    { "agrave", 0xE0 }, { "aacute", 0xE1 }, { "acirc", 0xE2 }, { "atilde", 0xE3 }, { "auml", 0xE4 },
    { "aring", 0xE5 }, { "aelig", 0xE6 }, { "ccedil", 0xE7 }, { "egrave", 0xE8 }, { "eacute", 0xE9 },
    { "ecirc", 0xEA }, { "euml", 0xEB }, { "igrave", 0xEC }, { "iacute", 0xED }, { "icirc", 0xEE },
    { "iuml", 0xEF }, { "eth", 0xF0 }, { "ntilde", 0xF1 }, { "ograve", 0xF2 }, { "oacute", 0xF3 },
    { "ocirc", 0xF4 }, { "otilde", 0xF5 }, { "ouml", 0xF6 }, { "oslash", 0xF8 }, { "ugrave", 0xF9 },
    { "uacute", 0xFA }, { "ucirc", 0xFB }, { "uuml", 0xFC }, { "yacute", 0xFD }, { "thorn", 0xFE },
    { "yuml", 0xFF }, { "szlig", 0xDF }, { "Agrave", 0xC0 }, { "Aacute", 0xC1 }, { "Acirc", 0xC2 },
    { "Atilde", 0xC3 }, { "Auml", 0xC4 }, { "Aring", 0xC5 }, { "AElig", 0xC6 }, { "Ccedil", 0xC7 },
    { "Egrave", 0xC8 }, { "Eacute", 0xC9 }, { "Ecirc", 0xCA }, { "Euml", 0xCB }, { "Igrave", 0xCC },
    { "Iacute", 0xCD }, { "Icirc", 0xCE }, { "Iuml", 0xCF }, { "ETH", 0xD0 }, { "Ntilde", 0xD1 },
    { "Ograve", 0xD2 }, { "Oacute", 0xD3 }, { "Ocirc", 0xD4 }, { "Otilde", 0xD5 }, { "Ouml", 0xD6 },
    { "Oslash", 0xD8 }, { "Ugrave", 0xD9 }, { "Uacute", 0xDA }, { "Ucirc", 0xDB }, { "Uuml", 0xDC },
    { "Yacute", 0xDD }, { "THORN", 0xDE }, { "oelig", 0x153 }, { "OElig", 0x152 }, { "scaron", 0x161 },
    { "Scaron", 0x160 }, { "Yuml", 0x178 }, { "fnof", 0x192 }, { "circ", 0x2C6 }, { "tilde", 0x2DC },
    { "alpha", 0x3B1 }, { "beta", 0x3B2 }, { "gamma", 0x3B3 }, { "delta", 0x3B4 }, { "pi", 0x3C0 },
    { "mu", 0x3BC }, { "Omega", 0x3A9 }, { "larr", 0x2190 }, { "rarr", 0x2192 }, { "uarr", 0x2191 },
    { "darr", 0x2193 }, { "hearts", 0x2665 }, { "minus", 0x2212 }, { "le", 0x2264 }, { "ge", 0x2265 },
    { "ne", 0x2260 }, { "infin", 0x221E }, { "macr", 0xAF }, { "acute", 0xB4 }, { "cedil", 0xB8 },
    { "ordf", 0xAA }, { "ordm", 0xBA }, { "not", 0xAC }, { "brvbar", 0xA6 }, { "uml", 0xA8 }, { "curren", 0xA4 },
    { "micro", 0xB5 }, { "lrm", 0x200E }, { "rlm", 0x200F },
};

uint32_t xml_entity(const char **sp, const char *end)
{
    const char *s = *sp;
    if (s >= end || *s != '&') return 0;
    const char *semi = s + 1;
    while (semi < end && semi - s < 12 && *semi != ';' && *semi != '&' && *semi != '<' && *semi != ' ') semi++;
    if (semi >= end || *semi != ';') return 0;
    uint32_t c = 0;
    if (s[1] == '#') {
        if (s[2] == 'x' || s[2] == 'X') c = (uint32_t)strtoul(s + 3, NULL, 16);
        else c = (uint32_t)strtoul(s + 2, NULL, 10);
        if (!c || c > 0x10FFFF) c = 0xFFFD;
    } else {
        size_t l = (size_t)(semi - s - 1);
        for (unsigned i = 0; i < ARRAY_SIZE(entities); i++)
            if (strlen(entities[i].name) == l && !strncmp(entities[i].name, s + 1, l)) { c = entities[i].cp; break; }
        if (!c) return 0;
    }
    *sp = semi + 1;
    return c;
}

size_t doc_xml_text(char *dst, size_t n, const char *s, const char *e)
{
    if (!n) return 0;
    char *o = dst, *end = dst + n - 1;
    while (s < e && o < end) {
        if (*s == '&') {
            uint32_t c = xml_entity(&s, e);
            if (c) { put_utf8(&o, end, c); continue; }
        }
        *o++ = *s++;
    }
    *o = 0;
    return (size_t)(o - dst);
}

void xml_init(struct xml *x, const char *s, size_t len) { x->p = s; x->end = s + len; }

int xml_next(struct xml *x, struct xnode *n)
{
    memset(n, 0, sizeof(*n));
    for (;;) {
        const char *p = x->p, *end = x->end;
        if (p >= end) return n->type = X_END;
        if (*p != '<') {
            const char *lt = memchr(p, '<', (size_t)(end - p));
            if (!lt) lt = end;
            n->type = X_TEXT; n->text = p; n->tlen = (size_t)(lt - p);
            x->p = lt;
            return X_TEXT;
        }
        if (end - p >= 4 && !memcmp(p, "<!--", 4)) {
            const char *e = p + 4;
            while (e + 2 < end && memcmp(e, "-->", 3)) e++;
            x->p = e + 2 < end ? e + 3 : end;
            continue;
        }
        if (end - p >= 9 && !memcmp(p, "<![CDATA[", 9)) {
            const char *e = p + 9;
            while (e + 2 < end && memcmp(e, "]]>", 3)) e++;
            n->type = X_TEXT; n->text = p + 9; n->tlen = (size_t)(e - p - 9);
            x->p = e + 2 < end ? e + 3 : end;
            return X_TEXT;
        }
        if (p + 1 < end && (p[1] == '?' || p[1] == '!')) {
            const char *gt = memchr(p, '>', (size_t)(end - p));
            x->p = gt ? gt + 1 : end;
            continue;
        }
        bool close = p + 1 < end && p[1] == '/';
        const char *q = p + (close ? 2 : 1);
        const char *ns = q;
        while (q < end && !isspace((unsigned char)*q) && *q != '>' && *q != '/') q++;
        if (q == ns) {                          /* a stray '<': text */
            n->type = X_TEXT; n->text = p; n->tlen = 1;
            x->p = p + 1;
            return X_TEXT;
        }
        n->name = ns; n->nlen = (size_t)(q - ns);
        const char *as = q;
        char quote = 0;
        while (q < end && (quote || *q != '>')) {
            if (quote) { if (*q == quote) quote = 0; }
            else if (*q == '"' || *q == '\'') quote = *q;
            q++;
        }
        const char *ae = q;
        bool self = ae > as && ae[-1] == '/';
        if (self) ae--;
        n->attrs = as; n->alen = (size_t)(ae - as);
        n->type = close ? X_CLOSE : self ? X_SELF : X_OPEN;
        x->p = q < end ? q + 1 : end;
        return n->type;
    }
}

bool xml_is(const struct xnode *n, const char *local)
{
    const char *nm = n->name;
    size_t l = n->nlen;
    const char *colon = memchr(nm, ':', l);
    if (colon) { l -= (size_t)(colon + 1 - nm); nm = colon + 1; }
    return strlen(local) == l && !strncasecmp(nm, local, l);
}

bool xml_attr(const struct xnode *n, const char *local, char *out, size_t outn)
{
    const char *p = n->attrs, *end = n->attrs + n->alen;
    size_t ll = strlen(local);
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *ks = p;
        while (p < end && *p != '=' && !isspace((unsigned char)*p)) p++;
        const char *ke = p;
        while (p < end && isspace((unsigned char)*p)) p++;
        const char *vs = NULL, *ve = NULL;
        if (p < end && *p == '=') {
            p++;
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                vs = p;
                while (p < end && *p != q) p++;
                ve = p;
                if (p < end) p++;
            } else {
                vs = p;
                while (p < end && !isspace((unsigned char)*p)) p++;
                ve = p;
            }
        }
        if (ke == ks) { p++; continue; }
        const char *kn = ks;
        const char *colon = memchr(ks, ':', (size_t)(ke - ks));
        if (colon) kn = colon + 1;
        if ((size_t)(ke - kn) == ll && !strncasecmp(kn, local, ll)) {
            if (!vs) { if (outn) out[0] = 0; return true; }
            doc_xml_text(out, outn, vs, ve);
            return true;
        }
    }
    return false;
}

void xml_skip(struct xml *x, const struct xnode *open)
{
    if (open->type != X_OPEN) return;
    int depth = 1;
    struct xnode n;
    while (depth > 0 && xml_next(x, &n) != X_END) {
        if (n.type == X_OPEN && n.nlen == open->nlen && !strncasecmp(n.name, open->name, n.nlen)) depth++;
        else if (n.type == X_CLOSE && n.nlen == open->nlen && !strncasecmp(n.name, open->name, n.nlen)) depth--;
    }
}

size_t xml_inner_text(struct xml *x, const struct xnode *open, char *out, size_t outn)
{
    size_t l = 0;
    if (outn) out[0] = 0;
    if (open->type != X_OPEN) return 0;
    int depth = 1;
    struct xnode n;
    while (depth > 0 && xml_next(x, &n) != X_END) {
        if (n.type == X_OPEN && n.nlen == open->nlen && !strncasecmp(n.name, open->name, n.nlen)) depth++;
        else if (n.type == X_CLOSE && n.nlen == open->nlen && !strncasecmp(n.name, open->name, n.nlen)) depth--;
        else if (n.type == X_TEXT && l + 1 < outn)
            l += doc_xml_text(out + l, outn - l, n.text, n.text + n.tlen);
    }
    /* trim */
    char *s = out;
    while (*s && isspace((unsigned char)*s)) s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    l = strlen(out);
    while (l && isspace((unsigned char)out[l - 1])) out[--l] = 0;
    return l;
}
