/*
 * gxsim: simulated Wi-Fi, FTP server, USB connection and battery learning,
 * so the network and battery screens can be tried on a PC.
 *
 * Networks: "Home Network" (WPA2, password "password1"), "Cafe Guest" (open),
 * "Neighbour 5G" (WPA2), "Office" (WPA2). Connecting takes effect at once.
 * Environment: GXSIM_WIFI=off simulates missing hardware.
 */
#include <glyphex/kernel.h>
#include <glyphex/wifi.h>
#include <glyphex/ftp.h>
#include <glyphex/usbms.h>
#include <glyphex/powermon.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/runtime.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct wifi_status st;
static char saved[8][33];
static int nsaved;
static void (*listeners[4])(const char *);

static const struct { const char *ssid; int rssi, ch; enum wifi_security sec; const char *pw; } air[] = {
    { "Home Network", -48, 6, WSEC_WPA2, "password1" },
    { "Cafe Guest", -67, 1, WSEC_OPEN, NULL },
    { "Neighbour 5G", -79, 11, WSEC_WPA2, "x" },
    { "Office", -84, 3, WSEC_WPA2, "x" },
};

static void announce(const char *what)
{
    for (int i = 0; i < 4; i++) if (listeners[i]) listeners[i](what);
    struct gx_event ev = { .type = GXE_WIFI, .time = uptime_ms() };
    snprintf(ev.key, sizeof(ev.key), "%s", what);
    session_broadcast(&ev);
}

void wifi_listen(void (*fn)(const char *)) { for (int i = 0; i < 4; i++) if (!listeners[i]) { listeners[i] = fn; return; } }

void wifi_init(void)
{
    st.hardware = !getenv("GXSIM_WIFI") || strcmp(getenv("GXSIM_WIFI"), "off");
    uint8_t mac[6] = { 0x48, 0x8a, 0xd2, 0x12, 0x34, 0x56 };
    memcpy(st.mac, mac, 6);
    st.state = st.hardware ? WIFI_OFF : WIFI_UNAVAILABLE;
    if (!st.hardware) snprintf(st.error, sizeof(st.error), "no Wi-Fi hardware found (simulated)");
    const char *s = config_get("wifi.sim_saved", "");
    if (*s) { snprintf(saved[0], 33, "%s", s); nsaved = 1; }
    if (config_get_bool("wifi.enabled", false)) wifi_set_enabled(true);
}

static int sig(int rssi) { int s = (rssi + 90) * 100 / 50; return s < 0 ? 0 : s > 100 ? 100 : s; }

static void go_connected(int i)
{
    st.state = WIFI_CONNECTED;
    snprintf(st.ssid, sizeof(st.ssid), "%s", air[i].ssid);
    st.rssi = air[i].rssi; st.signal = sig(air[i].rssi); st.channel = air[i].ch;
    st.ip = 0xC0A8B217; st.netmask = 0xFFFFFF00; st.gateway = 0xC0A8B201; st.dns = 0xC0A8B201;
    st.connected_ms = uptime_ms();
    st.error[0] = 0;
    ftp_policy_update();
}

int wifi_set_enabled(bool on)
{
    if (!st.hardware) return -1;
    if (on == st.enabled) return 0;
    st.enabled = on;
    if (!on) { st.state = WIFI_OFF; st.ssid[0] = 0; st.ip = 0; ftp_wifi_switched(false); announce("state"); return 0; }
    st.state = WIFI_DISCONNECTED;
    for (int k = 0; k < nsaved; k++)
        for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]); i++)
            if (!strcmp(saved[k], air[i].ssid)) go_connected((int)i);
    ftp_wifi_switched(true);
    announce("state");
    return 0;
}

void wifi_status(struct wifi_status *s) { *s = st; s->enabled = st.enabled; }
int wifi_scan(void) { if (!st.enabled) return -1; announce("scan"); return 0; }

int wifi_networks(struct wifi_network *out, int max)
{
    if (!st.enabled) return 0;
    int n = 0;
    for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]) && n < max; i++) {
        struct wifi_network *w = &out[n++];
        memset(w, 0, sizeof(*w));
        snprintf(w->ssid, sizeof(w->ssid), "%s", air[i].ssid);
        w->rssi = air[i].rssi; w->signal = sig(air[i].rssi); w->channel = air[i].ch; w->security = air[i].sec;
        w->bssid[0] = 0x10; w->bssid[5] = (uint8_t)i;
        w->saved = wifi_is_saved(w->ssid);
        w->connected = st.state == WIFI_CONNECTED && !strcmp(st.ssid, w->ssid);
    }
    return n;
}

int wifi_connect(const char *ssid, const char *psk, bool save, char *err, size_t n)
{
    for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]); i++) {
        if (strcmp(air[i].ssid, ssid)) continue;
        if (air[i].sec != WSEC_OPEN && !wifi_is_saved(ssid) && (!psk || strcmp(psk, air[i].pw))) {
            st.state = WIFI_FAILED;
            snprintf(st.error, sizeof(st.error), "wrong password for %s", ssid);
            snprintf(err, n, "Wrong password");
            announce("state");
            return -1;
        }
        go_connected((int)i);
        if (save && !wifi_is_saved(ssid) && nsaved < 8) {
            snprintf(saved[nsaved++], 33, "%s", ssid);
            config_set("wifi.sim_saved", ssid);
        }
        announce("state");
        return 0;
    }
    snprintf(err, n, "%s is out of range", ssid);
    return -1;
}

int wifi_disconnect(void) { st.state = WIFI_DISCONNECTED; st.ssid[0] = 0; st.ip = 0; announce("state"); return 0; }
int wifi_forget(const char *ssid)
{
    for (int i = 0; i < nsaved; i++)
        if (!strcmp(saved[i], ssid)) {
            memmove(saved[i], saved[i + 1], (size_t)(nsaved - i - 1) * 33);
            nsaved--;
            if (!strcmp(st.ssid, ssid)) wifi_disconnect();
            return 0;
        }
    return -1;
}
int wifi_saved_count(void) { return nsaved; }
const char *wifi_saved_ssid(int i) { return i >= 0 && i < nsaved ? saved[i] : ""; }
bool wifi_is_saved(const char *ssid) { for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i], ssid)) return true; return false; }
const char *wifi_state_name(enum wifi_state s)
{
    static const char *const n[] = { "unavailable", "off", "starting", "disconnected", "scanning", "connecting",
                                     "connected", "failed" };
    return n[s];
}
const char *wifi_security_name(enum wifi_security s)
{
    static const char *const n[] = { "open", "WEP", "WPA", "WPA2", "WPA3", "unknown" };
    return n[s];
}
void wifi_format_ip(uint32_t ip, char *b, int n)
{
    snprintf(b, (size_t)n, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
void wifi_suspend(void) {}
void wifi_resume(void) {}

/* ---- FTP (policy only) */
static bool ftp_on;
void ftp_init(void) {}
void ftp_wifi_switched(bool on)
{
    const char *m = config_get("ftp.mode", "follow");
    if (!strcmp(m, "follow")) config_set("ftp.enabled", on ? "1" : "0");
    else if (!strcmp(m, "stay_off") && !on) config_set("ftp.enabled", "0");
    ftp_policy_update();
}
void ftp_policy_update(void)
{
    const char *m = config_get("ftp.mode", "follow");
    bool want = strcmp(m, "never") && (config_get_bool("ftp.enabled", true) || !strcmp(m, "always"));
    ftp_on = want && st.state == WIFI_CONNECTED;
}
bool ftp_running(void) { return ftp_on; }
int ftp_clients(void) { return 0; }
unsigned long ftp_files_sent(void) { return 0; }
unsigned long ftp_files_received(void) { return 0; }

/* ---- USB */
void usbms_init(void) {}
enum usb_conn usbms_state(void) { return USBC_NONE; }
const char *usbms_state_name(enum usb_conn s) { static const char *const n[] = { "none", "power", "computer", "shared" }; return n[s]; }
int usbms_share(void) { return -1; }
int usbms_decline(void) { return 0; }
void usbms_poll(void) {}
void usbms_listen(void (*fn)(const char *)) { (void)fn; }

/* ---- battery learning: GXSIM_LEARNED=1 pretends the learning is done */
void powermon_stats(struct battery_stats *bs)
{
    bool done = getenv("GXSIM_LEARNED") != NULL;
    *bs = (struct battery_stats){ .design_mah = 1500, .capacity_mah = done ? 1385 : -1, .health = done ? 92 : -1,
        .health_progress = done ? 100 : 35, .awake_mw = done ? 310 : -1, .asleep_mw = done ? 3 : -1,
        .minutes_left = done ? 712 : -1, .learn_progress = done ? 100 : 60, .standby_days = done ? 38 : -1,
        .charge_minutes = -1, .cycles_x10 = 127, .drain_pct_per_hour_x10 = done ? 81 : -1, .ready = done };
}
void powermon_sleep_begin(void) {}
void powermon_poke(void) {}
void powermon_sleep_end(uint32_t ms) { (void)ms; }
void powermon_live(struct pm_live *l)
{
    static int k;
    memset(l, 0, sizeof(*l));
    l->cpu_busy_pm = 40 + (k++ * 37) % 120;
    l->irq_per_s = 12;
    const char *names[] = { "lua:sysmon", "display", "touch", "wifi", "klogd", "powermon" };
    l->ntasks = 6;
    for (int i = 0; i < 6; i++) { snprintf(l->task[i].name, 16, "%s", names[i]); l->task[i].pm = (6 - i) * 7 + k % 5; l->task[i].stack_free = 900; }
}
