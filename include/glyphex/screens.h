/*
 * GlyphexOS - the user's own sleep, power-off, restart and lock screens (0.11,
 * userspace/ui/screens.c). which: "sleep", "off", "restart", "lock".
 */
#ifndef GLYPHEX_SCREENS_H
#define GLYPHEX_SCREENS_H

#include <stdbool.h>
#include <stddef.h>

struct gfx_image;

int  screens_image_path(const char *which, char *out, size_t n);    /* 0 = there is a picture */
void screens_text(const char *which, char *out, size_t n);          /* "" = none */
int  screens_set_image(const char *which, const char *src, char *err, size_t errlen);   /* src NULL: remove */
bool screens_custom(const char *which);                             /* a picture or a text */
/* the whole screen (picture, text card); false if the user made nothing for it */
bool screens_draw(const char *which, const char *def_title);
/* only the picture, lightened by fade % (the lock screen's background) */
bool screens_draw_picture(const char *which, int fade);
/* scaled to fill exactly w x h, the middle kept, transparency on white */
struct gfx_image *gfx_image_cover(const struct gfx_image *src, int w, int h);

#endif
