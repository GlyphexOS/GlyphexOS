/*
 * GlyphexOS - system settings registry (see include/glyphex/settings.h).
 *
 * To add a setting: add a row to the table below (and, if it needs to do
 * something when changed, an apply function). Every home manager shows it
 * automatically.
 */
#define LOG_TAG "settings"
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/frontlight.h>
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/power.h>
#include <glyphex/powermon.h>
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
#include <glyphex/kernel.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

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
    if (s.full) return ksnprintf(b, n, "Fully charged");
    if (s.charging) return ksnprintf(b, n, "Charging (%d mA)", s.current_ma);
    if (s.usb) return ksnprintf(b, n, "Connected to USB, not charging");
    if (s.minutes_left >= 0)
        return ksnprintf(b, n, "On battery, about %d h %02d min left at the current use",
                         s.minutes_left / 60, s.minutes_left % 60);
    return ksnprintf(b, n, "On battery");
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
static int info_wifi(char *b, size_t n)
{
    return ksnprintf(b, n, "Realtek RTL8189FS detected; Wi-Fi is not supported yet");
}
static int info_version(char *b, size_t n)
{
    return ksnprintf(b, n, "%s %s \"%s\"", GLYPHEX_NAME, GLYPHEX_VERSION, GLYPHEX_CODENAME);
}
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
    uint32_t s = uptime_ms() / 1000;
    return ksnprintf(b, n, "%lu h %02lu min", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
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
    return ksnprintf(b, n, "%s, %d %s %d, %s (%s%s)", wd[t.wday % 7], t.mday, mo[(t.mon + 11) % 12], t.year,
                     clock, off, dst ? ", daylight saving time" : "");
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
static int act_restart(void) { if (!hooks.restart) return -1; hooks.restart(); return 0; }
static int act_power_off(void) { if (!hooks.power_off) return -1; hooks.power_off(); return 0; }

/* ------------------------------------------------------------ dynamic options */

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
#define FORMAT_ROW(f, lbl) S(.key = "reading.manager." #f, .category = "readers", .label = lbl,      \
      .help = "Reading manager for these files.", .type = SETTING_ENUM, .options_fn = opts_##f,    \
      .def = "auto", .flags = SETTING_ADVANCED * 0)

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
    if (!k) ksnprintf(b, n, "None. Copy reading managers (.gxa) into /home/reader/Readers.");
    return (int)strlen(b);
}

/* ------------------------------------------------------------ the registry */

static const struct setting_category categories[] = {
    { "display", "Display & light", "light", "Front light, screen refresh and orientation" },
    { "reading", "Reading", "book", "Fonts, layout and page turning in books and comics" },
    { "readers", "Reading managers", "book", "Which reading manager opens each kind of file" },
    { "power", "Power & battery", "battery", "Sleep, power off and battery status" },
    { "time", "Date & time", "clock", "Clock, time zone and format" },
    { "device", "Device", "device", "Home manager, touch screen, restart" },
    { "storage", "Storage", "storage", "Space used by books and apps" },
    { "network", "Wi-Fi & sync", "wifi", "Wireless connections" },
    { "about", "About", "info", "Software and hardware information" },
};

static const struct setting_option o_refresh[] = {
    { "1", "Every page" }, { "2", "Every 2 pages" }, { "3", "Every 3 pages" }, { "4", "Every 4 pages" },
    { "5", "Every 5 pages" }, { "6", "Every 6 pages" }, { "10", "Every 10 pages" },
    { "20", "Every 20 pages" }, { "0", "Never" }, { 0, 0 } };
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
    { "logo", "GlyphexOS logo and battery" }, { "current", "Keep the current page" },
    { "blank", "Blank" }, { 0, 0 } };
static const struct setting_option o_countdown[] = {
    { "0", "Start immediately" }, { "2", "2 seconds" }, { "3", "3 seconds" }, { "5", "5 seconds" },
    { "10", "10 seconds" }, { "-1", "Always wait" }, { 0, 0 } };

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
    S(.key = "reading.comic_direction", .category = "reading", .label = "Comic page order",
      .help = "Which way pages turn in comics and manga.", .type = SETTING_ENUM, .options = o_comic_dir,
      .def = "auto"),
    S(.key = "reading.comic_fit", .category = "reading", .label = "Comic page size",
      .help = "Show whole pages, or fill the screen width and scroll.", .type = SETTING_ENUM,
      .options = o_comic_fit, .def = "page"),
    S(.key = "reading.continue_series", .category = "reading", .label = "Continue the series",
      .help = "At the end of a chapter or book, offer the next one in the series (manga chapters open directly).",
      .type = SETTING_BOOL, .def = "1"),
    /* Reading managers */
    S(.key = "reading.managers", .category = "readers", .label = "Installed", .type = SETTING_INFO,
      .info = info_readers),
    S(.key = "reading.manager", .category = "readers", .label = "Default reading manager",
      .help = "Opens every format it supports, unless a format below says otherwise.",
      .type = SETTING_ENUM, .options_fn = opts_default_reader, .def = READING_BUNDLED),
    FORMAT_ROW(epub, "EPUB books"), FORMAT_ROW(kepub, "Kobo EPUB (KEPUB)"), FORMAT_ROW(mobi, "Kindle MOBI / AZW"),
    FORMAT_ROW(azw3, "Kindle AZW3 (KF8)"), FORMAT_ROW(fb2, "FictionBook (FB2)"), FORMAT_ROW(pdf, "PDF documents"),
    FORMAT_ROW(cbz, "Comics (CBZ)"), FORMAT_ROW(cbr, "Comics (CBR)"), FORMAT_ROW(txt, "Text files"),
    FORMAT_ROW(html, "Web pages (HTML)"), FORMAT_ROW(rtf, "Rich Text (RTF)"), FORMAT_ROW(image, "Pictures"),
    /* Power & battery */
    S(.key = "battery.level", .category = "power", .label = "Battery", .type = SETTING_INFO,
      .info = info_battery_level),
    S(.key = "battery.status", .category = "power", .label = "Status", .type = SETTING_INFO,
      .info = info_battery_status),
    S(.key = "power.sleep_after", .category = "power", .label = "Go to sleep",
      .help = "Sleep after this long without use. Press the power button to wake.",
      .type = SETTING_ENUM, .options = o_sleep, .def = "10"),
    S(.key = "power.off_after", .category = "power", .label = "Power off",
      .help = "Switch off completely after sleeping this long.", .type = SETTING_ENUM, .options = o_off,
      .def = "24"),
    S(.key = "power.sleep_cover", .category = "power", .label = "Sleep cover",
      .help = "Sleep when a magnetic cover is closed and wake when it opens.", .type = SETTING_BOOL,
      .def = "1"),
    S(.key = "power.sleep_screen", .category = "power", .label = "Sleep screen",
      .help = "What the screen shows while sleeping.", .type = SETTING_ENUM, .options = o_sleep_screen,
      .def = "logo"),
    S(.key = "battery.details", .category = "power", .label = "Battery details", .type = SETTING_INFO,
      .info = info_battery_details, .flags = SETTING_ADVANCED),
    S(.key = "led.heartbeat", .category = "power", .label = "Status LED heartbeat",
      .help = "Blink the white LED every 3 s while running (diagnostics).", .type = SETTING_BOOL,
      .def = "1", .flags = SETTING_ADVANCED, .apply = apply_led),
    /* Date & time */
    S(.key = "time.now", .category = "time", .label = "Current time", .type = SETTING_INFO, .info = info_now),
    S(.key = "time.24h", .category = "time", .label = "24-hour clock", .help = "Show 13:00 instead of 1:00 PM.",
      .type = SETTING_BOOL, .def = "1"),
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
      .help = "How long the boot menu waits before starting the home manager.", .type = SETTING_ENUM,
      .options = o_countdown, .def = "3"),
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
    /* Storage */
    S(.key = "storage.space", .category = "storage", .label = "Space", .type = SETTING_INFO, .info = info_storage),
    S(.key = "storage.books", .category = "storage", .label = "Books", .type = SETTING_INFO, .info = info_books),
    S(.key = "storage.apps", .category = "storage", .label = "Installed", .type = SETTING_INFO, .info = info_apps),
    /* Wi-Fi */
    S(.key = "network.wifi", .category = "network", .label = "Wi-Fi", .type = SETTING_INFO, .info = info_wifi),
    /* About */
    S(.key = "about.version", .category = "about", .label = "Software", .type = SETTING_INFO, .info = info_version),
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
int settings_count(void) { return (int)ARRAY_SIZE(table); }
const struct setting *settings_at(int i) { return (i >= 0 && i < (int)ARRAY_SIZE(table)) ? &table[i] : NULL; }

const struct setting *settings_find(const char *key)
{
    for (unsigned i = 0; i < ARRAY_SIZE(table); i++)
        if (!strcmp(table[i].key, key)) return &table[i];
    return NULL;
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
    char norm[64];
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
    LOGI("%s = %s%s", key, norm, (s->flags & SETTING_RESTART) ? " (after restart)" : "");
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
}
