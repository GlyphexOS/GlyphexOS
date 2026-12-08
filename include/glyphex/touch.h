/*
 * GlyphexOS - Cypress TT21000 (cyttsp5) capacitive touch controller.
 */
#ifndef GLYPHEX_TOUCH_H
#define GLYPHEX_TOUCH_H

#include <stdint.h>
#include <stdbool.h>

struct touch_info {
    bool     present;
    uint16_t vendor, product, version;
    uint16_t res_x, res_y, max_z;
    uint8_t  max_touches;
    uint8_t  electrodes_x, electrodes_y;
};

struct touch_calibration {
    bool swap_xy, invert_x, invert_y;
};

int  touch_init(void);
const struct touch_info *touch_info(void);
void touch_set_calibration(const struct touch_calibration *c);
void touch_get_calibration(struct touch_calibration *c);
/* Convert raw controller coordinates to logical display coordinates. */
void touch_map(uint16_t rx, uint16_t ry, int *x, int *y);
/* All 8 orientation candidates (for orientation-independent hit tests). */
void touch_map_candidates(uint16_t rx, uint16_t ry, int xs[8], int ys[8]);
uint32_t touch_event_count(void);
void     touch_get_stats(uint32_t *reports, uint32_t *errors, uint32_t *recoveries);

#endif
