/*
 * GlyphexOS - the library: every book, comic and document under ~/Books
 * (all formats of glyphex/doc.h), with metadata, covers, and series.
 *
 * Series are recognised from, in order of preference:
 *   1. folders: a sub-folder of ~/Books whose files are numbered is a series
 *      named after the folder ("Dune/01 - Dune - Frank Herbert (1965).epub",
 *      "Snow White with the Red Hair/Chapter 04.5.cbz");
 *   2. the book's own metadata (calibre:series, EPUB 3 collections, FB2
 *      sequence, ComicInfo.xml Series/Number).
 * Numbers come from the file name ("01 - ", "0.5 - ", "Chapter 120.2",
 * "Volume-10", "Vol. 3", "Book 2", "#4") or the metadata, and keep their
 * parts: 1.2 < 1.10 < 2, so "Chapter 01.1 ... 01.7, 01.10" and half chapters
 * ("04.5") sort correctly. See docs/sdk/reading-managers.md.
 */
#ifndef GLYPHEX_BOOKS_H
#define GLYPHEX_BOOKS_H

#include <stdbool.h>
#include <stdint.h>
#include <glyphex/gfx.h>

enum series_unit { SU_NONE = 0, SU_BOOK, SU_VOLUME, SU_CHAPTER, SU_PART, SU_ISSUE };

struct book {
    char     path[320];
    char     title[160];
    char     author[96];
    char     format[12];       /* doc format id: "epub", "cbz", ... */
    char     kind[10];         /* "book", "comic", "document" */
    char     language[16];
    char     folder[96];       /* folder under ~/Books ("" = top level) */
    char     series[96];       /* "" = not part of a series */
    char     meta_series[96];  /* series named in the book's metadata */
    char     meta_index[16];
    int32_t  idx_major;        /* number in the series, -1 = none */
    int32_t  idx_minor;        /* ".5" -> 5, -1 = none */
    uint8_t  unit;             /* enum series_unit */
    int16_t  year;
    bool     rtl, manga;
    bool     curated;          /* file named "Title - Author (Year)": the name beats the metadata */
    bool     folder_series;    /* series comes from the folder */
    uint32_t size;
    uint64_t mtime;
    bool     has_cover;
    char     cover_href[160];  /* inside the book; "" for page-based formats (page 1 is the cover) */
};

struct series {
    char name[96];
    char kind[10];             /* kind of most of its books */
    int  count;
    int *books;                /* indices into the library, in reading order */
};

/* Scan ~/Books recursively (metadata cached by path + size + mtime in
 * ~/.cache/glyphex/library.tsv). Returns the number of books. */
int  books_scan(void);
/* Tell every running package that the library changed: what = "files" (files
 * were added or removed, the home manager should call books_scan from its own
 * task) or "scanned" (already rescanned). The scan itself only ever runs in
 * the foreground package's task or with no package running, so readers of
 * books_at() never see the arrays change under them. */
void books_notify(const char *what);
int  books_count(void);
const struct book *books_at(int index);
const struct book *books_find(const char *path);
int  books_index_of(const char *path);
/* "Chapter 4.5", "Book 2", "Volume 10" ("" if not numbered). */
void books_number_label(const struct book *b, char *out, size_t n);

/* Series, sorted by name; each lists its books in reading order. */
int  books_series_count(void);
const struct series *books_series_at(int i);
const struct series *books_series_of(const char *path);
/* Next / previous book in the same series, or NULL. */
const struct book *books_series_next(const char *path, int dir);

/* Cover scaled to fit w x h (disk-cached under ~/.cache/glyphex/covers).
 * Caller frees with gfx_image_free. NULL if there is none. */
struct gfx_image *books_cover(const char *path, int w, int h);

#endif
