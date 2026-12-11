/*
 * GlyphexOS - 2D graphics for the UI: proportional text, shapes, images.
 *
 * Everything draws into the framebuffer (glyphex/fb.h) in logical
 * coordinates and marks the area as damaged; call fb_refresh() to show it.
 * Gray levels: 0 = black .. 255 = white (the panel shows 16 levels).
 */
#ifndef GLYPHEX_GFX_H
#define GLYPHEX_GFX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <glyphex/font.h>

/* ---- fonts ---- */
/* Closest available size of a family ("sans"). Never NULL. */
const struct pfont *gfx_font(const char *family, int size, bool bold);
int  gfx_line_height(const struct pfont *f);          /* ascent + descent */

/* Decode one UTF-8 code point; advances *s. Invalid bytes give U+FFFD. */
uint32_t utf8_next(const char **s);

/* Text. (x, y) is the top-left of the line box. Returns the advance in px.
 * Only the glyph pixels are drawn (alpha-blended over what is there). */
int  gfx_text(int x, int y, const struct pfont *f, const char *utf8, uint8_t gray);
int  gfx_text_n(int x, int y, const struct pfont *f, const char *utf8, size_t nbytes, uint8_t gray);
int  gfx_text_width(const struct pfont *f, const char *utf8);
/* Pure black/white text from now on (no anti-aliasing), so the area can be
 * shown with the fast two-level waveforms. Returns the previous state. */
bool gfx_set_mono(bool on);
int  gfx_text_width_n(const struct pfont *f, const char *utf8, size_t nbytes);
/* Bytes of utf8 that fit in max_w pixels (whole code points). */
size_t gfx_text_fit(const struct pfont *f, const char *utf8, int max_w);
/* Draw, shortened with "…" if wider than max_w. Returns the width drawn. */
int  gfx_text_ellipsis(int x, int y, const struct pfont *f, const char *utf8, int max_w, uint8_t gray);
/* Word-wrap into at most max_lines lines of max_w px; the last line gets an
 * ellipsis if text remains. Returns the number of lines drawn. If draw is
 * false nothing is drawn (measure only). line_gap: extra pixels per line. */
int  gfx_text_wrap(int x, int y, const struct pfont *f, const char *utf8, int max_w, int max_lines,
                   int line_gap, uint8_t gray, bool draw);

/* ---- shapes ---- */
void gfx_fill_rrect(int x, int y, int w, int h, int r, uint8_t gray);       /* rounded rect */
void gfx_rrect(int x, int y, int w, int h, int r, int t, uint8_t gray);     /* outline, thickness t */
void gfx_line(int x0, int y0, int x1, int y1, int t, uint8_t gray);
void gfx_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint8_t gray);

/* ---- images ---- */
struct gfx_image {
    int      w, h;
    uint8_t *gray;           /* w*h, 0 = black */
    uint8_t *alpha;          /* w*h, 255 = opaque; NULL = fully opaque */
};

/* Decode PNG/JPEG/BMP/GIF/PGM from memory (any colour type -> gray). */
struct gfx_image *gfx_image_decode(const void *data, size_t len, char *err, size_t errlen);
struct gfx_image *gfx_image_load(const char *path, char *err, size_t errlen);
/* Area-averaged scaling to exactly w x h. */
struct gfx_image *gfx_image_scale(const struct gfx_image *src, int w, int h);
/* Scale to fit inside w x h keeping the aspect ratio. */
struct gfx_image *gfx_image_fit(const struct gfx_image *src, int w, int h);
void gfx_image_free(struct gfx_image *img);
void gfx_image_draw(const struct gfx_image *img, int x, int y);
/* Draw with every opaque pixel replaced by 'gray' (monochrome icons). */
void gfx_image_draw_tinted(const struct gfx_image *img, int x, int y, uint8_t gray);
/* Save as binary PGM (gray only) - used for cover thumbnails. */
int  gfx_image_save_pgm(const struct gfx_image *img, const char *path);

#endif
