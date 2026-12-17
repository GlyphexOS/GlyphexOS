/*
 * GlyphexOS - the system's own T("Software update") screen.
 *
 * Updates belong to the system, not to an app: this screen is drawn by the
 * kernel (like the boot menu), so it works whatever home manager or apps are
 * installed, and even when they are broken. It is opened from Settings >
 * Updates, from the update notifications ("system:update"), and from the
 * boot menu. It checks, downloads (with progress) and installs, using
 * userspace/system/update.c; the install itself runs from the init task after
 * this screen returns (update_install_requested).
 *
 * Runs in the init task with the session paused (runtime_set_system_ui).
 * update_tick() keeps running here, so a check that switches Wi-Fi on for
 * itself works while the screen is open.
 */
#define LOG_TAG "update"
#include <glyphex/ui.h>
#include <glyphex/i18n.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/update.h>
#include <glyphex/https.h>
#include <glyphex/wifi.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/power.h>

#include <string.h>

void system_shutdown(const char *why) __attribute__((noreturn));
void system_restart(void) __attribute__((noreturn));

#define M 48

static const struct pfont *F(int size, bool bold) { return gfx_font("sans", size, bold); }

static struct button btn_close, btn_main;

/* the boot menu's button look: rounded, the main action filled */
static void button(const struct button *b, bool filled, bool pressed)
{
    const struct rect *r = &b->r;
    bool dark = filled != pressed;
    gfx_fill_rrect(r->x, r->y, r->w, r->h, 18, dark ? GRAY_BLACK : GRAY_WHITE);
    gfx_rrect(r->x, r->y, r->w, r->h, 18, 4, GRAY_BLACK);
    const struct pfont *f = F(32, true);
    const char *t = T(b->label);
    gfx_text(r->x + (r->w - gfx_text_width(f, t)) / 2, r->y + (r->h - gfx_line_height(f)) / 2, f, t,
             dark ? GRAY_WHITE : GRAY_BLACK);
}
static char main_label[40];

/* what the main button does in this state ("" = nothing to do now) */
/* kept in English here: the code compares it; button() shows it translated */
static const char *main_action(const struct update_info *u)
{
    switch (u->state) {
    case UPD_AVAILABLE: return u->steps > 1 ? N_("Update to the newest") : N_("Download");
    case UPD_READY: return u->steps > 1 ? N_("Update to the newest") : N_("Install now");
    case UPD_CHECKING: case UPD_DOWNLOADING: case UPD_INSTALLING: return "";
    case UPD_FAILED:
        return (u->latest[0] && version_compare(u->latest, u->current) > 0) ? N_("Try again") : N_("Check now");
    default: return N_("Check now");
    }
}

static void draw(const struct update_info *u, const char *message)
{
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    ui_draw_battery(w - M + 6, 30);
    gfx_text(M, 50, F(52, true), T("Software update"), GRAY_BLACK);
    char line[200];
    ksnprintf(line, sizeof(line), T("This reader: GlyphexOS %s"), u->current);
    gfx_text(M, 132, F(28, false), line, 0x55);
    fb_hline(M, 186, w - 2 * M, 3, GRAY_BLACK);

    int y = 220;
    const char *head;
    char hb[160];
    switch (u->state) {
    case UPD_CHECKING: head = u->wifi_for_check ? T("Looking for updates (Wi-Fi is on for it)...") : T("Looking for updates..."); break;
    case UPD_UP_TO_DATE: ksnprintf(hb, sizeof(hb), T("GlyphexOS %s is up to date"), u->current); head = hb; break;
    case UPD_AVAILABLE: ksnprintf(hb, sizeof(hb), T("GlyphexOS %s is available"), u->latest); head = hb; break;
    case UPD_DOWNLOADING: ksnprintf(hb, sizeof(hb), T("Downloading GlyphexOS %s"), u->latest); head = hb; break;
    case UPD_READY: ksnprintf(hb, sizeof(hb), T("GlyphexOS %s is ready to install"), u->latest); head = hb; break;
    case UPD_INSTALLING: head = T("Installing..."); break;
    case UPD_FAILED: head = (u->latest[0] && version_compare(u->latest, u->current) > 0) ?
                            T("The update could not be downloaded") : T("Could not look for updates"); break;
    default: head = T("Tap Check now to look for a new GlyphexOS"); break;
    }
    y += gfx_text_wrap(M, y, F(38, true), head, w - 2 * M, 2, 4, GRAY_BLACK, true) * (gfx_line_height(F(38, true)) + 4) + 14;
    if (u->state == UPD_FAILED && u->error[0])
        y += gfx_text_wrap(M, y, F(26, false), u->error, w - 2 * M, 3, 2, GRAY_BLACK, true) * (gfx_line_height(F(26, false)) + 2) + 14;
    if (u->state == UPD_DOWNLOADING) {
        int64_t total = u->size > 0 ? u->size : 1;
        int pct = (int)(u->done * 100 / total);
        if (pct > 100) pct = 100;
        fb_rect(M, y, w - 2 * M, 44, 3, GRAY_BLACK);
        fb_fill_rect(M + 6, y + 6, (w - 2 * M - 12) * pct / 100, 32, GRAY_BLACK);
        y += 60;
        ksnprintf(line, sizeof(line), T("%d%%  (%lld of %lld MB)"), pct, (long long)(u->done >> 20), (long long)(total >> 20));
        gfx_text(M, y, F(26, false), line, 0x55);
        y += 50;
    }
    if (u->steps > 1 && u->state != UPD_UP_TO_DATE && u->state != UPD_CHECKING) {
        ksnprintf(line, sizeof(line), T("The newest is GlyphexOS %s. It takes %d updates from here; each one is installed by itself, with a restart in between."),
                  u->newest, u->steps);
        y += gfx_text_wrap(M, y, F(26, false), line, w - 2 * M, 3, 2, GRAY_BLACK, true) * (gfx_line_height(F(26, false)) + 2) + 16;
    }
    bool newer = u->latest[0] && version_compare(u->latest, u->current) > 0;
    if (newer && u->state != UPD_UP_TO_DATE) {
        /* what the release says about itself */
        if (!strcmp(u->importance, "critical") || !strcmp(u->importance, "recommended")) {
            const char *tag = !strcmp(u->importance, "critical") ? T("IMPORTANT UPDATE") : T("RECOMMENDED");
            int tw = gfx_text_width(F(22, true), tag) + 36;
            gfx_fill_rrect(M, y, tw, 44, 22, GRAY_BLACK);
            gfx_text(M + 18, y + 8, F(22, true), tag, GRAY_WHITE);
            y += 64;
        }
        if (u->backup || u->notice[0]) {
            char nb[600];
            ksnprintf(nb, sizeof(nb), "%s%s", u->backup ? T("Back up your files before installing (USB cable or FTP). ") : "",
                      u->notice);
            int lines = gfx_text_wrap(0, 0, F(26, false), nb, w - 2 * M - 48, 6, 2, 0, false);
            int bh = 24 + lines * (gfx_line_height(F(26, false)) + 2) + 20;
            gfx_rrect(M, y, w - 2 * M, bh, 14, 4, GRAY_BLACK);
            gfx_text_wrap(M + 24, y + 22, F(26, false), nb, w - 2 * M - 48, 6, 2, GRAY_BLACK, true);
            y += bh + 24;
        }
        if (u->notes[0]) {
            gfx_text(M, y, F(26, true), T("What is new"), 0x55);
            y += 44;
            y += gfx_text_wrap(M, y, F(28, false), u->notes, w - 2 * M, 9, 4, GRAY_BLACK, true) * (gfx_line_height(F(28, false)) + 4) + 10;
        }
        if (u->size > 0 && u->state == UPD_AVAILABLE) {
            ksnprintf(line, sizeof(line), T("Download: %lld MB. Your books, apps, notes and settings are kept."),
                      (long long)((u->size + (1 << 20) - 1) >> 20));
            gfx_text_wrap(M, y, F(24, false), line, w - 2 * M, 2, 2, 0x55, true);
        }
        if (u->state == UPD_READY) {
            gfx_text_wrap(M, y, F(24, false), T("Installing takes about a minute; every app closes and the reader "
                          "restarts. A power cut cannot break it: the next start finishes or undoes it."),
                          w - 2 * M, 3, 2, 0x55, true);
        }
    }
    /* message (an answer to the last tap), the summary, the buttons */
    char sum[400];
    update_status_text(sum, sizeof(sum));
    gfx_text_wrap(M, h - 330, F(22, false), sum, w - 2 * M, 2, 2, 0x55, true);
    if (message && message[0]) gfx_text_wrap(M, h - 262, F(24, true), message, w - 2 * M, 2, 2, GRAY_BLACK, true);
    btn_close = (struct button){ { M, h - 190, (w - 2 * M - 30) * 4 / 10, 110 }, N_("Close") };
    ksnprintf(main_label, sizeof(main_label), "%s", main_action(u));
    btn_main = (struct button){ { M + btn_close.r.w + 30, h - 190, w - 2 * M - 30 - btn_close.r.w, 110 }, main_label };
    button(&btn_close, false, false);
    if (main_label[0]) button(&btn_main, true, false);
    gfx_text(M, h - 60, F(20, false), T("Automatic checks, Wi-Fi and app updates: Settings > Updates"), 0x77);
}

static bool same(const struct update_info *a, const struct update_info *b)
{
    return a->state == b->state && a->done / (1 << 20) == b->done / (1 << 20) && !strcmp(a->latest, b->latest) &&
           !strcmp(a->error, b->error) && a->wifi_for_check == b->wifi_for_check;
}

/* Draw without waiting for input (simulator: gxsim --update). */
void update_screen_preview(const struct update_info *u, const char *message) { draw(u, message); }

#ifndef GLYPHEX_SIM
/* Returns when closed, or when an install was requested (the caller installs). */
void update_screen_run(void)
{
    struct update_info u, shown;
    update_get(&u);
    LOGI("software update screen: %s (latest %s)", update_state_name(u.state), u.latest[0] ? u.latest : "?");
    /* opening it is asking: look again when the last look is old or failed */
    if (u.state == UPD_IDLE || u.state == UPD_FAILED ||
        (u.state == UPD_UP_TO_DATE && time_wallclock_valid() && (uint32_t)time_wallclock() - u.last_check > 600))
        update_request_check();
    update_get(&u);
    char msg[160] = "";
    uint32_t opened = uptime_ms(), asked = opened - 60000;
    draw(&u, msg);
    fb_refresh_sync(FB_FULL);
    shown = u;
    for (;;) {
        struct input_event ev;
        bool got = input_wait(&ev, 400);
        update_tick();                                  /* a background check (Wi-Fi on for it) goes on */
        update_get(&u);
        if (got) {
            if (ev.type == EV_POWER_LONG) system_shutdown("power button held");
            if (ev.type == EV_POWER_RESTART) system_restart();
            if (ev.type == EV_POWER_SHORT) return;
            if (ev.type == EV_TOUCH_DOWN) {
                if (ui_hit(&btn_close.r, ev.x, ev.y, 16)) {
                    button(&btn_close, false, true);
                    fb_refresh_sync(FB_FAST);
                    update_stop_chain();
                    return;
                }
                if (main_label[0] && ui_hit(&btn_main.r, ev.x, ev.y, 16)) {
                    button(&btn_main, true, true);
                    fb_refresh_sync(FB_FAST);
                    msg[0] = 0;
                    if (!strcmp(main_label, "Update to the newest")) update_start_chain();
                    if (!strcmp(main_label, "Install now") || (u.steps > 1 && u.state == UPD_READY)) {
                        char err[200];
                        if (update_request_install(err, sizeof(err)) == 0) {
                            LOGI("software update screen: install requested");
                            return;
                        }
                        ksnprintf(msg, sizeof(msg), "%s", err);
                    } else if (!strcmp(main_label, "Download") || !strcmp(main_label, "Try again") ||
                               !strcmp(main_label, "Update to the newest")) {
                        bool online = https_online();
                        if (update_request_download() < 0)
                            ksnprintf(msg, sizeof(msg), "%s", !online ? T("Connect to Wi-Fi first (Settings > Wi-Fi & FTP).") :
                                      u.error[0] ? u.error : T("The download could not start."));
                        else if (!online)
                            ksnprintf(msg, sizeof(msg), T("Switching Wi-Fi on for the download..."));
                    } else {
                        if (update_request_check() < 0)
                            ksnprintf(msg, sizeof(msg), "%s", u.error[0] ? u.error : T("Connect to Wi-Fi first."));
                    }
                    update_get(&u);
                    draw(&u, msg);
                    fb_refresh_sync(FB_TEXT);
                    shown = u;
                    continue;
                }
            }
            if (ev.type == EV_BATTERY) { ui_draw_battery(fb_width() - M + 6, 30); fb_refresh(FB_TEXT); }
        }
        /* on the way to the newest version: the next step by itself */
        if (update_chain_running() && uptime_ms() - opened > 4000) {
            char err[200];
            if (u.state == UPD_READY && update_request_install(err, sizeof(err)) == 0) {
                LOGI("software update screen: installing the next step (%s)", u.latest);
                return;
            }
            if ((u.state == UPD_AVAILABLE || u.state == UPD_IDLE) && uptime_ms() - asked > 30000) {
                asked = uptime_ms();
                if (u.state == UPD_AVAILABLE) update_request_download(); else update_request_check();
            }
        }
        if (!same(&u, &shown)) {
            draw(&u, msg);
            fb_refresh(FB_TEXT);
            shown = u;
        }
    }
}
#endif
