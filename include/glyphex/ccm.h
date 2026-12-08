/*
 * GlyphexOS - i.MX6SLL clock controller (CCM + analog PLLs).
 * Register offsets and gate positions follow the i.MX6SLL reference manual
 * (cross-checked with mainline drivers/clk/imx/clk-imx6sll.c).
 */
#ifndef GLYPHEX_CCM_H
#define GLYPHEX_CCM_H

#include <stdint.h>
#include <stdbool.h>

/* CCM registers (offsets from CCM_BASE) */
#define CCM_CCR      0x00
#define CCM_CCDR     0x04
#define CCM_CSR      0x08
#define CCM_CCSR     0x0C
#define CCM_CACRR    0x10
#define CCM_CBCDR    0x14
#define CCM_CBCMR    0x18
#define CCM_CSCMR1   0x1C
#define CCM_CSCMR2   0x20
#define CCM_CSCDR1   0x24
#define CCM_CS1CDR   0x28
#define CCM_CS2CDR   0x2C
#define CCM_CDCDR    0x30
#define CCM_CHSCCDR  0x34      /* EPDC clock select/divide on the 6SLL */
#define CCM_CSCDR2   0x38
#define CCM_CSCDR3   0x3C
#define CCM_CDHIPR   0x48
#define CCM_CLPCR    0x54
#define CCM_CGPR     0x64
#define CCM_CCGR(n)  (0x68 + 4 * (n))
#define CCM_CMEOR    0x88

/* Analog (offsets from ANATOP_BASE) */
#define ANA_PLL_ARM      0x000
#define ANA_PLL_USB1     0x010
#define ANA_PLL_USB2     0x020
#define ANA_PLL_SYS      0x030
#define ANA_PLL_AUDIO    0x070
#define ANA_PLL_VIDEO    0x0A0
#define ANA_PFD_480      0x0F0
#define ANA_PFD_528      0x100
#define ANA_MISC0        0x150
#define ANA_USB1_VBUS_DETECT_STAT 0x1C0
#define ANA_USB1_CHRG_DETECT_STAT 0x1D0
#define ANA_DIGPROG      0x280     /* i.MX6SL/SLL location */

#define PLL_LOCK         (1u << 31)
#define PLL_BYPASS       (1u << 16)
#define PLL_ENABLE       (1u << 13)
#define PLL_POWERDOWN    (1u << 12)   /* SYS/ARM/AUDIO/VIDEO: 1 = powered down */
#define PLL_USB_POWER    (1u << 12)   /* USB PLLs: 1 = powered up */
#define PLL_USB_EN_CLKS  (1u << 6)

/* Clock gates: (register index, bit shift). Each gate is two bits. */
struct ccm_gate { uint8_t reg, shift; };

#define GATE_AIPS1        ((struct ccm_gate){0, 0})
#define GATE_AIPS2        ((struct ccm_gate){0, 2})
#define GATE_GPIO2        ((struct ccm_gate){0, 30})
#define GATE_EPIT1        ((struct ccm_gate){1, 12})
#define GATE_EPIT2        ((struct ccm_gate){1, 14})
#define GATE_GPT_BUS      ((struct ccm_gate){1, 20})
#define GATE_GPT_SERIAL   ((struct ccm_gate){1, 22})
#define GATE_GPIO1        ((struct ccm_gate){1, 26})
#define GATE_GPIO5        ((struct ccm_gate){1, 30})
#define GATE_GPIO6        ((struct ccm_gate){2, 0})
#define GATE_I2C1         ((struct ccm_gate){2, 6})
#define GATE_I2C2         ((struct ccm_gate){2, 8})
#define GATE_I2C3         ((struct ccm_gate){2, 10})
#define GATE_OCOTP        ((struct ccm_gate){2, 12})
#define GATE_GPIO3        ((struct ccm_gate){2, 26})
#define GATE_PXP          ((struct ccm_gate){2, 30})
#define GATE_EPDC         ((struct ccm_gate){3, 4})     /* epdc_aclk + epdc_pix */
#define GATE_GPIO4        ((struct ccm_gate){3, 12})
#define GATE_WDOG1        ((struct ccm_gate){3, 16})
#define GATE_ROM          ((struct ccm_gate){5, 0})
#define GATE_UART1        ((struct ccm_gate){5, 24})
#define GATE_USBOH3       ((struct ccm_gate){6, 0})
#define GATE_USDHC1       ((struct ccm_gate){6, 2})
#define GATE_USDHC2       ((struct ccm_gate){6, 4})
#define GATE_USDHC3       ((struct ccm_gate){6, 6})

void     ccm_init(void);
void     ccm_gate(struct ccm_gate g, bool on);
bool     ccm_gate_is_on(struct ccm_gate g);
uint32_t ccm_read(uint32_t off);
uint32_t ana_read(uint32_t off);

/* Derived frequencies (Hz), computed from the live register settings. */
uint32_t ccm_pll_sys_hz(void);        /* PLL2, 528 MHz */
uint32_t ccm_pll_usb1_hz(void);       /* PLL3, 480 MHz */
uint32_t ccm_pll_arm_hz(void);
uint32_t ccm_pfd_hz(int pll /* 2 or 3 */, int pfd);
uint32_t ccm_arm_hz(void);
uint32_t ccm_ahb_hz(void);
uint32_t ccm_ipg_hz(void);
uint32_t ccm_perclk_hz(void);
uint32_t ccm_usdhc_hz(int n);
uint32_t ccm_uart_hz(void);

/* Ensure PLL3 (USB1, 480 MHz) is powered and locked; returns true on lock. */
bool     ccm_enable_pll3(void);

/* EPDC pixel clock: select a source/divider as close as possible to target.
 * Returns the resulting rate in Hz (0 on failure). */
uint32_t ccm_set_epdc_pix(uint32_t target_hz);

void     ccm_log_summary(void);

#endif
