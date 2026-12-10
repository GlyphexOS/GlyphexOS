/*
 * GlyphexOS - i.MX I2C master driver (polled, 100 kHz).
 */
#define LOG_TAG "i2c"
#include <glyphex/i2c.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/io.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/gpio.h>
#include <glyphex/pinmux.h>

#include <errno.h>

#define IADR  0x00
#define IFDR  0x04
#define I2CR  0x08
#define I2SR  0x0C
#define I2DR  0x10

#define CR_IEN   (1u << 7)
#define CR_MSTA  (1u << 5)
#define CR_MTX   (1u << 4)
#define CR_TXAK  (1u << 3)
#define CR_RSTA  (1u << 2)

#define SR_ICF   (1u << 7)
#define SR_IBB   (1u << 5)
#define SR_IAL   (1u << 4)
#define SR_IIF   (1u << 1)
#define SR_RXAK  (1u << 0)

/* Per byte. Data bytes get a generous timeout because slaves (the touch
 * controller in particular) stretch the clock while busy; 3 ms was too short.
 * Address bytes keep the short one so bus scans stay fast. */
#define TIMEOUT_US      3000
#define DATA_TIMEOUT_US 10000

struct i2c_bus {
    const char *name;
    uintptr_t   base;
    struct ccm_gate gate;
    bool        ready;
    kmutex_t    lock;
    uint32_t    n_xfers, n_nacks, n_timeouts, n_arblost;
    uint32_t    n_recover, fails_in_row, last_recover_ms;
};

static struct i2c_bus buses[3] = {
    { "i2c1", I2C1_BASE, GATE_I2C1, false, {0}, 0, 0, 0, 0, 0, 0, 0 },
    { "i2c2", I2C2_BASE, GATE_I2C2, false, {0}, 0, 0, 0, 0, 0, 0, 0 },
    { "i2c3", I2C3_BASE, GATE_I2C3, false, {0}, 0, 0, 0, 0, 0, 0, 0 },
};

/* Bus recovery (I2C spec 3.1.16): a slave interrupted in the middle of a
 * read (our controller timed out and was reset) keeps driving SDA low and
 * waits for clocks that never come, so every later transfer fails with the
 * bus "busy" - 0.6.0 lost the fuel gauge (I2C3) for the rest of the boot
 * that way. The pads are switched to GPIO (ALT5), SCL is pulsed up to 9
 * times until SDA is released, a STOP is sent, and the I2C mux restored.
 * Open drain is emulated by switching the direction (output low / input),
 * so nothing is ever driven high. I2C3 = pads REF_CLK_24M (SCL, mux 0x018)
 * and REF_CLK_32K (SDA, mux 0x01c) = GPIO3_IO21 / GPIO3_IO22; the stock
 * device tree uses no GPIO3 pin, so this cannot disturb anything else. */
static const struct {
    unsigned scl, sda;
    uint16_t scl_mux, sda_mux;
    const char *group;
} recovery[3] = {
    [2] = { GPIO(3, 21), GPIO(3, 22), 0x018, 0x01c, "i2c3grp" },
};

/* i.MX I2C clock divider table (divider, IFDR value). */
static const uint16_t div_table[][2] = {
    {22, 0x20}, {24, 0x21}, {26, 0x22}, {28, 0x23}, {30, 0x00}, {32, 0x24}, {36, 0x25},
    {40, 0x26}, {42, 0x03}, {44, 0x27}, {48, 0x28}, {52, 0x05}, {56, 0x29}, {60, 0x06},
    {64, 0x2A}, {72, 0x2B}, {80, 0x2C}, {88, 0x09}, {96, 0x2D}, {104, 0x0A}, {112, 0x2E},
    {128, 0x2F}, {144, 0x0C}, {160, 0x30}, {192, 0x31}, {224, 0x32}, {240, 0x0F},
    {256, 0x33}, {288, 0x10}, {320, 0x34}, {384, 0x35}, {448, 0x36}, {480, 0x13},
    {512, 0x37}, {576, 0x14}, {640, 0x38}, {768, 0x39}, {896, 0x3A}, {960, 0x17},
    {1024, 0x3B}, {1152, 0x18}, {1280, 0x3C}, {1536, 0x3D}, {1792, 0x3E}, {1920, 0x1B},
    {2048, 0x3F}, {2304, 0x1C}, {2560, 0x1D}, {3072, 0x1E}, {3840, 0x1F},
};

static inline uint32_t rd(struct i2c_bus *b, uint32_t r)          { return readw(b->base + r); }
static inline void     wr(struct i2c_bus *b, uint32_t r, uint32_t v) { writew((uint16_t)v, b->base + r); }

struct i2c_bus *i2c_get(int n)
{
    return (n >= 1 && n <= 3) ? &buses[n - 1] : NULL;
}

const char *i2c_name(struct i2c_bus *b) { return b->name; }

int i2c_init(int n, uint32_t hz)
{
    struct i2c_bus *b = i2c_get(n);
    if (!b) return -EINVAL;
    kmutex_init(&b->lock);
    ccm_gate(b->gate, true);
    uint32_t clk = ccm_perclk_hz();
    uint32_t want = clk / hz;
    uint16_t ifdr = 0x1F, div = 3840;
    for (unsigned i = 0; i < ARRAY_SIZE(div_table); i++)
        if (div_table[i][0] >= want) {
            div = div_table[i][0];
            ifdr = div_table[i][1];
            break;
        }
    wr(b, I2CR, 0);
    wr(b, IFDR, ifdr);
    wr(b, I2SR, 0);
    wr(b, I2CR, CR_IEN);
    udelay(50);
    b->ready = true;
    LOGI("%s: %lu Hz (perclk %lu / %u), bus %s", b->name, (unsigned long)(clk / div),
         (unsigned long)clk, div, (rd(b, I2SR) & SR_IBB) ? "BUSY (stuck?)" : "idle");
    return 0;
}

static void reset_controller(struct i2c_bus *b)
{
    wr(b, I2CR, 0);
    udelay(20);
    wr(b, I2SR, 0);
    wr(b, I2CR, CR_IEN);
    udelay(20);
}

static int wait_iif_us(struct i2c_bus *b, uint32_t timeout_us)
{
    uint64_t t0 = uptime_us();
    for (;;) {
        uint32_t sr = rd(b, I2SR);
        if (sr & SR_IAL) {
            b->n_arblost++;
            wr(b, I2SR, 0);
            return -EAGAIN;
        }
        if (sr & SR_IIF) {
            wr(b, I2SR, 0);
            return 0;
        }
        if (uptime_us() - t0 > timeout_us) {
            if (sr & SR_RXAK) {             /* emulators may skip IIF on NACK */
                b->n_nacks++;
                return -ENXIO;
            }
            b->n_timeouts++;
            return -ETIMEDOUT;
        }
    }
}

static int wait_iif(struct i2c_bus *b) { return wait_iif_us(b, DATA_TIMEOUT_US); }

static int send_byte_t(struct i2c_bus *b, uint8_t v, uint32_t timeout_us)
{
    wr(b, I2DR, v);
    int r = wait_iif_us(b, timeout_us);
    if (r) return r;
    if (rd(b, I2SR) & SR_RXAK) {
        b->n_nacks++;
        return -ENXIO;
    }
    return 0;
}

static int send_byte(struct i2c_bus *b, uint8_t v) { return send_byte_t(b, v, DATA_TIMEOUT_US); }
/* Address bytes of real transfers get the data timeout: a present, busy
 * device may stretch SCL, and the touch controller did so for more than 3 ms
 * (boot 1 logged "report read failed (-116)"). Bus probes (scans) keep the
 * short one so they stay fast even where a NACK is slow to show. */
static int send_addr_t(struct i2c_bus *b, uint8_t v, bool probe)
{
    return send_byte_t(b, v, probe ? TIMEOUT_US : DATA_TIMEOUT_US);
}

static int start(struct i2c_bus *b)
{
    if (!WAIT_UNTIL(!(rd(b, I2SR) & SR_IBB), TIMEOUT_US)) {
        reset_controller(b);
        if (rd(b, I2SR) & SR_IBB) {
            b->n_timeouts++;
            return -EBUSY;
        }
    }
    wr(b, I2SR, 0);
    wr(b, I2CR, CR_IEN | CR_MSTA | CR_MTX);
    if (!WAIT_UNTIL(rd(b, I2SR) & SR_IBB, TIMEOUT_US)) {
        b->n_timeouts++;
        return -ETIMEDOUT;
    }
    return 0;
}

static void stop(struct i2c_bus *b)
{
    wr(b, I2CR, CR_IEN);
    WAIT_UNTIL(!(rd(b, I2SR) & SR_IBB), TIMEOUT_US);
}

static int xfer_locked(struct i2c_bus *b, uint8_t addr, const uint8_t *w, size_t wlen,
                       uint8_t *r, size_t rlen)
{
    int err = start(b);
    if (err) return err;
    if (wlen || !rlen) {
        if ((err = send_addr_t(b, (uint8_t)(addr << 1), !wlen && !rlen))) goto out;
        for (size_t i = 0; i < wlen; i++)
            if ((err = send_byte(b, w[i]))) goto out;
    }
    if (rlen) {
        if (wlen) {
            wr(b, I2CR, CR_IEN | CR_MSTA | CR_MTX | CR_RSTA);
            udelay(2);
        }
        if ((err = send_addr_t(b, (uint8_t)((addr << 1) | 1), false))) goto out;
        wr(b, I2CR, CR_IEN | CR_MSTA | (rlen == 1 ? CR_TXAK : 0));
        (void)rd(b, I2DR);                                     /* start reception */
        for (size_t i = 0; i < rlen; i++) {
            if ((err = wait_iif(b))) goto out;
            if (i == rlen - 1)
                wr(b, I2CR, CR_IEN);                           /* STOP before last read */
            else if (i == rlen - 2)
                wr(b, I2CR, CR_IEN | CR_MSTA | CR_TXAK);       /* NACK the last byte */
            r[i] = (uint8_t)rd(b, I2DR);
        }
        WAIT_UNTIL(!(rd(b, I2SR) & SR_IBB), TIMEOUT_US);
        return 0;
    }
out:
    stop(b);
    if (err && err != -ENXIO)
        reset_controller(b);
    return err;
}

/* Free a bus held by a slave (see 'recovery' above). Bus lock held. */
static void bus_recover_locked(struct i2c_bus *b, const char *why)
{
    int n = (int)(b - buses);
    uint32_t sr0 = rd(b, I2SR);
    b->n_recover++;
    b->last_recover_ms = (uint32_t)(uptime_us() / 1000);
    if (!recovery[n].group) {
        reset_controller(b);
        LOGW("%s: %s: controller reset (I2SR 0x%02lx -> 0x%02lx); no GPIO recovery for this bus", b->name,
             why, (unsigned long)sr0, (unsigned long)rd(b, I2SR));
        return;
    }
    unsigned scl = recovery[n].scl, sda = recovery[n].sda;
    wr(b, I2CR, 0);                                       /* controller off: it lets go of the pads */
    gpio_direction_input(scl);
    gpio_direction_input(sda);
    gpio_set(scl, 0);                                     /* output value when "driven": low */
    gpio_set(sda, 0);
    writel(5, IOMUXC_BASE + recovery[n].scl_mux);
    writel(5, IOMUXC_BASE + recovery[n].sda_mux);
    udelay(10);
    int scl0 = gpio_get(scl), sda0 = gpio_get(sda), pulses = 0;
    for (; pulses < 9 && !gpio_get(sda); pulses++) {
        gpio_direction_output(scl, 0); udelay(5);
        gpio_direction_input(scl);     udelay(5);
    }
    /* STOP: SDA low -> high while SCL is high */
    gpio_direction_output(scl, 0); udelay(5);
    gpio_direction_output(sda, 0); udelay(5);
    gpio_direction_input(scl);     udelay(5);
    gpio_direction_input(sda);     udelay(5);
    int scl1 = gpio_get(scl), sda1 = gpio_get(sda);
    pinmux_apply_named(recovery[n].group);
    reset_controller(b);
    LOGW("%s: %s: bus recovery #%lu: before SCL=%d SDA=%d, %d clock pulse(s), after SCL=%d SDA=%d, I2SR 0x%02lx -> 0x%02lx%s",
         b->name, why, (unsigned long)b->n_recover, scl0, sda0, pulses, scl1, sda1, (unsigned long)sr0,
         (unsigned long)rd(b, I2SR), sda1 && scl1 ? "" : " (a line is STILL held low)");
}

/* Reset the controller after a slave misbehaved; returns 0 if the bus is idle. */
int i2c_recover(struct i2c_bus *b)
{
    if (!b || !b->ready) return -ENODEV;
    kmutex_lock(&b->lock);
    uint32_t before = rd(b, I2SR);
    reset_controller(b);
    uint32_t after = rd(b, I2SR);
    kmutex_unlock(&b->lock);
    LOGW("%s: controller reset (I2SR 0x%02lx -> 0x%02lx), %lu transfers, %lu NACKs, %lu timeouts so far",
         b->name, (unsigned long)before, (unsigned long)after, (unsigned long)b->n_xfers,
         (unsigned long)b->n_nacks, (unsigned long)b->n_timeouts);
    return (after & SR_IBB) ? -EBUSY : 0;
}

void i2c_get_stats(struct i2c_bus *b, uint32_t *xfers, uint32_t *nacks, uint32_t *timeouts)
{
    *xfers = b ? b->n_xfers : 0;
    *nacks = b ? b->n_nacks : 0;
    *timeouts = b ? b->n_timeouts : 0;
}

int i2c_transfer(struct i2c_bus *b, uint8_t addr, const void *w, size_t wlen, void *r, size_t rlen)
{
    if (!b || !b->ready) return -ENODEV;
    kmutex_lock(&b->lock);
    b->n_xfers++;
    int err = xfer_locked(b, addr, w, wlen, r, rlen);
    if (err == -EAGAIN)                                         /* arbitration lost: retry once */
        err = xfer_locked(b, addr, w, wlen, r, rlen);
    if (err && err != -ENXIO) {
        /* Timeouts / a busy bus: the next attempt meets a slave that may still
         * hold SDA. Recover now (at most every 200 ms) and try once more. */
        b->fails_in_row++;
        uint32_t now = (uint32_t)(uptime_us() / 1000);
        if (b->fails_in_row == 1 || now - b->last_recover_ms > 200) {
            char why[64];
            ksnprintf(why, sizeof(why), "transfer to 0x%02x failed (%d)", addr, err);
            bus_recover_locked(b, why);
            err = xfer_locked(b, addr, w, wlen, r, rlen);
            if (!err) LOGI("%s: bus works again after the recovery", b->name);
        }
    }
    if (!err) b->fails_in_row = 0;
    kmutex_unlock(&b->lock);
    return err;
}

int i2c_write(struct i2c_bus *b, uint8_t addr, const void *w, size_t wlen)
{
    return i2c_transfer(b, addr, w, wlen, NULL, 0);
}

int i2c_read_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t *val)
{
    return i2c_transfer(b, addr, &reg, 1, val, 1);
}

int i2c_read_regs(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_transfer(b, addr, &reg, 1, buf, n);
}

int i2c_write_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t val)
{
    uint8_t d[2] = { reg, val };
    return i2c_transfer(b, addr, d, 2, NULL, 0);
}

int i2c_update_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t v;
    int r = i2c_read_reg(b, addr, reg, &v);
    if (r) return r;
    return i2c_write_reg(b, addr, reg, (uint8_t)((v & ~mask) | (val & mask)));
}

bool i2c_probe(struct i2c_bus *b, uint8_t addr)
{
    return i2c_transfer(b, addr, NULL, 0, NULL, 0) == 0;
}

int i2c_scan(int n, uint8_t *found, int max)
{
    struct i2c_bus *b = i2c_get(n);
    if (!b || !b->ready) return -ENODEV;
    int count = 0;
    char line[128];
    int pos = 0;
    line[0] = '\0';
    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_probe(b, a)) {
            if (count < max) found[count] = a;
            count++;
            if (pos < (int)sizeof(line) - 6)
                pos += ksnprintf(line + pos, sizeof(line) - pos, " 0x%02x", a);
        }
    }
    LOGI("%s scan: %d device(s):%s", b->name, count, count ? line : " none");
    if (b->n_timeouts)
        LOGW("%s: %lu timeouts during scan (bus problem?)", b->name, (unsigned long)b->n_timeouts);
    return count;
}
