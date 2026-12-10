/*
 * Downloads: bencoding (BitTorrent's data format): integers i42e, strings
 * 4:spam, lists l...e, dictionaries d...e. The parser keeps pointers into the
 * input (no copies) and remembers each value's raw bytes (the info hash is
 * the SHA-1 of the raw "info" dictionary).
 */
#include "dl.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void free_kids(struct be *v);

static int parse(struct be *v, const uint8_t *d, size_t n, size_t *pos, int depth)
{
    memset(v, 0, sizeof(*v));
    if (*pos >= n || depth > 64) return -1;
    size_t start = *pos;
    uint8_t c = d[*pos];
    if (c == 'i') {
        (*pos)++;
        bool neg = false;
        if (*pos < n && d[*pos] == '-') { neg = true; (*pos)++; }
        int64_t x = 0;
        int digits = 0;
        while (*pos < n && d[*pos] >= '0' && d[*pos] <= '9') { x = x * 10 + (d[*pos] - '0'); (*pos)++; digits++; }
        if (!digits || *pos >= n || d[*pos] != 'e') return -1;
        (*pos)++;
        v->t = BE_INT;
        v->i = neg ? -x : x;
    } else if (c >= '0' && c <= '9') {
        size_t len = 0;
        while (*pos < n && d[*pos] >= '0' && d[*pos] <= '9') { len = len * 10 + (size_t)(d[*pos] - '0'); (*pos)++; if (len > n) return -1; }
        if (*pos >= n || d[*pos] != ':') return -1;
        (*pos)++;
        if (len > n - *pos) return -1;
        v->t = BE_STR;
        v->s = d + *pos;
        v->slen = len;
        *pos += len;
    } else if (c == 'l' || c == 'd') {
        bool dict = c == 'd';
        (*pos)++;
        v->t = dict ? BE_DICT : BE_LIST;
        size_t cap = 0;
        while (*pos < n && d[*pos] != 'e') {
            if (v->n == cap) {
                cap = cap ? cap * 2 : 8;
                struct be *nk = realloc(v->kids, cap * sizeof(*nk));
                if (!nk) return -1;
                v->kids = nk;
                if (dict) {
                    char **nkeys = realloc(v->keys, cap * sizeof(char *));
                    size_t *nkl = realloc(v->klen, cap * sizeof(size_t));
                    if (!nkeys || !nkl) { free(nkeys ? nkeys : v->keys); free(nkl ? nkl : v->klen); v->keys = NULL; v->klen = NULL; return -1; }
                    v->keys = nkeys;
                    v->klen = nkl;
                }
            }
            if (dict) {
                struct be k;
                if (parse(&k, d, n, pos, depth + 1) < 0 || k.t != BE_STR) { free_kids(&k); return -1; }
                v->keys[v->n] = (char *)k.s;
                v->klen[v->n] = k.slen;
            }
            if (parse(&v->kids[v->n], d, n, pos, depth + 1) < 0) { v->n++; return -1; }
            v->n++;
        }
        if (*pos >= n) return -1;
        (*pos)++;
    } else return -1;
    v->raw = d + start;
    v->rawlen = *pos - start;
    return 0;
}

static void free_kids(struct be *v)
{
    for (size_t i = 0; i < v->n; i++) free_kids(&v->kids[i]);
    free(v->kids);
    free(v->keys);
    free(v->klen);
}

struct be *be_parse(const uint8_t *d, size_t n, size_t *used)
{
    struct be *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    size_t pos = 0;
    if (parse(v, d, n, &pos, 0) < 0) { free_kids(v); free(v); return NULL; }
    if (used) *used = pos;
    return v;
}

void be_free(struct be *v)
{
    if (!v) return;
    free_kids(v);
    free(v);
}

struct be *be_get(const struct be *d, const char *key)
{
    if (!d || d->t != BE_DICT) return NULL;
    size_t kl = strlen(key);
    for (size_t i = 0; i < d->n; i++)
        if (d->klen[i] == kl && !memcmp(d->keys[i], key, kl)) return &d->kids[i];
    return NULL;
}

const char *be_str(const struct be *d, const char *key, size_t *len)
{
    struct be *v = be_get(d, key);
    if (!v || v->t != BE_STR) return NULL;
    if (len) *len = v->slen;
    return (const char *)v->s;
}

int64_t be_int(const struct be *d, const char *key, int64_t def)
{
    struct be *v = be_get(d, key);
    return v && v->t == BE_INT ? v->i : def;
}

/* ------------------------------------------------------------ building */

void dlb_add(struct dlbuf *b, const void *d, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n + 1) nc *= 2;
        uint8_t *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
}

void dlb_str(struct dlbuf *b, const char *s) { dlb_add(b, s, strlen(s)); }

void dlb_fmt(struct dlbuf *b, const char *fmt, ...)
{
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    if (n > 0) dlb_add(b, t, (size_t)n < sizeof(t) ? (size_t)n : sizeof(t) - 1);
}

void dlb_free(struct dlbuf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }
