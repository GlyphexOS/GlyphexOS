/*
 * GlyphexOS - IOMUXC pin configuration.
 */
#ifndef GLYPHEX_PINMUX_H
#define GLYPHEX_PINMUX_H

#include <stdint.h>

struct pinmux_pin {
    uint16_t mux_reg, conf_reg, input_reg;
    uint8_t  mux_val, input_val;
    uint32_t config;
};

struct pinmux_group {
    const char *name;
    const struct pinmux_pin *pins;
    unsigned count;
};

#define PAD_SION        0x40000000u
#define PAD_NO_PAD_CTL  0x80000000u

extern const struct pinmux_group clarahd_pin_groups[];
extern const unsigned clarahd_pin_group_count;

void pinmux_apply_group(const struct pinmux_group *g);
int  pinmux_apply_named(const char *name);
void pinmux_apply_all(void);
void pinmux_usdhc3_idle(void);               /* Wi-Fi module without power */

#endif
