/*
 * GlyphexOS - chip identification (DIGPROG, OCOTP), reset reason (SRC),
 * watchdog state (WDOG1) and the on-die temperature sensor (TEMPMON).
 */
#define LOG_TAG "soc"
#include <glyphex/soc.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#define OCOTP_CFG0   0x410
#define OCOTP_CFG1   0x420
#define OCOTP_CFG3   0x440
#define OCOTP_ANA1   0x4E0
#define SRC_SRSR     0x008
#define WDOG_WCR     0x00
#define WDOG_WSR     0x02
#define WDOG_WRSR    0x04
#define TEMPSENSE0   0x180
#define TEMPSENSE1   0x190

static struct soc_info info;

const struct soc_info *soc_info(void) { return &info; }

const char *soc_name(void)
{
    switch ((info.digprog >> 16) & 0xFF) {
    case 0x63: return "i.MX6Q";
    case 0x61: return "i.MX6DL/S";
    case 0x60: return "i.MX6SL";
    case 0x62: return "i.MX6SX";
    case 0x64: return "i.MX6UL";
    case 0x65: return "i.MX6ULL";
    case 0x67: return "i.MX6SLL";
    default:   return "unknown i.MX6";
    }
}

void soc_info_init(void)
{
    ccm_gate(GATE_OCOTP, true);
    info.digprog = readl(ANATOP_BASE + ANA_DIGPROG);
    if (info.digprog == 0)
        info.digprog = readl(ANATOP_BASE + 0x260);        /* i.MX6Q location */
    info.uid[0] = readl(OCOTP_BASE + OCOTP_CFG0);
    info.uid[1] = readl(OCOTP_BASE + OCOTP_CFG1);
    info.cfg3 = readl(OCOTP_BASE + OCOTP_CFG3);
    info.ana1 = readl(OCOTP_BASE + OCOTP_ANA1);
    info.reset_status = readl(SRC_BASE + SRC_SRSR);
    uint16_t wcr = readw(WDOG1_BASE + WDOG_WCR);
    info.wdog_wrsr = readw(WDOG1_BASE + WDOG_WRSR);
    info.wdog_enabled = wcr & (1u << 2);

    LOGI("SoC: %s rev %lu.%lu (DIGPROG 0x%08lx)", soc_name(),
         (unsigned long)((info.digprog >> 8) & 0xFF) + 1, (unsigned long)(info.digprog & 0xFF),
         (unsigned long)info.digprog);
    LOGI("unique id %08lx%08lx, OCOTP CFG3 0x%08lx, ANA1 (thermal cal) 0x%08lx",
         (unsigned long)info.uid[1], (unsigned long)info.uid[0], (unsigned long)info.cfg3,
         (unsigned long)info.ana1);
    uint32_t s = info.reset_status;
    LOGI("reset status SRC_SRSR 0x%08lx:%s%s%s%s%s", (unsigned long)s,
         (s & 1) ? " power-on" : "", (s & 8) ? " user/button" : "", (s & 0x10) ? " watchdog" : "",
         (s & 0x20) ? " jtag" : "", (s & 0x40) ? " jtag-sw" : "");
    LOGI("watchdog WDOG1: WCR 0x%04x (%s), WRSR 0x%04x", wcr,
         info.wdog_enabled ? "ENABLED by boot loader, will be serviced" : "disabled", info.wdog_wrsr);
    if (info.wdog_enabled)
        wdog_service();
}

void wdog_service(void)
{
    if (!info.wdog_enabled) return;
    writew(0x5555, WDOG1_BASE + WDOG_WSR);
    writew(0xAAAA, WDOG1_BASE + WDOG_WSR);
}

int tempmon_read_mc(int *mc)
{
    uint32_t ana1 = info.ana1;
    uint32_t n1 = ana1 >> 20;
    if (!ana1 || n1 == 0 || n1 == 0xFFF)
        return -1;                                      /* not calibrated */
    uintptr_t t0r = ANATOP_BASE + TEMPSENSE0;
    writel(1u << 0, t0r + 8);                           /* clear POWER_DOWN */
    writel(0, ANATOP_BASE + TEMPSENSE1);                /* single measurement */
    writel(1u << 1, t0r + 4);                           /* set MEASURE_TEMP */
    bool ok = WAIT_UNTIL(readl(t0r) & (1u << 2), 10000);
    uint32_t v = readl(t0r);
    writel(1u << 1, t0r + 8);                           /* clear MEASURE_TEMP */
    writel(1u << 0, t0r + 4);                           /* power down again */
    if (!ok)
        return -1;
    uint32_t n_meas = (v >> 8) & 0xFFF;
    /* Linear calibration as used for i.MX6 TEMPMON (25 C fuse point). */
    int64_t c1 = (int64_t)10000000 * 1000 / ((int64_t)15423 * n1 - 4148468);
    int64_t c2 = (int64_t)n1 * c1 + 25000;
    *mc = (int)(c2 - (int64_t)n_meas * c1);
    return 0;
}

void wdog_guard_start(unsigned seconds)
{
    if (seconds < 1) seconds = 1;
    if (seconds > 128) seconds = 128;
    uint16_t wt = (uint16_t)(seconds * 2 - 1);
    uint16_t wcr = readw(WDOG1_BASE + WDOG_WCR);
    /* WDZST (bit 0) stays 0: keep counting in STOP. WDE is write-once. */
    wcr = (uint16_t)((wcr & 0x00FEu) | (wt << 8) | (1u << 2) | (1u << 4) | (1u << 5));
    writew(wcr, WDOG1_BASE + WDOG_WCR);
    writew(0x5555, WDOG1_BASE + WDOG_WSR);
    writew(0xAAAA, WDOG1_BASE + WDOG_WSR);
    if (!info.wdog_enabled)
        LOGI("watchdog WDOG1 enabled, %u s timeout (serviced every second from now on)", seconds);
    info.wdog_enabled = true;
}

/* Reboot through the watchdog (as U-Boot's reset_cpu does): enable WDOG1
 * with the shortest timeout and never service it. */
void soc_reboot(void)
{
    writew(0, WDOG1_BASE + WDOG_WCR);
    writew((1u << 2) /* WDE */ | (1u << 4) /* SRS: no software reset */ | (1u << 5) /* WDA */,
           WDOG1_BASE + WDOG_WCR);
    writew(0x5555, WDOG1_BASE + WDOG_WSR);
    writew(0xAAAA, WDOG1_BASE + WDOG_WSR);
    for (;;)
        __asm__ volatile("wfi");
}
