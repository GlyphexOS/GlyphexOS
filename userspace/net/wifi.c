/*
 * GlyphexOS - Wi-Fi manager and 802.11 station (include/glyphex/wifi.h).
 *
 * One task ("wifi") owns the radio: it handles commands (on/off, scan,
 * connect), receives frames from the chip driver (drivers/wifi/rtl8189.c),
 * runs the station state machine and feeds data frames to lwIP:
 *
 *   scan     probe requests on channels 1-13, beacons/probe responses parsed
 *            (SSID, channel, RSN/WPA, privacy)
 *   join     open-system authentication, association (RSN IE for WPA2-PSK,
 *            CCMP), the EAPOL 4-way handshake (PMK -> PTK, GTK unwrapped),
 *            keys into the chip (hardware CCMP), group rekeying
 *   IP       lwIP netif (802.11 data <-> Ethernet frames), DHCP, DNS
 *   keep     link loss (no beacon for 10 s, deauth) -> reconnect; while
 *            disconnected, saved networks are searched with growing pauses
 *            (30 s ... 5 min) to spare the battery
 *
 * Saved networks: /var/lib/glyphex/wifi/networks.conf (ssid hex, security,
 * PMK hex, last used) - the password itself is never written down.
 * Everything is logged with the "wifi" tag; see docs/wifi.md.
 */
#define LOG_TAG "wifi"
#include <glyphex/wifi.h>
#include <glyphex/rtl8189.h>
#include <glyphex/wpa_crypto.h>
#include <glyphex/ftp.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/runtime.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include "lwip/tcpip.h"
#include "lwip/netif.h"
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NET_FILE    "/var/lib/glyphex/wifi/networks.conf"
#define MAX_SAVED   16
#define MAX_SCAN    48
#define BEACON_LOSS_MS 10000

/* ------------------------------------------------------------ state */

struct saved { char ssid[33]; enum wifi_security sec; uint8_t pmk[32]; uint32_t last; bool has_pmk; };

static struct wifi_status st;
static kmutex_t lock;
static struct saved saved[MAX_SAVED];
static int nsaved;
static struct wifi_network scan_res[MAX_SCAN];
static int nscan;
/* Scans keep the previous results on screen until they finish (0.4.7 cleared
 * the list first, and while connected recorded nothing at all: the network
 * list went empty as soon as Wi-Fi connected). */
static bool scan_active;         /* channel hopping: record every beacon / probe response */
static bool scan_seen[MAX_SCAN]; /* entries heard during the current scan */
static void (*listeners[4])(const char *);
static QueueHandle_t cmdq;
static TaskHandle_t task;
static bool hw_present = true, user_switch;

enum cmd_type { C_ON, C_OFF, C_SCAN, C_CONNECT, C_DISCONNECT, C_SUSPEND, C_RESUME };
struct cmd { enum cmd_type type; char ssid[33]; uint8_t pmk[32]; bool has_pmk, save; enum wifi_security sec; uint32_t seq; };
static volatile uint32_t connect_seq, connect_done;   /* wifi_connect waits for its own attempt */

/* the BSS we are joining / joined */
static struct {
    uint8_t bssid[6];
    int channel;
    enum wifi_security sec;
    bool rsn;                    /* RSN (WPA2) element present */
    uint8_t group_cipher;        /* 2 TKIP, 4 CCMP */
    uint8_t pmk[32];
    uint8_t anonce[32], snonce[32], ptk[48];
    uint8_t replay[8];
    bool ptk_ok, gtk_ok, keys_on;
    int gtk_id;
    uint64_t tx_pn;
    uint32_t last_beacon;
    uint8_t rsn_ie[24];
    int rsn_ie_len;
    uint16_t aid;
} bss;

/* The network we were on when the reader went to sleep (0.14). On waking it
 * is looked for on its own channel first (one probe, ~0.2 s, instead of a
 * 2-4 s scan of all 13), and its DHCP lease is asked for again directly
 * (INIT-REBOOT: one REQUEST) instead of DISCOVER/OFFER/REQUEST/ACK. */
static struct {
    bool valid;
    struct wifi_network nw;
    bool lease;                  /* lwIP still holds the bound lease for it */
} last;

static uint8_t mymac[6];
static struct netif nif;
static bool nif_added;
static uint32_t next_autoscan, autoscan_gap = 30000;
static uint16_t seqno;

static void announce(const char *what)
{
    for (int i = 0; i < 4; i++) if (listeners[i]) listeners[i](what);
    struct gx_event ev = { .type = GXE_WIFI, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "%s", what);
    session_broadcast(&ev);
}

static void set_state(enum wifi_state s, const char *err)
{
    kmutex_lock(&lock);
    bool changed = st.state != s;
    st.state = s;
    if (err) ksnprintf(st.error, sizeof(st.error), "%s", err);
    else if (s == WIFI_CONNECTED || s == WIFI_OFF || s == WIFI_CONNECTING || s == WIFI_STARTING) st.error[0] = 0;
    if (s != WIFI_CONNECTING && s != WIFI_STARTING) st.step[0] = 0;
    if (s == WIFI_CONNECTED || s == WIFI_OFF || s == WIFI_UNAVAILABLE || s == WIFI_CONNECTING) st.auto_retry = false;
    kmutex_unlock(&lock);
    if (changed) {
        LOGI("state: %s%s%s", wifi_state_name(s), err ? " - " : "", err ? err : "");
        announce("state");
        ftp_policy_update();
    }
}

/* A step inside "starting" / "connecting" (shown under the network name). */
static void set_step(const char *step)
{
    kmutex_lock(&lock);
    ksnprintf(st.step, sizeof(st.step), "%s", step);
    kmutex_unlock(&lock);
    announce("state");
}

static void set_scanning(bool on)
{
    if (st.scanning == on) return;
    st.scanning = on;
    announce("state");
}

void wifi_listen(void (*fn)(const char *)) { for (int i = 0; i < 4; i++) if (!listeners[i]) { listeners[i] = fn; return; } }

const char *wifi_state_name(enum wifi_state s)
{
    static const char *const n[] = { "unavailable", "off", "starting", "disconnected", "scanning", "connecting",
                                     "connected", "failed" };
    return (unsigned)s < 8 ? n[s] : "?";
}
const char *wifi_security_name(enum wifi_security s)
{
    static const char *const n[] = { "open", "WEP", "WPA", "WPA2", "WPA3", "unknown" };
    return (unsigned)s < 6 ? n[s] : "?";
}
void wifi_format_ip(uint32_t ip, char *b, int n)
{
    ksnprintf(b, (size_t)n, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 255),
              (unsigned)((ip >> 8) & 255), (unsigned)(ip & 255));
}

static int signal_of(int rssi) { int s = (rssi + 90) * 100 / 50; return s < 0 ? 0 : s > 100 ? 100 : s; }

/* ------------------------------------------------------------ saved networks */

static void hexs(const uint8_t *b, int n, char *out) { for (int i = 0; i < n; i++) ksnprintf(out + 2 * i, 3, "%02x", b[i]); }
static int unhex(const char *s, uint8_t *out, int max)
{
    int n = 0;
    while (s[0] && s[1] && n < max) {
        char t[3] = { s[0], s[1], 0 };
        out[n++] = (uint8_t)strtoul(t, NULL, 16);
        s += 2;
    }
    return n;
}

static void save_networks(void)
{
    vfs_mkdir_p("/var/lib/glyphex/wifi", 0700);
    char *b = malloc(MAX_SAVED * 200 + 64);
    if (!b) return;
    size_t l = (size_t)ksnprintf(b, 64, "# GlyphexOS saved Wi-Fi networks (PMK, not passwords)\n");
    for (int i = 0; i < nsaved; i++) {
        char sh[70] = "", ph[70] = "";
        hexs((const uint8_t *)saved[i].ssid, (int)strlen(saved[i].ssid), sh);
        if (saved[i].has_pmk) hexs(saved[i].pmk, 32, ph);
        l += (size_t)ksnprintf(b + l, 200, "%s\t%d\t%s\t%lu\n", sh, saved[i].sec, saved[i].has_pmk ? ph : "-",
                               (unsigned long)saved[i].last);
    }
    if (vfs_write_file(NET_FILE, b, l, false) < 0) LOGW("cannot write %s", NET_FILE);
    free(b);
}

static void load_networks(void)
{
    char *b = malloc(MAX_SAVED * 200 + 64);
    if (!b) return;
    ssize_t n = vfs_read_file(NET_FILE, b, MAX_SAVED * 200 + 63);
    nsaved = 0;
    if (n > 0) {
        b[n] = 0;
        for (char *line = b, *next; line && *line && nsaved < MAX_SAVED; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (line[0] == '#') continue;
            char *f[4] = { line, NULL, NULL, NULL };
            for (int k = 1; k < 4; k++) { f[k] = f[k - 1] ? strchr(f[k - 1], '\t') : NULL; if (f[k]) *f[k]++ = 0; }
            if (!f[2]) continue;
            struct saved *s = &saved[nsaved];
            memset(s, 0, sizeof(*s));
            int sl = unhex(f[0], (uint8_t *)s->ssid, 32);
            s->ssid[sl] = 0;
            s->sec = (enum wifi_security)atoi(f[1]);
            s->has_pmk = strcmp(f[2], "-") && unhex(f[2], s->pmk, 32) == 32;
            s->last = f[3] ? (uint32_t)strtoul(f[3], NULL, 10) : 0;
            if (sl > 0) nsaved++;
        }
    }
    free(b);
    LOGI("%d saved network(s)", nsaved);
}

static struct saved *find_saved(const char *ssid)
{
    for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i].ssid, ssid)) return &saved[i];
    return NULL;
}

int wifi_saved_count(void) { return nsaved; }
const char *wifi_saved_ssid(int i) { return i >= 0 && i < nsaved ? saved[i].ssid : ""; }
bool wifi_is_saved(const char *ssid) { return find_saved(ssid) != NULL; }

int wifi_forget(const char *ssid)
{
    kmutex_lock(&lock);
    struct saved *s = find_saved(ssid);
    if (!s) { kmutex_unlock(&lock); return -1; }
    int i = (int)(s - saved);
    memmove(&saved[i], &saved[i + 1], sizeof(saved[0]) * (size_t)(nsaved - i - 1));
    nsaved--;
    save_networks();
    bool cur = !strcmp(st.ssid, ssid);
    kmutex_unlock(&lock);
    LOGI("forgot \"%s\"", ssid);
    if (cur) wifi_disconnect();
    return 0;
}

/* ------------------------------------------------------------ frames */

static size_t mgmt_hdr(uint8_t *f, uint8_t subtype, const uint8_t *da, const uint8_t *bssid)
{
    f[0] = subtype; f[1] = 0; f[2] = 0; f[3] = 0;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, mymac, 6);
    memcpy(f + 16, bssid, 6);
    f[22] = (uint8_t)(seqno << 4); f[23] = (uint8_t)(seqno >> 4);
    seqno++;
    return 24;
}

static size_t put_rates(uint8_t *p)
{
    static const uint8_t r[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 50, 4, 0x30, 0x48, 0x60, 0x6c };
    memcpy(p, r, sizeof(r));
    return sizeof(r);
}

static void send_probe(int ch, const char *ssid)
{
    uint8_t f[128];
    static const uint8_t bc[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    size_t n = mgmt_hdr(f, 0x40, bc, bc);
    size_t sl = ssid ? strlen(ssid) : 0;
    f[n++] = 0; f[n++] = (uint8_t)sl;
    memcpy(f + n, ssid, sl); n += sl;
    n += put_rates(f + n);
    f[n++] = 3; f[n++] = 1; f[n++] = (uint8_t)ch;
    wl_tx(f, n, WL_TX_MGMT, 0);
}

/* parse beacon / probe response into a scan result */
static void parse_bss(const uint8_t *f, int len, int rssi)
{
    if (len < 36) return;
    const uint8_t *bssid = f + 16;
    uint16_t cap = (uint16_t)(f[34] | f[35] << 8);
    char ssid[33] = "";
    int ch = 0;
    bool rsn = false, wpa = false, psk = false, sae = false, ccmp = false;
    uint8_t gc = 0;
    for (int p = 36; p + 2 <= len;) {
        int id = f[p], l = f[p + 1];
        const uint8_t *v = f + p + 2;
        if (p + 2 + l > len) break;
        if (id == 0 && l <= 32) { memcpy(ssid, v, (size_t)l); ssid[l] = 0; }
        else if (id == 3 && l >= 1) ch = v[0];
        else if (id == 48 && l >= 8) {
            rsn = true;
            gc = v[5];
            int pc = v[6] | v[7] << 8, q = 8;
            for (int i = 0; i < pc && q + 4 <= l; i++, q += 4) if (v[q + 3] == 4) ccmp = true;
            if (q + 2 <= l) {
                int ac = v[q] | v[q + 1] << 8;
                q += 2;
                for (int i = 0; i < ac && q + 4 <= l; i++, q += 4) {
                    if (v[q + 3] == 2 || v[q + 3] == 6) psk = true;
                    if (v[q + 3] == 8) sae = true;
                }
            }
        } else if (id == 221 && l >= 4 && v[0] == 0x00 && v[1] == 0x50 && v[2] == 0xF2 && v[3] == 1) wpa = true;
        p += 2 + l;
    }
    if (!ssid[0]) return;                                /* hidden networks: only through "Hidden network" */
    enum wifi_security sec = WSEC_OPEN;
    if (rsn) sec = (sae && !psk) ? WSEC_WPA3 : WSEC_WPA2;
    else if (wpa) sec = WSEC_WPA;
    else if (cap & 0x10) sec = WSEC_WEP;
    if (rsn && !ccmp) sec = WSEC_WPA;                    /* TKIP-only RSN */
    (void)gc;
    kmutex_lock(&lock);
    int i;
    for (i = 0; i < nscan; i++) if (!strcmp(scan_res[i].ssid, ssid)) break;
    if (i == nscan) {
        if (nscan >= MAX_SCAN) { kmutex_unlock(&lock); return; }
        nscan++;
        memset(&scan_res[i], 0, sizeof(scan_res[i]));
        scan_res[i].rssi = -127;
    }
    if (scan_active && !scan_seen[i]) { scan_seen[i] = true; scan_res[i].rssi = -127; }   /* fresh value this scan */
    if (rssi > scan_res[i].rssi) {                       /* keep the strongest access point of a network */
        snprintf(scan_res[i].ssid, sizeof(scan_res[i].ssid), "%s", ssid);
        memcpy(scan_res[i].bssid, bssid, 6);
        scan_res[i].rssi = rssi;
        scan_res[i].signal = signal_of(rssi);
        scan_res[i].channel = ch;
        scan_res[i].security = sec;
    }
    kmutex_unlock(&lock);
}

/* ------------------------------------------------------------ data path (lwIP) */

static err_t nif_output(struct netif *n, struct pbuf *p)
{
    (void)n;
    static uint8_t f[1600];
    if (st.state != WIFI_CONNECTED && st.state != WIFI_CONNECTING) return ERR_IF;
    if (p->tot_len < 14 || p->tot_len > 1514) return ERR_IF;
    uint8_t eth[14];
    pbuf_copy_partial(p, eth, 14, 0);
    size_t h = 24;
    f[0] = 0x08; f[1] = 0x01;                           /* data, to the AP */
    f[2] = f[3] = 0;
    memcpy(f + 4, bss.bssid, 6);
    memcpy(f + 10, mymac, 6);
    memcpy(f + 16, eth, 6);
    f[22] = f[23] = 0;
    int flags = 0;
    uint16_t et = (uint16_t)(eth[12] << 8 | eth[13]);
    if (bss.keys_on && et != 0x888E) {
        f[1] |= 0x40;                                   /* protected: CCMP header, the chip encrypts */
        uint64_t pn = ++bss.tx_pn;
        uint8_t *c = f + h;
        c[0] = (uint8_t)pn; c[1] = (uint8_t)(pn >> 8); c[2] = 0; c[3] = 0x20;
        c[4] = (uint8_t)(pn >> 16); c[5] = (uint8_t)(pn >> 24); c[6] = (uint8_t)(pn >> 32); c[7] = (uint8_t)(pn >> 40);
        h += 8;
        flags |= WL_TX_ENCRYPT;
    }
    static const uint8_t snap[6] = { 0xAA, 0xAA, 0x03, 0, 0, 0 };
    memcpy(f + h, snap, 6);
    f[h + 6] = eth[12]; f[h + 7] = eth[13];
    h += 8;
    pbuf_copy_partial(p, f + h, (u16_t)(p->tot_len - 14), 14);
    st.tx_bytes += p->tot_len;
    return wl_tx(f, h + p->tot_len - 14, flags, 0) < 0 ? ERR_IF : ERR_OK;
}

static err_t nif_init(struct netif *n)
{
    n->name[0] = 'w'; n->name[1] = 'l';
    n->output = etharp_output;
    n->linkoutput = nif_output;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, mymac, 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    netif_set_hostname(n, config_get("network.hostname", "kobo-glyphex"));
    return ERR_OK;
}

static void deliver_data(const uint8_t *f, int len, bool decrypted);

/* ------------------------------------------------------------ EAPOL (WPA2-PSK) */

static void send_eapol(const uint8_t *body, size_t blen)
{
    static uint8_t f[512];
    size_t h = 24;
    f[0] = 0x08; f[1] = 0x01; f[2] = f[3] = 0;
    memcpy(f + 4, bss.bssid, 6); memcpy(f + 10, mymac, 6); memcpy(f + 16, bss.bssid, 6);
    f[22] = f[23] = 0;
    static const uint8_t snap[8] = { 0xAA, 0xAA, 0x03, 0, 0, 0, 0x88, 0x8E };
    memcpy(f + h, snap, 8);
    memcpy(f + h + 8, body, blen);
    wl_tx(f, h + 8 + blen, 0, 0);
}

static void eapol_reply(uint16_t info, const uint8_t *nonce, const uint8_t *kdata, int kdlen)
{
    uint8_t b[256];
    memset(b, 0, sizeof(b));
    size_t len = 95 + (size_t)kdlen;
    b[0] = 1; b[1] = 3; b[2] = (uint8_t)((len) >> 8); b[3] = (uint8_t)len;
    b[4] = 2;                                           /* RSN key descriptor */
    b[5] = (uint8_t)(info >> 8); b[6] = (uint8_t)info;
    b[7] = 0; b[8] = 0;                                 /* key length: 0 in our replies */
    memcpy(b + 9, bss.replay, 8);
    if (nonce) memcpy(b + 17, nonce, 32);
    b[97] = (uint8_t)(kdlen >> 8); b[98] = (uint8_t)kdlen;
    if (kdlen) memcpy(b + 99, kdata, (size_t)kdlen);
    uint8_t mic[20];
    hmac_sha1(bss.ptk, 16, b, 4 + len, mic);
    memcpy(b + 81, mic, 16);
    send_eapol(b, 4 + len);
}

static void derive_ptk(void)
{
    uint8_t data[76];
    const uint8_t *a = bss.bssid, *s = mymac;
    bool aa_first = memcmp(a, s, 6) < 0;
    memcpy(data, aa_first ? a : s, 6);
    memcpy(data + 6, aa_first ? s : a, 6);
    bool an_first = memcmp(bss.anonce, bss.snonce, 32) < 0;
    memcpy(data + 12, an_first ? bss.anonce : bss.snonce, 32);
    memcpy(data + 44, an_first ? bss.snonce : bss.anonce, 32);
    wpa_prf(bss.pmk, 32, "Pairwise key expansion", data, 76, bss.ptk, 48);
}

static bool eapol_mic_ok(uint8_t *b, size_t len)
{
    uint8_t got[16], mic[20];
    memcpy(got, b + 81, 16);
    memset(b + 81, 0, 16);
    hmac_sha1(bss.ptk, 16, b, len, mic);
    memcpy(b + 81, got, 16);
    return !memcmp(got, mic, 16);
}

static void install_gtk(const uint8_t *kd, int kdlen)
{
    for (int p = 0; p + 2 <= kdlen;) {
        int id = kd[p], l = kd[p + 1];
        if (id == 0xDD && l >= 6 + 16 && kd[p + 2] == 0x00 && kd[p + 3] == 0x0F && kd[p + 4] == 0xAC && kd[p + 5] == 1) {
            bss.gtk_id = kd[p + 6] & 3;
            wl_set_key(bss.gtk_id, false, bss.group_cipher == 2 ? WL_CIPHER_TKIP : WL_CIPHER_CCMP, kd + p + 8, bss.bssid);
            bss.gtk_ok = true;
            LOGI("group key %d installed (%d bytes)", bss.gtk_id, l - 6);
            return;
        }
        if (id == 0 || (id == 0xDD && l == 0)) break;
        p += 2 + l;
    }
    LOGW("no group key in the key data (%d bytes)", kdlen);
}

static void handle_eapol(uint8_t *b, int len)
{
    if (len < 99 || b[1] != 3) return;
    size_t blen = (size_t)(4 + (b[2] << 8 | b[3]));
    if (blen > (size_t)len) return;
    uint16_t info = (uint16_t)(b[5] << 8 | b[6]);
    int ver = info & 7;
    bool pairwise = info & 0x08, install = info & 0x40, ack = info & 0x80, mic = info & 0x100, secure = info & 0x200,
         enc = info & 0x1000;
    int kdlen = b[97] << 8 | b[98];
    if (99 + kdlen > (int)blen) return;
    if (ver != 2) { LOGW("EAPOL key descriptor version %d not supported (WPA/TKIP network?)", ver); return; }
    if (memcmp(b + 9, bss.replay, 8) < 0 && bss.ptk_ok) { LOGW("EAPOL replay counter went back: ignored"); return; }
    memcpy(bss.replay, b + 9, 8);
    if (pairwise && ack && !mic) {                                       /* message 1 */
        memcpy(bss.anonce, b + 17, 32);
        for (int i = 0; i < 32; i += 4) { uint32_t r = gx_net_random(); memcpy(bss.snonce + i, &r, 4); }
        derive_ptk();
        LOGI("4-way handshake: message 1 received, sending message 2");
        eapol_reply(0x010A, bss.snonce, bss.rsn_ie, bss.rsn_ie_len);
    } else if (pairwise && ack && mic && install) {                      /* message 3 */
        if (!eapol_mic_ok(b, blen)) { LOGE("4-way handshake: message 3 MIC wrong (wrong password?)");
            set_state(WIFI_FAILED, "Wrong password"); return; }
        if (memcmp(b + 17, bss.anonce, 32)) LOGW("message 3 ANonce differs from message 1");
        uint8_t kd[256];
        int klen = kdlen;
        if (enc && kdlen >= 24 && kdlen <= 256) {
            if (aes_key_unwrap(bss.ptk + 16, b + 99, (size_t)kdlen, kd) < 0) { LOGE("cannot unwrap the key data"); return; }
            klen = kdlen - 8;
        } else memcpy(kd, b + 99, (size_t)MIN(kdlen, 256));
        LOGI("4-way handshake: message 3 OK, sending message 4");
        eapol_reply(0x030A, NULL, NULL, 0);
        wl_set_key(0, true, WL_CIPHER_CCMP, bss.ptk + 32, bss.bssid);
        bss.ptk_ok = true;
        bss.keys_on = true;
        bss.tx_pn = 0;
        install_gtk(kd, klen);
    } else if (!pairwise && ack && mic && secure) {                      /* group key message 1 */
        if (!eapol_mic_ok(b, blen)) { LOGW("group key message MIC wrong"); return; }
        uint8_t kd[256];
        if (enc && kdlen >= 24 && kdlen <= 256 && aes_key_unwrap(bss.ptk + 16, b + 99, (size_t)kdlen, kd) == 0) {
            install_gtk(kd, kdlen - 8);
            eapol_reply(0x0302, NULL, NULL, 0);
            LOGI("group key renewed");
        }
    }
}

/* ------------------------------------------------------------ receive */

static int join_step;            /* 0 none, 1 waiting auth, 2 waiting assoc */
static uint16_t join_status;
static uint32_t heard_bss, heard_bss_beacons, heard_to_me, heard_mgmt_to_me;   /* join diagnostics */

static void handle_frame(uint8_t *f, int len, const struct wl_rxinfo *ri)
{
    if (len < 24) return;
    uint8_t type = (f[0] >> 2) & 3, sub = f[0] >> 4;
    if (join_step > 0 && join_step < 30) {
        if (!memcmp(f + 10, bss.bssid, 6)) { heard_bss++; if (type == 0 && sub == 8) heard_bss_beacons++; }
        if (!memcmp(f + 4, mymac, 6)) {
            heard_to_me++;
            if (type == 0) {
                heard_mgmt_to_me++;
                LOGD("join: %s frame subtype %u to us from %02x:%02x:%02x:%02x:%02x:%02x", "management", sub, f[10],
                     f[11], f[12], f[13], f[14], f[15]);
            }
        }
    }
    if (type == 0) {                                     /* management */
        if (sub == 8 || sub == 5) {
            if (scan_active || join_step == 0) parse_bss(f, len, ri->rssi);
            if (!memcmp(f + 16, bss.bssid, 6)) {
                bss.last_beacon = uptime_ms();
                st.rssi = (st.rssi * 7 + ri->rssi) / 8;
                st.signal = signal_of(st.rssi);
            }
            return;
        }
        if (memcmp(f + 4, mymac, 6)) return;
        if (sub == 11 && len >= 30 && join_step == 1) { join_status = (uint16_t)(f[28] | f[29] << 8); join_step = 10; }
        else if (sub == 1 && len >= 30 && join_step == 2) {
            join_status = (uint16_t)(f[26] | f[27] << 8);
            bss.aid = (uint16_t)((f[28] | f[29] << 8) & 0x3FFF);
            join_step = 20;
        } else if ((sub == 12 || sub == 10) && !memcmp(f + 16, bss.bssid, 6)) {
            uint16_t reason = len >= 26 ? (uint16_t)(f[24] | f[25] << 8) : 0;
            LOGW("%s by the access point (reason %u)", sub == 12 ? "deauthenticated" : "disassociated", reason);
            if (st.state == WIFI_CONNECTED || st.state == WIFI_CONNECTING) join_step = -1;
        }
        return;
    }
    if (type == 2 && (f[1] & 0x02) && !memcmp(f + 10, bss.bssid, 6)) deliver_data(f, len, ri->decrypted);
}

static void deliver_data(const uint8_t *f, int len, bool decrypted)
{
    int h = 24;
    bool qos = (f[0] & 0x80) != 0;
    if (qos) h += 2;
    if (f[1] & 0x40) {                                   /* protected */
        if (!decrypted && !bss.keys_on) return;
        h += 8;
        len -= 8;                                        /* MIC */
    }
    if (len - h < 8) return;
    const uint8_t *p = f + h;
    if (p[0] != 0xAA || p[1] != 0xAA || p[2] != 0x03) return;
    uint16_t et = (uint16_t)(p[6] << 8 | p[7]);
    const uint8_t *payload = p + 8;
    int plen = len - h - 8;
    if (et == 0x888E) { handle_eapol((uint8_t *)payload, plen); return; }
    if (!nif_added || st.state < WIFI_CONNECTING) return;
    struct pbuf *pb = pbuf_alloc(PBUF_RAW, (u16_t)(14 + plen), PBUF_POOL);
    if (!pb) return;
    uint8_t eth[14];
    memcpy(eth, f + 4, 6);                               /* DA */
    memcpy(eth + 6, f + 16, 6);                          /* SA (addr3 from DS) */
    eth[12] = p[6]; eth[13] = p[7];
    pbuf_take(pb, eth, 14);
    pbuf_take_at(pb, payload, (u16_t)plen, 14);
    st.rx_bytes += (uint64_t)plen;
    if (nif.input(pb, &nif) != ERR_OK) pbuf_free(pb);
}

/* receive and handle frames for up to ms */
static void pump(uint32_t ms)
{
    static uint8_t f[2400];
    uint32_t t0 = uptime_ms();
    do {
        struct wl_rxinfo ri;
        int n = wl_rx(f, sizeof(f), &ri, 10);
        if (n > 0) handle_frame(f, n, &ri);
        else if (n < 0) { vTaskDelay(pdMS_TO_TICKS(10)); }
    } while (uptime_ms() - t0 < ms);
}

/* ------------------------------------------------------------ scan, join */

/* settle: when not connected, go back to "disconnected" afterwards (false
 * when auto_connect continues straight into a connection attempt, so the UI
 * never flashes "not connected" between looking and connecting). */
static void do_scan_ex(bool settle)
{
    if (!wl_powered()) { set_scanning(false); return; }
    enum wifi_state before = st.state;
    set_scanning(true);
    if (before != WIFI_CONNECTED) set_state(WIFI_SCANNING, NULL);
    kmutex_lock(&lock);
    memset(scan_seen, 0, sizeof(scan_seen));
    scan_active = true;
    kmutex_unlock(&lock);
    wl_set_scan(true);
    int home = before == WIFI_CONNECTED ? bss.channel : 0;
    for (int ch = 1; ch <= 13; ch++) {
        wl_set_channel(ch);
        send_probe(ch, NULL);
        pump(ch == 1 || ch == 6 || ch == 11 ? 160 : 110);   /* covers at least one beacon interval (102 ms) */
        if (home) { wl_set_channel(home); pump(20); }    /* stay reachable while connected */
    }
    if (home) wl_set_channel(home);
    wl_set_scan(home == 0);
    /* drop networks not heard this time, sort by signal */
    kmutex_lock(&lock);
    scan_active = false;
    int k = 0;
    for (int i = 0; i < nscan; i++) if (scan_seen[i]) scan_res[k++] = scan_res[i];
    nscan = k;
    for (int a = 1; a < nscan; a++)
        for (int b = a; b > 0 && scan_res[b].rssi > scan_res[b - 1].rssi; b--) {
            struct wifi_network t = scan_res[b]; scan_res[b] = scan_res[b - 1]; scan_res[b - 1] = t;
        }
    int n = nscan;
    kmutex_unlock(&lock);
    uint32_t tx, rx, te, rd;
    wl_stats(&tx, &rx, &te, &rd);
    LOGI("scan: %d network(s)%s; radio totals: %lu frames received, %lu dropped, %lu sent, %lu send errors", n,
         home ? " (while connected)" : "", (unsigned long)rx, (unsigned long)rd, (unsigned long)tx, (unsigned long)te);
    if (n == 0) wl_debug_dump();
    for (int i = 0; i < n && i < 8; i++)
        LOGI("  %-24s ch %2d %4d dBm %s", scan_res[i].ssid, scan_res[i].channel, scan_res[i].rssi,
             wifi_security_name(scan_res[i].security));
    st.scanning = false;
    if (before != WIFI_CONNECTED && settle) set_state(WIFI_DISCONNECTED, NULL);
    announce("scan");
}

static void do_scan(void) { do_scan_ex(true); }

static void drop_link_ex(bool keep_lease)
{
    if (nif_added) {
        LOCK_TCPIP_CORE();
        if (keep_lease) {
            /* going to sleep: the router keeps our address for us; no RELEASE.
             * With the link down nothing is routed over it meanwhile. */
            netif_set_link_down(&nif);
        } else {
            dhcp_release_and_stop(&nif);
            netif_set_link_down(&nif);
            netif_set_addr(&nif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        }
        UNLOCK_TCPIP_CORE();
    }
    if (!keep_lease) last.lease = false;
    wl_clear_keys();
    wl_set_bssid(NULL);
    wl_set_link(false);
    bss.keys_on = bss.ptk_ok = bss.gtk_ok = false;
    join_step = 0;
    kmutex_lock(&lock);
    st.ip = st.netmask = st.gateway = st.dns = 0;
    kmutex_unlock(&lock);
}

static void drop_link(void) { drop_link_ex(false); }

static int join(const struct wifi_network *nw, const uint8_t *pmk, char *err, size_t errlen)
{
    LOGI("joining \"%s\" (%02x:%02x:%02x:%02x:%02x:%02x, channel %d, %s, %d dBm)", nw->ssid, nw->bssid[0], nw->bssid[1],
         nw->bssid[2], nw->bssid[3], nw->bssid[4], nw->bssid[5], nw->channel, wifi_security_name(nw->security), nw->rssi);
    if (nw->security == WSEC_WEP || nw->security == WSEC_WPA || nw->security == WSEC_WPA3) {
        ksnprintf(err, errlen, "%s networks are not supported yet (only WPA2 and open networks)", wifi_security_name(nw->security));
        return -1;
    }
    bool reuse = last.lease && !strcmp(last.nw.ssid, nw->ssid);
    drop_link_ex(reuse);
    memset(&bss, 0, sizeof(bss));
    memcpy(bss.bssid, nw->bssid, 6);
    bss.channel = nw->channel;
    bss.sec = nw->security;
    bss.group_cipher = 4;
    if (pmk) memcpy(bss.pmk, pmk, 32);
    kmutex_lock(&lock);
    snprintf(st.ssid, sizeof(st.ssid), "%s", nw->ssid);
    st.channel = nw->channel;
    st.rssi = nw->rssi;
    st.signal = nw->signal;
    kmutex_unlock(&lock);
    set_state(WIFI_CONNECTING, NULL);
    set_step("Contacting the router");
    wl_set_channel(nw->channel);
    wl_set_bssid(nw->bssid);                             /* stock join start: MSR, filters, retry 0x0707 */
    wl_dm_watchdog(false, nw->rssi);
    heard_bss = heard_bss_beacons = heard_to_me = heard_mgmt_to_me = 0;
    uint8_t f[256];
    /* authentication (open system), 4 tries 300 ms apart like the stock REAUTH */
    for (int t = 0; t < 4 && join_step != 10; t++) {
        size_t n = mgmt_hdr(f, 0xB0, nw->bssid, nw->bssid);
        f[n++] = 0; f[n++] = 0; f[n++] = 1; f[n++] = 0; f[n++] = 0; f[n++] = 0;
        join_step = 1;
        char txs[128];
        wl_tx_state(txs, sizeof(txs));
        int r = wl_tx(f, n, WL_TX_MGMT, 0);
        pump(20);
        char txa[128];
        wl_tx_state(txa, sizeof(txa));
        LOGI("auth %d: sent (%d); before: %s; 20 ms later: %s", t + 1, r, txs, txa);
        for (int w = 0; w < 28 && join_step == 1; w++) pump(10);
    }
    LOGI("join: heard %lu frames from the AP (%lu beacons), %lu to us (%lu management)", (unsigned long)heard_bss,
         (unsigned long)heard_bss_beacons, (unsigned long)heard_to_me, (unsigned long)heard_mgmt_to_me);
    if (join_step != 10 || join_status) {
        wl_join_done(false);
        if (join_step != 10) wl_debug_dump();
        if (join_step != 10) ksnprintf(err, errlen, "The router did not answer (too far away?)");
        else ksnprintf(err, errlen, "The router refused the connection (code %u)", join_status);
        return -1;
    }
    LOGI("authenticated");
    set_step("Joining the network");
    /* association */
    size_t n = mgmt_hdr(f, 0x00, nw->bssid, nw->bssid);
    f[n++] = 0x31; f[n++] = 0x04;                        /* ESS, privacy?, short preamble, short slot */
    if (nw->security == WSEC_OPEN) f[n - 2] &= ~0x10;
    f[n++] = 10; f[n++] = 0;                             /* listen interval */
    size_t sl = strlen(nw->ssid);
    f[n++] = 0; f[n++] = (uint8_t)sl; memcpy(f + n, nw->ssid, sl); n += sl;
    n += put_rates(f + n);
    if (nw->security == WSEC_WPA2) {
        static const uint8_t rsn[22] = { 48, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0,
                                         0x00, 0x0F, 0xAC, 2, 0, 0 };
        memcpy(f + n, rsn, sizeof(rsn));
        memcpy(bss.rsn_ie, rsn, sizeof(rsn));
        bss.rsn_ie_len = sizeof(rsn);
        n += sizeof(rsn);
    }
    for (int t = 0; t < 3 && join_step != 20; t++) {
        join_step = 2;
        wl_tx(f, n, WL_TX_MGMT, 0);
        for (int w = 0; w < 30 && join_step == 2; w++) pump(10);
    }
    if (join_step != 20 || join_status) {
        wl_join_done(false);
        if (join_step != 20) ksnprintf(err, errlen, "The router stopped answering while joining");
        else ksnprintf(err, errlen, "The router did not let this Kobo join (code %u)", join_status);
        return -1;
    }
    LOGI("associated, AID %u", bss.aid);
    wl_set_link(true);                                   /* BSSID filters for data */
    wl_join_done(true);                                  /* stock "sta add": TSF follows the AP */
    /* Linked, as far as the radio is concerned: set the receiver's gain for it
     * now, as stock does. Until 0.14.1 this happened only after the address
     * had arrived, and the unlinked setting (most sensitive) is overloaded by
     * a router a few metres away: its DHCP answers were lost for 7-15 s. */
    wl_dm_watchdog(true, nw->rssi);
    join_step = 30;
    bss.last_beacon = uptime_ms();
    if (nw->security == WSEC_WPA2) {
        set_step("Checking the password");
        for (int w = 0; w < 400 && !(bss.ptk_ok && bss.gtk_ok) && st.state != WIFI_FAILED && join_step >= 0; w++) pump(10);
        if (st.state == WIFI_FAILED) { ksnprintf(err, errlen, "Wrong password"); return -1; }
        /* a router that does not like message 2 (its MIC is made with our
         * password) stays silent: by far the most common reason is a typo */
        if (!bss.ptk_ok) { ksnprintf(err, errlen, "The password was not accepted (check it and try again)"); return -1; }
    }
    /* IP */
    set_step("Getting an address from the router");
    LOCK_TCPIP_CORE();
    if (!nif_added) {
        netif_add(&nif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL, nif_init, tcpip_input);
        netif_set_default(&nif);
        nif_added = true;
    }
    memcpy(nif.hwaddr, mymac, 6);
    netif_set_up(&nif);
    struct dhcp *dh = netif_dhcp_data(&nif);
    reuse = reuse && dh && dh->state == DHCP_STATE_BOUND;
    netif_set_link_up(&nif);                             /* with a bound lease: INIT-REBOOT (REQUEST of the old address) */
    if (!reuse) dhcp_start(&nif);
    UNLOCK_TCPIP_CORE();
    uint32_t t_dhcp = uptime_ms(), next_dm = t_dhcp + 2000;
    uint64_t rx0 = st.rx_bytes;
    for (int w = 0; w < 1500; w++) {                     /* up to 15 s */
        pump(10);
        if ((int32_t)(uptime_ms() - next_dm) >= 0) { wl_dm_watchdog(true, st.rssi); next_dm += 2000; }
        if (dhcp_supplied_address(&nif)) break;
        if (join_step < 0) { ksnprintf(err, errlen, "The router ended the connection"); return -1; }
        if (reuse && w == 300) {                         /* 3 s without an answer to the REQUEST: start over */
            LOGW("dhcp: the router did not confirm the old address; asking for a new one");
            LOCK_TCPIP_CORE();
            dhcp_start(&nif);
            UNLOCK_TCPIP_CORE();
            reuse = false;
        }
    }
    dh = netif_dhcp_data(&nif);
    if (!dhcp_supplied_address(&nif)) {
        LOGW("dhcp: no address after %lu ms (%u tries)", (unsigned long)(uptime_ms() - t_dhcp), dh ? dh->tries : 0);
        ksnprintf(err, errlen, "The router did not give this Kobo an address (DHCP)");
        return -1;
    }
    LOGI("dhcp: address in %lu ms (%s; %lu bytes heard from the router, %d dBm)", (unsigned long)(uptime_ms() - t_dhcp),
         reuse ? "old lease confirmed" : "new lease", (unsigned long)(st.rx_bytes - rx0), st.rssi);
    last.valid = last.lease = true;
    last.nw = *nw;
    kmutex_lock(&lock);
    st.ip = lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(&nif)));
    st.netmask = lwip_ntohl(ip4_addr_get_u32(netif_ip4_netmask(&nif)));
    st.gateway = lwip_ntohl(ip4_addr_get_u32(netif_ip4_gw(&nif)));
    const ip_addr_t *d = dns_getserver(0);
    st.dns = d ? lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(d))) : 0;
    st.connected_ms = uptime_ms();
    kmutex_unlock(&lock);
    char ip[20], gw[20];
    wifi_format_ip(st.ip, ip, sizeof(ip));
    wifi_format_ip(st.gateway, gw, sizeof(gw));
    LOGI("connected to \"%s\": IP %s, router %s", nw->ssid, ip, gw);
    join_step = 40;
    return 0;
}

static bool find_in_scan(const char *ssid, struct wifi_network *out)
{
    kmutex_lock(&lock);
    for (int i = 0; i < nscan; i++)
        if (!strcmp(scan_res[i].ssid, ssid)) { *out = scan_res[i]; kmutex_unlock(&lock); return true; }
    kmutex_unlock(&lock);
    return false;
}

static bool scan_seen_ssid(const char *ssid)
{
    kmutex_lock(&lock);
    bool r = false;
    for (int i = 0; i < nscan && !r; i++) r = scan_seen[i] && !strcmp(scan_res[i].ssid, ssid);
    kmutex_unlock(&lock);
    return r;
}

static int connect_to(const char *ssid, const uint8_t *pmk, bool save, enum wifi_security sec_hint, char *err, size_t n)
{
    struct wifi_network nw;
    if (!find_in_scan(ssid, &nw)) {
        /* hidden network or not seen yet: directed probes */
        wl_set_scan(true);
        set_step("Looking for the network");
        scan_active = true;
        for (int ch = 1; ch <= 13 && !find_in_scan(ssid, &nw); ch++) { wl_set_channel(ch); send_probe(ch, ssid); pump(60); }
        scan_active = false;
        wl_set_scan(false);
        if (!find_in_scan(ssid, &nw)) {
            ksnprintf(err, n, "“%s” is not in range", ssid);
            set_state(WIFI_FAILED, err);
            return -1;
        }
    }
    if (nw.security == WSEC_WPA2 && !pmk) { ksnprintf(err, n, "“%s” needs a password", ssid); set_state(WIFI_FAILED, err); return -1; }
    (void)sec_hint;
    int r = join(&nw, pmk, err, n);
    if (r < 0) {
        LOGW("could not connect to \"%s\": %s", ssid, err);
        drop_link();
        set_state(WIFI_FAILED, err);
        return -1;
    }
    kmutex_lock(&lock);
    struct saved *s = find_saved(ssid);
    if (!s && save && nsaved < MAX_SAVED) s = &saved[nsaved++];
    if (s) {
        snprintf(s->ssid, sizeof(s->ssid), "%s", ssid);
        s->sec = nw.security;
        if (pmk) { memcpy(s->pmk, pmk, 32); s->has_pmk = true; }
        s->last = (uint32_t)time_wallclock();
        save_networks();
    }
    kmutex_unlock(&lock);
    autoscan_gap = 30000;
    set_state(WIFI_CONNECTED, NULL);
    return 0;
}

/* connect to the best saved network in range */
static void auto_connect(void)
{
    if (!nsaved) return;
    st.user_connect = false;
    do_scan_ex(false);
    bool tried = false;
    for (int i = 0; i < nscan; i++) {
        struct saved *s = find_saved(scan_res[i].ssid);
        if (!s || (scan_res[i].security != WSEC_OPEN && !s->has_pmk)) continue;
        char err[96];
        uint8_t pmk[32];
        memcpy(pmk, s->pmk, 32);
        tried = true;
        if (connect_to(s->ssid, s->has_pmk ? pmk : NULL, true, s->sec, err, sizeof(err)) == 0) return;
    }
    if (!tried && st.state == WIFI_SCANNING) set_state(WIFI_DISCONNECTED, NULL);
}

/* ------------------------------------------------------------ the task */

extern volatile bool wl_cancel;

/* The switch follows reality: if the radio cannot start, it goes back off
 * (with the reason in the status) instead of claiming Wi-Fi is on. */
static void switch_back_off(void)
{
    st.enabled = false;
    user_switch = false;
    char e[64];
    settings_set("wifi.enabled", "0", e, sizeof(e));     /* everyone's top bar updates */
}

static volatile bool suspending;

static void radio_on(void)
{
    if (wl_powered()) return;
    set_state(WIFI_STARTING, NULL);
    set_step("Starting the Wi-Fi chip");
    char err[96];
    if (wl_power_on(mymac, err, sizeof(err)) < 0) {
        bool cancelled = wl_cancel;
        wl_cancel = false;
        if (cancelled && suspending) { set_state(WIFI_OFF, NULL); return; }     /* the switch stays as it is */
        switch_back_off();
        if (cancelled) { set_state(WIFI_OFF, NULL); return; }
        set_state(WIFI_UNAVAILABLE, err);
        return;
    }
    kmutex_lock(&lock);
    memcpy(st.mac, mymac, 6);
    kmutex_unlock(&lock);
    set_state(WIFI_DISCONNECTED, NULL);
    next_autoscan = 0;
    autoscan_gap = 30000;
}

static void radio_off_ex(enum wifi_state final, bool keep_lease)
{
    if (wl_powered()) {
        if (st.state == WIFI_CONNECTED) {               /* tell the AP we leave */
            uint8_t f[32];
            size_t n = mgmt_hdr(f, 0xC0, bss.bssid, bss.bssid);
            f[n++] = 3; f[n++] = 0;
            wl_tx(f, n, WL_TX_MGMT, 0);
            pump(20);
        }
        drop_link_ex(keep_lease && st.state == WIFI_CONNECTED && last.lease);
        wl_power_off();
    }
    kmutex_lock(&lock);
    st.ssid[0] = 0;
    kmutex_unlock(&lock);
    set_state(final, NULL);
}
static void radio_off(enum wifi_state final) { radio_off_ex(final, false); }

/* Waking up: the network we were on, on its own channel, before a full scan. */
static bool quick_rejoin(void)
{
    if (!last.valid || !nsaved) return false;
    struct saved *sv = find_saved(last.nw.ssid);
    if (!sv || (last.nw.security != WSEC_OPEN && !sv->has_pmk)) return false;
    uint32_t t0 = uptime_ms();
    set_state(WIFI_CONNECTING, NULL);
    set_step("Looking for the network");
    kmutex_lock(&lock);
    memset(scan_seen, 0, sizeof(scan_seen));
    scan_active = true;
    kmutex_unlock(&lock);
    wl_set_scan(true);
    wl_set_channel(last.nw.channel);
    struct wifi_network nw;
    bool found = false;
    for (int t = 0; t < 3 && !found; t++) {
        send_probe(last.nw.channel, last.nw.ssid);
        for (int w = 0; w < 8 && !found; w++) { pump(15); found = find_in_scan(last.nw.ssid, &nw) && scan_seen_ssid(last.nw.ssid); }
    }
    kmutex_lock(&lock);
    scan_active = false;
    kmutex_unlock(&lock);
    wl_set_scan(false);
    if (!found) {
        LOGI("quick rejoin: \"%s\" not heard on channel %d in %lu ms; scanning all channels", last.nw.ssid, last.nw.channel,
             (unsigned long)(uptime_ms() - t0));
        return false;
    }
    LOGI("quick rejoin: \"%s\" answered on channel %d in %lu ms", nw.ssid, nw.channel, (unsigned long)(uptime_ms() - t0));
    char err[96];
    uint8_t pmk[32];
    memcpy(pmk, sv->pmk, 32);
    st.user_connect = false;
    return connect_to(sv->ssid, sv->has_pmk ? pmk : NULL, true, sv->sec, err, sizeof(err)) == 0;
}

static void wifi_task(void *arg)
{
    (void)arg;
    for (;;) {
        struct cmd c;
        bool idle = !wl_powered();
        if (xQueueReceive(cmdq, &c, idle ? portMAX_DELAY : 0) == pdTRUE) {
            char err[96] = "";
            switch (c.type) {
            case C_ON: radio_on(); if (wl_powered()) auto_connect(); break;
            case C_OFF: radio_off(WIFI_OFF); break;
            case C_SUSPEND: wl_cancel = false; radio_off_ex(WIFI_OFF, true); break;
            case C_RESUME:
                if (st.enabled) {
                    uint32_t t0 = uptime_ms();
                    radio_on();
                    if (wl_powered() && !quick_rejoin()) auto_connect();
                    if (st.state == WIFI_CONNECTED) LOGI("connected again %lu ms after waking", (unsigned long)(uptime_ms() - t0));
                }
                break;
            case C_SCAN: if (wl_powered()) do_scan(); else set_scanning(false); break;
            case C_DISCONNECT: drop_link(); kmutex_lock(&lock); st.ssid[0] = 0; kmutex_unlock(&lock);
                set_state(WIFI_DISCONNECTED, NULL); next_autoscan = uptime_ms() + 600000; break;
            case C_CONNECT:
                st.user_connect = true;
                if (!wl_powered()) radio_on();
                if (wl_powered()) {
                    if (!find_in_scan(c.ssid, &(struct wifi_network){ 0 })) do_scan();
                    connect_to(c.ssid, c.has_pmk ? c.pmk : NULL, c.save, c.sec, err, sizeof(err));
                }
                connect_done = c.seq;
                break;
            }
            continue;
        }
        if (!wl_powered()) continue;
        pump(200);
        uint32_t now = uptime_ms();
        static uint32_t next_dm;
        if ((int32_t)(now - next_dm) >= 0) {                 /* ODM_DMWatchdog, every 2 s */
            wl_dm_watchdog(st.state == WIFI_CONNECTED, st.rssi);
            next_dm = now + 2000;
        }
        if (st.state == WIFI_CONNECTED && (now - bss.last_beacon > BEACON_LOSS_MS || join_step < 0)) {
            LOGW("lost the connection to \"%s\" (%s)", st.ssid, join_step < 0 ? "disconnected by the AP" : "no beacons");
            drop_link();
            set_state(WIFI_DISCONNECTED, "The connection was lost");
            next_autoscan = now + 2000;
            autoscan_gap = 30000;
        }
        if ((st.state == WIFI_DISCONNECTED || st.state == WIFI_FAILED) && nsaved && (int32_t)(now - next_autoscan) >= 0) {
            auto_connect();
            if (st.state != WIFI_CONNECTED) {
                next_autoscan = uptime_ms() + autoscan_gap;
                autoscan_gap = MIN(autoscan_gap * 2, 300000u);
                kmutex_lock(&lock);
                st.auto_retry = true;
                st.retry_ms = next_autoscan;
                kmutex_unlock(&lock);
                announce("state");
            }
        }
    }
}

/* ------------------------------------------------------------ API */

static void post(const struct cmd *c)
{
    if (!cmdq || xQueueSend(cmdq, c, pdMS_TO_TICKS(100)) != pdTRUE) LOGW("command queue full");
}

void wifi_init(void)
{
    kmutex_init(&lock);
    st.state = WIFI_OFF;
    st.hardware = hw_present;
    load_networks();
    tcpip_init(NULL, NULL);
    cmdq = xQueueCreate(8, sizeof(struct cmd));
    if (xTaskCreate(wifi_task, "wifi", 4096, NULL, tskIDLE_PRIORITY + 3, &task) != pdPASS) {
        LOGE("cannot start the Wi-Fi task");
        st.state = WIFI_UNAVAILABLE;
        return;
    }
    ftp_init();
    st.enabled = config_get_bool("wifi.enabled", false);
    user_switch = st.enabled;
    LOGI("Wi-Fi manager ready, switch %s", st.enabled ? "on" : "off");
    if (st.enabled) post(&(struct cmd){ .type = C_ON });
}

/* Switched on by the system for a background job (an update check), not by
 * the user: the setting wifi.enabled stays off, FTP does not start, and
 * wifi_background_off() switches it off again. If the user switches Wi-Fi
 * on meanwhile, it is theirs. */
static volatile bool bg_on;

int wifi_background_on(void)
{
    if (!cmdq || st.enabled || !hw_present) return -1;
    bg_on = true;
    st.enabled = true;
    st.hardware = true;
    xQueueReset(cmdq);
    post(&(struct cmd){ .type = C_ON });
    LOGI("on for a background job (the Wi-Fi switch stays off)");
    announce("state");
    return 0;
}

void wifi_background_off(void)
{
    if (!bg_on) return;
    bg_on = false;
    if (!st.enabled || config_get_bool("wifi.enabled", false)) return;
    st.enabled = false;
    if (st.state == WIFI_STARTING) wl_cancel = true;
    xQueueReset(cmdq);
    post(&(struct cmd){ .type = C_OFF });
    LOGI("background job done: off again");
    announce("state");
}

bool wifi_background(void) { return bg_on; }

int wifi_set_enabled(bool on)
{
    if (bg_on) {                                             /* the user takes over the radio */
        bg_on = false;
        if (on && st.enabled) { user_switch = true; ftp_wifi_switched(true); announce("state"); return 0; }
    }
    /* Settings are applied at boot before wifi_init() has run: only remember
     * the switch (wifi_init reads wifi.enabled itself). 0.4.2 reset the
     * not-yet-created command queue here: assertion failure, kernel panic on
     * every boot with Wi-Fi left on. */
    if (!cmdq) { st.enabled = on; user_switch = on; return 0; }
    if (on == st.enabled && !(on && st.state == WIFI_UNAVAILABLE)) return 0;
    if (on && st.state == WIFI_STARTING) return 0;           /* already on its way */
    st.enabled = on;
    user_switch = on;
    if (on) { hw_present = true; st.hardware = true; }
    if (!on && st.state == WIFI_STARTING) wl_cancel = true;  /* stop the power-on in progress */
    xQueueReset(cmdq);                                       /* only the latest switch position counts */
    post(&(struct cmd){ .type = on ? C_ON : C_OFF });
    ftp_wifi_switched(on);
    announce("state");
    return 0;
}

void wifi_status(struct wifi_status *out)
{
    kmutex_lock(&lock);
    *out = st;
    kmutex_unlock(&lock);
}

int wifi_scan(void)
{
    if (!st.enabled) return -1;
    if (st.scanning) return 0;                     /* one is queued or running */
    set_scanning(true);                            /* the UI says "Looking…" at once */
    post(&(struct cmd){ .type = C_SCAN });
    return 0;
}

int wifi_networks(struct wifi_network *out, int max)
{
    kmutex_lock(&lock);
    int n = MIN(nscan, max);
    for (int i = 0; i < n; i++) {
        out[i] = scan_res[i];
        out[i].saved = find_saved(out[i].ssid) != NULL;
        out[i].connected = st.state == WIFI_CONNECTED && !strcmp(st.ssid, out[i].ssid);
    }
    kmutex_unlock(&lock);
    return n;
}

static int post_connect(const char *ssid, const char *psk, bool save, char *err, size_t n, uint32_t *seq)
{
    if (!ssid || !*ssid || strlen(ssid) > 32) { ksnprintf(err, n, "Invalid network name"); return -1; }
    if (!st.enabled) wifi_set_enabled(true);
    struct cmd c = { .type = C_CONNECT, .save = save, .seq = ++connect_seq };
    snprintf(c.ssid, sizeof(c.ssid), "%s", ssid);
    struct saved *s = find_saved(ssid);
    if (psk && *psk) {
        size_t pl = strlen(psk);
        if (pl < 8 || pl > 63) { ksnprintf(err, n, "The password must have 8 to 63 characters"); return -1; }
        uint64_t t0 = uptime_us();
        runtime_keepalive();
        wpa_pbkdf2(psk, (const uint8_t *)ssid, strlen(ssid), c.pmk);       /* ~1 s: done here, not in the radio task */
        c.has_pmk = true;
        LOGI("key for \"%s\" derived in %lu ms", ssid, (unsigned long)((uptime_us() - t0) / 1000));
    } else if (s && s->has_pmk) {
        memcpy(c.pmk, s->pmk, 32);
        c.has_pmk = true;
    }
    /* the UI shows the attempt at once, before the radio task picks it up */
    kmutex_lock(&lock);
    if (st.state != WIFI_CONNECTED || strcmp(st.ssid, ssid)) {
        snprintf(st.ssid, sizeof(st.ssid), "%s", ssid);
        ksnprintf(st.step, sizeof(st.step), "Starting");
        st.error[0] = 0;
        st.auto_retry = false;
        st.user_connect = true;
    }
    kmutex_unlock(&lock);
    post(&c);
    announce("state");
    *seq = c.seq;
    return 0;
}

int wifi_join(const char *ssid, const char *psk, bool save, char *err, size_t n)
{
    uint32_t seq;
    return post_connect(ssid, psk, save, err, n, &seq);
}

int wifi_connect(const char *ssid, const char *psk, bool save, char *err, size_t n)
{
    struct cmd c;
    if (post_connect(ssid, psk, save, err, n, &c.seq) < 0) return -1;
    /* wait for the outcome (the UI shows "Connecting…" meanwhile) */
    uint32_t t0 = uptime_ms();
    vTaskDelay(pdMS_TO_TICKS(300));
    while (uptime_ms() - t0 < 45000 && (int32_t)(connect_done - c.seq) < 0) {
        runtime_keepalive();                       /* the calling app is waiting, not hung */
        if (st.state == WIFI_UNAVAILABLE || st.state == WIFI_OFF) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (st.state == WIFI_CONNECTED && !strcmp(st.ssid, ssid)) return 0;
    ksnprintf(err, n, "%s", st.error[0] ? st.error : "Could not connect");
    return -1;
}

int wifi_disconnect(void) { post(&(struct cmd){ .type = C_DISCONNECT }); return 0; }

/* Deep sleep: the module must really be off, whoever switched it on. Until
 * 0.11 this looked at st.enabled only: a background update check (the Wi-Fi
 * switch stays off) interrupted by the cover left the radio powered for the
 * whole sleep, and a busy radio task (a scan takes seconds) was given 1 s.
 * True = the module has no power. */
bool wifi_suspend(void)
{
    if (!wl_powered() && !wl_module_on()) return true;
    uint32_t t0 = uptime_ms();
    suspending = true;
    if (st.state == WIFI_STARTING) wl_cancel = true;
    if (cmdq) {
        xQueueReset(cmdq);
        post(&(struct cmd){ .type = C_SUSPEND });
        while (wl_module_on() && uptime_ms() - t0 < 4000) vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (wl_module_on()) {
        LOGW("the radio is still busy (%s) after %lu ms: switching the module off now", wifi_state_name(st.state),
             (unsigned long)(uptime_ms() - t0));
        wl_power_off();
    }
    suspending = false;
    return !wl_module_on();
}
void wifi_resume(void) { if (st.enabled) post(&(struct cmd){ .type = C_RESUME }); }
