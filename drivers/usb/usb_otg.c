/*
 * GlyphexOS - USB OTG1 controller and PHY bring-up (detection only).
 *
 * Powers up USBPHY1, resets the ChipIdea controller, reports its identity
 * and the VBUS state, then powers the PHY down again. The USB device stack
 * (mass storage gadget) comes later.
 */
#define LOG_TAG "usb"
#include <glyphex/soc.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#define PHY_PWD       0x00
#define PHY_CTRL      0x30
#define PHY_CTRL_SET  0x34
#define PHY_CTRL_CLR  0x38
#define PHY_STATUS    0x40
#define PHY_CTRL_SFTRST  (1u << 31)
#define PHY_CTRL_CLKGATE (1u << 30)

#define USB_ID        0x000
#define USB_HWGENERAL 0x004
#define USB_HWDEVICE  0x00C
#define USB_USBCMD    0x140
#define USB_USBSTS    0x144
#define USB_PORTSC1   0x184
#define USB_OTGSC     0x1A4
#define USB_USBMODE   0x1A8
#define USBCMD_RST    (1u << 1)

int usb_probe(struct usb_info *ui)
{
    ccm_gate(GATE_USBOH3, true);
    /* The PHY is clocked from PLL3's USB clock output: enable it before
     * touching PHY registers (an unclocked peripheral can hang the bus). */
    if (!ccm_enable_pll3())
        return -1;
    writel(PLL_USB_EN_CLKS, ANATOP_BASE + ANA_PLL_USB1 + 4);
    udelay(10);
    ui->vbus_valid = readl(ANATOP_BASE + ANA_USB1_VBUS_DETECT_STAT) & (1u << 3);

    /* PHY out of reset and clock gating, all blocks powered. */
    writel(PHY_CTRL_SFTRST, USBPHY1_BASE + PHY_CTRL_CLR);
    udelay(10);
    writel(PHY_CTRL_CLKGATE, USBPHY1_BASE + PHY_CTRL_CLR);
    writel(0, USBPHY1_BASE + PHY_PWD);

    ui->id = readl(USB_OTG1_BASE + USB_ID);
    ui->hwgeneral = readl(USB_OTG1_BASE + USB_HWGENERAL);
    ui->hwdevice = readl(USB_OTG1_BASE + USB_HWDEVICE);
    if (ui->id == 0 || ui->id == 0xFFFFFFFFu) {
        LOGE("controller not responding (ID 0x%08lx)", (unsigned long)ui->id);
        return -1;
    }
    writel(readl(USB_OTG1_BASE + USB_USBCMD) & ~1u, USB_OTG1_BASE + USB_USBCMD);   /* stop */
    writel(USBCMD_RST, USB_OTG1_BASE + USB_USBCMD);
    if (!WAIT_UNTIL(!(readl(USB_OTG1_BASE + USB_USBCMD) & USBCMD_RST), 100000))
        LOGW("controller reset did not complete");
    ui->portsc = readl(USB_OTG1_BASE + USB_PORTSC1);
    uint32_t otgsc = readl(USB_OTG1_BASE + USB_OTGSC);
    ui->present = true;
    LOGI("ChipIdea controller ID 0x%08lx (rev %lu), HWGENERAL 0x%08lx, HWDEVICE 0x%08lx (%lu endpoints)",
         (unsigned long)ui->id, (unsigned long)((ui->id >> 16) & 0xFF), (unsigned long)ui->hwgeneral,
         (unsigned long)ui->hwdevice, (unsigned long)((ui->hwdevice >> 1) & 0x1F));
    LOGI("VBUS %s (charger/PC %sconnected), PORTSC1 0x%08lx, OTGSC 0x%08lx, PHY status 0x%08lx",
         ui->vbus_valid ? "valid" : "absent", ui->vbus_valid ? "" : "not ",
         (unsigned long)ui->portsc, (unsigned long)otgsc,
         (unsigned long)readl(USBPHY1_BASE + PHY_STATUS));

    /* Leave the PHY powered down until the gadget driver exists. */
    writel(0xFFFFFFFFu, USBPHY1_BASE + PHY_PWD);
    writel(PHY_CTRL_CLKGATE, USBPHY1_BASE + PHY_CTRL_SET);
    return 0;
}
