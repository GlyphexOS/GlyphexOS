/*
 * GlyphexOS - deep sleep (include/glyphex/suspend.h, docs/power.md).
 *
 * Two depths:
 *
 *   STOP  the ARM core and almost every clock stop, the DDR goes to
 *         self-refresh, only the 32 kHz domain (SNVS), the GPIO wake logic and
 *         the GPC stay alive. CCM settings as Linux's "standby" for this SoC
 *         family (imx6_set_lpm STOP_POWER_ON, i.MX6SL bypass bits, ERR007265).
 *   WAIT  only the ARM clock stops; buses, PLLs and peripherals keep running,
 *         DDR idles in automatic self-refresh. Every interrupt except the wake
 *         sources is masked, so the 1 kHz tick does not wake the CPU. Uses more
 *         power than STOP but cannot lose any state: the fallback if STOP ever
 *         fails on a board.
 *
 *   DEEP  (0.12) as the stock firmware's suspend: the 24 MHz oscillator and the
 *         analog regulators stop too, the PMIC lowers its voltages, the DDR is
 *         put into self-refresh by request and its pins are switched off. The
 *         last steps run from on-chip RAM (suspend_low.S).
 *   OFF   (0.12) DEEP, and the ARM core loses its power: it comes back through
 *         the boot ROM. What the stock kernel does (0.66 mA on this board,
 *         says its own table); STOP was measured at 15-20 mA, WAIT at 60 mA.
 *
 * Which one is used: the deepest that has not failed on this reader with this
 * system version (userspace/init.c, /var/lib/glyphex/sleep-level).
 *
 * Wake sources: power button (GPIO5_IO08, interrupt unmasked since 0.8.2),
 * the PMIC's power key latch (RC5T619 PWRON -> GPIO5_IO11, 0.8.2, as the stock
 * kernel's ricoh619-pwrkey), sleep cover (GPIO5_IO12), and an SNVS RTC alarm
 * (timed power-off).
 *
 * Safety net (0.5.1, after the first device run of 0.5.0 never woke from STOP):
 *  - breadcrumbs in SNVS_LPGPR, which survives a reset: the next boot logs
 *    the last step reached (pm_check_last_sleep);
 *  - the WDOG1 watchdog keeps counting while asleep (WDZST = 0, 32 kHz clock)
 *    and is serviced from a guard alarm every GUARD_S seconds, which wakes the
 *    CPU for well under a millisecond without leaving the sleep loop. If the
 *    SoC cannot wake, the watchdog resets it after WDOG_S seconds, so the
 *    device restarts by itself instead of needing a 10 s button hold;
 *  - after waking from DEEP/OFF a checksum of the memory is compared before
 *    anything runs from it; if it differs the watchdog resets the SoC at once;
 *  - init goes one depth up after a failed sleep. An empty battery or a held
 *    power button is not a failed sleep (until 0.11 an empty battery switched
 *    the reader to WAIT for good: 79 % to 0 % in 18 hours).
 *
 * The display, front light, touch controller, Wi-Fi and LED are switched off
 * by the caller first.
 */
#define LOG_TAG "sleep"
#include <glyphex/suspend.h>
#include <glyphex/suspend_low.h>
#include <glyphex/arch.h>
#include <glyphex/io.h>
#include <glyphex/imx6sll.h>
#include <glyphex/gpio.h>
#include <glyphex/power.h>
#include <glyphex/soc.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>

#include <string.h>
#include <stdlib.h>

#define CCM_CCR     (CCM_BASE + 0x00)
#define CCM_CLPCR   (CCM_BASE + 0x54)
#define CCM_CGPR    (CCM_BASE + 0x64)
#define CCM_CCDR    (CCM_BASE + 0x04)
#define GPC_CNTR    (GPC_BASE + 0x00)
#define GPC_IMR(n)  (GPC_BASE + 0x08 + 4 * (n))     /* n = 0..3 */
#define GPC_PGC_DISP_CTRL (GPC_BASE + 0x240)
#define GPC_PGC_PU_CTRL   (GPC_BASE + 0x260)
#define GPC_PGC_CPU_CTRL  (GPC_BASE + 0x2A0)
#define ANADIG_REG_2P5  (ANATOP_BASE + 0x130)
#define ANADIG_REG_CORE (ANATOP_BASE + 0x140)
#define ANADIG_MISC0 (ANATOP_BASE + 0x150)
#define SRC_GPR1    (SRC_BASE + 0x20)
#define SRC_GPR2    (SRC_BASE + 0x24)
#define MMDC_MDMISC (MMDC_BASE + 0x18)
#define IOMUXC_GPR1 (IOMUXC_GPR_BASE + 0x04)
#define MMDC_MAPSR  (MMDC_BASE + 0x404)
#define SNVS_HPCOMR (SNVS_BASE + 0x04)
#define SNVS_LPCR   (SNVS_BASE + 0x38)
#define SNVS_LPSR   (SNVS_BASE + 0x4C)
#define SNVS_LPSRTCMR (SNVS_BASE + 0x50)
#define SNVS_LPSRTCLR (SNVS_BASE + 0x54)
#define SNVS_LPTAR  (SNVS_BASE + 0x58)
#define SNVS_LPGPR  (SNVS_BASE + 0x68)
#define GICD_ISENABLER (GICD_BASE + 0x100)
#define GICD_ICENABLER (GICD_BASE + 0x180)
#define GPIO5_ISR   (GPIO_BASE(5) + 0x18)

#define MARKER "/var/lib/glyphex/sleeping"

#define IRQ_GPIO5_LO   IRQ_GPIO_LO(5)
#define IRQ_SNVS_LP    IRQ_SPI(4)

#define GUARD_S  15u            /* guard alarm: service the watchdog */
#define GUARD_DEEP_S 30u        /* the same in DEEP/OFF, where every guard wake costs a few ms of full power */
#define WDOG_DEEP_S  70u
#define WDOG_S   40u            /* reset if the SoC could not wake for this long (0.8.1: was 90 s,
                                   longer than people wait before holding the button 10 s) */

/* Breadcrumb format in SNVS_LPGPR: 0x5Ldsssss, d = depth, s = step. */
#define CRUMB_MAGIC 0x5C000000u
#define CRUMB_MASK  0xFF000000u
enum {
    STEP_MARKER = 1, STEP_WAKE_SOURCES, STEP_GIC_GPC, STEP_CLPCR, STEP_WFI, STEP_AFTER_WFI,
    STEP_GUARD_TICK, STEP_RUN, STEP_RESTORED, STEP_RTC, STEP_DONE,
    /* suspend_low.S */
    STEP_SELFREF = 0x20, STEP_PINS, STEP_DSM, STEP_ROM, STEP_PINS_ON, STEP_DDR_ON, STEP_SUM_BAD, STEP_DDR_FAIL,
    STEP_RESUMED,
    STEP_POWEROFF = 0x40,
};
static const char *step_name(unsigned s)
{
    switch (s) {
    case STEP_MARKER: return "marker written";
    case STEP_WAKE_SOURCES: return "wake sources armed";
    case STEP_GIC_GPC: return "interrupt controllers set";
    case STEP_CLPCR: return "low-power mode written";
    case STEP_WFI: return "executing WFI (asleep)";
    case STEP_AFTER_WFI: return "returned from WFI";
    case STEP_GUARD_TICK: return "asleep, serviced the watchdog on a guard alarm";
    case STEP_RUN: return "back in RUN mode";
    case STEP_RESTORED: return "interrupts restored";
    case STEP_RTC: return "PMIC clock read";
    case STEP_DONE: return "done";
    case STEP_SELFREF: return "putting the memory into self-refresh";
    case STEP_PINS: return "memory asleep, its pins off";
    case STEP_DSM: return "in deep sleep (nothing woke it, or it could not start again)";
    case STEP_ROM: return "back through the boot ROM";
    case STEP_PINS_ON: return "memory pins on again";
    case STEP_DDR_ON: return "memory awake, checking it";
    case STEP_SUM_BAD: return "the memory had changed while asleep: restarted at once";
    case STEP_DDR_FAIL: return "the memory did not leave self-refresh: restarted at once";
    case STEP_RESUMED: return "memory intact, restoring the processor";
    case STEP_POWEROFF: return "power-off requested from the PMIC";
    default: return "unknown";
    }
}

static void crumb(int depth, unsigned step)
{
    writel(CRUMB_MAGIC | ((uint32_t)(depth & 0xF) << 20) | (step & 0xFFFFF), SNVS_LPGPR);
}

static volatile uint32_t wake_gpio;
static bool trial;
/* A depth that has not worked yet: short guard periods, so a reader that
 * cannot wake restarts after 20 s instead of 40-70 s. */
void pm_set_trial(bool on) { trial = on; }

static void wake_irq(unsigned gpio, void *arg) { (void)arg; wake_gpio = gpio; }

static uint32_t srtc_seconds(void)
{
    uint32_t mr, lr, mr2;
    do {
        mr = readl(SNVS_LPSRTCMR) & 0x7FFF;
        lr = readl(SNVS_LPSRTCLR);
        mr2 = readl(SNVS_LPSRTCMR) & 0x7FFF;
    } while (mr != mr2);
    return (mr << 17) | (lr >> 15);
}

static bool srtc_ready(void)
{
    if (!(readl(SNVS_LPCR) & 1)) {
        writel(readl(SNVS_HPCOMR) | (1u << 31), SNVS_HPCOMR);   /* non-privileged access */
        writel(readl(SNVS_LPCR) | 1, SNVS_LPCR);                /* start the 32 kHz counter */
        for (int i = 0; i < 1000 && !(readl(SNVS_LPCR) & 1); i++) udelay(10);
    }
    return readl(SNVS_LPCR) & 1;
}

static void alarm_at(uint32_t when)
{
    writel(readl(SNVS_LPCR) & ~2u, SNVS_LPCR);
    for (int i = 0; i < 100 && (readl(SNVS_LPCR) & 2u); i++) udelay(10);
    writel(1, SNVS_LPSR);                                       /* clear LPTA */
    writel(when, SNVS_LPTAR);
    writel(readl(SNVS_LPCR) | 2u, SNVS_LPCR);                   /* alarm enable */
}

const char *pm_depth_name(int depth)
{
    static const char *const names[] = { "STOP", "WAIT", "DEEP", "OFF" };
    return depth >= 0 && depth < (int)ARRAY_SIZE(names) ? names[depth] : "?";
}

int pm_depth_from_name(const char *name)
{
    for (int d = 0; d <= PM_DEPTH_OFF; d++)
        if (!strncmp(name, pm_depth_name(d), strlen(pm_depth_name(d)))) return d;
    return PM_DEPTH_STOP;
}

/* The next more careful depth after one that failed. */
int pm_depth_safer(int depth)
{
    return depth == PM_DEPTH_OFF ? PM_DEPTH_DEEP : depth == PM_DEPTH_DEEP ? PM_DEPTH_STOP : PM_DEPTH_WAIT;
}

void pm_note_poweroff(void) { crumb(0, STEP_POWEROFF); }

int pm_check_last_sleep(void)
{
    int failed = -1;
    uint32_t g = srtc_ready() ? readl(SNVS_LPGPR) : 0;
    bool crumb_ok = (g & CRUMB_MASK) == CRUMB_MAGIC;
    unsigned step = g & 0xFFFFF;
    const struct soc_info *si = soc_info();
    uint8_t poff = rc5t619_poweroff_history();

    if (crumb_ok && step == STEP_POWEROFF) {
        /* The PMIC was told to cut the power; if we are here through a reset
         * instead of a power-on, the power-off did not happen. */
        if (si && (si->wdog_wrsr & 0x3))
            LOGE("the last power-off did not cut the power: the watchdog restarted the device instead "
                 "(WRSR 0x%04x)", si->wdog_wrsr);
        else
            LOGI("last shutdown: powered off normally");
    }

    char b[64];
    ssize_t n = vfs_read_file(MARKER, b, sizeof(b) - 1);
    if (n > 0) {
        b[n] = 0;
        /* What ended it. Seen on this reader: a watchdog or software reset
         * shows in WRSR (bit 1 / bit 0) and keeps the breadcrumb; when the
         * PMIC cuts the power WRSR says "power-on" (bit 4), the breadcrumb is
         * gone and the PMIC knows why: bit 2 = battery too low, bit 0 =
         * button held 10 s. Nobody holds the button that long on a reader
         * that wakes up, so that counts as a failure too, except for STOP,
         * which is known to work (0.8.0 went down to WAIT for it). */
        bool reset = si && (si->wdog_wrsr & 0x3);
        int d = pm_depth_from_name(b);
        if (!reset && (poff & 4)) {
            LOGW("the last deep sleep (%s) ended because the battery was empty (power-off history 0x%02x): "
                 "not a failed sleep", b, poff);
        } else if (crumb_ok && step == STEP_DONE) {
            LOGW("the last deep sleep (%s) did wake up; the device restarted right after it", b);
        } else if (reset) {
            failed = d;
            LOGE("the last deep sleep (%s) never woke up: the sleep watchdog restarted the device", b);
        } else {
            if (d == PM_DEPTH_DEEP || d == PM_DEPTH_OFF) failed = d;
            LOGE("the last deep sleep (%s) ended with the power cut (%s, power-off history 0x%02x)", b,
                 (poff & 1) ? "the power button was held for 10 s: it did not wake" : "power lost", poff);
        }
        if (crumb_ok && step < STEP_POWEROFF)
            LOGW("last step reached: %u = %s (SNVS_LPGPR 0x%08lx, WRSR 0x%04x)", step, step_name(step),
                 (unsigned long)g, si ? si->wdog_wrsr : 0);
        vfs_unlink(MARKER);
    }
    if (srtc_ready()) writel(0, SNVS_LPGPR);
    return failed;
}

/* ------------------------------------------------------------ DEEP and OFF */

/* The code and its data in on-chip RAM, where the stock kernel puts them too
 * (0x900000-0x904FFF belongs to the boot ROM and U-Boot). */
#define LOW_CTX   ((struct pm_low *)(OCRAM_BASE + 0x5000))
#define LOW_CODE  (OCRAM_BASE + 0x5200)

/* The DDR pins of the i.MX6SLL (IOMUXC pad controls): DQM0-3, B0DS-B3DS,
 * MODE_CTL, MODE, SDCLK0, ADDDS, SDCKE0, SDCKE1. Asleep all are 0 (driver
 * off), except the clock enables, which keep their pull-down. */
static const struct { uint16_t off, sleep; } ddr_pins[] = {
    { 0x294, 0 }, { 0x298, 0 }, { 0x29C, 0 }, { 0x2A0, 0 }, { 0x544, 0 }, { 0x54C, 0 }, { 0x554, 0 },
    { 0x558, 0 }, { 0x530, 0 }, { 0x540, 0 }, { 0x2AC, 0 }, { 0x52C, 0 }, { 0x2A4, 0x1000 }, { 0x2A8, 0x1000 },
};

extern char _image_start[], __exidx_start[];

static bool low_ready(void)
{
    static int state;                                         /* 0 = not tried, 1 = ready, -1 = no */
    if (state) return state > 0;
    state = -1;
    size_t size = (size_t)(pm_ocram_end - pm_ocram_code);
    uint32_t misc = readl(MMDC_MDMISC);
    if (size > 0x800) { LOGE("sleep code too big for its place in OCRAM (%lu bytes)", (unsigned long)size); return false; }
    if (misc & 4) { LOGW("two-channel LPDDR2 (MDMISC 0x%08lx): DEEP is not supported, using STOP", (unsigned long)misc); return false; }
    for (size_t i = 0; i < size; i += 4) writel(*(uint32_t *)(pm_ocram_code + i), LOW_CODE + i);
    for (size_t i = 0; i < size; i += 4)
        if (readl(LOW_CODE + i) != *(uint32_t *)(pm_ocram_code + i)) {
            LOGE("OCRAM at 0x%08lx does not keep data: using STOP", (unsigned long)(LOW_CODE + i));
            return false;
        }
    static const char *const ddr[] = { "DDR3", "LPDDR2", "?", "LPDDR3" };
    LOGI("deep sleep code: %lu bytes at 0x%08lx; memory %s (MDMISC 0x%08lx), SoC LDOs 0x%08lx (ARM %s, SoC %s)",
         (unsigned long)size, (unsigned long)LOW_CODE, ddr[(misc >> 3) & 3], (unsigned long)misc,
         (unsigned long)readl(ANADIG_REG_CORE), (readl(ANADIG_REG_CORE) & 0x1F) == 0x1F ? "bypassed" : "regulated",
         ((readl(ANADIG_REG_CORE) >> 18) & 0x1F) == 0x1F ? "bypassed" : "regulated");
    state = 1;
    return true;
}

static void low_setup(int depth, bool full_check)
{
    struct pm_low *c = LOW_CTX;
    writel(
#ifdef GLYPHEX_QEMU
           PM_LOW_SIM,
#else
           0,
#endif
           (uintptr_t)&c->flags);
    writel((uint32_t)pm_low_resume, (uintptr_t)&c->resume);
    writel((uint32_t)_image_start, (uintptr_t)&c->text_start);
    writel((uint32_t)__exidx_start, (uintptr_t)&c->text_end);
    writel(full_check ? 4 : 256, (uintptr_t)&c->stride);
    writel(CRUMB_MAGIC | ((uint32_t)(depth & 0xF) << 20), (uintptr_t)&c->crumb);
    unsigned n = 0;
#ifdef GLYPHEX_QEMU
    (void)ddr_pins;
#else
    for (; n < ARRAY_SIZE(ddr_pins); n++) {
        writel(ddr_pins[n].off, (uintptr_t)&c->io[n].off);
        writel(readl(IOMUXC_BASE + ddr_pins[n].off), (uintptr_t)&c->io[n].on);
        writel(ddr_pins[n].sleep, (uintptr_t)&c->io[n].off_val);
    }
#endif
    writel(n, (uintptr_t)&c->io_count);
    writel((uint32_t)(LOW_CODE + (uint32_t)(pm_ocram_rom_entry - pm_ocram_code)), SRC_GPR1);
    writel((uint32_t)c, SRC_GPR2);
}

/* The analog part in deep sleep, as the stock kernel: 2.5 V regulator off
 * (LPDDR) or weak (DDR3), stronger gate drive for the power switches, SNVS
 * fed only from its own supply. */
static void anatop_sleep(bool on)
{
    bool lpddr = ((readl(MMDC_MDMISC) >> 3) & 3) != 0;
    uintptr_t reg = on ? 4 : 8;                               /* SET : CLR */
    writel(lpddr ? 8u : 0x40000u, ANADIG_REG_2P5 + reg);
    writel(0x20000000u, ANADIG_REG_CORE + reg);
    writel(0x1000u, ANADIG_MISC0 + reg);
}

/* Low-power mode, with the ERR007265 workaround: IRQ 32 (kept pending through
 * GPR1.GINT) is unmasked while the mode is written, so the SoC cannot enter
 * it before the WFI. */
static void lpm_write(uint32_t v)
{
    writel(readl(GPC_IMR(0)) & ~1u, GPC_IMR(0));
    writel(v, CCM_CLPCR);
    writel(readl(GPC_IMR(0)) | 1u, GPC_IMR(0));
}

/* One stay in DEEP/OFF. Interrupts off, wake sources set. 0 = slept. */
static int low_sleep(int depth, uint32_t clpcr_run, bool vstby, bool full_check)
{
    static struct gic_state gic;
    low_setup(depth, full_check);
    gic_save(&gic);
    writel(depth == PM_DEPTH_OFF, GPC_PGC_CPU_CTRL);
    uint32_t v = (clpcr_run & ~3u) | 2u | (1u << 2)           /* STOP, do not wait for a PMIC "ready" */
               | (1u << 6) | (3u << 9)                        /* SBYOS: 24 MHz off; longest voltage settling time */
               | (vstby ? 1u << 8 : 0)                        /* VSTBY: the PMIC's sleep voltages */
               | (1u << 16) | (1u << 19);                     /* well bias; no MMDC handshake (we did it ourselves) */
    setbits32(CCM_CCR, 7u << 16);                             /* well bias count */
    uint32_t ccr = readl(CCM_CCR);
    anatop_sleep(true);
    lpm_write(v);
    int r = pm_low_enter(LOW_CTX, (void *)LOW_CODE);
    writel(clpcr_run & ~3u, CCM_CLPCR);
    writel(0, SRC_GPR1);                                      /* a later restart must not be taken for a wake-up */
    writel(0, SRC_GPR2);
    if (readl((uintptr_t)&LOW_CTX->via_rom)) gic_restore(&gic);
    anatop_sleep(false);
    writel(0, GPC_PGC_CPU_CTRL);
    /* bypass counter off; the GPC must be masked while it changes */
    uint32_t imr[4];
    for (int i = 0; i < 4; i++) { imr[i] = readl(GPC_IMR(i)); writel(0xFFFFFFFFu, GPC_IMR(i)); }
    writel(ccr & ~(1u << 27), CCM_CCR);
    writel(ccr & ~((1u << 27) | (0x3Fu << 21) | (7u << 16)), CCM_CCR);
    udelay(65);
    for (int i = 0; i < 4; i++) writel(imr[i], GPC_IMR(i));
    return r;
}

/* Off-device check (QEMU): the whole way down and back with a simulated loss
 * of the core's power. */
bool pm_low_selftest(void)
{
    if (!low_ready()) return false;
    volatile double f = 1.5;
    uint32_t flags = irq_save();
    uint32_t before = readl(GICD_ISENABLER + 4);
    int r = low_sleep(PM_DEPTH_OFF, readl(CCM_CLPCR), false, true);
    bool ok = r == 0 && readl((uintptr_t)&LOW_CTX->via_rom) == 1 && readl(GICD_ISENABLER + 4) == before;
    irq_restore(flags);
    f *= 2;
    return ok && f == 3.0;
}

int pm_deep_sleep(int depth, uint32_t max_seconds, uint32_t *slept_ms, char *why, size_t whylen)
{
    *slept_ms = 0;
    /* Someone is pressing the power button right now (often: trying to wake
     * the reader just as it falls asleep): do not sleep at all. With the
     * button held, no edge would come to wake it, and a 10 s hold makes the
     * PMIC cut the power (what happened on 2026-12-11). */
    if (power_button_pressed()) {
        ksnprintf(why, whylen, "power button");
        LOGI("power button is down: not going to sleep");
        return PM_WAKE_POWER;
    }
    bool low = depth == PM_DEPTH_DEEP || depth == PM_DEPTH_OFF;
    if (low && (!srtc_ready() || !low_ready())) { low = false; depth = PM_DEPTH_STOP; }   /* never without the watchdog guard */
    bool stop = depth != PM_DEPTH_WAIT;
    /* the SoC's own LDOs need some headroom; bypassed they get 0.9 V like stock */
    bool bypassed = ((readl(ANADIG_REG_CORE) >> 18) & 0x1F) == 0x1F;
    bool vstby = low && rc5t619_sleep_voltages(bypassed ? 900 : 975);
    bool srtc = srtc_ready();
    uint32_t t0 = srtc ? srtc_seconds() : 0;
    struct ktm rtc0;
    bool rtc_ok = rc5t619_rtc_read(&rtc0) == 0;

    /* marker for the next boot, flushed before anything is switched off */
    char when[48];
    ksnprintf(when, sizeof(when), "%s %04d-%02d-%02d %02d:%02d:%02d UTC", pm_depth_name(depth), rtc0.year,
              rtc0.mon, rtc0.mday, rtc0.hour, rtc0.min, rtc0.sec);
    vfs_write_file(MARKER, when, strlen(when), false);
    vfs_sync_all();
    crumb(depth, STEP_MARKER);

    /* What decides whether the SoC comes back (logged once per boot in full). */
    static bool dumped;
    uint32_t clpcr = readl(CCM_CLPCR);
    static unsigned low_count;
    if (!dumped) {
        dumped = true;
        LOGI("before %s: CLPCR 0x%08lx CGPR 0x%08lx GPC_CNTR 0x%08lx PGC cpu 0x%lx pu 0x%lx disp 0x%lx "
             "MISC0 0x%08lx GPR1 0x%08lx MAPSR 0x%08lx CCDR 0x%08lx",
             pm_depth_name(depth), (unsigned long)clpcr, (unsigned long)readl(CCM_CGPR),
             (unsigned long)readl(GPC_CNTR), (unsigned long)readl(GPC_PGC_CPU_CTRL),
             (unsigned long)readl(GPC_PGC_PU_CTRL), (unsigned long)readl(GPC_PGC_DISP_CTRL),
             (unsigned long)readl(ANADIG_MISC0), (unsigned long)readl(IOMUXC_GPR1),
             (unsigned long)readl(MMDC_MAPSR), (unsigned long)readl(CCM_CCDR));
    }
    bool guard = srtc;
    LOGI("entering deep sleep, %s mode (wake: power button, cover%s%s)", pm_depth_name(depth),
         srtc && max_seconds ? ", alarm" : "", guard ? "; watchdog guard on" : "; NO watchdog guard (SNVS clock off)");
    klog_sync();

    /* wake sources. The power key wakes on both edges (0.8.1): a press that
     * began just before the WFI still wakes the SoC when it is released. */
    wake_gpio = 0;
    gpio_irq_request(PIN_POWER_KEY, GPIO_IRQ_BOTH, wake_irq, NULL);
    gpio_irq_request(PIN_HALL, GPIO_IRQ_BOTH, wake_irq, NULL);
    /* 0.8.2: unmask them. gpio_irq_request() only sets the edge; until 0.8.1
     * the key and the cover never raised the GPIO5 interrupt at all, so a press
     * could not wake the SoC: it was only noticed at the next watchdog guard
     * alarm (every 15 s, 40 s before 0.8.1), and only if the edge had latched
     * or the button was still down then ("woke up after 360 s" = 24 x 15 s). */
    gpio_irq_enable(PIN_POWER_KEY, true);
    gpio_irq_enable(PIN_HALL, true);
    gpio_irq_enable(PIN_TOUCH_IRQ, false);
    /* Second path, as the stock kernel: the PMIC latches a power key press and
     * holds GPIO5_IO11 low until we clear it, so even a press whose GPIO edge
     * is lost while the clocks are stopped is seen at the next guard alarm. */
    bool pmic_wake = rc5t619_key_wake_arm();
    if (pmic_wake) {
        gpio_irq_request(PIN_RICOH_IRQ, GPIO_IRQ_LOW, wake_irq, NULL);
        gpio_irq_enable(PIN_RICOH_IRQ, true);
    }
    uint32_t deadline = srtc && max_seconds ? t0 + max_seconds : 0;
    if (guard) {
        wdog_guard_start(trial ? 20 : low ? WDOG_DEEP_S : WDOG_S);
        uint32_t next = t0 + (trial ? 5 : low ? GUARD_DEEP_S : GUARD_S);
        alarm_at(deadline && deadline < next ? deadline : next);
    }
    crumb(depth, STEP_WAKE_SOURCES);

    uint32_t flags = irq_save();
    /* GIC: only the wake interrupts stay enabled */
    uint32_t gic_saved[5];
    for (int i = 0; i < 5; i++) {
        gic_saved[i] = readl(GICD_ISENABLER + 4 * i);
        writel(0xFFFFFFFFu, GICD_ICENABLER + 4 * i);
    }
    writel(1u << (IRQ_GPIO5_LO % 32), GICD_ISENABLER + 4 * (IRQ_GPIO5_LO / 32));
    writel(1u << (IRQ_SNVS_LP % 32), GICD_ISENABLER + 4 * (IRQ_SNVS_LP / 32));
    writel(1u << (IRQ_SNVS_RTC % 32), GICD_ISENABLER + 4 * (IRQ_SNVS_RTC / 32));
    /* GPC: what may wake the SoC from STOP (bit = SPI number; 1 = masked) */
    uint32_t imr_saved[4];
    for (int i = 0; i < 4; i++) { imr_saved[i] = readl(GPC_IMR(i)); writel(0xFFFFFFFFu, GPC_IMR(i)); }
    int g = IRQ_GPIO5_LO - 32, s1 = IRQ_SNVS_LP - 32, s2 = IRQ_SNVS_RTC - 32;
    writel(readl(GPC_IMR(g / 32)) & ~(1u << (g % 32)), GPC_IMR(g / 32));
    writel(readl(GPC_IMR(s1 / 32)) & ~(1u << (s1 % 32)), GPC_IMR(s1 / 32));
    writel(readl(GPC_IMR(s2 / 32)) & ~(1u << (s2 % 32)), GPC_IMR(s2 / 32));
    /* Power gating stays off in STOP: a powered-down CPU needs the boot ROM's
     * resume path (not implemented), a powered-down display domain would lose
     * the EPDC/PXP setup. */
    uint32_t pgc_cpu = readl(GPC_PGC_CPU_CTRL), pgc_pu = readl(GPC_PGC_PU_CTRL), pgc_disp = readl(GPC_PGC_DISP_CTRL);
    writel(pgc_cpu & ~1u, GPC_PGC_CPU_CTRL);
    writel(pgc_pu & ~1u, GPC_PGC_PU_CTRL);
    writel(pgc_disp & ~1u, GPC_PGC_DISP_CTRL);
    /* DDR: automatic self-refresh when idle */
    uint32_t mapsr = readl(MMDC_MAPSR);
    writel((mapsr & ~1u & ~0xFF00u) | (0x10u << 8), MMDC_MAPSR);
    crumb(depth, STEP_GIC_GPC);
    /* CCM: STOP (or WAIT) on WFI */
    uint32_t cgpr = readl(CCM_CGPR);
    if (low) writel(cgpr & ~(1u << 17), CCM_CGPR);
    else if (stop) writel(cgpr | (1u << 17), CCM_CGPR);        /* INT_MEM_CLK_LPM */
    uint32_t v = clpcr & ~(3u | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 18) | (1u << 19));
    if (stop)
        v |= 2u | (1u << 2) | (1u << 19);                      /* STOP, bypass PMIC ready + MMDC ch0 handshake */
    else
        v |= 1u | (1u << 5);                                   /* WAIT, ARM clock off */
    writel(readl(IOMUXC_GPR1) | (1u << 12), IOMUXC_GPR1);     /* ERR007265: IRQ 32 always pending ... */
    if (!low) lpm_write(v);                                   /* ... see lpm_write(); DEEP/OFF write it themselves */
    crumb(depth, STEP_CLPCR);

    bool alarm = false;
    uint32_t guard_ticks = 0, rom_wakes = 0;
    bool refused = false;
    uint32_t wake_isr = 0, wake_lpsr = 0;
    bool wake_key = false, wake_pmic = false, wake_at_guard = false;
    for (;;) {
        if (low) {
            /* the whole kernel is checked the first few times after a start */
            if (low_sleep(depth, clpcr, vstby, low_count++ < 3) != 0) {
                refused = true;                                /* the DDR would not sleep: STOP instead */
                low = false;
                writel(cgpr | (1u << 17), CCM_CGPR);
                lpm_write(v);
            } else if (readl((uintptr_t)&LOW_CTX->via_rom)) rom_wakes++;
        }
        if (!low) {
            crumb(depth, STEP_WFI);
            dsb();
            __asm__ volatile("wfi" ::: "memory");
            __asm__ volatile("isb" ::: "memory");
        }
        crumb(depth, STEP_AFTER_WFI);
        uint32_t gisr = readl(GPIO5_ISR) & ((1u << 8) | (1u << 12));
        uint32_t lpsr = srtc ? readl(SNVS_LPSR) : 0;
        bool lpta = srtc && (lpsr & 1);
        bool key = power_button_pressed();
        bool pmic = pmic_wake && gpio_get(PIN_RICOH_IRQ) == 0;
        if (gisr || key || pmic || !lpta) {                   /* button, cover, PMIC key latch, or anything else */
            wake_isr = readl(GPIO5_ISR); wake_lpsr = lpsr; wake_key = key; wake_pmic = pmic; wake_at_guard = lpta;
            break;
        }
        uint32_t now = srtc_seconds();
        if (deadline && (int32_t)(now - deadline) >= 0) { alarm = true; break; }
        /* guard alarm: service the watchdog, sleep on */
        wdog_service();
        guard_ticks++;
        uint32_t next = now + (trial ? 5 : low ? GUARD_DEEP_S : GUARD_S);
        alarm_at(deadline && deadline < next ? deadline : next);
        crumb(depth, STEP_GUARD_TICK);
    }
    if (guard) wdog_guard_start(WDOG_S);                      /* awake: not the short period of a trial */
    wdog_service();
    /* awake */
    writel(clpcr & ~3u, CCM_CLPCR);                           /* back to RUN */
    writel(cgpr, CCM_CGPR);
    crumb(depth, STEP_RUN);
    writel(mapsr, MMDC_MAPSR);
    writel(pgc_cpu, GPC_PGC_CPU_CTRL);
    writel(pgc_pu, GPC_PGC_PU_CTRL);
    writel(pgc_disp, GPC_PGC_DISP_CTRL);
    for (int i = 0; i < 4; i++) writel(imr_saved[i], GPC_IMR(i));
    for (int i = 0; i < 5; i++) { writel(0xFFFFFFFFu, GICD_ICENABLER + 4 * i); writel(gic_saved[i], GICD_ISENABLER + 4 * i); }
    writel(1u << (IRQ_GPIO5_LO % 32), GICD_ISENABLER + 4 * (IRQ_GPIO5_LO / 32));
    if (srtc) {
        if (deadline && !alarm && (int32_t)(srtc_seconds() - deadline) >= 0) alarm = true;
        writel(readl(SNVS_LPCR) & ~2u, SNVS_LPCR);
        writel(1, SNVS_LPSR);
    }
    crumb(depth, STEP_RESTORED);
    int32_t tick_off = tick_check();
    if (pmic_wake) gpio_irq_enable(PIN_RICOH_IRQ, false);    /* level interrupt: off until the PMIC is cleared */
    irq_restore(flags);
    if (tick_off) LOGW("the tick was %ld us away after sleep: set again", (long)tick_off);
    bool pmic_key = false;
    if (pmic_wake) rc5t619_key_wake_disarm(&pmic_key);

    /* how long: SNVS counter, else the PMIC clock */
    uint32_t secs = 0;
    if (srtc) secs = srtc_seconds() - t0;
    struct ktm rtc1;
    if (rc5t619_rtc_read(&rtc1) == 0) {
        uint64_t now = ktm_to_unix(&rtc1);
        if (!srtc && rtc_ok) secs = (uint32_t)(now - ktm_to_unix(&rtc0));
        time_set_wallclock(now);                              /* the CPU's clocks stopped meanwhile */
    }
    crumb(depth, STEP_RTC);
    *slept_ms = secs * 1000u;
    msleep(5);                                                /* let the GPIO interrupt run */
    gpio_irq_enable(PIN_POWER_KEY, false);                    /* the buttons task polls them while awake */
    gpio_irq_enable(PIN_HALL, false);
    gpio_irq_enable(PIN_TOUCH_IRQ, true);
    vfs_unlink(MARKER);
    /* Why: the power key's interrupt or level, the cover's, the alarm. A wake
     * nobody can explain is reported as "other" and the caller treats it like
     * the power button (0.8.1): after a long sleep a short press could leave no
     * trace in the GPIO status (its clock is stopped in STOP), and sending the
     * reader back to sleep made it look dead. */
    int reason = PM_WAKE_OTHER;
    if (wake_gpio == PIN_POWER_KEY || wake_key || pmic_key || wake_pmic || (wake_isr & (1u << 8)) ||
        power_button_pressed()) reason = PM_WAKE_POWER;
    else if (wake_gpio == PIN_HALL || (wake_isr & (1u << 12))) reason = PM_WAKE_COVER;
    else if (alarm) reason = PM_WAKE_ALARM;
    static const char *const names[] = { "other", "power button", "cover", "alarm" };
    ksnprintf(why, whylen, "%s", names[reason]);
    LOGI("woke up after %lu s from %s mode (%s; %lu watchdog guard alarm(s) while asleep; GPIO5 ISR 0x%08lx, "
         "key %s, PMIC key %s, LPSR 0x%08lx)", (unsigned long)secs, pm_depth_name(depth), names[reason],
         (unsigned long)guard_ticks, (unsigned long)wake_isr, wake_key ? "down" : "up",
         !pmic_wake ? "not armed" : pmic_key ? "pressed" : wake_pmic ? "line low" : "no", (unsigned long)wake_lpsr);
    if (refused) LOGE("the memory refused self-refresh (MAPSR 0x%08lx): slept in STOP mode instead", (unsigned long)readl(MMDC_MAPSR));
    if (depth == PM_DEPTH_OFF)
        LOGI("%lu of %lu wakes came through the boot ROM (core powered off); voltages %s", (unsigned long)rom_wakes,
             (unsigned long)guard_ticks + 1, vstby ? "lowered" : "NOT lowered");
    if (wake_at_guard && reason == PM_WAKE_POWER)
        LOGW("the power key was only noticed at a guard alarm: its interrupt did not wake the SoC");
    crumb(depth, STEP_DONE);
    klog_sync();                                              /* a hang after waking must still leave this line */
    return reason;
}
