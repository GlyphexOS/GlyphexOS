/*
 * GlyphexOS - ComfortLight PRO front light (TI LM3630A, warm + cold banks).
 *
 * Applications use the percentage API (frontlight_set_level), which follows
 * the stock firmware: a brightness percentage 1..100 and a colour are looked
 * up in the factory calibration tables from the NTX firmware blob (see
 * drivers/frontlight/fl_curve.c). frontlight_set() is the raw register
 * interface used by the self test.
 */
#ifndef GLYPHEX_FRONTLIGHT_H
#define GLYPHEX_FRONTLIGHT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* On-card location of the NTX firmware blob holding the calibration. */
#define NTXFW_SECTOR   1030
#define NTXFW_SECTORS  20

struct fl_levels {
    uint8_t brt_warm, brt_cold;      /* BRT_A / BRT_B, exponential mapping */
    uint8_t cur_warm, cur_cold;      /* I_A / I_B full-scale current codes (0..31) */
};

int  frontlight_init(void);
bool frontlight_present(void);

/* Stock behaviour: percent 0..100 (0 = off), warmth 0 (cold) .. 100 (warm). */
int  frontlight_set_level(int percent, int warmth);

/* Raw: 0..255 per bank in exponential mode with the default currents; both 0
 * puts the chip to sleep. */
int  frontlight_set(uint8_t warm, uint8_t cold);
void frontlight_get(uint8_t *warm, uint8_t *cold);
int  frontlight_self_test(void);
void frontlight_off(void);

/* Calibration curves (fl_curve.c, pure code, also used by gxsim). */
int  fl_curve_load(const void *ntxfw, size_t len);
bool fl_curve_loaded(void);
const char *fl_curve_name(void);
void fl_curve_lookup(int percent, int warmth, struct fl_levels *out);

#endif
