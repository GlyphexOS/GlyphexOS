/*
 * GlyphexOS - PDF objects: lexer, parser, cross-reference, streams, filters,
 * standard security handler (RC4 / AES-128). See pdf.h.
 */
#define LOG_TAG "pdf"
#include "pdf.h"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* stb_image's zlib (compiled in userspace/lib/gfx.c) */
char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen,
                                                   int parse_header);

/* ------------------------------------------------------------ arena */

struct chunk { struct chunk *next; size_t used, cap; uint8_t data[]; };
struct arena { struct chunk *head; };

struct arena *arena_new(void) { return calloc(1, sizeof(struct arena)); }

void arena_free(struct arena *a)
{
    if (!a) return;
    for (struct chunk *c = a->head, *n; c; c = n) { n = c->next; free(c); }
    free(a);
}

void *arena_alloc(struct arena *a, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    struct chunk *c = a->head;
    if (!c || c->used + n > c->cap) {
        size_t cap = n > 60000 ? n : 60000;
        c = malloc(sizeof(*c) + cap);
        if (!c) return NULL;
        c->next = a->head; c->used = 0; c->cap = cap;
        a->head = c;
    }
    void *p = c->data + c->used;
    c->used += n;
    memset(p, 0, n);
    return p;
}

pobj *pdf_new(struct arena *a, int type)
{
    pobj *o = arena_alloc(a, sizeof(pobj));
    if (o) o->type = (uint8_t)type;
    return o;
}

/* ------------------------------------------------------------ lexer */

static bool is_ws(int c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }
static bool is_delim(int c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }

static void skip_ws(struct lex *L)
{
    while (L->p < L->end) {
        if (is_ws(*L->p)) L->p++;
        else if (*L->p == '%') { while (L->p < L->end && *L->p != '\n' && *L->p != '\r') L->p++; }
        else break;
    }
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static pobj *str_obj(struct lex *L, int type, const char *s, int n)
{
    pobj *o = pdf_new(L->a, type);
    if (!o) return NULL;
    o->u.str.s = arena_alloc(L->a, (size_t)n + 1);
    if (!o->u.str.s) return NULL;
    memcpy(o->u.str.s, s, (size_t)n);
    o->u.str.s[n] = 0;
    o->u.str.len = n;
    return o;
}

static pobj *parse_literal(struct lex *L)
{
    /* L->p after '(' */
    int depth = 1;
    size_t cap = 256, n = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    while (L->p < L->end && depth > 0) {
        int c = *L->p++;
        if (n + 4 > cap) { cap *= 2; char *nb = realloc(buf, cap); if (!nb) { free(buf); return NULL; } buf = nb; }
        if (c == '\\' && L->p < L->end) {
            c = *L->p++;
            switch (c) {
            case 'n': buf[n++] = '\n'; break;
            case 'r': buf[n++] = '\r'; break;
            case 't': buf[n++] = '\t'; break;
            case 'b': buf[n++] = '\b'; break;
            case 'f': buf[n++] = '\f'; break;
            case '\r': if (L->p < L->end && *L->p == '\n') L->p++; break;
            case '\n': break;
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0';
                    for (int k = 0; k < 2 && L->p < L->end && *L->p >= '0' && *L->p <= '7'; k++) v = v * 8 + (*L->p++ - '0');
                    buf[n++] = (char)v;
                } else buf[n++] = (char)c;
            }
            continue;
        }
        if (c == '(') depth++;
        else if (c == ')') { if (--depth == 0) break; }
        buf[n++] = (char)c;
    }
    pobj *o = str_obj(L, P_STRING, buf, (int)n);
    free(buf);
    return o;
}

static pobj *parse_hex(struct lex *L)
{
    size_t cap = 128, n = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    int hi = -1;
    while (L->p < L->end && *L->p != '>') {
        int v = hexv(*L->p++);
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else {
            if (n + 1 >= cap) { cap *= 2; char *nb = realloc(buf, cap); if (!nb) { free(buf); return NULL; } buf = nb; }
            buf[n++] = (char)(hi << 4 | v);
            hi = -1;
        }
    }
    if (hi >= 0) buf[n++] = (char)(hi << 4);
    if (L->p < L->end) L->p++;
    pobj *o = str_obj(L, P_STRING, buf, (int)n);
    free(buf);
    return o;
}

static pobj *parse_name(struct lex *L)
{
    char buf[256];
    int n = 0;
    while (L->p < L->end && !is_ws(*L->p) && !is_delim(*L->p) && n < 255) {
        int c = *L->p++;
        if (c == '#' && L->p + 1 < L->end && hexv(L->p[0]) >= 0 && hexv(L->p[1]) >= 0) {
            c = hexv(L->p[0]) << 4 | hexv(L->p[1]);
            L->p += 2;
        }
        buf[n++] = (char)c;
    }
    return str_obj(L, P_NAME, buf, n);
}

/* Returns an object, or a P_KEYWORD for operators/keywords, NULL at end.
 * Special keywords returned as objects: "]" ">>" are keywords too. */
static pobj *token(struct lex *L)
{
    skip_ws(L);
    if (L->p >= L->end) return NULL;
    int c = *L->p;
    if (c == '/') { L->p++; return parse_name(L); }
    if (c == '(') { L->p++; return parse_literal(L); }
    if (c == '<') {
        if (L->p + 1 < L->end && L->p[1] == '<') { L->p += 2; return str_obj(L, P_KEYWORD, "<<", 2); }
        L->p++;
        return parse_hex(L);
    }
    if (c == '>' && L->p + 1 < L->end && L->p[1] == '>') { L->p += 2; return str_obj(L, P_KEYWORD, ">>", 2); }
    if (c == '[' || c == ']' || c == '{' || c == '}') { L->p++; return str_obj(L, P_KEYWORD, (const char *)L->p - 1, 1); }
    if (isdigit(c) || c == '-' || c == '+' || c == '.') {
        const uint8_t *s = L->p;
        bool real = false;
        L->p++;
        while (L->p < L->end && (isdigit(*L->p) || *L->p == '.' || *L->p == '-')) { if (*L->p == '.') real = true; L->p++; }
        if (*s == '.') real = true;
        char tmp[40];
        int n = (int)(L->p - s) < 39 ? (int)(L->p - s) : 39;
        memcpy(tmp, s, (size_t)n);
        tmp[n] = 0;
        pobj *o = pdf_new(L->a, real ? P_REAL : P_INT);
        if (!o) return NULL;
        if (real) o->u.r = strtod(tmp, NULL); else o->u.i = strtol(tmp, NULL, 10);
        return o;
    }
    /* keyword */
    const uint8_t *s = L->p;
    while (L->p < L->end && !is_ws(*L->p) && !is_delim(*L->p)) L->p++;
    if (L->p == s) { L->p++; return str_obj(L, P_KEYWORD, (const char *)s, 1); }
    int n = (int)(L->p - s);
    if (n == 4 && !memcmp(s, "true", 4)) { pobj *o = pdf_new(L->a, P_BOOL); if (o) o->u.b = true; return o; }
    if (n == 5 && !memcmp(s, "false", 5)) { pobj *o = pdf_new(L->a, P_BOOL); if (o) o->u.b = false; return o; }
    if (n == 4 && !memcmp(s, "null", 4)) return pdf_new(L->a, P_NULL);
    return str_obj(L, P_KEYWORD, (const char *)s, n);
}

static bool kw(pobj *o, const char *k) { return o && o->type == P_KEYWORD && !strcmp(o->u.str.s, k); }

static pobj *parse_with(struct lex *L, pobj *t, int depth);

static pobj *parse_array(struct lex *L, int depth)
{
    pobj *o = pdf_new(L->a, P_ARRAY);
    if (!o) return NULL;
    int cap = 0;
    for (;;) {
        pobj *t = token(L);
        if (!t || kw(t, "]")) break;
        pobj *v = parse_with(L, t, depth + 1);
        if (!v) continue;
        if (o->u.arr.n == cap) {
            cap = cap ? cap * 2 : 8;
            pobj **nv = arena_alloc(L->a, sizeof(pobj *) * (size_t)cap);
            if (!nv) return o;
            if (o->u.arr.n) memcpy(nv, o->u.arr.v, sizeof(pobj *) * (size_t)o->u.arr.n);
            o->u.arr.v = nv;
        }
        o->u.arr.v[o->u.arr.n++] = v;
    }
    return o;
}

static pobj *parse_dict(struct lex *L, int depth)
{
    pobj *o = pdf_new(L->a, P_DICT);
    if (!o) return NULL;
    int cap = 0;
    for (;;) {
        pobj *k = token(L);
        if (!k || kw(k, ">>")) break;
        if (k->type != P_NAME) continue;
        pobj *t = token(L);
        if (!t || kw(t, ">>")) break;
        pobj *v = parse_with(L, t, depth + 1);
        if (!v) continue;
        if (o->u.dict.n == cap) {
            cap = cap ? cap * 2 : 8;
            char **nk = arena_alloc(L->a, sizeof(char *) * (size_t)cap);
            pobj **nv = arena_alloc(L->a, sizeof(pobj *) * (size_t)cap);
            if (!nk || !nv) return o;
            if (o->u.dict.n) {
                memcpy(nk, o->u.dict.k, sizeof(char *) * (size_t)o->u.dict.n);
                memcpy(nv, o->u.dict.v, sizeof(pobj *) * (size_t)o->u.dict.n);
            }
            o->u.dict.k = nk; o->u.dict.v = nv;
        }
        o->u.dict.k[o->u.dict.n] = k->u.str.s;
        o->u.dict.v[o->u.dict.n] = v;
        o->u.dict.n++;
    }
    return o;
}

static pobj *parse_with(struct lex *L, pobj *t, int depth)
{
    if (!t || depth > 64) return NULL;
    if (kw(t, "[")) return parse_array(L, depth);
    if (kw(t, "<<")) return parse_dict(L, depth);
    if (t->type == P_INT) {
        /* "n g R" reference? */
        const uint8_t *save = L->p;
        pobj *t2 = token(L);
        if (t2 && t2->type == P_INT) {
            const uint8_t *save2 = L->p;
            pobj *t3 = token(L);
            if (kw(t3, "R")) {
                pobj *r = pdf_new(L->a, P_REF);
                if (r) { r->u.ref.num = (int)t->u.i; r->u.ref.gen = (int)t2->u.i; }
                return r;
            }
            (void)save2;
        }
        L->p = save;
    }
    return t;
}

pobj *pdf_parse_obj(struct lex *L)
{
    pobj *t = token(L);
    return t ? parse_with(L, t, 0) : NULL;
}

/* ------------------------------------------------------------ access */

pobj *pdf_dict_raw(pobj *d, const char *key)
{
    if (!d || (d->type != P_DICT && d->type != P_STREAM)) return NULL;
    for (int i = 0; i < d->u.dict.n; i++) if (!strcmp(d->u.dict.k[i], key)) return d->u.dict.v[i];
    return NULL;
}

pobj *pdf_resolve(struct pdf *pdf, pobj *o)
{
    int guard = 0;
    while (o && o->type == P_REF && guard++ < 16) o = pdf_load(pdf, o->u.ref.num);
    return o;
}

pobj *pdf_get(struct pdf *pdf, pobj *dict, const char *key)
{
    return pdf_resolve(pdf, pdf_dict_raw(pdf_resolve(pdf, dict), key));
}

bool pdf_is_name(pobj *o, const char *name) { return o && o->type == P_NAME && !strcmp(o->u.str.s, name); }
double pdf_num(pobj *o, double def) { return !o ? def : o->type == P_INT ? (double)o->u.i : o->type == P_REAL ? o->u.r : def; }
long pdf_int(pobj *o, long def) { return !o ? def : o->type == P_INT ? o->u.i : o->type == P_REAL ? (long)o->u.r : def; }

/* ------------------------------------------------------------ crypto */

static void decrypt_obj_strings(struct pdf *pdf, pobj *o, int num, int gen, int depth);

static void obj_key(struct pdf *pdf, int num, int gen, uint8_t *out, int *outlen)
{
    uint8_t buf[32 + 9];
    memcpy(buf, pdf->key, (size_t)pdf->key_len);
    int n = pdf->key_len;
    buf[n++] = (uint8_t)num; buf[n++] = (uint8_t)(num >> 8); buf[n++] = (uint8_t)(num >> 16);
    buf[n++] = (uint8_t)gen; buf[n++] = (uint8_t)(gen >> 8);
    if (pdf->aes) { memcpy(buf + n, "sAlT", 4); n += 4; }
    uint8_t h[16];
    md5(buf, (size_t)n, h);
    int kl = pdf->key_len + 5 < 16 ? pdf->key_len + 5 : 16;
    memcpy(out, h, (size_t)kl);
    *outlen = kl;
}

static size_t decrypt_data(struct pdf *pdf, int num, int gen, uint8_t *data, size_t len)
{
    if (!pdf->encrypted || !num) return len;
    uint8_t k[16];
    int kl;
    obj_key(pdf, num, gen, k, &kl);
    if (pdf->aes) return len >= 32 ? aes_cbc_decrypt(k, kl, data, len) : 0;
    rc4(k, kl, data, len);
    return len;
}

static void decrypt_obj_strings(struct pdf *pdf, pobj *o, int num, int gen, int depth)
{
    if (!o || depth > 32) return;
    if (o->type == P_STRING) {
        size_t l = decrypt_data(pdf, num, gen, (uint8_t *)o->u.str.s, (size_t)o->u.str.len);
        if (pdf->aes && l <= (size_t)o->u.str.len) {
            memmove(o->u.str.s, o->u.str.s + 16, l);
            o->u.str.len = (int)l;
            o->u.str.s[l] = 0;
        }
    } else if (o->type == P_ARRAY) {
        for (int i = 0; i < o->u.arr.n; i++) decrypt_obj_strings(pdf, o->u.arr.v[i], num, gen, depth + 1);
    } else if (o->type == P_DICT || o->type == P_STREAM) {
        for (int i = 0; i < o->u.dict.n; i++) decrypt_obj_strings(pdf, o->u.dict.v[i], num, gen, depth + 1);
    }
}

/* ------------------------------------------------------------ objects */

static pobj *parse_at(struct pdf *pdf, long off, int expect_num)
{
    if (off < 0 || (size_t)off >= pdf->len) return NULL;
    struct lex L = { pdf->data + off, pdf->data + pdf->len, pdf, pdf->arena };
    pobj *n = token(&L), *g = token(&L), *k = token(&L);
    if (!n || n->type != P_INT || !g || g->type != P_INT || !kw(k, "obj")) return NULL;
    if (expect_num >= 0 && n->u.i != expect_num) return NULL;
    pobj *o = pdf_parse_obj(&L);
    if (!o) return NULL;
    o->num = (int)n->u.i;
    o->gen = (int)g->u.i;
    if (o->type == P_DICT) {
        const uint8_t *save = L.p;
        pobj *t = token(&L);
        if (kw(t, "stream")) {
            if (L.p < L.end && *L.p == '\r') L.p++;
            if (L.p < L.end && *L.p == '\n') L.p++;
            o->type = P_STREAM;
            o->stream_off = (long)(L.p - pdf->data);
            pobj *lenobj = pdf_dict_raw(o, "Length");
            long len = -1;
            if (lenobj && lenobj->type == P_INT) len = lenobj->u.i;
            else if (lenobj && lenobj->type == P_REF && lenobj->u.ref.num != o->num) {
                pobj *lo = pdf_load(pdf, lenobj->u.ref.num);
                if (lo && lo->type == P_INT) len = lo->u.i;
            }
            /* check "endstream" where Length says; else search */
            const uint8_t *e = L.p + (len > 0 ? len : 0);
            bool ok = len >= 0 && e + 9 <= L.end;
            if (ok) {
                const uint8_t *q = e;
                while (q < L.end && is_ws(*q)) q++;
                ok = q + 9 <= L.end && !memcmp(q, "endstream", 9);
            }
            if (!ok) {
                const uint8_t *q = L.p;
                const uint8_t *found = NULL;
                while (q + 9 <= L.end) {
                    q = memchr(q, 'e', (size_t)(L.end - q));
                    if (!q || q + 9 > L.end) break;
                    if (!memcmp(q, "endstream", 9)) { found = q; break; }
                    q++;
                }
                if (found) {
                    while (found > L.p && (found[-1] == '\n' || found[-1] == '\r')) found--;
                    len = (long)(found - L.p);
                } else {
                    len = 0;
                }
            }
            o->stream_len = len;
        } else {
            L.p = save;
        }
    }
    if (pdf->encrypted) decrypt_obj_strings(pdf, o, o->num, o->gen, 0);
    return o;
}

static pobj *load_compressed(struct pdf *pdf, int stm_num, int index, int want)
{
    pobj *stm = pdf_load(pdf, stm_num);
    if (!stm || stm->type != P_STREAM) return NULL;
    size_t len;
    uint8_t *data = pdf_stream(pdf, stm, &len, NULL);
    if (!data) return NULL;
    long n = pdf_int(pdf_get(pdf, stm, "N"), 0), first = pdf_int(pdf_get(pdf, stm, "First"), 0);
    struct lex L = { data, data + len, pdf, pdf->arena };
    pobj *result = NULL;
    long off_found = -1;
    for (long i = 0; i < n; i++) {
        pobj *num = token(&L), *off = token(&L);
        if (!num || !off) break;
        if ((i == index && num->u.i == want) || (num->u.i == want && off_found < 0)) off_found = off->u.i;
        if (i == index && num->u.i == want) break;
    }
    if (off_found >= 0 && first + off_found < (long)len) {
        struct lex L2 = { data + first + off_found, data + len, pdf, pdf->arena };
        result = pdf_parse_obj(&L2);
        if (result) result->num = want;
    }
    free(data);
    return result;
}

pobj *pdf_load(struct pdf *pdf, int num)
{
    if (num <= 0 || num >= pdf->nxref) return NULL;
    if (pdf->cache[num]) return pdf->cache[num];
    if (pdf->depth > 32) return NULL;
    pdf->depth++;
    struct xref_ent *e = &pdf->xref[num];
    pobj *o = NULL;
    if (e->type == 1) o = parse_at(pdf, e->off, num);
    else if (e->type == 2) o = load_compressed(pdf, e->stm, e->gen, num);
    pdf->depth--;
    if (!o) o = pdf_new(pdf->arena, P_NULL);
    pdf->cache[num] = o;
    return o;
}

/* ------------------------------------------------------------ filters */

static uint8_t *flate(const uint8_t *in, size_t n, size_t *out)
{
    int ol = 0;
    char *r = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)in, (int)n, (int)(n * 4 + 1024), &ol, 1);
    if (!r) r = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)in, (int)n, (int)(n * 4 + 1024), &ol, 0);
    if (!r) return NULL;
    *out = (size_t)ol;
    return (uint8_t *)r;
}

static uint8_t *lzw(const uint8_t *in, size_t n, size_t *out, int early)
{
    size_t cap = n * 4 + 1024, o = 0;
    uint8_t *res = malloc(cap);
    struct { uint16_t prefix; uint8_t ch; uint16_t len; } *tab = malloc(sizeof(*tab) * 4096);
    uint8_t *stack = malloc(4096);
    if (!res || !tab || !stack) { free(res); free(tab); free(stack); return NULL; }
    for (int i = 0; i < 256; i++) { tab[i].prefix = 0xFFFF; tab[i].ch = (uint8_t)i; tab[i].len = 1; }
    int next = 258, bits = 9, prev = -1;
    uint32_t acc = 0;
    int nb = 0;
    size_t ip = 0;
    for (;;) {
        while (nb < bits && ip < n) { acc = acc << 8 | in[ip++]; nb += 8; }
        if (nb < bits) break;
        int code = (int)((acc >> (nb - bits)) & ((1u << bits) - 1));
        nb -= bits;
        if (code == 256) { next = 258; bits = 9; prev = -1; continue; }
        if (code == 257) break;
        int c = code;
        uint8_t first;
        if (c < next) {
            int k = 0, x = c;
            while (x != 0xFFFF && k < 4096) { stack[k++] = tab[x].ch; x = tab[x].prefix; }
            first = stack[k - 1];
            if (o + (size_t)k > cap) { cap = cap * 2 + (size_t)k; uint8_t *nr = realloc(res, cap); if (!nr) break; res = nr; }
            while (k) res[o++] = stack[--k];
        } else if (prev >= 0) {
            int k = 0, x = prev;
            while (x != 0xFFFF && k < 4095) { stack[k++] = tab[x].ch; x = tab[x].prefix; }
            first = stack[k - 1];
            if (o + (size_t)k + 1 > cap) { cap = cap * 2 + (size_t)k; uint8_t *nr = realloc(res, cap); if (!nr) break; res = nr; }
            while (k) res[o++] = stack[--k];
            res[o++] = first;
        } else break;
        if (prev >= 0 && next < 4096) {
            tab[next].prefix = (uint16_t)prev;
            tab[next].ch = first;
            tab[next].len = (uint16_t)(tab[prev].len + 1);
            next++;
        }
        prev = code;
        if (next + early >= (1 << bits) && bits < 12) bits++;
    }
    free(tab); free(stack);
    *out = o;
    return res;
}

static uint8_t *ascii85(const uint8_t *in, size_t n, size_t *out)
{
    uint8_t *r = malloc(n + 8), *o = r;
    if (!r) return NULL;
    uint32_t acc = 0;
    int cnt = 0;
    for (size_t i = 0; i < n; i++) {
        int c = in[i];
        if (c == '~') break;
        if (c == 'z' && cnt == 0) { memset(o, 0, 4); o += 4; continue; }
        if (c < '!' || c > 'u') continue;
        acc = acc * 85 + (uint32_t)(c - '!');
        if (++cnt == 5) {
            *o++ = (uint8_t)(acc >> 24); *o++ = (uint8_t)(acc >> 16); *o++ = (uint8_t)(acc >> 8); *o++ = (uint8_t)acc;
            acc = 0; cnt = 0;
        }
    }
    if (cnt > 1) {
        for (int k = cnt; k < 5; k++) acc = acc * 85 + 84;
        for (int k = 0; k < cnt - 1; k++) *o++ = (uint8_t)(acc >> (24 - 8 * k));
    }
    *out = (size_t)(o - r);
    return r;
}

static uint8_t *asciihex(const uint8_t *in, size_t n, size_t *out)
{
    uint8_t *r = malloc(n / 2 + 2), *o = r;
    if (!r) return NULL;
    int hi = -1;
    for (size_t i = 0; i < n && in[i] != '>'; i++) {
        int v = hexv(in[i]);
        if (v < 0) continue;
        if (hi < 0) hi = v; else { *o++ = (uint8_t)(hi << 4 | v); hi = -1; }
    }
    if (hi >= 0) *o++ = (uint8_t)(hi << 4);
    *out = (size_t)(o - r);
    return r;
}

static uint8_t *runlength(const uint8_t *in, size_t n, size_t *out)
{
    size_t cap = n * 2 + 256, o = 0;
    uint8_t *r = malloc(cap);
    if (!r) return NULL;
    for (size_t i = 0; i < n;) {
        int len = in[i++];
        if (len == 128) break;
        size_t need = len < 128 ? (size_t)len + 1 : (size_t)(257 - len);
        if (o + need > cap) { cap = cap * 2 + need; uint8_t *nr = realloc(r, cap); if (!nr) break; r = nr; }
        if (len < 128) { for (int k = 0; k <= len && i < n; k++) r[o++] = in[i++]; }
        else if (i < n) { memset(r + o, in[i++], need); o += need; }
    }
    *out = o;
    return r;
}

static uint8_t *predict(uint8_t *data, size_t *len, pobj *parms, struct pdf *pdf)
{
    long pred = pdf_int(pdf_get(pdf, parms, "Predictor"), 1);
    if (pred < 2) return data;
    long colors = pdf_int(pdf_get(pdf, parms, "Colors"), 1), bpc = pdf_int(pdf_get(pdf, parms, "BitsPerComponent"), 8);
    long cols = pdf_int(pdf_get(pdf, parms, "Columns"), 1);
    size_t bpp = (size_t)((colors * bpc + 7) / 8), row = (size_t)((colors * bpc * cols + 7) / 8);
    if (!row) return data;
    if (pred == 2) {                         /* TIFF, 8-bit only */
        if (bpc == 8)
            for (size_t r = 0; r + row <= *len; r += row)
                for (size_t i = bpp; i < row; i++) data[r + i] = (uint8_t)(data[r + i] + data[r + i - bpp]);
        return data;
    }
    size_t rows = *len / (row + 1);
    uint8_t *out = malloc(rows * row + 1), *prev = calloc(row, 1);
    if (!out || !prev) { free(out); free(prev); return data; }
    for (size_t r = 0; r < rows; r++) {
        const uint8_t *in = data + r * (row + 1);
        int f = in[0];
        uint8_t *cur = out + r * row;
        for (size_t i = 0; i < row; i++) {
            int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0, x = in[i + 1];
            int v;
            switch (f) {
            case 1: v = x + a; break;
            case 2: v = x + b; break;
            case 3: v = x + (a + b) / 2; break;
            case 4: { int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                      v = x + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c); break; }
            default: v = x;
            }
            cur[i] = (uint8_t)v;
        }
        memcpy(prev, cur, row);
    }
    free(prev);
    free(data);
    *len = rows * row;
    return out;
}

uint8_t *pdf_stream(struct pdf *pdf, pobj *stm, size_t *len, const char **codec)
{
    if (codec) *codec = NULL;
    stm = pdf_resolve(pdf, stm);
    if (!stm || stm->type != P_STREAM || stm->stream_off < 0) return NULL;
    size_t n = (size_t)stm->stream_len;
    if ((size_t)stm->stream_off + n > pdf->len) n = pdf->len - (size_t)stm->stream_off;
    uint8_t *data = malloc(n + 1);
    if (!data) return NULL;
    memcpy(data, pdf->data + stm->stream_off, n);
    n = decrypt_data(pdf, stm->num, stm->gen, data, n);
    if (pdf->encrypted && pdf->aes && stm->num) memmove(data, data + 16, n);
    pobj *filters = pdf_get(pdf, stm, "Filter"), *parms = pdf_get(pdf, stm, "DecodeParms");
    if (!parms) parms = pdf_get(pdf, stm, "DP");
    int nf = filters ? (filters->type == P_ARRAY ? filters->u.arr.n : 1) : 0;
    for (int i = 0; i < nf; i++) {
        pobj *f = filters->type == P_ARRAY ? pdf_resolve(pdf, filters->u.arr.v[i]) : filters;
        pobj *p = parms && parms->type == P_ARRAY ? (i < parms->u.arr.n ? pdf_resolve(pdf, parms->u.arr.v[i]) : NULL) : parms;
        if (!f || f->type != P_NAME) break;
        const char *fn = f->u.str.s;
        uint8_t *nd = NULL;
        size_t nl = 0;
        if (!strcmp(fn, "FlateDecode") || !strcmp(fn, "Fl")) { nd = flate(data, n, &nl); if (nd) nd = predict(nd, &nl, p, pdf); }
        else if (!strcmp(fn, "LZWDecode") || !strcmp(fn, "LZW")) {
            nd = lzw(data, n, &nl, (int)pdf_int(pdf_get(pdf, p, "EarlyChange"), 1));
            if (nd) nd = predict(nd, &nl, p, pdf);
        }
        else if (!strcmp(fn, "ASCII85Decode") || !strcmp(fn, "A85")) nd = ascii85(data, n, &nl);
        else if (!strcmp(fn, "ASCIIHexDecode") || !strcmp(fn, "AHx")) nd = asciihex(data, n, &nl);
        else if (!strcmp(fn, "RunLengthDecode") || !strcmp(fn, "RL")) nd = runlength(data, n, &nl);
        else if (!strcmp(fn, "CCITTFaxDecode") || !strcmp(fn, "CCF")) {
            pobj *bi = pdf_get(pdf, p, "BlackIs1"), *ea = pdf_get(pdf, p, "EncodedByteAlign"), *eo = pdf_get(pdf, p, "EndOfLine");
            long rows = pdf_int(pdf_get(pdf, p, "Rows"), 0);
            if (!rows) rows = pdf_int(pdf_get(pdf, stm, "Height"), 0);
            nd = ccitt_decode(data, n, (int)pdf_int(pdf_get(pdf, p, "K"), 0), (int)pdf_int(pdf_get(pdf, p, "Columns"), 1728),
                              (int)rows, bi && bi->type == P_BOOL && bi->u.b, ea && ea->type == P_BOOL && ea->u.b,
                              eo && eo->type == P_BOOL && eo->u.b, &nl);
        }
        else if (!strcmp(fn, "Crypt")) continue;
        else {                                       /* image codecs: leave encoded */
            if (codec) *codec = fn;
            break;
        }
        free(data);
        if (!nd) return NULL;
        data = nd;
        n = nl;
    }
    data = realloc(data, n + 1) ?: data;
    data[n] = 0;
    *len = n;
    return data;
}

/* ------------------------------------------------------------ cross-reference */

static void xref_grow(struct pdf *pdf, int size)
{
    if (size <= pdf->nxref || size > 8000000) return;
    struct xref_ent *nx = realloc(pdf->xref, sizeof(*nx) * (size_t)size);
    pobj **nc = realloc(pdf->cache, sizeof(*nc) * (size_t)size);
    if (!nx || !nc) { if (nx) pdf->xref = nx; if (nc) pdf->cache = nc; return; }
    memset(nx + pdf->nxref, 0, sizeof(*nx) * (size_t)(size - pdf->nxref));
    memset(nc + pdf->nxref, 0, sizeof(*nc) * (size_t)(size - pdf->nxref));
    pdf->xref = nx; pdf->cache = nc; pdf->nxref = size;
}

static void set_ent(struct pdf *pdf, int num, uint8_t type, long off, int gen, int stm)
{
    if (num <= 0) return;
    if (num >= pdf->nxref) xref_grow(pdf, num + 1);
    if (num >= pdf->nxref) return;
    if (pdf->xref[num].type) return;          /* newer sections are read first: keep them */
    pdf->xref[num] = (struct xref_ent){ off, gen, type, stm };
}

static void merge_trailer(struct pdf *pdf, pobj *t)
{
    if (!pdf->trailer) { pdf->trailer = t; return; }
    /* keep keys of the newest trailer, add missing ones */
    for (int i = 0; i < t->u.dict.n; i++)
        if (!pdf_dict_raw(pdf->trailer, t->u.dict.k[i])) {
            pobj *d = pdf->trailer;
            char **nk = arena_alloc(pdf->arena, sizeof(char *) * (size_t)(d->u.dict.n + 1));
            pobj **nv = arena_alloc(pdf->arena, sizeof(pobj *) * (size_t)(d->u.dict.n + 1));
            if (!nk || !nv) return;
            memcpy(nk, d->u.dict.k, sizeof(char *) * (size_t)d->u.dict.n);
            memcpy(nv, d->u.dict.v, sizeof(pobj *) * (size_t)d->u.dict.n);
            nk[d->u.dict.n] = t->u.dict.k[i]; nv[d->u.dict.n] = t->u.dict.v[i];
            d->u.dict.k = nk; d->u.dict.v = nv; d->u.dict.n++;
        }
}

static long read_xref_at(struct pdf *pdf, long off, int depth);

static long read_xref_stream(struct pdf *pdf, long off, int depth)
{
    pobj *x = parse_at(pdf, off, -1);
    if (!x || x->type != P_STREAM) return -1;
    pobj *w = pdf_dict_raw(x, "W");
    if (!w || w->type != P_ARRAY || w->u.arr.n < 3) return -1;
    int ws[3];
    for (int i = 0; i < 3; i++) ws[i] = (int)pdf_int(w->u.arr.v[i], 0);
    long size = pdf_int(pdf_dict_raw(x, "Size"), 0);
    xref_grow(pdf, (int)size);
    size_t len;
    bool enc = pdf->encrypted;
    pdf->encrypted = false;                  /* xref streams are never encrypted */
    uint8_t *d = pdf_stream(pdf, x, &len, NULL);
    pdf->encrypted = enc;
    if (!d) return -1;
    pobj *idx = pdf_dict_raw(x, "Index");
    int nsub = idx && idx->type == P_ARRAY ? idx->u.arr.n / 2 : 1;
    size_t p = 0, rec = (size_t)(ws[0] + ws[1] + ws[2]);
    for (int s = 0; s < nsub; s++) {
        long start = idx && idx->type == P_ARRAY ? pdf_int(idx->u.arr.v[2 * s], 0) : 0;
        long count = idx && idx->type == P_ARRAY ? pdf_int(idx->u.arr.v[2 * s + 1], 0) : size;
        for (long k = 0; k < count && p + rec <= len; k++, p += rec) {
            long f[3] = { ws[0] ? 0 : 1, 0, 0 };
            size_t q = p;
            for (int fi = 0; fi < 3; fi++) {
                long v = 0;
                for (int b = 0; b < ws[fi]; b++) v = v << 8 | d[q++];
                if (ws[fi]) f[fi] = v;
            }
            if (f[0] == 1) set_ent(pdf, (int)(start + k), 1, f[1], (int)f[2], 0);
            else if (f[0] == 2) set_ent(pdf, (int)(start + k), 2, 0, (int)f[2], (int)f[1]);
            else if (f[0] == 0 && start + k > 0 && start + k < pdf->nxref && !pdf->xref[start + k].type)
                pdf->xref[start + k].type = 0;
        }
    }
    free(d);
    merge_trailer(pdf, x);
    pobj *prev = pdf_dict_raw(x, "Prev");
    if (prev && depth < 64) read_xref_at(pdf, pdf_int(prev, -1), depth + 1);
    return 0;
}

static long read_xref_at(struct pdf *pdf, long off, int depth)
{
    if (off <= 0 || (size_t)off >= pdf->len) return -1;
    const uint8_t *p = pdf->data + off;
    while (p < pdf->data + pdf->len && is_ws(*p)) p++;
    if (pdf->data + pdf->len - p < 4 || memcmp(p, "xref", 4)) return read_xref_stream(pdf, off, depth);
    struct lex L = { p + 4, pdf->data + pdf->len, pdf, pdf->arena };
    for (;;) {
        skip_ws(&L);
        if (L.p + 7 <= L.end && !memcmp(L.p, "trailer", 7)) { L.p += 7; break; }
        pobj *a = token(&L), *b = token(&L);
        if (!a || !b || a->type != P_INT || b->type != P_INT) return -1;
        long start = a->u.i, count = b->u.i;
        if (start + count > pdf->nxref) xref_grow(pdf, (int)(start + count));
        for (long k = 0; k < count; k++) {
            skip_ws(&L);
            if (L.p + 18 > L.end) return -1;
            long o = strtol((const char *)L.p, NULL, 10);
            int g = (int)strtol((const char *)L.p + 11, NULL, 10);
            char t = (char)L.p[17];
            L.p += 18;
            if (t == 'n' && start + k > 0) set_ent(pdf, (int)(start + k), 1, o, g, 0);
            else if (start + k > 0 && start + k < pdf->nxref && !pdf->xref[start + k].type) { /* free */ }
        }
    }
    pobj *t = pdf_parse_obj(&L);
    if (!t || t->type != P_DICT) return -1;
    merge_trailer(pdf, t);
    pobj *xs = pdf_dict_raw(t, "XRefStm");
    if (xs) read_xref_stream(pdf, pdf_int(xs, -1), depth + 1);
    pobj *prev = pdf_dict_raw(t, "Prev");
    if (prev && depth < 64) read_xref_at(pdf, pdf_int(prev, -1), depth + 1);
    return 0;
}

/* Damaged files: find every "n g obj" and the last trailer. */
static void repair(struct pdf *pdf)
{
    LOGW("cross-reference table damaged: rebuilding it by scanning the file");
    for (int i = 0; i < pdf->nxref; i++) pdf->xref[i].type = 0;
    const uint8_t *d = pdf->data, *end = d + pdf->len;
    for (const uint8_t *p = d; p + 5 < end; p++) {
        if (memcmp(p, "obj", 3) || (p > d && !is_ws(p[-1])) || !(is_ws(p[3]) || is_delim(p[3]))) {
            if (*p == 't' && p + 7 < end && !memcmp(p, "trailer", 7)) {
                struct lex L = { p + 7, end, pdf, pdf->arena };
                pobj *t = pdf_parse_obj(&L);
                if (t && t->type == P_DICT && pdf_dict_raw(t, "Root")) pdf->trailer = t;
            }
            continue;
        }
        /* walk back over "num gen " */
        const uint8_t *q = p - 1;
        while (q > d && is_ws(*q)) q--;
        while (q > d && isdigit(*q)) q--;
        while (q > d && is_ws(*q)) q--;
        while (q > d && isdigit(q[-1])) q--;
        if (!isdigit(*q)) continue;
        int num = atoi((const char *)q);
        if (num <= 0) continue;
        if (num >= pdf->nxref) xref_grow(pdf, num + 1);
        if (num < pdf->nxref) pdf->xref[num] = (struct xref_ent){ (long)(q - d), 0, 1, 0 };
    }
    if (!pdf->trailer) {                     /* find the catalog */
        for (int i = 1; i < pdf->nxref; i++) {
            if (pdf->xref[i].type != 1) continue;
            pobj *o = pdf_load(pdf, i);
            if (o && o->type == P_DICT && pdf_is_name(pdf_dict_raw(o, "Type"), "Catalog")) {
                pobj *t = pdf_new(pdf->arena, P_DICT);
                pobj *r = pdf_new(pdf->arena, P_REF);
                if (!t || !r) break;
                r->u.ref.num = i;
                t->u.dict.k = arena_alloc(pdf->arena, sizeof(char *));
                t->u.dict.v = arena_alloc(pdf->arena, sizeof(pobj *));
                t->u.dict.k[0] = "Root";
                t->u.dict.v[0] = r;
                t->u.dict.n = 1;
                pdf->trailer = t;
                break;
            }
        }
    }
    memset(pdf->cache, 0, sizeof(pobj *) * (size_t)pdf->nxref);
}

/* ------------------------------------------------------------ encryption */

static const uint8_t pad[32] = {
    0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E, 0x56, 0xFF, 0xFA, 0x01, 0x08,
    0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68, 0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A,
};

static int setup_crypt(struct pdf *pdf, char *err, size_t errlen)
{
    pobj *enc = pdf_get(pdf, pdf->trailer, "Encrypt");
    if (!enc) return 0;
    if (!pdf_is_name(pdf_get(pdf, enc, "Filter"), "Standard")) {
        ksnprintf(err, errlen, "this PDF uses an encryption (DRM) that cannot be opened");
        return -1;
    }
    pdf->crypt_v = (int)pdf_int(pdf_get(pdf, enc, "V"), 0);
    pdf->crypt_r = (int)pdf_int(pdf_get(pdf, enc, "R"), 2);
    if (pdf->crypt_r >= 5) {
        ksnprintf(err, errlen, "this PDF uses AES-256 encryption, which is not supported yet");
        return -1;
    }
    int bits = (int)pdf_int(pdf_get(pdf, enc, "Length"), 40);
    pdf->key_len = pdf->crypt_r == 2 ? 5 : bits / 8;
    if (pdf->key_len < 5 || pdf->key_len > 16) pdf->key_len = 16;
    if (pdf->crypt_v == 4) {
        pobj *cf = pdf_get(pdf, enc, "CF");
        pobj *stdcf = cf ? pdf_get(pdf, cf, "StdCF") : NULL;
        pobj *cfm = stdcf ? pdf_get(pdf, stdcf, "CFM") : NULL;
        pdf->aes = pdf_is_name(cfm, "AESV2");
        pdf->key_len = 16;
    }
    pobj *o = pdf_get(pdf, enc, "O"), *u = pdf_get(pdf, enc, "U");
    pobj *id = pdf_get(pdf, pdf->trailer, "ID");
    pobj *id0 = id && id->type == P_ARRAY && id->u.arr.n ? pdf_resolve(pdf, id->u.arr.v[0]) : NULL;
    if (!o || o->type != P_STRING || o->u.str.len < 32) { ksnprintf(err, errlen, "damaged encryption dictionary"); return -1; }
    uint32_t perm = (uint32_t)pdf_int(pdf_get(pdf, enc, "P"), 0);
    /* Algorithm 2 with the empty user password */
    uint8_t buf[32 + 32 + 4 + 256 + 4];
    size_t n = 0;
    memcpy(buf, pad, 32); n = 32;
    memcpy(buf + n, o->u.str.s, 32); n += 32;
    buf[n++] = (uint8_t)perm; buf[n++] = (uint8_t)(perm >> 8); buf[n++] = (uint8_t)(perm >> 16); buf[n++] = (uint8_t)(perm >> 24);
    if (id0 && id0->type == P_STRING) {
        int l = id0->u.str.len < 256 ? id0->u.str.len : 256;
        memcpy(buf + n, id0->u.str.s, (size_t)l);
        n += (size_t)l;
    }
    pobj *em = pdf_get(pdf, enc, "EncryptMetadata");
    if (pdf->crypt_r >= 4 && em && em->type == P_BOOL && !em->u.b) { memset(buf + n, 0xFF, 4); n += 4; }
    uint8_t h[16];
    md5(buf, n, h);
    if (pdf->crypt_r >= 3) for (int i = 0; i < 50; i++) md5(h, (size_t)pdf->key_len, h);
    memcpy(pdf->key, h, (size_t)pdf->key_len);
    /* verify against /U */
    if (u && u->type == P_STRING && u->u.str.len >= 16) {
        uint8_t chk[32];
        if (pdf->crypt_r == 2) {
            memcpy(chk, pad, 32);
            rc4(pdf->key, pdf->key_len, chk, 32);
        } else {
            uint8_t b2[32 + 256];
            memcpy(b2, pad, 32);
            size_t l2 = 32;
            if (id0 && id0->type == P_STRING) { int l = id0->u.str.len < 256 ? id0->u.str.len : 256; memcpy(b2 + 32, id0->u.str.s, (size_t)l); l2 += (size_t)l; }
            md5(b2, l2, chk);
            for (int i = 0; i < 20; i++) {
                uint8_t k[16];
                for (int j = 0; j < pdf->key_len; j++) k[j] = (uint8_t)(pdf->key[j] ^ i);
                rc4(k, pdf->key_len, chk, 16);
            }
        }
        if (memcmp(chk, u->u.str.s, 16)) {
            ksnprintf(err, errlen, "this PDF is protected by a password");
            return -1;
        }
    }
    pdf->encrypted = true;
    return 0;
}

/* ------------------------------------------------------------ pages */

static void add_page(struct pdf *pdf, pobj *page, pobj *res, const float box[4], int rot)
{
    if (pdf->npages == pdf->pages_cap) {
        int nc = pdf->pages_cap ? pdf->pages_cap * 2 : 64;
        pobj **np = realloc(pdf->pages, sizeof(pobj *) * (size_t)nc);
        pobj **nr = realloc(pdf->page_res, sizeof(pobj *) * (size_t)nc);
        float (*nb)[4] = realloc(pdf->page_box, sizeof(float[4]) * (size_t)nc);
        int *nrot = realloc(pdf->page_rot, sizeof(int) * (size_t)nc);
        if (np) pdf->pages = np;
        if (nr) pdf->page_res = nr;
        if (nb) pdf->page_box = nb;
        if (nrot) pdf->page_rot = nrot;
        if (!np || !nr || !nb || !nrot) return;
        pdf->pages_cap = nc;
    }
    pdf->pages[pdf->npages] = page;
    pdf->page_res[pdf->npages] = res;
    memcpy(pdf->page_box[pdf->npages], box, sizeof(float) * 4);
    pdf->page_rot[pdf->npages] = rot;
    pdf->npages++;
}

static bool read_box(struct pdf *pdf, pobj *a, float out[4])
{
    a = pdf_resolve(pdf, a);
    if (!a || a->type != P_ARRAY || a->u.arr.n < 4) return false;
    float v[4];
    for (int i = 0; i < 4; i++) v[i] = (float)pdf_num(pdf_resolve(pdf, a->u.arr.v[i]), 0);
    out[0] = v[0] < v[2] ? v[0] : v[2]; out[2] = v[0] < v[2] ? v[2] : v[0];
    out[1] = v[1] < v[3] ? v[1] : v[3]; out[3] = v[1] < v[3] ? v[3] : v[1];
    return out[2] - out[0] > 1 && out[3] - out[1] > 1;
}

static void walk_pages(struct pdf *pdf, pobj *node, pobj *res, const float box[4], int rot, int depth)
{
    node = pdf_resolve(pdf, node);
    if (!node || node->type != P_DICT || depth > 64 || pdf->npages > 100000) return;
    pobj *r = pdf_get(pdf, node, "Resources");
    if (r) res = r;
    float b[4];
    memcpy(b, box, sizeof(b));
    float mb[4];
    if (read_box(pdf, pdf_get(pdf, node, "MediaBox"), mb)) memcpy(b, mb, sizeof(b));
    float cb[4];
    if (read_box(pdf, pdf_get(pdf, node, "CropBox"), cb)) {
        /* crop box within the media box */
        b[0] = cb[0] > b[0] ? cb[0] : b[0]; b[1] = cb[1] > b[1] ? cb[1] : b[1];
        b[2] = cb[2] < b[2] ? cb[2] : b[2]; b[3] = cb[3] < b[3] ? cb[3] : b[3];
        if (b[2] - b[0] < 1 || b[3] - b[1] < 1) memcpy(b, cb, sizeof(b));
    }
    pobj *ro = pdf_get(pdf, node, "Rotate");
    if (ro) rot = (int)(((pdf_int(ro, 0) % 360) + 360) % 360);
    pobj *kids = pdf_get(pdf, node, "Kids");
    if (kids && kids->type == P_ARRAY) {
        for (int i = 0; i < kids->u.arr.n; i++) walk_pages(pdf, kids->u.arr.v[i], res, b, rot, depth + 1);
    } else {
        add_page(pdf, node, res, b, rot);
    }
}

int pdf_open_mem(struct pdf *pdf, uint8_t *data, size_t len, char *err, size_t errlen)
{
    pdf->data = data;
    pdf->len = len;
    pdf->arena = arena_new();
    if (!pdf->arena) return -1;
    if (len < 16 || !memmem(data, len < 1024 ? len : 1024, "%PDF", 4)) {
        ksnprintf(err, errlen, "not a PDF file");
        return -1;
    }
    xref_grow(pdf, 64);
    /* startxref */
    long sx = -1;
    size_t from = len > 2048 ? len - 2048 : 0;
    for (size_t i = len - 9; i > from; i--)
        if (!memcmp(data + i, "startxref", 9)) { sx = strtol((const char *)data + i + 9, NULL, 10); break; }
    bool ok = sx > 0 && read_xref_at(pdf, sx, 0) == 0 && pdf->trailer && pdf_dict_raw(pdf->trailer, "Root");
    if (ok) {
        /* sanity check: the catalog must load */
        pobj *root = pdf_get(pdf, pdf->trailer, "Root");
        ok = root && root->type == P_DICT;
    }
    if (!ok) { pdf->trailer = NULL; repair(pdf); }
    if (!pdf->trailer) { ksnprintf(err, errlen, "damaged PDF: no document catalog"); return -1; }
    if (setup_crypt(pdf, err, errlen) < 0) return -1;
    if (pdf->encrypted) memset(pdf->cache, 0, sizeof(pobj *) * (size_t)pdf->nxref);   /* reload decrypted */
    pobj *root = pdf_get(pdf, pdf->trailer, "Root");
    pobj *pages = root ? pdf_get(pdf, root, "Pages") : NULL;
    float box[4] = { 0, 0, 612, 792 };
    walk_pages(pdf, pages, NULL, box, 0, 0);
    if (!pdf->npages) { ksnprintf(err, errlen, "the PDF has no pages"); return -1; }
    return 0;
}

void pdf_close_mem(struct pdf *pdf)
{
    for (int i = 0; i < pdf->nfonts; i++) pdf_font_free(pdf->fonts[i].font);
    free(pdf->fonts);
    free(pdf->pages); free(pdf->page_res); free(pdf->page_box); free(pdf->page_rot);
    free(pdf->xref); free(pdf->cache);
    arena_free(pdf->arena);
    free(pdf->data);
}

/* ------------------------------------------------------------ MD5, RC4, AES */

void rc4(const uint8_t *key, int kl, uint8_t *d, size_t n)
{
    uint8_t s[256];
    for (int i = 0; i < 256; i++) s[i] = (uint8_t)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j = (j + s[i] + key[i % kl]) & 255;
        uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
    }
    int i = 0, j = 0;
    for (size_t k = 0; k < n; k++) {
        i = (i + 1) & 255; j = (j + s[i]) & 255;
        uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
        d[k] ^= s[(s[i] + s[j]) & 255];
    }
}

#define ROL(x, c) (((x) << (c)) | ((x) >> (32 - (c))))
void md5(const uint8_t *msg, size_t len, uint8_t out[16])
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
    static const uint8_t R[64] = { 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20,
        5, 9, 14, 20, 5, 9, 14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10,
        15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
    size_t total = ((len + 8) / 64 + 1) * 64;
    for (size_t off = 0; off < total; off += 64) {
        uint8_t blk[64];
        for (int i = 0; i < 64; i++) {
            size_t p = off + (size_t)i;
            blk[i] = p < len ? msg[p] : p == len ? 0x80 : 0;
        }
        if (off + 64 == total) {
            uint64_t bits = (uint64_t)len * 8;
            for (int i = 0; i < 8; i++) blk[56 + i] = (uint8_t)(bits >> (8 * i));
        }
        uint32_t w[16];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)blk[4 * i] | (uint32_t)blk[4 * i + 1] << 8 | (uint32_t)blk[4 * i + 2] << 16 | (uint32_t)blk[4 * i + 3] << 24;
        uint32_t a = h0, b = h1, c = h2, d = h3;
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t t = d;
            d = c; c = b;
            b = b + ROL(a + f + K[i] + w[g], R[i]);
            a = t;
        }
        h0 += a; h1 += b; h2 += c; h3 += d;
    }
    uint32_t hs[4] = { h0, h1, h2, h3 };
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) out[4 * i + k] = (uint8_t)(hs[i] >> (8 * k));
}

static const uint8_t sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,
    0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,
    0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,
    0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,
    0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,
    0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16 };

static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    while (b) { if (b & 1) p ^= a; a = xt(a); b >>= 1; }
    return p;
}

size_t aes_cbc_decrypt(const uint8_t *key, int kl, uint8_t *data, size_t len)
{
    if (len < 32 || (len % 16)) { if (len >= 16) len -= len % 16; if (len < 32) return 0; }
    int nk = kl / 4, nr = nk + 6;
    uint8_t w[240];
    uint8_t inv[256];
    for (int i = 0; i < 256; i++) inv[sbox[i]] = (uint8_t)i;
    memcpy(w, key, (size_t)kl);
    uint8_t rcon = 1;
    for (int i = nk; i < 4 * (nr + 1); i++) {
        uint8_t t[4];
        memcpy(t, w + 4 * (i - 1), 4);
        if (i % nk == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon); t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[u];
            rcon = xt(rcon);
        } else if (nk > 6 && i % nk == 4) {
            for (int k = 0; k < 4; k++) t[k] = sbox[t[k]];
        }
        for (int k = 0; k < 4; k++) w[4 * i + k] = (uint8_t)(w[4 * (i - nk) + k] ^ t[k]);
    }
    uint8_t prev[16];
    memcpy(prev, data, 16);
    size_t out = 0;
    for (size_t off = 16; off + 16 <= len; off += 16) {
        uint8_t s[16], c[16];
        memcpy(c, data + off, 16);
        memcpy(s, c, 16);
        for (int k = 0; k < 16; k++) s[k] ^= w[16 * nr + k];
        for (int r = nr - 1; r >= 0; r--) {
            uint8_t t[16];
            for (int col = 0; col < 4; col++)          /* inverse shift rows + sub bytes */
                for (int row = 0; row < 4; row++)
                    t[4 * ((col + row) % 4) + row] = inv[s[4 * col + row]];
            for (int k = 0; k < 16; k++) t[k] ^= w[16 * r + k];
            if (r > 0) {
                for (int col = 0; col < 4; col++) {
                    uint8_t *m = t + 4 * col;
                    uint8_t a0 = m[0], a1 = m[1], a2 = m[2], a3 = m[3];
                    m[0] = (uint8_t)(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
                    m[1] = (uint8_t)(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
                    m[2] = (uint8_t)(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
                    m[3] = (uint8_t)(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
                }
            }
            memcpy(s, t, 16);
        }
        for (int k = 0; k < 16; k++) data[16 + out + (size_t)k] = (uint8_t)(s[k] ^ prev[k]);
        memcpy(prev, c, 16);
        out += 16;
    }
    /* PKCS#5 padding */
    if (out) {
        uint8_t p = data[16 + out - 1];
        if (p >= 1 && p <= 16 && p <= out) out -= p;
    }
    return out;
}
