/*
 * GlyphexOS - i.MX6SLL memory map and interrupt numbers.
 *
 * Addresses and interrupt numbers come from the stock Kobo Clara HD device
 * tree (stock-firmware, "live.dtb") and agree with mainline imx6sll.dtsi.
 * Interrupt numbers below are GIC interrupt IDs (= 32 + SPI number).
 */
#ifndef GLYPHEX_IMX6SLL_H
#define GLYPHEX_IMX6SLL_H

/* ---- Cortex-A9 MPCore private region ---- */
#define SCU_BASE            0x00A00000u
#define GICC_BASE           0x00A00100u
#define GICD_BASE           0x00A01000u
#define PL310_BASE          0x00A02000u

/* ---- On-chip RAM ---- */
#define OCRAM_BASE          0x00900000u

/* ---- AIPS-1 ---- */
#define UART1_BASE          0x02020000u
#define GPT_BASE            0x02098000u
#define GPIO1_BASE          0x0209C000u
#define GPIO_BASE(n)        (GPIO1_BASE + ((n) - 1) * 0x4000u)   /* n = 1..6 */
#define WDOG1_BASE          0x020BC000u
#define CCM_BASE            0x020C4000u
#define ANATOP_BASE         0x020C8000u
#define USBPHY1_BASE        0x020C9000u
#define SNVS_BASE           0x020CC000u
#define EPIT1_BASE          0x020D0000u
#define EPIT2_BASE          0x020D4000u
#define SRC_BASE            0x020D8000u
#define GPC_BASE            0x020DC000u
#define IOMUXC_BASE         0x020E0000u
#define IOMUXC_GPR_BASE     0x020E4000u
#define PXP_BASE            0x020F0000u
#define EPDC_BASE           0x020F4000u

/* ---- AIPS-2 ---- */
#define USB_OTG1_BASE       0x02184000u
#define USBMISC_BASE        0x02184800u
#define USDHC1_BASE         0x02190000u
#define USDHC2_BASE         0x02194000u
#define USDHC3_BASE         0x02198000u
#define I2C1_BASE           0x021A0000u
#define I2C2_BASE           0x021A4000u
#define I2C3_BASE           0x021A8000u
#define MMDC_BASE           0x021B0000u
#define OCOTP_BASE          0x021BC000u

/* ---- DRAM ---- */
#define DRAM_BASE           0x80000000u
#define DRAM_SIZE           0x20000000u            /* 512 MB */
#define KERNEL_LOAD_ADDR    0x80800000u            /* U-Boot loadaddr */
#define DMA_REGION_BASE     0x9C000000u            /* uncached, for device buffers */
#define DMA_REGION_SIZE     0x04000000u            /* 64 MB */

/* ---- Interrupt IDs (GIC) ---- */
#define IRQ_SPI(n)          (32 + (n))
#define IRQ_SNVS_RTC        IRQ_SPI(19)
#define IRQ_USDHC1          IRQ_SPI(22)
#define IRQ_USDHC2          IRQ_SPI(23)
#define IRQ_USDHC3          IRQ_SPI(24)
#define IRQ_UART1           IRQ_SPI(26)
#define IRQ_I2C1            IRQ_SPI(36)
#define IRQ_I2C2            IRQ_SPI(37)
#define IRQ_I2C3            IRQ_SPI(38)
#define IRQ_USB_OTG1        IRQ_SPI(43)
#define IRQ_GPT             IRQ_SPI(55)
#define IRQ_EPIT1           IRQ_SPI(56)
#define IRQ_EPIT2           IRQ_SPI(57)
#define IRQ_GPIO_LO(n)      IRQ_SPI(66 + ((n) - 1) * 2)   /* pins 0..15  */
#define IRQ_GPIO_HI(n)      IRQ_SPI(67 + ((n) - 1) * 2)   /* pins 16..31 */
#define IRQ_WDOG1           IRQ_SPI(80)
#define IRQ_EPDC            IRQ_SPI(97)

#define GIC_NUM_IRQS        160

#endif
