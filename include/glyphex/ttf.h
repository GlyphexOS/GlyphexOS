/*
 * GlyphexOS - TrueType / OpenType text (stb_truetype) for books and PDFs.
 *
 * A *face* is a font file (TrueType outlines or OpenType CFF), loaded once
 * and shared. A *font* is a face at a pixel size with rendering options; it
 * owns a glyph cache. Text is positioned with quarter-pixel precision,
 * kerned (kern table / GPOS pairs), and glyphs missing from a face come from
 * the fallback face (Noto Sans). Faces that have no bold or italic style can
 * be emboldened / slanted synthetically.
 *
 * The font registry indexes /usr/share/fonts and ~/Fonts (TTF/OTF/TTC) by
 * family and style, so readers can offer every installed font.
 *
 * struct gxfont is the common interface used by the Lua API: it is either a
 * built-in bitmap UI font (pfont) or a TrueType font.
 */
#ifndef GLYPHEX_TTF_H
#define GLYPHEX_TTF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <glyphex/font.h>

struct tface;
struct tfont;

#define TTF_SYNTH_BOLD    0x01
#define TTF_SYNTH_ITALIC  0x02

/* Faces (reference counted). */
struct tface *ttf_face_load(const char *path, char *err, size_t errlen);
/* From memory (e.g. a font embedded in an EPUB or PDF). Takes ownership of
 * 'data' (malloc'd) when it returns non-NULL. index: face in a collection. */
struct tface *ttf_face_from_memory(void *data, size_t len, int index, const char *name,
                                   char *err, size_t errlen);
void ttf_face_ref(struct tface *f);
void ttf_face_unref(struct tface *f);
const char *ttf_face_name(const struct tface *f);
bool ttf_face_has(const struct tface *f, uint32_t codepoint);
/* Glyph index lookups for PDF fonts (which address glyphs directly). */
int  ttf_face_glyph_index(const struct tface *f, uint32_t codepoint);
int  ttf_face_glyph_count(const struct tface *f);
int  ttf_face_units_per_em(const struct tface *f);
/* Advance width of a glyph index in font units. */
int  ttf_face_glyph_advance(const struct tface *f, int glyph);

/* Fonts. px is the em size in pixels (fractional allowed). darken: 0 (as
 * designed) .. 4 (much heavier strokes, for light fonts on E Ink). */
struct tfont *ttf_font(struct tface *face, float px, unsigned synth, int darken);
void  ttf_font_free(struct tfont *f);
float ttf_px(const struct tfont *f);
bool  ttf_has(const struct tfont *f, uint32_t codepoint);   /* in this face (not the fallback) */
bool  ttf_has_any(struct tfont *f, uint32_t codepoint);    /* this face or a fallback (emoji, symbols) */
int   ttf_ascent(const struct tfont *f);       /* px, rounded */
int   ttf_descent(const struct tfont *f);
int   ttf_line_gap(const struct tfont *f);
int   ttf_x_height(const struct tfont *f);

/* Width of UTF-8 text in px (fractional, kerned). */
float ttf_width(struct tfont *f, const char *s, size_t n);
/* Draw at (x, y) = top-left of the line box (baseline = y + ascent).
 * x may be fractional. Returns the advance. */
float ttf_draw(struct tfont *f, float x, int y, const char *s, size_t n, uint8_t gray);
/* Bytes of s (whole code points) that fit in max_w px. */
size_t ttf_fit(struct tfont *f, const char *s, size_t n, float max_w);

/* Draw one glyph by index with an arbitrary 2x2 transform (PDF text):
 * pixel = origin + [a b; c d] * (glyph units * scale). Into an 8-bit
 * coverage callback so the caller can composite anywhere. */
/* Same, as a malloc'd coverage bitmap (w x h at device x0, y0). */
uint8_t *ttf_glyph_bitmap(struct tface *face, int glyph, const float m[6], int *x0, int *y0, int *w, int *h);
typedef void (*ttf_span_fn)(void *ctx, int x, int y, int len, const uint8_t *cov);
int  ttf_render_glyph(struct tface *face, int glyph, const float m[6], ttf_span_fn fn, void *ctx);

/* ---- font registry ---- */
struct ttf_family {
    char name[48];                 /* "Noto Serif" */
    char path[4][160];             /* regular, bold, italic, bold italic ("" = missing) */
    bool user;                     /* from ~/Fonts */
};
int  ttf_registry_scan(void);      /* returns the number of families */
int  ttf_registry_count(void);
const struct ttf_family *ttf_registry_at(int i);
const struct ttf_family *ttf_registry_find(const char *name);   /* case-insensitive */
/* A font of a family and style, synthesising missing bold/italic. NULL if
 * the family is unknown. Caller frees with ttf_font_free. */
struct tfont *ttf_family_font(const char *family, float px, bool bold, bool italic, int darken);

/* ---- common font interface (Lua API) ---- */
struct gxfont {
    const struct pfont *pf;        /* built-in bitmap font, or */
    struct tfont *tf;              /* TrueType font */
};
int    gxf_height(const struct gxfont *f);
int    gxf_ascent(const struct gxfont *f);
int    gxf_size(const struct gxfont *f);
int    gxf_width(const struct gxfont *f, const char *s, size_t n);
size_t gxf_fit(const struct gxfont *f, const char *s, int max_w);
int    gxf_text(const struct gxfont *f, int x, int y, const char *s, size_t n, uint8_t gray);
int    gxf_text_ellipsis(const struct gxfont *f, int x, int y, const char *s, int max_w, uint8_t gray);
int    gxf_text_wrap(const struct gxfont *f, int x, int y, const char *s, int max_w, int max_lines,
                     int line_gap, uint8_t gray, bool draw);
/* The same, lines against the right edge (right-to-left paragraphs always are). */
int    gxf_text_wrap_align(const struct gxfont *f, int x, int y, const char *s, int max_w, int max_lines,
                           int line_gap, uint8_t gray, bool draw, bool right);
size_t gxf_break(const char *s, size_t fit, size_t avail);      /* where to end a line */

#endif
