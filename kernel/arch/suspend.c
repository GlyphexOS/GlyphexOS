/*
 * GlyphexOS - deep sleep (include/glyphex/suspend.h, docs/power.md).
 *
 * While the device sleeps, the i.MX6SLL is put into STOP mode: the ARM core
 * and almost every clock stop, the DDR goes to self-refresh, only the 32 kHz
 * domain (SNVS), the GPIO wake logic and the GPC stay alive. The CCM settings
 * are the ones Linux uses for this SoC family's "standby" (imx6_set_lpm,
 * STOP_POWER_ON, with the i.MX6SL bypass bits and the ERR007265 workaround).
 * The display, front light, touch controller, Wi-Fi and LED are switched off
 * by the caller first.
 *
 * Wake sources: power button (GPIO5_IO08), sleep cover (GPIO5_IO12), and an
 * SNVS RTC alarm (timed power-off / periodic battery check).
 *
 * Safety: a marker file says a deep sleep is in progress; if the next boot
 * finds it, the device never woke up and the log says so. power.deep_sleep = 0
 * falls back to the light sleep (everything off, CPU idling).
 */
#define LOG_TAG "sleep"
#include <glyphex/suspend.h>
#include <glyphex/arch.h>
#include <glyphex/io.h>
#include <glyphex/imx6sll.h>
#include <glyphex/gpio.h>
#include <glyphex/power.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>

#include <string.h>

#define CCM_CLPCR   (CCM_BASE + 0x54)
#define CCM_CGPR    (CCM_BASE + 0x64)
#define CCM_CCDR    (CCM_BASE + 0x04)
#define GPC_IMR(n)  (GPC_BASE + 0x08 + 4 * (n))     /* n = 0..3 */
#define IOMUXC_GPR1 (IOMUXC_GPR_BASE + 0x04)
#define MMDC_MAPSR  (MMDC_BASE + 0x404)
#define SNVS_HPCOMR (SNVS_BASE + 0x04)
#define SNVS_LPCR   (SNVS_BASE + 0x38)
#define SNVS_LPSR   (SNVS_BASE + 0x4C)
#define SNVS_LPSRTCMR (SNVS_BASE + 0x50)
#define SNVS_LPSRTCLR (SNVS_BASE + 0x54)
#define SNVS_LPTAR  (SNVS_BASE + 0x58)
#define GICD_ISENABLER (GICD_BASE + 0x100)
#define GICD_ICENABLER (GICD_BASE + 0x180)

#define MARKER "/var/lib/glyphex/sleeping"

#define IRQ_GPIO5_LO   IRQ_GPIO_LO(5)
#define IRQ_SNVS_LP    IRQ_SPI(4)

static volatile uint32_t wake_gpio;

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

void pm_check_last_sleep(void)
{
    char b[64];
    ssize_t n = vfs_read_file(MARKER, b, sizeof(b) - 1);
    if (n > 0) {
        b[n] = 0;
        LOGE("the last deep sleep (started %s) never woke up: the device was reset. If this repeats, set "
             "Settings > Power > Deep sleep off (advanced) and send /var/log to the developers.", b);
        vfs_unlink(MARKER);
    }
}

int pm_deep_sleep(uint32_t max_seconds, uint32_t *slept_ms, char *why, size_t whylen)
{
    *slept_ms = 0;
    bool srtc = srtc_ready();
    uint32_t t0 = srtc ? srtc_seconds() : 0;
    struct ktm rtc0;
    bool rtc_ok = rc5t619_rtc_read(&rtc0) == 0;

    /* marker for the next boot, flushed before anything is switched off */
    char when[40];
    ksnprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d:%02d UTC", rtc0.year, rtc0.mon, rtc0.mday, rtc0.hour,
              rtc0.min, rtc0.sec);
    vfs_write_file(MARKER, when, strlen(when), false);
    vfs_sync_all();
    LOGI("entering deep sleep (wake: power button, cover%s; MAPSR 0x%08lx, CCDR 0x%08lx)",
         srtc && max_seconds ? ", alarm" : "", (unsigned long)readl(MMDC_MAPSR), (unsigned long)readl(CCM_CCDR));
    klog_sync();

    /* wake sources */
    wake_gpio = 0;
    gpio_irq_request(PIN_POWER_KEY, GPIO_IRQ_FALLING, wake_irq, NULL);
    gpio_irq_request(PIN_HALL, GPIO_IRQ_BOTH, wake_irq, NULL);
    gpio_irq_enable(PIN_TOUCH_IRQ, false);
    if (srtc && max_seconds) {
        writel(readl(SNVS_LPCR) & ~2u, SNVS_LPCR);
        writel(1, SNVS_LPSR);
        writel(t0 + max_seconds, SNVS_LPTAR);
        writel(readl(SNVS_LPCR) | 2u, SNVS_LPCR);              /* alarm enable */
    }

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
    /* DDR: automatic self-refresh when idle */
    uint32_t mapsr = readl(MMDC_MAPSR);
    writel((mapsr & ~1u & ~0xFF00u) | (0x10u << 8), MMDC_MAPSR);
    /* CCM: STOP on WFI */
    writel(readl(CCM_CGPR) | (1u << 17), CCM_CGPR);           /* INT_MEM_CLK_LPM */
    uint32_t clpcr = readl(CCM_CLPCR);
    uint32_t v = clpcr & ~(3u | (1u << 6) | (1u << 8));        /* LPM, SBYOS, VSTBY */
    v |= 2u | (1u << 5) | (1u << 18) | (1u << 19);             /* STOP, ARM clock off, bypass PMIC ready + MMDC ch0 handshake */
    writel(readl(IOMUXC_GPR1) | (1u << 12), IOMUXC_GPR1);     /* ERR007265: IRQ 32 always pending ... */
    writel(readl(GPC_IMR(0)) & ~1u, GPC_IMR(0));              /* ... unmasked while LPM is written ... */
    writel(v, CCM_CLPCR);
    writel(readl(GPC_IMR(0)) | 1u, GPC_IMR(0));               /* ... and masked again */
    dsb();
    __asm__ volatile("wfi" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
    /* awake */
    writel(clpcr & ~3u, CCM_CLPCR);                           /* back to RUN */
    writel(mapsr, MMDC_MAPSR);
    for (int i = 0; i < 4; i++) writel(imr_saved[i], GPC_IMR(i));
    for (int i = 0; i < 5; i++) { writel(0xFFFFFFFFu, GICD_ICENABLER + 4 * i); writel(gic_saved[i], GICD_ISENABLER + 4 * i); }
    writel(1u << (IRQ_GPIO5_LO % 32), GICD_ISENABLER + 4 * (IRQ_GPIO5_LO / 32));
    bool alarm = srtc && (readl(SNVS_LPSR) & 1);
    if (srtc) { writel(readl(SNVS_LPCR) & ~2u, SNVS_LPCR); writel(1, SNVS_LPSR); }
    irq_restore(flags);

    /* how long: SNVS counter, else the PMIC clock */
    uint32_t secs = 0;
    if (srtc) secs = srtc_seconds() - t0;
    struct ktm rtc1;
    if (rc5t619_rtc_read(&rtc1) == 0) {
        uint64_t now = ktm_to_unix(&rtc1);
        if (!srtc && rtc_ok) secs = (uint32_t)(now - ktm_to_unix(&rtc0));
        time_set_wallclock(now);                              /* the CPU's clocks stopped meanwhile */
    }
    *slept_ms = secs * 1000u;
    msleep(5);                                                /* let the GPIO interrupt run */
    gpio_irq_enable(PIN_TOUCH_IRQ, true);
    vfs_unlink(MARKER);
    int reason = PM_WAKE_OTHER;
    if (wake_gpio == PIN_POWER_KEY || power_button_pressed()) reason = PM_WAKE_POWER;
    else if (wake_gpio == PIN_HALL) reason = PM_WAKE_COVER;
    else if (alarm) reason = PM_WAKE_ALARM;
    static const char *const names[] = { "other", "power button", "cover", "alarm" };
    ksnprintf(why, whylen, "%s", names[reason]);
    LOGI("woke up after %lu s (%s)", (unsigned long)secs, names[reason]);
    return reason;
}
