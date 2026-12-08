/*
 * GlyphexOS - image-based documents: CBZ comic archives and single images.
 *
 * CBZ: every image in the ZIP is a page, in natural order of the entry names
 * ("page9" before "page10"), skipping macOS metadata. ComicInfo.xml (the
 * ComicRack schema) gives the title, series, number and whether it is manga
 * (read right to left). Pages are decoded on demand and scaled with area
 * averaging; images that already have the requested size (comics converted
 * for this screen, e.g. by KCC) are used as they are.
 */
#define LOG_TAG "comic"
#include "doc_internal.h"
#include <glyphex/zip.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* stb_image is compiled in userspace/lib/gfx.c */
int stbi_info_from_memory(const unsigned char *buffer, int len, int *x, int *y, int *comp);

struct pages {
    struct zip *z;
    int *idx;                 /* zip entry of each page */
    float *w, *h;             /* page sizes, 0 = not known yet */
    int n;
    void *single;             /* image documents: the file */
    size_t single_len;
};

static struct zip *g_sort_zip;
static int by_name(const void *a, const void *b)
{
    return doc_natcmp(zip_name(g_sort_zip, *(const int *)a), zip_name(g_sort_zip, *(const int *)b));
}

static void comicinfo(struct doc *d, const char *xml, size_t len)
{
    struct xml x;
    struct xnode n;
    char buf[160], number[16] = "", volume[16] = "";
    xml_init(&x, xml, len);
    while (xml_next(&x, &n) != X_END) {
        if (n.type != X_OPEN) continue;
        struct doc_meta *m = &d->meta;
        if (xml_is(&n, "Title")) xml_inner_text(&x, &n, m->title, sizeof(m->title));
        else if (xml_is(&n, "Series")) xml_inner_text(&x, &n, m->series, sizeof(m->series));
        else if (xml_is(&n, "Number")) xml_inner_text(&x, &n, number, sizeof(number));
        else if (xml_is(&n, "Volume")) xml_inner_text(&x, &n, volume, sizeof(volume));
        else if (xml_is(&n, "Writer")) xml_inner_text(&x, &n, m->author, sizeof(m->author));
        else if (xml_is(&n, "Publisher")) xml_inner_text(&x, &n, m->publisher, sizeof(m->publisher));
        else if (xml_is(&n, "Year")) xml_inner_text(&x, &n, m->date, sizeof(m->date));
        else if (xml_is(&n, "Summary")) xml_inner_text(&x, &n, m->description, sizeof(m->description));
        else if (xml_is(&n, "LanguageISO")) xml_inner_text(&x, &n, m->language, sizeof(m->language));
        else if (xml_is(&n, "Manga")) {
            xml_inner_text(&x, &n, buf, sizeof(buf));
            if (!strncasecmp(buf, "Yes", 3)) { m->manga = true; m->rtl = !strcasecmp(buf, "YesAndRightToLeft") || !strcasecmp(buf, "Yes"); }
        }
    }
    doc_set(d->meta.series_index, sizeof(d->meta.series_index), number[0] ? number : volume);
}

static int cbz_open(struct doc *d, char *err, size_t errlen)
{
    struct pages *p = calloc(1, sizeof(*p));
    if (!p) return -1;
    d->priv = p;
    d->kind = DOC_FIXED;
    p->z = zip_open(d->path, err, errlen);
    if (!p->z) return -1;
    int total = zip_count(p->z);
    p->idx = malloc(sizeof(int) * (size_t)(total ? total : 1));
    if (!p->idx) return -1;
    for (int i = 0; i < total; i++) {
        const char *nm = zip_name(p->z, i);
        if (doc_is_image_name(nm)) p->idx[p->n++] = i;
        else if (!strcasecmp(nm, "ComicInfo.xml") || (strlen(nm) > 14 && !strcasecmp(nm + strlen(nm) - 14, "/ComicInfo.xml"))) {
            size_t len;
            char *xml = zip_read(p->z, i, &len);
            if (xml) { comicinfo(d, xml, len); free(xml); }
        }
    }
    if (!p->n) { ksnprintf(err, errlen, "no images in the archive"); return -1; }
    g_sort_zip = p->z;
    qsort(p->idx, (size_t)p->n, sizeof(int), by_name);
    p->w = calloc((size_t)p->n, sizeof(float));
    p->h = calloc((size_t)p->n, sizeof(float));
    if (!p->w || !p->h) return -1;
    /* Folders inside the archive become chapters in the table of contents. */
    char last[160] = "";
    for (int i = 0; i < p->n; i++) {
        const char *nm = zip_name(p->z, p->idx[i]);
        const char *slash = strrchr(nm, '/');
        char dir[160] = "";
        if (slash) ksnprintf(dir, sizeof(dir), "%.*s", (int)(slash - nm), nm);
        if (strcmp(dir, last)) {
            const char *leaf = strrchr(dir, '/');
            if (dir[0]) doc_add_toc(d, leaf ? leaf + 1 : dir, "", i, 0);
            doc_set(last, sizeof(last), dir);
        }
    }
    if (d->ntoc < 2) d->ntoc = 0;
    return 0;
}

static void cbz_close(struct doc *d)
{
    struct pages *p = d->priv;
    zip_close(p->z);
    free(p->idx); free(p->w); free(p->h); free(p->single);
    free(p);
    d->priv = NULL;
}

static int pages_count(struct doc *d) { return ((struct pages *)d->priv)->n; }

static void *page_data(struct doc *d, int i, size_t *len)
{
    struct pages *p = d->priv;
    if (p->single) {
        void *c = malloc(p->single_len);
        if (c) { memcpy(c, p->single, p->single_len); *len = p->single_len; }
        return c;
    }
    return zip_read(p->z, p->idx[i], len);
}

static bool pages_size(struct doc *d, int i, float *w, float *h)
{
    struct pages *p = d->priv;
    if (i < 0 || i >= p->n) return false;
    if (!p->w[i]) {
        size_t len;
        void *data = page_data(d, i, &len);
        int iw = 0, ih = 0, comp = 0;
        if (data && stbi_info_from_memory(data, (int)len, &iw, &ih, &comp)) { p->w[i] = (float)iw; p->h[i] = (float)ih; }
        free(data);
        if (!p->w[i]) { p->w[i] = 1072; p->h[i] = 1448; }
    }
    *w = p->w[i];
    *h = p->h[i];
    return true;
}

static struct gfx_image *pages_render(struct doc *d, int i, float scale, char *err, size_t errlen)
{
    struct pages *p = d->priv;
    size_t len;
    void *data = page_data(d, i, &len);
    if (!data) { ksnprintf(err, errlen, "cannot read page %d", i + 1); return NULL; }
    struct gfx_image *img = gfx_image_decode(data, len, err, errlen);
    free(data);
    if (!img) return NULL;
    p->w[i] = (float)img->w;
    p->h[i] = (float)img->h;
    int tw = (int)(img->w * scale + 0.5f), th = (int)(img->h * scale + 0.5f);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    if (abs(tw - img->w) <= 1 && abs(th - img->h) <= 1) return img;
    struct gfx_image *s = gfx_image_scale(img, tw, th);
    gfx_image_free(img);
    if (!s) ksnprintf(err, errlen, "out of memory");
    return s;
}

const struct doc_ops doc_cbz_ops = {
    .format = "cbz", .open = cbz_open, .close = cbz_close, .page_count = pages_count,
    .page_size = pages_size, .render = pages_render,
};

/* ------------------------------------------------------------ single images */

static int image_open(struct doc *d, char *err, size_t errlen)
{
    struct pages *p = calloc(1, sizeof(*p));
    if (!p) return -1;
    d->priv = p;
    d->kind = DOC_FIXED;
    p->single = doc_read_file(d->path, &p->single_len, 64u << 20);
    if (!p->single) { ksnprintf(err, errlen, "cannot read the image"); return -1; }
    p->n = 1;
    p->w = calloc(1, sizeof(float));
    p->h = calloc(1, sizeof(float));
    return p->w && p->h ? 0 : -1;
}

const struct doc_ops doc_image_ops = {
    .format = "image", .open = image_open, .close = cbz_close, .page_count = pages_count,
    .page_size = pages_size, .render = pages_render,
};
