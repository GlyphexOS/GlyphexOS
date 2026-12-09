/*
 * GlyphexOS web engine: small building blocks - arena allocator, growable
 * buffers, atoms, UTF-8 and legacy charsets, URLs.
 */
#include "web_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------ arena */

struct arena_chunk {
    struct arena_chunk *next;
    size_t used, size;
    char data[];
};

#define CHUNK 65536

void *ar_alloc(struct arena *a, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    struct arena_chunk *c = a->head;
    if (!c || c->used + n > c->size) {
        size_t sz = n > CHUNK / 4 ? n : CHUNK;
        c = malloc(sizeof(*c) + sz);
        if (!c) return NULL;
        c->used = 0;
        c->size = sz;
        if (n > CHUNK / 4 && a->head) {         /* big block: keep filling the current chunk */
            c->next = a->head->next;
            a->head->next = c;
        } else {
            c->next = a->head;
            a->head = c;
        }
        a->total += sz;
    }
    void *p = c->data + c->used;
    c->used += n;
    memset(p, 0, n);
    return p;
}

char *ar_strndup(struct arena *a, const char *s, size_t n)
{
    char *p = ar_alloc(a, n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *ar_strdup(struct arena *a, const char *s) { return ar_strndup(a, s, strlen(s)); }

void ar_free(struct arena *a)
{
    struct arena_chunk *c = a->head;
    while (c) { struct arena_chunk *n = c->next; free(c); c = n; }
    a->head = NULL;
    a->total = 0;
}

/* ------------------------------------------------------------ buffers */

void buf_add(struct buf *b, const void *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}
void buf_adds(struct buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_addc(struct buf *b, char c) { buf_add(b, &c, 1); }
void buf_printf(struct buf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) buf_add(b, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1);
}
void buf_free(struct buf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }
char *buf_cstr(struct buf *b) { if (!b->p) buf_add(b, "", 0); return b->p; }

/* ------------------------------------------------------------ atoms */

static uint32_t hash(const char *s, size_t n, bool lower)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (lower && c >= 'A' && c <= 'Z') c += 32;
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static const char *atom_get(struct atoms *t, const char *s, size_t n, bool lower, bool create)
{
    if (!t->slot) {
        if (!create) return NULL;
        t->cap = 1024;
        t->slot = calloc(t->cap, sizeof(*t->slot));
        if (!t->slot) return NULL;
    }
    if (create && (t->n + 1) * 2 > t->cap) {
        unsigned nc = t->cap * 2;
        const char **ns = calloc(nc, sizeof(*ns));
        if (!ns) return NULL;
        for (unsigned i = 0; i < t->cap; i++) {
            const char *a = t->slot[i];
            if (!a) continue;
            uint32_t h = hash(a, strlen(a), false) & (nc - 1);
            while (ns[h]) h = (h + 1) & (nc - 1);
            ns[h] = a;
        }
        free(t->slot);
        t->slot = ns;
        t->cap = nc;
    }
    char tmp[256];
    if (lower) {
        if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
        for (size_t i = 0; i < n; i++) tmp[i] = (char)tolower((unsigned char)s[i]);
        s = tmp;
    }
    uint32_t h = hash(s, n, false) & (t->cap - 1);
    while (t->slot[h]) {
        const char *a = t->slot[h];
        if (!strncmp(a, s, n) && a[n] == 0) return a;
        h = (h + 1) & (t->cap - 1);
    }
    if (!create) return NULL;
    char *a = ar_strndup(t->ar, s, n);
    if (!a) return NULL;
    t->slot[h] = a;
    t->n++;
    return a;
}

const char *atom(struct atoms *t, const char *s, size_t n) { return atom_get(t, s, n, false, true); }
const char *atom_lower(struct atoms *t, const char *s, size_t n) { return atom_get(t, s, n, true, true); }
const char *atom_find(const struct atoms *t, const char *s, size_t n)
{
    return atom_get((struct atoms *)t, s, n, false, false);
}

/* ------------------------------------------------------------ text */

uint32_t u8_next(const char **ps, const char *end)
{
    const unsigned char *s = (const unsigned char *)*ps;
    if ((const char *)s >= end) return 0;
    uint32_t c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0x80 && c < 0xC0) { *ps = (const char *)s; return 0xFFFD; }
    c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
    for (int i = 0; i < extra; i++) {
        if ((const char *)s >= end || (*s & 0xC0) != 0x80) { *ps = (const char *)s; return 0xFFFD; }
        c = (c << 6) | (*s++ & 0x3F);
    }
    *ps = (const char *)s;
    return c;
}

int u8_put(char *o, uint32_t c)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | ((c >> 6) & 63)); o[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    if (c > 0x10FFFF) c = 0xFFFD;
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | ((c >> 12) & 63));
    o[2] = (char)(0x80 | ((c >> 6) & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}

static const uint16_t cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,
    0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A,
    0x0153, 0x9D, 0x017E, 0x0178,
};

static bool valid_utf8(const char *s, size_t n)
{
    const char *e = s + n;
    int bad = 0, multi = 0;
    while (s < e) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x80) { s++; continue; }
        uint32_t cp = u8_next(&s, e);
        if (cp == 0xFFFD) bad++; else multi++;
    }
    return bad == 0 || bad * 20 < multi;
}

char *charset_to_utf8(const char *cs, const char *s, size_t n, size_t *out_len)
{
    bool u16le = n >= 2 && (unsigned char)s[0] == 0xFF && (unsigned char)s[1] == 0xFE;
    bool u16be = n >= 2 && (unsigned char)s[0] == 0xFE && (unsigned char)s[1] == 0xFF;
    if (u16le || u16be || (cs && (ci_eq(cs, "utf-16") || ci_eq(cs, "utf-16le") || ci_eq(cs, "utf-16be")))) {
        bool be = u16be || (cs && ci_eq(cs, "utf-16be"));
        size_t start = (u16le || u16be) ? 2 : 0;
        char *o = malloc(n / 2 * 3 + 8), *q = o;
        if (!o) return NULL;
        for (size_t i = start; i + 1 < n; i += 2) {
            uint32_t c = be ? ((unsigned char)s[i] << 8 | (unsigned char)s[i + 1])
                            : ((unsigned char)s[i + 1] << 8 | (unsigned char)s[i]);
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                uint32_t d = be ? ((unsigned char)s[i + 2] << 8 | (unsigned char)s[i + 3])
                                : ((unsigned char)s[i + 3] << 8 | (unsigned char)s[i + 2]);
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i += 2;
            }
            q += u8_put(q, c);
        }
        *q = 0;
        *out_len = (size_t)(q - o);
        return o;
    }
    bool legacy = cs && cs[0] && !ci_eq(cs, "utf-8") && !ci_eq(cs, "utf8") && !ci_eq(cs, "us-ascii");
    if (!legacy && valid_utf8(s, n)) return NULL;
    /* windows-1252 is a superset of latin-1 as browsers treat it */
    char *o = malloc(n * 3 + 1), *q = o;
    if (!o) return NULL;
    bool l15 = cs && (ci_eq(cs, "iso-8859-15") || ci_eq(cs, "latin-9"));
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = c;
        if (c >= 0x80 && c < 0xA0) cp = cp1252[c - 0x80];
        if (l15) {
            switch (c) { case 0xA4: cp = 0x20AC; break; case 0xA6: cp = 0x160; break; case 0xA8: cp = 0x161; break;
                         case 0xB4: cp = 0x17D; break; case 0xB8: cp = 0x17E; break; case 0xBC: cp = 0x152; break;
                         case 0xBD: cp = 0x153; break; case 0xBE: cp = 0x178; break; default: break; }
        }
        q += u8_put(q, cp);
    }
    *q = 0;
    *out_len = (size_t)(q - o);
    return o;
}

bool ci_eq(const char *a, const char *b) { return a && b && !strcasecmp(a, b); }
bool ci_eqn(const char *a, const char *b, size_t n) { return !strncasecmp(a, b, n); }
const char *ci_str(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, l)) return h;
    return NULL;
}
char *trim_inplace(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* ------------------------------------------------------------ URLs */

static int default_port(const char *scheme) { return !strcmp(scheme, "https") ? 443 : !strcmp(scheme, "http") ? 80 : 0; }

int url_parse(const char *s, struct url *u)
{
    memset(u, 0, sizeof(*u));
    while (isspace((unsigned char)*s)) s++;
    const char *c = strstr(s, "://");
    const char *colon = strchr(s, ':');
    if (!c || (colon && colon < c)) {
        if (colon && (!strncasecmp(s, "data:", 5) || !strncasecmp(s, "about:", 6) || !strncasecmp(s, "mailto:", 7) ||
                      !strncasecmp(s, "javascript:", 11) || !strncasecmp(s, "tel:", 4))) {
            size_t l = (size_t)(colon - s);
            if (l >= sizeof(u->scheme)) l = sizeof(u->scheme) - 1;
            for (size_t i = 0; i < l; i++) u->scheme[i] = (char)tolower((unsigned char)s[i]);
            snprintf(u->path, sizeof(u->path), "%s", colon + 1);
            return 0;
        }
        return -1;
    }
    size_t sl = (size_t)(c - s);
    if (sl == 0 || sl >= sizeof(u->scheme)) return -1;
    for (size_t i = 0; i < sl; i++) u->scheme[i] = (char)tolower((unsigned char)s[i]);
    const char *h = c + 3;
    const char *he = h;
    while (*he && *he != '/' && *he != '?' && *he != '#') he++;
    /* user:pass@ is dropped */
    const char *at = memchr(h, '@', (size_t)(he - h));
    if (at) h = at + 1;
    const char *pc = NULL;
    if (*h == '[') { const char *rb = memchr(h, ']', (size_t)(he - h)); if (rb && rb + 1 < he && rb[1] == ':') pc = rb + 1; }
    else pc = memchr(h, ':', (size_t)(he - h));
    const char *hostend = pc ? pc : he;
    size_t hl = (size_t)(hostend - h);
    if (hl >= sizeof(u->host)) hl = sizeof(u->host) - 1;
    for (size_t i = 0; i < hl; i++) u->host[i] = (char)tolower((unsigned char)h[i]);
    u->port = pc ? atoi(pc + 1) : default_port(u->scheme);
    if (!u->port) u->port = default_port(u->scheme);
    const char *p = he;
    const char *hash = strchr(p, '#');
    size_t pl = hash ? (size_t)(hash - p) : strlen(p);
    if (pl == 0 || *p != '/') {
        snprintf(u->path, sizeof(u->path), "/%.*s", (int)pl, p);
    } else {
        if (pl >= sizeof(u->path)) pl = sizeof(u->path) - 1;
        memcpy(u->path, p, pl);
        u->path[pl] = 0;
    }
    /* spaces and other unsafe characters typed or found in hrefs */
    char *q = u->path;
    char tmp[sizeof(u->path)];
    size_t k = 0;
    for (; *q && k + 4 < sizeof(tmp); q++) {
        unsigned char ch = (unsigned char)*q;
        if (ch == ' ' || ch == '"' || ch == '<' || ch == '>' || ch < 0x20 || ch >= 0x7F || ch == '\\' ||
            ch == '^' || ch == '`' || ch == '{' || ch == '}' || ch == '|') {
            if (ch == '\\') { tmp[k++] = '/'; continue; }
            k += (size_t)snprintf(tmp + k, 4, "%%%02X", ch);
        } else tmp[k++] = (char)ch;
    }
    tmp[k] = 0;
    memcpy(u->path, tmp, k + 1);
    if (hash) snprintf(u->frag, sizeof(u->frag), "%s", hash + 1);
    return u->host[0] || !strcmp(u->scheme, "file") ? 0 : -1;
}

void url_format(const struct url *u, bool with_frag, char *out, size_t n)
{
    if (!strcmp(u->scheme, "data") || !strcmp(u->scheme, "about") || !strcmp(u->scheme, "mailto")) {
        snprintf(out, n, "%s:%s", u->scheme, u->path);
        return;
    }
    char port[12] = "";
    if (u->port && u->port != default_port(u->scheme)) snprintf(port, sizeof(port), ":%d", u->port);
    snprintf(out, n, "%s://%s%s%s%s%s", u->scheme, u->host, port, u->path, with_frag && u->frag[0] ? "#" : "",
             with_frag ? u->frag : "");
}

/* remove "." and ".." segments */
static void normalize_path(char *p)
{
    char *q = strchr(p, '?');
    char query[2048] = "";
    if (q) { snprintf(query, sizeof(query), "%s", q); *q = 0; }
    char out[2048];
    size_t o = 0;
    const char *s = p;
    while (*s) {
        if (s[0] == '/' && s[1] == '.' && (s[2] == '/' || s[2] == 0)) { s += 2; if (!*s) { out[o++] = '/'; } continue; }
        if (s[0] == '/' && s[1] == '.' && s[2] == '.' && (s[3] == '/' || s[3] == 0)) {
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            s += 3;
            if (!*s) out[o++] = '/';
            continue;
        }
        if (o + 1 < sizeof(out)) out[o++] = *s;
        s++;
        while (*s && *s != '/' && o + 1 < sizeof(out)) out[o++] = *s++;
    }
    if (o == 0) out[o++] = '/';
    out[o] = 0;
    snprintf(p, 2048, "%s%s", out, query);
}

void url_resolve(const char *base, const char *rel, char *out, size_t n)
{
    while (isspace((unsigned char)*rel)) rel++;
    struct url b, u;
    char tmp[2400];
    snprintf(tmp, sizeof(tmp), "%s", rel);
    trim_inplace(tmp);
    rel = tmp;
    if (url_parse(rel, &u) == 0 && u.scheme[0]) { url_format(&u, true, out, n); return; }
    if (url_parse(base, &b) < 0) { snprintf(out, n, "%s", rel); return; }
    if (rel[0] == '/' && rel[1] == '/') {
        snprintf(out, n, "%s:%s", b.scheme, rel);
        if (url_parse(out, &u) == 0) url_format(&u, true, out, n);
        return;
    }
    u = b;
    u.frag[0] = 0;
    const char *h = strchr(rel, '#');
    size_t rl = h ? (size_t)(h - rel) : strlen(rel);
    if (h) snprintf(u.frag, sizeof(u.frag), "%s", h + 1);
    if (rl == 0) {
        /* fragment only: same document */
    } else if (rel[0] == '/') {
        snprintf(u.path, sizeof(u.path), "%.*s", (int)rl, rel);
    } else if (rel[0] == '?') {
        char *q = strchr(u.path, '?');
        if (q) *q = 0;
        size_t pl = strlen(u.path);
        snprintf(u.path + pl, sizeof(u.path) - pl, "%.*s", (int)rl, rel);
    } else {
        char *q = strchr(u.path, '?');
        if (q) *q = 0;
        char *slash = strrchr(u.path, '/');
        if (slash) slash[1] = 0; else strcpy(u.path, "/");
        size_t pl = strlen(u.path);
        snprintf(u.path + pl, sizeof(u.path) - pl, "%.*s", (int)rl, rel);
    }
    normalize_path(u.path);
    char s[2400];
    url_format(&u, true, s, sizeof(s));
    struct url v;                                      /* re-escape */
    if (url_parse(s, &v) == 0) url_format(&v, true, out, n);
    else snprintf(out, n, "%s", s);
}

void url_host(const char *url, char *out, size_t n)
{
    struct url u;
    if (url_parse(url, &u) == 0) snprintf(out, n, "%s", u.host);
    else if (n) out[0] = 0;
}

/* second-level suffixes where the site is one label deeper */
static const char *const two_level[] = { "co.uk", "org.uk", "ac.uk", "gov.uk", "com.au", "net.au", "org.au", "co.nz",
    "co.jp", "ne.jp", "or.jp", "com.br", "com.cn", "com.mx", "co.in", "co.za", "com.tr", "com.ar", "co.kr", "com.sg",
    "github.io", "blogspot.com", "herokuapp.com", "netlify.app", "vercel.app", "pages.dev", "workers.dev",
    "appspot.com", "cloudfront.net", "azurewebsites.net", "wordpress.com", "tumblr.com", NULL };

const char *site_of(const char *host, char *out, size_t n)
{
    const char *p = host + strlen(host);
    int dots = 0;
    const char *last2 = host, *last3 = host;
    while (p > host) {
        p--;
        if (*p == '.') {
            dots++;
            if (dots == 2) last2 = p + 1;
            if (dots == 3) { last3 = p + 1; break; }
        }
    }
    if (dots < 2) { snprintf(out, n, "%s", host); return out; }
    for (int i = 0; two_level[i]; i++)
        if (!strcasecmp(last2, two_level[i])) { snprintf(out, n, "%s", dots >= 3 ? last3 : host); return out; }
    snprintf(out, n, "%s", last2);
    return out;
}

bool same_site(const char *a, const char *b)
{
    char x[256], y[256];
    return !strcasecmp(site_of(a, x, sizeof(x)), site_of(b, y, sizeof(y)));
}

void url_encode(struct buf *b, const char *s, bool form)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') buf_addc(b, (char)c);
        else if (c == ' ' && form) buf_addc(b, '+');
        else buf_printf(b, "%%%02X", c);
    }
}

char *url_decode_dup(const char *s, size_t n)
{
    char *o = malloc(n + 1), *q = o;
    if (!o) return NULL;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            char h[3] = { s[i + 1], s[i + 2], 0 };
            *q++ = (char)strtol(h, NULL, 16);
            i += 2;
        } else *q++ = s[i];
    }
    *q = 0;
    return o;
}
