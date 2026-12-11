/*
 * Host test of the E-Ink power chip driver (drivers/epdc/tps65185.c) against
 * a model of the TI TPS65185 that behaves like the real chip:
 *   - WAKEUP low = SLEEP: no I2C, PWRUP ignored, registers reset, and the
 *     open-drain PWRGOOD output released (the pin reads high);
 *   - WAKEUP high = STANDBY: I2C after a short delay; PWRUP raises PWRGOOD
 *     about 24 ms later, dropping PWRUP lowers it.
 * The sequence is the reader's: start, screen updates, deep sleep, wake,
 * screen update. Up to 0.9.3 the driver never raised WAKEUP again after
 * sleep, saw PWRGOOD high and reported the rails up while the panel had no
 * voltage: the screen never came back after a long sleep.
 */
#include <glyphex/epdc.h>
#include <glyphex/i2c.h>
#include <glyphex/gpio.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

uint64_t host_now_us = 1000000;
int g_log_errors;

/* ---- the chip model */
static struct {
    int pwrall, wakeup, pwrup, vcom_ctrl;
    uint64_t standby_since, pwrup_since;
    uint8_t reg[0x11];
    int rails_on;                       /* what the panel really gets */
} chip;
static const uint8_t reset_regs[0x11] = {
    [0x02] = 0x23, [0x03] = 0x7d, [0x04] = 0x00, [0x09] = 0xe4, [0x0a] = 0x55, [0x0b] = 0x1e, [0x0c] = 0xe0, [0x10] = 0x66 };
static void chip_reset(void) { memcpy(chip.reg, reset_regs, sizeof(chip.reg)); }
static bool chip_awake(void) { return chip.pwrall && chip.wakeup && host_now_us - chip.standby_since >= 2000; }
static void chip_update(void)
{
    chip.rails_on = chip_awake() && chip.pwrup && host_now_us - chip.pwrup_since >= 24000;
}

void gpio_direction_output(unsigned g, int v) { gpio_set(g, v); }
void gpio_direction_input(unsigned g) { (void)g; }
void gpio_set(unsigned g, int v)
{
    if (g == PIN_EPD_WAKEUP) {
        if (v && !chip.wakeup) { chip.standby_since = host_now_us; chip_reset(); }
        chip.wakeup = v;
    } else if (g == PIN_EPD_PWRALL) chip.pwrall = v;
    else if (g == PIN_EPD_PWRUP) { if (v && !chip.pwrup) chip.pwrup_since = host_now_us; chip.pwrup = v; }
    else if (g == PIN_EPD_VCOM_CTRL) chip.vcom_ctrl = v;
}
int gpio_get(unsigned g)
{
    chip_update();
    if (g == PIN_EPD_PWRGOOD) return chip_awake() ? chip.rails_on : 1;    /* SLEEP: released, pulled high */
    if (g == PIN_EPD_WAKEUP) return chip.wakeup;
    if (g == PIN_EPD_PWRALL) return chip.pwrall;
    return 1;
}
static struct i2c_bus *the_bus = (struct i2c_bus *)1;
struct i2c_bus *i2c_get(int n) { (void)n; return the_bus; }
int i2c_read_reg(struct i2c_bus *b, uint8_t a, uint8_t r, uint8_t *v)
{
    (void)b; host_now_us += 100;
    if (a != 0x68 || !chip_awake() || r > 0x10) return -5;
    if (r == 0x0d) { *v = chip.reg[r] | 0x20; return 0; }     /* thermistor: conversion done */
    if (r == 0x00) { *v = 25; return 0; }
    *v = chip.reg[r];
    return 0;
}
int i2c_write_reg(struct i2c_bus *b, uint8_t a, uint8_t r, uint8_t v)
{
    (void)b; host_now_us += 100;
    if (a != 0x68 || !chip_awake() || r > 0x10) return -5;
    chip.reg[r] = v;
    return 0;
}
int i2c_read_regs(struct i2c_bus *b, uint8_t a, uint8_t r, uint8_t *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) if (i2c_read_reg(b, a, (uint8_t)(r + i), &buf[i])) return -5;
    return 0;
}
static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* What the EPDC does for one screen update. */
static bool screen_update(const char *what)
{
    int t;
    int tr = tps65185_read_temp(&t);
    int r = tps65185_power_up();
    chip_update();
    bool lit = r == 0 && chip.rails_on && chip.vcom_ctrl;
    fprintf(stderr, "-- %s: temperature %s, power_up %d, panel voltage %s\n", what, tr ? "FAILED" : "ok", r,
            lit ? "ON" : "OFF");
    if (r == 0) { host_now_us += 450000; tps65185_power_down(); }
    return lit && tr == 0;
}

int main(void)
{
    chip.pwrall = 1;                     /* U-Boot leaves the chip asleep */
    CHECK(tps65185_init() == 0, "init");
    uint8_t vcom_set = chip.reg[0x03];
    CHECK(screen_update("first page"), "the panel must get its voltage after start");
    CHECK(screen_update("second page"), "and again");

    for (int round = 1; round <= 3; round++) {
        tps65185_sleep();                /* init.c before pm_deep_sleep */
        CHECK(!chip.wakeup, "asleep: WAKEUP low");
        host_now_us += 600ull * 1000000; /* 10 minutes */
        /* 0.9.3 had no wake call here: the update path alone must be enough */
        CHECK(screen_update("after deep sleep (lock screen)"), "round %d: the screen must come back after sleep", round);
        CHECK(chip.reg[0x09] == 0xE1 && chip.reg[0x0b] == 0x1E, "round %d: power sequence restored (UPSEQ0 0x%02x)",
              round, chip.reg[0x09]);
        CHECK(chip.reg[0x03] == vcom_set, "round %d: VCOM as at start", round);
    }
#ifndef OLD_DRIVER
    /* and with the explicit wake after the deep sleep (init.c) */
    tps65185_sleep();
    host_now_us += 5ull * 1000000;
    CHECK(tps65185_wake() == 0, "explicit wake");
    CHECK(screen_update("after wake + update"), "screen after explicit wake");
#endif

    fprintf(stderr, "%s: %d failure(s)\n", failures ? "TPS TEST FAILED" : "TPS TEST PASSED", failures);
    return failures ? 1 : 0;
}
