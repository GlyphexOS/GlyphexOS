/*
 * GlyphexOS - boot menu: the system's own screen after hardware bring-up.
 *
 * Lists the installed home managers (.gxa files in ~/Homes). The first boot waits
 * for a choice; later boots count down and start the default one (tap to
 * stay). If a home manager stops with an error the system comes back here
 * and shows the error. Also: hardware status (with the touch test), power
 * off, and the logs: "Connect to computer" shares the card over USB, and
 * Wi-Fi + FTP serve it over the network (address shown). Drawn in C so it
 * works even when every package is broken, and reachable after any crash
 * (safe mode after crashes while starting, userspace/panic_hooks.c).
 */
#define LOG_TAG "bootmenu"
void system_restart(void) __attribute__((noreturn));
#include <glyphex/ui.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/frontlight.h>
#include <glyphex/epdc.h>
#include <glyphex/packages.h>
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/hwstatus.h>
#include <glyphex/powermon.h>
#include <glyphex/power.h>
#include <glyphex/paths.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include <glyphex/wifi.h>
#include <glyphex/ftp.h>
#include <glyphex/usbms.h>
#include <glyphex/update.h>

#include <string.h>

void system_shutdown(const char *why) __attribute__((noreturn));
/* userspace/init.c */
int  system_usb_state(void);
void system_usb_share(void);
bool system_safe_mode(void);
void panic_note_stable(void);

#define M        48
#define CARD_H   164
#define ICON     112

static struct rect cards[8];
static const struct package *card_pkg[8];
static int ncards;
static struct rect btn_hw, btn_off, btn_usb, btn_wifi, btn_upd;
static int conn_y;                       /* the "logs" status line */

static const struct pfont *F(int size, bool bold) { return gfx_font("sans", size, bold); }

static void center(int y, const struct pfont *f, const char *s, uint8_t g)
{
    gfx_text((fb_width() - gfx_text_width(f, s)) / 2, y, f, s, g);
}

static void button(const struct rect *r, const char *label, bool pressed)
{
    gfx_fill_rrect(r->x, r->y, r->w, r->h, 18, pressed ? GRAY_BLACK : GRAY_WHITE);
    gfx_rrect(r->x, r->y, r->w, r->h, 18, 4, GRAY_BLACK);
    const struct pfont *f = F(32, true);
    gfx_text(r->x + (r->w - gfx_text_width(f, label)) / 2, r->y + (r->h - gfx_line_height(f)) / 2, f, label,
             pressed ? GRAY_WHITE : GRAY_BLACK);
}

static void draw_card(int i, bool pressed, const char *def_id)
{
    const struct rect *r = &cards[i];
    const struct package *p = card_pkg[i];
    bool is_def = def_id && !strcmp(def_id, p->id);
    uint8_t bg = pressed ? GRAY_BLACK : GRAY_WHITE, fg = pressed ? GRAY_WHITE : GRAY_BLACK;
    gfx_fill_rrect(r->x, r->y, r->w, r->h, 20, bg);
    gfx_rrect(r->x, r->y, r->w, r->h, 20, is_def ? 5 : 2, GRAY_BLACK);
    int ix = r->x + 26, iy = r->y + (r->h - ICON) / 2;
    const struct gfx_image *icon = p->valid ? packages_icon(p->id, ICON) : NULL;
    if (icon && !pressed) gfx_image_draw(icon, ix + (ICON - icon->w) / 2, iy + (ICON - icon->h) / 2);
    else gfx_rrect(ix, iy, ICON, ICON, 16, 3, pressed ? GRAY_WHITE : 0x99);
    int tx = ix + ICON + 28, tw = r->x + r->w - tx - 24;
    const struct pfont *fn = F(40, true), *fs = F(24, false);
    int y = r->y + 18;
    int nw = gfx_text_ellipsis(tx, y, fn, p->name, tw - (is_def ? 150 : 0), fg);
    if (is_def) {
        const struct pfont *ft = F(20, true);
        int bw = gfx_text_width(ft, "DEFAULT") + 24;
        gfx_fill_rrect(tx + nw + 16, y + 12, bw, 34, 17, fg);
        gfx_text(tx + nw + 28, y + 15, ft, "DEFAULT", bg);
    }
    y += gfx_line_height(fn) + 2;
    char line[160];
    if (p->valid) ksnprintf(line, sizeof(line), "Version %s%s%s", p->version, p->author[0] ? " · " : "", p->author);
    else ksnprintf(line, sizeof(line), "Cannot start: %s", p->error);
    gfx_text_ellipsis(tx, y, fs, line, tw, fg);
    y += gfx_line_height(fs) + 2;
    if (p->valid && p->description[0]) gfx_text_ellipsis(tx, y, fs, p->description, tw, pressed ? fg : 0x55);
}

/* The logs, without opening the reader: USB cable or Wi-Fi + FTP. */
static char conn_line[160];
static int conn_usb = -1;

static void conn_text(char *b, size_t n, int usb)
{
    struct wifi_status ws;
    wifi_status(&ws);
    char ftp[80] = "";
    if (ws.state == WIFI_CONNECTED && ftp_running()) {
        char ip[20];
        wifi_format_ip(ws.ip, ip, sizeof(ip));
        int port = config_get_int("ftp.port", 21);
        if (port == 21) ksnprintf(ftp, sizeof(ftp), "FTP: ftp://%s", ip);
        else ksnprintf(ftp, sizeof(ftp), "FTP: ftp://%s:%d", ip, port);
    }
    const char *u = usb == USBC_HOST ? "Computer connected" : usb == USBC_POWER ? "Cable in (charger?)" :
                    usb == USBC_SHARED ? "Card shared" : "No USB cable";
    if (ftp[0]) ksnprintf(b, n, "%s  ·  %s (logs in /var/log)", u, ftp);
    else if (system_safe_mode()) ksnprintf(b, n, "%s  ·  Wi-Fi is off in safe mode", u);
    else if (ws.enabled && ws.state == WIFI_CONNECTED) ksnprintf(b, n, "%s  ·  Wi-Fi on, FTP off (Settings > Wi-Fi & FTP)", u);
    else if (ws.enabled) ksnprintf(b, n, "%s  ·  Wi-Fi: %s", u, ws.step[0] ? ws.step : "connecting…");
    else ksnprintf(b, n, "%s  ·  Wi-Fi off", u);
}

static void draw_connections(void)
{
    int w = fb_width();
    conn_usb = system_usb_state();
    conn_text(conn_line, sizeof(conn_line), conn_usb);
    fb_fill_rect(0, conn_y - 6, w, 50, GRAY_WHITE);
    const struct pfont *f = F(24, false);
    gfx_text_ellipsis(M, conn_y, f, conn_line, w - 2 * M, GRAY_BLACK);
    struct wifi_status ws;
    wifi_status(&ws);
    bool can_usb = conn_usb == USBC_HOST;
    gfx_fill_rrect(btn_usb.x, btn_usb.y, btn_usb.w, btn_usb.h, 18, GRAY_WHITE);
    gfx_rrect(btn_usb.x, btn_usb.y, btn_usb.w, btn_usb.h, 18, can_usb ? 4 : 2, can_usb ? GRAY_BLACK : 0x99);
    const struct pfont *fb = F(30, true);
    const char *ul = can_usb ? "Connect to computer" : "USB: plug in cable";
    gfx_text(btn_usb.x + (btn_usb.w - gfx_text_width(fb, ul)) / 2, btn_usb.y + (btn_usb.h - gfx_line_height(fb)) / 2,
             fb, ul, can_usb ? GRAY_BLACK : 0x77);
    bool wifi_on = ws.enabled && !wifi_background();
    const char *wl = system_safe_mode() ? "Wi-Fi: safe mode" : wifi_on ? "Wi-Fi + FTP: on" : "Wi-Fi + FTP: off";
    gfx_fill_rrect(btn_wifi.x, btn_wifi.y, btn_wifi.w, btn_wifi.h, 18, wifi_on ? GRAY_BLACK : GRAY_WHITE);
    gfx_rrect(btn_wifi.x, btn_wifi.y, btn_wifi.w, btn_wifi.h, 18, system_safe_mode() ? 2 : 4,
              system_safe_mode() ? 0x99 : GRAY_BLACK);
    gfx_text(btn_wifi.x + (btn_wifi.w - gfx_text_width(fb, wl)) / 2, btn_wifi.y + (btn_wifi.h - gfx_line_height(fb)) / 2,
             fb, wl, wifi_on ? GRAY_WHITE : system_safe_mode() ? 0x77 : GRAY_BLACK);
}

/* Redraw the connection row when something changed (cable, Wi-Fi, FTP). */
static void update_connections(void)
{
    int usb = system_usb_state();
    char line[160];
    conn_text(line, sizeof(line), usb);
    if (usb == conn_usb && !strcmp(line, conn_line)) return;
    draw_connections();
    fb_refresh(FB_TEXT);
}

static void draw(const char *error, const char *def_id, const char *countdown)
{
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    ui_draw_battery(w - M + 6, 30);
    center(56, F(64, true), GLYPHEX_NAME, GRAY_BLACK);
    char sub[96];
    ksnprintf(sub, sizeof(sub), "Boot menu · version %s", GLYPHEX_VERSION);
    center(150, F(28, false), sub, 0x55);

    /* hardware summary */
    int ok = 0, warn = 0, failn = 0;
    for (int i = 0; i < hwstatus_count(); i++) {
        enum hw_state s = hwstatus_get(i)->state;
        ok += s == HW_OK; warn += s == HW_WARN; failn += s == HW_FAIL;
    }
    char hw[96];
    ksnprintf(hw, sizeof(hw), "Hardware: %d OK, %d warning%s, %d failure%s", ok, warn, warn == 1 ? "" : "s",
              failn, failn == 1 ? "" : "s");
    center(204, F(28, failn > 0), hw, GRAY_BLACK);
    fb_hline(M, 262, w - 2 * M, 3, GRAY_BLACK);

    int y = 290;
    if (error && error[0]) {
        bool safe = !strncmp(error, "SAFE MODE: ", 11);
        const char *etext = safe ? error + 11 : error;
        const struct pfont *fe = F(24, false), *fb = F(28, true);
        int lines = gfx_text_wrap(0, 0, fe, etext, w - 2 * M - 48, 6, 2, 0, false);
        int bh = 24 + gfx_line_height(fb) + 8 + lines * (gfx_line_height(fe) + 2) + 20;
        gfx_fill_rrect(M, y, w - 2 * M, bh, 16, GRAY_BLACK);
        gfx_text(M + 24, y + 20, fb, !safe ? "The home manager stopped with an error" :
                 "Safe mode: GlyphexOS crashed while starting", GRAY_WHITE);
        gfx_text_wrap(M + 24, y + 24 + gfx_line_height(fb) + 8, fe, etext, w - 2 * M - 48, 6, 2, GRAY_WHITE, true);
        y += bh + 28;
    }
    gfx_text(M, y, F(32, true), "Choose a home manager", GRAY_BLACK);
    y += 60;
    ncards = 0;
    for (int i = 0; i < packages_count() && ncards < 8; i++) {
        const struct package *p = packages_at(i);
        if (p->type != PKG_HOME) continue;
        if (y + CARD_H > h - 520) break;
        cards[ncards] = (struct rect){ M, y, w - 2 * M, CARD_H };
        card_pkg[ncards] = p;
        draw_card(ncards, false, def_id);
        ncards++;
        y += CARD_H + 20;
    }
    if (!ncards) {
        gfx_text_wrap(M, y, F(28, false),
                      "No home manager is installed. Copy a home manager package (.gxa) into "
                      "/home/reader/Homes on the SD card.", w - 2 * M, 4, 4, GRAY_BLACK, true);
    }
    if (countdown && countdown[0])
        center(h - 490, F(28, true), countdown, GRAY_BLACK);
    conn_y = h - 430;
    btn_usb = (struct rect){ M, h - 370, (w - 2 * M - 30) / 2, 110 };
    btn_wifi = (struct rect){ btn_usb.x + btn_usb.w + 30, h - 370, w - 2 * M - 30 - btn_usb.w, 110 };
    int bw3 = (w - 2 * M - 40) / 3;
    btn_hw = (struct rect){ M, h - 220, bw3, 110 };
    btn_upd = (struct rect){ M + bw3 + 20, h - 220, bw3, 110 };
    btn_off = (struct rect){ M + 2 * (bw3 + 20), h - 220, w - 2 * M - 2 * (bw3 + 20), 110 };
    draw_connections();
    button(&btn_hw, "Hardware", false);
    button(&btn_upd, "Update", false);
    button(&btn_off, "Power off", false);
    center(h - 84, F(20, false), "Logs: /var/log on the SD card  ·  Hold the power button to switch off", 0x55);
}

static bool hit(const struct rect *r, int x, int y) { return ui_hit(r, x, y, 12); }

/* Draw the boot menu without waiting for input (simulator, documentation). */
void bootmenu_preview(const char *error, const char *countdown)
{
    const char *saved = config_get("system.home", NULL);
    draw(error, saved, countdown);
}

void hwstatus_screen(void)
{
    bootscreen_show();
    for (;;) {
        struct input_event ev;
        if (!input_wait(&ev, 1000)) continue;
        if (ev.type == EV_POWER_LONG) system_shutdown("power button held");
        if (ev.type == EV_POWER_RESTART) system_restart();
        if (ev.type == EV_BATTERY) { bootscreen_update_battery(); continue; }
        if (ev.type != EV_TOUCH_DOWN) continue;
        const struct button *t = bootscreen_test_button(), *b = bootscreen_back_button(), *l = bootscreen_light_button();
        if (ui_hit(&l->r, ev.x, ev.y, 10) || ui_hit_any_orientation(&l->r, ev.raw_x, ev.raw_y, 10)) {
            ui_draw_button(l, true);
            fb_refresh_sync(FB_FAST);
            frontlight_self_test();             /* warm, then cold, up and down; logged */
            ui_draw_button(l, false);
            fb_refresh_sync(FB_FAST);
        } else if (ui_hit(&t->r, ev.x, ev.y, 10) || ui_hit_any_orientation(&t->r, ev.raw_x, ev.raw_y, 10)) {
            ui_draw_button(t, true);
            fb_refresh_sync(FB_FAST);
            touchtest_run();
            bootscreen_show();
        } else if (ui_hit(&b->r, ev.x, ev.y, 20) || ui_hit_any_orientation(&b->r, ev.raw_x, ev.raw_y, 20)) {
            ui_draw_button(b, true);
            fb_refresh_sync(FB_FAST);
            return;
        }
    }
}

const struct package *bootmenu_run(bool allow_autostart, const char *error)
{
    const char *saved = config_get("system.home", NULL);   /* NULL on the first boot */
    char def_id[64] = "";
    if (saved) ksnprintf(def_id, sizeof(def_id), "%s", saved);
    const struct package *def = def_id[0] ? packages_find(def_id) : NULL;
    if (def && !def->valid) def = NULL;
    int timeout = settings_get_int("system.boot_menu_timeout", 3);
    bool counting = allow_autostart && def && timeout >= 0 && !(error && error[0]);
    if (counting && timeout == 0) {
        LOGI("starting the default home manager %s", def->id);
        return def;
    }
    uint32_t deadline = uptime_ms() + (uint32_t)timeout * 1000u;
    int shown = -1;
    char cd[96] = "";
    if (counting) {
        shown = timeout;
        ksnprintf(cd, sizeof(cd), "Starting %s in %d s  ·  tap anywhere to stay here", def->name, shown);
    } else if (!def_id[0]) {
        ksnprintf(cd, sizeof(cd), "Tap a home manager to start it. It becomes the default.");
    }
    draw(error, def_id[0] ? def_id : NULL, cd);
    fb_refresh_sync(FB_FULL);
    LOGI("boot menu: %d home managers, default %s%s", ncards, def_id[0] ? def_id : "(none, first boot)",
         counting ? ", counting down" : "");

    for (;;) {
        struct input_event ev;
        bool got = input_wait(&ev, counting ? 200 : 1000);
        if (counting) {
            int left = (int)((int32_t)(deadline - uptime_ms()) + 999) / 1000;
            if (left <= 0) {
                LOGI("countdown over: starting %s", def->id);
                return def;
            }
            if (left != shown) {
                shown = left;
                ksnprintf(cd, sizeof(cd), "Starting %s in %d s  ·  tap anywhere to stay here", def->name, left);
                int h = fb_height();
                fb_fill_rect(0, h - 496, fb_width(), 56, GRAY_WHITE);
                center(h - 490, F(28, true), cd, GRAY_BLACK);
                fb_refresh(FB_TEXT);
            }
        }
        panic_note_stable();
        update_connections();
        if (!got) continue;
        if (ev.type == EV_POWER_LONG) system_shutdown("power button held");
        if (ev.type == EV_POWER_RESTART) system_restart();
        if (ev.type == EV_BATTERY) { ui_draw_battery(fb_width() - M + 6, 30); fb_refresh(FB_TEXT); continue; }
        if (ev.type != EV_TOUCH_DOWN) continue;
        if (counting) {                               /* any tap stops the countdown */
            counting = false;
            int h = fb_height();
            fb_fill_rect(0, h - 496, fb_width(), 56, GRAY_WHITE);
            center(h - 490, F(28, true), "Countdown stopped. Tap a home manager to start it.", GRAY_BLACK);
            fb_refresh(FB_TEXT);
        }
        for (int i = 0; i < ncards; i++) {
            if (!hit(&cards[i], ev.x, ev.y)) continue;
            const struct package *p = card_pkg[i];
            if (!p->valid) {
                LOGW("%s cannot be started: %s", p->id, p->error);
                break;
            }
            draw_card(i, true, def_id);
            fb_refresh_sync(FB_FAST);
            char err[96];
            if (settings_set("system.home", p->id, err, sizeof(err)) < 0) LOGW("%s", err);
            return p;
        }
        if (hit(&btn_usb, ev.x, ev.y) && system_usb_state() == USBC_HOST) {
            LOGI("boot menu: sharing the card over USB");
            system_usb_share();
            draw(error, def_id[0] ? def_id : NULL, "");
            fb_refresh_sync(FB_FULL);
            continue;
        }
        if (hit(&btn_wifi, ev.x, ev.y) && !system_safe_mode()) {
            struct wifi_status ws;
            wifi_status(&ws);
            bool on = !(ws.enabled && !wifi_background());
            char err[96];
            LOGI("boot menu: Wi-Fi %s", on ? "on" : "off");
            if (on && !wifi_saved_count()) {
                ksnprintf(conn_line, sizeof(conn_line), "No saved Wi-Fi network: add one in the home manager first");
                fb_fill_rect(0, conn_y - 6, fb_width(), 50, GRAY_WHITE);
                gfx_text_ellipsis(M, conn_y, F(24, true), conn_line, fb_width() - 2 * M, GRAY_BLACK);
                fb_refresh(FB_TEXT);
                continue;
            }
            if (settings_set("wifi.enabled", on ? "1" : "0", err, sizeof(err)) < 0) LOGW("%s", err);
            /* FTP follows Wi-Fi unless the user said otherwise: for logs, make sure it runs */
            if (on && !strcmp(config_get("ftp.mode", "follow"), "stay_off"))
                settings_set("ftp.enabled", "1", err, sizeof(err));
            draw_connections();
            fb_refresh(FB_TEXT);
            continue;
        }
        if (hit(&btn_upd, ev.x, ev.y)) {
            /* the system's own update screen: works even when no home manager starts */
            button(&btn_upd, "Update", true);
            fb_refresh_sync(FB_FAST);
            update_screen_run();
            if (update_install_requested()) {
                update_install_now();                     /* restarts on success */
                system_restart();
            }
            draw(error, def_id[0] ? def_id : NULL, "");
            fb_refresh_sync(FB_FULL);
            continue;
        }
        if (hit(&btn_hw, ev.x, ev.y)) {
            button(&btn_hw, "Hardware", true);
            fb_refresh_sync(FB_FAST);
            hwstatus_screen();
            draw(error, def_id[0] ? def_id : NULL, "");
            fb_refresh_sync(FB_FULL);
        } else if (hit(&btn_off, ev.x, ev.y)) {
            button(&btn_off, "Power off", true);
            fb_refresh_sync(FB_FAST);
            system_shutdown("boot menu");
        }
    }
}
