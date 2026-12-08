/*
 * GlyphexOS - the book library: EPUB files under ~/Books with their
 * metadata (title, author, cover). See docs/sdk/lua-api.md (gx.books).
 */
#ifndef GLYPHEX_BOOKS_H
#define GLYPHEX_BOOKS_H

#include <stdbool.h>
#include <stdint.h>
#include <glyphex/gfx.h>

struct book {
    char     path[224];
    char     title[160];
    char     author[96];
    char     format[8];       /* "epub" */
    uint32_t size;
    uint64_t mtime;
    bool     has_cover;
    char     cover_href[160]; /* inside the archive */
};

/* Scan ~/Books recursively (metadata cached in memory by path+mtime+size).
 * Returns the number of books. */
int  books_scan(void);
int  books_count(void);
const struct book *books_at(int index);
const struct book *books_find(const char *path);
/* Cover scaled to fit w x h (disk-cached under ~/.cache/glyphex/covers).
 * Caller frees with gfx_image_free. NULL if there is no cover. */
struct gfx_image *books_cover(const char *path, int w, int h);

#endif
