/*
 * GlyphexOS - Realtek RTL8189FS (RTL8188F core, SDIO) chip driver
 * (drivers/wifi/rtl8189.c). Talks 802.11 frames; the 802.11 state machine,
 * WPA2 and IP live in userspace/net. See docs/wifi.md.
 */
#ifndef GLYPHEX_RTL8189_H
#define GLYPHEX_RTL8189_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_FW_PATH "/lib/firmware/rtl8189fs.bin"

struct wl_rxinfo {
    int  rssi;              /* dBm (approximate) */
    int  rate;              /* 0-3 CCK 1/2/5.5/11, 4-11 OFDM 6..54, >= 12 HT */
    bool decrypted;         /* the chip removed the encryption (CCMP header still in the frame) */
    bool icv_error, crc_error;
};

enum { WL_TX_MGMT = 1, WL_TX_ENCRYPT = 2, WL_TX_NOACK = 4 };

struct sdio_info;
int  wl_detect(struct sdio_info *si);                  /* power, enumerate, power off (boot check) */
int  wl_power_on(uint8_t mac[6], char *err, size_t errlen);   /* everything up to a working radio */
void wl_power_off(void);
bool wl_powered(void);
bool wl_module_on(void);                    /* the module has power, whatever state it is in */
int  wl_set_channel(int ch);
int  wl_tx(const uint8_t *frame, size_t len, int flags, int key_id);
/* Next received 802.11 frame (FCS removed) into buf; 0 = none within timeout, <0 error. */
int  wl_rx(uint8_t *buf, size_t max, struct wl_rxinfo *ri, uint32_t timeout_ms);
void wl_set_scan(bool scanning);                       /* receive every beacon */
void wl_set_bssid(const uint8_t bssid[6]);             /* NULL: no link */
void wl_set_link(bool associated);
void wl_join_done(bool ok);                            /* after a join: TSF follows the AP, retry limit */
void wl_dm_watchdog(bool linked, int rssi_dbm);        /* every 2 s: false alarms -> gain (DIG), CCK threshold */
void wl_tx_state(char *out, size_t n);                 /* TX queue state for the log */
int  wl_set_key(int keyid, bool pairwise, int cipher, const uint8_t *key, const uint8_t mac[6]);
void wl_clear_keys(void);
void wl_debug_dump(void);
void wl_stats(uint32_t *tx, uint32_t *rx, uint32_t *tx_err, uint32_t *rx_drop);

#define WL_CIPHER_CCMP 4
#define WL_CIPHER_TKIP 2

#endif
