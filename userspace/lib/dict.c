/*
 * GlyphexOS - dictionaries (StarDict format), for looking up words while
 * reading (gx.dict, docs/dictionaries.md).
 *
 * A dictionary is a folder (or loose files) with:
 *   name.ifo        text: bookname, wordcount, idxfilesize, sametypesequence, idxoffsetbits
 *   name.idx        sorted entries: word NUL, offset (BE32/64), size (BE32)  (or name.idx.gz)
 *   name.dict       definitions (or name.dict.dz: dictzip, random access by chunks)
 *   name.syn        optional: other forms -> entry number
 * Searched in /usr/share/dict (bundled: WordNet) and /home/reader/Dictionaries
 * (copy any StarDict dictionary there over USB or FTP).
 *
 * The index is loaded the first time a dictionary is used and kept in memory
 * (a few MB). Lookups are case-insensitive; English inflections ("walked",
 * "studies", "running") fall back to their base word.
 */
#define LOG_TAG "dict"
#include <glyphex/dict.h>
#include <glyphex/vfs.h>
#include <glyphex/paths.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>

#include <ctype.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

int stbi_zlib_decode_noheader_buffer(char *obuffer, int olen, const char *ibuffer, int ilen);
char *stbi_zlib_decode_noheader_malloc(const char *buffer, int len, int *outlen);

#define MAX_DICTS 16

struct dict {
    struct dict_info info;
    char     base[200];           /* path without extension */
    bool     loaded, failed, idx64, dz;
    char     type;                /* sametypesequence (first type) or 0 */
    uint8_t *idx;  size_t idxlen;
    uint32_t *ent;                /* byte offset of every entry in idx */
    uint32_t nent;
    uint8_t *syn;  size_t synlen; /* synonyms: word NUL, entry index BE32 */
    uint32_t *sent; uint32_t nsyn;
    int      fd;                  /* .dict / .dict.dz */
    /* dictzip */
    uint32_t chlen, chcnt, data_off;
    uint32_t *choff;              /* compressed offset of each chunk (relative to data_off) */
    int      cache_chunk;
    char    *cache;
    int      cache_len;
};

static struct dict dicts[MAX_DICTS];
static kmutex_t lock;          /* several packages may look words up */

static ssize_t pread_n(int fd, void *buf, size_t n, off_t off)
{
    if (lseek(fd, off, SEEK_SET) != off) return -1;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}
#define pread pread_n
static int ndicts;
static bool scanned;

/* ------------------------------------------------------------ helpers */

static char *slurp(const char *path, size_t *len)
{
    struct stat st;
    if (stat(path, &st) < 0 || st.st_size <= 0 || st.st_size > (64 << 20)) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    char *b = malloc((size_t)st.st_size + 1);
    size_t got = 0;
    while (b && got < (size_t)st.st_size) {
        ssize_t r = read(fd, b + got, (size_t)st.st_size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (!b || got != (size_t)st.st_size) { free(b); return NULL; }
    b[got] = 0;
    *len = got;
    return b;
}


static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* gzip member -> its deflate data (header skipped); returns offset or -1, fills extra */
static long gzip_header(const uint8_t *h, size_t n, const uint8_t **extra, size_t *extralen)
{
    if (n < 10 || h[0] != 0x1f || h[1] != 0x8b || h[2] != 8) return -1;
    uint8_t flg = h[3];
    size_t p = 10;
    *extra = NULL; *extralen = 0;
    if (flg & 4) {
        if (p + 2 > n) return -1;
        size_t xl = h[p] | h[p + 1] << 8;
        *extra = h + p + 2; *extralen = xl;
        p += 2 + xl;
    }
    if (flg & 8) { while (p < n && h[p]) p++; p++; }
    if (flg & 16) { while (p < n && h[p]) p++; p++; }
    if (flg & 2) p += 2;
    return p <= n ? (long)p : -1;
}

/* ascii case-insensitive compare, like StarDict's g_ascii_strcasecmp ordering */
static int ci_cmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}
static int sd_cmp(const char *a, const char *b)
{
    int r = ci_cmp(a, b);
    return r ? r : strcmp(a, b);
}

/* ------------------------------------------------------------ scanning */

static void add_ifo(const char *path)
{
    if (ndicts >= MAX_DICTS) return;
    size_t len;
    char *t = slurp(path, &len);
    if (!t) return;
    if (strncmp(t, "StarDict's dict ifo file", 24)) { LOGW("%s: not a StarDict .ifo", path); free(t); return; }
    struct dict *d = &dicts[ndicts];
    memset(d, 0, sizeof(*d));
    d->fd = -1;
    d->cache_chunk = -1;
    ksnprintf(d->base, sizeof(d->base), "%.*s", (int)(strlen(path) - 4), path);
    for (char *line = t, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        size_t vl = strlen(v);
        while (vl && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) v[--vl] = 0;
        if (!strcmp(line, "bookname")) ksnprintf(d->info.name, sizeof(d->info.name), "%s", v);
        else if (!strcmp(line, "wordcount")) d->info.words = (uint32_t)strtoul(v, NULL, 10);
        else if (!strcmp(line, "sametypesequence")) d->type = v[0];
        else if (!strcmp(line, "idxoffsetbits")) d->idx64 = atoi(v) == 64;
        else if (!strcmp(line, "description")) ksnprintf(d->info.description, sizeof(d->info.description), "%s", v);
    }
    free(t);
    const char *slash = strrchr(d->base, '/');
    ksnprintf(d->info.id, sizeof(d->info.id), "%s", slash ? slash + 1 : d->base);
    if (!d->info.name[0]) ksnprintf(d->info.name, sizeof(d->info.name), "%s", d->info.id);
    ksnprintf(d->info.path, sizeof(d->info.path), "%s", d->base);
    d->info.user = strncmp(path, GX_HOME, strlen(GX_HOME)) == 0;
    for (int i = 0; i < ndicts; i++)
        if (!strcmp(dicts[i].info.id, d->info.id)) return;     /* same dictionary twice */
    LOGI("found \"%s\" (%lu words) at %s", d->info.name, (unsigned long)d->info.words, d->base);
    ndicts++;
}

static void scan_dir(const char *dir, int depth)
{
    vfs_dir_t *dh;
    if (vfs_opendir(dir, &dh) < 0) return;
    struct vfs_dirent de;
    while (vfs_readdir(dh, &de) > 0) {
        if (de.name[0] == '.') continue;
        char p[256];
        ksnprintf(p, sizeof(p), "%s/%s", dir, de.name);
        size_t l = strlen(de.name);
        if (l > 4 && !strcasecmp(de.name + l - 4, ".ifo")) add_ifo(p);
        else if (depth < 2) {
            struct stat st;
            if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) scan_dir(p, depth + 1);
        }
    }
    vfs_closedir(dh);
}

static int scan_locked(void);
int dict_scan(void)
{
    kmutex_lock(&lock);
    int n = scan_locked();
    kmutex_unlock(&lock);
    return n;
}

static int scan_locked(void)
{
    for (int i = 0; i < ndicts; i++) {
        free(dicts[i].idx); free(dicts[i].ent); free(dicts[i].syn); free(dicts[i].sent);
        free(dicts[i].choff); free(dicts[i].cache);
        if (dicts[i].fd >= 0) close(dicts[i].fd);
    }
    ndicts = 0;
    uint64_t t0 = uptime_us();
    scan_dir(GX_SYS_DICT_DIR, 0);
    vfs_mkdir_p(GX_DICT_DIR, 0755);
    scan_dir(GX_DICT_DIR, 0);
    scanned = true;
    LOGI("%d dictionaries (scan %lu ms)", ndicts, (unsigned long)((uptime_us() - t0) / 1000));
    return ndicts;
}

int dict_count(void) { if (!scanned) dict_scan(); return ndicts; }
const struct dict_info *dict_at(int i) { if (!scanned) dict_scan(); return i >= 0 && i < ndicts ? &dicts[i].info : NULL; }

/* ------------------------------------------------------------ loading */

static uint32_t *index_entries(const uint8_t *buf, size_t len, size_t tail, uint32_t *count)
{
    uint32_t cap = 1024, n = 0;
    uint32_t *e = malloc(cap * sizeof(*e));
    size_t p = 0;
    while (e && p < len) {
        const uint8_t *z = memchr(buf + p, 0, len - p);
        if (!z || (size_t)(z - buf) + 1 + tail > len) break;
        if (n == cap) {
            uint32_t *ne = realloc(e, (cap *= 2) * sizeof(*e));
            if (!ne) { free(e); return NULL; }
            e = ne;
        }
        e[n++] = (uint32_t)p;
        p = (size_t)(z - buf) + 1 + tail;
    }
    *count = n;
    return e;
}

static bool load(struct dict *d)
{
    if (d->loaded) return true;
    if (d->failed) return false;
    uint64_t t0 = uptime_us();
    char p[220];
    ksnprintf(p, sizeof(p), "%s.idx", d->base);
    d->idx = (uint8_t *)slurp(p, &d->idxlen);
    if (!d->idx) {
        ksnprintf(p, sizeof(p), "%s.idx.gz", d->base);
        size_t zl;
        uint8_t *z = (uint8_t *)slurp(p, &zl);
        if (z) {
            const uint8_t *ex; size_t exl;
            long off = gzip_header(z, zl, &ex, &exl);
            int outl = 0;
            if (off > 0) d->idx = (uint8_t *)stbi_zlib_decode_noheader_malloc((const char *)z + off, (int)(zl - (size_t)off), &outl);
            d->idxlen = outl > 0 ? (size_t)outl : 0;
            free(z);
        }
    }
    if (!d->idx) { LOGE("%s: no index (.idx or .idx.gz)", d->info.name); d->failed = true; return false; }
    d->ent = index_entries(d->idx, d->idxlen, d->idx64 ? 12 : 8, &d->nent);
    if (!d->ent || !d->nent) { LOGE("%s: empty or broken index", d->info.name); d->failed = true; return false; }
    ksnprintf(p, sizeof(p), "%s.syn", d->base);
    d->syn = (uint8_t *)slurp(p, &d->synlen);
    if (d->syn) d->sent = index_entries(d->syn, d->synlen, 4, &d->nsyn);
    ksnprintf(p, sizeof(p), "%s.dict", d->base);
    d->fd = open(p, O_RDONLY);
    if (d->fd < 0) {
        ksnprintf(p, sizeof(p), "%s.dict.dz", d->base);
        d->fd = open(p, O_RDONLY);
        d->dz = d->fd >= 0;
    }
    if (d->fd < 0) { LOGE("%s: no .dict or .dict.dz", d->info.name); d->failed = true; return false; }
    if (d->dz) {
        uint8_t hdr[65536 + 64];
        ssize_t n = pread(d->fd, hdr, sizeof(hdr), 0);
        const uint8_t *ex; size_t exl;
        long off = n > 0 ? gzip_header(hdr, (size_t)n, &ex, &exl) : -1;
        /* RA subfield: 'R' 'A' len16 ver16 chlen16 chcnt16 sizes16[chcnt] */
        bool ok = false;
        for (size_t q = 0; off > 0 && ex && q + 4 <= exl;) {
            size_t sl = ex[q + 2] | ex[q + 3] << 8;
            if (ex[q] == 'R' && ex[q + 1] == 'A' && sl >= 6) {
                const uint8_t *r = ex + q + 4;
                d->chlen = r[2] | r[3] << 8;
                d->chcnt = r[4] | r[5] << 8;
                d->choff = malloc((d->chcnt + 1) * sizeof(uint32_t));
                uint32_t acc = 0;
                for (uint32_t i = 0; d->choff && i < d->chcnt && 6 + 2 * i + 1 < sl; i++) {
                    d->choff[i] = acc;
                    acc += r[6 + 2 * i] | r[7 + 2 * i] << 8;
                }
                if (d->choff) d->choff[d->chcnt] = acc;
                d->data_off = (uint32_t)off;
                ok = d->choff && d->chlen > 0;
                break;
            }
            q += 4 + sl;
        }
        if (!ok) { LOGE("%s: .dict.dz is not a dictzip file (no chunk table)", d->info.name); d->failed = true; return false; }
        d->cache = malloc(d->chlen);
    }
    d->loaded = true;
    LOGI("loaded \"%s\": %lu entries%s, %lu synonyms, index %lu KB, in %lu ms", d->info.name, (unsigned long)d->nent,
         d->dz ? " (dictzip)" : "", (unsigned long)d->nsyn, (unsigned long)(d->idxlen >> 10),
         (unsigned long)((uptime_us() - t0) / 1000));
    if (d->info.words && d->info.words != d->nent)
        LOGW("%s: .ifo says %lu words, index has %lu", d->info.name, (unsigned long)d->info.words, (unsigned long)d->nent);
    return true;
}

/* ------------------------------------------------------------ data */

static bool read_chunk(struct dict *d, uint32_t c)
{
    if ((int)c == d->cache_chunk) return true;
    uint32_t clen = d->choff[c + 1] - d->choff[c];
    char *in = malloc(clen + 8);
    if (!in) return false;
    if (pread(d->fd, in, clen, (off_t)(d->data_off + d->choff[c])) != (ssize_t)clen) { free(in); return false; }
    /* chunks end with a sync flush, not a final block: add an empty final stored block */
    memcpy(in + clen, "\x01\x00\x00\xff\xff", 5);
    int n = stbi_zlib_decode_noheader_buffer(d->cache, (int)d->chlen, in, (int)clen + 5);
    free(in);
    if (n < 0) { LOGW("%s: chunk %lu does not inflate", d->info.name, (unsigned long)c); d->cache_chunk = -1; return false; }
    d->cache_len = n;
    d->cache_chunk = (int)c;
    return true;
}

static char *read_data(struct dict *d, uint64_t off, uint32_t size)
{
    if (size > (4u << 20)) return NULL;
    char *out = malloc(size + 1);
    if (!out) return NULL;
    if (!d->dz) {
        if (pread(d->fd, out, size, (off_t)off) != (ssize_t)size) { free(out); return NULL; }
    } else {
        uint32_t got = 0;
        while (got < size) {
            uint64_t pos = off + got;
            uint32_t c = (uint32_t)(pos / d->chlen), in = (uint32_t)(pos % d->chlen);
            if (c >= d->chcnt || !read_chunk(d, c) || in >= (uint32_t)d->cache_len) { free(out); return NULL; }
            uint32_t take = MIN(size - got, (uint32_t)d->cache_len - in);
            memcpy(out + got, d->cache + in, take);
            got += take;
        }
    }
    out[size] = 0;
    return out;
}

/* Text of an entry: plain text kept; HTML/XDXF/pango markup reduced to text. */
static void strip_markup(char *s)
{
    char *w = s;
    for (char *r = s; *r;) {
        if (*r == '<') {
            char *e = strchr(r, '>');
            if (!e) break;
            if (!strncasecmp(r, "<br", 3) || !strncasecmp(r, "</p", 3) || !strncasecmp(r, "</div", 5) ||
                !strncasecmp(r, "</li", 4) || !strncasecmp(r, "<li", 3) || !strncasecmp(r, "</k>", 4))
                *w++ = '\n';
            r = e + 1;
        } else if (*r == '&') {
            static const struct { const char *e; const char *c; } ent[] = {
                { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" },
                { "&nbsp;", " " }, { "&#39;", "'" } };
            bool done = false;
            for (unsigned i = 0; i < ARRAY_SIZE(ent) && !done; i++)
                if (!strncmp(r, ent[i].e, strlen(ent[i].e))) {
                    size_t cl = strlen(ent[i].c);
                    memcpy(w, ent[i].c, cl); w += cl; r += strlen(ent[i].e); done = true;
                }
            if (!done) *w++ = *r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
    /* collapse 3+ newlines */
    char *o = s;
    int nl = 0;
    for (char *r = s; *r; r++) {
        nl = *r == '\n' ? nl + 1 : 0;
        if (nl <= 2) *o++ = *r;
    }
    *o = 0;
}

static char *entry_text(struct dict *d, uint32_t e)
{
    const uint8_t *p = d->idx + d->ent[e];
    size_t wl = strlen((const char *)p);
    const uint8_t *q = p + wl + 1;
    uint64_t off;
    uint32_t size;
    if (d->idx64) { off = (uint64_t)be32(q) << 32 | be32(q + 4); size = be32(q + 8); }
    else { off = be32(q); size = be32(q + 4); }
    char *raw = read_data(d, off, size);
    if (!raw) return NULL;
    char type = d->type;
    char *text = raw;
    if (!type) {
        /* fields: type char, then NUL-terminated (lowercase) or size-prefixed (uppercase) data; take the first text field */
        type = raw[0];
        text = raw + 1;
    }
    if (type == 'h' || type == 'g' || type == 'x') strip_markup(text);
    if (text != raw) memmove(raw, text, strlen(text) + 1);
    return raw;
}

static const char *entry_word(const struct dict *d, uint32_t e) { return (const char *)d->idx + d->ent[e]; }

/* first entry >= word (case-insensitive) */
static uint32_t lower_bound(const struct dict *d, const char *word)
{
    uint32_t lo = 0, hi = d->nent;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (ci_cmp(entry_word(d, mid), word) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static int find_exact(const struct dict *d, const char *word, uint32_t *out, int max)
{
    int n = 0;
    for (uint32_t i = lower_bound(d, word); i < d->nent && n < max && !ci_cmp(entry_word(d, i), word); i++)
        out[n++] = i;
    if (!n && d->sent) {                    /* synonyms (other forms) */
        uint32_t lo = 0, hi = d->nsyn;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (ci_cmp((const char *)d->syn + d->sent[mid], word) < 0) lo = mid + 1; else hi = mid;
        }
        for (uint32_t i = lo; i < d->nsyn && n < max && !ci_cmp((const char *)d->syn + d->sent[i], word); i++) {
            const char *w = (const char *)d->syn + d->sent[i];
            uint32_t e = be32((const uint8_t *)w + strlen(w) + 1);
            if (e < d->nent) out[n++] = e;
        }
    }
    return n;
}

/* English inflections -> candidate base forms */
static int base_forms(const char *w, char out[][64], int max)
{
    size_t l = strlen(w);
    int n = 0;
#define ADD(len, suffix) do { if (n < max && (len) > 1 && (len) < 60) { \
        ksnprintf(out[n], 64, "%.*s%s", (int)(len), w, suffix); n++; } } while (0)
#define ENDS(s) (l > strlen(s) && !strcasecmp(w + l - strlen(s), s))
    if (ENDS("ies")) ADD(l - 3, "y");
    if (ENDS("ied")) ADD(l - 3, "y");
    if (ENDS("es")) ADD(l - 2, "");
    if (ENDS("s") && !ENDS("ss")) ADD(l - 1, "");
    if (ENDS("ed")) { ADD(l - 2, ""); ADD(l - 1, ""); if (l > 4 && w[l - 3] == w[l - 4]) ADD(l - 3, ""); }
    if (ENDS("ing")) { ADD(l - 3, ""); ADD(l - 3, "e"); if (l > 5 && w[l - 4] == w[l - 5]) ADD(l - 4, ""); }
    if (ENDS("ly")) { ADD(l - 2, ""); if (ENDS("ily")) ADD(l - 3, "y"); }
    if (ENDS("er")) { ADD(l - 2, ""); ADD(l - 1, ""); }
    if (ENDS("est")) { ADD(l - 3, ""); ADD(l - 2, ""); }
    if (ENDS("'s") || ENDS("\xe2\x80\x99s")) ADD(l - (w[l - 2] == '\'' ? 2 : 4), "");
    return n;
#undef ADD
#undef ENDS
}

/* Clean a word picked from a book: strip punctuation and quotes around it. */
static void clean_word(const char *in, char *out, size_t n)
{
    const unsigned char *s = (const unsigned char *)in;
    while (*s && !isalnum(*s) && *s < 0x80) s++;
    if (s[0] == 0xe2 && s[1] == 0x80) s += 3;           /* opening curly quote */
    ksnprintf(out, n, "%s", (const char *)s);
    size_t l = strlen(out);
    while (l) {
        unsigned char c = (unsigned char)out[l - 1];
        if (c < 0x80 && !isalnum(c)) { out[--l] = 0; continue; }
        if (l >= 3 && (unsigned char)out[l - 3] == 0xe2 && (unsigned char)out[l - 2] == 0x80) { l -= 3; out[l] = 0; continue; }
        break;
    }
}

static int lookup_locked(const char *word_in, int which, struct dict_result *res, int max);
int dict_lookup(const char *word_in, int which, struct dict_result *res, int max)
{
    kmutex_lock(&lock);
    if (!scanned) scan_locked();
    int n = lookup_locked(word_in, which, res, max);
    kmutex_unlock(&lock);
    return n;
}

static int lookup_locked(const char *word_in, int which, struct dict_result *res, int max)
{
    char word[64];
    clean_word(word_in, word, sizeof(word));
    if (!word[0]) return 0;
    int n = 0;
    uint64_t t0 = uptime_us();
    for (int k = 0; k < ndicts && n < max; k++) {
        if (which >= 0 && k != which) continue;
        struct dict *d = &dicts[k];
        if (!load(d)) continue;
        uint32_t hits[4];
        int h = find_exact(d, word, hits, 4);
        const char *form = NULL;
        char forms[12][64];
        if (!h) {
            int nf = base_forms(word, forms, 12);
            for (int f = 0; f < nf && !h; f++) {
                h = find_exact(d, forms[f], hits, 4);
                if (h) form = forms[f];
            }
        }
        for (int i = 0; i < h && n < max; i++) {
            char *t = entry_text(d, hits[i]);
            if (!t) continue;
            res[n].dict = k;
            ksnprintf(res[n].word, sizeof(res[n].word), "%s", entry_word(d, hits[i]));
            ksnprintf(res[n].looked_up, sizeof(res[n].looked_up), "%s", form ? word : "");
            res[n].text = t;
            n++;
        }
    }
    LOGD("lookup \"%s\": %d result(s) in %lu ms", word, n, (unsigned long)((uptime_us() - t0) / 1000));
    return n;
}

int dict_prefix(int which, const char *prefix, char words[][64], int max)
{
    kmutex_lock(&lock);
    if (!scanned) scan_locked();
    int n = 0;
    size_t pl = strlen(prefix);
    for (int k = 0; k < ndicts && n < max; k++) {
        if (which >= 0 && k != which) continue;
        struct dict *d = &dicts[k];
        if (!load(d)) continue;
        for (uint32_t i = lower_bound(d, prefix); i < d->nent && n < max; i++) {
            const char *w = entry_word(d, i);
            if (strncasecmp(w, prefix, pl)) break;
            bool dup = false;
            for (int j = 0; j < n && !dup; j++) dup = !strcasecmp(words[j], w);
            if (!dup) ksnprintf(words[n++], 64, "%s", w);
        }
        (void)sd_cmp;
    }
    kmutex_unlock(&lock);
    return n;
}

/* Headwords from `from` on in alphabetical order (browsing A-Z), one dictionary. */
int dict_browse(int which, const char *from, char words[][64], int max)
{
    kmutex_lock(&lock);
    if (!scanned) scan_locked();
    int n = 0;
    if (which < 0) which = 0;
    if (which < ndicts && load(&dicts[which])) {
        struct dict *d = &dicts[which];
        for (uint32_t i = lower_bound(d, from); i < d->nent && n < max; i++) {
            const char *w = entry_word(d, i);
            if (n > 0 && !strcasecmp(words[n - 1], w)) continue;
            ksnprintf(words[n++], 64, "%s", w);
        }
    }
    kmutex_unlock(&lock);
    return n;
}

/* The headword at a position given by `seed` (e.g. the day number for a word of
 * the day; any number for a random word). Returns 0 or -1. */
int dict_word_at_seed(int which, uint32_t seed, char word[64])
{
    kmutex_lock(&lock);
    if (!scanned) scan_locked();
    int r = -1;
    if (which < 0) which = 0;
    if (which < ndicts && load(&dicts[which]) && dicts[which].nent) {
        uint32_t x = seed * 2654435761u;            /* spread neighbouring seeds over the list */
        x ^= x >> 15; x *= 2246822519u; x ^= x >> 13;
        ksnprintf(word, 64, "%s", entry_word(&dicts[which], x % dicts[which].nent));
        r = 0;
    }
    kmutex_unlock(&lock);
    return r;
}
