/*
 * gxsim - run a GlyphexOS package (app or home manager) on a PC.
 *
 *   gxsim <sysroot> <package.gxa> <script> <out-dir>
 *
 * The real Lua API (userspace/runtime/lapi*.c), graphics, settings, package
 * and library code run on the host against <sysroot>, a directory laid out
 * like the device's root file system (/home/reader/Books, /etc/...). Input
 * comes from a script; screenshots are written as PGM files.
 *
 * Script commands (one per line, '#' comments):
 *   wait <ms>                 let time pass (timers fire; simulated time, instant)
 *   sleep <ms>                the same in real time (for network requests)
 *   tap <x> <y>               a tap at portrait coordinates
 *   long <x> <y>              a long press
 *   swipe left|right|up|down  a swipe across the middle of the screen
 *   drag <x0> <y0> <x1> <y1>  down, moves, up
 *   battery                   battery-changed event
 *   shot <name>               write <out-dir>/<name>.pgm
 * When the script ends the package gets a "quit" event.
 * See docs/sdk/simulator.md.
 */
#define LOG_TAG "gxsim"
#include <glyphex/kernel.h>
#include <glyphex/update.h>
#include <glyphex/paths.h>
#include <glyphex/reading.h>
#include "runtime_internal.h"
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/devfs.h>
#include <glyphex/gfx.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/powermon.h>
#include <glyphex/power.h>
#include <glyphex/frontlight.h>
#include <glyphex/soc.h>
#include <glyphex/hwstatus.h>
#include <glyphex/time.h>
#include <glyphex/ui.h>
#include <glyphex/wifi.h>

#include "lualib.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

static char root[512];
static const char *outdir;
static uint64_t now_us = 5000000;
static FILE *script;
static int shots;

const char g_build_info[] = "gxsim host build";
volatile int g_kernel_panicking;
int gx_exit_sentinel_unused;

/* ------------------------------------------------------------ host plumbing */

/* Device paths (/home/reader, /etc, /usr, /var) live under the sysroot;
 * any other path is a host path and is used as is. */
static const char *P(const char *path, char *buf, size_t n)
{
    static const char *const dev[] = { "/home/reader", "/etc/", "/usr/", "/var/", "/boot/", "/bin/", "/lib/", "/mnt/", NULL };
    if (!path || path[0] != '/') return path;
    /* the card's top folders themselves (Settings > Storage walks from "/") */
    static const char *const top[] = { "/", "/home", "/etc", "/usr", "/var", "/boot", "/bin", "/lib", "/tmp", "/mnt", NULL };
    for (int i = 0; top[i]; i++)
        if (!strcmp(path, top[i])) { snprintf(buf, n, "%s%s", root, path); return buf; }
    /* /home/<user> of the simulated card (the setup may rename reader): only
     * when that home exists in the sysroot, so host paths like /home/me/... stay */
    if (!strncmp(path, "/home/", 6) && strncmp(path, "/home/reader", 12)) {
        const char *e = strchr(path + 6, '/');
        size_t l = e ? (size_t)(e - path) : strlen(path);
        char probe[1024];
        snprintf(probe, sizeof(probe), "%s%.*s", root, (int)l, path);
        if (l > 6 && access(probe, F_OK) == 0) { snprintf(buf, n, "%s%s", root, path); return buf; }
    }
    for (int i = 0; dev[i]; i++)
        if (!strncmp(path, dev[i], strlen(dev[i]))) { snprintf(buf, n, "%s%s", root, path); return buf; }
    return path;
}

const char *sim_map_path(const char *p, char *buf, size_t n) { return P(p, buf, n); }

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, flags);
    int mode = va_arg(ap, int);
    va_end(ap);
    return __real_open(P(path, b, sizeof(b)), flags, mode);
}
int __real_stat(const char *path, struct stat *st);
int __wrap_stat(const char *path, struct stat *st) { char b[1024]; return __real_stat(P(path, b, sizeof(b)), st); }
FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode) { char b[1024]; return __real_fopen(P(path, b, sizeof(b)), mode); }
FILE *__real_fopen64(const char *path, const char *mode);
FILE *__wrap_fopen64(const char *path, const char *mode) { char b[1024]; return __real_fopen64(P(path, b, sizeof(b)), mode); }
int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode) { char b[1024]; return __real_mkdir(P(path, b, sizeof(b)), mode); }
int __real_unlink(const char *path);
int __wrap_unlink(const char *path) { char b[1024]; return __real_unlink(P(path, b, sizeof(b))); }
int __real_rename(const char *a, const char *b);
int __wrap_rename(const char *a, const char *b)
{
    char x[1024], y[1024];
    return __real_rename(P(a, x, sizeof(x)), P(b, y, sizeof(y)));
}

void klog(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%6.2f] %c %s: ", now_us / 1e6, "...EW.ID"[level & 7], tag ? tag : "?");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
void klog_hexdump(int l, const char *t, const char *x, const void *d, size_t n) { (void)l; (void)t; (void)x; (void)d; (void)n; }
void klog_sync(void) {}
int klog_switch_file(const char *path) { (void)path; return -1; }
int klog_recent_errors(char out[][96], int max) { (void)out; (void)max; return 0; }
void panic(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); abort(); }
bool sched_running(void) { return false; }
void kmutex_init(kmutex_t *m) { (void)m; }
void kmutex_lock(kmutex_t *m) { (void)m; }
bool kmutex_trylock(kmutex_t *m) { (void)m; return true; }
void kmutex_unlock(kmutex_t *m) { (void)m; }
size_t heap_used(void) { return 3u << 20; }
size_t heap_total(void) { return 435u << 20; }

uint64_t uptime_us(void) { return now_us; }
void msleep(uint32_t ms) { now_us += ms * 1000ull; }
void udelay(uint32_t us) { now_us += us; }
void mdelay(uint32_t ms) { now_us += ms * 1000ull; }
static int64_t wall_offset;
/* the wall clock follows the simulated time (script waits move it forward) */
uint64_t time_wallclock(void)
{
    static uint64_t start;
    if (!start) start = (uint64_t)time(NULL) - now_us / 1000000ull;
    return start + now_us / 1000000ull + wall_offset;
}
bool time_wallclock_valid(void) { return true; }
void time_set_wallclock(uint64_t s) { wall_offset = (int64_t)s - (int64_t)time(NULL); }
uint64_t ktm_to_unix(const struct ktm *t)
{
    struct tm tm = { .tm_year = t->year - 1900, .tm_mon = t->mon - 1, .tm_mday = t->mday,
                     .tm_hour = t->hour, .tm_min = t->min, .tm_sec = t->sec };
    return (uint64_t)timegm(&tm);
}
void unix_to_ktm(uint64_t s, struct ktm *t)
{
    time_t tt = (time_t)s;
    struct tm tm;
    gmtime_r(&tt, &tm);
    *t = (struct ktm){ tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday };
}

/* FreeRTOS stand-ins: the simulator runs one package in the main thread. */
BaseType_t xTaskCreate(void (*f)(void *), const char *n, uint32_t s, void *a, UBaseType_t p, TaskHandle_t *h)
{ (void)f; (void)n; (void)s; (void)a; (void)p; if (h) *h = NULL; return pdPASS; }
void vTaskDelay(TickType_t t) { now_us += t * 1000ull; }
void vTaskDelete(TaskHandle_t t) { (void)t; }
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 0; }
BaseType_t xTaskNotifyGive(TaskHandle_t h) { (void)h; return pdPASS; }
QueueHandle_t xQueueCreate(UBaseType_t l, UBaseType_t s) { (void)l; (void)s; return (void *)1; }
BaseType_t xQueueSend(QueueHandle_t q, const void *i, TickType_t t) { (void)q; (void)i; (void)t; return pdTRUE; }
BaseType_t xQueueSendToFront(QueueHandle_t q, const void *i, TickType_t t) { (void)q; (void)i; (void)t; return pdTRUE; }
BaseType_t xQueueReceive(QueueHandle_t q, void *i, TickType_t t) { (void)q; (void)i; (void)t; return pdFALSE; }
BaseType_t xQueuePeek(QueueHandle_t q, void *i, TickType_t t) { (void)q; (void)i; (void)t; return pdFALSE; }
void vQueueDelete(QueueHandle_t q) { (void)q; }

/* ------------------------------------------------------------ VFS on the host */

struct vfs_dir { DIR *d; };
int vfs_opendir(const char *path, vfs_dir_t **out)
{
    char b[1024];
    DIR *d = opendir(P(path, b, sizeof(b)));
    if (!d) return -ENOENT;
    struct vfs_dir *v = malloc(sizeof(*v));
    v->d = d;
    *out = (vfs_dir_t *)v;
    return 0;
}
int vfs_readdir(vfs_dir_t *dir, struct vfs_dirent *de)
{
    struct dirent *e = readdir(((struct vfs_dir *)dir)->d);
    if (!e) return 0;
    snprintf(de->name, sizeof(de->name), "%s", e->d_name);
    de->type = e->d_type == DT_DIR ? 4 : 8;
    return 1;
}
int vfs_closedir(vfs_dir_t *dir) { closedir(((struct vfs_dir *)dir)->d); free(dir); return 0; }
int vfs_mkdir_p(const char *path, mode_t mode)
{
    char b[1024];
    snprintf(b, sizeof(b), "%s", P(path, (char[1024]){0}, 1024));
    for (char *p = b + strlen(root) + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(b, mode); *p = '/'; }
    mkdir(b, mode);
    return 0;
}
ssize_t vfs_read_file(const char *path, void *buf, size_t max)
{
    char b[1024];
    int fd = __real_open(P(path, b, sizeof(b)), O_RDONLY);
    if (fd < 0) return -ENOENT;
    ssize_t n = read(fd, buf, max);
    close(fd);
    return n;
}
int vfs_write_file(const char *path, const void *buf, size_t len, bool append)
{
    char b[1024];
    int fd = __real_open(P(path, b, sizeof(b)), O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) return -EIO;
    ssize_t n = write(fd, buf, len);
    close(fd);
    return n == (ssize_t)len ? 0 : -EIO;
}
int vfs_statfs(const char *path, struct vfs_statfs *st)
{
    (void)path;
    st->block_size = 4096; st->blocks = 65536; st->blocks_free = 60000; st->files = 65536; st->files_free = 65000;
    return 0;
}
int vfs_unlink(const char *path) { char b[1024]; return unlink(P(path, b, sizeof(b))); }
int vfs_rmdir(const char *path) { char b[1024]; return rmdir(P(path, b, sizeof(b))); }
int devfs_register(const char *name, int kind, const struct dev_ops *ops, void *dev, mode_t perm) { (void)name; (void)kind; (void)ops; (void)dev; (void)perm; return 0; }

/* ------------------------------------------------------------ device stand-ins */

static int light_w, light_c;
bool frontlight_present(void) { return true; }
int frontlight_set(uint8_t w, uint8_t c) { light_w = w; light_c = c; return 0; }
int frontlight_set_level(int p, int warmth)
{
    struct fl_levels l;
    fl_curve_lookup(p, warmth, &l);
    return frontlight_set(l.brt_warm, l.brt_cold);
}
void frontlight_get(uint8_t *w, uint8_t *c) { *w = (uint8_t)light_w; *c = (uint8_t)light_c; }
static struct pm_status bat = { true, 58, 3846, -74, -284, false, false, false, 640, "charger off" };
bool powermon_status(struct pm_status *st) { *st = bat; return true; }
int rc5t619_read_battery(struct battery_info *bi)
{
    memset(bi, 0, sizeof(*bi));
    bi->percent = bat.percent; bi->voltage_mv = bat.voltage_mv; bi->current_ma = bat.current_ma;
    bi->temp_dc = 251; bi->full_mah = 1385; bi->remain_mah = 800;
    return 0;
}
int rc5t619_rtc_write(const struct ktm *t) { (void)t; return 0; }
void led_heartbeat_start(void) {}
void led_heartbeat_stop(void) {}
static struct soc_info si = { .uid = { 0x677fa1d6, 0x1f4351d2 } };
const struct soc_info *soc_info(void) { return &si; }
const char *soc_name(void) { return "i.MX6SLL"; }
static struct waveform_info wfi = { .loaded = true, .wf_version = 0x27, .wf_subversion = 1 };
const struct waveform_info *waveform_info(void) { return &wfi; }
int epdc_temperature(void) { return 24; }
const uint8_t *epdc_panel_image(void) { return 0; }
int epdc_adopt_image(const uint8_t *i) { (void)i; return -1; }
bool epdc_ready(void) { return true; }
static int nupd;
int epdc_update(const uint8_t *s, int x, int y, int w, int h, enum wf_role r, bool f)
{ (void)s; (void)x; (void)y; (void)w; (void)h; (void)r; (void)f; nupd++; return 0; }
uint32_t epdc_count_changed(const uint8_t *s, int x, int y, int w, int h) { (void)s; (void)x; (void)y; return (uint32_t)(w * h); }
bool epdc_region_is_bw(const uint8_t *s, int x, int y, int w, int h, bool *p) { (void)s; (void)x; (void)y; (void)w; (void)h; *p = false; return false; }
void epdc_set_power_off_delay(uint32_t ms) { (void)ms; }
bool epdc_busy(void) { return false; }
void epdc_poll_idle(void) {}
void epdc_power_off_idle(void) {}
const char *waveform_role_name(enum wf_role r) { (void)r; return "GL16"; }

/* boot menu preview needs these */
bool input_wait(struct input_event *ev, uint32_t t) { (void)ev; (void)t; return false; }
void input_post(const struct input_event *ev) { (void)ev; }
void touchtest_run(void) {}
bool cover_closed(void) { return false; }
void session_note_activity(void) {}
bool ui_hit_any_orientation(const struct rect *r, uint16_t x, uint16_t y, int m) { (void)r; (void)x; (void)y; (void)m; return false; }
void system_shutdown(const char *why) { (void)why; exit(0); }
void system_restart(void) { exit(0); }
/* the boot menu's connection row (userspace/init.c on the device) */
int  system_usb_state(void) { return 0; }
void system_usb_share(void) {}
bool system_safe_mode(void) { return getenv("GXSIM_SAFE_MODE") != NULL; }
void panic_note_stable(void) {}
int klog_recent_errors_unused;

/* session / runtime pieces the API calls */
bool session_sleeping(void) { return false; }
void runtime_keepalive(void) {}
void session_sleep(void) { klog(KLOG_INFO, "gxsim", "(sleep requested)"); }
void session_request_boot_menu(void) { klog(KLOG_INFO, "gxsim", "(boot menu requested)"); }
/* events from the system (settings, Wi-Fi) are queued for the package */
static struct gx_event evq[16];
static int evq_n;
void session_broadcast(const struct gx_event *ev) { if (evq_n < 16) evq[evq_n++] = *ev; }
static void sim_setting_changed(const char *key, const char *value)
{
    (void)value;
    struct gx_event ev = { .type = GXE_SETTING, .time = (uint32_t)(now_us / 1000) };
    snprintf(ev.key, sizeof(ev.key), "%s", key);
    session_broadcast(&ev);
}
int frontlight_self_test(void) { return 0; }
bool proc_is_running(const char *id) { (void)id; return false; }
int runtime_stop_background(const char *id, const char *why, uint32_t ms) { (void)id; (void)why; (void)ms; return 0; }
void runtime_packages_changed(void) {}
void vfs_set_home_alias(const char *h) { (void)h; }
int vfs_stat(const char *path, struct stat *st) { return stat(path, st) < 0 ? -errno : 0; }
int vfs_rename(const char *a, const char *b) { return rename(a, b) < 0 ? -errno : 0; }
int vfs_remove_tree(const char *path)
{
    char hp[1024], cmd[1100];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", P(path, hp, sizeof(hp)));
    return system(cmd) == 0 ? 0 : -1;
}

/* package failures (userspace/system/crash.c): GXSIM_FAILURES=n pretends the app failed n times */
int crash_count(const char *id, char *err, size_t n, uint32_t *when)
{
    (void)id; if (err && n) snprintf(err, n, "%s", getenv("GXSIM_FAILURES") ? "not responding (simulated)" : "");
    if (when) *when = 0;
    return getenv("GXSIM_FAILURES") ? atoi(getenv("GXSIM_FAILURES")) : 0;
}
int crash_reset_package(const char *id, char *moved, size_t n) { fprintf(stderr, "gxsim: reset %s\n", id); if (moved && n) moved[0] = 0; return 0; }
int runtime_background(struct gx_proc *p) { (void)p; fprintf(stderr, "gxsim: background (not simulated)\n"); return 0; }
int runtime_launch(const char *id, const char *arg, char *err, size_t n)
{
    (void)arg; (void)err; (void)n;
    klog(KLOG_INFO, "gxsim", "(launch %s - apps are not started in the simulator)", id);
    return 0;
}

/* ------------------------------------------------------------ the process */

static struct gx_proc proc;
int gx_exit_sentinel;

bool proc_is_foreground(const struct gx_proc *p) { (void)p; return true; }
int proc_timer_start(struct gx_proc *p, uint32_t ms, bool repeat)
{
    for (int i = 0; i < PROC_TIMERS; i++)
        if (!p->timers[i].id) {
            p->timers[i].id = ++p->next_timer;
            p->timers[i].due = (uint32_t)(now_us / 1000) + ms;
            p->timers[i].period = repeat ? (ms ? ms : 1) : 0;
            return p->timers[i].id;
        }
    return -1;
}
void proc_timer_stop(struct gx_proc *p, int id)
{
    for (int i = 0; i < PROC_TIMERS; i++) if (p->timers[i].id == id) p->timers[i].id = 0;
}

static void screenshot(const char *name)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.pgm", outdir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    struct rect vp;                      /* the whole screen, also below an app's top bar */
    bool had_vp = fb_get_viewport(&vp);
    fb_set_viewport(0, 0, 0, 0);
    int w = fb_width(), h = fb_height();
    if (had_vp) fb_set_viewport(vp.x, vp.y, vp.w, vp.h);
    fprintf(f, "P5 %d %d 255\n", w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int nx, ny;
            fb_to_native(x, y, &nx, &ny);
            fputc(fb_native()[ny * EPD_WIDTH + nx], f);
        }
    fclose(f);
    shots++;
    klog(KLOG_INFO, "gxsim", "screenshot %s", path);
}

static uint32_t wait_until_ms;           /* pending 'wait' end */
#ifdef GXSIM_APPS                         /* GlyphexOS-apps (tools/sim/Makefile) */
int luaopen_web(lua_State *L);           /* packages/browser/native/lapi_web.c */
int luaopen_matrix(lua_State *L);        /* packages/matrix/native/lapi_matrix.c */
int luaopen_dl(lua_State *L);            /* packages/downloads/native/lapi_dl.c */
int luaopen_revcore(lua_State *L), luaopen_checkcore(lua_State *L), luaopen_gocore(lua_State *L);     /* games */
int luaopen_comicconv(lua_State *L);     /* mangadl/native/conv.c */
int luaopen_biblecore(lua_State *L);     /* packages/bible/native/bible.c */
int luaopen_chesscore(lua_State *L);     /* chess/native/engine.c */
int luaopen_kdec(lua_State *L);          /* kdeconnect/native/kdec.c */
#endif
uint32_t net_sim_next_due(void);         /* net_sim.c: next simulated Wi-Fi step (0 = none) */
void net_sim_tick(uint32_t now_ms);
static int drag_step, drag_n = 8;
static int drag[4];

static bool next_timer(struct gx_proc *p, uint32_t limit, struct gx_event *ev)
{
    int next = -1;
    for (int i = 0; i < PROC_TIMERS; i++)
        if (p->timers[i].id && (next < 0 || p->timers[i].due < p->timers[next].due)) next = i;
    if (next < 0 || p->timers[next].due > limit) return false;
    if (p->timers[next].due > now_us / 1000) now_us = p->timers[next].due * 1000ull;
    *ev = (struct gx_event){ .type = GXE_TIMER, .id = p->timers[next].id, .time = (uint32_t)(now_us / 1000) };
    if (p->timers[next].period) p->timers[next].due += p->timers[next].period;
    else p->timers[next].id = 0;
    return true;
}

bool proc_wait_event(struct gx_proc *p, struct gx_event *ev, int timeout_ms)
{
    (void)timeout_ms;
    now_us += 20000;                       /* drawing takes a moment */
    for (;;) {
        if (evq_n > 0) {
            *ev = evq[0];
            memmove(evq, evq + 1, sizeof(evq[0]) * (size_t)--evq_n);
            return true;
        }
        if (drag_step > 0) {
            int i = drag_n - drag_step + 1;
            *ev = (struct gx_event){ .type = drag_step == 1 ? GXE_UP : GXE_MOVE,
                                     .x = (int16_t)(drag[0] + (drag[2] - drag[0]) * i / drag_n),
                                     .y = (int16_t)(drag[1] + (drag[3] - drag[1]) * i / drag_n) };
            drag_step--;
            return true;
        }
        if (wait_until_ms) {
            uint32_t nd = net_sim_next_due(), td = UINT32_MAX;
            for (int i = 0; i < PROC_TIMERS; i++) if (p->timers[i].id && p->timers[i].due < td) td = p->timers[i].due;
            if (getenv("GXSIM_REALTIME")) {   /* keep pace with the wall clock (two simulators talking to each other) */
                uint32_t target = wait_until_ms, nowms = (uint32_t)(now_us / 1000);
                if (nd && nd < target) target = nd;
                if (td < target) target = td;
                if (target > nowms) usleep((useconds_t)(target - nowms) * 1000);
            }
            if (nd && nd <= wait_until_ms && nd <= td) {
                if (nd > now_us / 1000) now_us = nd * 1000ull;
                net_sim_tick(nd);
                continue;
            }
            if (next_timer(p, wait_until_ms, ev)) return true;
            now_us = wait_until_ms * 1000ull;
            wait_until_ms = 0;
        }
        char line[256];
        if (!fgets(line, sizeof(line), script)) {
            *ev = (struct gx_event){ .type = GXE_QUIT };
            return true;
        }
        char cmd[32] = "", arg[64] = "";
        int a = 0, b = 0, c = 0, d = 0;
        if (line[0] == '#' || sscanf(line, "%31s", cmd) != 1) continue;
        uint32_t t = (uint32_t)(now_us / 1000);
        if (!strcmp(cmd, "wait") && sscanf(line, "%*s %d", &a) == 1) {
            wait_until_ms = t + (uint32_t)a;
        } else if (!strcmp(cmd, "sleep") && sscanf(line, "%*s %d", &a) == 1) {
            /* real time passes too: network requests (curl) can finish */
            usleep((useconds_t)a * 1000);
            wait_until_ms = t + (uint32_t)a;
        } else if (!strcmp(cmd, "tap") && sscanf(line, "%*s %d %d", &a, &b) == 2) {
            /* like the device: finger down, up, then the tap */
            evq[evq_n++] = (struct gx_event){ .type = GXE_UP, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            evq[evq_n++] = (struct gx_event){ .type = GXE_TAP, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            *ev = (struct gx_event){ .type = GXE_DOWN, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            return true;
        } else if (!strcmp(cmd, "long") && sscanf(line, "%*s %d %d", &a, &b) == 2) {
            *ev = (struct gx_event){ .type = GXE_LONG_PRESS, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            return true;
        } else if (!strcmp(cmd, "swipe") && sscanf(line, "%*s %63s", arg) == 1) {
            int dir = !strcmp(arg, "left") ? GXD_LEFT : !strcmp(arg, "right") ? GXD_RIGHT
                    : !strcmp(arg, "up") ? GXD_UP : GXD_DOWN;
            *ev = (struct gx_event){ .type = GXE_SWIPE, .dir = (uint8_t)dir, .x0 = 536, .y0 = 724,
                                     .x = (int16_t)(dir == GXD_LEFT ? 200 : 872), .y = 724, .time = t };
            return true;
        } else if (!strcmp(cmd, "drag") && sscanf(line, "%*s %d %d %d %d", &a, &b, &c, &d) == 4) {
            drag[0] = a; drag[1] = b; drag[2] = c; drag[3] = d;
            drag_step = drag_n;
            *ev = (struct gx_event){ .type = GXE_DOWN, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            return true;
        } else if (!strcmp(cmd, "holddrag") && sscanf(line, "%*s %d %d %d %d", &a, &b, &c, &d) == 4) {
            /* finger down, held (long press), then dragged and lifted */
            drag[0] = a; drag[1] = b; drag[2] = c; drag[3] = d;
            drag_step = drag_n;
            evq[evq_n++] = (struct gx_event){ .type = GXE_LONG_PRESS, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            *ev = (struct gx_event){ .type = GXE_DOWN, .x = (int16_t)a, .y = (int16_t)b, .time = t };
            return true;
        } else if (!strcmp(cmd, "battery")) {
            bat.charging = !bat.charging;
            bat.usb = bat.charging;
            bat.plugged = bat.usb;
            bat.paused = bat.plugged && getenv("GXSIM_PAUSED");
            if (bat.paused) { bat.charging = false; bat.note = "Charging paused at 80 % to protect the battery"; }
            else bat.note = "";
            *ev = (struct gx_event){ .type = GXE_BATTERY, .time = t };
            return true;
        } else if (!strcmp(cmd, "sh")) {
            /* run a host shell command (e.g. copy a book into the sysroot to test the library refresh) */
            int rc = system(line + 2);
            if (rc) klog(KLOG_WARN, "gxsim", "sh exited with %d", rc);
        } else if (!strcmp(cmd, "library") && sscanf(line, "%*s %63s", arg) == 1) {
            /* "library files": what the FTP server sends after an upload */
            *ev = (struct gx_event){ .type = GXE_LIBRARY, .time = t };
            snprintf(ev->key, sizeof(ev->key), "%s", arg);
            return true;
        } else if (!strcmp(cmd, "wake")) {
            /* the reader woke from sleep (0.11: every app gets it, background ones too) */
            *ev = (struct gx_event){ .type = GXE_WAKE, .time = t };
            return true;
        } else if (!strcmp(cmd, "resume")) {
            /* "resume launch:<arg>": the app is opened again (from the background) */
            *ev = (struct gx_event){ .type = GXE_RESUME, .time = t };
            if (sscanf(line, "%*s %63s", arg) == 1) snprintf(ev->key, sizeof(ev->key), "%s", arg);
            return true;
        } else if (!strcmp(cmd, "shot") && sscanf(line, "%*s %63s", arg) == 1) {
            screenshot(arg);
        } else {
            klog(KLOG_WARN, "gxsim", "bad script line: %s", line);
        }
    }
}

static int l_traceback(lua_State *L)
{
    if (lua_touserdata(L, 1) == &gx_exit_sentinel) return 1;
    luaL_traceback(L, L, lua_tostring(L, 1) ? lua_tostring(L, 1) : "(error object)", 1);
    return 1;
}

static int l_searcher(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    char rel[256];
    snprintf(rel, sizeof(rel), "%s.lua", name);
    for (char *c = rel; *c && strcmp(c, ".lua"); c++) if (*c == '.') *c = '/';
    size_t len;
    char *data = zip_read_name(proc.zip, rel, &len), chunk[300];
    if (!data) {
        char path[600];
        snprintf(path, sizeof(path), "%s%s/%s", root, GX_LUA_LIB_DIR, rel);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            len = (size_t)ftell(f);
            fseek(f, 0, SEEK_SET);
            data = malloc(len + 1);
            len = fread(data, 1, len, f);
            fclose(f);
        }
        snprintf(chunk, sizeof(chunk), "@%s/%s", GX_LUA_LIB_DIR, rel);
    } else {
        snprintf(chunk, sizeof(chunk), "@%s", rel);
    }
    if (!data) { lua_pushfstring(L, "no '%s'", rel); return 1; }
    if (luaL_loadbuffer(L, data, len, chunk) != LUA_OK) { free(data); return lua_error(L); }
    free(data);
    lua_pushstring(L, chunk);
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: gxsim <sysroot> <package.gxa> <script> <out-dir> [argument]\n");
        return 2;
    }
    if (!realpath(argv[1], root)) { perror(argv[1]); return 2; }
    outdir = argv[4];
    script = fopen(argv[3], "r");
    if (!script) { perror(argv[3]); return 2; }
    mkdir(outdir, 0755);

    fb_init(FB_ROT_CW);
    config_load(CONFIG_PATH);
    for (const char *k = "a"; k; k = NULL) (void)k;
    hwstatus_set(hwstatus_add("CPU / SoC"), HW_OK, "i.MX6SLL, ARM 792 MHz");
    hwstatus_set(hwstatus_add("Display"), HW_OK, "EPDC v3.0, 8 waveform modes OK");
    hwstatus_set(hwstatus_add("Wi-Fi"), HW_OK, "SDIO 024c:f179 Realtek, powered off");
    { void users_init(void); users_init(); }
    { extern void i18n_load_system(void); i18n_load_system(); }
    packages_scan();
    settings_listen(sim_setting_changed);
    wifi_init();
    if (!strcmp(argv[2], "--bootmenu")) {
        /* Preview the boot menu: script line 1 = countdown text, line 2 = error. */
        char cd[200] = "", er[400] = "";
        if (fgets(cd, sizeof(cd), script)) cd[strcspn(cd, "\n")] = 0;
        if (fgets(er, sizeof(er), script)) er[strcspn(er, "\n")] = 0;
        void bootmenu_preview(const char *error, const char *countdown);
        bootmenu_preview(er, cd);
        screenshot("bootmenu");
        return 0;
    }

    if (!strcmp(argv[2], "--lock")) {
        /* Preview the lock screen: script line 1 = 0 PIN at start, 1 password, 2 choose a user, 3 wrong PIN */
        char l[16] = "0";
        if (fgets(l, sizeof(l), script)) {}
        void lockscreen_preview(int what);
        lockscreen_preview(atoi(l));
        screenshot("lock");
        return 0;
    }

    if (!strcmp(argv[2], "--screen")) {
        /* Preview the user's own sleep / off / restart screen (0.11): script line 1 = which */
        char l[16] = "sleep";
        if (fgets(l, sizeof(l), script)) l[strcspn(l, "\n")] = 0;
        bool screens_draw(const char *which, const char *def_title);
        if (!screens_draw(l, "Sleeping")) fprintf(stderr, "no custom %s screen\n", l);
        screenshot("screen");
        return 0;
    }

    if (!strcmp(argv[2], "--update")) {
        /* Preview the Software update screen: script lines = state, latest, importance, backup(0/1), notice, notes, error */
        char l[7][600] = { "", "", "", "", "", "", "" };
        for (int i = 0; i < 7 && fgets(l[i], sizeof(l[i]), script); i++) l[i][strcspn(l[i], "\n")] = 0;
        struct update_info u;
        memset(&u, 0, sizeof(u));
        static const char *const st[] = { "idle", "checking", "up_to_date", "available", "downloading", "ready", "installing", "failed" };
        for (int i = 0; i < 8; i++) if (!strcmp(l[0], st[i])) u.state = (enum update_state)i;
        snprintf(u.current, sizeof(u.current), "%s", GLYPHEX_VERSION);
        snprintf(u.latest, sizeof(u.latest), "%s", l[1]);
        snprintf(u.importance, sizeof(u.importance), "%s", l[2]);
        u.backup = l[3][0] == '1';
        snprintf(u.notice, sizeof(u.notice), "%s", l[4]);
        snprintf(u.notes, sizeof(u.notes), "%s", l[5]);
        snprintf(u.error, sizeof(u.error), "%s", l[6]);
        u.size = 21038771; u.done = u.size * 2 / 5;
        void update_screen_preview(const struct update_info *u, const char *message);
        update_screen_preview(&u, "");
        screenshot("update");
        return 0;
    }

    char pkgpath[1024];
    if (!realpath(argv[2], pkgpath)) { perror(argv[2]); return 2; }
    struct zip *z = zip_open(pkgpath, NULL, 0);
    char *m = z ? zip_read_name(z, "manifest.ini", NULL) : NULL;
    if (!m) { fprintf(stderr, "gxsim: %s is not a package\n", argv[2]); return 2; }
    memset(&proc.pkg, 0, sizeof(proc.pkg));
    snprintf(proc.pkg.entry, sizeof(proc.pkg.entry), "main.lua");
    int topbar_set = 0;
    for (char *l = strtok(m, "\n"); l; l = strtok(NULL, "\n")) {
        char k[32], v[192];
        if (sscanf(l, " %31[a-z] = %191[^\r\n]", k, v) == 2) {
            if (!strcmp(k, "id")) snprintf(proc.pkg.id, sizeof(proc.pkg.id), "%s", v);
            if (!strcmp(k, "name")) snprintf(proc.pkg.name, sizeof(proc.pkg.name), "%s", v);
            if (!strcmp(k, "entry")) snprintf(proc.pkg.entry, sizeof(proc.pkg.entry), "%s", v);
            if (!strcmp(k, "version")) snprintf(proc.pkg.version, sizeof(proc.pkg.version), "%s", v);
            if (!strcmp(k, "formats")) snprintf(proc.pkg.formats, sizeof(proc.pkg.formats), "%s", v);
            if (!strcmp(k, "type")) proc.pkg.type = !strcmp(v, "home") ? PKG_HOME : !strcmp(v, "reader") ? PKG_READER : !strcmp(v, "files") ? PKG_FILES : PKG_APP;
            if (!strcmp(k, "topbar")) { proc.pkg.topbar = !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1"); topbar_set = 1; }
        }
    }
    free(m);
    if (!topbar_set) proc.pkg.topbar = proc.pkg.type == PKG_APP || proc.pkg.type == PKG_FILES;
    snprintf(proc.pkg.path, sizeof(proc.pkg.path), "%s", pkgpath);
    proc.pkg.valid = true;
    /* the built-in packages are system packages on the device (gx.users, gx.storage.clean) */
    static const char *const sys_ids[] = { "org.glyphex.atrium", "org.glyphex.lectern", "org.glyphex.store", "org.glyphex.setup", NULL };
    for (int i = 0; sys_ids[i]; i++) if (!strcmp(proc.pkg.id, sys_ids[i])) proc.pkg.system = true;
    proc.zip = z;
    { char dd[256]; snprintf(dd, sizeof(dd), GX_DATA_DIR "/%s", proc.pkg.id); vfs_mkdir_p(dd, 0755); }  /* as runtime_launch does */
    proc.mem_limit = 112u << 20;
    /* optional 5th argument: the launch argument (a reading manager's book) */
    if (argc > 5) snprintf(proc.arg, sizeof(proc.arg), "%s", argv[5]);

    lua_State *L = luaL_newstate();
    proc.L = L;
    *(struct gx_proc **)lua_getextraspace(L) = &proc;
    luaL_openlibs(L);
    lapi_open(L, &proc);
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "searchers");
    lua_pushcfunction(L, l_searcher);
    lua_rawseti(L, -2, 2);
    lua_pop(L, 1);
    /* native libraries are linked into gxsim: require("web") finds them in package.preload
     * (on the device the kernel loads lib/web.so from the package, userspace/runtime/native.c) */
    lua_getfield(L, -1, "preload");
#ifdef GXSIM_APPS
    lua_pushcfunction(L, luaopen_web);
    lua_setfield(L, -2, "web");
    lua_pushcfunction(L, luaopen_matrix);
    lua_setfield(L, -2, "matrix");
    lua_pushcfunction(L, luaopen_dl);
    lua_setfield(L, -2, "dl");
    lua_pushcfunction(L, luaopen_revcore);
    lua_setfield(L, -2, "revcore");
    lua_pushcfunction(L, luaopen_checkcore);
    lua_setfield(L, -2, "checkcore");
    lua_pushcfunction(L, luaopen_gocore);
    lua_setfield(L, -2, "gocore");
    lua_pushcfunction(L, luaopen_comicconv);
    lua_setfield(L, -2, "comicconv");
    lua_pushcfunction(L, luaopen_biblecore);
    lua_setfield(L, -2, "biblecore");
    lua_pushcfunction(L, luaopen_chesscore);
    lua_setfield(L, -2, "chesscore");
    lua_pushcfunction(L, luaopen_kdec);
    lua_setfield(L, -2, "kdec");
#endif
    lua_pop(L, 2);
    size_t len;
    char *code = zip_read_name(z, proc.pkg.entry, &len);
    lua_pushcfunction(L, l_traceback);
    int r = luaL_loadbuffer(L, code, len, proc.pkg.entry);
    free(code);
    if (r == LUA_OK) { lua_pushstring(L, proc.arg); r = lua_pcall(L, 1, 0, -3); }
    int rc = 0;
    if (r != LUA_OK && lua_touserdata(L, -1) != &gx_exit_sentinel) {
        fprintf(stderr, "gxsim: %s stopped with an error:\n%s\n", proc.pkg.id, lua_tostring(L, -1));
        rc = 1;
    } else {
        fprintf(stderr, "gxsim: %s exited normally (%d screen updates, %d screenshots)\n", proc.pkg.id, nupd, shots);
    }
    if (proc.pkg.type == PKG_READER && proc.arg[0]) reading_session_end(proc.arg);   /* as the runtime does */
    lua_close(L);
    zip_close(z);
    return rc;
}

/* ------------------------------------------------------------ VFS calls of users.c (encrypted homes are not simulated) */
#include <fcntl.h>
int vfs_open(const char *path, int flags, mode_t mode) { char b[1024]; int fd = open(P(path, b, sizeof(b)), flags, mode); return fd < 0 ? -errno : fd; }
int vfs_close(int fd) { return close(fd); }
ssize_t vfs_read(int fd, void *buf, size_t len) { return read(fd, buf, len); }
ssize_t vfs_write(int fd, const void *buf, size_t len) { return write(fd, buf, len); }
int vfs_fsync(int fd) { (void)fd; return 0; }
int vfs_readlink(const char *path, char *buf, size_t len) { char b[1024]; ssize_t r = readlink(P(path, b, sizeof(b)), buf, len); return r < 0 ? -errno : (int)r; }
int vfs_symlink(const char *t, const char *p) { char b[1024]; return symlink(t, P(p, b, sizeof(b))) < 0 ? -errno : 0; }
int vfs_sync_all(void) { return 0; }
int vfs_mount(const char *path, const char *source, const struct fs_ops *ops, void *fs, bool ro) { (void)path; (void)source; (void)ops; (void)fs; (void)ro; return -ENOSYS; }
int vfs_umount(const char *path) { (void)path; return -EINVAL; }
const struct mount *vfs_mount_at(int index) { (void)index; return NULL; }

/* the session's user actions (init.c on the device) */
void system_users_switch(const char *name) { fprintf(stderr, "[sim] switch to user %s\n", name); }
void system_users_lock(void) { fprintf(stderr, "[sim] lock now\n"); }
void system_users_choose(void) { fprintf(stderr, "[sim] choose a user\n"); }
void system_users_crypt(const char *name, const char *secret, bool on) { (void)secret; fprintf(stderr, "[sim] %s home of %s\n", on ? "encrypt" : "decrypt", name); }
