/*
 * GlyphexOS - Realtek RTL8189FS Wi-Fi detection.
 *
 * Power: GPIO4_IO29 (3V3 switch, active high), reset GPIO5_IO00 (active
 * low), SDIO on uSDHC3. This powers the module, enumerates it over SDIO,
 * reports vendor/device and powers it off again. The Wi-Fi driver proper
 * (firmware download, 802.11 stack) comes later.
 */
#define LOG_TAG "wifi"
#include <glyphex/soc.h>
#include <glyphex/mmc.h>
#include <glyphex/gpio.h>
#include <glyphex/imx6sll.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

static struct usdhc host3;

int wifi_probe(struct sdio_info *si)
{
    gpio_direction_output(PIN_WIFI_RST, 0);
    gpio_direction_output(PIN_WIFI_PWR, 1);
    msleep(20);
    gpio_set(PIN_WIFI_RST, 1);
    msleep(20);
    int r = usdhc_init(&host3, "usdhc3", USDHC3_BASE, 3);
    if (r == 0)
        r = sdio_probe(&host3, si);
    if (r == 0) {
        const char *chip = "unknown";
        if (si->vendor == 0x024C)
            chip = si->device == 0xF179 ? "Realtek RTL8189FS" : "Realtek (other)";
        LOGI("detected: %s (vendor 0x%04x device 0x%04x)", chip, si->vendor, si->device);
    } else {
        LOGE("no SDIO response from the Wi-Fi module");
    }
    /* Power the module down again: no Wi-Fi driver yet, save the battery. */
    gpio_set(PIN_WIFI_RST, 0);
    gpio_set(PIN_WIFI_PWR, 0);
    LOGI("module powered off again");
    return r;
}
