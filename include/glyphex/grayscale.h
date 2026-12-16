/*
 * GlyphexOS - turning colour pictures into gray ones (docs/sdk/grayscale.md).
 *
 * The screen shows 16 levels of gray, so colour in a picture file is only
 * weight: a gray JPEG is smaller and, above all, decodes in a fraction of the
 * time. This is the system's one converter: profile pictures go through it,
 * apps reach it as gx.gray, and the Greyscale app is a screen on top of it.
 *
 *   JPEG -> JPEG with a single component; PNG -> 8-bit gray PNG (transparency
 *   kept); everything else the system can decode (WebP, GIF, BMP, ...) ->
 *   JPEG, or PNG when it has transparency.
 *
 * Sources are read completely before anything is written, and the result
 * appears under its name only when it is complete (a temporary file is
 * renamed), so source and destination may be the same file.
 */
#ifndef GLYPHEX_GRAYSCALE_H
#define GLYPHEX_GRAYSCALE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct gfx_image;

struct gray_opts {
    int  max_w, max_h;      /* shrink to fit (0 = keep the size); never enlarges */
    int  quality;           /* JPEG 1..100, 0 = 85 */
    bool contrast;          /* stretch the levels: the darkest becomes black, the lightest white */
    bool keep_type;         /* refuse rather than change the file type (pictures inside a book) */
};

enum { GRAY_FAILED = -1, GRAY_DONE = 0, GRAY_ALREADY = 1 };   /* ALREADY: gray and small enough, nothing to do */

struct gray_info {
    int    w, h;            /* of the result */
    size_t bytes_in, bytes_out;
    const char *ext;        /* "jpg" or "png": what the result is */
};

/* Baseline JPEG with one component. malloc'd; NULL = out of memory. */
uint8_t *jpeg_encode_gray(const uint8_t *gray, int w, int h, int quality, size_t *len);

int gray_convert_mem(const void *data, size_t len, const struct gray_opts *o, uint8_t **out, size_t *out_len,
                     struct gray_info *info, char *err, size_t errlen);
/* dst gets the right extension if it has none of its own ("photo" -> "photo.jpg"); the name used is
 * written to real_dst (NULL = not wanted). */
int gray_convert_file(const char *src, const char *dst, const struct gray_opts *o, struct gray_info *info,
                      char *real_dst, size_t real_len, char *err, size_t errlen);

/* Books: EPUB and CBZ are rewritten entry by entry, only their pictures
 * change; a CBR becomes a CBZ. One picture per step, so the caller can show
 * progress and stop. */
struct gray_book;
struct gray_book_progress {
    int      done, total;               /* entries */
    int      converted, already, kept;  /* pictures: made gray / were gray / left alone (unknown or damaged) */
    uint64_t bytes_in, bytes_out;       /* of the pictures */
    char     name[128];                 /* the entry just finished */
};
bool gray_book_supported(const char *path);
struct gray_book *gray_book_open(const char *src, const char *dst, const struct gray_opts *o, char *err, size_t errlen);
/* 1 = more to do, 0 = finished (dst is complete), -1 = failed (dst untouched). */
int  gray_book_step(struct gray_book *b, struct gray_book_progress *p, char *err, size_t errlen);
void gray_book_close(struct gray_book *b);      /* unfinished: the partial file is deleted */

#endif
