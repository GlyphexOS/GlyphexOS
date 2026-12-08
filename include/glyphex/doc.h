/*
 * GlyphexOS - document engines: open books, comics and documents of every
 * supported format behind one interface (Lua: gx.doc, docs/sdk/lua-api.md).
 *
 * Two kinds of documents:
 *
 *  - REFLOW (EPUB, KEPUB, MOBI, FB2, TXT, HTML, RTF): the engine exposes the
 *    book as XHTML "spine" items plus resources (CSS, images, fonts) and a
 *    table of contents. The reading manager lays the text out itself, at the
 *    user's font and size. Formats that are not HTML (MOBI, FB2, TXT, RTF)
 *    are converted to XHTML by the engine, so a reading manager only needs
 *    one layout engine.
 *
 *  - FIXED (PDF, CBZ, CBR, images): pages with a fixed size that the engine
 *    renders to gray images at any scale.
 *
 * All engines are read-only and never write next to the book.
 */
#ifndef GLYPHEX_DOC_H
#define GLYPHEX_DOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <glyphex/gfx.h>

enum doc_kind { DOC_REFLOW = 0, DOC_FIXED = 1 };

struct doc_meta {
    char title[160];
    char author[96];
    char language[16];
    char publisher[64];
    char date[24];            /* as given: "1954", "2017-03-01" */
    char identifier[96];      /* ISBN / UUID */
    char series[96];          /* from the book's own metadata, if any */
    char series_index[16];    /* "2", "1.5" */
    char description[512];
    bool rtl;                 /* pages turn right-to-left (manga, Arabic, Hebrew) */
    bool manga;               /* ComicInfo Manga=Yes / EPUB page-progression-direction rtl comics */
    bool fixed_layout;        /* EPUB pre-paginated (comics as EPUB) */
};

struct doc_toc {
    char title[128];
    char href[192];           /* REFLOW: "chapter3.xhtml#sec2" */
    int  page;                /* FIXED: 0-based page, -1 for REFLOW */
    int  level;               /* 0 = top */
};

struct doc;

/* Format id of a file from its name (and contents where needed): "epub",
 * "kepub", "mobi", "azw3", "pdf", "cbz", "cbr", "fb2", "txt", "html", "rtf",
 * "image"; NULL if unsupported. */
const char *doc_format_of(const char *path);
/* All format ids the engines support, NULL-terminated. */
extern const char *const doc_formats[];
/* "book", "comic" or "document" for a format id. */
const char *doc_format_kind(const char *format);
/* Human name: "EPUB", "Comic book (CBZ)" ... */
const char *doc_format_label(const char *format);

struct doc *doc_open(const char *path, char *err, size_t errlen);
/* Metadata only (title, author, series, cover href): engines skip the
 * expensive work (decompressing text, reading page trees). */
struct doc *doc_probe(const char *path, char *err, size_t errlen);
void        doc_close(struct doc *d);
const char *doc_format(const struct doc *d);
enum doc_kind doc_kind(const struct doc *d);
const struct doc_meta *doc_meta(const struct doc *d);

/* Table of contents (both kinds). */
int  doc_toc_count(const struct doc *d);
const struct doc_toc *doc_toc_at(const struct doc *d, int i);

/* REFLOW: reading order and resources. Hrefs are paths inside the book,
 * relative to its root ("OEBPS/ch01.xhtml"). doc_read returns malloc'd data
 * with a terminating NUL (not counted in *len), or NULL. */
int  doc_spine_count(const struct doc *d);
const char *doc_spine_href(const struct doc *d, int i);
bool doc_spine_linear(const struct doc *d, int i);
/* Size of a spine item in bytes (for progress), 0 if unknown. */
size_t doc_item_size(struct doc *d, const char *href);
void *doc_read(struct doc *d, const char *href, size_t *len);
/* Href of the cover image, or NULL. */
const char *doc_cover_href(const struct doc *d);

/* FIXED: pages. Sizes are in the document's units (PDF points, image pixels).
 * doc_render draws page i scaled by 'scale' (output pixels per unit). */
int  doc_page_count(struct doc *d);
bool doc_page_size(struct doc *d, int i, float *w, float *h);
struct gfx_image *doc_render(struct doc *d, int i, float scale, char *err, size_t errlen);
/* Text of a page (PDF), malloc'd UTF-8 or NULL. */
char *doc_page_text(struct doc *d, int i);

/* Cover (or first page) as an image no larger than max_w x max_h. */
struct gfx_image *doc_cover(struct doc *d, int max_w, int max_h);

/* Natural ("human") comparison: "Chapter 9" < "Chapter 10", "01.2" < "01.10". */
int  doc_natcmp(const char *a, const char *b);

/* ---- engine plumbing (userspace/doc/) ---- */
struct doc_ops {
    const char *format;
    int   (*open)(struct doc *d, char *err, size_t errlen);
    void  (*close)(struct doc *d);
    void *(*read)(struct doc *d, const char *href, size_t *len);
    int   (*page_count)(struct doc *d);
    bool  (*page_size)(struct doc *d, int i, float *w, float *h);
    struct gfx_image *(*render)(struct doc *d, int i, float scale, char *err, size_t errlen);
    char *(*page_text)(struct doc *d, int i);
    size_t (*item_size)(struct doc *d, const char *href);    /* REFLOW: bytes of a spine item */
};

struct doc {
    const struct doc_ops *ops;
    char path[320];
    char format[12];
    enum doc_kind kind;
    struct doc_meta meta;
    struct doc_toc *toc;
    int ntoc, toc_cap;
    char **spine;
    bool *linear;
    int nspine, spine_cap;
    char cover[192];
    void *priv;               /* engine state */
    bool probe;               /* opened by doc_probe: metadata only */
};

/* Helpers for engines. */
void doc_add_spine(struct doc *d, const char *href, bool linear);
void doc_add_toc(struct doc *d, const char *title, const char *href, int page, int level);
void doc_set(char *dst, size_t n, const char *src);
/* Decode XML/HTML character entities in place-safe copy (src -> dst). */
size_t doc_xml_text(char *dst, size_t n, const char *s, const char *e);
/* Resolve 'rel' against the directory of 'base' ("a/b.xhtml" + "../c.png" -> "c.png"). */
void doc_resolve(char *out, size_t n, const char *base, const char *rel);

extern const struct doc_ops doc_epub_ops, doc_mobi_ops, doc_fb2_ops, doc_txt_ops, doc_html_ops,
                            doc_rtf_ops, doc_cbz_ops, doc_cbr_ops, doc_pdf_ops, doc_image_ops;

#endif
