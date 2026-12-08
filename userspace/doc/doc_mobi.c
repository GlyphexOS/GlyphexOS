/*
 * GlyphexOS - Mobipocket / Kindle engine (.mobi, .prc, .azw, .azw3).
 *
 * PalmDB container -> record 0 (PalmDOC + MOBI headers, EXTH metadata) ->
 * text records decompressed (none, PalmDOC LZ77 or HUFF/CDIC) after removing
 * the per-record trailing entries. The MOBI 6 markup is old HTML: links use
 * byte offsets ("filepos"), images record numbers ("recindex"). They are
 * rewritten to normal anchors and "img/N" hrefs, and the book is split into
 * chapters at <mbp:pagebreak/>. The table of contents comes from the book's
 * own TOC page (guide reference type="toc").
 *
 * KF8 (AZW3): files that also contain a MOBI 6 version use it. Pure KF8 files
 * are read from their main text flow with "kindle:embed" images; skeleton
 * reassembly is approximated (fragments follow their skeleton), which keeps
 * the text in reading order. DRM-protected books cannot be opened.
 */
#define LOG_TAG "mobi"
#include "doc_internal.h"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_BOOK (64u << 20)

struct mobi {
    uint8_t *file;
    size_t len;
    uint32_t *roff;            /* record offsets */
    int nrec;
    int rec0;                  /* record of the header in use (0, or the KF8 boundary) */
    int first_image;
    char **part;
    size_t *plen;
    int nparts;
};

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static const uint8_t *rec(struct mobi *m, int i, size_t *len)
{
    if (i < 0 || i >= m->nrec) return NULL;
    uint32_t s = m->roff[i], e = i + 1 < m->nrec ? m->roff[i + 1] : (uint32_t)m->len;
    if (s > m->len || e > m->len || e < s) return NULL;
    *len = e - s;
    return m->file + s;
}

/* ------------------------------------------------------------ decompression */

static size_t palmdoc(const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o < cap;) {
        unsigned c = in[i++];
        if (c >= 1 && c <= 8) {
            while (c-- && i < n && o < cap) out[o++] = in[i++];
        } else if (c < 0x80) {
            out[o++] = (uint8_t)c;
        } else if (c >= 0xC0) {
            out[o++] = ' ';
            if (o < cap) out[o++] = (uint8_t)(c ^ 0x80);
        } else if (i < n) {
            unsigned v = ((c << 8) | in[i++]) & 0x3FFF;
            size_t dist = v >> 3, len = (v & 7) + 3;
            if (dist == 0 || dist > o) continue;
            while (len-- && o < cap) { out[o] = out[o - dist]; o++; }
        }
    }
    return o;
}

struct huff {
    uint32_t dict1[256];
    uint64_t mincode[33], maxcode[33];
    struct { const uint8_t *p; uint16_t len; bool done; uint8_t *own; } *phr;
    int nphr;
};

static int huff_load(struct mobi *m, int first, int count, struct huff *h)
{
    size_t len;
    const uint8_t *r = rec(m, first, &len);
    if (!r || len < 24 || memcmp(r, "HUFF\0\0\0\x18", 8)) return -1;
    uint32_t off1 = be32(r + 8), off2 = be32(r + 12);
    if (off1 + 1024 > len || off2 + 256 > len) return -1;
    for (int i = 0; i < 256; i++) h->dict1[i] = be32(r + off1 + 4 * i);
    h->mincode[0] = h->maxcode[0] = 0;
    for (int cl = 1; cl <= 32; cl++) {
        uint64_t mn = be32(r + off2 + 8 * (cl - 1)), mx = be32(r + off2 + 8 * (cl - 1) + 4);
        h->mincode[cl] = mn << (32 - cl);
        h->maxcode[cl] = ((mx + 1) << (32 - cl)) - 1;
    }
    int cap = 0;
    for (int k = 1; k < count; k++) {
        const uint8_t *c = rec(m, first + k, &len);
        if (!c || len < 16 || memcmp(c, "CDIC\0\0\0\x10", 8)) return -1;
        uint32_t phrases = be32(c + 8), bits = be32(c + 12);
        int n = (int)((1u << bits) < phrases - (uint32_t)h->nphr ? (1u << bits) : phrases - (uint32_t)h->nphr);
        if (h->nphr + n > cap) {
            cap = h->nphr + n + 256;
            void *np = realloc(h->phr, sizeof(*h->phr) * (size_t)cap);
            if (!np) return -1;
            h->phr = np;
        }
        for (int i = 0; i < n; i++) {
            if (16 + 2 * (size_t)i + 2 > len) return -1;
            uint32_t off = be16(c + 16 + 2 * i);
            if (16 + off + 2 > len) return -1;
            uint16_t bl = be16(c + 16 + off);
            h->phr[h->nphr].p = c + 18 + off;
            h->phr[h->nphr].len = bl & 0x7FFF;
            h->phr[h->nphr].done = (bl & 0x8000) != 0;
            h->phr[h->nphr].own = NULL;
            if (18 + off + (bl & 0x7FFF) > len) h->phr[h->nphr].len = 0;
            h->nphr++;
        }
    }
    return 0;
}

static size_t huff_unpack(struct huff *h, const uint8_t *data, size_t n, uint8_t *out, size_t cap, int depth)
{
    if (depth > 32) return 0;
    uint8_t *buf = malloc(n + 8);
    if (!buf) return 0;
    memcpy(buf, data, n);
    memset(buf + n, 0, 8);
    long bitsleft = (long)n * 8;
    size_t pos = 0, o = 0;
#define BE64(p) ((uint64_t)be32(p) << 32 | be32((p) + 4))
    uint64_t x = BE64(buf);
    int bit = 32;
    for (;;) {
        if (bit <= 0) {
            pos += 4;
            if (pos + 8 > n + 8) break;
            x = BE64(buf + pos);
            bit += 32;
        }
        uint32_t code = (uint32_t)(x >> bit);
        uint32_t v = h->dict1[code >> 24];
        int cl = (int)(v & 0x1F);
        uint64_t maxcode = ((uint64_t)((v >> 8) + 1) << (32 - cl)) - 1;
        if (!cl) break;
        if (!(v & 0x80)) {
            while (cl < 32 && code < h->mincode[cl]) cl++;
            maxcode = h->maxcode[cl];
        }
        bit -= cl;
        bitsleft -= cl;
        if (bitsleft < 0) break;
        uint32_t r = (uint32_t)((maxcode - code) >> (32 - cl));
        if ((int)r >= h->nphr) break;
        if (!h->phr[r].done) {
            uint8_t *tmp = malloc(65536);
            if (!tmp) break;
            size_t tl = huff_unpack(h, h->phr[r].p, h->phr[r].len, tmp, 65536, depth + 1);
            uint8_t *own = malloc(tl ? tl : 1);
            if (own) memcpy(own, tmp, tl);
            free(tmp);
            h->phr[r].own = own;
            h->phr[r].p = own;
            h->phr[r].len = (uint16_t)(tl > 0xFFFF ? 0xFFFF : tl);
            h->phr[r].done = true;
        }
        size_t l = h->phr[r].len;
        if (o + l > cap) l = cap - o;
        memcpy(out + o, h->phr[r].p, l);
        o += l;
        if (o >= cap) break;
    }
#undef BE64
    free(buf);
    return o;
}

static size_t trailing(const uint8_t *d, size_t size, uint16_t flags)
{
    size_t num = 0;
    for (uint16_t f = flags >> 1; f; f >>= 1) {
        if (!(f & 1)) continue;
        size_t psize = size - num, result = 0;
        int bitpos = 0;
        while (psize > 0) {
            uint8_t v = d[psize - 1];
            result |= (size_t)(v & 0x7F) << bitpos;
            bitpos += 7;
            psize--;
            if ((v & 0x80) || bitpos >= 28) break;
        }
        num += result;
        if (num > size) return size;
    }
    if ((flags & 1) && num < size) num += (d[size - num - 1] & 3) + 1;
    return num > size ? size : num;
}

/* ------------------------------------------------------------ HTML rewriting */

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static long attr_num(const char *p, const char *end, const char *name)
{
    size_t l = strlen(name);
    for (; p + l < end; p++) {
        if (strncasecmp(p, name, l)) continue;
        const char *q = p + l;
        while (q < end && (*q == ' ' || *q == '=' || *q == '"' || *q == '\'')) q++;
        if (q < end && isdigit((unsigned char)*q)) return strtol(q, NULL, 10);
    }
    return -1;
}

static void add_part(struct mobi *m, char *s, size_t l)
{
    char **np = realloc(m->part, sizeof(char *) * (size_t)(m->nparts + 1));
    size_t *nl = np ? realloc(m->plen, sizeof(size_t) * (size_t)(m->nparts + 1)) : NULL;
    if (!np || !nl) { if (np) m->part = np; free(s); return; }
    m->part = np; m->plen = nl;
    m->part[m->nparts] = s;
    m->plen[m->nparts] = l;
    m->nparts++;
}

static const char HEAD[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html><head><title></title></head><body>\n";

static int build_mobi6(struct doc *d, struct mobi *m, uint8_t *text, size_t tl, bool utf8)
{
    /* 1. every filepos target */
    uint32_t *tg = NULL;
    size_t ntg = 0, tgcap = 0;
    long toc_pos = -1;
    for (size_t i = 0; i + 8 < tl; i++) {
        if ((text[i] != 'f' && text[i] != 'F') || strncasecmp((char *)text + i, "filepos", 7)) continue;
        long v = attr_num((char *)text + i, (char *)text + (i + 30 < tl ? i + 30 : tl), "filepos");
        if (v < 0 || (size_t)v >= tl) continue;
        if (ntg == tgcap) {
            tgcap = tgcap ? tgcap * 2 : 256;
            uint32_t *nt = realloc(tg, tgcap * sizeof(*nt));
            if (!nt) break;
            tg = nt;
        }
        tg[ntg++] = (uint32_t)v;
        /* guide: <reference type="toc" ... filepos=N> */
        if (toc_pos < 0) {
            size_t b = i;
            while (b > 0 && text[b] != '<' && i - b < 200) b--;
            if (!strncasecmp((char *)text + b, "<reference", 10)) {
                const char *e = memchr(text + b, '>', tl - b);
                if (e) {
                    char tag[256];
                    ksnprintf(tag, sizeof(tag), "%.*s", (int)((const uint8_t *)e - text - b), (char *)text + b);
                    for (char *c = tag; *c; c++) *c = (char)tolower((unsigned char)*c);
                    if (strstr(tag, "type=\"toc\"") || strstr(tag, "type=toc")) toc_pos = v;
                }
            }
        }
    }
    if (ntg) qsort(tg, ntg, sizeof(*tg), cmp_u32);

    /* 2. split points: <mbp:pagebreak, at least ~24 KB apart */
    size_t *cuts = NULL, ncuts = 0;
    size_t last = 0;
    for (size_t i = 0; i + 14 < tl; i++) {
        if (text[i] == '<' && !strncasecmp((char *)text + i, "<mbp:pagebreak", 14) && i - last > 24 * 1024) {
            size_t *nc = realloc(cuts, sizeof(*cuts) * (ncuts + 1));
            if (!nc) break;
            cuts = nc;
            cuts[ncuts++] = i;
            last = i;
        }
    }
    /* 3. rewrite into parts */
    size_t ti = 0, ci = 0;
    struct sbuf b = { 0 };
    sb_adds(&b, HEAD);
    int part_no = 1;
    int *anchor_part = ntg ? calloc(ntg, sizeof(int)) : NULL;
    bool in_tag = false;
    for (size_t i = 0; i <= tl; i++) {
        while (ti < ntg && tg[ti] <= i) {
            if (ti == 0 || tg[ti] != tg[ti - 1]) {
                if (!in_tag || tg[ti] < i) sb_printf(&b, "<a id=\"fp%lu\"></a>", (unsigned long)tg[ti]);
                if (anchor_part) anchor_part[ti] = part_no;
            } else if (anchor_part) anchor_part[ti] = part_no;
            ti++;
        }
        if (i == tl) break;
        if (ci < ncuts && cuts[ci] == i) {
            ci++;
            sb_adds(&b, "</body></html>\n");
            size_t pl;
            char *p = sb_finish(&b, &pl);
            if (p) add_part(m, p, pl);
            sb_adds(&b, HEAD);
            part_no++;
        }
        uint8_t c = text[i];
        if (c == '<') {
            in_tag = true;
            /* rewrite attributes in this tag */
            const uint8_t *e = memchr(text + i, '>', tl - i);
            size_t te = e ? (size_t)(e - text) : tl - 1;
            long fp = attr_num((char *)text + i, (char *)text + te, "filepos");
            long ri = attr_num((char *)text + i, (char *)text + te, "recindex");
            if (!strncasecmp((char *)text + i, "<img", 4) && ri > 0) {
                sb_printf(&b, "<img src=\"img/%ld\"/>", ri);
                i = te;
                in_tag = false;
                continue;
            }
            if (fp >= 0 && !strncasecmp((char *)text + i, "<a", 2)) {
                sb_printf(&b, "<a href=\"#fp%ld\">", fp);
                i = te;
                in_tag = false;
                continue;
            }
        } else if (c == '>') {
            in_tag = false;
        }
        sb_addc(&b, (char)c);
    }
    sb_adds(&b, "</body></html>\n");
    size_t pl;
    char *p = sb_finish(&b, &pl);
    if (p) add_part(m, p, pl);
    free(cuts);

    /* 4. links "#fpN" -> "partK.xhtml#fpN"; encoding -> UTF-8 */
    for (int k = 0; k < m->nparts; k++) {
        struct sbuf o = { 0 };
        const char *s = m->part[k], *h;
        while ((h = strstr(s, "href=\"#fp")) != NULL) {
            sb_add(&o, s, (size_t)(h - s));
            unsigned long v = strtoul(h + 9, NULL, 10);
            int part = 1;
            uint32_t key = (uint32_t)v;
            uint32_t *f = ntg ? bsearch(&key, tg, ntg, sizeof(*tg), cmp_u32) : NULL;
            if (f && anchor_part) part = anchor_part[f - tg];
            sb_printf(&o, "href=\"part%d.xhtml#fp%lu\"", part, v);
            s = strchr(h + 9, '"');
            s = s ? s + 1 : h + 9;
        }
        sb_adds(&o, s);
        size_t nl;
        char *ns = sb_finish(&o, &nl);
        if (!ns) continue;
        if (!utf8) {
            size_t ul;
            char *u = doc_to_utf8(ns, nl, &ul);
            if (u) { free(ns); ns = u; nl = ul; }
        }
        free(m->part[k]);
        m->part[k] = ns;
        m->plen[k] = nl;
        char href[24];
        ksnprintf(href, sizeof(href), "part%d.xhtml", k + 1);
        doc_add_spine(d, href, true);
    }

    /* 5. TOC from the book's TOC page */
    if (toc_pos >= 0) {
        size_t end = (size_t)toc_pos + 64 * 1024 < tl ? (size_t)toc_pos + 64 * 1024 : tl;
        for (size_t i = (size_t)toc_pos; i < end; i++) {
            if (i > (size_t)toc_pos + 64 && text[i] == '<' && !strncasecmp((char *)text + i, "<mbp:pagebreak", 14)) break;
            if (text[i] != '<' || strncasecmp((char *)text + i, "<a ", 3)) continue;
            const uint8_t *e = memchr(text + i, '>', tl - i);
            if (!e) break;
            long fp = attr_num((char *)text + i, (const char *)e, "filepos");
            const char *close = NULL;
            for (const uint8_t *q = e; q + 4 < text + tl; q++)
                if (!strncasecmp((const char *)q, "</a", 3)) { close = (const char *)q; break; }
            if (fp < 0 || !close) continue;
            /* inner text without tags */
            char raw[256], title[256];
            size_t rl = 0;
            bool tag = false;
            for (const char *q = (const char *)e + 1; q < close && rl + 1 < sizeof(raw); q++) {
                if (*q == '<') tag = true;
                else if (*q == '>') tag = false;
                else if (!tag) raw[rl++] = *q == '\n' || *q == '\r' ? ' ' : *q;
            }
            raw[rl] = 0;
            doc_xml_text(title, sizeof(title), raw, raw + rl);
            if (!utf8) {
                size_t ul;
                char *u = doc_to_utf8(title, strlen(title), &ul);
                if (u) { doc_set(title, sizeof(title), u); free(u); }
            }
            uint32_t key = (uint32_t)fp;
            uint32_t *f = ntg ? bsearch(&key, tg, ntg, sizeof(*tg), cmp_u32) : NULL;
            int part = f && anchor_part ? anchor_part[f - tg] : 1;
            char href[48];
            ksnprintf(href, sizeof(href), "part%d.xhtml#fp%ld", part, fp);
            if (title[0]) doc_add_toc(d, title, href, -1, 0);
            i = (size_t)((const uint8_t *)close - text);
        }
    }
    free(anchor_part);
    free(tg);
    return m->nparts ? 0 : -1;
}

/* KF8: "kindle:embed:XXXX" (base 32) -> img/N; links to kindle:pos are dropped. */
static int build_kf8(struct doc *d, struct mobi *m, uint8_t *text, size_t tl)
{
    struct sbuf b = { 0 };
    for (size_t i = 0; i < tl; i++) {
        if (text[i] == 'k' && i + 13 < tl && !strncmp((char *)text + i, "kindle:embed:", 13)) {
            size_t k = i + 13;
            long v = 0;
            while (k < tl && isalnum(text[k])) {
                int c = toupper(text[k]);
                v = v * 32 + (c >= 'A' ? c - 'A' + 10 : c - '0');
                k++;
            }
            while (k < tl && text[k] != '"' && text[k] != '\'' && text[k] != ')') k++;
            sb_printf(&b, "img/%ld", v);
            i = k - 1;
            continue;
        }
        if (text[i] == 'k' && i + 11 < tl && !strncmp((char *)text + i, "kindle:pos:", 11)) {
            size_t k = i;
            while (k < tl && text[k] != '"' && text[k] != '\'') k++;
            sb_adds(&b, "#");
            i = k - 1;
            continue;
        }
        sb_addc(&b, (char)text[i]);
    }
    size_t l;
    char *s = sb_finish(&b, &l);
    if (!s) return -1;
    /* split at </html> boundaries of the skeletons */
    const char *p = s;
    int k = 0;
    while (*p) {
        const char *e = strstr(p, "</html>");
        size_t pl = e ? (size_t)(e + 7 - p) : strlen(p);
        if (pl > 16) {
            char *part = malloc(pl + 1);
            if (!part) break;
            memcpy(part, p, pl);
            part[pl] = 0;
            add_part(m, part, pl);
            char href[24];
            ksnprintf(href, sizeof(href), "part%d.xhtml", ++k);
            doc_add_spine(d, href, true);
        }
        p += pl;
    }
    free(s);
    return m->nparts ? 0 : -1;
}

/* ------------------------------------------------------------ open */

static int mobi_open(struct doc *d, char *err, size_t errlen)
{
    struct mobi *m = calloc(1, sizeof(*m));
    if (!m) return -1;
    d->priv = m;
    d->kind = DOC_REFLOW;
    m->file = doc_read_file(d->path, &m->len, MAX_BOOK);
    if (!m->file || m->len < 78) { ksnprintf(err, errlen, "cannot read the book"); return -1; }
    if (memcmp(m->file + 60, "BOOKMOBI", 8) && memcmp(m->file + 60, "TEXtREAd", 8)) {
        ksnprintf(err, errlen, "not a Mobipocket/Kindle book (type %.8s)", (char *)m->file + 60);
        return -1;
    }
    m->nrec = be16(m->file + 76);
    m->roff = malloc(sizeof(uint32_t) * (size_t)(m->nrec ? m->nrec : 1));
    if (!m->roff || 78 + (size_t)m->nrec * 8 > m->len) { ksnprintf(err, errlen, "damaged record list"); return -1; }
    for (int i = 0; i < m->nrec; i++) m->roff[i] = be32(m->file + 78 + 8 * i);
    size_t r0l;
    const uint8_t *r0 = rec(m, 0, &r0l);
    if (!r0 || r0l < 16) { ksnprintf(err, errlen, "no header record"); return -1; }
    bool is_mobi = r0l >= 24 && !memcmp(r0 + 16, "MOBI", 4);
    uint16_t compression = be16(r0);
    uint16_t ntext = be16(r0 + 8);
    uint16_t encryption = be16(r0 + 12);
    if (encryption) { ksnprintf(err, errlen, "this book is protected by DRM and cannot be opened"); return -1; }
    uint32_t hl = is_mobi ? be32(r0 + 20) : 0;
    uint32_t encoding = is_mobi ? be32(r0 + 28) : 1252;
    uint32_t version = is_mobi ? be32(r0 + 36) : 0;
    uint16_t extra = is_mobi && hl >= 0xE4 && r0l >= 0xF4 ? be16(r0 + 0xF2) : 0;
    m->first_image = is_mobi && r0l >= 112 ? (int)be32(r0 + 108) : -1;
    struct doc_meta *mt = &d->meta;
    if (is_mobi && r0l >= 92) {
        uint32_t no = be32(r0 + 84), nl = be32(r0 + 88);
        if (no + nl <= r0l && nl < sizeof(mt->title)) {
            char tmp[160];
            doc_set(tmp, sizeof(tmp), "");
            memcpy(tmp, r0 + no, nl);
            tmp[nl] = 0;
            doc_set(mt->title, sizeof(mt->title), tmp);
        }
    }
    int cover_off = -1;
    bool kf8 = version >= 8;
    if (is_mobi && (be32(r0 + 128) & 0x40) && 16 + hl + 12 <= r0l && !memcmp(r0 + 16 + hl, "EXTH", 4)) {
        const uint8_t *x = r0 + 16 + hl;
        uint32_t cnt = be32(x + 8);
        size_t o = 12;
        for (uint32_t i = 0; i < cnt && 16 + hl + o + 8 <= r0l; i++) {
            uint32_t type = be32(x + o), l = be32(x + o + 4);
            if (l < 8 || 16 + hl + o + l > r0l) break;
            const char *v = (const char *)x + o + 8;
            int vl = (int)l - 8;
            char tmp[512];
            ksnprintf(tmp, sizeof(tmp), "%.*s", vl < 511 ? vl : 511, v);
            switch (type) {
            case 100: if (!mt->author[0]) doc_set(mt->author, sizeof(mt->author), tmp); break;
            case 101: doc_set(mt->publisher, sizeof(mt->publisher), tmp); break;
            case 103: doc_set(mt->description, sizeof(mt->description), tmp); break;
            case 104: doc_set(mt->identifier, sizeof(mt->identifier), tmp); break;
            case 106: doc_set(mt->date, sizeof(mt->date), tmp); break;
            case 503: doc_set(mt->title, sizeof(mt->title), tmp); break;
            case 524: doc_set(mt->language, sizeof(mt->language), tmp); break;
            case 201: if (vl >= 4) cover_off = (int)be32((const uint8_t *)v); break;
            case 121: break;               /* KF8 boundary: we prefer the MOBI 6 part at record 0 */
            default: break;
            }
            o += l;
        }
    }
    if (cover_off >= 0 && m->first_image >= 0) ksnprintf(d->cover, sizeof(d->cover), "img/%d", cover_off + 1);

    if (d->probe) return 0;
    /* text */
    uint32_t text_len = be32(r0 + 4);
    if (text_len > MAX_BOOK) text_len = MAX_BOOK;
    uint8_t *text = malloc(text_len + 4096 * 2 + 1);
    if (!text) { ksnprintf(err, errlen, "out of memory"); return -1; }
    size_t tl = 0;
    struct huff h = { 0 };
    if (compression == 17480) {
        uint32_t ho = be32(r0 + 112), hc = be32(r0 + 116);
        if (huff_load(m, (int)ho, (int)hc, &h) < 0) {
            free(text); free(h.phr);
            ksnprintf(err, errlen, "damaged HUFF/CDIC compression tables");
            return -1;
        }
    } else if (compression != 1 && compression != 2) {
        free(text);
        ksnprintf(err, errlen, "unknown compression %u", compression);
        return -1;
    }
    for (int i = 1; i <= ntext && i < m->nrec; i++) {
        size_t rl;
        const uint8_t *r = rec(m, i, &rl);
        if (!r) break;
        rl -= trailing(r, rl, extra);
        size_t room = text_len + 4096 * 2 - tl;
        if (room < 8) break;
        if (compression == 1) { size_t c = rl < room ? rl : room; memcpy(text + tl, r, c); tl += c; }
        else if (compression == 2) tl += palmdoc(r, rl, text + tl, room);
        else tl += huff_unpack(&h, r, rl, text + tl, room, 0);
    }
    for (int i = 0; i < h.nphr; i++) free(h.phr[i].own);
    free(h.phr);
    text[tl] = 0;
    if (tl > text_len) tl = text_len;
    int r = kf8 ? build_kf8(d, m, text, tl) : build_mobi6(d, m, text, tl, encoding == 65001);
    free(text);
    if (r < 0) { ksnprintf(err, errlen, "no readable text in the book"); return -1; }
    if (kf8) LOGI("%s: KF8 book read in simplified mode (%d parts)", d->path, m->nparts);
    return 0;
}

static void mobi_close(struct doc *d)
{
    struct mobi *m = d->priv;
    for (int i = 0; i < m->nparts; i++) free(m->part[i]);
    free(m->part); free(m->plen); free(m->roff); free(m->file);
    free(m);
    d->priv = NULL;
}

static void *mobi_read(struct doc *d, const char *href, size_t *len)
{
    struct mobi *m = d->priv;
    if (!strncmp(href, "part", 4)) {
        int i = atoi(href + 4) - 1;
        if (i < 0 || i >= m->nparts) return NULL;
        char *c = malloc(m->plen[i] + 1);
        if (c) { memcpy(c, m->part[i], m->plen[i] + 1); *len = m->plen[i]; }
        return c;
    }
    if (!strncmp(href, "img/", 4) && m->first_image >= 0) {
        int idx = m->first_image + atoi(href + 4) - 1;
        size_t rl;
        const uint8_t *r = rec(m, idx, &rl);
        if (!r) return NULL;
        void *c = malloc(rl + 1);
        if (c) { memcpy(c, r, rl); ((char *)c)[rl] = 0; *len = rl; }
        return c;
    }
    return NULL;
}

static size_t mobi_item_size(struct doc *d, const char *href)
{
    struct mobi *m = d->priv;
    int i = !strncmp(href, "part", 4) ? atoi(href + 4) - 1 : -1;
    return i >= 0 && i < m->nparts ? m->plen[i] : 0;
}

const struct doc_ops doc_mobi_ops = { .format = "mobi", .open = mobi_open, .close = mobi_close, .read = mobi_read,
                                      .item_size = mobi_item_size };
