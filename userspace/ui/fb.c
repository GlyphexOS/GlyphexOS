/*
 * GlyphexOS - framebuffer, drawing primitives and text rendering.
 */
#define LOG_TAG "fb"
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <glyphex/config.h>
#include <glyphex/time.h>

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "FreeRTOS.h"
#include "task.h"

static uint8_t *fb;                       /* native, cached RAM */
static enum fb_rotation rot = FB_ROT_CW;
static int lw = EPD_HEIGHT, lh = EPD_WIDTH;
static struct { int x0, y0, x1, y1; bool any; } dmg;   /* native coordinates */
static kmutex_t fb_lock;

static void set_dims(void)
{
    if (rot == FB_ROT_CW || rot == FB_ROT_CCW) { lw = EPD_HEIGHT; lh = EPD_WIDTH; }
    else { lw = EPD_WIDTH; lh = EPD_HEIGHT; }
}

int fb_init(enum fb_rotation r)
{
    kmutex_init(&fb_lock);
    fb = malloc((size_t)EPD_WIDTH * EPD_HEIGHT);
    if (!fb) return -1;
    memset(fb, 0xFF, (size_t)EPD_WIDTH * EPD_HEIGHT);
    rot = r;
    set_dims();
    static const char *names[] = { "0", "cw", "180", "ccw" };
    LOGI("framebuffer %dx%d logical (rotation %s), native %dx%d", lw, lh, names[rot & 3],
         EPD_WIDTH, EPD_HEIGHT);
    return 0;
}

void fb_set_rotation(enum fb_rotation r) { rot = r; set_dims(); }
enum fb_rotation fb_rotation(void) { return rot; }
uint8_t *fb_native(void) { return fb; }

void fb_to_native(int lx, int ly, int *nx, int *ny)
{
    switch (rot) {
    case FB_ROT_CW:  *nx = ly;                  *ny = EPD_HEIGHT - 1 - lx; break;
    case FB_ROT_CCW: *nx = EPD_WIDTH - 1 - ly;  *ny = lx;                  break;
    case FB_ROT_180: *nx = EPD_WIDTH - 1 - lx;  *ny = EPD_HEIGHT - 1 - ly; break;
    default:         *nx = lx;                  *ny = ly;                  break;
    }
}

static inline uint8_t quant(uint8_t g)
{
    /* 16 gray levels; both nibbles set so either nibble may be sampled. */
    return (uint8_t)((g & 0xF0) | (g >> 4));
}

/* clip rectangle (logical coordinates); the whole screen when not set */
static int clip_x0, clip_y0, clip_x1 = 1 << 30, clip_y1 = 1 << 30;

void fb_set_clip(int x, int y, int w, int h)
{
    clip_x0 = x; clip_y0 = y; clip_x1 = x + w; clip_y1 = y + h;
}
void fb_clear_clip(void) { clip_x0 = clip_y0 = 0; clip_x1 = clip_y1 = 1 << 30; }

/* ------------------------------------------------------------ viewports
 *
 * A task may draw into a rectangle of the screen only (an app below the
 * system top bar): its coordinates start at the rectangle's corner,
 * fb_width()/fb_height() are the rectangle's size and nothing outside it is
 * touched. Other tasks (sleep screen, power-button banner, display task) keep
 * drawing on the whole screen. Native libraries of a package draw from the
 * package's task, so they get the same viewport. */
#define FB_VIEWPORTS 8
struct vp { const void *owner; int x, y, w, h; };
static struct vp vps[FB_VIEWPORTS];
static volatile int nvp;

#ifdef GLYPHEX_SIM
#include <pthread.h>
static inline const void *cur_owner(void) { return (const void *)pthread_self(); }
#else
static inline const void *cur_owner(void) { return (const void *)xTaskGetCurrentTaskHandle(); }
#endif

static inline const struct vp *my_vp(void)
{
    if (!nvp) return NULL;
    const void *o = cur_owner();
    for (int i = 0; i < FB_VIEWPORTS; i++)
        if (vps[i].owner == o) return &vps[i];
    return NULL;
}

void fb_set_viewport(int x, int y, int w, int h)
{
    const void *o = cur_owner();
    struct vp *v = NULL, *free_slot = NULL;
    uint32_t f = irq_save();
    for (int i = 0; i < FB_VIEWPORTS; i++) {
        if (vps[i].owner == o) v = &vps[i];
        else if (!vps[i].owner && !free_slot) free_slot = &vps[i];
    }
    bool off = w <= 0 || h <= 0 || (x == 0 && y == 0 && w >= lw && h >= lh);
    if (off) {
        if (v) { v->owner = NULL; nvp--; }
    } else {
        if (!v && free_slot) { v = free_slot; v->owner = o; nvp++; }
        if (v) { v->x = x; v->y = y; v->w = MIN(w, lw - x); v->h = MIN(h, lh - y); }
    }
    irq_restore(f);
}

int fb_width(void) { const struct vp *v = my_vp(); return v ? v->w : lw; }
int fb_height(void) { const struct vp *v = my_vp(); return v ? v->h : lh; }

/* Forget the viewport of a task that is gone (a stuck app the system removed). */
void fb_drop_viewport(const void *owner)
{
    uint32_t f = irq_save();
    for (int i = 0; i < FB_VIEWPORTS; i++)
        if (vps[i].owner == owner && owner) { vps[i].owner = NULL; nvp--; }
    irq_restore(f);
}

bool fb_get_viewport(struct rect *r)
{
    const struct vp *v = my_vp();
    if (!v) { if (r) *r = (struct rect){ 0, 0, lw, lh }; return false; }
    if (r) *r = (struct rect){ v->x, v->y, v->w, v->h };
    return true;
}

/* screen coordinates, no clip */
static inline void put_raw(int lx, int ly, uint8_t g)
{
    if ((unsigned)lx >= (unsigned)lw || (unsigned)ly >= (unsigned)lh) return;
    int nx, ny;
    fb_to_native(lx, ly, &nx, &ny);
    fb[(size_t)ny * EPD_WIDTH + nx] = g;
}

static inline uint8_t get_raw(int lx, int ly)
{
    int nx, ny;
    fb_to_native(lx, ly, &nx, &ny);
    return fb[(size_t)ny * EPD_WIDTH + nx];
}

/* the calling task's coordinates: clip rectangle, then its viewport */
static inline void put(int lx, int ly, uint8_t g)
{
    if (lx < clip_x0 || ly < clip_y0 || lx >= clip_x1 || ly >= clip_y1) return;
    const struct vp *v = my_vp();
    if (v) {
        if ((unsigned)lx >= (unsigned)v->w || (unsigned)ly >= (unsigned)v->h) return;
        lx += v->x; ly += v->y;
    }
    put_raw(lx, ly, g);
}

uint8_t fb_peek(int lx, int ly)
{
    const struct vp *v = my_vp();
    if (v) {
        if ((unsigned)lx >= (unsigned)v->w || (unsigned)ly >= (unsigned)v->h) return 0xFF;
        lx += v->x; ly += v->y;
    }
    if ((unsigned)lx >= (unsigned)lw || (unsigned)ly >= (unsigned)lh) return 0xFF;
    return get_raw(lx, ly);
}

void fb_poke(int lx, int ly, uint8_t g)
{
    put(lx, ly, quant(g));
}

static void damage_raw(int x, int y, int w, int h);
void fb_damage(int x, int y, int w, int h)
{
    const struct vp *v = my_vp();
    if (v) {
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > v->w) w = v->w - x;
        if (y + h > v->h) h = v->h - y;
        x += v->x; y += v->y;
    }
    damage_raw(x, y, w, h);
}

static void damage_raw(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    int ax, ay, bx, by;
    fb_to_native(x, y, &ax, &ay);
    fb_to_native(x + w - 1, y + h - 1, &bx, &by);
    int x0 = MIN(ax, bx), x1 = MAX(ax, bx), y0 = MIN(ay, by), y1 = MAX(ay, by);
    x0 = CLAMP(x0, 0, EPD_WIDTH - 1); x1 = CLAMP(x1, 0, EPD_WIDTH - 1);
    y0 = CLAMP(y0, 0, EPD_HEIGHT - 1); y1 = CLAMP(y1, 0, EPD_HEIGHT - 1);
    uint32_t f = irq_save();
    if (!dmg.any) {
        dmg.x0 = x0; dmg.y0 = y0; dmg.x1 = x1; dmg.y1 = y1; dmg.any = true;
    } else {
        dmg.x0 = MIN(dmg.x0, x0); dmg.y0 = MIN(dmg.y0, y0);
        dmg.x1 = MAX(dmg.x1, x1); dmg.y1 = MAX(dmg.y1, y1);
    }
    irq_restore(f);
}

void fb_damage_all(void)
{
    dmg.x0 = 0; dmg.y0 = 0; dmg.x1 = EPD_WIDTH - 1; dmg.y1 = EPD_HEIGHT - 1; dmg.any = true;
}

int fb_flush(int role, bool full)
{
    kmutex_lock(&fb_lock);
    uint32_t f = irq_save();
    bool any = dmg.any;
    int x0 = dmg.x0, y0 = dmg.y0, x1 = dmg.x1, y1 = dmg.y1;
    dmg.any = false;
    irq_restore(f);
    int r = 0;
    if (any && epdc_ready())
        r = epdc_update(fb, x0, y0, x1 - x0 + 1, y1 - y0 + 1, (enum wf_role)role, full);
    kmutex_unlock(&fb_lock);
    return r;
}

/* ------------------------------------------------------------ refresh policy */

static struct {
    int      full_every;          /* page turns between full refreshes (0 = never) */
    enum wf_role text_role;       /* GL16 (default) or REAGL */
    bool     fast_allowed;        /* A2/DU for black/white content */
} pol = { 6, WF_GL16, true };

static struct {
    uint32_t debt;                /* ghosting since the last full refresh, 1/1000 page turns */
    uint32_t partials;            /* partial updates since the last full refresh */
    bool     any;
    int      x0, y0, x1, y1;      /* area touched by partial updates since then */
    uint64_t fast_us;             /* when the last black/white update was */
} ghost;

static struct {
    uint32_t requests[5], promoted, upgraded, merged, updates, failures;
    uint64_t latency_ms_total;
    uint32_t latency_ms_max;
} fst;

static TaskHandle_t disp_task;
static volatile int pending_kind = -1;
static volatile uint32_t req_seq, done_seq;
static volatile uint64_t pending_since_us;

void fb_load_policy_config(void)
{
    pol.full_every = config_get_int("display.full_refresh_every", 6);
    if (pol.full_every < 0) pol.full_every = 0;
    const char *t = config_get("display.text_waveform", "gl16");
    pol.text_role = WF_GL16;
    if (!strcasecmp(t, "reagl"))
        /* REAGL (GLR16) needs an extra PXP "REAGL" pre-processing pass that
         * GlyphexOS does not implement yet; used without it, the image would
         * be subtly wrong. */
        LOGW("display.text_waveform = reagl is not supported yet; using GL16");
    pol.fast_allowed = config_get_bool("display.fast_updates", true);
    int delay = config_get_int("display.power_off_delay_ms", 1000);
    epdc_set_power_off_delay((uint32_t)delay);
    /* Several settings apply this at boot: log only real changes. */
    static int last[4] = { -1, -1, -1, -1 };
    int now[4] = { pol.full_every, (int)pol.text_role, pol.fast_allowed, delay };
    if (!memcmp(last, now, sizeof(now))) return;
    memcpy(last, now, sizeof(now));
    LOGI("refresh policy: text waveform %s, full refresh every %d page turns%s, fast updates %s, "
         "rails off %d ms after the last update", waveform_role_name(pol.text_role), pol.full_every,
         pol.full_every ? "" : " (never: ghosting will build up)", pol.fast_allowed ? "on" : "off",
         config_get_int("display.power_off_delay_ms", 1000));
}

static volatile bool calm;
void fb_set_calm(bool on)
{
    if (calm == on) return;
    calm = on;
    LOGD("%s", on ? "calm: no flashing refreshes" : "flashing refreshes allowed again");
}
bool fb_calm(void) { return calm; }

/* How much an update ghosts compared with GL16, in tenths. */
static uint32_t role_weight(enum wf_role r)
{
    switch (r) {
    case WF_A2: case WF_DU: return 20;            /* ghost the most */
    case WF_REAGL: case WF_DU4: return 15;
    default: return 10;
    }
}

static void ghost_add(int x0, int y0, int x1, int y1)
{
    if (!ghost.any) {
        ghost.x0 = x0; ghost.y0 = y0; ghost.x1 = x1; ghost.y1 = y1; ghost.any = true;
    } else {
        ghost.x0 = MIN(ghost.x0, x0); ghost.y0 = MIN(ghost.y0, y0);
        ghost.x1 = MAX(ghost.x1, x1); ghost.y1 = MAX(ghost.y1, y1);
    }
}


/* Perform one refresh of the native rectangle with the policy. fb_lock held. */
static int do_refresh(int kind, int x0, int y0, int x1, int y1)
{
    enum wf_role role = WF_GC16;
    bool full = false;
    const char *why = "";
    if (calm && kind == FB_FULL) { kind = FB_TEXT; x0 = 0; y0 = 0; x1 = EPD_WIDTH - 1; y1 = EPD_HEIGHT - 1; }
    if (calm && kind == FB_CLEAN) kind = FB_TEXT;
    if (kind == FB_FULL) {
        x0 = 0; y0 = 0; x1 = EPD_WIDTH - 1; y1 = EPD_HEIGHT - 1;
        role = WF_GC16;
        full = true;
        why = "requested";
    } else {
        int w = x1 - x0 + 1, h = y1 - y0 + 1;
        if (kind == FB_TYPING) {
            role = pol.fast_allowed ? WF_DU4 : pol.text_role;
            kind = FB_TEXT;
            goto typed;
        }
        if (kind == FB_CLEAN) {
            role = WF_GC16;
            full = true;
            why = "clean-up of an area";
            goto typed;
        }
        if (kind == FB_FAST) {
            bool panel_bw = false;
            bool new_bw = epdc_region_is_bw(fb, x0, y0, w, h, &panel_bw);
            if (pol.fast_allowed && new_bw) {
                /* A2 only drives black<->white: the old pixels must be B/W too. */
                role = panel_bw ? WF_A2 : WF_DU;
            } else {
                kind = FB_TEXT;                    /* gray content: DU would corrupt it */
                fst.upgraded++;
            }
        }
        if (kind == FB_TEXT) {
            role = pol.text_role;
            if (pol.full_every > 0 && !calm &&
                (ghost.debt >= (uint32_t)pol.full_every * 1000u || ghost.partials >= (uint32_t)pol.full_every * 10u)) {
                /* Clean the ghosting: flashing GC16 over everything touched since
                 * the last full refresh, plus this update. */
                if (ghost.any) {
                    x0 = MIN(x0, ghost.x0); y0 = MIN(y0, ghost.y0);
                    x1 = MAX(x1, ghost.x1); y1 = MAX(y1, ghost.y1);
                }
                role = WF_GC16;
                full = true;
                why = ghost.debt >= (uint32_t)pol.full_every * 1000u ? "ghosting (page turns)" : "ghosting (many small updates)";
                fst.promoted++;
            }
        }
    typed:;
    }
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    uint32_t changed = epdc_count_changed(fb, x0, y0, w, h);
    if (full)
        LOGD("full refresh %dx%d+%d+%d (%s, ghost debt %lu.%03lu page turns, %lu partials)", w, h,
             x0, y0, why, (unsigned long)(ghost.debt / 1000), (unsigned long)(ghost.debt % 1000),
             (unsigned long)ghost.partials);
    int r = epdc_update(fb, x0, y0, w, h, role, full);
    if (r < 0) {
        fst.failures++;
        return r;
    }
    fst.updates++;
    if (full) {
        bool covers = !ghost.any || (x0 <= ghost.x0 && y0 <= ghost.y0 && x1 >= ghost.x1 && y1 >= ghost.y1);
        if (covers) {
            ghost.debt = 0;
            ghost.partials = 0;
            ghost.any = false;
        }
    } else if (changed) {
        /* An update that changes 10% of the screen counts as one page turn. */
        uint32_t frac = (uint32_t)((uint64_t)changed * 10000u / ((uint32_t)EPD_WIDTH * EPD_HEIGHT));
        if (frac > 1000) frac = 1000;
        ghost.debt += frac * role_weight(role) / 10;
        /* A finger dragging a slider is a run of dozens of fast updates of one
         * strip. Counted one by one they reached the "many small updates"
         * limit, and letting go flashed the screen black; the run counts once
         * (the area it changed still adds to the debt). */
        bool run = false;
        if (role == WF_A2 || role == WF_DU) {
            uint64_t now = uptime_us();
            run = ghost.fast_us && now - ghost.fast_us < 500000u;
            ghost.fast_us = now;
        }
        if (!run)
            ghost.partials++;
        ghost_add(x0, y0, x1, y1);
    }
    return 0;
}

static void display_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        for (;;) {
            uint32_t f = irq_save();
            int kind = pending_kind;
            uint32_t seq = req_seq;
            uint64_t since = pending_since_us;
            bool any = dmg.any;
            int x0 = dmg.x0, y0 = dmg.y0, x1 = dmg.x1, y1 = dmg.y1;
            pending_kind = -1;
            if (kind >= 0) dmg.any = false;
            irq_restore(f);
            if (kind < 0)
                break;
            if (any || kind == FB_FULL) {
                kmutex_lock(&fb_lock);
                if (epdc_ready())
                    do_refresh(kind, x0, y0, x1, y1);
                kmutex_unlock(&fb_lock);
                uint32_t lat = (uint32_t)((uptime_us() - since) / 1000);
                fst.latency_ms_total += lat;
                if (lat > fst.latency_ms_max) fst.latency_ms_max = lat;
            }
            done_seq = seq;
        }
        epdc_poll_idle();
    }
}

int fb_start_display_task(void)
{
    if (disp_task) return 0;
    if (xTaskCreate(display_task, "display", 4096, NULL, tskIDLE_PRIORITY + 5, &disp_task) != pdPASS) {
        LOGE("cannot create the display task; refreshes will be synchronous");
        disp_task = NULL;
        return -1;
    }
    return 0;
}

static uint32_t request(enum fb_refresh_kind kind)
{
    uint32_t f = irq_save();
    if (pending_kind >= 0) fst.merged++;
    else pending_since_us = uptime_us();
    /* strength when merging: fast < typing < text < clean < full */
    static const int8_t rank[] = { [FB_FAST] = 0, [FB_TYPING] = 1, [FB_TEXT] = 2, [FB_CLEAN] = 3, [FB_FULL] = 4 };
    if (pending_kind < 0 || rank[kind] > rank[pending_kind]) pending_kind = (int)kind;
    uint32_t seq = ++req_seq;
    irq_restore(f);
    fst.requests[kind]++;
    return seq;
}

void fb_refresh(enum fb_refresh_kind kind)
{
    if (!disp_task || !can_block()) {
        fb_refresh_sync(kind);
        return;
    }
    request(kind);
    xTaskNotifyGive(disp_task);
}

int fb_refresh_sync(enum fb_refresh_kind kind)
{
    if (!disp_task || !can_block()) {
        /* No display task (early boot, panic): do it here. */
        kmutex_lock(&fb_lock);
        uint32_t f = irq_save();
        bool any = dmg.any;
        int x0 = dmg.x0, y0 = dmg.y0, x1 = dmg.x1, y1 = dmg.y1;
        dmg.any = false;
        irq_restore(f);
        int r = 0;
        fst.requests[kind]++;
        if ((any || kind == FB_FULL) && epdc_ready())
            r = do_refresh(kind, x0, y0, x1, y1);
        kmutex_unlock(&fb_lock);
        return r;
    }
    uint32_t seq = request(kind);
    xTaskNotifyGive(disp_task);
    uint64_t t0 = uptime_us();
    while ((int32_t)(done_seq - seq) < 0) {
        if (uptime_us() - t0 > 15000000ull) {
            LOGE("refresh did not complete within 15 s");
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return 0;
}

bool fb_wait_idle(uint32_t timeout_ms)
{
    uint64_t t0 = uptime_us();
    while ((pending_kind >= 0 || done_seq != req_seq || epdc_busy()) && can_block()) {
        if (uptime_us() - t0 > (uint64_t)timeout_ms * 1000) return false;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return true;
}

int fb_format_stats(char *b, size_t n)
{
    uint32_t total = fst.requests[0] + fst.requests[1] + fst.requests[2];
    return ksnprintf(b, n,
        "policy: text=%s full_refresh_every=%d fast_updates=%d\n"
        "requests: fast %lu, text %lu, full %lu (merged %lu)\n"
        "fast->text upgrades (gray content): %lu\n"
        "promoted to full refresh (ghosting): %lu\n"
        "updates done: %lu, failed: %lu\n"
        "latency: avg %lu ms, max %lu ms\n"
        "ghost debt now: %lu.%03lu page turns, %lu partial updates since last full refresh\n",
        waveform_role_name(pol.text_role), pol.full_every, pol.fast_allowed,
        (unsigned long)fst.requests[0], (unsigned long)fst.requests[1], (unsigned long)fst.requests[2],
        (unsigned long)fst.merged, (unsigned long)fst.upgraded, (unsigned long)fst.promoted,
        (unsigned long)fst.updates, (unsigned long)fst.failures,
        (unsigned long)(total ? fst.latency_ms_total / (fst.updates ? fst.updates : 1) : 0),
        (unsigned long)fst.latency_ms_max, (unsigned long)(ghost.debt / 1000),
        (unsigned long)(ghost.debt % 1000), (unsigned long)ghost.partials);
}

void fb_pixel(int x, int y, uint8_t g)
{
    put(x, y, quant(g));
    fb_damage(x, y, 1, 1);
}

/* Clip a rectangle in the caller's coordinates to its viewport (or the
 * screen) and turn it into screen coordinates. False if nothing is left. */
static bool vp_rect(int *x, int *y, int *w, int *h)
{
    const struct vp *v = my_vp();
    int vw = v ? v->w : lw, vh = v ? v->h : lh;
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*x + *w > vw) *w = vw - *x;
    if (*y + *h > vh) *h = vh - *y;
    if (*w <= 0 || *h <= 0) return false;
    if (v) { *x += v->x; *y += v->y; }
    return true;
}

void fb_fill_rect(int x, int y, int w, int h, uint8_t g)
{
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }
    if (x + w > clip_x1) w = clip_x1 - x;
    if (y + h > clip_y1) h = clip_y1 - y;
    if (!vp_rect(&x, &y, &w, &h)) return;
    g = quant(g);
    if (rot == FB_ROT_0) {
        for (int j = 0; j < h; j++)
            memset(fb + (size_t)(y + j) * EPD_WIDTH + x, g, (size_t)w);
    } else {
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
                put_raw(x + i, y + j, g);
    }
    damage_raw(x, y, w, h);
}

/* Invert a rectangle (dark mode for menus and dialogs drawn black on white). */
void fb_invert_rect(int x, int y, int w, int h)
{
    if (!vp_rect(&x, &y, &w, &h)) return;
    if (rot == FB_ROT_0) {
        for (int j = 0; j < h; j++) {
            uint8_t *p = fb + (size_t)(y + j) * EPD_WIDTH + x;
            for (int i = 0; i < w; i++) p[i] = (uint8_t)(0xFF - p[i]);
        }
    } else {
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
                put_raw(x + i, y + j, (uint8_t)(0xFF - get_raw(x + i, y + j)));
    }
    damage_raw(x, y, w, h);
}

void fb_clear(uint8_t g)
{
    const struct vp *v = my_vp();
    if (v) {                                  /* a viewport: only its rectangle */
        int c0 = clip_x0, c1 = clip_y0, c2 = clip_x1, c3 = clip_y1;
        fb_clear_clip();
        fb_fill_rect(0, 0, v->w, v->h, g);
        clip_x0 = c0; clip_y0 = c1; clip_x1 = c2; clip_y1 = c3;
        return;
    }
    memset(fb, quant(g), (size_t)EPD_WIDTH * EPD_HEIGHT);
    fb_damage_all();
}

void fb_hline(int x, int y, int w, int t, uint8_t g) { fb_fill_rect(x, y, w, t, g); }

void fb_rect(int x, int y, int w, int h, int t, uint8_t g)
{
    fb_fill_rect(x, y, w, t, g);
    fb_fill_rect(x, y + h - t, w, t, g);
    fb_fill_rect(x, y, t, h, g);
    fb_fill_rect(x + w - t, y, t, h, g);
}

void fb_fill_circle(int cx, int cy, int r, uint8_t g)
{
    g = quant(g);
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r)
                put(cx + dx, cy + dy, g);
    fb_damage(cx - r, cy - r, 2 * r + 1, 2 * r + 1);
}

void fb_circle(int cx, int cy, int r, int t, uint8_t g)
{
    g = quant(g);
    int ri = r - t;
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++) {
            int d = dx * dx + dy * dy;
            if (d <= r * r && d > ri * ri)
                put(cx + dx, cy + dy, g);
        }
    fb_damage(cx - r, cy - r, 2 * r + 1, 2 * r + 1);
}

int fb_text_width(const struct font *f, const char *s)
{
    return (int)strlen(s) * f->width;
}

static int text(int x, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg, bool mono)
{
    int x0 = x;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < f->first || c > f->last) c = '?';
        const unsigned char *gl = f->bits + (size_t)(c - f->first) * f->stride * f->height;
        for (int gy = 0; gy < f->height; gy++) {
            const unsigned char *row = gl + gy * f->stride;
            for (int gx = 0; gx < f->width; gx++) {
                unsigned a = (gx & 1) ? (row[gx / 2] & 0xF) : (row[gx / 2] >> 4);
                if (mono) a = a >= 7 ? 15 : 0;
                int v = bg + ((int)fg - (int)bg) * (int)a / 15;
                put(x + gx, y + gy, quant((uint8_t)v));
            }
        }
        x += f->width;
    }
    fb_damage(x0, y, x - x0, f->height);
    return x - x0;
}

int fb_text(int x, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg)
{
    return text(x, y, f, s, fg, bg, false);
}

int fb_text_mono(int x, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg)
{
    return text(x, y, f, s, fg, bg, true);
}

int fb_text_right(int right, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg)
{
    return fb_text(right - fb_text_width(f, s), y, f, s, fg, bg);
}

int fb_text_centered(int cx, int y, const struct font *f, const char *s, uint8_t fg, uint8_t bg)
{
    int w = fb_text_width(f, s);
    return fb_text(cx - w / 2, y, f, s, fg, bg);
}
