/*
 * gxsim: simulated Wi-Fi, FTP server, USB connection and battery learning,
 * so the network and battery screens can be tried on a PC.
 *
 * Networks: "Home Network" (WPA2, password "password1"), "Cafe Guest" (open),
 * "Neighbour 5G" (WPA2), "Office" (WPA2). Switching on, scanning and
 * connecting go through the same states and steps as on the device, in
 * simulated time (about 2 s each), so the "Looking…" / "Connecting…" screens
 * can be captured with `wait`.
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

/* simulated time line: one pending step */
enum { SIM_NONE, SIM_START, SIM_SCAN, SIM_JOIN };
static int sim_op, sim_phase, sim_net = -1;
static uint32_t sim_due;
static bool sim_pw_ok, sim_save;
static void go_connected(int i);
static int sim_now(void) { return (int)uptime_ms(); }
static void sim_at(int op, int phase, uint32_t in_ms) { sim_op = op; sim_phase = phase; sim_due = uptime_ms() + in_ms; }
uint32_t net_sim_next_due(void) { return sim_op ? (sim_due ? sim_due : 1) : 0; }
static void autoconnect_or_idle(void);

void net_sim_tick(uint32_t now)
{
    (void)now; (void)sim_now;
    if (!sim_op) return;
    int op = sim_op, ph = sim_phase;
    sim_op = SIM_NONE;
    if (op == SIM_START) {
        st.state = WIFI_SCANNING; st.step[0] = 0; st.scanning = true; announce("state");
        sim_at(SIM_SCAN, 1, 1800);
    } else if (op == SIM_SCAN) {
        st.scanning = false;
        announce("scan");
        if (ph == 1) autoconnect_or_idle();
        else if (st.state == WIFI_SCANNING) { st.state = WIFI_DISCONNECTED; announce("state"); }
    } else if (op == SIM_JOIN) {
        static const char *const steps[] = { "Contacting the router", "Joining the network", "Checking the password",
                                             "Getting an address from the router" };
        if (ph < 4) {
            if (ph == 3 && !sim_pw_ok) {
                st.state = WIFI_FAILED; st.step[0] = 0;
                snprintf(st.error, sizeof(st.error), "The password was not accepted (check it and try again)");
                if (!st.user_connect) { st.auto_retry = true; st.retry_ms = uptime_ms() + 30000; }
                announce("state");
                return;
            }
            snprintf(st.step, sizeof(st.step), "%s", steps[ph]);
            announce("state");
            sim_at(SIM_JOIN, ph + 1, ph == 3 ? 1500 : 500);
        } else {
            go_connected(sim_net);
            if (sim_save && !wifi_is_saved(st.ssid) && nsaved < 8) {
                snprintf(saved[nsaved++], 33, "%s", st.ssid);
                config_set("wifi.sim_saved", st.ssid);
            }
            st.step[0] = 0;
            announce("state");
        }
    }
}

static void begin_join(int i, bool pw_ok, bool save, bool user)
{
    sim_net = i; sim_pw_ok = pw_ok; sim_save = save;
    st.state = WIFI_CONNECTING; st.user_connect = user; st.auto_retry = false; st.error[0] = 0;
    snprintf(st.ssid, sizeof(st.ssid), "%s", air[i].ssid);
    snprintf(st.step, sizeof(st.step), "Starting");
    announce("state");
    sim_at(SIM_JOIN, 0, 300);
}

static void autoconnect_or_idle(void)
{
    for (int k = 0; k < nsaved; k++)
        for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]); i++)
            if (!strcmp(saved[k], air[i].ssid)) { begin_join((int)i, true, false, false); return; }
    st.state = WIFI_DISCONNECTED;
    announce("state");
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
    if (!on) { st.state = WIFI_OFF; st.ssid[0] = 0; st.ip = 0; st.step[0] = 0; st.scanning = false; sim_op = 0;
               ftp_wifi_switched(false); announce("state"); return 0; }
    st.state = WIFI_STARTING;
    snprintf(st.step, sizeof(st.step), "Starting the Wi-Fi chip");
    sim_at(SIM_START, 0, getenv("GXSIM_WIFI_INSTANT") ? 0 : 800);
    if (getenv("GXSIM_WIFI_INSTANT")) {                 /* old behaviour for scripts that need it */
        sim_op = 0; st.state = WIFI_DISCONNECTED; st.step[0] = 0;
        for (int k = 0; k < nsaved; k++)
            for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]); i++)
                if (!strcmp(saved[k], air[i].ssid)) go_connected((int)i);
    }
    ftp_wifi_switched(true);
    announce("state");
    return 0;
}

void wifi_status(struct wifi_status *s) { *s = st; s->enabled = st.enabled; }
int wifi_scan(void)
{
    if (!st.enabled) return -1;
    if (st.scanning || sim_op) return 0;
    st.scanning = true;
    if (st.state == WIFI_DISCONNECTED || st.state == WIFI_FAILED) st.state = WIFI_SCANNING;
    announce("state");
    sim_at(SIM_SCAN, 0, 1800);
    return 0;
}

int wifi_networks(struct wifi_network *out, int max)
{
    if (!st.enabled || st.state == WIFI_STARTING || (st.state == WIFI_SCANNING && sim_phase == 1)) return 0;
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

int wifi_join(const char *ssid, const char *psk, bool save, char *err, size_t n)
{
    for (unsigned i = 0; i < sizeof(air) / sizeof(air[0]); i++) {
        if (strcmp(air[i].ssid, ssid)) continue;
        bool ok = air[i].sec == WSEC_OPEN || wifi_is_saved(ssid) || (psk && !strcmp(psk, air[i].pw));
        if (!st.enabled) { st.enabled = true; config_set("wifi.enabled", "1"); }
        begin_join((int)i, ok, save, true);
        return 0;
    }
    snprintf(err, n, "“%s” is not in range", ssid);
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
bool wifi_suspend(void) { return true; }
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
    for (int i = 0; i < 6; i++) { snprintf(l->task[i].name, 16, "%s", names[i]); l->task[i].pm = (6 - i) * 7 + k % 5; l->task[i].stack_free = 900; l->task[i].prio = 3; l->task[i].cpu_s = (uint32_t)(60 - i * 9); }
    l->task[0].owner = "org.glyphex.sysmon";
}

/* background Wi-Fi for update checks: not simulated */
int wifi_background_on(void) { return -1; }
void wifi_background_off(void) {}
bool wifi_background(void) { return false; }


/* ---- VPN: connects after a moment, like the device */
#include <glyphex/vpn.h>
static struct vpn_status vs;
static char tunnels[8][48] = { "Example VPN" };
static int ntunnels = 1;
const char *vpn_state_name(enum vpn_state s) { static const char *const n[] = { "off", "connecting", "connected", "failed" }; return n[s]; }
void vpn_get(struct vpn_status *o) { *o = vs; }
int vpn_list(char names[][48], int max) { int n = ntunnels < max ? ntunnels : max; memcpy(names, tunnels, (size_t)n * 48); return n; }
int vpn_import(const char *name, const char *text, size_t len, char *err, size_t n)
{
    (void)len;
    if (!strstr(text, "PrivateKey")) { ksnprintf(err, n, "This is not a WireGuard file: it has no PrivateKey."); return -1; }
    ksnprintf(tunnels[ntunnels++], 48, "%s", name);
    return 0;
}
int vpn_remove(const char *name) { for (int i = 0; i < ntunnels; i++) if (!strcmp(tunnels[i], name)) { memmove(tunnels[i], tunnels[i + 1], (size_t)(ntunnels - i - 1) * 48); ntunnels--; } return 0; }
int vpn_connect(char *err, size_t n) { (void)err; (void)n; vs.state = VPN_UP; vs.ip = 0x0A420002; ksnprintf(vs.config, 48, "%s", config_get("vpn.config", "")); ksnprintf(vs.endpoint, 64, "vpn.example.org:51820"); return 0; }
void vpn_disconnect(void) { vs.state = VPN_OFF; }
bool vpn_wanted_for(const char *id) { return strstr(config_get("vpn.apps", ""), id) != NULL; }
int vpn_users(struct vpn_user *o, int max)
{
    if (vs.state != VPN_UP || max < 2) return 0;
    memset(o, 0, 2 * sizeof(*o));
    ksnprintf(o[0].id, sizeof(o[0].id), "org.glyphex.browser"); o[0].tunnel = 14;
    ksnprintf(o[1].id, sizeof(o[1].id), "system"); o[1].direct = 3;
    return 2;
}

#include <time.h>
/* ---- battery usage and processes (0.14): plausible numbers for screenshots */
#include <glyphex/energy.h>
#include <glyphex/runtime.h>
const char *energy_part_name(enum energy_part p) { static const char *const n[] = { "screen", "light", "wifi", "cpu", "touch", "led", "sleep", "base" }; return (unsigned)p < EP_COUNT ? n[p] : "?"; }
void energy_reset(void) {}
int energy_report(struct energy_report *r)
{
    memset(r, 0, sizeof(*r));
    r->since = (uint32_t)time(NULL) - 2 * 86400; r->since_percent = 100;
    r->on_battery_s = 6 * 3600 + 1200; r->asleep_s = 41 * 3600;
    static const struct { const char *id; uint32_t mwh, cpu, scr, net, cpus, front; } w[] = {
        { "org.glyphex.lectern", 1480, 210, 1270, 0, 640, 14200 }, { "sys.light", 1210, 0, 0, 0, 0, 0 },
        { "sys.base", 930, 0, 0, 0, 0, 0 }, { "org.glyphex.browser", 610, 260, 230, 120, 580, 1900 },
        { "sys.wifi_idle", 520, 0, 0, 520, 0, 0 }, { "sys.sleep", 470, 0, 0, 0, 0, 0 },
        { "org.glyphex.matrix", 310, 120, 60, 130, 300, 700 }, { "org.glyphex.atrium", 280, 90, 190, 0, 220, 2300 },
        { "sys.kernel", 160, 160, 0, 0, 410, 0 }, { "sys.network", 90, 30, 0, 60, 70, 0 }, { "sys.touch", 70, 0, 0, 0, 0, 0 } };
    uint64_t parts[EP_COUNT] = { 1750000, 1210000, 830000, 880000, 70000, 0, 470000, 930000 };
    for (unsigned i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        struct energy_who *o = &r->who[r->nwho++];
        snprintf(o->id, sizeof(o->id), "%s", w[i].id);
        o->uwh = w[i].mwh * 1000ull; o->cpu_uwh = w[i].cpu * 1000ull; o->screen_uwh = w[i].scr * 1000ull; o->net_uwh = w[i].net * 1000ull;
        o->cpu_ms = w[i].cpus * 1000; o->front_s = w[i].front; o->conns = w[i].net ? 40 : 0;
        r->total_uwh += o->uwh;
    }
    memcpy(r->part, parts, sizeof(parts));
    uint32_t h0 = (uint32_t)(time(NULL) / 3600);
    for (int i = 0; i < 24; i++) {
        r->hours[i].hour = h0 - 23 + (uint32_t)i;
        int k = (i * 7 + 3) % 11;
        r->hours[i].uwh = (i > 14 && i < 22) ? (uint32_t)(250000 + k * 30000) : (uint32_t)(12000 + k * 900);
        r->hours[i].part_mwh[EP_SCREEN] = (uint16_t)(r->hours[i].uwh / 3000);
        r->hours[i].part_mwh[EP_LIGHT] = (uint16_t)(r->hours[i].uwh / 4000);
    }
    r->nhours = 24;
    return 0;
}
int runtime_list(struct runtime_proc *out, int max)
{
    static const struct { const char *id, *name; int where; bool home, sys, bg; } p[] = {
        { "org.glyphex.atrium", "Atrium", RP_FRONT, true, true, false }, { "org.glyphex.matrix", "Matrix", RP_BACKGROUND, false, false, true },
        { "org.glyphex.kdeconnect", "KDE Connect", RP_BACKGROUND, false, false, true } };
    int n = 0;
    for (unsigned i = 0; i < 3 && n < max; i++, n++) {
        memset(&out[n], 0, sizeof(out[n]));
        snprintf(out[n].id, sizeof(out[n].id), "%s", p[i].id); snprintf(out[n].name, sizeof(out[n].name), "%s", p[i].name);
        out[n].where = p[i].where; out[n].home = p[i].home; out[n].system = p[i].sys; out[n].autostart = p[i].bg;
        out[n].mem = 900000 + i * 700000; out[n].mem_peak = out[n].mem * 3 / 2; out[n].cpu_us = 12000000ull * (i + 1); out[n].events = 300;
    }
    return n;
}
int runtime_stop(const char *id, const char *why) { (void)id; (void)why; return 0; }
bool runtime_start_background(const char *id) { (void)id; return true; }
