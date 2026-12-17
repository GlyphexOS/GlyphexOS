/*
 * GlyphexOS - framebuffer and 2D drawing for the E-Ink panel.
 *
 * Drawing uses logical coordinates in the current orientation (portrait by
 * default: 1072 x 1448). The framebuffer itself is kept in the panel's native
 * scan order (1448 x 1072, 8 bpp, 0 = black, 255 = white). Changed areas are
 * tracked and pushed to the panel by fb_flush().
 */
#ifndef GLYPHEX_FB_H
#define GLYPHEX_FB_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <glyphex/font.h>

enum fb_rotation { FB_ROT_0 = 0, FB_ROT_CW = 1, FB_ROT_180 = 2, FB_ROT_CCW = 3 };

#define GRAY_BLACK 0x00
#define GRAY_DARK  0x55
#define GRAY_MID   0x99
#define GRAY_LIGHT 0xDD
#define GRAY_WHITE 0xFF

struct rect { int x, y, w, h; };

int  fb_init(enum fb_rotation rot);
void fb_set_rotation(enum fb_rotation rot);
enum fb_rotation fb_rotation(void);
int  fb_width(void);                 /* logical */
int  fb_height(void);
uint8_t *fb_native(void);            /* native buffer, EPD_WIDTH x EPD_HEIGHT */

void fb_clear(uint8_t gray);
void fb_fill_rect(int x, int y, int w, int h, uint8_t gray);
void fb_invert_rect(int x, int y, int w, int h);   /* 255 - gray in a rectangle (dark-mode menus) */
void fb_rect(int x, int y, int w, int h, int thickness, uint8_t gray);
void fb_hline(int x, int y, int w, int thickness, uint8_t gray);
void fb_fill_circle(int cx, int cy, int r, uint8_t gray);
void fb_circle(int cx, int cy, int r, int thickness, uint8_t gray);
void fb_pixel(int x, int y, uint8_t gray);
/* Clip every drawing call to a rectangle (logical coordinates) until
 * fb_clear_clip(). Used by the web engine for page areas and overflow. */
void fb_set_clip(int x, int y, int w, int h);
void fb_clear_clip(void);
/* Viewport of the calling task: from now on its drawing starts at (x, y),
 * fb_width()/fb_height() return w x h and nothing outside is drawn. Other
 * tasks are not affected. w <= 0 (or the whole screen) switches it off.
 * Apps below the system top bar use it (gx.screen.set_viewport). */
void fb_set_viewport(int x, int y, int w, int h);
bool fb_get_viewport(struct rect *r);   /* false (and the screen) if none */
void fb_drop_viewport(const void *owner_task);
/* Raw pixel access in logical coordinates (no damage tracking; clipped). */
uint8_t fb_peek(int x, int y);
void    fb_poke(int x, int y, uint8_t gray);

/* Text; returns the width drawn in pixels. */
int  fb_text(int x, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg);
int  fb_text_width(const struct font *f, const char *s);
int  fb_text_centered(int cx, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg);
/* Pure black/white text (no anti-aliasing): lets FB_FAST use A2/DU. */
int  fb_text_mono(int x, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg);
int  fb_text_right(int right, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg);

/* Damage tracking. */
void fb_damage(int x, int y, int w, int h);
void fb_damage_all(void);

/*
 * Screen refreshes. Draw, then ask for a refresh of what changed; the refresh
 * policy (docs/display-refresh.md) picks the waveform:
 *
 *  FB_FAST  quick feedback (pen strokes, button presses). Uses A2/DU only if
 *           the changed area is pure black/white, otherwise behaves like
 *           FB_TEXT. Never flashes.
 *  FB_TEXT  normal non-flashing 16-gray update (GL16). Ghosting is tracked;
 *           once enough has built up (stock default: every 6 page turns) the
 *           update is promoted to a flashing GC16 refresh of the affected area.
 *  FB_FULL  flashing GC16 refresh of the whole screen (new screen, cleanup).
 *
 * fb_refresh() is asynchronous: a display task performs the update and
 * merges everything requested while the previous update was running.
 */
/* FB_TYPING: 4-level fast update (DU4, ~260 ms) for keyboards and text being
 * typed; the caller cleans up with FB_TEXT when typing pauses. */
/* FB_CLEAN: flashing GC16 refresh of the changed area only (an on-screen
 * keyboard after a burst of typing): removes the ghosting of fast updates
 * without flashing the whole screen. */
enum fb_refresh_kind { FB_FAST = 0, FB_TEXT = 1, FB_FULL = 2, FB_TYPING = 3, FB_CLEAN = 4 };
void fb_refresh(enum fb_refresh_kind kind);
/* While calm, nothing flashes: full refreshes and ghosting clean-ups are done
 * as FB_TEXT. On from the first picture until the first screen is in use. */
void fb_set_calm(bool on);
bool fb_calm(void);
int  fb_refresh_sync(enum fb_refresh_kind kind);      /* waits until it is on the panel */
bool fb_wait_idle(uint32_t timeout_ms);
int  fb_start_display_task(void);
void fb_load_policy_config(void);                      /* display.* keys from glyphex.conf */
int  fb_format_stats(char *b, size_t n);

/* Low level: push the damaged area now with an explicit waveform (sync). */
int  fb_flush(int role, bool full);

/* Map a logical point to native coordinates (and back). */
void fb_to_native(int lx, int ly, int *nx, int *ny);

#endif
