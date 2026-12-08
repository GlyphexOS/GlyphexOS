/*
 * GlyphexOS - PDF engine internals (userspace/doc/pdf).
 *
 *   pdf_obj.c    lexer, objects, cross-reference (tables, streams, repair),
 *                object streams, stream filters, standard encryption
 *   pdf_font.c   fonts: embedded TrueType / OpenType / CFF, substitutes for
 *                the rest, encodings, widths, ToUnicode
 *   pdf_draw.c   anti-aliased rasteriser, content stream interpreter
 *                (paths, text, images, forms), pages, text extraction
 *
 * Coverage targets real-world ebooks and documents: text-heavy PDFs, scanned
 * books (JPEG / Flate images), and simple vector graphics. Not supported:
 * JPEG 2000 and JBIG2 images, shadings (drawn as nothing), blend modes,
 * Type 1 font programs (replaced by metric-compatible fonts), AES-256
 * encryption.
 */
#ifndef GLYPHEX_PDF_H
#define GLYPHEX_PDF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <glyphex/gfx.h>

/* ---------------------------------------------------------------- objects */

enum { P_NULL, P_BOOL, P_INT, P_REAL, P_NAME, P_STRING, P_ARRAY, P_DICT, P_REF, P_STREAM, P_KEYWORD };

typedef struct pobj pobj;
struct pobj {
    uint8_t type;
    union {
        bool b;
        long i;
        double r;
        struct { char *s; int len; } str;            /* names, strings, keywords */
        struct { pobj **v; int n; } arr;
        struct { char **k; pobj **v; int n; } dict;
        struct { int num, gen; } ref;
    } u;
    /* streams: the dictionary is u.dict; data location in the file */
    long stream_off, stream_len;
    int num, gen;                                     /* object number (for decryption) */
};

struct arena;
struct arena *arena_new(void);
void  arena_free(struct arena *a);
void *arena_alloc(struct arena *a, size_t n);

struct xref_ent { long off; int gen; uint8_t type; int stm; };   /* type 0 free, 1 normal, 2 compressed */

struct pdf_font;

struct pdf {
    uint8_t *data;
    size_t len;
    struct arena *arena;                 /* objects that live as long as the document */
    struct xref_ent *xref;
    int nxref;
    pobj **cache;                        /* loaded objects by number */
    pobj *trailer;
    pobj **pages;                        /* page dictionaries */
    pobj **page_res;                     /* inherited resources */
    float (*page_box)[4];
    int *page_rot;
    int npages, pages_cap;
    /* encryption */
    bool encrypted;
    int crypt_v, crypt_r, key_len;
    bool aes;
    uint8_t key[32];
    /* fonts by dictionary */
    struct font_cache { pobj *dict; struct pdf_font *font; } *fonts;
    int nfonts;
    int depth;                           /* object resolution depth guard */
};

/* lexer / parser over a byte range */
struct lex { const uint8_t *p, *end; struct pdf *pdf; struct arena *a; };
pobj *pdf_parse_obj(struct lex *L);                  /* NULL at end */
pobj *pdf_new(struct arena *a, int type);

/* access */
pobj *pdf_resolve(struct pdf *pdf, pobj *o);         /* follows references */
pobj *pdf_get(struct pdf *pdf, pobj *dict, const char *key);    /* resolved */
pobj *pdf_dict_raw(pobj *dict, const char *key);                 /* not resolved */
bool  pdf_is_name(pobj *o, const char *name);
double pdf_num(pobj *o, double def);
long  pdf_int(pobj *o, long def);
pobj *pdf_load(struct pdf *pdf, int num);

/* stream data, decoded (filters applied, except image codecs DCT/JPX/JBIG2,
 * which are reported in *codec). malloc'd, caller frees. */
uint8_t *pdf_stream(struct pdf *pdf, pobj *stm, size_t *len, const char **codec);

int  pdf_open_mem(struct pdf *pdf, uint8_t *data, size_t len, char *err, size_t errlen);
void pdf_close_mem(struct pdf *pdf);

/* ---------------------------------------------------------------- fonts */

struct tface;
struct pdf_font {
    pobj *dict;
    struct tface *face;          /* NULL: nothing drawable */
    bool cid;                    /* two-byte codes (Type0, Identity) */
    bool symbolic;
    bool substitute;             /* not embedded: a stand-in face */
    bool type3;
    pobj *t3_procs, *t3_res;     /* Type 3 */
    float t3_matrix[6];
    float widths[256];           /* simple fonts: advance in 1/1000 em */
    float dw;                    /* CID default width */
    struct { int c0, c1; float w; } *cidw;
    int ncidw;
    uint16_t gid[256];           /* simple fonts: code -> glyph */
    uint16_t *cid2gid;           /* CID fonts with a CIDToGIDMap stream */
    int ncid2gid;
    uint32_t uni[256];           /* simple: code -> Unicode (text extraction, substitutes) */
    struct { uint32_t c0, c1, u; } *tou;               /* ToUnicode ranges */
    int ntou;
    float sub_scale;             /* substitutes: width scaling is done per glyph */
};

struct pdf_font *pdf_font_load(struct pdf *pdf, pobj *fontdict);
void  pdf_font_free(struct pdf_font *f);
/* Decode the next character code from a string: returns bytes consumed. */
int   pdf_font_next(struct pdf_font *f, const uint8_t *s, int n, uint32_t *code);
float pdf_font_width(struct pdf_font *f, uint32_t code);      /* 1/1000 text space */
int   pdf_font_glyph(struct pdf_font *f, uint32_t code);      /* glyph index in face, -1 none */
uint32_t pdf_font_unicode(struct pdf_font *f, uint32_t code); /* 0 unknown */

/* CCITT G3/G4 fax data -> packed 1-bit rows (1 = white unless black_is_1). */
uint8_t *ccitt_decode(const uint8_t *in, size_t n, int K, int columns, int rows, bool black_is_1, bool byte_align,
                      bool eol, size_t *outlen);

/* ---------------------------------------------------------------- crypto */
void md5(const uint8_t *data, size_t len, uint8_t out[16]);
void rc4(const uint8_t *key, int keylen, uint8_t *data, size_t len);
/* AES-CBC decrypt in place (data begins with the 16-byte IV). Returns plain length. */
size_t aes_cbc_decrypt(const uint8_t *key, int keylen, uint8_t *data, size_t len);

#endif
