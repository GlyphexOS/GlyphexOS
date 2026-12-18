/*
 * GlyphexOS - system settings registry (see include/glyphex/settings.h).
 *
 * To add a setting: add a row to the table below (and, if it needs to do
 * something when changed, an apply function). Every home manager shows it
 * automatically.
 */
#define LOG_TAG "settings"
#include <glyphex/settings.h>
#include <glyphex/storage.h>
#include <glyphex/users.h>
#include <glyphex/i18n.h>
#include <glyphex/vpn.h>
#include <glyphex/update.h>
#include <glyphex/config.h>
#include <glyphex/frontlight.h>
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/power.h>
#include <glyphex/powermon.h>
#include <glyphex/energy.h>
#include <glyphex/runtime.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/paths.h>
#include <glyphex/soc.h>
#include <glyphex/vfs.h>
#include <glyphex/time.h>
#include <glyphex/timezone.h>
#include <glyphex/reading.h>
#include <glyphex/doc.h>
#include <glyphex/ttf.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/notify.h>
#include <glyphex/clipboard.h>
#include <glyphex/kernel.h>
#include <glyphex/wifi.h>
#include <glyphex/ftp.h>
#include <glyphex/usbms.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

extern size_t heap_used(void);
extern size_t heap_total(void);

static struct settings_hooks hooks;
static void (*listeners[8])(const char *key, const char *value);

void settings_set_hooks(const struct settings_hooks *h) { hooks = *h; }

void settings_listen(void (*fn)(const char *, const char *))
{
    for (unsigned i = 0; i < ARRAY_SIZE(listeners); i++)
        if (!listeners[i]) { listeners[i] = fn; return; }
}

/* ------------------------------------------------------------ front light */

static int cur_brightness = -1, cur_warmth = -1;

int light_set_percent(int b, int w)
{
    b = CLAMP(b, 0, 100);
    w = CLAMP(w, 0, 100);
    cur_brightness = b;
    cur_warmth = w;
    /* Stock behaviour: the percentage and colour are looked up in the
     * factory calibration tables (drivers/frontlight/fl_curve.c), so every
     * colour has the same perceived brightness and 1 % is very dim. */
    return frontlight_present() ? frontlight_set_level(b, w) : -1;
}

void light_get_percent(int *b, int *w)
{
    *b = cur_brightness < 0 ? 0 : cur_brightness;
    *w = cur_warmth < 0 ? 0 : cur_warmth;
}

static void apply_light(const char *v)
{
    (void)v;
    bool on = config_get_bool("light.on", false);
    int b = config_get_int("light.brightness", 30), w = config_get_int("light.warmth", 30);
    light_set_percent(on ? b : 0, w);
    cur_brightness = b;                 /* remember the level even when off */
}

void light_restore(void) { apply_light(NULL); }

/* ------------------------------------------------------------ apply hooks */

static void apply_refresh(const char *v) { (void)v; if (epdc_ready()) fb_load_policy_config(); }
static void apply_charge_limit(const char *v) { (void)v; powermon_poke(); }
static void apply_led(const char *v)
{
    if (atoi(v)) led_heartbeat_start();
    else led_heartbeat_stop();
}

/* ------------------------------------------------------------ info values */

static int info_battery_level(char *b, size_t n)
{
    struct pm_status s;
    if (!powermon_status(&s)) return ksnprintf(b, n, "unknown");
    return ksnprintf(b, n, "%d%%", s.percent);
}

static int info_battery_status(char *b, size_t n)
{
    struct pm_status s;
    if (!powermon_status(&s)) return ksnprintf(b, n, "fuel gauge not readable");
    if (s.note && s.note[0]) return ksnprintf(b, n, "%s", s.note);
    if (s.full) return ksnprintf(b, n, "%s", T("Full"));
    if (s.charging) return ksnprintf(b, n, "%s", T("Charging"));
    if (s.usb) return ksnprintf(b, n, "%s", T("Plugged in, not charging"));
    if (s.minutes_left >= 0)
        return ksnprintf(b, n, T("About %d h %02d min left if you keep using it like now"),
                         s.minutes_left / 60, s.minutes_left % 60);
    return ksnprintf(b, n, "%s", T("Not plugged in"));
}

static int info_battery_details(char *b, size_t n)
{
    struct battery_info bi;
    if (rc5t619_read_battery(&bi) < 0) return ksnprintf(b, n, "unavailable");
    return ksnprintf(b, n, "%d mV, %+d mA, %d.%d C, %d of %d mAh", bi.voltage_mv, bi.current_ma,
                     bi.temp_dc / 10, abs(bi.temp_dc % 10), bi.remain_mah, bi.full_mah);
}

static int info_storage(char *b, size_t n)
{
    struct vfs_statfs sf;
    if (vfs_statfs("/", &sf) < 0) return ksnprintf(b, n, "unknown");
    uint64_t total = sf.blocks * sf.block_size, free_ = sf.blocks_free * sf.block_size;
    return ksnprintf(b, n, "%llu MB free of %llu MB", (unsigned long long)(free_ >> 20),
                     (unsigned long long)(total >> 20));
}

static int info_books(char *b, size_t n) { return ksnprintf(b, n, "%d", books_count()); }
static int info_apps(char *b, size_t n)
{
    return ksnprintf(b, n, "%d apps, %d home managers", packages_count_type(PKG_APP),
                     packages_count_type(PKG_HOME));
}
/* Wording rules (0.4.8): say what is happening while it happens
 * ("Looking for networks…", "Connecting to X: checking the password…"), never
 * show an error-like sentence for a normal in-between state, and when not
 * connected say what happens next. */
static int retry_text(const struct wifi_status *w, char *b, size_t n)
{
    if (!w->auto_retry) return 0;
    int32_t left = (int32_t)(w->retry_ms - uptime_ms());
    if (left <= 1000) return ksnprintf(b, n, " Trying your saved networks again…");
    left = (left + 999) / 1000;
    if (left < 90) return ksnprintf(b, n, " Next try in about %ld s.", (long)left);
    return ksnprintf(b, n, " Next try in about %ld min.", (long)((left + 59) / 60));
}
static int info_wifi(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    char ip[20], step[64] = "", retry[48] = "";
    wifi_format_ip(w.ip, ip, sizeof(ip));
    if (w.step[0]) { ksnprintf(step, sizeof(step), "%s", w.step); step[0] = (char)tolower((unsigned char)step[0]); }
    retry_text(&w, retry, sizeof(retry));
    switch (w.state) {
    case WIFI_UNAVAILABLE: return ksnprintf(b, n, "Wi-Fi is not working: %s", w.error[0] ? w.error : "no Wi-Fi hardware found");
    case WIFI_OFF: return ksnprintf(b, n, "Off");
    case WIFI_STARTING: return ksnprintf(b, n, "Turning on…");
    case WIFI_SCANNING: return ksnprintf(b, n, "Looking for networks…");
    case WIFI_CONNECTING:
        return step[0] ? ksnprintf(b, n, "Connecting to %s: %s…", w.ssid, step) : ksnprintf(b, n, "Connecting to %s…", w.ssid);
    case WIFI_CONNECTED: return ksnprintf(b, n, "Connected to %s (signal %d%%, address %s)", w.ssid, w.signal, ip);
    case WIFI_FAILED:
        return ksnprintf(b, n, "Could not connect to %s. %s.%s", w.ssid[0] ? w.ssid : "the network",
                         w.error[0] ? w.error : "Something went wrong", retry);
    default:
        if (w.scanning) return ksnprintf(b, n, "Looking for networks…");
        if (w.error[0]) return ksnprintf(b, n, "Not connected. %s.%s", w.error, retry);
        if (!wifi_saved_count()) return ksnprintf(b, n, "On, not connected. Open Networks to choose one.");
        return ksnprintf(b, n, "On, not connected: none of your saved networks is in range.%s", retry);
    }
}
static int info_wifi_networks(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    int k = wifi_saved_count();
    if (w.state == WIFI_CONNECTED) return ksnprintf(b, n, "Connected to %s", w.ssid);
    if (w.state == WIFI_CONNECTING) return ksnprintf(b, n, "Connecting to %s…", w.ssid);
    if (w.state == WIFI_OFF) return ksnprintf(b, n, k ? "%d saved network%s" : "No saved networks", k, k == 1 ? "" : "s");
    return ksnprintf(b, n, k ? "Not connected · %d saved network%s" : "Not connected · choose a network", k, k == 1 ? "" : "s");
}
static int info_ip(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    if (w.state != WIFI_CONNECTED) return ksnprintf(b, n, "not connected");
    char ip[20], mask[20];
    wifi_format_ip(w.ip, ip, sizeof(ip));
    wifi_format_ip(w.netmask, mask, sizeof(mask));
    return ksnprintf(b, n, "%s (netmask %s)", ip, mask);
}
static int info_gateway(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    char g[20], d[20];
    wifi_format_ip(w.gateway, g, sizeof(g));
    wifi_format_ip(w.dns, d, sizeof(d));
    if (w.state != WIFI_CONNECTED) return ksnprintf(b, n, "–");
    return ksnprintf(b, n, "router %s, DNS %s", g, d);
}
static int info_mac(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    if (!w.hardware) return ksnprintf(b, n, "–");
    return ksnprintf(b, n, "%02x:%02x:%02x:%02x:%02x:%02x", w.mac[0], w.mac[1], w.mac[2], w.mac[3], w.mac[4], w.mac[5]);
}
static int info_signal(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    if (w.state != WIFI_CONNECTED) return ksnprintf(b, n, "–");
    return ksnprintf(b, n, "%d%% (%d dBm), channel %d", w.signal, w.rssi, w.channel);
}
static int info_traffic(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    uint32_t up = w.state == WIFI_CONNECTED ? (uptime_ms() - w.connected_ms) / 1000 : 0;
    return ksnprintf(b, n, "received %llu KB, sent %llu KB; connected for %lu min",
                     (unsigned long long)(w.rx_bytes >> 10), (unsigned long long)(w.tx_bytes >> 10),
                     (unsigned long)(up / 60));
}
static int ftp_port(void) { return config_get_int("ftp.port", 21); }
static int info_ftp_address(char *b, size_t n)
{
    struct wifi_status w;
    wifi_status(&w);
    char ip[20];
    wifi_format_ip(w.ip, ip, sizeof(ip));
    if (w.state != WIFI_CONNECTED) return ksnprintf(b, n, "Connect to Wi-Fi to see the address");
    const char *pw = config_get("ftp.password", "");
    if (ftp_port() == 21)
        return ksnprintf(b, n, "ftp://%s\nUser: reader · Password: %s", ip, pw[0] ? "(the one you set)" : "none");
    return ksnprintf(b, n, "ftp://%s:%d\nUser: reader · Password: %s", ip, ftp_port(), pw[0] ? "(the one you set)" : "none");
}
static int info_ftp_status(char *b, size_t n)
{
    if (!ftp_running()) {
        struct wifi_status w;
        wifi_status(&w);
        if (!config_get_bool("ftp.enabled", true) || !strcmp(config_get("ftp.mode", "follow"), "never"))
            return ksnprintf(b, n, "Stopped");
        if (w.state != WIFI_CONNECTED) return ksnprintf(b, n, "Starts when Wi-Fi is connected");
        return ksnprintf(b, n, "Starting…");
    }
    int c = ftp_clients();
    return ksnprintf(b, n, "Running · %d computer%s connected · %lu files sent, %lu received", c, c == 1 ? "" : "s",
                     ftp_files_sent(), ftp_files_received());
}
static int info_ftp_help(char *b, size_t n)
{
    return ksnprintf(b, n, "On your computer, open the address above in the file manager: Linux Files (Other "
                     "Locations, Connect to Server), Windows File Explorer (address bar), macOS Finder (Go, "
                     "Connect to Server) or FileZilla. You see the whole SD card: books go in %s, "
                     "logs are in /var/log.", gx_books_dir());
}
static bool ftp_visible(void) { return strcmp(config_get("ftp.mode", "follow"), "never") != 0; }
static void apply_wifi(const char *v) { wifi_set_enabled(atoi(v) != 0); }
static void apply_ftp(const char *v) { (void)v; ftp_policy_update(); }

static int info_usb(char *b, size_t n)
{
    switch (usbms_state()) {
    case USBC_NONE: return ksnprintf(b, n, "Not connected");
    case USBC_POWER: return ksnprintf(b, n, "Connected to a charger (or a computer that did not answer)");
    case USBC_HOST: return ksnprintf(b, n, "Connected to a computer, card not shared");
    case USBC_SHARED: return ksnprintf(b, n, "Shared with the computer");
    }
    return ksnprintf(b, n, "unknown");
}

static int info_usb_help(char *b, size_t n)
{
    return ksnprintf(b, n, "The SD card's GlyphexOS partition (ext2) appears on the computer. Linux reads and "
                     "writes it directly; Windows and macOS need an ext2 driver (or use the FTP server). Eject "
                     "it on the computer before unplugging.");
}

static int info_battery_health(char *b, size_t n)
{
    struct battery_stats bs;
    powermon_stats(&bs);
    if (bs.health < 0) return ksnprintf(b, n, T("Not known yet: it shows after a few charges (%d %% done)"), bs.health_progress);
    const char *w = bs.health >= 85 ? T("Good") : bs.health >= 70 ? T("A little worn") : T("Worn: it holds much less than when new");
    return ksnprintf(b, n, T("%s. Holds %d %% of what it did when new"), w, MIN(bs.health, 100));
}
static int info_battery_learned(char *b, size_t n)
{
    struct battery_stats bs;
    powermon_stats(&bs);
    if (!bs.ready) return ksnprintf(b, n, T("Not known yet: GlyphexOS watches how you use it (%d %% done)"), bs.learn_progress);
    size_t l = (size_t)ksnprintf(b, n, T("About %d h of reading left"), (bs.minutes_left + 30) / 60);
    if (bs.standby_days >= 0 && l < n) {
        b[l++] = ' ';
        ksnprintf(b + l, n - l, T("(or %d days if it only sleeps)"), bs.standby_days);
    }
    return (int)strlen(b);
}
static int info_battery_usage(char *b, size_t n)
{
    struct energy_report *r = malloc(sizeof(*r));
    if (!r) return 0;
    int len;
    if (energy_report(r) < 0 || r->total_uwh < 1000 || !r->nwho) {
        len = ksnprintf(b, n, "%s", T("Nothing measured since the last charge yet"));
    } else {
        const struct energy_who *w = &r->who[0];
        const struct package *pk = strncmp(w->id, "sys.", 4) ? packages_find(w->id) : NULL;
        const char *name = pk ? pk->name : !strcmp(w->id, "sys.light") ? T("Front light") : !strcmp(w->id, "sys.sleep") ? T("Sleep")
                         : !strcmp(w->id, "sys.wifi_idle") ? T("Wi-Fi") : !strcmp(w->id, "sys.base") ? T("Standby base") : T("GlyphexOS (system)");
        len = ksnprintf(b, n, T("Most: %s (%d %%)"), name, (int)(w->uwh * 100 / r->total_uwh));
    }
    free(r);
    return len;
}
static int info_running(char *b, size_t n)
{
    struct runtime_proc pr[16];
    int k = runtime_list(pr, 16), bg = 0;
    for (int i = 0; i < k; i++) if (pr[i].where == RP_BACKGROUND) bg++;
    if (bg) return ksnprintf(b, n, T("Apps open: %d, in the background: %d"), k - bg, bg);
    return ksnprintf(b, n, T("Apps open: %d"), k);
}

static int info_version(char *b, size_t n)
{
    return ksnprintf(b, n, "%s %s", GLYPHEX_NAME, GLYPHEX_VERSION);
}
static bool never_visible(void) { return false; }

/* ---- updates (userspace/system/update.c) */
static bool auto_updates_on(void) { return config_get_bool("system.update_auto", true); }
static int info_update_status(char *b, size_t n) { return update_status_text(b, n); }
static int act_check_updates(void) { return update_request_check(); }
static int act_update_screen(void);
static int info_user(char *b, size_t n) { return ksnprintf(b, n, "%s (files in %s)", gx_user(), gx_home()); }
static int info_build(char *b, size_t n) { return ksnprintf(b, n, "%s, API level %d", g_build_info, GX_API_LEVEL); }
static int info_device(char *b, size_t n) { return ksnprintf(b, n, "Kobo Clara HD (N249), %s", soc_name()); }
static int info_serial(char *b, size_t n)
{
    const struct soc_info *si = soc_info();
    return ksnprintf(b, n, "%08lx%08lx", (unsigned long)si->uid[1], (unsigned long)si->uid[0]);
}
static int info_display(char *b, size_t n)
{
    const struct waveform_info *w = waveform_info();
    return ksnprintf(b, n, "6\" E Ink Carta 1448x1072, waveform %02x.%02x, panel %d C",
                     w->wf_version, w->wf_subversion, epdc_temperature());
}
static int info_memory(char *b, size_t n)
{
    return ksnprintf(b, n, "%lu MB free of %lu MB", (unsigned long)((heap_total() - heap_used()) >> 20),
                     (unsigned long)(heap_total() >> 20));
}
static int info_uptime(char *b, size_t n)
{
    uint64_t s = uptime_us() / 1000000u;
    if (s >= 86400)
        return ksnprintf(b, n, "%lu d %lu h %02lu min", (unsigned long)(s / 86400), (unsigned long)(s / 3600 % 24),
                         (unsigned long)(s / 60 % 60));
    return ksnprintf(b, n, "%lu h %02lu min %02lu s", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60),
                     (unsigned long)(s % 60));
}

/* ------------------------------------------------------------ clock */

static bool local_tm(struct ktm *t)
{
    if (!time_wallclock_valid()) return false;
    unix_to_ktm((uint64_t)tz_local((int64_t)time_wallclock()), t);
    return true;
}

static void set_local_field(int field, const char *v)
{
    struct ktm t;
    if (!local_tm(&t)) { t = (struct ktm){ 2026, 1, 1, 12, 0, 0, 0 }; }
    int x = atoi(v);
    switch (field) {
    case 0: t.year = x; break;
    case 1: t.mon = x; break;
    case 2: t.mday = x; break;
    case 3: t.hour = x; break;
    case 4: t.min = x; break;
    }
    static const int mdays[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (t.mday > mdays[t.mon - 1]) t.mday = mdays[t.mon - 1];
    t.sec = 0;
    /* local -> UTC: the offset depends on the instant (DST), so refine once. */
    int64_t local = (int64_t)ktm_to_unix(&t);
    int64_t guess = local - (int64_t)tz_offset_min(local) * 60;
    uint64_t utc = (uint64_t)(local - (int64_t)tz_offset_min(guess) * 60);
    struct ktm u;
    unix_to_ktm(utc, &u);
    time_set_wallclock(utc);
    if (rc5t619_rtc_write(&u) < 0)
        LOGW("could not write the RTC; the time will be lost at power-off");
}

#define CLOCK_FIELD(n, name, fmt, expr)                                       \
    static int info_##name(char *b, size_t len) {                             \
        struct ktm t; if (!local_tm(&t)) return ksnprintf(b, len, "0");        \
        return ksnprintf(b, len, fmt, expr); }                                \
    static void apply_##name(const char *v) { set_local_field(n, v); }
CLOCK_FIELD(0, year, "%d", t.year)
CLOCK_FIELD(1, month, "%d", t.mon)
CLOCK_FIELD(2, day, "%d", t.mday)
CLOCK_FIELD(3, hour, "%d", t.hour)
CLOCK_FIELD(4, minute, "%d", t.min)

static int info_now(char *b, size_t n)
{
    struct ktm t;
    if (!local_tm(&t)) return ksnprintf(b, n, "not set");
    static const char *const wd[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const mo[] = { "January", "February", "March", "April", "May", "June", "July",
                                      "August", "September", "October", "November", "December" };
    char clock[16], off[16];
    if (config_get_bool("time.24h", true)) ksnprintf(clock, sizeof(clock), "%02d:%02d", t.hour, t.min);
    else ksnprintf(clock, sizeof(clock), "%d:%02d %s", t.hour % 12 ? t.hour % 12 : 12, t.min, t.hour < 12 ? "AM" : "PM");
    bool dst = false;
    int m = tz_rule_offset_min(tz_current()->rule, (int64_t)time_wallclock(), &dst);
    tz_format_offset(m, off, sizeof(off));
    /* the order of the language: the same patterns as rootfs/usr/lib/glyphex/lua/dates.lua */
    char key[24], date[120];
    ksnprintf(key, sizeof(key), "{month}:%s", mo[(t.mon + 11) % 12]);
    const char *month = T(key);
    if (!strcmp(month, key)) month = mo[(t.mon + 11) % 12];
    size_t o = 0;
    for (const char *p = T("{weekday}, {day} {month} {year}"); *p && o + 1 < sizeof(date); ) {
        char num[12];
        const char *v = NULL;
        size_t skip = 0;
        if (!strncmp(p, "{weekday}", 9)) { v = T(wd[t.wday % 7]); skip = 9; }
        else if (!strncmp(p, "{month}", 7)) { v = month; skip = 7; }
        else if (!strncmp(p, "{day}", 5)) { ksnprintf(num, sizeof(num), "%d", t.mday); v = num; skip = 5; }
        else if (!strncmp(p, "{year}", 6)) { ksnprintf(num, sizeof(num), "%d", t.year); v = num; skip = 6; }
        if (!v) { date[o++] = *p++; continue; }
        while (*v && o + 1 < sizeof(date)) date[o++] = *v++;
        p += skip;
    }
    date[o] = 0;
    return ksnprintf(b, n, "%s, %s (%s%s%s)", date, clock, off, dst ? ", " : "", dst ? T("daylight saving time") : "");
}

/* Time zone picker: every city, grouped by region, with its current time so
 * people can simply pick the city whose clock matches theirs. */
static int zone_options(struct setting_option *out, int max)
{
    static char detail[400][40];
    int n = 0;
    int64_t now = time_wallclock_valid() ? (int64_t)time_wallclock() : 0;
    bool h24 = config_get_bool("time.24h", true);
    static int order[400], norder;
    if (!norder) {                                     /* regions in a fixed order, cities A-Z */
        static const char *const regions[] = { "North America", "Central & South America", "Europe",
            "Africa", "Middle East", "Asia", "Australia & Pacific", "Atlantic & Indian Ocean",
            "Other: fixed UTC offset", NULL };
        for (int r = 0; regions[r]; r++) {
            int first = norder;
            for (int i = 0; i < tz_count() && norder < 400; i++)
                if (!strcmp(tz_at(i)->region, regions[r])) order[norder++] = i;
            bool sort = strcmp(regions[r], "Other: fixed UTC offset") != 0;
            for (int a = first + 1; sort && a < norder; a++)          /* insertion sort */
                for (int b = a; b > first && strcasecmp(tz_at(order[b - 1])->city, tz_at(order[b])->city) > 0; b--) {
                    int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t;
                }
        }
    }
    for (int k = 0; k < norder && n < max && n < 400; k++) {
        const struct tz_city *c = tz_at(order[k]);
        bool dst = false;
        int m = tz_rule_offset_min(c->rule, now, &dst);
        char off[16];
        tz_format_offset(m, off, sizeof(off));
        if (now) {
            struct ktm t;
            unix_to_ktm((uint64_t)(now + (int64_t)m * 60), &t);
            if (h24) ksnprintf(detail[n], sizeof(detail[n]), "%s \xc2\xb7 now %02d:%02d%s", off, t.hour, t.min, dst ? " (summer time)" : "");
            else ksnprintf(detail[n], sizeof(detail[n]), "%s \xc2\xb7 now %d:%02d %s%s", off, t.hour % 12 ? t.hour % 12 : 12,
                           t.min, t.hour < 12 ? "AM" : "PM", dst ? " (summer time)" : "");
        } else {
            ksnprintf(detail[n], sizeof(detail[n]), "%s", off);
        }
        out[n] = (struct setting_option){ c->id, c->city, c->region, detail[n] };
        n++;
    }
    return n;
}

/* ------------------------------------------------------------ actions */

static int act_boot_menu(void) { if (!hooks.boot_menu) return -1; hooks.boot_menu(); return 0; }
static int act_touch_test(void) { if (!hooks.touch_test) return -1; hooks.touch_test(); return 0; }
static int act_update_screen(void) { if (!hooks.update_screen) return -1; hooks.update_screen(); return 0; }
static int act_restart(void) { if (!hooks.restart) return -1; hooks.restart(); return 0; }
static int act_power_off(void) { if (!hooks.power_off) return -1; hooks.power_off(); return 0; }
/* Runs in the task of the package that asked (the foreground one), like
 * gx.books.scan(): see books_notify() in glyphex/books.h. */
static int act_test_notification(void)
{
    if (!notify_enabled()) return -1;
    notify_post("org.glyphex.settings", "Settings", "Test notification",
                "Notifications work. They appear here, and the bell in the top bar counts the ones you have not seen.", "");
    return 0;
}
static int info_clipboard(char *b, size_t n)
{
    struct clip_info *ci = malloc(CLIP_MAX_ITEMS * sizeof(*ci));
    int k = ci ? clipboard_list(ci, CLIP_MAX_ITEMS) : 0, pinned = 0;
    for (int i = 0; i < k; i++) pinned += ci[i].pinned;
    free(ci);
    if (!k) return ksnprintf(b, n, "Empty");
    return ksnprintf(b, n, "%d %s%s", k, k == 1 ? "entry" : "entries", pinned ? ", some pinned" : "");
}
static int act_clear_clipboard(void) { clipboard_clear(true); return 0; }
static void apply_clipboard(const char *v) { (void)v; clipboard_settings_changed(); }
static int info_notifications(char *b, size_t n)
{
    int u = notify_unread();
    return ksnprintf(b, n, notify_enabled() ? (u ? "%d unread" : "Nothing new") : "Turned off", u);
}
static int act_refresh_library(void) { books_scan(); books_notify("scanned"); return 0; }
static int act_delete_logs(void) { char m[96]; return storage_clean("logs", m, sizeof(m)) < 0 ? -1 : 0; }
static int act_clear_cache(void) { char m[96]; long long r = storage_clean("cache", m, sizeof(m)); books_scan(); return r < 0 ? -1 : 0; }
static int act_trim_now(void) { storage_retention(true); return 0; }
static int info_logs(char *b, size_t n)
{
    struct stat st;
    uint64_t total = 0;
    int files = 0;
    vfs_dir_t *d;
    if (vfs_opendir("/var/log", &d) == 0) {
        struct vfs_dirent de;
        char p[96];
        while (vfs_readdir(d, &de) > 0) {
            if (de.type == DT_LNK || de.name[0] == '.') continue;
            ksnprintf(p, sizeof(p), "/var/log/%s", de.name);
            if (vfs_stat(p, &st) == 0 && S_ISREG(st.st_mode)) { total += (uint64_t)st.st_size; files++; }
        }
        vfs_closedir(d);
    }
    return ksnprintf(b, n, "%llu.%llu MB in %d files", (unsigned long long)(total >> 20),
                     (unsigned long long)((total & 0xFFFFF) * 10 >> 20), files);
}

/* ------------------------------------------------------------ dynamic options */

static int files_options(struct setting_option *out, int max)
{
    int n = 0;
    for (int i = 0; i < packages_count() && n < max; i++) {
        const struct package *p = packages_at(i);
        if (p->type == PKG_FILES && p->valid) out[n++] = (struct setting_option){ p->id, p->name };
    }
    if (!n && max) out[n++] = (struct setting_option){ "org.glyphex.files", "Files" };
    return n;
}

static int opener_options(const char *group, struct setting_option *out, int max)
{
    int n = 0;
    static char labels[16][80];
    if (n < max) out[n++] = (struct setting_option){ "auto", !strcmp(group, "text") ?
        "Automatic (books in the reading manager, other text in the first text app)" : "Automatic (the first app that opens pictures)" };
    for (int i = 0; i < packages_count() && n < max && n < 16; i++) {
        const struct package *p = packages_at(i);
        if (!p->valid || !p->opens[0] || p->type == PKG_READER) continue;
        if (!packages_opens(p, !strcmp(group, "text") ? "txt" : "png")) continue;
        ksnprintf(labels[n], sizeof(labels[n]), "%s", p->name);
        out[n++] = (struct setting_option){ p->id, labels[n - 1] };
    }
    return n;
}
static int text_openers(struct setting_option *out, int max) { return opener_options("text", out, max); }
static int image_openers(struct setting_option *out, int max) { return opener_options("image", out, max); }

static int home_options(struct setting_option *out, int max)
{
    int n = 0;
    for (int i = 0; i < packages_count() && n < max; i++) {
        const struct package *p = packages_at(i);
        if (p->type == PKG_HOME && p->valid)
            out[n++] = (struct setting_option){ p->id, p->name };
    }
    return n;
}

/* ------------------------------------------------------------ reading */

static int font_options(struct setting_option *out, int max)
{
    int n = 0;
    for (int i = 0; i < ttf_registry_count() && n < max; i++) {
        const struct ttf_family *f = ttf_registry_at(i);
        out[n++] = (struct setting_option){ f->name, f->name, NULL, f->user ? "Your font" : NULL };
    }
    if (!n && max) out[n++] = (struct setting_option){ "Noto Serif", "Noto Serif", NULL, NULL };
    return n;
}

static int opts_default_reader(struct setting_option *out, int max) { return reading_manager_options(NULL, out, max); }
#define FMT_OPTS(f) static int opts_##f(struct setting_option *o, int m) { return reading_manager_options(#f, o, m); }
FMT_OPTS(epub) FMT_OPTS(kepub) FMT_OPTS(mobi) FMT_OPTS(azw3) FMT_OPTS(fb2) FMT_OPTS(pdf) FMT_OPTS(cbz)
FMT_OPTS(cbr) FMT_OPTS(txt) FMT_OPTS(html) FMT_OPTS(rtf) FMT_OPTS(image)
#define FORMAT_ROW(f, lbl) S(.key = "reading.manager." #f, .category = "reading_formats", .label = lbl, \
      .type = SETTING_ENUM, .options_fn = opts_##f, .def = "auto")

static int info_readers(char *b, size_t n)
{
    size_t l = 0;
    b[0] = 0;
    int k = 0;
    for (int i = 0; i < packages_count(); i++) {
        const struct package *p = packages_at(i);
        if (p->type != PKG_READER) continue;
        int w = ksnprintf(b + l, n - l, "%s%s %s%s: %s", k++ ? "\n" : "", p->name, p->version,
                          p->valid ? "" : " (unusable)", p->valid ? p->formats : p->error);
        if (w < 0 || (size_t)w >= n - l) break;
        l += (size_t)w;
    }
    if (!k) ksnprintf(b, n, "None. Copy reading managers (.gxa) into %s/Readers.", gx_home());
    return (int)strlen(b);
}

/* ------------------------------------------------------------ the registry */

static const struct setting_category categories[] = {
    { "display", "Display & light", "light", "Front light, screen refresh and orientation" },
    { "reading", "Reading", "book", "Reading manager and how books look: fonts, layout, status bar" },
    { "network", "Wi-Fi & FTP", "wifi", "Wireless networks and file access from a computer" },
    { "usb", "Computer connection", "usb", "Using the USB cable to copy books" },
    { "power", "Power & battery", "battery", "Sleep, power off, battery life and health" },
    { "time", "Language & time", "clock", "Language, clock, time zone and calendar" },
    { "device", "Device", "device", "Home manager, touch screen, restart" },
    { "users", "Users & lock", "person", "Who uses this reader, PIN or password, encrypted home folders" },
    { "customize", "Customize", "edit", "Top bar, home screen bar, wallpaper, sleep, power-off and lock screens" },
    { "files", "Files & apps", "folder", "File manager, the apps that open each kind of file, notifications" },
    { "storage", "Storage", "storage", "Space used by books and apps" },
    { "updates", "Updates", "download", "GlyphexOS and app updates, when to check, notices" },
    { "about", "About", "info", "Software and hardware information" },
    /* pages reached from rows of the categories above */
    { "reading_formats", "Reading manager per file type", "book", "", true },
    { "wifi_details", "Connection details", "wifi", "", true },
};

static const struct setting_option o_refresh[] = {
    { "1", "Every page" }, { "2", "Every 2 pages" }, { "3", "Every 3 pages" }, { "4", "Every 4 pages" },
    { "5", "Every 5 pages" }, { "6", "Every 6 pages" }, { "10", "Every 10 pages" },
    { "20", "Every 20 pages" }, { "0", "Never" }, { 0, 0 } };
static const struct setting_option o_lock_after[] = {
    { "0", "Every time it wakes up" }, { "1", "After 1 minute asleep" }, { "5", "After 5 minutes asleep" },
    { "15", "After 15 minutes asleep" }, { "30", "After 30 minutes asleep" }, { "60", "After 1 hour asleep" },
    { "240", "After 4 hours asleep" }, { 0, 0 } };
static int info_users(char *b, size_t n)
{
    struct user_info u;
    int c = users_count();
    if (users_get(gx_user(), &u) < 0) return ksnprintf(b, n, "%d user%s", c, c == 1 ? "" : "s");
    return ksnprintf(b, n, "%d user%s · you: %s%s%s", c, c == 1 ? "" : "s", u.display,
                     u.lock == ULOCK_PIN ? " (PIN" : u.lock == ULOCK_PASSWORD ? " (password" : "",
                     u.lock == ULOCK_NONE ? "" : u.encrypted ? ", encrypted)" : ")");
}
static bool locked_user(void) { struct user_info u; return users_get(gx_user(), &u) == 0 && u.lock != ULOCK_NONE; }
static bool several_users(void) { return users_count() > 1; }

/* The languages by their own names; the English name below. */
static int language_options(struct setting_option *out, int max)
{
    int n = 0;
    for (int i = 0; i < i18n_count() && n < max; i++) {
        const struct i18n_lang *l = i18n_at(i);
        out[n++] = (struct setting_option){ .value = l->code, .label = l->name, .detail = i ? l->english : NULL };
    }
    return n;
}
static void apply_language(const char *v) { (void)v; i18n_load_system(); }

static const struct setting_option o_first_day[] = {
    { "auto", "As usual for the language" }, { "1", "Monday" }, { "0", "Sunday" }, { "6", "Saturday" }, { 0, 0 } };
static const struct setting_option o_vpn_mode[] = {
    { "off", "Nothing (VPN off)" }, { "apps", "Only the apps I choose" }, { "all", "Everything" }, { 0, 0 } };
static int info_vpn(char *b, size_t n)
{
    struct vpn_status s;
    vpn_get(&s);
    const char *mode = config_get("vpn.mode", "off");
    if (!strcmp(mode, "off")) return ksnprintf(b, n, "%s", T("Off"));
    if (s.state == VPN_UP) return ksnprintf(b, n, T("Connected (%s)"), s.config);
    if (s.state == VPN_CONNECTING) return ksnprintf(b, n, "%s", T("Connecting…"));
    if (s.state == VPN_FAILED) return ksnprintf(b, n, "%s", s.error);
    return ksnprintf(b, n, "%s", !strcmp(mode, "all") ? T("Connects with Wi-Fi") : T("Connects when a chosen app opens"));
}
static const struct setting_option o_logs_mb[] = {
    { "5", "5 MB" }, { "10", "10 MB" }, { "20", "20 MB (recommended)" }, { "50", "50 MB" }, { "100", "100 MB" },
    { "250", "250 MB" }, { "0", "No size limit" }, { 0, 0 } };
static const struct setting_option o_logs_boots[] = {
    { "1", "Only this start" }, { "2", "The last 2 starts" }, { "3", "The last 3 starts (recommended)" },
    { "5", "The last 5 starts" }, { "10", "The last 10 starts" }, { "25", "The last 25 starts" },
    { "50", "The last 50 starts" }, { "0", "Any number (size limit only)" }, { 0, 0 } };
static const struct setting_option o_stats_days[] = {
    { "0", "Forever (recommended)" }, { "730", "2 years" }, { "365", "1 year" }, { "180", "6 months" },
    { "90", "3 months" }, { "30", "30 days" }, { "7", "7 days" }, { 0, 0 } };
static const struct setting_option o_warn_mb[] = {
    { "0", "Never" }, { "100", "Under 100 MB free" }, { "200", "Under 200 MB free (recommended)" },
    { "500", "Under 500 MB free" }, { "1000", "Under 1 GB free" }, { 0, 0 } };
static const struct setting_option o_rotation[] = {
    { "cw", "Portrait" }, { "ccw", "Portrait, upside down" }, { 0, 0 } };
static const struct setting_option o_spacing[] = {
    { "100", "Tight" }, { "115", "Compact" }, { "130", "Normal" }, { "150", "Relaxed" }, { "175", "Loose" },
    { "200", "Double" }, { 0, 0 } };
static const struct setting_option o_comic_dir[] = {
    { "auto", "Automatic (right to left for manga)" }, { "ltr", "Left to right" },
    { "rtl", "Right to left (manga)" }, { 0, 0 } };
static const struct setting_option o_comic_fit[] = {
    { "page", "Whole page" }, { "width", "Fit width (scroll down)" }, { 0, 0 } };
static const struct setting_option o_margins[] = {
    { "narrow", "Narrow" }, { "normal", "Normal" }, { "wide", "Wide" }, { 0, 0 } };
static const struct setting_option o_tap[] = {
    { "sides", "Tap left/right edge" }, { "bottom", "Tap anywhere, left half goes back" },
    { "swipe", "Swipe only" }, { 0, 0 } };
static const struct setting_option o_sleep[] = {
    { "0", "Never" }, { "2", "After 2 minutes" }, { "5", "After 5 minutes" }, { "10", "After 10 minutes" },
    { "15", "After 15 minutes" }, { "30", "After 30 minutes" }, { "60", "After 1 hour" }, { 0, 0 } };
static const struct setting_option o_off[] = {
    { "0", "Never" }, { "1", "After 1 hour asleep" }, { "6", "After 6 hours asleep" },
    { "24", "After 1 day asleep" }, { "72", "After 3 days asleep" }, { "168", "After 1 week asleep" },
    { 0, 0 } };
static const struct setting_option o_sleep_screen[] = {
    { "logo", "GlyphexOS logo" }, { "current", "Keep the current page" },
    { "blank", "Blank" }, { 0, 0 } };
static const struct setting_option o_sleep_depth[] = {
    { "auto", "Automatic", NULL, "The deepest one that works on this reader, tested after every update" },
    { "stop", "Lighter (STOP: a few days of standby)" },
    { "wait", "Lightest (WAIT: less than a day of standby)", NULL, "Only to find out whether sleep causes a problem" }, { 0, 0 } };
static const struct setting_option o_ftp_mode[] = {
    { "follow", "On and off together with Wi-Fi", NULL, "Recommended" },
    { "always", "Always on when Wi-Fi is connected", NULL, "The switch below cannot turn it off" },
    { "stay_off", "Off with Wi-Fi, on only by hand", NULL, "Turning Wi-Fi on again does not start it" },
    { "never", "Always off", NULL, "No file access over Wi-Fi" }, { 0, 0 } };
static const struct setting_option o_ftp_port[] = {
    { "21", "21 (standard)" }, { "2121", "2121" }, { 0, 0 } };
static const struct setting_option o_charge_limit[] = {
    { "100", "100 %", NULL, "The longest time between charges" },
    { "80", "80 %", NULL, "Kinder to the battery: it stays good for more years" },
    { 0, 0 } };
static const struct setting_option o_countdown[] = {
    { "0", "Start immediately" }, { "2", "2 seconds" }, { "3", "3 seconds" }, { "5", "5 seconds" },
    { "10", "10 seconds" }, { "-1", "Always wait" }, { 0, 0 } };
static const struct setting_option o_upd_interval[] = {
    { "1", "Every hour" }, { "3", "Every 3 hours" }, { "6", "Every 6 hours" }, { "24", "Once a day" },
    { "168", "Once a week" }, { 0, 0 } };
static const struct setting_option o_upd_wifi[] = {
    { "auto", "Switch Wi-Fi on briefly", NULL, "Off again after the check (10-20 s with a saved network)" },
    { "connected", "Only when Wi-Fi is on anyway" }, { 0, 0 } };
static const struct setting_option o_upd_download[] = {
    { "connected", "When Wi-Fi is on anyway", NULL, "Recommended: installing still waits for you" },
    { "always", "Always", NULL, "Keeps Wi-Fi on until the download is done" },
    { "ask", "Only when I tap Download" }, { 0, 0 } };
static const struct setting_option o_upd_apps[] = {
    { "ask", "Tell me; I update them in the App Store" },
    { "auto", "Install them automatically", NULL, "An app that is open is updated the next time" }, { 0, 0 } };
static const struct setting_option o_upd_path[] = {
    { "newest", "Straight to the newest" }, { "each", "One version after the other" }, { 0, 0 } };
static const struct setting_option o_upd_battery[] = {
    { "0", "At any battery level" }, { "15", "Not below 15 %" }, { "30", "Not below 30 %" }, { "50", "Not below 50 %" },
    { 0, 0 } };
static const struct setting_option o_upd_notices[] = {
    { "all", "All news" }, { "important", "Important and urgent only" },
    { "urgent", "Urgent only", NULL, "Emergencies, such as a release to avoid" }, { 0, 0 } };

#define S(...) { __VA_ARGS__ }
static const struct setting table[] = {
    /* Display & light */
    S(.key = "light.on", .category = "display", .label = "Front light",
      .help = "Turn the ComfortLight PRO front light on or off.", .type = SETTING_BOOL, .def = "0",
      .apply = apply_light),
    S(.key = "light.brightness", .category = "display", .label = "Brightness",
      .help = "Front light level. Low values are very dim for reading in the dark.",
      .type = SETTING_INT, .min = 1, .max = 100, .step = 1, .unit = "%", .def = "30", .apply = apply_light),
    S(.key = "light.warmth", .category = "display", .label = "Color temperature",
      .help = "0 % is cool white, 100 % is warm amber light (easier on the eyes at night).",
      .type = SETTING_INT, .min = 0, .max = 100, .step = 5, .unit = "%", .def = "30", .apply = apply_light),
    S(.key = "display.full_refresh_every", .category = "display", .label = "Full page refresh",
      .help = "How often the screen flashes to remove ghosting (Kobo's default is every 6 pages).",
      .type = SETTING_ENUM, .options = o_refresh, .def = "6", .apply = apply_refresh),
    S(.key = "display.fast_updates", .category = "display", .label = "Fast black-and-white updates",
      .help = "Use the fastest waveforms for pen strokes and button presses.",
      .type = SETTING_BOOL, .def = "1", .apply = apply_refresh),
    S(.key = "display.rotation", .category = "display", .label = "Screen orientation",
      .help = "Turn the picture upside down.", .type = SETTING_ENUM, .options = o_rotation, .def = "cw",
      .flags = SETTING_RESTART),
    S(.key = "ui.show_battery_percent", .category = "display", .label = "Battery percentage in the top bar",
      .help = "Show the number next to the battery icon.", .type = SETTING_BOOL, .def = "1"),
    S(.key = "display.power_off_delay_ms", .category = "display", .label = "Panel power-off delay",
      .help = "How long the display's high-voltage supply stays on after an update.",
      .type = SETTING_INT, .min = 200, .max = 5000, .step = 100, .unit = "ms", .def = "1000",
      .flags = SETTING_ADVANCED, .apply = apply_refresh),
    /* Reading (defaults for every reading manager; Lectern can override them per book) */
    S(.key = "reading.font", .category = "reading", .label = "Font",
      .help = "Typeface for book text. Add your own TTF/OTF fonts to the Fonts folder.",
      .type = SETTING_ENUM, .options_fn = font_options, .def = "Noto Serif"),
    S(.key = "reading.font_size", .category = "reading", .label = "Font size",
      .help = "Size of book text in points.", .type = SETTING_INT, .min = 5, .max = 24, .step = 1, .unit = "pt",
      .def = "9"),
    S(.key = "reading.font_weight", .category = "reading", .label = "Font darkness",
      .help = "Makes thin letters heavier and blacker on E Ink.", .type = SETTING_INT, .min = 0, .max = 4,
      .step = 1, .def = "1"),
    S(.key = "reading.line_spacing", .category = "reading", .label = "Line spacing",
      .help = "Space between lines.", .type = SETTING_ENUM, .options = o_spacing, .def = "130"),
    S(.key = "reading.margins", .category = "reading", .label = "Margins", .help = "Space around the text.",
      .type = SETTING_ENUM, .options = o_margins, .def = "normal"),
    S(.key = "reading.justify", .category = "reading", .label = "Justify text",
      .help = "Align both edges of paragraphs.", .type = SETTING_BOOL, .def = "1"),
    S(.key = "reading.hyphenation", .category = "reading", .label = "Hyphenation",
      .help = "Break long words at line ends (English).", .type = SETTING_BOOL, .def = "1"),
    S(.key = "reading.publisher_styles", .category = "reading", .label = "Publisher styles",
      .help = "Use the book's own alignment, indents and spacing. Turn off for plain, uniform text.",
      .type = SETTING_BOOL, .def = "1"),
    S(.key = "reading.tap_zones", .category = "reading", .label = "Page turning",
      .help = "How to turn pages. The middle of the screen always opens the menu.", .type = SETTING_ENUM,
      .options = o_tap, .def = "sides"),
    S(.key = "reading.show_progress", .category = "reading", .label = "Show reading progress",
      .help = "Page numbers and chapter progress at the bottom.", .type = SETTING_BOOL, .def = "1"),
    S(.key = "reading.night_mode", .category = "reading", .label = "Dark mode",
      .help = "White text on a black page.", .type = SETTING_BOOL, .def = "0"),
    S(.key = "reading.comic_direction", .category = "reading", .label = "Comic and manga page order",
      .help = "Which way pages turn. Automatic reads manga (marked in the file, or kept in a Manga folder) right to left.", .type = SETTING_ENUM, .options = o_comic_dir,
      .def = "auto"),
    S(.key = "reading.comic_fit", .category = "reading", .label = "Comic page size",
      .help = "Show whole pages, or fill the screen width and scroll.", .type = SETTING_ENUM,
      .options = o_comic_fit, .def = "page"),
    S(.key = "reading.continue_series", .category = "reading", .label = "Continue the series",
      .help = "At the end of a chapter or book, offer the next one in the series (manga chapters open directly).",
      .type = SETTING_BOOL, .def = "1"),
    /* Reading managers (the rest of the "reading" category comes from the chosen manager) */
    S(.key = "reading.manager", .category = "reading", .label = "Reading manager",
      .help = "Opens your books. The settings below belong to it and change when you choose another one.",
      .type = SETTING_ENUM, .options_fn = opts_default_reader, .def = READING_BUNDLED),
    S(.key = "reading.formats", .category = "reading", .label = "Reading manager per file type",
      .help = "Open some kinds of files with a different reading manager.", .type = SETTING_PAGE,
      .page = "reading_formats"),
    S(.key = "reading.managers", .category = "reading_formats", .label = "Installed reading managers",
      .type = SETTING_INFO, .info = info_readers),
    FORMAT_ROW(epub, "EPUB books"), FORMAT_ROW(kepub, "Kobo EPUB (KEPUB)"), FORMAT_ROW(mobi, "Kindle MOBI / AZW"),
    FORMAT_ROW(azw3, "Kindle AZW3 (KF8)"), FORMAT_ROW(fb2, "FictionBook (FB2)"), FORMAT_ROW(pdf, "PDF documents"),
    FORMAT_ROW(cbz, "Comics (CBZ)"), FORMAT_ROW(cbr, "Comics (CBR)"), FORMAT_ROW(txt, "Text files"),
    FORMAT_ROW(html, "Web pages (HTML)"), FORMAT_ROW(rtf, "Rich Text (RTF)"), FORMAT_ROW(image, "Pictures"),
    /* Wi-Fi & FTP */
    S(.key = "wifi.enabled", .category = "network", .label = "Wi-Fi",
      .help = "Tap the Wi-Fi icon in the top bar to switch it, hold it to choose a network. Off saves battery.",
      .type = SETTING_BOOL, .def = "0", .apply = apply_wifi, .section = "Wi-Fi"),
    S(.key = "wifi.status", .category = "network", .label = "Status", .type = SETTING_INFO, .info = info_wifi,
      .section = "Wi-Fi"),
    S(.key = "wifi.networks", .category = "network", .label = "Networks",
      .help = "Connect to a network, add a hidden one, forget saved ones.", .type = SETTING_PAGE,
      .page = "@wifi", .info = info_wifi_networks, .section = "Wi-Fi"),
    S(.key = "wifi.details", .category = "network", .label = "Connection details",
      .help = "IP address, router, signal, MAC address.", .type = SETTING_PAGE, .page = "wifi_details",
      .info = info_ip, .section = "Wi-Fi"),
    S(.key = "vpn.page", .category = "network", .label = "VPN",
      .help = "Send everything, or only the apps you choose, through a WireGuard VPN.", .type = SETTING_PAGE, .page = "@vpn",
      .info = info_vpn, .section = "Wi-Fi"),
    S(.key = "wifi.ip", .category = "wifi_details", .label = "IP address", .type = SETTING_INFO, .info = info_ip),
    S(.key = "wifi.gateway", .category = "wifi_details", .label = "Router", .type = SETTING_INFO, .info = info_gateway),
    S(.key = "wifi.signal", .category = "wifi_details", .label = "Signal", .type = SETTING_INFO, .info = info_signal),
    S(.key = "wifi.mac", .category = "wifi_details", .label = "MAC address", .type = SETTING_INFO, .info = info_mac),
    S(.key = "wifi.traffic", .category = "wifi_details", .label = "Traffic", .type = SETTING_INFO, .info = info_traffic),
    S(.key = "ftp.address", .category = "network", .label = "Address for your computer", .type = SETTING_INFO,
      .info = info_ftp_address, .section = "FTP server (files over Wi-Fi)", .visible = ftp_visible),
    S(.key = "ftp.enabled", .category = "network", .label = "FTP server",
      .help = "Lets a computer on the same network read and change the files on the SD card.",
      .type = SETTING_BOOL, .def = "1", .apply = apply_ftp, .section = "FTP server (files over Wi-Fi)",
      .visible = ftp_visible),
    S(.key = "ftp.status", .category = "network", .label = "Server status", .type = SETTING_INFO,
      .info = info_ftp_status, .section = "FTP server (files over Wi-Fi)", .visible = ftp_visible),
    S(.key = "ftp.mode", .category = "network", .label = "When Wi-Fi turns on or off",
      .help = "What happens to the FTP server when you switch Wi-Fi on or off.", .type = SETTING_ENUM,
      .options = o_ftp_mode, .def = "follow", .apply = apply_ftp, .section = "FTP server (files over Wi-Fi)"),
    S(.key = "ftp.password", .category = "network", .label = "Password",
      .help = "Empty: no password (anyone on your network can connect). Set one on shared networks.",
      .type = SETTING_TEXT, .max = 63, .def = "", .flags = SETTING_SECRET, .section = "FTP server (files over Wi-Fi)",
      .visible = ftp_visible),
    S(.key = "ftp.port", .category = "network", .label = "Port", .type = SETTING_ENUM, .options = o_ftp_port,
      .def = "21", .apply = apply_ftp, .flags = SETTING_ADVANCED, .section = "FTP server (files over Wi-Fi)",
      .visible = ftp_visible),
    S(.key = "ftp.help", .category = "network", .label = "How to connect", .type = SETTING_INFO,
      .info = info_ftp_help, .section = "FTP server (files over Wi-Fi)", .visible = ftp_visible),
    /* Computer connection (USB) */
    S(.key = "usb.status", .category = "usb", .label = "USB", .type = SETTING_INFO, .info = info_usb),
    S(.key = "usb.ask", .category = "usb", .label = "Ask before connecting",
      .help = "When the cable is plugged into a computer, ask whether to share the SD card. Off: share it "
              "automatically every time.", .type = SETTING_BOOL, .def = "1"),
    S(.key = "usb.help", .category = "usb", .label = "About", .type = SETTING_INFO, .info = info_usb_help),
    S(.key = "vpn.mode", .category = "network", .label = "What goes through the VPN", .type = SETTING_ENUM, .options = o_vpn_mode,
      .def = "off", .visible = never_visible),
    S(.key = "vpn.config", .category = "network", .label = "VPN file", .type = SETTING_TEXT, .max = 47, .def = "", .visible = never_visible),
    S(.key = "vpn.apps", .category = "network", .label = "Apps that use the VPN", .type = SETTING_TEXT, .max = 630, .def = "",
      .visible = never_visible),
    S(.key = "vpn.auto", .category = "network", .label = "Connect the VPN automatically", .type = SETTING_BOOL, .def = "1",
      .visible = never_visible),
    S(.key = "vpn.block", .category = "network", .label = "No connection without the VPN", .type = SETTING_BOOL, .def = "1",
      .visible = never_visible),

    /* Power & battery */
    S(.key = "battery.level", .category = "power", .label = "Battery", .type = SETTING_INFO,
      .info = info_battery_level),
    S(.key = "battery.status", .category = "power", .label = "Status", .type = SETTING_INFO,
      .info = info_battery_status),
    S(.key = "battery.learned", .category = "power", .label = "How long it lasts", .type = SETTING_INFO,
      .info = info_battery_learned),
    S(.key = "battery.usage", .category = "power", .label = "Battery usage",
      .help = "What used the battery since it was last charged: each app, the screen, the front light, Wi-Fi, sleep.",
      .type = SETTING_PAGE, .page = "@battery_usage", .info = info_battery_usage),
    S(.key = "system.running", .category = "power", .label = "Running now",
      .help = "Apps that are open or work in the background, and system services: see what they use and switch them off.",
      .type = SETTING_PAGE, .page = "@running", .info = info_running),
    S(.key = "battery.health", .category = "power", .label = "Battery condition", .type = SETTING_INFO,
      .info = info_battery_health),
    S(.key = "battery.charge_limit", .category = "power", .label = "Charge up to",
      .help = "A battery that is not charged to the top wears out more slowly. Charge to 100 % before a trip.", .type = SETTING_ENUM, .options = o_charge_limit, .def = "100",
      .apply = apply_charge_limit),
    S(.key = "power.sleep_after", .category = "power", .label = "Go to sleep",
      .help = "Sleep after this long without use. Press the power button to wake.",
      .type = SETTING_ENUM, .options = o_sleep, .def = "10"),
    S(.key = "power.off_after", .category = "power", .label = "Power off",
      .help = "Switch off completely after sleeping this long. Sleeping uses very little battery, and with a "
              "nearly empty battery the reader switches off by itself.", .type = SETTING_ENUM, .options = o_off,
      .def = "0"),
    S(.key = "power.sleep_cover", .category = "power", .label = "Sleep cover",
      .help = "Sleep when a magnetic cover is closed and wake when it opens.", .type = SETTING_BOOL,
      .def = "1"),
    S(.key = "power.sleep_screen", .category = "power", .label = "Sleep screen",
      .help = "What the screen shows while sleeping.", .type = SETTING_ENUM, .options = o_sleep_screen,
      .def = "logo"),
    S(.key = "battery.details", .category = "power", .label = "Measurements", .type = SETTING_INFO,
      .info = info_battery_details, .flags = SETTING_ADVANCED),
    S(.key = "power.deep_sleep", .category = "power", .label = "Deep sleep",
      .help = "While sleeping, stop the processor and keep only the memory alive (weeks of standby). "
              "Turn off only if waking up fails.", .type = SETTING_BOOL, .def = "1", .flags = SETTING_ADVANCED),
    S(.key = "power.sleep_mode", .category = "power", .label = "Deep sleep depth",
      .help = "If the reader ever fails to wake, GlyphexOS restarts it by itself and uses a lighter sleep "
              "until the next update.", .type = SETTING_ENUM, .options = o_sleep_depth, .def = "auto",
      .flags = SETTING_ADVANCED),
    S(.key = "led.heartbeat", .category = "power", .label = "Status LED heartbeat",
      .help = "Blink the white LED every 3 s while running (diagnostics, costs a little battery).",
      .type = SETTING_BOOL, .def = "0", .flags = SETTING_ADVANCED, .apply = apply_led),
    /* Date & time */
    S(.key = "system.language", .category = "time", .label = "Language",
      .help = "The language of GlyphexOS and of the apps that are translated. The home screen starts again when you change it.",
      .type = SETTING_ENUM, .options_fn = language_options, .def = "en", .apply = apply_language),
    S(.key = "time.now", .category = "time", .label = "Current time", .type = SETTING_INFO, .info = info_now),
    S(.key = "time.24h", .category = "time", .label = "24-hour clock", .help = "Show 13:00 instead of 1:00 PM.",
      .type = SETTING_BOOL, .def = "1"),
    S(.key = "time.first_day", .category = "time", .label = "First day of the week",
      .help = "Used by calendars and reading statistics.", .type = SETTING_ENUM, .options = o_first_day, .def = "auto"),
    S(.key = "time.zone", .category = "time", .label = "Time zone",
      .help = "Choose your region, then the nearest city. Daylight saving time changes automatically.",
      .type = SETTING_ENUM, .options_fn = zone_options, .def = "Etc/UTC"),
    S(.key = "time.year", .category = "time", .label = "Year", .type = SETTING_INT, .min = 2020, .max = 2099,
      .step = 1, .flags = SETTING_VOLATILE, .info = info_year, .apply = apply_year),
    S(.key = "time.month", .category = "time", .label = "Month", .type = SETTING_INT, .min = 1, .max = 12,
      .step = 1, .flags = SETTING_VOLATILE, .info = info_month, .apply = apply_month),
    S(.key = "time.day", .category = "time", .label = "Day", .type = SETTING_INT, .min = 1, .max = 31,
      .step = 1, .flags = SETTING_VOLATILE, .info = info_day, .apply = apply_day),
    S(.key = "time.hour", .category = "time", .label = "Hour", .type = SETTING_INT, .min = 0, .max = 23,
      .step = 1, .flags = SETTING_VOLATILE, .info = info_hour, .apply = apply_hour),
    S(.key = "time.minute", .category = "time", .label = "Minute", .type = SETTING_INT, .min = 0, .max = 59,
      .step = 1, .flags = SETTING_VOLATILE, .info = info_minute, .apply = apply_minute),
    /* Device */
    S(.key = "system.home", .category = "device", .label = "Home manager",
      .help = "The user interface started at boot (installed in /home/reader/Homes).",
      .type = SETTING_ENUM, .options_fn = home_options, .def = "org.glyphex.atrium", .flags = SETTING_RESTART),
    S(.key = "system.boot_menu_timeout", .category = "device", .label = "Boot menu countdown",
      .help = "How long the boot menu waits before starting the home manager. Touch the screen while GlyphexOS starts to open it at any time.", .type = SETTING_ENUM,
      .options = o_countdown, .def = "0"),
    S(.key = "system.touch_test", .category = "device", .label = "Calibrate touch screen",
      .help = "Run the touch test and orientation calibration.", .type = SETTING_ACTION,
      .action = act_touch_test),
    S(.key = "system.boot_menu", .category = "device", .label = "Open boot menu",
      .help = "Leave the home manager: hardware status, choose a home manager.", .type = SETTING_ACTION,
      .action = act_boot_menu),
    S(.key = "system.restart", .category = "device", .label = "Restart", .type = SETTING_ACTION,
      .action = act_restart),
    S(.key = "system.power_off", .category = "device", .label = "Power off", .type = SETTING_ACTION,
      .action = act_power_off),
    /* Files & apps */
    S(.key = "system.file_manager", .category = "files", .label = "File manager",
      .help = "Browses, moves and opens your files, and picks files for other apps (attachments).",
      .type = SETTING_ENUM, .options_fn = files_options, .def = "org.glyphex.files"),
    S(.key = "files.open_text", .category = "files", .label = "Open text files with",
      .help = "JSON, code, notes, logs and other text. In the file manager, \"Open with\" can remember another app per file type.",
      .type = SETTING_ENUM, .options_fn = text_openers, .def = "auto", .section = "Default apps"),
    S(.key = "files.open_image", .category = "files", .label = "Open pictures with",
      .type = SETTING_ENUM, .options_fn = image_openers, .def = "org.glyphex.gallery", .section = "Default apps"),
    S(.key = "notify.enabled", .category = "files", .label = "Notifications",
      .help = "Messages from apps (downloads finished, chat messages). They appear briefly below the top bar and stay in "
              "the list behind the bell. Off: apps cannot send any.", .type = SETTING_BOOL, .def = "1",
      .section = "Notifications"),
    S(.key = "notify.status", .category = "files", .label = "Status", .type = SETTING_INFO, .info = info_notifications,
      .section = "Notifications"),
    S(.key = "notify.test", .category = "files", .label = "Send a test notification",
      .help = "Shows how notifications look.", .type = SETTING_ACTION, .action = act_test_notification,
      .section = "Notifications"),
    S(.key = "clipboard.history", .category = "files", .label = "Clipboard history",
      .help = "Keep what you copied before, to paste it again later (kept in your home folder; encrypted if your home "
              "is). Off: only the last thing you copied, and only until you restart.",
      .type = SETTING_BOOL, .def = "1", .section = "Clipboard", .apply = apply_clipboard),
    S(.key = "clipboard.history_size", .category = "files", .label = "Entries to keep",
      .help = "Pinned entries are kept in addition.", .type = SETTING_INT, .min = 5, .max = 200, .step = 5, .def = "50",
      .section = "Clipboard", .apply = apply_clipboard),
    S(.key = "clipboard.status", .category = "files", .label = "Clipboard", .type = SETTING_INFO, .info = info_clipboard,
      .section = "Clipboard"),
    S(.key = "clipboard.clear", .category = "files", .label = "Clear the clipboard history",
      .help = "Pinned entries stay.", .type = SETTING_ACTION, .action = act_clear_clipboard, .section = "Clipboard"),
    /* Storage */
    S(.key = "storage.space", .category = "storage", .label = "What uses the space",
      .help = "Books, apps, logs, statistics, caches: how much each takes, the biggest files, and cleaning up.",
      .type = SETTING_PAGE, .page = "@storage", .info = info_storage),
    S(.key = "storage.books", .category = "storage", .label = "Books", .type = SETTING_INFO, .info = info_books),
    S(.key = "storage.refresh_library", .category = "storage", .label = "Refresh library",
      .help = "Look for books, comics and documents added or removed over FTP, USB or the web browser. "
              "This also happens by itself; use it if something is missing.",
      .type = SETTING_ACTION, .action = act_refresh_library),
    S(.key = "storage.apps", .category = "storage", .label = "Installed", .type = SETTING_INFO, .info = info_apps),
    S(.key = "storage.warn_mb", .category = "storage", .label = "Warn me when the card is almost full",
      .help = "A notification when free space drops under this.", .type = SETTING_ENUM, .options = o_warn_mb,
      .def = "200", .section = "Space"),
    S(.key = "storage.clear_cache", .category = "storage", .label = "Clear caches",
      .help = "Book covers, web pages and other files apps can make again. Nothing of yours is deleted.",
      .type = SETTING_ACTION, .action = act_clear_cache, .section = "Space"),
    /* Customize (0.11): pages drawn by the home manager; the values below them */
    S(.key = "ui.custom.topbar", .category = "customize", .label = "Top bar",
      .help = "What the top bar shows, and in which order: clock, notifications, Wi-Fi, light, battery, you.",
      .type = SETTING_PAGE, .page = "@topbar"),
    S(.key = "ui.custom.dock", .category = "customize", .label = "Home screen bar",
      .help = "The bar at the bottom of the home screen: which sections, in which order, and apps of your choice.",
      .type = SETTING_PAGE, .page = "@dock"),
    S(.key = "home.folder_popup", .category = "customize", .label = "App folders open as a pop-up",
      .help = "A card over the Apps page, like on a phone. Off: a folder opens as a page of its own.",
      .type = SETTING_BOOL, .def = "1"),
    S(.key = "ui.custom.wallpaper", .category = "customize", .label = "Wallpaper",
      .help = "A picture behind your apps on the home screen.", .type = SETTING_PAGE, .page = "@wallpaper"),
    S(.key = "ui.custom.screens", .category = "customize", .label = "Sleep, power-off, restart and lock screens",
      .help = "Your own picture and text on each of them.", .type = SETTING_PAGE, .page = "@screens"),
    S(.key = "ui.topbar", .category = "customize", .label = "Top bar items", .type = SETTING_TEXT, .max = 120,
      .def = "clock,bell,wifi,light,battery,user", .visible = never_visible),
    S(.key = "home.dock", .category = "customize", .label = "Home screen bar items", .type = SETTING_TEXT, .max = 150,
      .def = "", .visible = never_visible),
    S(.key = "ui.wallpaper", .category = "customize", .label = "Wallpaper picture", .type = SETTING_TEXT, .max = 150,
      .def = "", .visible = never_visible),
    S(.key = "ui.wallpaper_fade", .category = "customize", .label = "Wallpaper brightness", .type = SETTING_INT,
      .min = 0, .max = 90, .step = 5, .def = "60", .visible = never_visible),
    S(.key = "screens.sleep.text", .category = "customize", .label = "Sleep screen text", .type = SETTING_TEXT,
      .max = 150, .def = "", .visible = never_visible),
    S(.key = "screens.off.text", .category = "customize", .label = "Power-off screen text", .type = SETTING_TEXT,
      .max = 150, .def = "", .visible = never_visible),
    S(.key = "screens.restart.text", .category = "customize", .label = "Restart screen text", .type = SETTING_TEXT,
      .max = 150, .def = "", .visible = never_visible),
    S(.key = "screens.lock.text", .category = "customize", .label = "Lock screen text", .type = SETTING_TEXT,
      .max = 150, .def = "", .visible = never_visible),
    /* Users & lock */
    S(.key = "users.manage", .category = "users", .label = "Users",
      .help = "Add people, change your PIN or password, encrypt your home folder, switch user.",
      .type = SETTING_PAGE, .page = "@users", .info = info_users),
    S(.key = "lock.notifications", .category = "users", .label = "Number of notifications on the lock screen",
      .help = "Only how many there are; what they say shows after unlocking.", .type = SETTING_BOOL, .def = "1",
      .visible = locked_user),
    S(.key = "lock.on_wake", .category = "users", .label = "Ask for the PIN or password after sleep",
      .help = "Always asked when the reader starts.", .type = SETTING_BOOL, .def = "1", .visible = locked_user,
      .section = "Lock"),
    S(.key = "lock.after_min", .category = "users", .label = "Ask after sleep",
      .help = "A short nap does not need the PIN again.", .type = SETTING_ENUM, .options = o_lock_after, .def = "0",
      .visible = locked_user, .section = "Lock"),
    S(.key = "users.ask_at_start", .category = "users", .label = "Ask who is reading at start",
      .help = "With several users, the reader starts on a screen to choose (users without a lock tap their name).",
      .type = SETTING_BOOL, .def = "1", .visible = several_users, .section = "Lock"),
    /* Logs: what the system writes about itself (bring-up, problems) */
    S(.key = "logs.size", .category = "storage", .label = "Logs now", .type = SETTING_INFO, .info = info_logs,
      .section = "Logs"),
    S(.key = "logs.max_mb", .category = "storage", .label = "Keep logs up to",
      .help = "All logs together. When they grow past this, the oldest are deleted, a little at a time.",
      .type = SETTING_ENUM, .options = o_logs_mb, .def = "20", .section = "Logs"),
    S(.key = "logs.max_boots", .category = "storage", .label = "Keep the logs of",
      .help = "Each start of the reader writes a new log. Whichever limit is reached first applies.",
      .type = SETTING_ENUM, .options = o_logs_boots, .def = "3", .section = "Logs"),
    S(.key = "logs.trim_now", .category = "storage", .label = "Apply the limits now",
      .help = "Otherwise they are applied at every start and every few minutes.", .type = SETTING_ACTION,
      .action = act_trim_now, .section = "Logs"),
    S(.key = "logs.delete", .category = "storage", .label = "Delete old logs",
      .help = "Everything except the log of this start (which is needed if something goes wrong now).",
      .type = SETTING_ACTION, .action = act_delete_logs, .section = "Logs"),
    /* Reading statistics */
    S(.key = "stats.keep_days", .category = "storage", .label = "Keep reading statistics",
      .help = "Reading sessions older than this are removed from the statistics (calendar, streaks, time read). "
              "Your books' progress and finished marks are kept either way.",
      .type = SETTING_ENUM, .options = o_stats_days, .def = "0", .section = "Reading statistics"),
    /* About */
    S(.key = "about.version", .category = "about", .label = "Software", .type = SETTING_INFO, .info = info_version),
    S(.key = "about.user", .category = "about", .label = "User", .type = SETTING_INFO, .info = info_user),
    S(.key = "system.user", .category = "about", .label = "User name", .type = SETTING_TEXT, .max = 32, .def = "reader",
      .visible = never_visible, .help = "Chosen in the first-start setup: the home folder is /home/<name>."),
    S(.key = "system.setup_done", .category = "device", .label = "First-start setup done", .type = SETTING_BOOL,
      .def = "0", .visible = never_visible),
    /* Updates */
    S(.key = "update.status", .category = "updates", .label = "Status", .type = SETTING_INFO,
      .info = info_update_status),
    S(.key = "update.open", .category = "updates", .label = "Software update",
      .help = "Check for, download and install a new GlyphexOS (a screen of the system itself).",
      .type = SETTING_ACTION, .action = act_update_screen),
    S(.key = "update.check_now", .category = "updates", .label = "Check now",
      .help = "GlyphexOS, your apps and notices. Switches Wi-Fi on for it if needed.", .type = SETTING_ACTION,
      .action = act_check_updates),
    S(.key = "update.whats_new_page", .category = "updates", .label = "What's new in this version",
      .help = "The changes of the GlyphexOS version you have.", .type = SETTING_PAGE, .page = "@whatsnew"),
    S(.key = "system.update_auto", .category = "updates", .label = "Check for updates automatically",
      .help = "A notification tells you when something new is out. GlyphexOS itself is never installed without asking.",
      .type = SETTING_BOOL, .def = "1", .section = "Automatic checks"),
    S(.key = "update.interval", .category = "updates", .label = "How often",
      .help = "While the reader is in use. A sleeping reader does not check (it stays in deep sleep).",
      .type = SETTING_ENUM, .options = o_upd_interval, .def = "1", .section = "Automatic checks",
      .visible = auto_updates_on),
    S(.key = "update.on_wake", .category = "updates", .label = "Check when the reader wakes up",
      .help = "If the last check is at least 30 minutes old. Runs in the background while you read.",
      .type = SETTING_BOOL, .def = "1", .section = "Automatic checks", .visible = auto_updates_on),
    S(.key = "update.wifi", .category = "updates", .label = "When Wi-Fi is off",
      .help = "Needs a saved network. File access (FTP) does not start for a check.",
      .type = SETTING_ENUM, .options = o_upd_wifi, .def = "auto", .section = "Automatic checks",
      .visible = auto_updates_on),
    S(.key = "update.min_battery", .category = "updates", .label = "Battery",
      .help = "No automatic checks below this level, unless the reader is charging.",
      .type = SETTING_ENUM, .options = o_upd_battery, .def = "15", .section = "Automatic checks",
      .visible = auto_updates_on),
    S(.key = "update.apps", .category = "updates", .label = "Check apps too",
      .help = "Apps, home managers and reading managers from the App Store's sources.",
      .type = SETTING_BOOL, .def = "1", .section = "What happens"),
    S(.key = "update.apps_install", .category = "updates", .label = "App updates",
      .type = SETTING_ENUM, .options = o_upd_apps, .def = "ask", .section = "What happens"),
    S(.key = "update.new_apps", .category = "updates", .label = "Tell me about new apps",
      .help = "A notification when an app is added to the App Store.", .type = SETTING_BOOL, .def = "1",
      .section = "What happens"),
    S(.key = "update.path", .category = "updates", .label = "When several versions behind",
      .help = "Every GlyphexOS release is complete, so the newest can be installed at once. Where a version in "
              "between is needed first, it is installed on the way by itself.",
      .type = SETTING_ENUM, .options = o_upd_path, .def = "newest", .section = "What happens"),
    S(.key = "update.download", .category = "updates", .label = "Download new GlyphexOS versions",
      .help = "In the background, verified. You choose when to install (App Store > Updates).",
      .type = SETTING_ENUM, .options = o_upd_download, .def = "connected", .section = "What happens"),
    S(.key = "update.whats_new", .category = "updates", .label = "Show what's new after an update",
      .help = "Once, when the home screen appears after GlyphexOS was updated.",
      .type = SETTING_BOOL, .def = "1", .section = "Notices"),
    S(.key = "update.notices", .category = "updates", .label = "Notices from GlyphexOS",
      .help = "News and warnings about GlyphexOS, for example when a release should be skipped or you should back up "
              "first. Important ones also appear on the home screen until you tap OK.",
      .type = SETTING_ENUM, .options = o_upd_notices, .def = "all", .section = "Notices"),
    S(.key = "about.build", .category = "about", .label = "Build", .type = SETTING_INFO, .info = info_build),
    S(.key = "about.device", .category = "about", .label = "Device", .type = SETTING_INFO, .info = info_device),
    S(.key = "about.display", .category = "about", .label = "Display", .type = SETTING_INFO, .info = info_display),
    S(.key = "about.memory", .category = "about", .label = "Memory", .type = SETTING_INFO, .info = info_memory),
    S(.key = "about.uptime", .category = "about", .label = "Running for", .type = SETTING_INFO, .info = info_uptime),
    S(.key = "about.serial", .category = "about", .label = "Unique ID", .type = SETTING_INFO, .info = info_serial,
      .flags = SETTING_ADVANCED),
};

int settings_category_count(void) { return (int)ARRAY_SIZE(categories); }
const struct setting_category *settings_category(int i)
{
    return (i >= 0 && i < (int)ARRAY_SIZE(categories)) ? &categories[i] : NULL;
}
const struct setting_category *settings_find_category(const char *id)
{
    for (unsigned i = 0; i < ARRAY_SIZE(categories); i++)
        if (!strcmp(categories[i].id, id)) return &categories[i];
    return NULL;
}

/* ------------------------------------------------------------ settings declared by packages */

#define DYN_MAX 64
struct dyn_setting {
    struct setting s;
    bool  used;
    bool  system_ref;           /* a system key the package uses (only section/order are its own) */
    char  key[80], label[64], help[192], section[48], unit[12], def[64], owner[64];
    struct setting_option opts[16];
    char  optbuf[512];
};
static struct dyn_setting *dyn;           /* DYN_MAX entries, allocated on first use */
static struct { char owner[64]; char uses[512]; } uses_tab[8];

void settings_unregister_package(const char *owner)
{
    for (int i = 0; dyn && i < DYN_MAX; i++)
        if (dyn[i].used && !strcmp(dyn[i].owner, owner)) dyn[i].used = false;
    for (unsigned i = 0; i < ARRAY_SIZE(uses_tab); i++)
        if (!strcmp(uses_tab[i].owner, owner)) uses_tab[i].owner[0] = 0;
}

const char *settings_package_uses(const char *owner)
{
    for (unsigned i = 0; i < ARRAY_SIZE(uses_tab); i++)
        if (uses_tab[i].owner[0] && !strcmp(uses_tab[i].owner, owner)) return uses_tab[i].uses;
    return "";
}

static const struct setting *find_static(const char *key)
{
    for (unsigned i = 0; i < ARRAY_SIZE(table); i++)
        if (!strcmp(table[i].key, key)) return &table[i];
    return NULL;
}

void settings_register_package(const char *owner, const struct pkg_setting_decl *d, int n, const char *uses)
{
    settings_unregister_package(owner);
    if (!dyn) dyn = calloc(DYN_MAX, sizeof(*dyn));
    if (!dyn) return;
    int added = 0, refs = 0;
    for (int k = 0; k < n; k++) {
        const struct setting *sys = find_static(d[k].key);
        int i = 0;
        while (i < DYN_MAX && dyn[i].used) i++;
        if (i == DYN_MAX) { LOGW("%s: too many package settings, '%s' ignored", owner, d[k].key); break; }
        struct dyn_setting *x = &dyn[i];
        memset(x, 0, sizeof(*x));
        x->used = true;
        ksnprintf(x->owner, sizeof(x->owner), "%s", owner);
        ksnprintf(x->section, sizeof(x->section), "%s", d[k].section);
        if (sys) {                              /* a system setting this package uses */
            x->system_ref = true;
            x->s = *sys;
            x->s.section = x->section[0] ? x->section : NULL;
            x->s.owner = x->owner;
            refs++;
            continue;
        }
        if (strncmp(d[k].key, "reading.", 8) == 0 || strchr(d[k].key, ' ')) {
            LOGW("%s: settings.ini names unknown system setting '%s'", owner, d[k].key);
            x->used = false;
            continue;
        }
        ksnprintf(x->key, sizeof(x->key), "pkg.%s.%s", owner, d[k].key);
        ksnprintf(x->label, sizeof(x->label), "%s", d[k].label[0] ? d[k].label : d[k].key);
        ksnprintf(x->help, sizeof(x->help), "%s", d[k].help);
        ksnprintf(x->unit, sizeof(x->unit), "%s", d[k].unit);
        ksnprintf(x->def, sizeof(x->def), "%s", d[k].def);
        x->s = (struct setting){ .key = x->key, .category = "reading", .label = x->label, .help = x->help,
                                 .type = d[k].type, .min = d[k].min, .max = d[k].max, .step = d[k].step ? d[k].step : 1,
                                 .unit = x->unit, .def = x->def, .flags = SETTING_DYNAMIC,
                                 .section = x->section[0] ? x->section : NULL, .owner = x->owner };
        if (d[k].type == SETTING_ENUM) {          /* "value=Label|value=Label" */
            ksnprintf(x->optbuf, sizeof(x->optbuf), "%s", d[k].options);
            int no = 0;
            char *save = NULL;
            for (char *tok = strtok_r(x->optbuf, "|", &save); tok && no < 15; tok = strtok_r(NULL, "|", &save)) {
                while (*tok == ' ') tok++;
                char *eq = strchr(tok, '=');
                char *lab = tok;
                if (eq) { *eq = 0; lab = eq + 1; }
                char *e = tok + strlen(tok);
                while (e > tok && e[-1] == ' ') *--e = 0;
                while (*lab == ' ') lab++;
                x->opts[no++] = (struct setting_option){ tok, lab };
            }
            x->opts[no] = (struct setting_option){ 0 };
            x->s.options = x->opts;
            if (!no) { LOGW("%s: enum '%s' has no options", owner, d[k].key); x->used = false; continue; }
            if (!x->def[0]) ksnprintf(x->def, sizeof(x->def), "%s", x->opts[0].value);
        }
        added++;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(uses_tab); i++)
        if (!uses_tab[i].owner[0]) {
            ksnprintf(uses_tab[i].owner, sizeof(uses_tab[i].owner), "%s", owner);
            ksnprintf(uses_tab[i].uses, sizeof(uses_tab[i].uses), "%s", uses ? uses : "");
            break;
        }
    LOGI("%s: %d own settings, uses %d system reading settings", owner, added, refs);
}

int settings_count(void) { return (int)ARRAY_SIZE(table); }
const struct setting *settings_at(int i) { return (i >= 0 && i < (int)ARRAY_SIZE(table)) ? &table[i] : NULL; }

const struct setting *settings_find(const char *key)
{
    const struct setting *s = find_static(key);
    if (s) return s;
    for (int i = 0; dyn && i < DYN_MAX; i++)
        if (dyn[i].used && !dyn[i].system_ref && !strcmp(dyn[i].key, key)) return &dyn[i].s;
    return NULL;
}

/* The reading manager whose settings the Reading page shows. */
static const char *current_reader(void)
{
    const char *id = config_get("reading.manager", READING_BUNDLED);
    const struct package *p = packages_find(id);
    if (!p || p->type != PKG_READER || !p->valid) {
        for (int i = 0; i < packages_count(); i++)
            if (packages_at(i)->type == PKG_READER && packages_at(i)->valid) return packages_at(i)->id;
    }
    return id;
}

int settings_list(const char *category, struct setting *out, int max)
{
    int n = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(table) && n < max; i++) {
        const struct setting *s = &table[i];
        if (category && strcmp(s->category, category)) continue;
        if (s->visible && !s->visible()) continue;
        if (category && !strcmp(category, "reading") && strcmp(s->key, "reading.manager") &&
            strcmp(s->key, "reading.formats"))
            continue;                       /* the manager decides which reading settings appear */
        out[n++] = *s;
    }
    if (category && !strcmp(category, "reading")) {
        const char *rid = current_reader();
        const struct package *p = packages_find(rid);
        bool any = false;
        for (int i = 0; dyn && i < DYN_MAX && n < max; i++) {
            if (!dyn[i].used || strcmp(dyn[i].owner, rid)) continue;
            out[n++] = dyn[i].s;
            any = true;
        }
        if (!any) {
            /* a reading manager without settings.ini: show the generic preferences */
            for (unsigned i = 0; i < ARRAY_SIZE(table) && n < max; i++)
                if (!strcmp(table[i].category, "reading") && strcmp(table[i].key, "reading.manager") &&
                    strcmp(table[i].key, "reading.formats")) {
                    out[n] = table[i];
                    out[n].section = p ? p->name : "Reading";
                    n++;
                }
        }
    }
    return n;
}

int settings_options(const struct setting *s, struct setting_option *out, int max)
{
    if (s->options_fn) return s->options_fn(out, max);
    int n = 0;
    for (; s->options && s->options[n].value && n < max; n++)
        out[n] = s->options[n];
    return n;
}

bool settings_get(const char *key, char *buf, size_t n)
{
    const struct setting *s = settings_find(key);
    if (!s) return false;
    if (s->type == SETTING_INFO || (s->flags & SETTING_VOLATILE)) {
        if (s->info) s->info(buf, n);
        else if (n) buf[0] = '\0';
        return true;
    }
    if (s->type == SETTING_ACTION) { if (n) buf[0] = '\0'; return true; }
    if (s->type == SETTING_PAGE) {
        if (s->info) s->info(buf, n); else if (n) buf[0] = '\0';
        return true;
    }
    ksnprintf(buf, n, "%s", config_get(key, s->def ? s->def : ""));
    return true;
}

int settings_get_int(const char *key, int def)
{
    char b[32];
    return settings_get(key, b, sizeof(b)) && b[0] ? atoi(b) : def;
}

#define ERR(...) do { if (err) ksnprintf(err, errlen, __VA_ARGS__); return -1; } while (0)

int settings_set(const char *key, const char *value, char *err, size_t errlen)
{
    const struct setting *s = settings_find(key);
    if (!s) ERR("unknown setting '%s'", key);
    char norm[640];
    switch (s->type) {
    case SETTING_BOOL:
        if (!strcasecmp(value, "1") || !strcasecmp(value, "true") || !strcasecmp(value, "on") ||
            !strcasecmp(value, "yes"))
            strcpy(norm, "1");
        else if (!strcasecmp(value, "0") || !strcasecmp(value, "false") || !strcasecmp(value, "off") ||
                 !strcasecmp(value, "no"))
            strcpy(norm, "0");
        else ERR("%s: expected on/off, got '%s'", key, value);
        break;
    case SETTING_INT: {
        char *end;
        long v = strtol(value, &end, 10);
        if (end == value || *end) ERR("%s: '%s' is not a number", key, value);
        if (v < s->min || v > s->max) ERR("%s: %ld is outside %d..%d", key, v, s->min, s->max);
        if (s->step > 1) v = s->min + (v - s->min + s->step / 2) / s->step * s->step;
        ksnprintf(norm, sizeof(norm), "%ld", v);
        break;
    }
    case SETTING_TEXT: {
        size_t len = strlen(value);
        int maxc = s->max > 0 ? s->max : 63;
        if (len > (size_t)maxc) ERR("%s: at most %d characters", key, maxc);
        for (const char *c = value; *c; c++)
            if (*c == '\n' || *c == '\r' || *c == '\t') ERR("%s: no line breaks or tabs", key);
        ksnprintf(norm, sizeof(norm), "%s", value);
        break;
    }
    case SETTING_ENUM: {
        struct setting_option *opts = malloc(SETTINGS_MAX_OPTIONS * sizeof(*opts));
        if (!opts) ERR("out of memory");
        int n = settings_options(s, opts, SETTINGS_MAX_OPTIONS);
        bool ok = false;
        for (int i = 0; i < n && !ok; i++) ok = !strcmp(opts[i].value, value);
        free(opts);
        if (!ok) ERR("%s: '%s' is not one of the options", key, value);
        ksnprintf(norm, sizeof(norm), "%s", value);
        break;
    }
    default:
        ERR("%s cannot be set", key);
    }
    if (!(s->flags & SETTING_VOLATILE)) {
        config_set(key, norm);
        if (config_save(CONFIG_PATH) < 0) LOGW("could not save %s", CONFIG_PATH);
    }
    if (s->apply) s->apply(norm);
    LOGI("%s = %s%s", key, (s->flags & SETTING_SECRET) ? (norm[0] ? "(set)" : "(empty)") : norm,
         (s->flags & SETTING_RESTART) ? " (after restart)" : "");
    for (unsigned i = 0; i < ARRAY_SIZE(listeners); i++)
        if (listeners[i]) listeners[i](key, norm);
    return 0;
}

int settings_action(const char *key, char *err, size_t errlen)
{
    const struct setting *s = settings_find(key);
    if (!s || s->type != SETTING_ACTION || !s->action) ERR("'%s' is not an action", key);
    LOGI("action %s", key);
    if (s->action() < 0) ERR("%s failed", key);
    return 0;
}

void settings_init(void)
{
    int applied = 0;
    /* 0.2.0 stored a fixed UTC offset; carry it over as the matching zone. */
    if (!config_get("time.zone", NULL) && config_get("time.utc_offset", NULL)) {
        const struct tz_city *c = tz_current();
        config_set("time.zone", c->id);
        config_save(CONFIG_PATH);
        LOGI("time zone: migrated time.utc_offset to %s (%s)", c->id, c->city);
    }
    LOGI("time zone: %s (%s), rule %s", tz_current()->id, tz_current()->city, tz_current()->rule);
    for (unsigned i = 0; i < ARRAY_SIZE(table); i++) {
        const struct setting *s = &table[i];
        if (!s->apply || (s->flags & SETTING_VOLATILE) || s->apply == apply_light) continue;
        s->apply(config_get(s->key, s->def ? s->def : ""));
        applied++;
    }
    apply_light(NULL);
    LOGI("%d settings in %d categories; %d applied at boot", (int)ARRAY_SIZE(table),
         (int)ARRAY_SIZE(categories), applied + 1);
    i18n_load_system();
}
