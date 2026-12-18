/*
 * GlyphexOS - battery usage ledger (include/glyphex/energy.h, docs/power.md).
 *
 * The power monitor measures the battery and models the parts that use it
 * (powermon.c). This file keeps, since the last charge, how much of that
 * energy each part of the device and each app (or system service) used:
 * Settings > Battery > Battery usage, System Monitor and /proc/battery_usage.
 */
#define LOG_TAG "energy"
#include <glyphex/energy.h>
#include <glyphex/powermon.h>
#include <glyphex/power.h>
#include <glyphex/epdc.h>
#include <glyphex/touch.h>
#include <glyphex/frontlight.h>
#include <glyphex/gpio.h>
#include <glyphex/ccm.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include <glyphex/io.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#define PATH        "/var/lib/glyphex/battery-usage.txt"
#define STEP_MS     15000u           /* one accounting step */
#define SAVE_MS     600000u
#define MAX_TASKS   64
#define TLS_OWNER   3                /* FreeRTOSConfig.h: the package a task works for */
#define BASE_MW     35               /* when the battery cannot be read: memory, regulators, SoC idle */

static const char *const part_names[EP_COUNT] = { "screen", "light", "wifi", "cpu", "touch", "led", "sleep", "base" };
const char *energy_part_name(enum energy_part p) { return (unsigned)p < EP_COUNT ? part_names[p] : "?"; }

struct hour { uint32_t hour; uint32_t uwh; uint32_t part[EP_COUNT]; };

static struct {
    uint32_t since;
    int      since_percent;
    uint32_t on_battery_s, asleep_s;
    uint64_t total, part[EP_COUNT];
    struct energy_who who[ENERGY_WHO];
    int      nwho;
    struct hour hours[24];
} L;

static kmutex_t lock;
static bool ready, dirty;
static void (*front_fn)(char *id, size_t n);

/* state between steps */
static uint64_t t_prev_us, idle_prev, rails_prev, out_prev;
static bool have_prev;
static struct { UBaseType_t num; uint64_t rt; } prev_task[MAX_TASKS];
static int nprev;
static uint32_t last_save;
static int plug_percent = -1;

/* connections per owner in the current step */
#define NETW 12
static struct { const char *owner; uint32_t n; } netw[NETW];
static uint32_t net_system;

/* ------------------------------------------------------------ the table */

static struct energy_who *who(const char *id)
{
    for (int i = 0; i < L.nwho; i++) if (!strcmp(L.who[i].id, id)) return &L.who[i];
    if (L.nwho < ENERGY_WHO) {
        struct energy_who *w = &L.who[L.nwho++];
        memset(w, 0, sizeof(*w));
        ksnprintf(w->id, sizeof(w->id), "%s", id);
        return w;
    }
    return strcmp(id, "sys.other") ? who("sys.other") : &L.who[ENERGY_WHO - 1];
}

static struct hour *this_hour(void)
{
    if (!time_wallclock_valid()) return NULL;
    uint32_t h = (uint32_t)(time_wallclock() / 3600);
    struct hour *slot = &L.hours[h % 24];
    if (slot->hour != h) { memset(slot, 0, sizeof(*slot)); slot->hour = h; }
    return slot;
}

static void add(enum energy_part p, const char *id, uint64_t uwh, int kind)
{
    if (!uwh) return;
    L.total += uwh;
    L.part[p] += uwh;
    struct energy_who *w = who(id);
    w->uwh += uwh;
    if (kind == 1) w->cpu_uwh += uwh;
    else if (kind == 2) w->screen_uwh += uwh;
    else if (kind == 3) w->net_uwh += uwh;
    struct hour *h = this_hour();
    if (h) { h->uwh += (uint32_t)uwh; h->part[p] += (uint32_t)uwh; }
    dirty = true;
}

/* A task that works for no package: which part of the system it is. */
static const char *system_part(const char *task)
{
    static const char *const net[] = { "wifi", "tcpip", "https", "ftp", "vpn", "update", "update-dl", "kdec", "dns", NULL };
    if (!strcmp(task, "display") || !strcmp(task, "fb")) return "sys.display";
    if (!strcmp(task, "touch") || !strcmp(task, "buttons")) return "sys.touch";
    for (int i = 0; net[i]; i++) if (!strncmp(task, net[i], strlen(net[i]))) return "sys.network";
    return "sys.kernel";
}

/* ------------------------------------------------------------ file */

static void save_locked(void)
{
    if (!dirty) return;
    size_t cap = 8192;
    char *b = malloc(cap);
    if (!b) return;
    int n = ksnprintf(b, cap, "# GlyphexOS battery usage since the last charge (kernel/core/energy.c)\n"
                      "since %lu %d\nbattery %lu %lu\ntotal %llu\n", (unsigned long)L.since, L.since_percent,
                      (unsigned long)L.on_battery_s, (unsigned long)L.asleep_s, (unsigned long long)L.total);
    for (int p = 0; p < EP_COUNT; p++)
        n += ksnprintf(b + n, cap - (size_t)n, "part %s %llu\n", part_names[p], (unsigned long long)L.part[p]);
    for (int i = 0; i < L.nwho && (size_t)n < cap - 200; i++) {
        const struct energy_who *w = &L.who[i];
        n += ksnprintf(b + n, cap - (size_t)n, "who %s %llu %llu %llu %llu %lu %lu %lu\n", w->id, (unsigned long long)w->uwh,
                       (unsigned long long)w->cpu_uwh, (unsigned long long)w->screen_uwh, (unsigned long long)w->net_uwh,
                       (unsigned long)w->cpu_ms, (unsigned long)w->front_s, (unsigned long)w->conns);
    }
    for (int i = 0; i < 24 && (size_t)n < cap - 200; i++) {
        const struct hour *h = &L.hours[i];
        if (!h->hour) continue;
        n += ksnprintf(b + n, cap - (size_t)n, "hour %lu %lu", (unsigned long)h->hour, (unsigned long)h->uwh);
        for (int p = 0; p < EP_COUNT; p++) n += ksnprintf(b + n, cap - (size_t)n, " %lu", (unsigned long)h->part[p]);
        n += ksnprintf(b + n, cap - (size_t)n, "\n");
    }
    vfs_mkdir_p("/var/lib/glyphex", 0755);
    if (vfs_write_file(PATH ".tmp", b, (size_t)n, false) == 0 && vfs_rename(PATH ".tmp", PATH) == 0) dirty = false;
    else LOGW("cannot write %s", PATH);
    free(b);
}

static void load(void)
{
    memset(&L, 0, sizeof(L));
    L.since_percent = -1;
    char *t = malloc(16384);
    ssize_t got = t ? vfs_read_file(PATH, t, 16383) : -1;
    if (got <= 0) { free(t); L.since = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0; return; }
    t[got] = 0;
    for (char *line = t, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        unsigned long a = 0, b2 = 0, c = 0, d = 0;
        unsigned long long u = 0, cu = 0, su = 0, nu = 0;
        char id[48];
        int pct = -1;
        if (sscanf(line, "since %lu %d", &a, &pct) == 2) { L.since = (uint32_t)a; L.since_percent = pct; }
        else if (sscanf(line, "battery %lu %lu", &a, &b2) == 2) { L.on_battery_s = (uint32_t)a; L.asleep_s = (uint32_t)b2; }
        else if (sscanf(line, "total %llu", &u) == 1) L.total = u;
        else if (sscanf(line, "part %47s %llu", id, &u) == 2) {
            for (int p = 0; p < EP_COUNT; p++) if (!strcmp(id, part_names[p])) L.part[p] = u;
        } else if (sscanf(line, "who %39s %llu %llu %llu %llu %lu %lu %lu", id, &u, &cu, &su, &nu, &a, &b2, &c) == 8) {
            struct energy_who *w = who(id);
            w->uwh = u; w->cpu_uwh = cu; w->screen_uwh = su; w->net_uwh = nu;
            w->cpu_ms = (uint32_t)a; w->front_s = (uint32_t)b2; w->conns = (uint32_t)c;
        } else if (!strncmp(line, "hour ", 5)) {
            unsigned long v[2 + EP_COUNT] = { 0 };
            char *p = line + 5;
            for (int k = 0; k < 2 + EP_COUNT && *p; k++) { v[k] = strtoul(p, &p, 10); }
            if (v[0]) {
                struct hour *h = &L.hours[v[0] % 24];
                h->hour = (uint32_t)v[0]; h->uwh = (uint32_t)v[1];
                for (int k = 0; k < EP_COUNT; k++) h->part[k] = (uint32_t)v[2 + k];
            }
        }
        (void)d;
    }
    free(t);
    LOGI("battery usage since the last charge: %llu mWh in %lu min on battery (%lu min asleep), %d users",
         (unsigned long long)(L.total / 1000), (unsigned long)(L.on_battery_s / 60), (unsigned long)(L.asleep_s / 60), L.nwho);
}

/* ------------------------------------------------------------ accounting */

static void step(uint64_t now_us, uint64_t out_uwh_total, bool on_battery)
{
    static TaskStatus_t ts[MAX_TASKS];
    uint64_t total_rt;
    UBaseType_t n = uxTaskGetSystemState(ts, MAX_TASKS, &total_rt);
    uint64_t idle = ulTaskGetRunTimeCounter(xTaskGetIdleTaskHandle());
    uint64_t rails = tps65185_rails_on_ms();
    uint64_t dt = have_prev ? now_us - t_prev_us : 0;

    if (have_prev && on_battery && dt >= 1000000) {
        uint32_t dt_ms = (uint32_t)(dt / 1000);
        /* the model, mW */
        uint64_t di = idle - idle_prev;
        uint32_t busy_pm = di >= dt ? 0 : (uint32_t)((dt - di) * 1000 / dt);
        uint32_t mhz = ccm_arm_hz() / 1000000;
        int m[EP_COUNT] = { 0 };
        m[EP_CPU] = (int)((uint64_t)EST_CPU_ACTIVE_MW_792 * mhz / 792 * busy_pm / 1000);
        uint64_t rms = rails - rails_prev;
        m[EP_SCREEN] = (int)((uint64_t)EST_EPD_RAILS_MW * MIN(rms, (uint64_t)dt_ms) / dt_ms);
        uint8_t warm = 0, cold = 0;
        frontlight_get(&warm, &cold);
        m[EP_LIGHT] = (warm + cold) * EST_FL_MW_PER_STEP_X10 / 10;
        m[EP_WIFI] = gpio_get(PIN_WIFI_PWR) == 1 ? EST_WIFI_ON_MW : 0;
        m[EP_TOUCH] = touch_info()->present ? EST_TOUCH_MW : 0;
        m[EP_LED] = led_heartbeat_running() ? EST_LED_MW * 2 * 2 / 30 + 1 : 0;
        int sum = 0;
        for (int p = 0; p < EP_COUNT; p++) sum += m[p];
        /* what the battery really gave in this time */
        int measured = out_prev && out_uwh_total > out_prev ? (int)((out_uwh_total - out_prev) * 3600 / dt_ms) : 0;
        int num = 1, den = 1;
        if (measured > 0 && measured >= sum) m[EP_BASE] = measured - sum;
        else if (measured > 0 && sum > 0) { num = measured; den = sum; }       /* the model says more: scale it down */
        else m[EP_BASE] = BASE_MW;
        uint64_t uwh[EP_COUNT];
        for (int p = 0; p < EP_COUNT; p++) {
            int mw = p == EP_BASE ? m[p] : m[p] * num / den;
            uwh[p] = (uint64_t)mw * dt_ms / 3600;
        }

        /* processor: by task */
        uint64_t busy_tasks = 0;
        static uint64_t delta[MAX_TASKS];
        for (UBaseType_t i = 0; i < n; i++) {
            delta[i] = 0;
            if (ts[i].xHandle == xTaskGetIdleTaskHandle()) continue;
            uint64_t before = 0;
            bool seen = false;
            for (int k = 0; k < nprev; k++) if (prev_task[k].num == ts[i].xTaskNumber) { before = prev_task[k].rt; seen = true; break; }
            if (!seen) continue;                         /* started in this step: counted from the next one */
            delta[i] = ts[i].ulRunTimeCounter - before;
            busy_tasks += delta[i];
        }
        uint64_t cpu_left = uwh[EP_CPU];
        for (UBaseType_t i = 0; i < n && busy_tasks; i++) {
            if (!delta[i]) continue;
            const char *owner = pvTaskGetThreadLocalStoragePointer(ts[i].xHandle, TLS_OWNER);
            const char *id = owner ? owner : system_part(ts[i].pcTaskName);
            uint64_t e = uwh[EP_CPU] * delta[i] / busy_tasks;
            if (e > cpu_left) e = cpu_left;
            cpu_left -= e;
            add(EP_CPU, id, e, 1);
            who(id)->cpu_ms += (uint32_t)(delta[i] / 1000);
        }
        if (cpu_left) add(EP_CPU, "sys.kernel", cpu_left, 1);   /* interrupts, rounding */

        /* the screen: for the app in front */
        char front[48] = "";
        if (front_fn) front_fn(front, sizeof(front));
        if (front[0]) who(front)->front_s += dt_ms / 1000;
        add(EP_SCREEN, front[0] ? front : "sys.display", uwh[EP_SCREEN], 2);

        /* Wi-Fi: for those who used it, otherwise "staying connected" */
        uint32_t conns = net_system;
        for (int i = 0; i < NETW; i++) conns += netw[i].n;
        if (uwh[EP_WIFI] && conns) {
            uint64_t left = uwh[EP_WIFI];
            for (int i = 0; i < NETW; i++) if (netw[i].owner && netw[i].n) {
                uint64_t e = uwh[EP_WIFI] * netw[i].n / conns;
                add(EP_WIFI, netw[i].owner, e, 3);
                who(netw[i].owner)->conns += netw[i].n;
                left -= e;
            }
            if (left) add(EP_WIFI, "sys.network", left, 3);
            if (net_system) who("sys.network")->conns += net_system;
        } else {
            add(EP_WIFI, "sys.wifi_idle", uwh[EP_WIFI], 3);
        }
        add(EP_LIGHT, "sys.light", uwh[EP_LIGHT], 0);
        add(EP_TOUCH, "sys.touch", uwh[EP_TOUCH], 0);
        add(EP_LED, "sys.kernel", uwh[EP_LED], 0);
        add(EP_BASE, "sys.base", uwh[EP_BASE], 0);
        L.on_battery_s += dt_ms / 1000;
    }
    memset(netw, 0, sizeof(netw));
    net_system = 0;
    nprev = (int)(n < MAX_TASKS ? n : MAX_TASKS);
    for (int k = 0; k < nprev; k++) { prev_task[k].num = ts[k].xTaskNumber; prev_task[k].rt = ts[k].ulRunTimeCounter; }
    t_prev_us = now_us; idle_prev = idle; rails_prev = rails; out_prev = out_uwh_total;
    have_prev = true;
}

/* ------------------------------------------------------------ API */

void energy_init(void)
{
    kmutex_init(&lock);
    kmutex_lock(&lock);
    load();
    ready = true;
    last_save = uptime_ms();
    kmutex_unlock(&lock);
}

void energy_tick(bool on_battery, int battery_mw_out, int percent)
{
    (void)percent;
    if (!ready) return;
    uint64_t now = uptime_us();
    if (have_prev && now - t_prev_us < STEP_MS * 1000ull) return;
    kmutex_lock(&lock);
    extern uint64_t powermon_out_uwh(void);
    step(now, powermon_out_uwh(), on_battery);
    (void)battery_mw_out;
    if (uptime_ms() - last_save >= SAVE_MS) { save_locked(); last_save = uptime_ms(); }
    kmutex_unlock(&lock);
}

void energy_sleep(uint32_t slept_ms, int uwh_used)
{
    if (!ready) return;
    kmutex_lock(&lock);
    if (uwh_used <= 0) uwh_used = (int)((uint64_t)slept_ms * 3 / 3600);        /* ~3 mW asleep when not measurable */
    add(EP_SLEEP, "sys.sleep", (uint64_t)uwh_used, 0);
    L.asleep_s += slept_ms / 1000;
    have_prev = false;                                   /* the next step starts after the wake */
    save_locked();
    kmutex_unlock(&lock);
}

static void reset_locked(int percent)
{
    memset(&L, 0, sizeof(L));
    L.since = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
    L.since_percent = percent;
    dirty = true;
    save_locked();
}

void energy_charger(bool plugged, int percent)
{
    if (!ready) return;
    kmutex_lock(&lock);
    if (plugged) {
        plug_percent = percent;
        have_prev = false;
        save_locked();
    } else if (plug_percent >= 0 && (percent >= plug_percent + 5 || percent >= 95)) {
        LOGI("unplugged at %d%% (plugged at %d%%): battery usage starts again", percent, plug_percent);
        reset_locked(percent);
        plug_percent = -1;
    } else {
        plug_percent = -1;
    }
    kmutex_unlock(&lock);
}

void energy_save(void)
{
    if (!ready) return;
    kmutex_lock(&lock);
    save_locked();
    kmutex_unlock(&lock);
}

void energy_reset(void)
{
    if (!ready) return;
    kmutex_lock(&lock);
    struct battery_info bi;
    reset_locked(rc5t619_read_battery(&bi) == 0 ? bi.percent : -1);
    LOGI("battery usage reset by the user");
    kmutex_unlock(&lock);
}

/* Called for every socket (vpn.c's socket wrapper): no locks, no allocation. */
void energy_note_net(const char *owner)
{
    if (!owner) { net_system++; return; }
    for (int i = 0; i < NETW; i++) {
        if (netw[i].owner == owner) { netw[i].n++; return; }
        if (!netw[i].owner) { netw[i].owner = owner; netw[i].n = 1; return; }
    }
    net_system++;
}

void energy_set_front_fn(void (*fn)(char *id, size_t n)) { front_fn = fn; }

static int by_use(const void *a, const void *b)
{
    const struct energy_who *x = a, *y = b;
    return x->uwh < y->uwh ? 1 : x->uwh > y->uwh ? -1 : 0;
}

int energy_report(struct energy_report *r)
{
    memset(r, 0, sizeof(*r));
    if (!ready) return -1;
    kmutex_lock(&lock);
    r->since = L.since;
    r->since_percent = L.since_percent;
    r->on_battery_s = L.on_battery_s;
    r->asleep_s = L.asleep_s;
    r->screen_on_s = L.on_battery_s;
    r->total_uwh = L.total;
    memcpy(r->part, L.part, sizeof(r->part));
    r->nwho = L.nwho;
    memcpy(r->who, L.who, sizeof(r->who));
    uint32_t now_h = time_wallclock_valid() ? (uint32_t)(time_wallclock() / 3600) : 0;
    for (int k = 23; k >= 0 && now_h; k--) {
        uint32_t h = now_h - (uint32_t)k;
        const struct hour *s = &L.hours[h % 24];
        int i = r->nhours++;
        r->hours[i].hour = h;
        if (s->hour == h) {
            r->hours[i].uwh = s->uwh;
            for (int p = 0; p < EP_COUNT; p++) r->hours[i].part_mwh[p] = (uint16_t)MIN(s->part[p] / 1000, 65535u);
        }
    }
    kmutex_unlock(&lock);
    qsort(r->who, (size_t)r->nwho, sizeof(r->who[0]), by_use);
    return 0;
}

int energy_format(char *b, size_t n)
{
    struct energy_report *r = malloc(sizeof(*r));
    if (!r) return ksnprintf(b, n, "out of memory\n");
    energy_report(r);
    uint64_t t = r->total_uwh ? r->total_uwh : 1;
    int pos = ksnprintf(b, n, "Battery usage since the last charge (estimated from the power model, scaled to the fuel gauge)\n"
                        "on battery: %lu min awake, %lu min asleep; started at %d%%\n"
                        "total: %llu mWh\n\nBy part of the device:\n",
                        (unsigned long)(r->on_battery_s / 60), (unsigned long)(r->asleep_s / 60), r->since_percent,
                        (unsigned long long)(r->total_uwh / 1000));
    for (int p = 0; p < EP_COUNT; p++)
        pos += ksnprintf(b + pos, n - (size_t)pos, "  %-8s %8llu mWh  %3llu%%\n", part_names[p],
                         (unsigned long long)(r->part[p] / 1000), (unsigned long long)(r->part[p] * 100 / t));
    pos += ksnprintf(b + pos, n - (size_t)pos, "\nBy app and service:              total     cpu  screen     net  cpu time  in front  conns\n");
    for (int i = 0; i < r->nwho && (size_t)pos < n - 160; i++) {
        const struct energy_who *w = &r->who[i];
        pos += ksnprintf(b + pos, n - (size_t)pos, "  %-28s %6llu %7llu %7llu %7llu %7lus %8lus %6lu  (%llu%%)\n", w->id,
                         (unsigned long long)(w->uwh / 1000), (unsigned long long)(w->cpu_uwh / 1000),
                         (unsigned long long)(w->screen_uwh / 1000), (unsigned long long)(w->net_uwh / 1000),
                         (unsigned long)(w->cpu_ms / 1000), (unsigned long)w->front_s, (unsigned long)w->conns,
                         (unsigned long long)(w->uwh * 100 / t));
    }
    free(r);
    return pos;
}
