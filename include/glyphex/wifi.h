/*
 * GlyphexOS - Wi-Fi manager (userspace/net/wifi.c).
 *
 * Owns the RTL8189FS driver (drivers/wifi), the network stack and the
 * saved networks. Everything else (settings, gx.wifi, the FTP server) talks
 * to it through this interface. State changes are announced to listeners
 * (the session turns them into "wifi" events for packages).
 *
 * Saved networks live in /var/lib/glyphex/wifi/networks.conf, one per line:
 *   ssid-hex <TAB> security <TAB> pmk-hex <TAB> last-used
 * The password itself is never stored: only the WPA pairwise master key
 * derived from it (like wpa_passphrase), which is all that is needed to
 * connect again. See docs/wifi.md.
 */
#ifndef GLYPHEX_WIFI_H
#define GLYPHEX_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum wifi_state {
    WIFI_UNAVAILABLE,   /* no hardware or the driver failed to start */
    WIFI_OFF,           /* switched off (radio powered down) */
    WIFI_STARTING,      /* powering up, loading firmware */
    WIFI_DISCONNECTED,  /* on, not connected (no saved network in range) */
    WIFI_SCANNING,      /* looking for networks (not connected) */
    WIFI_CONNECTING,    /* authenticating / getting an address */
    WIFI_CONNECTED,     /* has an IP address */
    WIFI_FAILED,        /* last connection attempt failed (error says why) */
};

enum wifi_security { WSEC_OPEN, WSEC_WEP, WSEC_WPA, WSEC_WPA2, WSEC_WPA3, WSEC_UNKNOWN };

struct wifi_status {
    bool     hardware;         /* RTL8189FS found on SDIO */
    bool     enabled;          /* setting wifi.enabled */
    enum wifi_state state;
    char     ssid[33];         /* network connected / being connected to */
    int      signal;           /* 0..100 */
    int      rssi;             /* dBm */
    int      channel;
    uint8_t  mac[6];
    uint32_t ip, netmask, gateway, dns;   /* host byte order, 0 = none */
    char     error[96];
    uint32_t connected_ms;     /* uptime when the connection came up */
    uint64_t rx_bytes, tx_bytes;
    /* What is happening right now, for the UI (0.4.8): */
    char     step[48];         /* while starting / connecting: "Checking the password", ... ("" = idle) */
    bool     scanning;         /* a scan is queued or running (also while connected) */
    bool     auto_retry;       /* not connected; saved networks are tried again at retry_ms */
    uint32_t retry_ms;         /* uptime of the next automatic attempt (valid if auto_retry) */
    bool     user_connect;     /* the current/last attempt was asked for by the user (not automatic) */
};

struct wifi_network {
    char     ssid[33];
    uint8_t  bssid[6];
    int      rssi;             /* dBm */
    int      signal;           /* 0..100 */
    int      channel;
    enum wifi_security security;
    bool     saved, connected;
};

void wifi_init(void);                 /* after the root fs and settings */
int  wifi_set_enabled(bool on);       /* the switch (settings apply wifi.enabled through it) */
/* On for a system job (update checks) without touching the user's switch;
 * off again with wifi_background_off() unless the user switched it on. */
int  wifi_background_on(void);
void wifi_background_off(void);
bool wifi_background(void);
void wifi_status(struct wifi_status *st);
int  wifi_scan(void);                 /* start a scan; "scan" is announced when done */
int  wifi_networks(struct wifi_network *out, int max);   /* last scan, best first */
/* Connect (psk NULL/"" for open networks). Saved on success if 'save'. */
int  wifi_connect(const char *ssid, const char *psk, bool save, char *err, size_t errlen);
/* Same, without waiting: progress and the result come as "state" events
 * (status.step while connecting; state connected, or failed with error). */
int  wifi_join(const char *ssid, const char *psk, bool save, char *err, size_t errlen);
int  wifi_disconnect(void);
int  wifi_forget(const char *ssid);
int  wifi_saved_count(void);
const char *wifi_saved_ssid(int i);
bool wifi_is_saved(const char *ssid);
const char *wifi_state_name(enum wifi_state s);
const char *wifi_security_name(enum wifi_security s);
void wifi_format_ip(uint32_t ip, char *buf, int n);
/* Listeners: what = "state" (connection state changed) or "scan" (results). */
void wifi_listen(void (*fn)(const char *what));
/* Before deep sleep / power off: radio off without changing wifi.enabled. */
bool wifi_suspend(void);                     /* false = the module still has power */
void wifi_resume(void);

#endif
