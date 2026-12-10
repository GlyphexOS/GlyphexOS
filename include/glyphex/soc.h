/*
 * GlyphexOS - SoC information and housekeeping blocks.
 */
#ifndef GLYPHEX_SOC_H
#define GLYPHEX_SOC_H

#include <stdint.h>
#include <stdbool.h>

struct soc_info {
    uint32_t digprog;           /* ANATOP DIGPROG: chip id + revision */
    uint32_t uid[2];            /* OCOTP unique id */
    uint32_t cfg3;              /* speed grade etc. */
    uint32_t ana1;              /* temperature calibration */
    uint32_t reset_status;      /* SRC_SRSR */
    uint16_t wdog_wrsr;
    bool     wdog_enabled;
};

void soc_info_init(void);
const struct soc_info *soc_info(void);
const char *soc_name(void);
int  tempmon_read_mc(int *millicelsius);     /* CPU die temperature */
void wdog_service(void);                      /* call periodically if enabled */
/* Enable WDOG1 (it can never be switched off again) with a timeout; from
 * then on the tick hook services it once a second. */
void wdog_guard_start(unsigned seconds);
void soc_reboot(void) __attribute__((noreturn)); /* watchdog reset */

/* USB OTG1 controller + PHY probe. */
struct usb_info {
    bool     present;
    uint32_t id, hwgeneral, hwdevice;
    bool     vbus_valid;
    uint32_t portsc;
};
int usb_probe(struct usb_info *ui);

/* Wi-Fi chip probe over SDIO (powers the chip up, enumerates, powers down). */
struct sdio_info;
int wifi_probe(struct sdio_info *si);

#endif
