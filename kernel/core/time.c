/*
 * GlyphexOS - monotonic clock (GPT) and wall clock.
 */
#include <glyphex/time.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/kernel.h>
#include <glyphex/ccm.h>
#include <glyphex/kprintf.h>

#include "FreeRTOS.h"
#include "task.h"

#define GPT_CR   0x00
#define GPT_PR   0x04
#define GPT_SR   0x08
#define GPT_IR   0x0C
#define GPT_CNT  0x24

#define GPT_CR_EN      (1u << 0)
#define GPT_CR_ENMOD   (1u << 1)
#define GPT_CR_DBGEN   (1u << 2)
#define GPT_CR_WAITEN  (1u << 3)
#define GPT_CR_STOPEN  (1u << 5)
#define GPT_CR_CLKSRC(x) ((x) << 6)
#define GPT_CR_FRR     (1u << 9)
#define GPT_CR_EN_24M  (1u << 10)
#define GPT_CR_SWR     (1u << 15)

static bool     gpt_ready;
static uint32_t last_cnt;
static uint64_t high_bits;
static uint64_t wall_base;          /* unix seconds at uptime 0 */
static bool     wall_valid;
static enum time_source source = TS_NONE;
static char     source_desc[64] = "none";

/* Cortex-A9 MPCore global timer (fallback time base, clocked by PERIPHCLK). */
#define GT_LO   0x200
#define GT_HI   0x204
#define GT_CTRL 0x208
static uint32_t gt_mhz;              /* global timer ticks per microsecond */

enum time_source time_source(void) { return source; }
const char *time_source_name(void) { return source_desc; }

/* Does the GPT counter move? Loop-count bounded, independent of any timer. */
static bool gpt_counts(void)
{
    uint32_t c0 = readl(GPT_BASE + GPT_CNT);
    for (uint32_t i = 0; i < 2000000u; i++)
        if (readl(GPT_BASE + GPT_CNT) != c0)
            return true;
    return false;
}

static void gpt_start(uint32_t clksrc, uint32_t prescaler)
{
    writel(0, GPT_BASE + GPT_CR);
    writel(0, GPT_BASE + GPT_IR);
    writel(GPT_CR_SWR, GPT_BASE + GPT_CR);
    for (int i = 0; i < 100000 && (readl(GPT_BASE + GPT_CR) & GPT_CR_SWR); i++)
        ;
    writel(0x3F, GPT_BASE + GPT_SR);
    uint32_t cr = GPT_CR_FRR | GPT_CR_ENMOD | GPT_CR_WAITEN | GPT_CR_STOPEN | GPT_CR_DBGEN;
    if (clksrc == 5)
        writel(cr | GPT_CR_EN_24M, GPT_BASE + GPT_CR);          /* enable 24M input first */
    writel(cr | (clksrc == 5 ? GPT_CR_EN_24M : 0) | GPT_CR_CLKSRC(clksrc), GPT_BASE + GPT_CR);
    writel(prescaler, GPT_BASE + GPT_PR);
    setbits32(GPT_BASE + GPT_CR, GPT_CR_EN);
}

void time_init(void)
{
    ccm_gate(GATE_GPT_BUS, true);
    ccm_gate(GATE_GPT_SERIAL, true);

    /* 1. 24 MHz crystal: PRESCALER24M = 0 (/1), PRESCALER = 23 (/24) -> 1 MHz. */
    gpt_start(5, 23);
    if (gpt_counts()) {
        source = TS_GPT;
        ksnprintf(source_desc, sizeof(source_desc), "GPT, 24 MHz crystal / 24");
    } else {
        /* 2. high-frequency reference (= perclk, 24 MHz oscillator after ccm_init). */
        uint32_t per = ccm_perclk_hz();
        gpt_start(2, per >= 1000000 ? per / 1000000 - 1 : 23);
        if (gpt_counts()) {
            source = TS_GPT;
            ksnprintf(source_desc, sizeof(source_desc), "GPT, perclk %lu Hz (crystal input dead)",
                      (unsigned long)per);
        } else {
            /* 3. Cortex-A9 global timer: PERIPHCLK = ARM clock / 2. */
            writel(0, GPT_BASE + GPT_CR);
            uint32_t periph = ccm_arm_hz() / 2;
            gt_mhz = periph / 1000000u;
            if (gt_mhz == 0) gt_mhz = 396;
            writel(0, SCU_BASE + GT_CTRL);
            writel(0, SCU_BASE + GT_LO);
            writel(0, SCU_BASE + GT_HI);
            writel(1, SCU_BASE + GT_CTRL);
            source = TS_GLOBAL;
            ksnprintf(source_desc, sizeof(source_desc), "A9 global timer, %lu MHz (GPT dead)",
                      (unsigned long)gt_mhz);
        }
    }
    last_cnt = 0;
    high_bits = 0;
    gpt_ready = true;
}

uint64_t uptime_us(void)
{
    if (!gpt_ready)
        return 0;
    if (source == TS_GLOBAL) {
        uint32_t hi, lo;
        do {
            hi = readl(SCU_BASE + GT_HI);
            lo = readl(SCU_BASE + GT_LO);
        } while (hi != readl(SCU_BASE + GT_HI));
        return (((uint64_t)hi << 32) | lo) / gt_mhz;
    }
    uint32_t f = irq_save();
    uint32_t c = readl(GPT_BASE + GPT_CNT);
    if (c < last_cnt)
        high_bits += 1ull << 32;
    last_cnt = c;
    uint64_t r = high_bits | c;
    irq_restore(f);
    return r;
}

uint64_t time_runtime_counter(void)
{
    return uptime_us();
}

void udelay(uint32_t us)
{
    if (!gpt_ready) {
        /* Rough fallback before the GPT runs (~1 GHz core, ~4 cycles/iter). */
        for (volatile uint32_t i = 0; i < us * 250u; i++)
            ;
        return;
    }
    uint64_t end = uptime_us() + us;
    while (uptime_us() < end)
        ;
}

void mdelay(uint32_t ms)
{
    while (ms--)
        udelay(1000);
}

void msleep(uint32_t ms)
{
    if (can_block()) {
        TickType_t t = pdMS_TO_TICKS(ms);
        vTaskDelay(t ? t : 1);
    } else {
        mdelay(ms);
    }
}

void time_set_wallclock(uint64_t unix_seconds)
{
    wall_base = unix_seconds - uptime_us() / 1000000u;
    wall_valid = true;
}

uint64_t time_wallclock(void)
{
    return wall_valid ? wall_base + uptime_us() / 1000000u : 0;
}

bool time_wallclock_valid(void)
{
    return wall_valid;
}

/* Howard Hinnant's days_from_civil / civil_from_days. */
uint64_t ktm_to_unix(const struct ktm *t)
{
    int y = t->year - (t->mon <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned m = (unsigned)t->mon;
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)t->mday - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return (uint64_t)(days * 86400 + t->hour * 3600 + t->min * 60 + t->sec);
}

void unix_to_ktm(uint64_t secs, struct ktm *t)
{
    int64_t z = (int64_t)(secs / 86400) + 719468;
    uint32_t rem = (uint32_t)(secs % 86400);
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    t->mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    t->mon = (int)(mp < 10 ? mp + 3 : mp - 9);
    t->year = y + (t->mon <= 2);
    t->hour = (int)(rem / 3600);
    t->min = (int)(rem / 60 % 60);
    t->sec = (int)(rem % 60);
    t->wday = (int)((secs / 86400 + 4) % 7);
}
