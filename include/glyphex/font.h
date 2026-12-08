/*
 * GlyphexOS - monospace 4-bit anti-aliased bitmap fonts (tools/mkfont.py).
 */
#ifndef GLYPHEX_FONT_H
#define GLYPHEX_FONT_H

#include <stdint.h>

struct font {
    uint16_t width;          /* advance = cell width in pixels */
    uint16_t height;         /* cell height (ascent + descent) */
    uint16_t ascent;
    uint16_t stride;         /* bytes per glyph row (2 pixels per byte) */
    uint8_t  first, last;    /* character range */
    const unsigned char *bits;
};

extern const struct font font_small;   /* 24 px */
extern const struct font font_body;    /* 30 px */
extern const struct font font_bold;    /* 30 px bold */
extern const struct font font_title;   /* 64 px bold */

/*
 * Proportional anti-aliased fonts (Noto Sans) for the UI. Each glyph is a
 * tight 4-bit coverage bitmap (2 pixels per byte, high nibble first).
 * Code points: Latin-1 plus common typographic characters, sorted.
 */
struct pglyph {
    uint16_t code;
    uint32_t offset;         /* into bits */
    uint8_t  w, h;           /* bitmap size */
    int8_t   xoff, yoff;     /* bitmap origin relative to the pen (yoff from line top) */
    uint8_t  advance;
};

struct pfont {
    const char *family;
    uint8_t  bold;
    uint16_t size;           /* pixels */
    uint16_t ascent, descent;
    uint16_t count;
    const struct pglyph *glyphs;
    const unsigned char *bits;
};

extern const struct pfont *const pfont_table[];   /* NULL-terminated */

#endif
