/*
 * Host test of the sleep rules that went wrong on the device in 0.10/0.11
 * (logs of 2026-12-16):
 *   - the lock screen ignored the cover: a magnetic cover that opened and
 *     closed again left the reader awake; at the start it also ignored the
 *     power button and switched the reader off after 5 minutes;
 *   - an empty battery during sleep counted as "cannot wake from STOP" and
 *     switched the reader to the lightest sleep for good.
 */
#define GLYPHEX_IO_H                    /* registers: a small model instead of memory */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define BIT(n) (1u << (n))
static uint32_t lpgpr;
static uint32_t readl(uintptr_t a) { return a == 0x020CC068u ? lpgpr : a == 0x020CC038u ? 1 : 0; }
static void writel(uint32_t v, uintptr_t a) { if (a == 0x020CC068u) lpgpr = v; }
static void udelay(unsigned us) { (void)us; }

#define uptime_ms stub_uptime_ms
#include <glyphex/time.h>
#undef uptime_ms
struct ktm { int year, mon, mday, hour, min, sec, wday; };
void unix_to_ktm(uint64_t t, struct ktm *k);
static uint32_t now_ms;
static uint32_t uptime_ms(void) { return now_ms; }

#include "suspend_head.c"
#undef LOG_TAG
#include "../../userspace/ui/lockscreen.c"

int g_log_errors;
static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* ---- suspend.c's neighbours */
static struct soc_info si;
static uint8_t poff;
static char marker[64];
const struct soc_info *soc_info(void) { return &si; }
uint8_t rc5t619_poweroff_history(void) { return poff; }
ssize_t vfs_read_file(const char *p, void *b, size_t n)
{
    size_t l = strlen(marker);
    if (!l) return -1;
    memcpy(b, marker, l); return (ssize_t)l;
}
int vfs_unlink(const char *p) { marker[0] = 0; return 0; }

static void last_sleep(const char *what, const char *depth, uint32_t crumb_reg, uint8_t hist, uint16_t wrsr, int want)
{
    ksnprintf(marker, sizeof(marker), "%s 2026-12-15 19:39:35 UTC", depth);
    lpgpr = crumb_reg;
    poff = hist;
    si.wdog_wrsr = wrsr;
    int r = pm_check_last_sleep();
    CHECK(r == want, "%s: pm_check_last_sleep = %d, wanted %d", what, r, want);
    CHECK(!marker[0] && !lpgpr, "%s: the record was not cleared", what);
}

/* ---- the lock screen's neighbours */
static bool closed, sleep_cover = true;
static int gauge = 53, shown = -1, drawn;
bool powermon_status(struct pm_status *st) { memset(st, 0, sizeof(*st)); st->valid = true; st->percent = gauge; return true; }
static struct { uint32_t at; int type; } script[16];     /* type: an input event, or 100 = cover opens, 101 = cover closes silently */
static int nscript, pos;
bool cover_closed(void) { return closed; }
bool input_wait(struct input_event *ev, uint32_t timeout)
{
    uint32_t end = now_ms + timeout;
    while (pos < nscript && script[pos].at <= end) {
        if (script[pos].at > now_ms) now_ms = script[pos].at;
        int t = script[pos++].type;
        if (t == 102) { gauge = 51; continue; }      /* the fuel gauge catches up after a wake */
        if (t == 100 || t == EV_COVER_OPENED) closed = false;
        if (t == 101 || t == EV_COVER_CLOSED) closed = true;
        if (t >= 100) continue;
        memset(ev, 0, sizeof(*ev));
        ev->type = (uint8_t)t;
        return true;
    }
    now_ms = end;
    return false;
}
int settings_get_int(const char *k, int d) { return !strcmp(k, "power.sleep_cover") ? sleep_cover : d; }
int users_list(struct user_info *u, int max)
{
    memset(u, 0, sizeof(*u)); strcpy(u->name, "a"); strcpy(u->display, "A"); u->lock = ULOCK_PIN; return 1;
}
int users_unlock(const char *n, const char *s, char *e, size_t l) { return -1; }
uint32_t users_wait_seconds(const char *n) { return 0; }
int users_failures(const char *n) { return 0; }
struct gfx_image *users_avatar_load(const char *n, int s) { return NULL; }
void users_avatar_draw(const struct gfx_image *i, int x, int y, int r, int b) {}
bool screens_draw_picture(const char *w, int f) { return false; }
void screens_text(const char *w, char *o, size_t n) { o[0] = 0; }
int ui_draw_battery(int x, int y) { shown = gauge; drawn++; return 0; }
bool ui_hit(const struct rect *r, int x, int y, int m) { return false; }
void unix_to_ktm(uint64_t t, struct ktm *k) { memset(k, 0, sizeof(*k)); }
int64_t tz_local(int64_t t) { return t; }
int fb_width(void) { return 1072; }
int fb_height(void) { return 1448; }
void fb_clear(uint8_t g) {}
void fb_fill_rect(int x, int y, int w, int h, uint8_t g) {}
void fb_fill_circle(int x, int y, int r, uint8_t g) {}
void fb_circle(int x, int y, int r, int t, uint8_t g) {}
void fb_refresh(enum fb_refresh_kind k) {}
int fb_refresh_sync(enum fb_refresh_kind k) { return 0; }
const struct pfont *gfx_font(const char *n, int s, bool b) { return NULL; }
int gfx_line_height(const struct pfont *f) { return 30; }
int gfx_text(int x, int y, const struct pfont *f, const char *t, uint8_t g) { return 0; }
int gfx_text_width(const struct pfont *f, const char *t) { return 10; }
int gfx_text_wrap(int x, int y, const struct pfont *f, const char *t, int w, int l, int n, uint8_t g, bool d) { return 0; }
void gfx_line(int a, int b, int c, int d, int w, uint8_t g) {}
void gfx_rrect(int x, int y, int w, int h, int r, int t, uint8_t g) {}
void gfx_fill_rrect(int x, int y, int w, int h, int r, uint8_t g) {}
bool gfx_set_mono(bool on) { return false; }
int notify_unread(void) { return 0; }
const char *i18n_tr(const char *t) { return t; }
void gfx_image_free(struct gfx_image *i) {}
void mbedtls_platform_zeroize(void *b, size_t n) { memset(b, 0, n); }

static bool wake_press;                 /* what init's hook says about the first press */
static bool hook(const struct input_event *ev) { bool r = wake_press; wake_press = false; return r; }

#define RUN(boot, start_closed, ...) ({ \
    static const struct { uint32_t at; int type; } sc[] = { __VA_ARGS__ }; \
    memcpy(script, sc, sizeof(sc)); nscript = (int)ARRAY_SIZE(sc); pos = 0; now_ms = 0; closed = start_closed; \
    char who[33]; lockscreen_run("a", boot, true, who, sizeof(who), NULL, 0); })

int main(void)
{
    /* how the next start judges the last sleep */
    uint32_t dsm = 0x5C300022u, stop = 0x5C000007u, done = 0x5C30000Bu;
    /* the register values are the ones in the logs of the device */
    last_sleep("battery empty in WAIT (2026-12-16)", "WAIT", 0, 0x04, 0x10, -1);
    last_sleep("battery empty in STOP (2026-12-15)", "STOP", 0, 0x04, 0x10, -1);
    last_sleep("button held 10 s in STOP (2026-12-11)", "STOP", 0, 0x01, 0x10, -1);
    last_sleep("button held 10 s in OFF", "OFF", 0, 0x01, 0x10, PM_DEPTH_OFF);
    last_sleep("the PMIC switched off in DEEP", "DEEP", 0, 0x20, 0x10, PM_DEPTH_DEEP);
    last_sleep("watchdog restart from OFF", "OFF", dsm, 0x10, 0x02, PM_DEPTH_OFF);
    last_sleep("the same, the battery was empty some time before", "OFF", dsm, 0x04, 0x02, PM_DEPTH_OFF);
    last_sleep("the same, the button was held some time before", "OFF", dsm, 0x01, 0x02, PM_DEPTH_OFF);
    last_sleep("memory changed in DEEP", "DEEP", 0x5C200026u, 0x10, 0x01, PM_DEPTH_DEEP);
    last_sleep("watchdog restart from STOP", "STOP", stop, 0x10, 0x02, PM_DEPTH_STOP);
    last_sleep("watchdog restart that cleared SNVS", "OFF", 0, 0x10, 0x02, PM_DEPTH_OFF);
    last_sleep("restart after a good wake", "OFF", done, 0x10, 0x01, -1);
    CHECK(pm_check_last_sleep() == -1, "no sleep recorded");
    CHECK(pm_depth_safer(PM_DEPTH_OFF) == PM_DEPTH_DEEP && pm_depth_safer(PM_DEPTH_DEEP) == PM_DEPTH_STOP &&
          pm_depth_safer(PM_DEPTH_STOP) == PM_DEPTH_WAIT, "order of the depths");

    /* the lock screen */
    lockscreen_set_power_hook(hook);
    int r;
    /* 0.14.2: the percentage follows the gauge while the lock screen is up */
    gauge = 53; drawn = 0;
    r = RUN(false, false, { 5000, 102 }, { 9000, EV_POWER_SHORT });
    CHECK(r == LS_SLEEP && shown == 51 && drawn == 2, "lock screen battery: shows %d%% after %d draws", shown, drawn);
    for (int boot = 0; boot < 2; boot++) {
        r = RUN(boot, false, { 2000, EV_COVER_CLOSED });
        CHECK(r == LS_SLEEP && now_ms < 4000, "boot %d: cover closed: %d after %u ms", boot, r, now_ms);
        r = RUN(boot, true, { 500, 100 }, { 2500, 101 });
        CHECK(r == LS_SLEEP && now_ms < 5000, "boot %d: opened and closed without events: %d after %u ms", boot, r, now_ms);
        r = RUN(boot, false, { 3000, EV_POWER_SHORT });
        CHECK(r == LS_SLEEP && now_ms == 3000, "boot %d: power button: %d after %u ms", boot, r, now_ms);
        r = RUN(boot, false, { 1u << 30, EV_TOUCH_DOWN });
        CHECK(r == LS_SLEEP && now_ms < 60000, "boot %d: left alone: %d after %u ms", boot, r, now_ms);
        r = RUN(boot, true, { 1u << 30, EV_TOUCH_DOWN });
        CHECK(r == LS_SLEEP && now_ms < 20000, "boot %d: woken under a closed cover: %d after %u ms", boot, r, now_ms);
    }
    /* an old "closed" event of the sleep that just ended, the cover is open */
    r = RUN(false, false, { 100, EV_TOUCH_MOVE }, { 200, EV_POWER_SHORT });
    CHECK(r == LS_SLEEP && now_ms == 200, "control");
    wake_press = true;
    r = RUN(false, false, { 200, EV_POWER_SHORT }, { 9000, EV_POWER_SHORT });
    CHECK(now_ms == 9000, "the release of the wake press sent it back to sleep (%u ms)", now_ms);
    sleep_cover = false;
    r = RUN(false, false, { 2000, EV_COVER_CLOSED });
    CHECK(now_ms > 30000, "cover not used, but it put the reader to sleep after %u ms", now_ms);
    printf("sleep_test: %s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
