/*
 * GlyphexOS - Ricoh RC5T619 power management IC (I2C3 @ 0x32).
 *
 * Register map: Ricoh RC5T619 datasheet / mainline drivers/mfd/rn5t618.c,
 * drivers/power/supply/rn5t618_power.c, drivers/rtc/rtc-rc5t619.c.
 * The regulators are left exactly as U-Boot configured them; this driver
 * only reports them (board revisions differ in their wiring).
 */
#define LOG_TAG "rc5t619"
#include <glyphex/power.h>
#include <glyphex/gpio.h>
#include <glyphex/kernel.h>
#include <glyphex/i2c.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <stdlib.h>

#define ADDR          0x32

#define R_LSIVER      0x00
#define R_OTPVER      0x01
#define R_PONHIS      0x09
#define R_POFFHIS     0x0A
/* Why the PMIC switched the power off last time (POFFHIS, read at boot):
 * bit 0 = the power button was held (PWRONTIMSET, 10 s). */
static uint8_t poff_history;
#define R_WATCHDOG    0x0B
#define R_SLPCNT      0x0E
#define R_REPCNT      0x0F
#define R_PWRONTIMSET 0x10
#define R_PWRIREN     0x12          /* system interrupt enables: bit 0 = power key (PWRON) */
#define R_PWRIRQ      0x13          /* system interrupt flags (cleared by writing 0) */
#define R_PWRMON      0x14          /* bit 0 = PWRON pin (power key) state */
#define R_INTPOL      0x9C
#define R_INTEN       0x9D          /* INTC: interrupt enables, bit 0 = SYS (Kobo clears it before power-off) */
#define R_INTMON      0x9E          /* INTC: pending groups */
#define R_DC1CTL      0x2C           /* DCn CTL at 0x2C + 2*(n-1) */
#define R_DC1DAC      0x36           /* DCn DAC at 0x36 + (n-1) */
#define R_LDOEN1      0x44
#define R_LDOEN2      0x45
#define R_LDO1DAC     0x4C           /* LDOn DAC at 0x4C + (n-1) */
#define R_LDORTC1DAC  0x56
#define R_CHGCTL1     0xB3           /* bit0 adapter charging, bit1 USB charging enable */
#define R_CHGCTL2     0xB4
#define R_REGISET1    0xB6           /* adapter input current limit [4:0], 100 mA steps */
#define R_REGISET2    0xB7           /* USB input current limit [4:0], 100 mA steps */
#define R_CHGISET     0xB8           /* charge current [4:0] */
#define R_BATSET1     0xBA
#define R_BATSET2     0xBB           /* full / re-charge voltage */
#define R_GCHGDET     0xDA           /* charger type detection (stock driver logs it) */
#define R_CHGSTATE    0xBD
#define PIN_CHG       PIN_RICOH_CHG  /* PMIC charge status, active low (stock DT gpio_chg) */
#define R_CONTROL     0xE0
#define R_SOC         0xE1
#define R_RE_CAP_H    0xE2
#define R_FA_CAP_H    0xE4
#define R_TT_EMPTY_H  0xE7
#define R_VOLTAGE_1   0xEB
#define R_TEMP_1      0xED
#define R_CC_AVEREG1  0xFB
#define R_RTC_SEC     0xA0
#define R_RTC_CTRL1   0xAE
#define R_RTC_CTRL2   0xAF

static struct i2c_bus *bus;
static bool present;

int rc5t619_read_reg(uint8_t reg, uint8_t *val)
{
    return i2c_read_reg(bus, ADDR, reg, val);
}

static int read16(uint8_t reg, uint16_t *out)
{
    uint8_t d[2];
    uint16_t old = 0xFFFF;
    for (int i = 0; i < 3; i++) {                 /* re-read until stable */
        int r = i2c_read_regs(bus, ADDR, reg, d, 2);
        if (r) return r;
        uint16_t v = (uint16_t)(d[0] << 8 | d[1]);
        if (v == old) break;
        old = v;
    }
    *out = old;
    return 0;
}

bool rc5t619_present(void) { return present; }

/* List the set bits ("bit0,bit3"); their meaning is in the RC5T619 datasheet. */
static const char *bit_list(uint8_t v)
{
    static char buf[48];
    int pos = 0;
    buf[0] = '\0';
    for (int i = 0; i < 8; i++)
        if (v & (1u << i))
            pos += ksnprintf(buf + pos, sizeof(buf) - pos, "%sbit%d", pos ? "," : "", i);
    return pos ? buf : "none";
}

const char *rc5t619_charge_state_name(uint8_t s)
{
    static const char *names[] = {
        "charger off", "ready (adapter)", "trickle charge", "rapid charge", "charge complete",
        "suspended", "VCHG over-voltage", "battery error", "no battery", "battery over-voltage",
        "battery temperature error", "die error", "die shutdown", "no battery", "ready (USB)",
    };
    s &= 0x1F;
    return s < ARRAY_SIZE(names) ? names[s] : "unknown";
}

void rc5t619_log_regulators(void)
{
    uint8_t en1 = 0, en2 = 0;
    i2c_read_reg(bus, ADDR, R_LDOEN1, &en1);
    i2c_read_reg(bus, ADDR, R_LDOEN2, &en2);
    for (int n = 1; n <= 5; n++) {
        uint8_t ctl = 0, dac = 0;
        i2c_read_reg(bus, ADDR, (uint8_t)(R_DC1CTL + 2 * (n - 1)), &ctl);
        i2c_read_reg(bus, ADDR, (uint8_t)(R_DC1DAC + (n - 1)), &dac);
        LOGI("DCDC%d: %s, %u mV (CTL=0x%02x DAC=0x%02x)", n, (ctl & 1) ? "on " : "off",
             600 + dac * 125 / 10, ctl, dac);
    }
    for (int n = 1; n <= 10; n++) {
        uint8_t dac = 0;
        i2c_read_reg(bus, ADDR, (uint8_t)(R_LDO1DAC + (n - 1)), &dac);
        bool on = n <= 8 ? (en1 >> (n - 1)) & 1 : (en2 >> (n - 9)) & 1;
        unsigned base = (n == 5 || n == 6) ? 600 : 900;
        LOGI("LDO%-2d: %s, %u mV (DAC=0x%02x)", n, on ? "on " : "off", base + (dac & 0x7F) * 25, dac);
    }
    uint8_t rtcdac = 0;
    i2c_read_reg(bus, ADDR, R_LDORTC1DAC, &rtcdac);
    LOGI("LDORTC1: %s, %u mV", (en2 & 0x10) ? "on " : "off", 1700 + (rtcdac & 0x7F) * 25);
}

int rc5t619_init(void)
{
    bus = i2c_get(3);
    uint8_t lsi = 0, otp = 0, pon = 0, poff = 0, slp = 0, rep = 0, wdt = 0, ctrl = 0;
    int r = i2c_read_reg(bus, ADDR, R_LSIVER, &lsi);
    if (r) {
        LOGE("no response at i2c3 0x%02x (%d)", ADDR, r);
        return r;
    }
    present = true;
    i2c_read_reg(bus, ADDR, R_OTPVER, &otp);
    i2c_read_reg(bus, ADDR, R_PONHIS, &pon);
    i2c_read_reg(bus, ADDR, R_POFFHIS, &poff);
    poff_history = poff;
    i2c_read_reg(bus, ADDR, R_SLPCNT, &slp);
    i2c_read_reg(bus, ADDR, R_REPCNT, &rep);
    i2c_read_reg(bus, ADDR, R_WATCHDOG, &wdt);
    LOGI("found: LSI version 0x%02x, OTP version 0x%02x", lsi, otp);
    LOGI("power-on history 0x%02x (%s)", pon, bit_list(pon));
    LOGI("power-off history 0x%02x (%s)", poff, bit_list(poff));
    LOGI("SLPCNT=0x%02x REPCNT=0x%02x WATCHDOG=0x%02x", slp, rep, wdt);
    uint8_t pts = 0;
    i2c_read_reg(bus, ADDR, R_PWRONTIMSET, &pts);
    /* PWRONTIMSET[6:4] is the hardware long-press power-off time (0,1,2,4,6,8,10,12 s),
     * bit 3 enables it. The boot loader leaves 4 s (0x3b), which cut the power
     * before GlyphexOS's 7 s restart could run (0.4.2: the hold powered the
     * device off and on instead). Keep it as the emergency off for a frozen
     * system, but at 10 s, after the software restart. */
    static const uint8_t press_s[8] = { 0, 1, 2, 4, 6, 8, 10, 12 };
    uint8_t want = (uint8_t)((pts & ~0x70u) | 0x60u | 0x08u);
    if (want != pts && i2c_write_reg(bus, ADDR, R_PWRONTIMSET, want) == 0) {
        uint8_t back = 0;
        i2c_read_reg(bus, ADDR, R_PWRONTIMSET, &back);
        LOGI("PWRONTIMSET 0x%02x -> 0x%02x: hardware power-off after a %u s hold (was %u s); GlyphexOS restarts at 7 s",
             pts, back, press_s[(back >> 4) & 7], press_s[(pts >> 4) & 7]);
    } else {
        LOGI("PWRONTIMSET=0x%02x (hardware long-press power-off %s after %u s; GlyphexOS restarts at 7 s)", pts,
             (pts & 0x08) ? "enabled" : "disabled", press_s[(pts >> 4) & 7]);
    }
    rc5t619_log_regulators();

    /* Make sure the fuel gauge runs (the stock kernel enables it too). */
    bool gauge_was_off = false;
    if (i2c_read_reg(bus, ADDR, R_CONTROL, &ctrl) == 0 && !(ctrl & 1)) {
        LOGI("enabling fuel gauge (CONTROL=0x%02x)", ctrl);
        i2c_write_reg(bus, ADDR, R_CONTROL, ctrl | 1);
        gauge_was_off = true;
    }

    /* Charger. The stock firmware's ricoh619 driver keeps the OTP values
     * (device tree "ch-* = 0xff") but enables charging and sets the USB input
     * current after detecting the charger type ("set SDP 500mA charging").
     * Without that the PMIC neither charges from USB nor reports USB power. */
    uint8_t c1 = 0, c2 = 0, i1 = 0, i2 = 0, ic = 0, b1 = 0, b2 = 0, det = 0;
    i2c_read_reg(bus, ADDR, R_CHGCTL1, &c1);
    i2c_read_reg(bus, ADDR, R_CHGCTL2, &c2);
    i2c_read_reg(bus, ADDR, R_REGISET1, &i1);
    i2c_read_reg(bus, ADDR, R_REGISET2, &i2);
    i2c_read_reg(bus, ADDR, R_CHGISET, &ic);
    i2c_read_reg(bus, ADDR, R_BATSET1, &b1);
    i2c_read_reg(bus, ADDR, R_BATSET2, &b2);
    i2c_read_reg(bus, ADDR, R_GCHGDET, &det);
    LOGI("charger: CHGCTL1=0x%02x CHGCTL2=0x%02x REGISET1=0x%02x (adapter %d mA) REGISET2=0x%02x (USB %d mA) "
         "CHGISET=0x%02x BATSET1=0x%02x BATSET2=0x%02x GCHGDET=0x%02x", c1, c2, i1, ((i1 & 0x1F) + 1) * 100, i2,
         ((i2 & 0x1F) + 1) * 100, ic, b1, b2, det);
    if ((c1 & 0x03) != 0x03) {
        i2c_write_reg(bus, ADDR, R_CHGCTL1, c1 | 0x03);
        i2c_read_reg(bus, ADDR, R_CHGCTL1, &c1);
        LOGI("charger: charging from adapter and USB enabled (CHGCTL1 now 0x%02x)", c1);
    }
    gpio_direction_input(PIN_CHG);

    struct battery_info bi;
    if (rc5t619_read_battery(&bi) == 0) {
        LOGI("battery: %d%%, %d mV, %d mA, %d.%d C, full %d mAh, remaining %d mAh, %s%s%s",
             bi.percent, bi.voltage_mv, bi.current_ma, bi.temp_dc / 10, abs(bi.temp_dc % 10),
             bi.full_mah, bi.remain_mah, rc5t619_charge_state_name(bi.chgstate),
             bi.usb_power ? ", USB power" : "", bi.adapter_power ? ", adapter" : "");
        if (gauge_was_off)
            LOGI("(the current reading is not meaningful yet: the gauge was just enabled and "
                 "averages over its next measurement period)");
    }

    struct ktm t;
    if (rc5t619_rtc_read(&t) == 0) {
        LOGI("RTC: %04d-%02d-%02d %02d:%02d:%02d", t.year, t.mon, t.mday, t.hour, t.min, t.sec);
        time_set_wallclock(ktm_to_unix(&t));
    } else {
        LOGW("RTC time not valid (never set or battery was removed)");
    }
    return 0;
}

int rc5t619_read_battery(struct battery_info *bi)
{
    if (!present) return -1;
    uint8_t soc = 0, chg = 0;
    uint16_t v = 0, temp = 0, cur = 0, fa = 0, re = 0, tte = 0;
    /* One transient I2C error (0.5.0 boot 2: "fuel gauge unreadable" right
     * after the gauge was read fine) must not fail the whole reading. */
    int err = 0;
    /* A failing gauge is reported once per streak (and every 5 minutes),
     * not 3 lines every 2 s (0.6.0 logged 1200 such lines in one boot). */
    static uint32_t fail_streak;
    for (int attempt = 0; attempt < 3; attempt++) {
        err = 0;
        const char *what = NULL;
        int e;
        if ((e = i2c_read_reg(bus, ADDR, R_SOC, &soc))) what = "SOC";
        else if ((e = i2c_read_reg(bus, ADDR, R_CHGSTATE, &chg))) what = "CHGSTATE";
        else if ((e = read16(R_VOLTAGE_1, &v))) what = "VOLTAGE";
        else if ((e = read16(R_TEMP_1, &temp))) what = "TEMP";
        else if ((e = read16(R_CC_AVEREG1, &cur))) what = "CC_AVEREG";
        else if ((e = read16(R_FA_CAP_H, &fa))) what = "FA_CAP";
        else if ((e = read16(R_RE_CAP_H, &re))) what = "RE_CAP";
        else if ((e = read16(R_TT_EMPTY_H, &tte))) what = "TT_EMPTY";
        if (!what) break;
        err = -1;
        if (fail_streak == 0 || fail_streak % 150 == 0)
            LOGW("fuel gauge: reading %s failed (error %d, attempt %d of 3, %lu failed readings in a row)", what, e,
                 attempt + 1, (unsigned long)fail_streak);
        msleep(10);
    }
    if (err) { fail_streak++; return -1; }
    if (fail_streak) {
        LOGI("fuel gauge: readable again after %lu failed readings", (unsigned long)fail_streak);
        fail_streak = 0;
    }
    bi->valid = true;
    bi->percent = soc;
    bi->voltage_mv = (int)((uint32_t)v * 2 * 2500 / 4095);
    int16_t t12 = (int16_t)(temp << 4) >> 4;          /* sign-extend 12 bits */
    bi->temp_dc = t12 * 10 / 16;
    int16_t c14 = (int16_t)(cur << 2) >> 2;           /* sign-extend 14 bits */
    bi->current_ma = c14;
    bi->full_mah = fa;
    bi->remain_mah = re;
    bi->minutes_to_empty = tte == 0xFFFF ? -1 : tte;
    bi->chgstate = chg;
    bi->usb_power = chg & 0x80;
    bi->adapter_power = chg & 0x40;
    uint8_t s = chg & 0x1F;
    bi->charging = s == 2 || s == 3;
    bi->charge_full = s == 4;
    bi->present = !(s == 8 || s == 13);
    /* The cable is in as soon as the SoC sees VBUS, even before the PMIC
     * reports it; the charge-status line says "charging" directly. */
    bool vbus = usb_vbus_present();
    if (vbus && !bi->adapter_power) bi->usb_power = true;
    if (!vbus && !bi->adapter_power) bi->usb_power = false;     /* PMIC flag can lag the cable */
    /* Charging = the PMIC is in a charge phase, or current really flows in.
     * (0.4.1 also trusted the cable alone and the status line, and kept
     * showing "charging" after a computer stopped supplying power.) */
    if (!bi->usb_power && !bi->adapter_power) bi->charging = false;
    else if (!bi->charging && bi->current_ma > 30) bi->charging = true;
    if (bi->charging && bi->percent >= 100 && bi->current_ma < 30) { bi->charging = false; bi->charge_full = true; }
    return 0;
}

/* Charging on/off (the system keeps running from USB either way). */
void rc5t619_set_charging(bool on)
{
    if (!present) return;
    uint8_t c1 = 0;
    if (i2c_read_reg(bus, ADDR, R_CHGCTL1, &c1)) return;
    uint8_t n = on ? (uint8_t)(c1 | 0x03) : (uint8_t)(c1 & ~0x03);
    if (n != c1) {
        i2c_write_reg(bus, ADDR, R_CHGCTL1, n);
        LOGI("charger: charging %s (CHGCTL1 0x%02x -> 0x%02x)", on ? "enabled" : "paused", c1, n);
    }
}

/* USB input current limit: 500 mA for a computer, more for a wall charger. */
void rc5t619_set_usb_current(int ma)
{
    if (!present) return;
    int n = CLAMP(ma / 100 - 1, 0, 0x1D);
    uint8_t v = 0;
    i2c_read_reg(bus, ADDR, R_REGISET2, &v);
    uint8_t nv = (uint8_t)((v & 0xE0) | n);
    if (nv != v) i2c_write_reg(bus, ADDR, R_REGISET2, nv);
    uint8_t c1 = 0, st = 0, det = 0;
    i2c_read_reg(bus, ADDR, R_CHGCTL1, &c1);
    i2c_read_reg(bus, ADDR, R_CHGSTATE, &st);
    i2c_read_reg(bus, ADDR, R_GCHGDET, &det);
    LOGI("charger: USB input limit %d mA (REGISET2 0x%02x -> 0x%02x), CHGSTATE 0x%02x (%s), GCHGDET 0x%02x", (n + 1) * 100,
         v, nv, st, rc5t619_charge_state_name(st), det);
}

void rc5t619_count_enabled(int *dcdc, int *ldo)
{
    *dcdc = *ldo = 0;
    if (!present) return;
    uint8_t en1 = 0, en2 = 0;
    i2c_read_reg(bus, ADDR, R_LDOEN1, &en1);
    i2c_read_reg(bus, ADDR, R_LDOEN2, &en2);
    *ldo = __builtin_popcount(en1) + __builtin_popcount(en2 & 0x03);
    for (int n = 1; n <= 5; n++) {
        uint8_t ctl = 0;
        i2c_read_reg(bus, ADDR, (uint8_t)(R_DC1CTL + 2 * (n - 1)), &ctl);
        *dcdc += ctl & 1;
    }
}

int rc5t619_read_chgstate(uint8_t *chg)
{
    if (!present) return -1;
    return i2c_read_reg(bus, ADDR, R_CHGSTATE, chg);
}

static int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 0xF); }

int rc5t619_rtc_read(struct ktm *t)
{
    if (!present) return -1;
    uint8_t ctrl1 = 0, ctrl2 = 0, b[7];
    if (i2c_read_reg(bus, ADDR, R_RTC_CTRL2, &ctrl2)) return -1;
    if (ctrl2 & 0x10) return -1;                      /* PON: oscillator stopped */
    if (i2c_read_reg(bus, ADDR, R_RTC_CTRL1, &ctrl1)) return -1;
    if (i2c_read_regs(bus, ADDR, R_RTC_SEC, b, 7)) return -1;
    t->sec = bcd(b[0] & 0x7F);
    t->min = bcd(b[1] & 0x7F);
    if (ctrl1 & 0x20) {
        t->hour = bcd(b[2] & 0x3F);
    } else {                                          /* 12-hour mode */
        int h = bcd(b[2] & 0x1F) % 12;
        t->hour = (b[2] & 0x20) ? h + 12 : h;
    }
    t->wday = bcd(b[3] & 7);
    t->mday = bcd(b[4] & 0x3F);
    t->mon = bcd(b[5] & 0x1F);
    /* Month register bit 7 is the century flag: set = 20xx, clear = 19xx
     * (mainline rtc-rc5t619.c). It was read as "+100" before, giving 2126. */
    t->year = 1900 + bcd(b[6]) + ((b[5] & 0x80) ? 100 : 0);
    if (t->mon < 1 || t->mon > 12 || t->mday < 1 || t->mday > 31 || t->year < 2010 || t->year > 2099)
        return -1;
    return 0;
}

/* Shutdown, step 1 (log still open): make the PMIC ready to cut the power
 * the way Kobo's ricoh619 driver does, and log what it reports. */
int rc5t619_prepare_power_off(void)
{
    if (!present) { LOGE("power-off: PMIC not present"); return -1; }
    uint8_t rep = 0, slp = 0, pts = 0, pon = 0;
    int r = i2c_write_reg(bus, ADDR, R_INTEN, 0);                  /* no PMIC interrupts while off */
    r |= i2c_read_reg(bus, ADDR, R_REPCNT, &rep);
    r |= i2c_write_reg(bus, ADDR, R_REPCNT, rep & ~1u);            /* no automatic re-power */
    uint8_t rep2 = 0xFF;
    r |= i2c_read_reg(bus, ADDR, R_REPCNT, &rep2);
    r |= i2c_read_reg(bus, ADDR, R_SLPCNT, &slp);
    r |= i2c_read_reg(bus, ADDR, R_PWRONTIMSET, &pts);
    r |= i2c_read_reg(bus, ADDR, R_PONHIS, &pon);
    LOGI("power-off: REPCNT 0x%02x -> 0x%02x, SLPCNT 0x%02x, PWRONTIMSET 0x%02x (power on by a button press), "
         "INTEN cleared%s", rep, rep2, slp, pts, r ? "; I2C ERRORS" : "");
    return r ? -1 : 0;
}

/* Shutdown, step 2: cut the power. Returns only if that did not happen. */
void rc5t619_power_off(void)
{
    if (!present) return;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint8_t v = 0;
        if (i2c_read_reg(bus, ADDR, R_SLPCNT, &v) == 0 &&
            i2c_write_reg(bus, ADDR, R_SLPCNT, v | 1u) == 0)            /* SWPWROFF */
            mdelay(1500);
        else
            mdelay(50);
    }
}

uint8_t rc5t619_poweroff_history(void) { return poff_history; }

static uint8_t tobcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

/* Set the RTC (24-hour mode, century bit = 20xx) and clear the
 * "oscillator stopped / time invalid" flag. */
int rc5t619_rtc_write(const struct ktm *t)
{
    if (!present || t->year < 2000 || t->year > 2099) return -1;
    uint8_t ctrl1 = 0, ctrl2 = 0;
    if (i2c_read_reg(bus, ADDR, R_RTC_CTRL1, &ctrl1)) return -1;
    i2c_write_reg(bus, ADDR, R_RTC_CTRL1, ctrl1 | 0x20);            /* 24-hour */
    uint8_t b[7] = {
        tobcd(t->sec), tobcd(t->min), tobcd(t->hour), (uint8_t)(t->wday & 7),
        tobcd(t->mday), (uint8_t)(tobcd(t->mon) | 0x80), tobcd(t->year % 100),
    };
    int r = 0;
    for (int i = 0; i < 7; i++)
        r |= i2c_write_reg(bus, ADDR, (uint8_t)(R_RTC_SEC + i), b[i]);
    if (i2c_read_reg(bus, ADDR, R_RTC_CTRL2, &ctrl2) == 0 && (ctrl2 & 0x10))
        i2c_write_reg(bus, ADDR, R_RTC_CTRL2, ctrl2 & ~0x10u);
    LOGI("RTC set to %04d-%02d-%02d %02d:%02d:%02d%s", t->year, t->mon, t->mday, t->hour, t->min, t->sec,
         r ? " (write error)" : "");
    return r ? -1 : 0;
}

/* ------------------------------------------------------------ voltages while the SoC is in deep sleep
 *
 * In deep sleep the SoC raises PMIC_STBY_REQ, wired to the RC5T619's SLEEP
 * input: the PMIC then uses the "_SLP" voltages and, rail by rail, the low
 * nibble of the xxx_SLOT registers (0xF = stays on; anything else = switched
 * off in that time slot). What the chip has in there after power-on is not
 * documented, so everything is written and read back first:
 *   - every rail stays on (as the stock driver's plain suspend does);
 *   - the sleep voltages of the stock device tree: DCDC1 (SoC) 0.9 V, DCDC3
 *     (ARM) 1.15 V, DCDC4 (DDR) 1.15 V, DCDC5 (1.8 V rail) 1.7 V, DCDC2 3.3 V;
 *   - the LDOs keep the voltage they have while awake.
 * soc_mv: 900 as stock when the SoC's own LDOs are bypassed, more if not. */
#define R_SLOT0       0x16           /* DC1..DC5, LDO1..LDO10, LDORTC1/2 */
#define N_SLOTS       17
#define R_DC1DAC_SLP  0x3B
#define R_LDO1DAC_SLP 0x58

bool rc5t619_sleep_voltages(int soc_mv)
{
    static int done_mv;
    if (!present) return false;
    if (done_mv == soc_mv) return true;
    uint8_t slots[N_SLOTS], slp[5], back = 0;
    int r = i2c_read_regs(bus, ADDR, R_SLOT0, slots, N_SLOTS);
    r |= i2c_read_regs(bus, ADDR, R_DC1DAC_SLP, slp, 5);
    if (r) { LOGE("sleep voltages: cannot read the PMIC (%d)", r); return false; }
    LOGI("sleep voltages, as found: slots %02x %02x %02x %02x %02x | %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x | "
         "%02x %02x; DCDC sleep DACs %02x %02x %02x %02x %02x", slots[0], slots[1], slots[2], slots[3], slots[4],
         slots[5], slots[6], slots[7], slots[8], slots[9], slots[10], slots[11], slots[12], slots[13], slots[14],
         slots[15], slots[16], slp[0], slp[1], slp[2], slp[3], slp[4]);
    const int mv[5] = { soc_mv, 3300, 1150, 1150, 1700 };
    bool ok = true;
    for (int i = 0; i < N_SLOTS; i++) {
        uint8_t want = slots[i] | 0x0F;
        if (want != slots[i]) r |= i2c_write_reg(bus, ADDR, (uint8_t)(R_SLOT0 + i), want);
        r |= i2c_read_reg(bus, ADDR, (uint8_t)(R_SLOT0 + i), &back);
        if ((back & 0x0F) != 0x0F) { LOGE("sleep voltages: slot register 0x%02x reads 0x%02x, wanted 0x%02x", R_SLOT0 + i, back, want); ok = false; }
    }
    for (int i = 0; i < 5; i++) {
        uint8_t want = (uint8_t)(((mv[i] - 600) * 10 + 124) / 125);
        r |= i2c_write_reg(bus, ADDR, (uint8_t)(R_DC1DAC_SLP + i), want);
        r |= i2c_read_reg(bus, ADDR, (uint8_t)(R_DC1DAC_SLP + i), &back);
        if (back != want) { LOGE("sleep voltages: DCDC%d sleep DAC reads 0x%02x, wanted 0x%02x", i + 1, back, want); ok = false; }
    }
    for (int i = 0; i < 10; i++) {
        uint8_t dac = 0;
        r |= i2c_read_reg(bus, ADDR, (uint8_t)(R_LDO1DAC + i), &dac);
        r |= i2c_write_reg(bus, ADDR, (uint8_t)(R_LDO1DAC_SLP + i), dac);
        r |= i2c_read_reg(bus, ADDR, (uint8_t)(R_LDO1DAC_SLP + i), &back);
        if (back != dac) { LOGE("sleep voltages: LDO%d sleep DAC reads 0x%02x, wanted 0x%02x", i + 1, back, dac); ok = false; }
    }
    if (r || !ok) { LOGE("sleep voltages not set (I2C %d): the voltages stay up in deep sleep", r); return false; }
    LOGI("sleep voltages set: SoC %d mV, ARM 1150, DDR 1150, 1.8 V rail 1700, 3.3 V; every rail stays on", soc_mv);
    done_mv = soc_mv;
    return true;
}

/* ------------------------------------------------------------ power key as a wake source
 *
 * The power button reaches the PMIC's PWRON pin as well as GPIO5_IO08 (that is
 * how it switches the reader on from off). The stock kernel's ricoh619-pwrkey
 * wakes the system from it. Unlike a GPIO edge, the PMIC latches the press in
 * PWRIRQ and holds its interrupt line (GPIO5_IO11, active low) until the flag
 * is cleared over I2C: a press cannot be lost while the SoC's clocks are
 * stopped (0.8.2, see kernel/arch/suspend.c). */

static uint8_t saved_pwriren, saved_inten;
static bool key_wake_armed;

bool rc5t619_key_wake_arm(void)
{
    key_wake_armed = false;
    if (!present) return false;
    uint8_t en = 0, irq = 0, mon = 0, pol = 0, inten = 0, intmon = 0;
    int r = i2c_read_reg(bus, ADDR, R_PWRIREN, &en);
    r |= i2c_read_reg(bus, ADDR, R_PWRIRQ, &irq);
    r |= i2c_read_reg(bus, ADDR, R_PWRMON, &mon);
    r |= i2c_read_reg(bus, ADDR, R_INTPOL, &pol);
    r |= i2c_read_reg(bus, ADDR, R_INTEN, &inten);
    r |= i2c_read_reg(bus, ADDR, R_INTMON, &intmon);
    if (r) { LOGE("power key wake: cannot read the interrupt registers (I2C error %d)", r); return false; }
    saved_pwriren = en;
    saved_inten = inten;
    /* only the power key may pull the line: everything else is masked */
    r |= i2c_write_reg(bus, ADDR, R_PWRIRQ, 0);
    r |= i2c_write_reg(bus, ADDR, R_PWRIREN, 0x01);
    r |= i2c_write_reg(bus, ADDR, R_INTEN, 0x01);
    if (r) { LOGE("power key wake: cannot program the PMIC (I2C error %d)", r); return false; }
    udelay(200);
    int line = gpio_get(PIN_RICOH_IRQ);
    static bool logged;
    if (!logged || !line) {
        logged = true;
        LOGI("power key wake: PWRIREN 0x%02x->0x01 PWRIRQ 0x%02x PWRMON 0x%02x INTPOL 0x%02x INTEN 0x%02x->0x01 "
             "INTMON 0x%02x, IRQ line %s", en, irq, mon, pol, inten, intmon, line ? "high (idle)" : "LOW");
    }
    if (!line) {
        /* something still holds the line: using it would wake us at once */
        uint8_t irq2 = 0, mon2 = 0;
        i2c_read_reg(bus, ADDR, R_PWRIRQ, &irq2);
        i2c_read_reg(bus, ADDR, R_INTMON, &mon2);
        LOGW("power key wake: PMIC interrupt line stays low (PWRIRQ 0x%02x INTMON 0x%02x): not used this time",
             irq2, mon2);
        rc5t619_key_wake_disarm(NULL);
        return false;
    }
    key_wake_armed = true;
    return true;
}

void rc5t619_key_wake_disarm(bool *pressed)
{
    if (pressed) *pressed = false;
    if (!present) return;
    uint8_t irq = 0;
    if (i2c_read_reg(bus, ADDR, R_PWRIRQ, &irq) == 0 && pressed) *pressed = irq & 1;
    i2c_write_reg(bus, ADDR, R_PWRIRQ, 0);
    i2c_write_reg(bus, ADDR, R_PWRIREN, saved_pwriren);
    i2c_write_reg(bus, ADDR, R_INTEN, saved_inten);
    key_wake_armed = false;
}
