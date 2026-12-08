/*
 * GlyphexOS - text formats converted to XHTML: plain text, HTML files,
 * FictionBook 2 (FB2, also zipped) and RTF.
 *
 * The converted book is kept in memory as one or more parts ("part1.xhtml",
 * ...) so that a reading manager lays out a few hundred kilobytes at a time.
 */
#define LOG_TAG "text"
#include "doc_internal.h"
#include <glyphex/zip.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PART_TARGET (96 * 1024)     /* split long texts into parts of about this size */
#define MAX_FILE    (48u << 20)

struct bin { char id[96]; char type[32]; char *b64; size_t len; };

struct text {
    char **part;
    size_t *plen;
    int nparts, cap;
    char dir[256];                  /* HTML: directory of the file, for images */
    struct bin *bins;               /* FB2 binaries */
    int nbins;
};

static void add_part(struct doc *d, char *html, size_t len, const char *title)
{
    struct text *t = d->priv;
    if (t->nparts == t->cap) {
        int nc = t->cap ? t->cap * 2 : 8;
        char **np = realloc(t->part, (size_t)nc * sizeof(*np));
        size_t *nl = np ? realloc(t->plen, (size_t)nc * sizeof(*nl)) : NULL;
        if (!np || !nl) { if (np) t->part = np; free(html); return; }
        t->part = np; t->plen = nl; t->cap = nc;
    }
    t->part[t->nparts] = html;
    t->plen[t->nparts] = len;
    t->nparts++;
    char href[32];
    ksnprintf(href, sizeof(href), "part%d.xhtml", t->nparts);
    doc_add_spine(d, href, true);
    if (title && *title) doc_add_toc(d, title, href, -1, 0);
}

static const char HEAD[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title></title></head><body>\n";
static const char TAIL[] = "</body></html>\n";

static void text_close(struct doc *d)
{
    struct text *t = d->priv;
    for (int i = 0; i < t->nparts; i++) free(t->part[i]);
    for (int i = 0; i < t->nbins; i++) free(t->bins[i].b64);
    free(t->part); free(t->plen); free(t->bins);
    free(t);
    d->priv = NULL;
}

static size_t text_item_size(struct doc *d, const char *href)
{
    struct text *t = d->priv;
    int i = !strncmp(href, "part", 4) ? atoi(href + 4) - 1 : -1;
    return i >= 0 && i < t->nparts ? t->plen[i] : 0;
}

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static void *text_read(struct doc *d, const char *href, size_t *len)
{
    struct text *t = d->priv;
    char name[256];
    doc_set(name, sizeof(name), href);
    char *hash = strchr(name, '#');
    if (hash) *hash = 0;
    if (!strncmp(name, "part", 4)) {
        int i = atoi(name + 4) - 1;
        if (i >= 0 && i < t->nparts) {
            char *c = malloc(t->plen[i] + 1);
            if (!c) return NULL;
            memcpy(c, t->part[i], t->plen[i] + 1);
            *len = t->plen[i];
            return c;
        }
    }
    if (!strncmp(name, "bin/", 4)) {                     /* FB2 binary, base64 */
        for (int i = 0; i < t->nbins; i++) {
            if (strcmp(t->bins[i].id, name + 4)) continue;
            const char *s = t->bins[i].b64;
            unsigned char *out = malloc(t->bins[i].len * 3 / 4 + 4), *o = out;
            if (!out) return NULL;
            uint32_t acc = 0;
            int bits = 0;
            for (; *s; s++) {
                int v = b64v((unsigned char)*s);
                if (v < 0) continue;
                acc = acc << 6 | (uint32_t)v;
                bits += 6;
                if (bits >= 8) { bits -= 8; *o++ = (unsigned char)(acc >> bits); }
            }
            *len = (size_t)(o - out);
            *o = 0;
            return out;
        }
        return NULL;
    }
    if (t->dir[0]) {                                     /* HTML: files next to the page */
        char path[512];
        ksnprintf(path, sizeof(path), "%s/%s", t->dir, name);
        return doc_read_file(path, len, 32u << 20);
    }
    return NULL;
}

/* ------------------------------------------------------------ plain text */

static int txt_open(struct doc *d, char *err, size_t errlen)
{
    struct text *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    d->priv = t;
    d->kind = DOC_REFLOW;
    if (d->probe) return 0;
    size_t raw_len;
    char *raw = doc_read_file(d->path, &raw_len, MAX_FILE);
    if (!raw) { ksnprintf(err, errlen, "cannot read the file"); return -1; }
    size_t len;
    char *s = doc_to_utf8(raw, raw_len, &len);
    free(raw);
    if (!s) return -1;
    /* Paragraphs: blank-line separated if the text has blank lines (hard-
     * wrapped files), otherwise one paragraph per line. */
    size_t blank = 0, lines = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n') { lines++; size_t j = i + 1; while (j < len && (s[j] == ' ' || s[j] == '\r' || s[j] == '\t')) j++; if (j < len && s[j] == '\n') blank++; }
    }
    bool by_blank = blank * 4 > lines / 10 && blank > 2;
    struct sbuf b = { 0 };
    sb_adds(&b, HEAD);
    size_t i = 0;
    while (i < len) {
        while (i < len && (s[i] == '\n' || s[i] == '\r')) i++;
        if (i >= len) break;
        size_t start = i, end;
        if (by_blank) {
            for (;;) {
                const char *nl = memchr(s + i, '\n', len - i);
                if (!nl) { i = len; break; }
                i = (size_t)(nl - s) + 1;
                size_t j = i;
                while (j < len && (s[j] == ' ' || s[j] == '\r' || s[j] == '\t')) j++;
                if (j >= len || s[j] == '\n') break;
            }
        } else {
            const char *nl = memchr(s + i, '\n', len - i);
            i = nl ? (size_t)(nl - s) + 1 : len;
        }
        end = i;
        while (end > start && isspace((unsigned char)s[end - 1])) end--;
        size_t lead = start;
        while (lead < end && (s[lead] == ' ' || s[lead] == '\t')) lead++;
        if (lead >= end) continue;
        sb_adds(&b, "<p>");
        for (size_t k = lead; k < end; k++) {
            char c = s[k];
            if (c == '\r') continue;
            if (c == '\n') { sb_addc(&b, ' '); continue; }
            if (c == '<') sb_adds(&b, "&lt;");
            else if (c == '>') sb_adds(&b, "&gt;");
            else if (c == '&') sb_adds(&b, "&amp;");
            else sb_addc(&b, c);
        }
        sb_adds(&b, "</p>\n");
        if (b.len > PART_TARGET) {
            sb_adds(&b, TAIL);
            size_t pl;
            char *part = sb_finish(&b, &pl);
            if (part) add_part(d, part, pl, NULL);
            sb_adds(&b, HEAD);
        }
    }
    free(s);
    sb_adds(&b, TAIL);
    size_t pl;
    char *part = sb_finish(&b, &pl);
    if (part) add_part(d, part, pl, NULL);
    if (!t->nparts) { ksnprintf(err, errlen, "out of memory"); return -1; }
    return 0;
}

const struct doc_ops doc_txt_ops = { .format = "txt", .open = txt_open, .close = text_close, .read = text_read, .item_size = text_item_size };

/* ------------------------------------------------------------ HTML file */

static int html_open(struct doc *d, char *err, size_t errlen)
{
    struct text *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    d->priv = t;
    d->kind = DOC_REFLOW;
    size_t raw_len, len;
    char *raw = doc_read_file(d->path, &raw_len, MAX_FILE);
    if (!raw) { ksnprintf(err, errlen, "cannot read the file"); return -1; }
    char *s = doc_to_utf8(raw, raw_len, &len);
    free(raw);
    if (!s) return -1;
    const char *slash = strrchr(d->path, '/');
    if (slash) ksnprintf(t->dir, sizeof(t->dir), "%.*s", (int)(slash - d->path), d->path);
    /* <title> */
    struct xml x;
    struct xnode n;
    xml_init(&x, s, len);
    while (xml_next(&x, &n) != X_END) {
        if (n.type == X_OPEN && xml_is(&n, "title")) { xml_inner_text(&x, &n, d->meta.title, sizeof(d->meta.title)); break; }
        if (n.type == X_OPEN && xml_is(&n, "body")) break;
    }
    add_part(d, s, len, NULL);
    return 0;
}

const struct doc_ops doc_html_ops = { .format = "html", .open = html_open, .close = text_close, .read = text_read, .item_size = text_item_size };

/* ------------------------------------------------------------ FB2 */

struct fb2 { struct sbuf b; int depth; int title_depth; struct doc *d; char section_title[128]; bool in_title; };

static void fb2_flush_part(struct doc *d, struct sbuf *b, const char *title)
{
    if (b->len <= sizeof(HEAD)) return;
    sb_adds(b, TAIL);
    size_t pl;
    char *part = sb_finish(b, &pl);
    if (part) add_part(d, part, pl, title);
    sb_adds(b, HEAD);
}

static int fb2_parse(struct doc *d, const char *s, size_t len, char *err, size_t errlen)
{
    struct text *t = d->priv;
    struct xml x;
    struct xnode n;
    xml_init(&x, s, len);
    struct sbuf b = { 0 };
    sb_adds(&b, HEAD);
    int section_depth = 0, body = 0;
    bool in_desc = false, in_title_info = false;
    char pending_title[128] = "";
    char attr[160], buf[256];
    while (xml_next(&x, &n) != X_END) {
        if (n.type == X_OPEN && xml_is(&n, "description")) in_desc = true;
        else if (n.type == X_CLOSE && xml_is(&n, "description")) in_desc = false;
        if (in_desc) {
            struct doc_meta *m = &d->meta;
            if (n.type == X_OPEN && xml_is(&n, "title-info")) in_title_info = true;
            else if (n.type == X_CLOSE && xml_is(&n, "title-info")) in_title_info = false;
            if (!in_title_info) continue;
            if (n.type == X_OPEN && xml_is(&n, "book-title")) xml_inner_text(&x, &n, m->title, sizeof(m->title));
            else if (n.type == X_OPEN && xml_is(&n, "lang")) xml_inner_text(&x, &n, m->language, sizeof(m->language));
            else if (n.type == X_OPEN && xml_is(&n, "author") && !m->author[0]) {
                char first[64] = "", middle[64] = "", last[64] = "";
                struct xnode c;
                while (xml_next(&x, &c) != X_END && !(c.type == X_CLOSE && xml_is(&c, "author"))) {
                    if (c.type != X_OPEN) continue;
                    if (xml_is(&c, "first-name")) xml_inner_text(&x, &c, first, sizeof(first));
                    else if (xml_is(&c, "middle-name")) xml_inner_text(&x, &c, middle, sizeof(middle));
                    else if (xml_is(&c, "last-name")) xml_inner_text(&x, &c, last, sizeof(last));
                }
                ksnprintf(m->author, sizeof(m->author), "%s%s%s%s%s", first, first[0] ? " " : "", middle,
                          middle[0] ? " " : "", last);
            } else if ((n.type == X_OPEN || n.type == X_SELF) && xml_is(&n, "sequence") && !m->series[0]) {
                if (xml_attr(&n, "name", m->series, sizeof(m->series)))
                    xml_attr(&n, "number", m->series_index, sizeof(m->series_index));
            } else if ((n.type == X_OPEN || n.type == X_SELF) && xml_is(&n, "image") && !d->cover[0]) {
                if (xml_attr(&n, "href", attr, sizeof(attr)) && attr[0] == '#')
                    ksnprintf(d->cover, sizeof(d->cover), "bin/%s", attr + 1);
            } else if (n.type == X_OPEN && xml_is(&n, "annotation")) {
                xml_inner_text(&x, &n, m->description, sizeof(m->description));
            }
            continue;
        }
        if (xml_is(&n, "body")) {
            if (n.type == X_OPEN) {
                body++;
                if (xml_attr(&n, "name", attr, sizeof(attr)) && !strcasecmp(attr, "notes")) {
                    fb2_flush_part(d, &b, pending_title);
                    doc_set(pending_title, sizeof(pending_title), "Notes");
                }
            }
            continue;
        }
        if (xml_is(&n, "binary") && n.type == X_OPEN) {
            struct bin bn = { 0 };
            xml_attr(&n, "id", bn.id, sizeof(bn.id));
            xml_attr(&n, "content-type", bn.type, sizeof(bn.type));
            struct xnode tx;
            const char *start = x.p;
            xml_skip(&x, &n);
            const char *stop = x.p;
            (void)tx;
            size_t l = (size_t)(stop - start);
            bn.b64 = malloc(l + 1);
            if (bn.b64) {
                memcpy(bn.b64, start, l);
                bn.b64[l] = 0;
                char *lt = strstr(bn.b64, "</");
                if (lt) *lt = 0;
                bn.len = strlen(bn.b64);
                struct bin *nb = realloc(t->bins, sizeof(*nb) * (size_t)(t->nbins + 1));
                if (nb) { t->bins = nb; t->bins[t->nbins++] = bn; }
                else free(bn.b64);
            }
            continue;
        }
        if (!body) continue;
        if (xml_is(&n, "section")) {
            if (n.type == X_OPEN) {
                section_depth++;
                if (section_depth == 1 && b.len > PART_TARGET / 4) fb2_flush_part(d, &b, pending_title), pending_title[0] = 0;
                sb_adds(&b, "<div class=\"section\">");
            } else if (n.type == X_CLOSE) {
                section_depth--;
                sb_adds(&b, "</div>\n");
            }
            continue;
        }
        if (xml_is(&n, "title") && n.type == X_OPEN) {
            int h = section_depth <= 1 ? 2 : section_depth == 2 ? 3 : 4;
            /* title text for the TOC, then re-parse it as paragraphs */
            const char *start = x.p;
            struct xml sub = x;
            xml_inner_text(&sub, &n, buf, sizeof(buf));
            if (section_depth <= 1 && !pending_title[0]) doc_set(pending_title, sizeof(pending_title), buf);
            else if (section_depth <= 2) {
                /* sub-chapter: add to TOC pointing at the current part (next part number) */
                char href[32];
                ksnprintf(href, sizeof(href), "part%d.xhtml", t->nparts + 1);
                if (section_depth == 2 && buf[0]) doc_add_toc(d, buf, href, -1, 1);
            }
            (void)start;
            sb_printf(&b, "<h%d>", h);
            struct xnode c;
            bool firstp = true;
            while (xml_next(&x, &c) != X_END && !(c.type == X_CLOSE && xml_is(&c, "title"))) {
                if (c.type == X_OPEN && xml_is(&c, "p")) { if (!firstp) sb_adds(&b, "<br/>"); firstp = false; }
                else if (c.type == X_TEXT) sb_add(&b, c.text, c.tlen);
            }
            sb_printf(&b, "</h%d>\n", h);
            continue;
        }
        /* element mapping */
        static const struct { const char *fb, *html, *cls; } map[] = {
            { "p", "p", NULL }, { "emphasis", "em", NULL }, { "strong", "strong", NULL },
            { "strikethrough", "s", NULL }, { "sub", "sub", NULL }, { "sup", "sup", NULL },
            { "code", "code", NULL }, { "epigraph", "blockquote", "epigraph" }, { "cite", "blockquote", NULL },
            { "poem", "div", "poem" }, { "stanza", "div", "stanza" }, { "v", "p", "verse" },
            { "text-author", "p", "author" }, { "subtitle", "h5", NULL }, { "table", "table", NULL },
            { "tr", "tr", NULL }, { "td", "td", NULL }, { "th", "th", NULL },
        };
        if (n.type == X_TEXT) { sb_add(&b, n.text, n.tlen); continue; }
        if (xml_is(&n, "empty-line")) { sb_adds(&b, "<p class=\"empty\">&#160;</p>"); continue; }
        if (xml_is(&n, "image") && (n.type == X_OPEN || n.type == X_SELF)) {
            if (xml_attr(&n, "href", attr, sizeof(attr)) && attr[0] == '#') {
                sb_adds(&b, "<div class=\"image\"><img src=\"bin/");
                sb_esc(&b, attr + 1, strlen(attr + 1));
                sb_adds(&b, "\"/></div>");
            }
            continue;
        }
        if (xml_is(&n, "a")) {
            if (n.type == X_OPEN) {
                char type[16] = "";
                xml_attr(&n, "type", type, sizeof(type));
                if (xml_attr(&n, "href", attr, sizeof(attr))) {
                    sb_adds(&b, "<a href=\"");
                    sb_esc(&b, attr, strlen(attr));
                    sb_adds(&b, !strcmp(type, "note") ? "\" class=\"noteref\">" : "\">");
                } else sb_adds(&b, "<a>");
            } else if (n.type == X_CLOSE) sb_adds(&b, "</a>");
            continue;
        }
        for (unsigned k = 0; k < sizeof(map) / sizeof(map[0]); k++) {
            if (!xml_is(&n, map[k].fb)) continue;
            if (n.type == X_OPEN) {
                char id[96];
                sb_printf(&b, "<%s", map[k].html);
                if (map[k].cls) sb_printf(&b, " class=\"%s\"", map[k].cls);
                if (xml_attr(&n, "id", id, sizeof(id))) { sb_adds(&b, " id=\""); sb_esc(&b, id, strlen(id)); sb_adds(&b, "\""); }
                sb_adds(&b, ">");
            } else if (n.type == X_CLOSE) {
                sb_printf(&b, "</%s>", map[k].html);
                if (!strcmp(map[k].html, "p") || !strcmp(map[k].html, "div")) sb_addc(&b, '\n');
            }
            break;
        }
    }
    fb2_flush_part(d, &b, pending_title);
    free(sb_finish(&b, NULL));
    if (!t->nparts) { ksnprintf(err, errlen, "no text in the FB2 file"); return -1; }
    /* Links to "#id" must point at the part holding that id. */
    for (int i = 0; i < t->nparts; i++) {
        struct sbuf o = { 0 };
        const char *p = t->part[i];
        const char *h;
        bool changed = false;
        while ((h = strstr(p, "href=\"#")) != NULL) {
            sb_add(&o, p, (size_t)(h - p));
            const char *idb = h + 7, *ide = strchr(idb, '"');
            if (!ide) break;
            char needle[128];
            ksnprintf(needle, sizeof(needle), "id=\"%.*s\"", (int)(ide - idb), idb);
            int target = -1;
            for (int k = 0; k < t->nparts && target < 0; k++) if (strstr(t->part[k], needle)) target = k;
            if (target >= 0) sb_printf(&o, "href=\"part%d.xhtml#%.*s\"", target + 1, (int)(ide - idb), idb);
            else sb_add(&o, h, (size_t)(ide - h + 1));
            p = ide + 1;
            changed = true;
        }
        if (changed) {
            sb_adds(&o, p);
            size_t nl;
            char *ns = sb_finish(&o, &nl);
            if (ns) { free(t->part[i]); t->part[i] = ns; t->plen[i] = nl; }
        } else {
            free(sb_finish(&o, NULL));
        }
    }
    return 0;
}

static int fb2_open(struct doc *d, char *err, size_t errlen)
{
    struct text *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    d->priv = t;
    d->kind = DOC_REFLOW;
    size_t raw_len = 0;
    char *raw = NULL;
    size_t l = strlen(d->path);
    if (l > 4 && !strcasecmp(d->path + l - 4, ".zip")) {
        struct zip *z = zip_open(d->path, err, errlen);
        if (!z) return -1;
        for (int i = 0; i < zip_count(z) && !raw; i++) {
            const char *nm = zip_name(z, i);
            size_t nl = strlen(nm);
            if (nl > 4 && !strcasecmp(nm + nl - 4, ".fb2")) raw = zip_read(z, i, &raw_len);
        }
        zip_close(z);
    } else {
        raw = doc_read_file(d->path, &raw_len, MAX_FILE);
    }
    if (!raw) { ksnprintf(err, errlen, "cannot read the FB2 book"); return -1; }
    size_t len;
    char *s = doc_to_utf8(raw, raw_len, &len);
    free(raw);
    if (!s) return -1;
    int r = fb2_parse(d, s, len, err, errlen);
    free(s);
    return r;
}

const struct doc_ops doc_fb2_ops = { .format = "fb2", .open = fb2_open, .close = text_close, .read = text_read, .item_size = text_item_size };

/* ------------------------------------------------------------ RTF */

static int rtf_open(struct doc *d, char *err, size_t errlen)
{
    struct text *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    d->priv = t;
    d->kind = DOC_REFLOW;
    size_t len;
    char *s = doc_read_file(d->path, &len, MAX_FILE);
    if (!s) { ksnprintf(err, errlen, "cannot read the file"); return -1; }
    if (strncmp(s, "{\\rtf", 5)) { free(s); ksnprintf(err, errlen, "not an RTF file"); return -1; }
    struct sbuf b = { 0 };
    sb_adds(&b, HEAD);
    sb_adds(&b, "<p>");
    /* group state: 'skip' destinations, bold/italic */
    struct { bool skip, b, i; int uc; } st[64];
    int sp = 0;
    st[0].skip = false; st[0].b = st[0].i = false; st[0].uc = 1;
    bool open_b = false, open_i = false;
    int skip_chars = 0;
    char *infodst = NULL;
    size_t info_n = 0;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '{') { if (sp < 63) { st[sp + 1] = st[sp]; sp++; } continue; }
        if (c == '}') {
            if (sp > 0) sp--;
            infodst = NULL;
            goto style;
        }
        if (c == '\\') {
            char nc = i + 1 < len ? s[i + 1] : 0;
            if (nc == '\'' && i + 3 < len) {
                char h[3] = { s[i + 2], s[i + 3], 0 };
                i += 3;
                if (skip_chars > 0) { skip_chars--; continue; }
                if (st[sp].skip) continue;
                uint32_t cp = (uint32_t)strtoul(h, NULL, 16);
                static const uint16_t w[32] = { 0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030,
                    0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                    0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178 };
                if (cp >= 0x80 && cp < 0xA0) cp = w[cp - 0x80];
                char u[8], *o = u;
                put_utf8(&o, u + sizeof(u), cp);
                if (infodst) { if (info_n + (size_t)(o - u) < 150) { memcpy(infodst + info_n, u, (size_t)(o - u)); info_n += (size_t)(o - u); infodst[info_n] = 0; } }
                else sb_add(&b, u, (size_t)(o - u));
                continue;
            }
            if (nc == '\\' || nc == '{' || nc == '}') {
                i++;
                if (!st[sp].skip) { if (infodst) { if (info_n < 150) { infodst[info_n++] = nc; infodst[info_n] = 0; } } else sb_esc(&b, &nc, 1); }
                continue;
            }
            if (nc == '*') { st[sp].skip = true; i++; continue; }
            if (nc == '~') { i++; if (!st[sp].skip) sb_adds(&b, "&#160;"); continue; }
            if (nc == '-') { i++; continue; }
            if (nc == '\n' || nc == '\r') { i++; if (!st[sp].skip) sb_adds(&b, "</p>\n<p>"); continue; }
            /* control word */
            size_t k = i + 1;
            char word[32];
            int wl = 0;
            while (k < len && isalpha((unsigned char)s[k]) && wl < 31) word[wl++] = s[k++];
            word[wl] = 0;
            bool has_num = false;
            long num = 0;
            int sign = 1;
            if (k < len && s[k] == '-') { sign = -1; k++; }
            while (k < len && isdigit((unsigned char)s[k])) { num = num * 10 + (s[k] - '0'); k++; has_num = true; }
            num *= sign;
            if (k < len && s[k] == ' ') k++;
            i = k - 1;
            if (!strcmp(word, "fonttbl") || !strcmp(word, "colortbl") || !strcmp(word, "stylesheet") ||
                !strcmp(word, "pict") || !strcmp(word, "header") || !strcmp(word, "footer") ||
                !strcmp(word, "listtable") || !strcmp(word, "listoverridetable") || !strcmp(word, "rsidtbl") ||
                !strcmp(word, "generator") || !strcmp(word, "xmlnstbl") || !strcmp(word, "themedata") ||
                !strcmp(word, "datastore") || !strcmp(word, "latentstyles") || !strcmp(word, "fldinst")) {
                st[sp].skip = true;
            } else if (!strcmp(word, "info")) {
                st[sp].skip = true;
            } else if ((!strcmp(word, "title") || !strcmp(word, "author")) && sp > 0) {
                infodst = !strcmp(word, "title") ? d->meta.title : d->meta.author;
                info_n = 0;
                st[sp].skip = false;
            } else if (st[sp].skip) {
                continue;
            } else if (!strcmp(word, "par")) {
                if (open_i) { sb_adds(&b, "</em>"); open_i = false; }
                if (open_b) { sb_adds(&b, "</strong>"); open_b = false; }
                sb_adds(&b, "</p>\n<p>");
            } else if (!strcmp(word, "line")) sb_adds(&b, "<br/>");
            else if (!strcmp(word, "tab")) sb_adds(&b, "&#160;&#160;&#160;&#160;");
            else if (!strcmp(word, "b")) st[sp].b = !has_num || num != 0;
            else if (!strcmp(word, "i")) st[sp].i = !has_num || num != 0;
            else if (!strcmp(word, "plain")) st[sp].b = st[sp].i = false;
            else if (!strcmp(word, "uc")) st[sp].uc = (int)num;
            else if (!strcmp(word, "u") && has_num) {
                char u[8], *o = u;
                put_utf8(&o, u + sizeof(u), (uint32_t)(num < 0 ? num + 65536 : num));
                sb_add(&b, u, (size_t)(o - u));
                skip_chars = st[sp].uc;
            } else if (!strcmp(word, "emdash")) sb_adds(&b, "\xe2\x80\x94");
            else if (!strcmp(word, "endash")) sb_adds(&b, "\xe2\x80\x93");
            else if (!strcmp(word, "lquote")) sb_adds(&b, "\xe2\x80\x98");
            else if (!strcmp(word, "rquote")) sb_adds(&b, "\xe2\x80\x99");
            else if (!strcmp(word, "ldblquote")) sb_adds(&b, "\xe2\x80\x9c");
            else if (!strcmp(word, "rdblquote")) sb_adds(&b, "\xe2\x80\x9d");
            else if (!strcmp(word, "bullet")) sb_adds(&b, "\xe2\x80\xa2");
            else if (!strcmp(word, "page")) sb_adds(&b, "</p>\n<p>");
            goto style;
        }
        if (c == '\r' || c == '\n') continue;
        if (skip_chars > 0) { skip_chars--; continue; }
        if (st[sp].skip && !infodst) continue;
        if (infodst) { if (info_n < 150) { infodst[info_n++] = c; infodst[info_n] = 0; } continue; }
        sb_esc(&b, &c, 1);
        continue;
style:
        if (!st[sp].skip) {
            if (open_i && !st[sp].i) { sb_adds(&b, "</em>"); open_i = false; }
            if (open_b && !st[sp].b) { sb_adds(&b, "</strong>"); open_b = false; }
            if (!open_b && st[sp].b) { sb_adds(&b, "<strong>"); open_b = true; }
            if (!open_i && st[sp].i) { sb_adds(&b, "<em>"); open_i = true; }
        }
        if (b.len > PART_TARGET && s[i] != '\\') { /* split at paragraph ends only */ }
    }
    free(s);
    if (open_i) sb_adds(&b, "</em>");
    if (open_b) sb_adds(&b, "</strong>");
    sb_adds(&b, "</p>");
    sb_adds(&b, TAIL);
    size_t pl;
    char *part = sb_finish(&b, &pl);
    if (!part) { ksnprintf(err, errlen, "out of memory"); return -1; }
    add_part(d, part, pl, NULL);
    return 0;
}

const struct doc_ops doc_rtf_ops = { .format = "rtf", .open = rtf_open, .close = text_close, .read = text_read, .item_size = text_item_size };
