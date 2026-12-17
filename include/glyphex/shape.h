/*
 * GlyphexOS - complex text: right-to-left scripts, joining letters, marks.
 *
 * Latin, Greek, Cyrillic and CJK text is drawn glyph by glyph (ttf.c).
 * Everything else (Arabic, Hebrew, Devanagari, Thai, combining marks, mixed
 * directions) goes through here: SheenBidi orders the text (Unicode
 * Bidirectional Algorithm), HarfBuzz turns each run into positioned glyphs.
 * The base direction comes from the first strong letter; U+200F in front of
 * the text makes it right-to-left.
 */
#ifndef GLYPHEX_SHAPE_H
#define GLYPHEX_SHAPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct tfont;

struct shaped_glyph {
    struct tfont *font;          /* the font itself or one of its fallbacks */
    int      glyph;              /* < 0: nothing to draw */
    float    x, y;               /* pen offset from the start of the line, y up */
    float    advance;
    uint32_t cluster;            /* byte offset of its text */
};

struct shaped {
    struct shaped_glyph *g;
    int   n;
    float width;
    bool  rtl;                   /* base direction */
};

/* Does this text need shaping (false: the fast path is right)? */
bool shape_needed(const char *s, size_t n);
/* Base direction of a piece of text: true when its first strong letter is
 * right-to-left (Arabic, Hebrew, ...). */
bool shape_is_rtl(const char *s, size_t n);
/* Is there any right-to-left letter in it? */
bool shape_has_rtl(const char *s, size_t n);
/* Shape one line. The result belongs to a small cache: valid until the next
 * call; the caller holds the text lock (ttf.c). NULL: out of memory. */
const struct shaped *shape_line(struct tfont *f, const char *s, size_t n);
/* A font goes away: forget what was shaped with it. */
void shape_forget(struct tfont *f);

#endif
