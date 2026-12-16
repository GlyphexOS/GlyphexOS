/*
 * GlyphexOS - CBR comic archives (RAR 4 and RAR 5).
 *
 * Comic pages are JPEG/PNG files, which do not compress further, so most
 * CBR files store them uncompressed ("store" method). Those are read
 * directly. Pages packed with RAR compression cannot be read (the RAR
 * decompressor is not implemented); the user is told to convert the file to
 * CBZ. Encrypted archives are refused.
 */
#define LOG_TAG "cbr"
#include "doc_internal.h"
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int stbi_info_from_memory(const unsigned char *buffer, int len, int *x, int *y, int *comp);

struct rent { char name[192]; uint64_t off, size; bool stored; };

struct rar {
    FILE *fp;
    struct rent *e;
    int n, cap;
    int *page;                 /* entry index per page */
    int npages;
    float *w, *h;
};

static void add(struct rar *r, const char *name, uint64_t off, uint64_t size, bool stored)
{
    if (r->n == r->cap) {
        int nc = r->cap ? r->cap * 2 : 64;
        struct rent *ne = realloc(r->e, sizeof(*ne) * (size_t)nc);
        if (!ne) return;
        r->e = ne; r->cap = nc;
    }
    struct rent *e = &r->e[r->n++];
    doc_set(e->name, sizeof(e->name), name);
    for (char *c = e->name; *c; c++) if (*c == '\\') *c = '/';
    e->off = off; e->size = size; e->stored = stored;
}

static int rd(FILE *fp, uint64_t off, void *buf, size_t n)
{
    if (fseek(fp, (long)off, SEEK_SET)) return -1;
    return fread(buf, 1, n, fp) == n ? 0 : -1;
}

static uint64_t vint(const uint8_t *p, size_t n, size_t *i)
{
    uint64_t v = 0;
    int sh = 0;
    while (*i < n && sh < 63) {
        uint8_t b = p[(*i)++];
        v |= (uint64_t)(b & 0x7F) << sh;
        sh += 7;
        if (!(b & 0x80)) break;
    }
    return v;
}

static int scan_rar4(struct rar *r, char *err, size_t errlen)
{
    uint64_t pos = 7;
    uint8_t h[64];
    for (int guard = 0; guard < 100000; guard++) {
        if (rd(r->fp, pos, h, 7)) break;
        uint8_t type = h[2];
        uint16_t flags = (uint16_t)(h[3] | h[4] << 8), size = (uint16_t)(h[5] | h[6] << 8);
        if (size < 7) break;
        uint64_t add_size = 0;
        if (type == 0x73 && (flags & 0x80)) { ksnprintf(err, errlen, "the archive is encrypted"); return -1; }
        if (type == 0x74) {
            uint8_t fh[32 + 512];
            size_t want = size < sizeof(fh) ? size : sizeof(fh);
            if (rd(r->fp, pos, fh, want)) break;
            uint64_t pack = (uint32_t)(fh[7] | fh[8] << 8 | fh[9] << 16 | (uint32_t)fh[10] << 24);
            uint8_t method = fh[25];
            uint16_t nsize = (uint16_t)(fh[26] | fh[27] << 8);
            size_t noff = 32;
            if (flags & 0x100) {
                pack |= (uint64_t)(fh[32] | fh[33] << 8 | fh[34] << 16 | (uint32_t)fh[35] << 24) << 32;
                noff += 8;
            }
            char name[192];
            size_t nl = nsize < sizeof(name) - 1 ? nsize : sizeof(name) - 1;
            if (noff + nl > want) nl = want > noff ? want - noff : 0;
            memcpy(name, fh + noff, nl);
            name[nl] = 0;
            if (flags & 0x04) { ksnprintf(err, errlen, "the archive is encrypted"); return -1; }
            if (!(flags & 0xE0) || (flags & 0xE0) != 0xE0)        /* not a directory */
                add(r, name, pos + size, pack, method == 0x30);
            add_size = pack;
        } else if (flags & 0x8000) {
            uint8_t a[4];
            if (rd(r->fp, pos + 7, a, 4)) break;
            add_size = (uint32_t)(a[0] | a[1] << 8 | a[2] << 16 | (uint32_t)a[3] << 24);
        }
        if (type == 0x7B) break;
        pos += size + add_size;
    }
    return 0;
}

static int scan_rar5(struct rar *r, char *err, size_t errlen)
{
    uint64_t pos = 8;
    uint8_t buf[1024];
    for (int guard = 0; guard < 100000; guard++) {
        uint8_t pre[16];
        if (rd(r->fp, pos, pre, sizeof(pre))) break;
        size_t i = 4;
        uint64_t hsize = vint(pre, sizeof(pre), &i);
        if (!hsize || hsize > sizeof(buf)) {
            if (hsize > sizeof(buf)) { pos += i + hsize; continue; }
            break;
        }
        uint64_t hstart = pos + i;
        if (rd(r->fp, hstart, buf, (size_t)hsize)) break;
        size_t k = 0;
        uint64_t type = vint(buf, hsize, &k), hflags = vint(buf, hsize, &k);
        uint64_t extra = 0, data = 0;
        if (hflags & 1) extra = vint(buf, hsize, &k);
        if (hflags & 2) data = vint(buf, hsize, &k);
        (void)extra;
        if (type == 4) { ksnprintf(err, errlen, "the archive is encrypted"); return -1; }
        if (type == 2) {
            uint64_t fflags = vint(buf, hsize, &k);
            (void)vint(buf, hsize, &k);                      /* unpacked size */
            (void)vint(buf, hsize, &k);                      /* attributes */
            if (fflags & 2) k += 4;
            if (fflags & 4) k += 4;
            uint64_t comp = vint(buf, hsize, &k);
            (void)vint(buf, hsize, &k);                      /* host OS */
            uint64_t nl = vint(buf, hsize, &k);
            char name[192];
            size_t c = nl < sizeof(name) - 1 ? (size_t)nl : sizeof(name) - 1;
            if (k + c > hsize) c = hsize > k ? hsize - k : 0;
            memcpy(name, buf + k, c);
            name[c] = 0;
            bool dir = fflags & 1;
            unsigned method = (unsigned)((comp >> 7) & 7);
            if (!dir) add(r, name, hstart + hsize, data, method == 0);
        }
        if (type == 5) break;
        pos = hstart + hsize + data;
    }
    return 0;
}

static struct rar *g_sort;
static int by_name(const void *a, const void *b)
{
    return doc_natcmp(g_sort->e[*(const int *)a].name, g_sort->e[*(const int *)b].name);
}

static int cbr_open(struct doc *d, char *err, size_t errlen)
{
    struct rar *r = calloc(1, sizeof(*r));
    if (!r) return -1;
    d->priv = r;
    d->kind = DOC_FIXED;
    r->fp = fopen(d->path, "rb");
    if (!r->fp) { ksnprintf(err, errlen, "cannot open the file"); return -1; }
    uint8_t sig[8];
    if (rd(r->fp, 0, sig, 8) || memcmp(sig, "Rar!\x1a\x07", 6)) { ksnprintf(err, errlen, "not a RAR archive"); return -1; }
    if ((sig[6] == 1 ? scan_rar5(r, err, errlen) : scan_rar4(r, err, errlen)) < 0) return -1;
    r->page = malloc(sizeof(int) * (size_t)(r->n ? r->n : 1));
    if (!r->page) return -1;
    int compressed = 0;
    for (int i = 0; i < r->n; i++) {
        if (!doc_is_image_name(r->e[i].name)) continue;
        if (!r->e[i].stored) { compressed++; continue; }
        r->page[r->npages++] = i;
    }
    if (!r->npages) {
        if (compressed)
            ksnprintf(err, errlen, "this CBR packs its pages with RAR compression, which GlyphexOS cannot unpack; "
                      "convert it to CBZ (e.g. with Calibre or KCC)");
        else
            ksnprintf(err, errlen, "no images in the archive");
        return -1;
    }
    if (compressed) LOGW("%s: %d RAR-compressed pages skipped", d->path, compressed);
    g_sort = r;
    qsort(r->page, (size_t)r->npages, sizeof(int), by_name);
    r->w = calloc((size_t)r->npages, sizeof(float));
    r->h = calloc((size_t)r->npages, sizeof(float));
    return r->w && r->h ? 0 : -1;
}

static void cbr_close(struct doc *d)
{
    struct rar *r = d->priv;
    if (r->fp) fclose(r->fp);
    free(r->e); free(r->page); free(r->w); free(r->h);
    free(r);
    d->priv = NULL;
}

static int cbr_count(struct doc *d) { return ((struct rar *)d->priv)->npages; }

static void *page_data(struct rar *r, int i, size_t *len)
{
    const struct rent *e = &r->e[r->page[i]];
    if (e->size > (64u << 20)) return NULL;
    uint8_t *b = malloc((size_t)e->size + 1);
    if (!b || rd(r->fp, e->off, b, (size_t)e->size)) { free(b); return NULL; }
    *len = (size_t)e->size;
    return b;
}

static bool cbr_size(struct doc *d, int i, float *w, float *h)
{
    struct rar *r = d->priv;
    if (i < 0 || i >= r->npages) return false;
    if (!r->w[i]) {
        size_t len;
        uint8_t *data = page_data(r, i, &len);
        int iw = 0, ih = 0, c = 0;
        if (data && stbi_info_from_memory(data, (int)len, &iw, &ih, &c)) { r->w[i] = (float)iw; r->h[i] = (float)ih; }
        else { r->w[i] = 1072; r->h[i] = 1448; }
        free(data);
    }
    *w = r->w[i]; *h = r->h[i];
    return true;
}

static struct gfx_image *cbr_render(struct doc *d, int i, float scale, char *err, size_t errlen)
{
    struct rar *r = d->priv;
    size_t len;
    uint8_t *data = page_data(r, i, &len);
    if (!data) { ksnprintf(err, errlen, "cannot read page %d", i + 1); return NULL; }
    struct gfx_image *img = gfx_image_decode(data, len, err, errlen);
    free(data);
    if (!img) return NULL;
    int tw = (int)(img->w * scale + 0.5f), th = (int)(img->h * scale + 0.5f);
    if (tw < 1 || th < 1 || (abs(tw - img->w) <= 1 && abs(th - img->h) <= 1)) return img;
    struct gfx_image *s = gfx_image_scale(img, tw, th);
    gfx_image_free(img);
    return s;
}

const struct doc_ops doc_cbr_ops = {
    .format = "cbr", .open = cbr_open, .close = cbr_close, .page_count = cbr_count,
    .page_size = cbr_size, .render = cbr_render,
};

/* ------------------------------------------------------------ the pages for the gray converter (grayscale.c) */

struct cbr_pages { struct doc d; };

struct cbr_pages *cbr_pages_open(const char *path, char *err, size_t errlen)
{
    struct cbr_pages *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    doc_set(c->d.path, sizeof(c->d.path), path);
    if (cbr_open(&c->d, err, errlen) < 0) {
        if (c->d.priv) cbr_close(&c->d);
        free(c);
        return NULL;
    }
    return c;
}
int cbr_pages_count(struct cbr_pages *c) { return cbr_count(&c->d); }
const char *cbr_pages_name(struct cbr_pages *c, int i)
{
    struct rar *r = c->d.priv;
    return i >= 0 && i < r->npages ? r->e[r->page[i]].name : "";
}
void *cbr_pages_read(struct cbr_pages *c, int i, size_t *len)
{
    struct rar *r = c->d.priv;
    return i >= 0 && i < r->npages ? page_data(r, i, len) : NULL;
}
void cbr_pages_close(struct cbr_pages *c) { cbr_close(&c->d); free(c); }
