/*
 * GlyphexOS - touch test: two-tap orientation calibration, then free drawing
 * with live coordinates. The calibration is saved to /etc/glyphex.conf.
 */
#define LOG_TAG "touchtest"
#include <glyphex/ui.h>
#include <glyphex/touch.h>
#include <glyphex/power.h>
#include <glyphex/epdc.h>
#include <glyphex/config.h>
#include <glyphex/kprintf.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

#include <stdlib.h>
#include <string.h>

#define TARGET_R 46

bool ui_hit_any_orientation(const struct rect *r, uint16_t rx, uint16_t ry, int m)
{
    int xs[8], ys[8];
    touch_map_candidates(rx, ry, xs, ys);
    for (int i = 0; i < 8; i++)
        if (ui_hit(r, xs[i], ys[i], m))
            return true;
    return false;
}

static void draw_target(int x, int y, bool active)
{
    fb_fill_circle(x, y, TARGET_R + 6, GRAY_WHITE);
    fb_circle(x, y, TARGET_R, 6, active ? GRAY_BLACK : GRAY_LIGHT);
    fb_fill_circle(x, y, 10, active ? GRAY_BLACK : GRAY_LIGHT);
    fb_hline(x - TARGET_R - 20, y - 1, 2 * TARGET_R + 40, 3, active ? GRAY_BLACK : GRAY_LIGHT);
    fb_fill_rect(x - 1, y - TARGET_R - 20, 3, 2 * TARGET_R + 40, active ? GRAY_BLACK : GRAY_LIGHT);
}

static void status_line(const char *s)
{
    int w = fb_width(), h = fb_height();
    fb_fill_rect(0, h - 120, w, 60, GRAY_WHITE);
    fb_text_centered(w / 2, h - 110, &font_body, s, GRAY_BLACK, GRAY_WHITE);
}

static void instruction(const char *s)
{
    int w = fb_width();
    fb_fill_rect(0, 130, w, 50, GRAY_WHITE);
    fb_text_centered(w / 2, 136, &font_body, s, GRAY_BLACK, GRAY_WHITE);
}

/* Wait for a touch-down; returns false on timeout or power button. */
static bool wait_tap(struct input_event *out, uint32_t timeout_ms)
{
    uint32_t t0 = uptime_ms();
    struct input_event ev;
    while (uptime_ms() - t0 < timeout_ms) {
        if (!input_wait(&ev, 200))
            continue;
        if (ev.type == EV_TOUCH_DOWN) { *out = ev; return true; }
        if (ev.type == EV_POWER_SHORT || ev.type == EV_POWER_LONG) { *out = ev; return false; }
    }
    out->type = EV_NONE;
    return false;
}

static long isqrt_l(long v)
{
    long r = 0;
    while ((r + 1) * (r + 1) <= v) r++;
    return r;
}

static bool calibrate(void)
{
    struct touch_calibration old;
    touch_get_calibration(&old);
    int w = fb_width(), h = fb_height();
    int tx[2] = { 140, w - 140 }, ty[2] = { 330, h - 260 };
    uint16_t rx[2], ry[2];
    for (int step = 0; step < 2; step++) {
        instruction(step == 0 ? "Step 1/2: tap the target at the TOP LEFT"
                              : "Step 2/2: tap the target at the BOTTOM RIGHT");
        draw_target(tx[step], ty[step], true);
        draw_target(tx[!step], ty[!step], false);
        fb_refresh(FB_TEXT);
        struct input_event ev;
        if (!wait_tap(&ev, 30000)) {
            LOGW("calibration step %d: no tap (timeout or power button)", step + 1);
            return false;
        }
        rx[step] = ev.raw_x;
        ry[step] = ev.raw_y;
        LOGI("calibration tap %d: raw (%u,%u), target (%d,%d)", step + 1, rx[step], ry[step], tx[step], ty[step]);
        draw_target(tx[step], ty[step], false);              /* acknowledge the tap */
        fb_refresh(FB_TEXT);
        /* swallow the matching release/moves */
        struct input_event e2;
        uint32_t t0 = uptime_ms();
        while (uptime_ms() - t0 < 400 && input_wait(&e2, 50))
            if (e2.type == EV_TOUCH_UP) break;
    }
    /* Pick the orientation that puts both taps closest to the targets. */
    int best = -1;
    long best_err = 0;
    for (int c = 0; c < 8; c++) {
        long err = 0;
        for (int s = 0; s < 2; s++) {
            int xs[8], ys[8];
            touch_map_candidates(rx[s], ry[s], xs, ys);
            long dx = xs[c] - tx[s], dy = ys[c] - ty[s];
            err += dx * dx + dy * dy;
        }
        if (best < 0 || err < best_err) { best = c; best_err = err; }
    }
    struct touch_calibration cal = { .swap_xy = best & 1, .invert_x = (best >> 1) & 1, .invert_y = (best >> 2) & 1 };
    LOGI("calibration result: swap_xy=%d invert_x=%d invert_y=%d (squared error %ld)",
         cal.swap_xy, cal.invert_x, cal.invert_y, best_err);
    /* The targets are at opposite corners: two taps close together in raw
     * coordinates, or a large residual, mean the taps missed. Never save such
     * a result (it would make the whole touch screen unusable). */
    long dxr = (long)rx[1] - rx[0], dyr = (long)ry[1] - ry[0];
    long raw_dist2 = dxr * dxr + dyr * dyr;
    long min_dist = (long)touch_info()->res_y / 3;
    if (best_err > 2 * 150L * 150L || raw_dist2 < min_dist * min_dist) {
        LOGW("calibration rejected: squared error %ld, raw tap distance %ld (need >= %ld); "
             "keeping swap_xy=%d invert_x=%d invert_y=%d", best_err, (long)isqrt_l(raw_dist2), min_dist,
             old.swap_xy, old.invert_x, old.invert_y);
        touch_set_calibration(&old);
        instruction("Taps missed the targets: calibration NOT changed.");
        fb_refresh(FB_TEXT);
        msleep(2000);
        return false;
    }
    touch_set_calibration(&cal);
    config_set("touch.swap_xy", cal.swap_xy ? "1" : "0");
    config_set("touch.invert_x", cal.invert_x ? "1" : "0");
    config_set("touch.invert_y", cal.invert_y ? "1" : "0");
    config_save(CONFIG_PATH);
    return true;
}

void touchtest_run(void)
{
    int w = fb_width(), h = fb_height();
    LOGI("touch test started");
    fb_clear(GRAY_WHITE);
    fb_text_centered(w / 2, 40, &font_title, "Touch test", GRAY_BLACK, GRAY_WHITE);
    fb_refresh(FB_FULL);

    bool calibrated = calibrate();

    struct button exit_btn = { { w - 250, 30, 220, 90 }, "EXIT" };
    fb_clear(GRAY_WHITE);
    fb_text(40, 40, &font_title, "Touch", GRAY_BLACK, GRAY_WHITE);
    ui_draw_button(&exit_btn, false);
    instruction(calibrated ? "Draw anywhere. Calibration saved." : "Draw anywhere. Calibration unchanged.");
    fb_rect(20, 190, w - 40, h - 330, 3, GRAY_BLACK);
    status_line("touch the screen...");
    fb_refresh(FB_FULL);

    unsigned taps = 0;
    struct input_event last_ev = { 0 };
    for (;;) {
        struct input_event ev;
        if (!input_wait(&ev, 500))
            continue;
        if (ev.type == EV_TOUCH_UP) {
            /* Finger lifted: now show the coordinates (gray text, GL16). */
            char line[96];
            ksnprintf(line, sizeof(line), "x=%u y=%u  raw=(%u,%u)  touches=%u",
                      last_ev.x, last_ev.y, last_ev.raw_x, last_ev.raw_y, taps);
            status_line(line);
            fb_refresh(FB_TEXT);
            continue;
        }
        if (ev.type == EV_POWER_SHORT || ev.type == EV_POWER_LONG) {
            LOGI("touch test left via power button");
            if (ev.type == EV_POWER_LONG) input_post(&ev);   /* let the caller power off */
            break;
        }
        if (ev.type != EV_TOUCH_DOWN && ev.type != EV_TOUCH_MOVE)
            continue;
        if (ev.type == EV_TOUCH_DOWN && ui_hit(&exit_btn.r, ev.x, ev.y, 20)) {
            ui_draw_button(&exit_btn, true);
            fb_refresh_sync(FB_FAST);
            LOGI("EXIT tapped after %u touches", taps);
            break;
        }
        if (ev.type == EV_TOUCH_DOWN) taps++;
        /* Draw this point and any queued moves in one update. */
        int r = ev.type == EV_TOUCH_DOWN ? 12 : 7;
        if (ev.y > 200 && ev.y < h - 145)
            fb_fill_circle(ev.x, ev.y, r, GRAY_BLACK);
        struct input_event more;
        int batched = 0;
        while (batched < 64 && input_wait(&more, 0)) {
            if (more.type == EV_TOUCH_MOVE || more.type == EV_TOUCH_DOWN) {
                if (more.y > 200 && more.y < h - 145)
                    fb_fill_circle(more.x, more.y, more.type == EV_TOUCH_DOWN ? 12 : 7, GRAY_BLACK);
                if (more.type == EV_TOUCH_DOWN) taps++;
                ev = more;
            } else if (more.type == EV_POWER_LONG || more.type == EV_POWER_SHORT) {
                input_post(&more);
                break;
            }
            batched++;
        }
        last_ev = ev;
        /* Strokes are pure black on white: A2, the fastest waveform. */
        fb_refresh(FB_FAST);
    }
    LOGI("touch test finished (%u touches)", taps);
}
