/*
 * GlyphexOS - TI TPS65185 E-Ink power supply (I2C2 @ 0x68).
 *
 * Control pins (stock device tree): PWRALL = GPIO2_14 (input supply switch),
 * WAKEUP = GPIO2_7, PWRUP = GPIO2_8, VCOM_CTRL = GPIO2_3, PWRGOOD = GPIO2_13,
 * nINT = GPIO2_9. Register map per the TPS65185 datasheet. Power-up/down
 * sequence registers use the values from the stock Kobo device tree.
 */
#define LOG_TAG "tps65185"
#include <glyphex/epdc.h>
#include <glyphex/i2c.h>
#include <glyphex/gpio.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#define ADDR        0x68

#define R_TMST_VAL  0x00
#define R_ENABLE    0x01
#define R_VADJ      0x02
#define R_VCOM1     0x03
#define R_VCOM2     0x04
#define R_INT_EN1   0x05
#define R_INT_EN2   0x06
#define R_INT1      0x07
#define R_INT2      0x08
#define R_UPSEQ0    0x09
#define R_UPSEQ1    0x0A
#define R_DWNSEQ0   0x0B
#define R_DWNSEQ1   0x0C
#define R_TMST1     0x0D
#define R_TMST2     0x0E
#define R_PG        0x0F
#define R_REVID     0x10

static struct i2c_bus *bus;
static bool present, powered;
/* WAKEUP is low: the chip is in SLEEP. In SLEEP it does not answer on I2C,
 * ignores PWRUP, forgets its registers, and its open-drain PWRGOOD output is
 * released, so the pin reads "good". Up to 0.9.3 nothing raised WAKEUP after
 * tps65185_sleep(): after every deep sleep the panel got no voltage at all
 * while the driver saw PWRGOOD high ("rails up in 2 us"), the EPDC ran its
 * updates into a dead panel, and the screen never came back. */
static bool chip_asleep;
static uint8_t saved_vcom1, saved_vcom2, saved_vadj;
static uint32_t wakes;
static uint8_t revid;
static int vcom_mv;
static uint64_t rails_on_since, rails_on_total_us;
static uint32_t power_cycles;

uint64_t tps65185_rails_on_ms(void)
{
    uint64_t t = rails_on_total_us;
    if (powered) t += uptime_us() - rails_on_since;
    return t / 1000;
}
uint32_t tps65185_power_cycles(void) { return power_cycles; }

bool tps65185_present(void) { return present; }
bool tps65185_powered(void) { return powered; }
int  tps65185_vcom_mv(void) { return vcom_mv; }

static void log_faults(const char *when)
{
    uint8_t i1 = 0, i2 = 0, pg = 0, en = 0;
    i2c_read_reg(bus, ADDR, R_INT1, &i1);
    i2c_read_reg(bus, ADDR, R_INT2, &i2);
    i2c_read_reg(bus, ADDR, R_PG, &pg);
    i2c_read_reg(bus, ADDR, R_ENABLE, &en);
    LOGE("%s: INT1=0x%02x INT2=0x%02x PG=0x%02x ENABLE=0x%02x PWRGOOD pin=%d nINT pin=%d",
         when, i1, i2, pg, en, gpio_get(PIN_EPD_PWRGOOD), gpio_get(PIN_EPD_INT));
}

/* Values from the stock device tree (tps6518x node). SLEEP resets them. */
static int program_sequence(void)
{
    int r = 0;
    r |= i2c_write_reg(bus, ADDR, R_UPSEQ0, 0xE1);
    r |= i2c_write_reg(bus, ADDR, R_UPSEQ1, 0x00);
    r |= i2c_write_reg(bus, ADDR, R_DWNSEQ0, 0x1E);
    r |= i2c_write_reg(bus, ADDR, R_DWNSEQ1, 0xE0);
    return r;
}

/* SLEEP -> STANDBY: raise WAKEUP, wait until the chip answers on I2C, put
 * back what SLEEP reset (power sequence; VCOM and VADJ if they changed). */
int tps65185_wake(void)
{
    if (!present) return -1;
    if (!chip_asleep) return 0;
    uint64_t t0 = uptime_us();
    gpio_set(PIN_EPD_PWRALL, 1);
    gpio_set(PIN_EPD_PWRUP, 0);
    gpio_set(PIN_EPD_VCOM_CTRL, 0);
    gpio_set(PIN_EPD_WAKEUP, 1);
    uint8_t id = 0;
    int r = -1;
    for (int i = 0; i < 20 && r; i++) {             /* up to ~100 ms */
        msleep(5);
        r = i2c_read_reg(bus, ADDR, R_REVID, &id);
    }
    if (r) {
        LOGE("wake: no I2C answer %lu us after WAKEUP went high (%d); PWRALL=%d WAKEUP=%d PWRGOOD=%d nINT=%d",
             (unsigned long)(uptime_us() - t0), r, gpio_get(PIN_EPD_PWRALL), gpio_get(PIN_EPD_WAKEUP),
             gpio_get(PIN_EPD_PWRGOOD), gpio_get(PIN_EPD_INT));
        return -1;
    }
    chip_asleep = false;
    wakes++;
    uint8_t v1 = 0, v2 = 0, vadj = 0, i1 = 0, i2 = 0;
    i2c_read_reg(bus, ADDR, R_VCOM1, &v1);
    i2c_read_reg(bus, ADDR, R_VCOM2, &v2);
    i2c_read_reg(bus, ADDR, R_VADJ, &vadj);
    bool fixed = false;
    if (v1 != saved_vcom1 || (v2 & 1) != saved_vcom2) {
        i2c_write_reg(bus, ADDR, R_VCOM1, saved_vcom1);
        i2c_write_reg(bus, ADDR, R_VCOM2, saved_vcom2);
        fixed = true;
    }
    if (vadj != saved_vadj) { i2c_write_reg(bus, ADDR, R_VADJ, saved_vadj); fixed = true; }
    int pr = program_sequence();
    i2c_read_reg(bus, ADDR, R_INT1, &i1);
    i2c_read_reg(bus, ADDR, R_INT2, &i2);
    LOGI("woken from SLEEP in %lu us (wake %lu): REVID 0x%02x, VCOM1=0x%02x VCOM2=0x%02x VADJ=0x%02x%s, "
         "sequence %s, INT1=0x%02x INT2=0x%02x, PWRGOOD pin %d",
         (unsigned long)(uptime_us() - t0), (unsigned long)wakes, id, v1, v2, vadj,
         fixed ? " (restored to the values read at start)" : "", pr ? "NOT written" : "written",
         i1, i2, gpio_get(PIN_EPD_PWRGOOD));
    return 0;
}

int tps65185_init(void)
{
    bus = i2c_get(2);
    gpio_direction_input(PIN_EPD_PWRGOOD);
    gpio_direction_input(PIN_EPD_INT);
    gpio_direction_output(PIN_EPD_VCOM_CTRL, 0);
    gpio_direction_output(PIN_EPD_PWRUP, 0);
    LOGI("pins at entry: PWRALL=%d WAKEUP=%d PWRGOOD=%d nINT=%d",
         gpio_get(PIN_EPD_PWRALL), gpio_get(PIN_EPD_WAKEUP), gpio_get(PIN_EPD_PWRGOOD),
         gpio_get(PIN_EPD_INT));

    gpio_direction_output(PIN_EPD_PWRALL, 1);        /* supply to the PMIC */
    msleep(20);
    gpio_direction_output(PIN_EPD_WAKEUP, 1);        /* sleep -> standby */
    msleep(10);

    int r = i2c_read_reg(bus, ADDR, R_REVID, &revid);
    if (r) {
        LOGE("no response at i2c2 0x%02x (%d)", ADDR, r);
        return r;
    }
    present = true;
    uint8_t v1 = 0, v2 = 0, vadj = 0, en = 0;
    i2c_read_reg(bus, ADDR, R_VCOM1, &v1);
    i2c_read_reg(bus, ADDR, R_VCOM2, &v2);
    i2c_read_reg(bus, ADDR, R_VADJ, &vadj);
    i2c_read_reg(bus, ADDR, R_ENABLE, &en);
    vcom_mv = -(((v2 & 1) << 8 | v1) * 10);
    saved_vcom1 = v1;
    saved_vcom2 = v2 & 0x01;            /* only the VCOM[8] bit: never the PROG/HiZ bits */
    saved_vadj = vadj;
    LOGI("found: REVID 0x%02x, VCOM %d mV (VCOM1=0x%02x VCOM2=0x%02x), VADJ=0x%02x ENABLE=0x%02x",
         revid, vcom_mv, v1, v2, vadj, en);

    uint8_t seq[4] = { 0 };
    i2c_read_regs(bus, ADDR, R_UPSEQ0, seq, 4);
    LOGI("power sequence before: UPSEQ0=0x%02x UPSEQ1=0x%02x DWNSEQ0=0x%02x DWNSEQ1=0x%02x",
         seq[0], seq[1], seq[2], seq[3]);
    program_sequence();
    uint8_t i1, i2;
    i2c_read_reg(bus, ADDR, R_INT1, &i1);           /* reading clears */
    i2c_read_reg(bus, ADDR, R_INT2, &i2);
    LOGI("pending interrupts cleared: INT1=0x%02x INT2=0x%02x", i1, i2);
    chip_asleep = false;

    int t;
    if (tps65185_read_temp(&t) == 0)
        LOGI("panel temperature %d C", t);
    return 0;
}

int tps65185_read_temp(int *celsius)
{
    if (!present) return -1;
    if (chip_asleep && tps65185_wake() < 0) return -1;
    if (i2c_write_reg(bus, ADDR, R_TMST1, 0x80)) return -1;        /* READ_THERM */
    uint8_t v = 0;
    uint64_t t0 = uptime_us();
    do {
        if (i2c_read_reg(bus, ADDR, R_TMST1, &v)) return -1;
        if (v & 0x20) break;                                       /* CONV_END */
    } while (uptime_us() - t0 < 20000);
    if (!(v & 0x20)) {
        LOGW("thermistor conversion timeout (TMST1=0x%02x)", v);
    }
    uint8_t raw = 0;
    if (i2c_read_reg(bus, ADDR, R_TMST_VAL, &raw)) return -1;
    *celsius = (int8_t)raw;
    return 0;
}

int tps65185_power_up(void)
{
    if (!present) return -1;
    if (powered) return 0;
    if (chip_asleep && tps65185_wake() < 0) return -1;
    /* With the rails off PWRGOOD must be low. High means the chip is not
     * really in STANDBY (asleep, or reset): wake it properly once more. */
    if (gpio_get(PIN_EPD_PWRGOOD)) {
        LOGW("PWRGOOD is high before power-up: the chip is not in STANDBY; waking it again");
        gpio_set(PIN_EPD_WAKEUP, 0);
        msleep(5);
        chip_asleep = true;
        if (tps65185_wake() < 0) return -1;
        if (!WAIT_UNTIL(!gpio_get(PIN_EPD_PWRGOOD), 50000)) {
            log_faults("PWRGOOD stays high with the rails off");
            return -1;
        }
    }
    uint64_t t0 = uptime_us();
    gpio_set(PIN_EPD_PWRUP, 1);
    if (!WAIT_UNTIL(gpio_get(PIN_EPD_PWRGOOD), 100000)) {
        log_faults("rails did not come up within 100 ms");
        gpio_set(PIN_EPD_PWRUP, 0);
        return -1;
    }
    uint64_t took = uptime_us() - t0;
    if (took < 1000) {
        /* Real rails take ~24 ms. Instant PWRGOOD = nobody is driving it. */
        uint8_t pg = 0;
        int r = i2c_read_reg(bus, ADDR, R_PG, &pg);
        LOGW("PWRGOOD after only %lu us: PG register %s0x%02x", (unsigned long)took, r ? "unreadable, " : "", pg);
        if (r) {
            log_faults("rails reported up but the chip does not answer");
            gpio_set(PIN_EPD_PWRUP, 0);
            return -1;
        }
    }
    gpio_set(PIN_EPD_VCOM_CTRL, 1);
    powered = true;
    power_cycles++;
    rails_on_since = uptime_us();
    LOGD("rails up in %lu us", (unsigned long)(uptime_us() - t0));
    return 0;
}

void tps65185_power_down(void)
{
    if (!present || !powered) return;
    gpio_set(PIN_EPD_VCOM_CTRL, 0);
    gpio_set(PIN_EPD_PWRUP, 0);
    if (!WAIT_UNTIL(!gpio_get(PIN_EPD_PWRGOOD), 200000))
        LOGW("PWRGOOD still high 200 ms after power-down");
    powered = false;
    rails_on_total_us += uptime_us() - rails_on_since;
}

void tps65185_sleep(void)
{
    if (!present) return;
    tps65185_power_down();
    gpio_set(PIN_EPD_WAKEUP, 0);
    chip_asleep = true;
    LOGD("SLEEP (WAKEUP low)");
}
