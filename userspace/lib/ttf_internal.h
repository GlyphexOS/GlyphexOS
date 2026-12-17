/* GlyphexOS - between ttf.c and shape.c (both run with the text lock held). */
#ifndef GLYPHEX_TTF_INTERNAL_H
#define GLYPHEX_TTF_INTERNAL_H

#include <stdint.h>

struct tfont;
struct hb_font_t;

struct hb_font_t *tfont_hb(struct tfont *f);             /* in font units */
float tfont_scale(const struct tfont *f);                /* px per font unit */
float tfont_bold_extra(const struct tfont *f);           /* px a synthetic bold adds to each advance */
struct tfont *tfont_for(struct tfont *f, uint32_t cp);   /* the font or fallback that has cp */

#endif
