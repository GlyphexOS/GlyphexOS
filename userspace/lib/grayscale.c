/*
 * GlyphexOS - the gray converter (include/glyphex/grayscale.h).
 */
#define LOG_TAG "gray"
#include <glyphex/grayscale.h>
#include <glyphex/gfx.h>
#include <glyphex/zip.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

int stbi_info_from_memory(const unsigned char *buffer, int len, int *x, int *y, int *comp);
unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len);
/* CBR pages (userspace/doc/doc_cbr.c) */
struct cbr_pages;
struct cbr_pages *cbr_pages_open(const char *path, char *err, size_t errlen);
int         cbr_pages_count(struct cbr_pages *c);
const char *cbr_pages_name(struct cbr_pages *c, int i);
void       *cbr_pages_read(struct cbr_pages *c, int i, size_t *len);
void        cbr_pages_close(struct cbr_pages *c);

static bool is_jpeg(const uint8_t *d, size_t n) { return n > 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF; }
static bool is_png(const uint8_t *d, size_t n) { return n > 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8); }

/* Percentile stretch: 0.5 % of the pixels may clip at each end. */
static void stretch(struct gfx_image *im)
{
    size_t n = (size_t)im->w * (size_t)im->h, hist[256] = { 0 }, clip = n / 200, s;
    for (size_t i = 0; i < n; i++) hist[im->gray[i]]++;
    int lo = 0, hi = 255;
    for (s = 0; lo < 255 && (s += hist[lo]) <= clip; lo++) {}
    for (s = 0; hi > 0 && (s += hist[hi]) <= clip; hi--) {}
    if (hi - lo < 24 || (lo == 0 && hi == 255)) return;      /* flat pictures would only show noise */
    uint8_t map[256];
    for (int i = 0; i < 256; i++) {
        int v = (i - lo) * 255 / (hi - lo);
        map[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    for (size_t i = 0; i < n; i++) im->gray[i] = map[im->gray[i]];
}

int gray_convert_mem(const void *data, size_t len, const struct gray_opts *o, uint8_t **out, size_t *out_len,
                     struct gray_info *info, char *err, size_t errlen)
{
    static const struct gray_opts defaults;
    if (!o) o = &defaults;
    struct gray_info dummy;
    if (!info) info = &dummy;
    memset(info, 0, sizeof(*info));
    info->bytes_in = len;
    *out = NULL;
    const uint8_t *d = data;
    bool jpeg = is_jpeg(d, len), png = is_png(d, len);
    if (o->keep_type && !jpeg && !png) { ksnprintf(err, errlen, "only JPEG and PNG can be rewritten in place"); return GRAY_FAILED; }
    int w = 0, h = 0, comp = 0;
    if ((jpeg || png) && stbi_info_from_memory(d, (int)len, &w, &h, &comp)) {
        bool fits = (!o->max_w || w <= o->max_w) && (!o->max_h || h <= o->max_h);
        if (comp <= 2 && fits && !o->contrast) {
            info->w = w; info->h = h;
            info->bytes_out = len;
            info->ext = jpeg ? "jpg" : "png";
            return GRAY_ALREADY;
        }
    }
    struct gfx_image *im = gfx_image_decode(data, len, err, errlen);      /* straight to gray; upright (EXIF) */
    if (!im) return GRAY_FAILED;
    int tw = im->w, th = im->h;
    if (o->max_w > 0 && tw > o->max_w) { th = (int)((int64_t)th * o->max_w / tw); tw = o->max_w; }
    if (o->max_h > 0 && th > o->max_h) { tw = (int)((int64_t)tw * o->max_h / th); th = o->max_h; }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    if (tw != im->w || th != im->h) {
        struct gfx_image *s = gfx_image_scale(im, tw, th);
        gfx_image_free(im);
        im = s;
        if (!im) { ksnprintf(err, errlen, "out of memory"); return GRAY_FAILED; }
    }
    size_t n = (size_t)im->w * (size_t)im->h;
    bool alpha = false;
    if (im->alpha) for (size_t i = 0; i < n && !alpha; i++) alpha = im->alpha[i] != 255;
    if (o->contrast) stretch(im);
    if (png || alpha) {
        int l = 0;
        if (alpha) {
            uint8_t *ga = malloc(2 * n);
            if (ga) {
                for (size_t i = 0; i < n; i++) { ga[2 * i] = im->gray[i]; ga[2 * i + 1] = im->alpha[i]; }
                *out = png_encode_gray(ga, im->w, im->h, im->w * 2, 2, &l);
                free(ga);
            }
        } else *out = png_encode_gray(im->gray, im->w, im->h, im->w, 1, &l);
        *out_len = (size_t)l;
        info->ext = "png";
    } else {
        *out = jpeg_encode_gray(im->gray, im->w, im->h, o->quality ? o->quality : 85, out_len);
        info->ext = "jpg";
    }
    info->w = im->w; info->h = im->h;
    gfx_image_free(im);
    if (!*out) { ksnprintf(err, errlen, "out of memory"); return GRAY_FAILED; }
    info->bytes_out = *out_len;
    return GRAY_DONE;
}

/* ------------------------------------------------------------ files */

static uint8_t *read_all(const char *path, size_t *len, char *err, size_t errlen)
{
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0 || fstat(fd, &st) < 0) { if (fd >= 0) close(fd); ksnprintf(err, errlen, "cannot open the file"); return NULL; }
    uint8_t *b = NULL;
    if (st.st_size <= 0) ksnprintf(err, errlen, "the file is empty");
    else if (st.st_size > 64 * 1024 * 1024) ksnprintf(err, errlen, "the file is too large");
    else if (!(b = malloc((size_t)st.st_size))) ksnprintf(err, errlen, "out of memory");
    size_t got = 0;
    while (b && got < (size_t)st.st_size) {
        ssize_t r = read(fd, b + got, (size_t)st.st_size - got);
        if (r <= 0) { free(b); b = NULL; ksnprintf(err, errlen, "read error"); break; }
        got += (size_t)r;
    }
    close(fd);
    *len = got;
    return b;
}

static int write_all(int fd, const void *p, size_t n)
{
    size_t put = 0;
    while (put < n) {
        ssize_t r = write(fd, (const char *)p + put, n - put);
        if (r <= 0) return -1;
        put += (size_t)r;
    }
    return 0;
}

/* The finished temporary file takes the name of the destination. */
static int commit(const char *tmp, const char *dst)
{
    if (rename(tmp, dst) == 0) return 0;
    unlink(dst);                                            /* a file system that does not replace */
    return rename(tmp, dst);
}

int gray_convert_file(const char *src, const char *dst, const struct gray_opts *o, struct gray_info *info,
                      char *real_dst, size_t real_len, char *err, size_t errlen)
{
    struct gray_info local;
    if (!info) info = &local;
    size_t len = 0, out_len = 0;
    uint8_t *data = read_all(src, &len, err, errlen), *out = NULL;
    if (!data) return GRAY_FAILED;
    int r = gray_convert_mem(data, len, o, &out, &out_len, info, err, errlen);
    if (r == GRAY_FAILED) { free(data); return r; }
    char path[320], tmp[328];
    const char *base = strrchr(dst, '/');
    base = base ? base + 1 : dst;
    const char *dot = strrchr(base, '.');
    bool right = dot && (!strcasecmp(dot + 1, info->ext) || (!strcmp(info->ext, "jpg") && !strcasecmp(dot + 1, "jpeg")));
    bool known = dot && (right || !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
                         !strcasecmp(dot, ".webp") || !strcasecmp(dot, ".gif") || !strcasecmp(dot, ".bmp"));
    /* never a JPEG called .webp: the extension follows the content */
    if (right) ksnprintf(path, sizeof(path), "%s", dst);
    else ksnprintf(path, sizeof(path), "%.*s.%s", known ? (int)(dot - dst) : (int)strlen(dst), dst, info->ext);
    if (real_dst) ksnprintf(real_dst, real_len, "%s", path);
    if (r == GRAY_ALREADY && !strcmp(src, path)) { free(data); return r; }
    ksnprintf(tmp, sizeof(tmp), "%s.part", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && write_all(fd, out ? out : data, out ? out_len : len) == 0;
    if (fd >= 0 && close(fd) < 0) ok = false;
    free(data);
    free(out);
    if (!ok || commit(tmp, path) < 0) { unlink(tmp); ksnprintf(err, errlen, "cannot write the new file (card full?)"); return GRAY_FAILED; }
    return r;
}

/* ------------------------------------------------------------ books */

struct gray_book {
    struct zip *z;
    struct cbr_pages *cbr;
    struct zip_writer *w;
    struct gray_opts o;
    int *order;             /* entries as they lie in the file: "mimetype" stays first in an EPUB */
    int next, total;
    bool epub, finished;
    char dst[256], tmp[264];
    struct gray_book_progress p;
};

static const char *ext_of(const char *path)
{
    const char *s = strrchr(path, '/'), *d = strrchr(s ? s : path, '.');
    return d ? d + 1 : "";
}

bool gray_book_supported(const char *path)
{
    const char *e = ext_of(path);
    return !strcasecmp(e, "epub") || !strcasecmp(e, "kepub") || !strcasecmp(e, "cbz") || !strcasecmp(e, "cbr");
}

static const struct zip *sort_zip;
static int by_offset(const void *a, const void *b)
{
    uint32_t x = zip_offset(sort_zip, *(const int *)a), y = zip_offset(sort_zip, *(const int *)b);
    return x < y ? -1 : x > y;
}

struct gray_book *gray_book_open(const char *src, const char *dst, const struct gray_opts *o, char *err, size_t errlen)
{
    if (!gray_book_supported(src)) { ksnprintf(err, errlen, "only EPUB, CBZ and CBR books can be converted"); return NULL; }
    struct gray_book *b = calloc(1, sizeof(*b));
    if (!b) { ksnprintf(err, errlen, "out of memory"); return NULL; }
    if (o) b->o = *o;
    ksnprintf(b->dst, sizeof(b->dst), "%s", dst);
    ksnprintf(b->tmp, sizeof(b->tmp), "%s.part", dst);
    b->epub = !strcasecmp(ext_of(src), "epub") || !strcasecmp(ext_of(src), "kepub");
    char zerr[96] = "";
    b->z = zip_open(src, zerr, sizeof(zerr));                 /* a .cbr is often a ZIP, and the other way round */
    if (!b->z && !b->epub) b->cbr = cbr_pages_open(src, err, errlen);
    if (!b->z && !b->cbr) {
        if (b->epub || !err[0]) ksnprintf(err, errlen, "cannot open the book: %s", zerr);
        gray_book_close(b);
        return NULL;
    }
    b->total = b->z ? zip_count(b->z) : cbr_pages_count(b->cbr);
    if (b->z) {
        if (zip_find(b->z, "META-INF/encryption.xml") >= 0 && zip_find(b->z, "META-INF/rights.xml") >= 0) {
            ksnprintf(err, errlen, "this book is copy-protected; it cannot be changed");
            gray_book_close(b);
            return NULL;
        }
        b->order = malloc(sizeof(int) * (size_t)(b->total ? b->total : 1));
        if (!b->order) { ksnprintf(err, errlen, "out of memory"); gray_book_close(b); return NULL; }
        for (int i = 0; i < b->total; i++) b->order[i] = i;
        sort_zip = b->z;
        qsort(b->order, (size_t)b->total, sizeof(int), by_offset);
    }
    b->w = zip_writer_open(b->tmp);
    if (!b->w) { ksnprintf(err, errlen, "cannot write the new book"); gray_book_close(b); return NULL; }
    b->p.total = b->total;
    return b;
}

static bool picture_name(const char *n)
{
    static const char *const ext[] = { "jpg", "jpeg", "png", "webp", "gif", "bmp", NULL };
    const char *e = ext_of(n);
    for (int i = 0; ext[i]; i++) if (!strcasecmp(e, ext[i])) return true;
    return false;
}

int gray_book_step(struct gray_book *b, struct gray_book_progress *p, char *err, size_t errlen)
{
    if (b->finished) { if (p) *p = b->p; return 0; }
    int r = 0;
    if (b->next < b->total) {
        int i = b->order ? b->order[b->next] : b->next;
        const char *name = b->z ? zip_name(b->z, i) : cbr_pages_name(b->cbr, i);
        ksnprintf(b->p.name, sizeof(b->p.name), "%s", name);
        bool pic = picture_name(name), written = false;
        size_t len = 0;
        uint8_t *data = NULL;
        if (pic) {
            data = b->z ? zip_read(b->z, i, &len) : cbr_pages_read(b->cbr, i, &len);
            b->p.bytes_in += len;
        }
        if (data) {
            struct gray_opts o = b->o;
            struct gray_info info;
            char e2[96] = "";
            o.keep_type = b->epub;                          /* the book names the type of every file */
            uint8_t *out = NULL;
            size_t out_len = 0;
            int c = gray_convert_mem(data, len, &o, &out, &out_len, &info, e2, sizeof(e2));
            if (c == GRAY_DONE) {
                /* comics: a WebP page becomes "page.jpg"; the order of the pages follows the name, which stays */
                char nn[256];
                const char *e = ext_of(name);
                bool same = !strcasecmp(e, info.ext) || (!strcmp(info.ext, "jpg") && !strcasecmp(e, "jpeg")) || b->epub;
                if (same) ksnprintf(nn, sizeof(nn), "%s", name);
                else ksnprintf(nn, sizeof(nn), "%.*s%s", (int)(e - name), name, info.ext);
                r = zip_writer_add(b->w, nn, out, out_len);
                written = true;
                b->p.converted++;
                b->p.bytes_out += out_len;
            } else {
                if (c == GRAY_ALREADY) b->p.already++;
                else { b->p.kept++; LOGW("%s: %s left as it is: %s", b->dst, name, e2); }
                b->p.bytes_out += len;
            }
            free(out);
        } else if (pic) b->p.kept++;
        if (!written) r = b->z ? zip_writer_copy(b->w, b->z, i) : data ? zip_writer_add(b->w, name, data, len) : 0;
        free(data);
        b->next++;
        b->p.done = b->next;
    }
    if (r == 0 && b->next >= b->total) {
        r = zip_writer_close(b->w);
        b->w = NULL;
        if (r == 0 && commit(b->tmp, b->dst) < 0) r = -1;
        if (r == 0) {
            b->finished = true;
            LOGI("%s: %d pictures gray, %d were gray already, %d left alone; %lu KB -> %lu KB", b->dst, b->p.converted,
                 b->p.already, b->p.kept, (unsigned long)(b->p.bytes_in / 1024), (unsigned long)(b->p.bytes_out / 1024));
        }
    }
    if (p) *p = b->p;
    if (r < 0) { ksnprintf(err, errlen, "cannot write the new book (card full?)"); return -1; }
    return b->finished ? 0 : 1;
}

void gray_book_close(struct gray_book *b)
{
    if (!b) return;
    if (b->w) zip_writer_close(b->w);
    if (!b->finished) unlink(b->tmp);
    zip_close(b->z);
    if (b->cbr) cbr_pages_close(b->cbr);
    free(b->order);
    free(b);
}
