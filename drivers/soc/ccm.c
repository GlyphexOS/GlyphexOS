/*
 * GlyphexOS - i.MX6SLL clock controller.
 */
#define LOG_TAG "ccm"
#include <glyphex/ccm.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#define OSC_HZ 24000000u

uint32_t ccm_read(uint32_t off) { return readl(CCM_BASE + off); }
uint32_t ana_read(uint32_t off) { return readl(ANATOP_BASE + off); }

void ccm_gate(struct ccm_gate g, bool on)
{
    uintptr_t r = CCM_BASE + CCM_CCGR(g.reg);
    clrsetbits32(r, 3u << g.shift, (on ? 3u : 0u) << g.shift);
}

bool ccm_gate_is_on(struct ccm_gate g)
{
    return ((readl(CCM_BASE + CCM_CCGR(g.reg)) >> g.shift) & 3u) != 0;
}

void ccm_init(void)
{
    /* Gates for everything the bring-up kernel touches. Unused blocks keep
     * whatever U-Boot left; power management will trim this later. */
    static const struct ccm_gate needed[] = {
        GATE_AIPS1, GATE_AIPS2, GATE_EPIT1, GATE_GPT_BUS, GATE_GPT_SERIAL,
        GATE_GPIO1, GATE_GPIO2, GATE_GPIO3, GATE_GPIO4, GATE_GPIO5, GATE_GPIO6,
        GATE_I2C1, GATE_I2C2, GATE_I2C3, GATE_OCOTP, GATE_WDOG1, GATE_ROM,
        GATE_UART1, GATE_USDHC2,
    };
    for (unsigned i = 0; i < ARRAY_SIZE(needed); i++)
        ccm_gate(needed[i], true);

    /* perclk (GPT, EPIT, I2C) from the 24 MHz oscillator, divider 1, so the
     * peripheral timing does not depend on bus clock scaling. */
    clrsetbits32(CCM_BASE + CCM_CSCMR1, (1u << 6) | 0x3Fu, (1u << 6));
}

static uint32_t pll_sys_hz_raw(void)
{
    uint32_t v = ana_read(ANA_PLL_SYS);
    if (v & PLL_BYPASS) return OSC_HZ;
    return (v & 1) ? OSC_HZ * 22 : OSC_HZ * 20;
}

uint32_t ccm_pll_sys_hz(void) { return pll_sys_hz_raw(); }

uint32_t ccm_pll_usb1_hz(void)
{
    uint32_t v = ana_read(ANA_PLL_USB1);
    if (v & PLL_BYPASS) return OSC_HZ;
    return (v & 3) ? OSC_HZ * 22 : OSC_HZ * 20;
}

uint32_t ccm_pll_arm_hz(void)
{
    uint32_t v = ana_read(ANA_PLL_ARM);
    if (v & PLL_BYPASS) return OSC_HZ;
    return (uint32_t)((uint64_t)OSC_HZ * (v & 0x7F) / 2);
}

uint32_t ccm_pfd_hz(int pll, int pfd)
{
    uint32_t reg = ana_read(pll == 2 ? ANA_PFD_528 : ANA_PFD_480);
    uint32_t frac = (reg >> (8 * pfd)) & 0x3F;
    uint32_t base = (pll == 2) ? ccm_pll_sys_hz() : ccm_pll_usb1_hz();
    if (frac < 12) frac = 12;
    return (uint32_t)((uint64_t)base * 18 / frac);
}

uint32_t ccm_arm_hz(void)
{
    uint32_t ccsr = ccm_read(CCM_CCSR);
    uint32_t src = (ccsr & (1u << 2)) ? OSC_HZ : ccm_pll_arm_hz();
    return src / ((ccm_read(CCM_CACRR) & 7) + 1);
}

static uint32_t periph_hz(void)
{
    uint32_t cbcdr = ccm_read(CCM_CBCDR), cbcmr = ccm_read(CCM_CBCMR);
    if (cbcdr & (1u << 25)) {
        /* periph_clk2: PLL3 (0), osc (1), PLL2 bypass (2) */
        uint32_t sel = (cbcmr >> 12) & 3;
        uint32_t src = (sel == 0) ? ccm_pll_usb1_hz() : OSC_HZ;
        return src / (((cbcdr >> 27) & 7) + 1);
    }
    switch ((cbcmr >> 18) & 3) {
    case 0:  return ccm_pll_sys_hz();
    case 1:  return ccm_pfd_hz(2, 2);
    case 2:  return ccm_pfd_hz(2, 0);
    default: return ccm_pfd_hz(2, 2) / 2;
    }
}

uint32_t ccm_ahb_hz(void) { return periph_hz() / (((ccm_read(CCM_CBCDR) >> 10) & 7) + 1); }
uint32_t ccm_ipg_hz(void) { return ccm_ahb_hz() / (((ccm_read(CCM_CBCDR) >> 8) & 3) + 1); }

uint32_t ccm_perclk_hz(void)
{
    uint32_t v = ccm_read(CCM_CSCMR1);
    uint32_t src = (v & (1u << 6)) ? OSC_HZ : ccm_ipg_hz();
    return src / ((v & 0x3F) + 1);
}

uint32_t ccm_usdhc_hz(int n)
{
    static const uint8_t podf_shift[] = { 11, 16, 19 };
    if (n < 1 || n > 3) return 0;
    uint32_t sel = (ccm_read(CCM_CSCMR1) >> (15 + n)) & 1;
    uint32_t src = sel ? ccm_pfd_hz(2, 0) : ccm_pfd_hz(2, 2);
    return src / (((ccm_read(CCM_CSCDR1) >> podf_shift[n - 1]) & 7) + 1);
}

uint32_t ccm_uart_hz(void)
{
    uint32_t v = ccm_read(CCM_CSCDR1);
    uint32_t src = (v & (1u << 6)) ? OSC_HZ : ccm_pll_usb1_hz() / 6;
    return src / ((v & 0x3F) + 1);
}

bool ccm_enable_pll3(void)
{
    uint32_t v = ana_read(ANA_PLL_USB1);
    if ((v & PLL_USB_POWER) && (v & PLL_ENABLE) && !(v & PLL_BYPASS) && (v & PLL_LOCK))
        return true;
    LOGI("PLL3 (USB1) not running (0x%08lx), enabling", (unsigned long)v);
    writel(PLL_USB_POWER, ANATOP_BASE + ANA_PLL_USB1 + 4);          /* SET */
    if (!WAIT_UNTIL(ana_read(ANA_PLL_USB1) & PLL_LOCK, 10000)) {
        LOGE("PLL3 failed to lock (0x%08lx)", (unsigned long)ana_read(ANA_PLL_USB1));
        return false;
    }
    writel(PLL_BYPASS, ANATOP_BASE + ANA_PLL_USB1 + 8);             /* CLR */
    writel(PLL_ENABLE | PLL_USB_EN_CLKS, ANATOP_BASE + ANA_PLL_USB1 + 4);
    return true;
}

uint32_t ccm_set_epdc_pix(uint32_t target)
{
    /* epdc_pre_sel sources (CHSCCDR[17:15]) */
    uint32_t src_hz[6] = {
        ccm_pll_sys_hz(), ccm_pll_usb1_hz(), 0 /* PLL5: unused */,
        ccm_pfd_hz(2, 0), ccm_pfd_hz(2, 2), ccm_pfd_hz(3, 2),
    };
    uint32_t best_sel = 1, best_div = 6, best_hz = 0, best_err = 0xFFFFFFFFu;
    for (uint32_t s = 0; s < 6; s++) {
        if (!src_hz[s]) continue;
        for (uint32_t d = 1; d <= 8; d++) {
            uint32_t hz = src_hz[s] / d;
            uint32_t err = hz > target ? hz - target : target - hz;
            if (err < best_err) {
                best_err = err; best_sel = s; best_div = d; best_hz = hz;
            }
        }
    }
    ccm_gate(GATE_EPDC, false);
    clrsetbits32(CCM_BASE + CCM_CHSCCDR,
                 (7u << 15) | (7u << 12) | (7u << 9),
                 (best_sel << 15) | ((best_div - 1) << 12) | (0u << 9));
    ccm_gate(GATE_EPDC, true);
    LOGI("EPDC pixel clock: source %lu / %lu = %lu Hz (target %lu)",
         (unsigned long)best_sel, (unsigned long)best_div,
         (unsigned long)best_hz, (unsigned long)target);
    return best_hz;
}

void ccm_log_summary(void)
{
    LOGI("PLL1 (ARM) %lu Hz, PLL2 (SYS) %lu Hz, PLL3 (USB1) %lu Hz",
         (unsigned long)ccm_pll_arm_hz(), (unsigned long)ccm_pll_sys_hz(),
         (unsigned long)ccm_pll_usb1_hz());
    LOGI("ARM %lu Hz, AHB %lu Hz, IPG %lu Hz, PERCLK %lu Hz, UART %lu Hz",
         (unsigned long)ccm_arm_hz(), (unsigned long)ccm_ahb_hz(),
         (unsigned long)ccm_ipg_hz(), (unsigned long)ccm_perclk_hz(),
         (unsigned long)ccm_uart_hz());
    LOGI("uSDHC2 %lu Hz, uSDHC3 %lu Hz, PFD2_2 %lu Hz, PFD2_0 %lu Hz",
         (unsigned long)ccm_usdhc_hz(2), (unsigned long)ccm_usdhc_hz(3),
         (unsigned long)ccm_pfd_hz(2, 2), (unsigned long)ccm_pfd_hz(2, 0));
    for (int i = 0; i < 7; i++)
        LOGD("CCGR%d = 0x%08lx", i, (unsigned long)ccm_read(CCM_CCGR(i)));
    LOGD("CBCDR=0x%08lx CBCMR=0x%08lx CSCMR1=0x%08lx CSCDR1=0x%08lx CHSCCDR=0x%08lx",
         (unsigned long)ccm_read(CCM_CBCDR), (unsigned long)ccm_read(CCM_CBCMR),
         (unsigned long)ccm_read(CCM_CSCMR1), (unsigned long)ccm_read(CCM_CSCDR1),
         (unsigned long)ccm_read(CCM_CHSCCDR));
    LOGD("PLL_ARM=0x%08lx PLL_SYS=0x%08lx PLL_USB1=0x%08lx PFD480=0x%08lx PFD528=0x%08lx",
         (unsigned long)ana_read(ANA_PLL_ARM), (unsigned long)ana_read(ANA_PLL_SYS),
         (unsigned long)ana_read(ANA_PLL_USB1), (unsigned long)ana_read(ANA_PFD_480),
         (unsigned long)ana_read(ANA_PFD_528));
}
