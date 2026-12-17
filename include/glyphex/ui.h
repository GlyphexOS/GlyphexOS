/*
 * GlyphexOS - bring-up user interface (boot status screen, touch test).
 */
#ifndef GLYPHEX_UI_H
#define GLYPHEX_UI_H

#include <stdbool.h>
#include <glyphex/fb.h>

struct button {
    struct rect r;
    const char *label;
};

void ui_draw_button(const struct button *b, bool pressed);
/* Battery percentage + charging state, right-aligned at (right, y); returns its height. */
int  ui_draw_battery(int right, int y);
bool ui_hit(const struct rect *r, int x, int y, int margin);
/* Hit test that accepts a touch if any of the 8 possible touch orientations
 * lands on the rectangle (works before the touch panel is calibrated). */
bool ui_hit_any_orientation(const struct rect *r, uint16_t raw_x, uint16_t raw_y, int margin);

/* Boot screen */
void bootscreen_draw_all(void);           /* full redraw of everything */
void bootscreen_update_item(int id);      /* redraw one status row */
void bootscreen_finish(int ok, int warn, int fail);
const struct button *bootscreen_test_button(void);
const struct button *bootscreen_back_button(void);
const struct button *bootscreen_light_button(void);

/* Boot menu (userspace/ui/bootmenu.c): choose and start a home manager,
 * hardware status, power off. Returns when a home manager should start
 * (pkg set) - never returns without one. */
struct package;
const struct package *bootmenu_run(bool allow_autostart, const char *error);
/* Hardware status screen with the touch test; returns on BACK. */
void hwstatus_screen(void);
void bootscreen_show(void);               /* redraw + GC16 refresh */
void bootscreen_update_battery(void);     /* redraw the battery indicator (EV_BATTERY) */

/* Touch test; returns when the user taps EXIT or presses the power button. */
void touchtest_run(void);

/* Full-screen messages */
/* starting without flashing (userspace/ui/splash.c) */
void ui_draw_logo(int x, int y, int size, uint8_t ink, uint8_t paper);
void splash_draw(void);
void splash_progress(int pct);
void splash_end(void);
bool splash_shown(void);
void panel_state_save(void);
bool panel_state_restore(void);
size_t panel_pack(const uint8_t *img, size_t n, uint8_t *out, size_t room);
bool panel_unpack(const uint8_t *in, size_t len, uint8_t *img, size_t n);

void ui_message(const char *title, const char *line1, const char *line2);   /* waits until shown */

#endif
