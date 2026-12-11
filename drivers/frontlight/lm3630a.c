/*
 * GlyphexOS - TI LM3630A dual LED driver (I2C1 @ 0x36), ComfortLight PRO.
 *
 * Bank A = warm LEDs, bank B = cold LEDs (mainline e60k02.dtsi), hardware
 * enable on GPIO2_IO10. Register map per the LM3630A datasheet.
 *
 * The chip is programmed like the stock Kobo kernel (Netronix lm3630a_bl.c):
 * filter strength 0x03, boost 0x63, both banks in *exponential* mapping mode,
 * full-scale currents from the factory calibration (A = 8, B = 3 on the
 * E60K02), and brightness codes from the calibration tables (fl_curve.c).
 */
#define LOG_TAG "frontlight"
#include <glyphex/frontlight.h>
#include <glyphex/i2c.h>
#include <glyphex/gpio.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#define ADDR        0x36
#define R_CTRL      0x00
#define R_CONFIG    0x01
#define R_BOOST     0x02
#define R_BRT_A     0x03
#define R_BRT_B     0x04
#define R_I_A       0x05
#define R_I_B       0x06
#define R_ONOFF_RAMP 0x07
#define R_RUN_RAMP  0x08
#define R_INT_STAT  0x09
#define R_INT_EN    0x0A
#define R_FAULT     0x0B
#define R_FILTER    0x50

#define CFG_FB_EN_A  0x08          /* bank A string is in the boost feedback loop */
#define CFG_FB_EN_B  0x10          /* bank B string is in the boost feedback loop */

#define CTRL_SLEEP   0x80
#define CTRL_LEDA_EN 0x04          /* bank A on, exponential mapping */
#define CTRL_LEDB_EN 0x02          /* bank B on, exponential mapping */

static struct i2c_bus *bus;
static bool present, awake;
static uint8_t cur_warm, cur_cold, reg_ia = 0xff, reg_ib = 0xff, reg_ctrl = CTRL_SLEEP;

bool frontlight_present(void) { return present; }
void frontlight_get(uint8_t *w, uint8_t *c) { *w = cur_warm; *c = cur_cold; }

int frontlight_init(void)
{
    bus = i2c_get(1);
    gpio_direction_output(PIN_FL_HWEN, 1);
    msleep(2);
    uint8_t ctrl = 0, cfg = 0, boost = 0, ia = 0, ib = 0, fault = 0;
    int r = i2c_read_reg(bus, ADDR, R_CTRL, &ctrl);
    if (r) {
        LOGE("no response at i2c1 0x%02x (%d)", ADDR, r);
        gpio_set(PIN_FL_HWEN, 0);
        return r;
    }
    present = true;
    i2c_read_reg(bus, ADDR, R_CONFIG, &cfg);
    i2c_read_reg(bus, ADDR, R_BOOST, &boost);
    i2c_read_reg(bus, ADDR, R_I_A, &ia);
    i2c_read_reg(bus, ADDR, R_I_B, &ib);
    i2c_read_reg(bus, ADDR, R_FAULT, &fault);
    LOGI("found: CTRL=0x%02x CONFIG=0x%02x BOOST=0x%02x I_A=0x%02x I_B=0x%02x FAULT=0x%02x",
         ctrl, cfg, boost, ia, ib, fault);

    /* Same register setup as the stock Kobo kernel. The stock driver only
     * touches the PWM bits of CONFIG (update_bits mask 0x07) and leaves the
     * feedback-enable bits at their reset value 0x18. Clearing them (as
     * GlyphexOS did up to 0.9.0) takes both strings out of the boost
     * regulation loop: the warm bank still glows, the cold bank stays dark. */
    i2c_write_reg(bus, ADDR, R_FILTER, 0x03);
    i2c_write_reg(bus, ADDR, R_CONFIG, CFG_FB_EN_A | CFG_FB_EN_B); /* PWM off, feedback on */
    i2c_write_reg(bus, ADDR, R_ONOFF_RAMP, 0x00);
    i2c_write_reg(bus, ADDR, R_RUN_RAMP, 0x00);
    i2c_write_reg(bus, ADDR, R_BOOST, 0x63);
    i2c_write_reg(bus, ADDR, R_I_A, 0);
    i2c_write_reg(bus, ADDR, R_I_B, 0);
    i2c_write_reg(bus, ADDR, R_BRT_A, 0);
    i2c_write_reg(bus, ADDR, R_BRT_B, 0);
    i2c_write_reg(bus, ADDR, R_CTRL, CTRL_SLEEP);
    uint8_t cfg_now = 0;
    i2c_read_reg(bus, ADDR, R_CONFIG, &cfg_now);
    if (cfg_now != (CFG_FB_EN_A | CFG_FB_EN_B))
        LOGW("CONFIG reads back 0x%02x, expected 0x%02x (cold LEDs may stay dark)",
             cfg_now, CFG_FB_EN_A | CFG_FB_EN_B);
    else
        LOGI("CONFIG=0x%02x (boost feedback on both banks, like stock)", cfg_now);
    reg_ia = reg_ib = 0;
    reg_ctrl = CTRL_SLEEP;
    cur_warm = cur_cold = 0;
    awake = false;
    return 0;
}

static int program(const struct fl_levels *l)
{
    int r = 0;
    bool on = l->brt_warm || l->brt_cold;
    if (on && !awake) {
        r |= i2c_write_reg(bus, ADDR, R_CTRL, 0x00);           /* leave sleep */
        reg_ctrl = 0;
        awake = true;
        msleep(1);
    }
    if (on) {
        if (l->cur_warm != reg_ia) { r |= i2c_write_reg(bus, ADDR, R_I_A, l->cur_warm & 0x1f); reg_ia = l->cur_warm; }
        if (l->cur_cold != reg_ib) { r |= i2c_write_reg(bus, ADDR, R_I_B, l->cur_cold & 0x1f); reg_ib = l->cur_cold; }
    }
    r |= i2c_write_reg(bus, ADDR, R_BRT_A, l->brt_warm);
    r |= i2c_write_reg(bus, ADDR, R_BRT_B, l->brt_cold);
    uint8_t ctrl = on ? (uint8_t)((l->brt_warm ? CTRL_LEDA_EN : 0) | (l->brt_cold ? CTRL_LEDB_EN : 0))
                      : CTRL_SLEEP;
    if (ctrl != reg_ctrl) {
        r |= i2c_write_reg(bus, ADDR, R_CTRL, ctrl);
        reg_ctrl = ctrl;
    }
    awake = on;
    cur_warm = l->brt_warm;
    cur_cold = l->brt_cold;
    if (r) LOGW("I2C error while setting warm=%u cold=%u", l->brt_warm, l->brt_cold);
    return r ? -1 : 0;
}

int frontlight_set(uint8_t warm, uint8_t cold)
{
    if (!present) return -1;
    struct fl_levels l = { warm, cold, 8, 3 };
    return program(&l);
}

int frontlight_set_level(int percent, int warmth)
{
    if (!present) return -1;
    struct fl_levels l;
    fl_curve_lookup(percent, warmth, &l);
    /* A slider being dragged sets the level many times a second: log the
     * level it settles on, not every step. */
    static uint32_t last_log;
    uint32_t now = uptime_ms();
    if (now - last_log > 400) {
        LOGD("level %d%% warmth %d%% -> warm BRT %u (I %u), cold BRT %u (I %u)",
             percent, warmth, l.brt_warm, l.cur_warm, l.brt_cold, l.cur_cold);
    }
    last_log = now;
    return program(&l);
}

int frontlight_self_test(void)
{
    if (!present) return -1;
    LOGI("self test: ramping warm, then cold LEDs up and back down");
    for (int ch = 0; ch < 2; ch++) {
        for (int v = 0; v <= 120; v += 12) {
            frontlight_set(ch == 0 ? (uint8_t)v : 0, ch == 1 ? (uint8_t)v : 0);
            msleep(25);
        }
        uint8_t a = 0, b = 0, fault = 0, st = 0;
        i2c_read_reg(bus, ADDR, R_BRT_A, &a);
        i2c_read_reg(bus, ADDR, R_BRT_B, &b);
        i2c_read_reg(bus, ADDR, R_FAULT, &fault);
        i2c_read_reg(bus, ADDR, R_INT_STAT, &st);
        LOGI("  %s channel at 120: BRT_A=%u BRT_B=%u FAULT=0x%02x INT=0x%02x",
             ch == 0 ? "warm" : "cold", a, b, fault, st);
        for (int v = 120; v >= 0; v -= 12) {
            frontlight_set(ch == 0 ? (uint8_t)v : 0, ch == 1 ? (uint8_t)v : 0);
            msleep(25);
        }
        if (fault)
            LOGW("  fault register 0x%02x (bit meaning: see LM3630A datasheet)", fault);
    }
    frontlight_set(0, 0);
    return 0;
}

void frontlight_off(void)
{
    if (!present) return;
    frontlight_set(0, 0);
}
