/*
 * GlyphexOS - boot menu: the system's own screen after hardware bring-up.
 *
 * Lists the installed home managers (.gxa files in ~/Homes). The first boot waits
 * for a choice; later boots count down and start the default one (tap to
 * stay). If a home manager stops with an error the system comes back here
 * and shows the error. Also: hardware status (with the touch test) and
 * power off. Drawn in C so it works even when every package is broken.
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

#include <string.h>

void system_shutdown(const char *why) __attribute__((noreturn));

#define M        48
#define CARD_H   164
#define ICON     112

static struct rect cards[8];
static const struct package *card_pkg[8];
static int ncards;
static struct rect btn_hw, btn_off;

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
        const struct pfont *fe = F(24, false), *fb = F(28, true);
        int lines = gfx_text_wrap(0, 0, fe, error, w - 2 * M - 48, 6, 2, 0, false);
        int bh = 24 + gfx_line_height(fb) + 8 + lines * (gfx_line_height(fe) + 2) + 20;
        gfx_fill_rrect(M, y, w - 2 * M, bh, 16, GRAY_BLACK);
        gfx_text(M + 24, y + 20, fb, "The home manager stopped with an error", GRAY_WHITE);
        gfx_text_wrap(M + 24, y + 24 + gfx_line_height(fb) + 8, fe, error, w - 2 * M - 48, 6, 2, GRAY_WHITE, true);
        y += bh + 28;
    }
    gfx_text(M, y, F(32, true), "Choose a home manager", GRAY_BLACK);
    y += 60;
    ncards = 0;
    for (int i = 0; i < packages_count() && ncards < 8; i++) {
        const struct package *p = packages_at(i);
        if (p->type != PKG_HOME) continue;
        if (y + CARD_H > h - 330) break;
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
        center(h - 290, F(28, true), countdown, GRAY_BLACK);
    btn_hw = (struct rect){ M, h - 220, (w - 2 * M - 30) * 6 / 10, 110 };
    btn_off = (struct rect){ btn_hw.x + btn_hw.w + 30, h - 220, w - 2 * M - 30 - btn_hw.w, 110 };
    button(&btn_hw, "Hardware status", false);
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
                fb_fill_rect(0, h - 296, fb_width(), 56, GRAY_WHITE);
                center(h - 290, F(28, true), cd, GRAY_BLACK);
                fb_refresh(FB_TEXT);
            }
        }
        if (!got) continue;
        if (ev.type == EV_POWER_LONG) system_shutdown("power button held");
        if (ev.type == EV_POWER_RESTART) system_restart();
        if (ev.type == EV_BATTERY) { ui_draw_battery(fb_width() - M + 6, 30); fb_refresh(FB_TEXT); continue; }
        if (ev.type != EV_TOUCH_DOWN) continue;
        if (counting) {                               /* any tap stops the countdown */
            counting = false;
            int h = fb_height();
            fb_fill_rect(0, h - 296, fb_width(), 56, GRAY_WHITE);
            center(h - 290, F(28, true), "Countdown stopped. Tap a home manager to start it.", GRAY_BLACK);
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
        if (hit(&btn_hw, ev.x, ev.y)) {
            button(&btn_hw, "Hardware status", true);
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
