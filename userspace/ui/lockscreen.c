/*
 * GlyphexOS - the lock screen (include/glyphex/lockscreen.h, docs/users.md).
 *
 * Drawn by the system, so no app can draw over it or receive input while it
 * is up. Shows the time, the date, the battery, the user (a round picture
 * with their initial and their name) and:
 *   PIN        dots for the digits typed and a pad of round buttons 0-9,
 *              delete and OK, like a phone
 *   password   a box (dots, or the text with T("Show")) and a keyboard with
 *              letters, digits and symbols
 *   no lock    T("Continue") (several users: who is reading?)
 * T("Switch user") lists every user. Wrong tries: after 5 the screen waits
 * (30 s, doubling up to 15 min), and says so.
 */
#define LOG_TAG "lock"
#include <glyphex/lockscreen.h>
#include <glyphex/notify.h>
#include <glyphex/i18n.h>
#include <glyphex/users.h>
#include <glyphex/screens.h>
#include <glyphex/ui.h>
#include <glyphex/fb.h>
#include <glyphex/gfx.h>
#include <glyphex/power.h>
#include <glyphex/powermon.h>
#include <glyphex/time.h>
#include <glyphex/timezone.h>
#include <glyphex/settings.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <errno.h>
#include <string.h>
#include <ctype.h>

#include "mbedtls/platform_util.h"

#define W fb_width()
#define H fb_height()

static const struct pfont *F(int size, bool bold) { return gfx_font("sans", size, bold); }

enum mode { M_ENTER, M_CHOOSE };
enum layer { K_LOWER, K_UPPER, K_DIGITS, K_SYMBOLS };

static struct {
    enum mode mode;
    struct user_info users[USERS_MAX];
    int nusers;
    int sel;                    /* index of the user being unlocked */
    char secret[132];
    int len;
    enum layer layer;
    bool show;
    bool msg_clear_due;         /* the message line changed: redraw it when typing pauses */
    char msg[96];
    bool waiting;               /* the message is "try again in ..." */
    bool msg_bad;
    bool at_boot, allow_switch;
    struct rect keys[48];       /* hit areas (filled while drawing) */
    char key_ch[48][4];
    int nkeys;
    struct rect switch_btn, power_btn, ok_btn, show_btn, cont_btn;
    bool cancelable;            /* opened from the top bar: Cancel returns LS_CANCEL */
    int  news;                  /* unread notifications shown */
    bool picture;               /* the user's picture is behind the lock screen (0.11) */
    struct rect user_cards[USERS_MAX];
} S;

static void centered(int y, const struct pfont *f, const char *t, uint8_t g)
{
    gfx_text((W - gfx_text_width(f, t)) / 2, y, f, t, g);
}

static void draw_news(void);

/* What the header's battery shows now. Right after a wake the fuel gauge
 * still has the figure from before the sleep and corrects itself a few
 * seconds later: the lock screen kept the old one until it was unlocked. */
static int shown_battery = -1;

static int battery_key(void)
{
    struct pm_status st;
    if (!powermon_status(&st)) return -1;
    return st.percent * 8 + (st.full ? 4 : 0) + (st.charging ? 2 : 0) + (st.usb ? 1 : 0);
}

static void draw_battery(void)
{
    shown_battery = battery_key();
    ui_draw_battery(W - 28, 24);
}

static void draw_header(void)
{
    struct ktm tm;
    char clock[16] = "--:--", date[48] = "";
    if (time_wallclock_valid()) {
        unix_to_ktm((uint64_t)tz_local((int64_t)time_wallclock()), &tm);
        if (settings_get_int("time.24h", 1)) ksnprintf(clock, sizeof(clock), "%02d:%02d", tm.hour, tm.min);
        else ksnprintf(clock, sizeof(clock), "%d:%02d %s", (tm.hour + 11) % 12 + 1, tm.min, tm.hour < 12 ? "AM" : "PM");
        static const char *const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
        static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                              "September", "October", "November", "December" };
        ksnprintf(date, sizeof(date), "%s, %d %s", T(days[tm.wday % 7]), tm.mday, T(months[(tm.mon + 11) % 12]));
    }
    /* 0.11: over the user's lock screen picture the clock sits on a white card */
    int hy = 36 + gfx_line_height(F(64, true)) + 4 + gfx_line_height(F(28, false)) + (S.news > 0 ? gfx_line_height(F(24, true)) + 4 : 0);
    if (S.picture) gfx_fill_rrect(14, 10, W - 28, hy + 14, 26, GRAY_WHITE);
    centered(36, F(64, true), clock, GRAY_BLACK);
    centered(36 + gfx_line_height(F(64, true)) + 4, F(28, false), date, 0x44);
    draw_battery();
    if (!S.at_boot && S.mode == M_ENTER) draw_news();
}

static void refresh_part(enum fb_refresh_kind k) { fb_refresh(k); }

/* How many unread notifications there are: only the number, never their text
 * (setting lock.notifications). */
static int news_count(void)
{
    return settings_get_int("lock.notifications", 1) ? notify_unread() : 0;
}
static void draw_news(void)
{
    int y = 36 + gfx_line_height(F(64, true)) + 8 + gfx_line_height(F(28, false));
    const struct pfont *f = F(24, true);
    fb_fill_rect(260, y - 2, W - 520, gfx_line_height(f) + 4, GRAY_WHITE);
    if (S.news <= 0) return;
    char t[64];
    if (S.news == 1) ksnprintf(t, sizeof(t), "%s", T("1 new notification"));
    else ksnprintf(t, sizeof(t), T("%d new notifications"), S.news);
    centered(y, f, t, GRAY_BLACK);
}

static void avatar(int cx, int cy, int r, const struct user_info *u, bool filled)
{
    struct gfx_image *pic = users_avatar_load(u->name, 2 * r);    /* 0.11: the user's picture */
    if (pic) {
        fb_fill_circle(cx, cy, r + 6, GRAY_WHITE);
        users_avatar_draw(pic, cx, cy, r, filled ? 6 : 3);
        gfx_image_free(pic);
        return;
    }
    if (filled) fb_fill_circle(cx, cy, r, GRAY_BLACK);
    else { fb_fill_circle(cx, cy, r, GRAY_WHITE); fb_circle(cx, cy, r, 5, GRAY_BLACK); }
    char ini[4] = { (char)toupper((unsigned char)(u->display[0] ? u->display[0] : u->name[0])), 0 };
    const struct pfont *f = F(r > 60 ? 64 : 48, true);
    gfx_text(cx - gfx_text_width(f, ini) / 2, cy - gfx_line_height(f) / 2, f, ini, filled ? GRAY_WHITE : GRAY_BLACK);
}

static void text_button(struct rect *r, int x, int y, const char *label, bool right)
{
    const struct pfont *f = F(28, true);
    int w = gfx_text_width(f, label) + 48;
    r->x = right ? x - w : x; r->y = y; r->w = w; r->h = 76;
    gfx_fill_rrect(r->x, r->y, r->w, r->h, 38, GRAY_WHITE);          /* readable over a picture */
    gfx_rrect(r->x, r->y, r->w, r->h, 38, 3, GRAY_BLACK);
    gfx_text(r->x + 24, r->y + (r->h - gfx_line_height(f)) / 2, f, label, GRAY_BLACK);
}

static void add_key(int x, int y, int w, int h, const char *ch)
{
    if (S.nkeys >= 48) return;
    S.keys[S.nkeys] = (struct rect){ x, y, w, h };
    ksnprintf(S.key_ch[S.nkeys], 4, "%s", ch);
    S.nkeys++;
}

/* PIN: round buttons 1-9, delete 0 OK. Everything on the PIN screen below
 * the name is pure black and white (mono text, no gray): typing then only
 * ever needs the fast two-level waveform (~120 ms), never a 16-gray update. */
static const char *const PIN_LABELS[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "del", "0", "ok" };
#define PIN_R   78
#define PIN_GX  230
#define PIN_Y0  694
#define PIN_GY  178
#define PIN_MIN 4

static void pin_center(int i, int *cx, int *cy)
{
    *cx = W / 2 + (i % 3 - 1) * PIN_GX;
    *cy = PIN_Y0 + (i / 3) * PIN_GY;
}

static void draw_pin_key(int i)
{
    int cx, cy;
    pin_center(i, &cx, &cy);
    bool ok = i == 11, ready = S.len >= PIN_MIN;
    bool dark = ok && ready;                      /* OK turns black once the PIN can be checked */
    fb_fill_rect(cx - PIN_R - 2, cy - PIN_R - 2, 2 * PIN_R + 5, 2 * PIN_R + 5, GRAY_WHITE);
    fb_fill_circle(cx, cy, PIN_R, dark ? GRAY_BLACK : GRAY_WHITE);
    fb_circle(cx, cy, PIN_R, ok && !ready ? 2 : 4, GRAY_BLACK);
    uint8_t fg = dark ? GRAY_WHITE : GRAY_BLACK;
    bool was = gfx_set_mono(true);
    if (i == 9) {                                    /* a delete key: an arrow with a cross */
        int x = cx - 34, y = cy;
        gfx_line(x, y, x + 20, y - 26, 5, fg); gfx_line(x, y, x + 20, y + 26, 5, fg);
        gfx_line(x + 20, y - 26, x + 70, y - 26, 5, fg); gfx_line(x + 20, y + 26, x + 70, y + 26, 5, fg);
        gfx_line(x + 70, y - 26, x + 70, y + 26, 5, fg);
        gfx_line(x + 32, y - 12, x + 56, y + 12, 5, fg); gfx_line(x + 56, y - 12, x + 32, y + 12, 5, fg);
    } else {
        const struct pfont *f = F(i == 11 ? 40 : 56, i == 11 || ready || !ok);
        const char *t = i == 11 ? "OK" : PIN_LABELS[i];
        gfx_text(cx - gfx_text_width(f, t) / 2, cy - gfx_line_height(f) / 2, f, t, fg);
    }
    gfx_set_mono(was);
}

static void draw_pin_pad(void)
{
    for (int i = 0; i < 12; i++) {
        draw_pin_key(i);
        int cx, cy;
        pin_center(i, &cx, &cy);
        add_key(cx - PIN_R, cy - PIN_R, 2 * PIN_R, 2 * PIN_R, PIN_LABELS[i]);
    }
}

static const char *const ROWS[4][3] = {
    { "qwertyuiop", "asdfghjkl", "zxcvbnm" },
    { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" },
    { "1234567890", "-/:;()$&@", ".,?!'\"_" },
    { "[]{}#%^*+=", "\\|~<>`=+%", ".,?!'\"_" },
};

static void key_box(int x, int y, int w, int h, const char *label, bool dark, bool pressed)
{
    bool d = dark != pressed;
    gfx_fill_rrect(x + 3, y + 3, w - 6, h - 6, 14, d ? GRAY_BLACK : GRAY_WHITE);
    gfx_rrect(x + 3, y + 3, w - 6, h - 6, 14, 3, GRAY_BLACK);
    const struct pfont *f = F(strlen(label) > 1 ? 26 : 36, strlen(label) > 1);
    gfx_text(x + (w - gfx_text_width(f, label)) / 2, y + (h - gfx_line_height(f)) / 2, f, label, d ? GRAY_WHITE : GRAY_BLACK);
}

static void draw_keyboard(int pressed)
{
    int y0 = 820, kh = 116, kw = (W - 24) / 10;
    const char *const *rows = ROWS[S.layer];
    int k = 0;
    for (int r = 0; r < 3; r++) {
        const char *row = rows[r];
        int n = (int)strlen(row);
        int x = r == 0 ? 12 : r == 1 ? 12 + kw / 2 : 12 + kw * 3 / 2;
        if (r == 2) {
            key_box(12, y0 + 2 * kh, kw * 3 / 2, kh, S.layer >= K_DIGITS ? (S.layer == K_DIGITS ? "#+=" : "123") : "shift",
                    S.layer == K_UPPER, pressed == 100);
            add_key(12, y0 + 2 * kh, kw * 3 / 2, kh, "\x01");
        }
        for (int i = 0; i < n; i++, k++) {
            char ch[2] = { row[i], 0 };
            key_box(x + i * kw, y0 + r * kh, kw, kh, ch, false, pressed == k);
            add_key(x + i * kw, y0 + r * kh, kw, kh, ch);
        }
        if (r == 2) {
            int bx = x + n * kw;
            key_box(bx, y0 + 2 * kh, W - 12 - bx, kh, "del", false, pressed == 101);
            add_key(bx, y0 + 2 * kh, W - 12 - bx, kh, "\x08");
        }
    }
    int y = y0 + 3 * kh;
    key_box(12, y, kw * 2, kh, S.layer >= K_DIGITS ? "abc" : "123", false, pressed == 102);
    add_key(12, y, kw * 2, kh, "\x02");
    key_box(12 + kw * 2, y, kw * 5, kh, T("space"), false, pressed == 103);
    add_key(12 + kw * 2, y, kw * 5, kh, " ");
    key_box(12 + kw * 7, y, W - 24 - kw * 7, kh, "OK", true, pressed == 104);
    add_key(12 + kw * 7, y, W - 24 - kw * 7, kh, "\r");
}

#define ENTRY_Y 540

static void draw_entry_line(void)
{
    struct user_info *u = &S.users[S.sel];
    int y = ENTRY_Y;
    bool was = gfx_set_mono(true);
    if (u->lock == ULOCK_PIN) {
        /* Dots only: filled for every digit typed, rings for the (at least)
         * 4 a PIN has. Big and pure black/white, the first thing to show. */
        /* Only the dots' band (y+16..y+56): 0.10 cleared y-10..y+90, which
         * reaches into the top row of the pad (its circles start at
         * PIN_Y0 - PIN_R = y+76) and cut the tops off 1, 2 and 3 on every digit. */
        fb_fill_rect(36, y, W - 72, PIN_Y0 - PIN_R - 6 - y, GRAY_WHITE);
        int n = S.len > PIN_MIN ? S.len : PIN_MIN, gap = 68, r = 20;
        int x0 = W / 2 - (n - 1) * gap / 2;
        for (int i = 0; i < n; i++) {
            if (i < S.len) fb_fill_circle(x0 + i * gap, y + 36, r, GRAY_BLACK);
            else fb_circle(x0 + i * gap, y + 36, r, 3, GRAY_BLACK);
        }
    } else if (u->lock == ULOCK_PASSWORD) {
        fb_fill_rect(36, y - 10, W - 72, 110, GRAY_WHITE);
        int bx = 60, bw = W - 120 - 160;
        gfx_rrect(bx, y - 6, bw, 96, 20, 4, GRAY_BLACK);
        if (S.show) {
            const struct pfont *f = F(36, false);
            const char *t = S.secret;
            while (*t && gfx_text_width(f, t) > bw - 40) t++;
            gfx_text(bx + 20, y - 6 + (96 - gfx_line_height(f)) / 2, f, t, GRAY_BLACK);
        } else {
            int maxd = (bw - 40) / 30;
            for (int i = 0; i < S.len && i < maxd; i++) fb_fill_circle(bx + 30 + i * 30, y + 42, 9, GRAY_BLACK);
        }
        if (!S.len) {
            /* placeholder: a thin outline-like look without gray */
            gfx_text(bx + 24, y - 6 + (96 - gfx_line_height(F(30, false))) / 2, F(30, false), T("Password"), GRAY_BLACK);
        }
        text_button(&S.show_btn, W - 60, y + 4, S.show ? T("Hide") : T("Show"), true);
    }
    gfx_set_mono(was);
}

static void draw_message(void)
{
    int y = 466;
    fb_fill_rect(36, y, W - 72, 56, GRAY_WHITE);
    struct user_info *u = &S.users[S.sel];
    const char *m = S.msg[0] ? S.msg : u->lock == ULOCK_PIN ? T("Enter your PIN") : u->lock == ULOCK_PASSWORD ? T("Enter your password") : "";
    centered(y + 8, F(28, S.msg_bad), m, S.msg_bad ? GRAY_BLACK : 0x55);
}

static void draw(void)
{
    fb_clear(GRAY_WHITE);
    S.picture = screens_draw_picture("lock", 55);
    if (S.picture)                                   /* the part that is used: on white */
        gfx_fill_rrect(30, 200, W - 60, H - 200 - 130, 36, GRAY_WHITE);
    draw_header();
    S.nkeys = 0;
    memset(&S.switch_btn, 0, sizeof(S.switch_btn));
    memset(&S.power_btn, 0, sizeof(S.power_btn));
    memset(&S.ok_btn, 0, sizeof(S.ok_btn));
    memset(&S.show_btn, 0, sizeof(S.show_btn));
    memset(&S.cont_btn, 0, sizeof(S.cont_btn));
    if (S.mode == M_CHOOSE) {
        centered(250, F(48, true), T("Who is reading?"), GRAY_BLACK);
        int cols = S.nusers > 4 ? 3 : 2, cw = (W - 80) / cols, ch = 300;
        for (int i = 0; i < S.nusers; i++) {
            int x = 40 + (i % cols) * cw, y = 360 + (i / cols) * ch;
            struct user_info *u = &S.users[i];
            avatar(x + cw / 2, y + 100, 90, u, u->current);
            const struct pfont *f = F(32, true);
            char nm[48];
            ksnprintf(nm, sizeof(nm), "%s", u->display);
            gfx_text(x + (cw - gfx_text_width(f, nm)) / 2, y + 205, f, nm, GRAY_BLACK);
            const char *sub = u->lock == ULOCK_NONE ? "" : u->encrypted ? T("PIN or password · encrypted") : T("locked");
            if (u->lock == ULOCK_PIN) sub = u->encrypted ? T("PIN · encrypted") : "PIN";
            else if (u->lock == ULOCK_PASSWORD) sub = u->encrypted ? T("Password · encrypted") : T("Password");
            gfx_text(x + (cw - gfx_text_width(F(24, false), sub)) / 2, y + 250, F(24, false), sub, 0x55);
            S.user_cards[i] = (struct rect){ x, y, cw, ch };
        }
    } else {
        struct user_info *u = &S.users[S.sel];
        avatar(W / 2, 300, 90, u, true);
        centered(400, F(48, true), u->display, GRAY_BLACK);
        draw_message();
        if (u->lock == ULOCK_PIN) { draw_entry_line(); draw_pin_pad(); }
        else if (u->lock == ULOCK_PASSWORD) { draw_entry_line(); draw_keyboard(-1); }
        else {
            S.cont_btn = (struct rect){ W / 2 - 220, 620, 440, 120 };
            gfx_fill_rrect(S.cont_btn.x, S.cont_btn.y, S.cont_btn.w, S.cont_btn.h, 60, GRAY_BLACK);
            const struct pfont *f = F(40, true);
            gfx_text(W / 2 - gfx_text_width(f, T("Continue")) / 2, 620 + (120 - gfx_line_height(f)) / 2, f, T("Continue"), GRAY_WHITE);
        }
    }
    int by = H - 100;
    if (S.allow_switch && S.nusers > 1 && S.mode == M_ENTER) text_button(&S.switch_btn, 40, by, T("Switch user"), false);
    if (S.mode == M_CHOOSE && !S.at_boot) text_button(&S.switch_btn, 40, by, S.cancelable ? T("Cancel") : T("Back"), false);
    text_button(&S.power_btn, W - 40, by, S.at_boot ? T("Power off") : T("Sleep"), true);
    /* 0.11: the user's own text (Settings > Customize: "If found, please call ..."),
     * between the buttons, up to two lines */
    char note[160];
    screens_text("lock", note, sizeof(note));
    if (note[0]) {
        int l = (S.switch_btn.w ? S.switch_btn.x + S.switch_btn.w : 40) + 24, r = S.power_btn.x - 24;
        const struct pfont *fn = F(22, true);
        int lines = gfx_text_wrap(0, 0, fn, note, r - l - 24, 2, 2, 0, false);
        int lh = gfx_line_height(fn) + 2, nh = lines * lh + 16;
        int ny = by + 38 - nh / 2;
        gfx_fill_rrect(l, ny, r - l, nh, 16, GRAY_WHITE);
        gfx_text_wrap(l + 12, ny + 8, fn, note, r - l - 24, 2, 2, GRAY_BLACK, true);
    }
}


static int key_at(int x, int y)
{
    for (int i = 0; i < S.nkeys; i++) if (ui_hit(&S.keys[i], x, y, 4)) return i;
    return -1;
}

static void wipe(void) { mbedtls_platform_zeroize(S.secret, sizeof(S.secret)); S.len = 0; }

static void wait_message(const char *name)
{
    uint32_t w = users_wait_seconds(name);
    if (w) {
        ksnprintf(S.msg, sizeof(S.msg), T("Too many wrong tries. Try again in %lu %s."), (unsigned long)(w >= 120 ? (w + 59) / 60 : w),
                  w >= 120 ? T("min") : "s");
        S.msg_bad = true;
        S.waiting = true;
    }
}

/* the user picked a user card */
static void select_user(int i)
{
    S.sel = i;
    S.mode = M_ENTER;
    wipe();
    S.msg[0] = 0;
    S.msg_bad = false;
    S.layer = K_LOWER;
    wait_message(S.users[i].name);
}

static int try_unlock(char *out_user, size_t n, char *secret_out, size_t sn)
{
    struct user_info *u = &S.users[S.sel];
    ksnprintf(S.msg, sizeof(S.msg), u->encrypted ? T("Opening your home…") : T("Checking…"));
    S.msg_bad = S.waiting = false;
    draw_message();
    fb_refresh(FB_TEXT);                 /* shown while checking, not before */
    char err[96] = "";
    S.secret[S.len] = 0;
    int r = users_unlock(u->name, S.secret, err, sizeof(err));
    if (r == 0) {
        LOGI("%s unlocked", u->name);
        ksnprintf(out_user, n, "%s", u->name);
        if (secret_out) ksnprintf(secret_out, sn, "%s", S.secret);
        wipe();
        return 0;
    }
    wipe();
    int left = 5 - users_failures(u->name);
    if (r == -EACCES && left > 0) ksnprintf(S.msg, sizeof(S.msg), T("%s %d %s before a pause."), err, left, left == 1 ? T("try") : T("tries"));
    else ksnprintf(S.msg, sizeof(S.msg), "%s", err);
    S.msg_bad = true;
    wait_message(u->name);
    return r;
}

static bool (*power_hook)(const struct input_event *ev);
void lockscreen_set_power_hook(bool (*hook)(const struct input_event *ev)) { power_hook = hook; }

static void (*tick_hook)(void);
void lockscreen_set_tick_hook(void (*hook)(void)) { tick_hook = hook; }

static bool cancelable_next;

/* T("Switch user") from the top bar (0.11): who is reading? Cancel goes back. */
int lockscreen_choose(char *out_user, size_t n)
{
    cancelable_next = true;
    return lockscreen_run(NULL, false, true, out_user, n, NULL, 0);
}

int lockscreen_run(const char *user, bool at_boot, bool allow_switch, char *out_user, size_t n, char *secret_out, size_t sn)
{
    memset(&S, 0, sizeof(S));
    S.cancelable = cancelable_next;
    cancelable_next = false;
    S.at_boot = at_boot;
    S.allow_switch = allow_switch;
    S.nusers = users_list(S.users, USERS_MAX);
    if (!S.nusers) return LS_UNLOCKED;
    S.sel = 0;
    for (int i = 0; i < S.nusers; i++) if (user && !strcmp(S.users[i].name, user)) S.sel = i;
    S.mode = M_ENTER;
    if (!user && S.nusers > 1) S.mode = M_CHOOSE;
    wait_message(S.users[S.sel].name);
    if (!at_boot) S.news = news_count();
    draw();
    fb_refresh_sync(FB_FULL);
    LOGI("lock screen (%s, user %s)", at_boot ? "start" : "wake", S.users[S.sel].name);
    uint32_t last = uptime_ms();
    bool use_cover = settings_get_int("power.sleep_cover", 1);
    bool was_open = !cover_closed();
    for (;;) {
        struct input_event ev;
        if (!at_boot) {
            if (tick_hook) tick_hook();
            int news = news_count();
            if (news != S.news && S.mode == M_ENTER && !S.len) { S.news = news; draw_news(); refresh_part(FB_TEXT); }
        }
        if (battery_key() != shown_battery) { draw_battery(); refresh_part(FB_TEXT); }
        /* 0.12: the cover works here too. A magnetic cover that opens by
         * accident shows this screen; closing it again must put the reader
         * back to sleep (until 0.11 it stayed awake here for a minute, and
         * after a restart for five, then it switched itself off). The state
         * is checked, not only the event, so a quick open-close is not missed. */
        if (use_cover) {
            if (!cover_closed()) was_open = true;
            else if (was_open) {
                LOGI("lock screen: cover closed: back to sleep");
                wipe();
                return LS_SLEEP;
            }
        }
        uint32_t idle_limit = use_cover && !was_open ? 15000u : 45000u;      /* nobody sees it under the cover */
        if (!input_wait(&ev, S.msg_clear_due ? 700 : 1000)) {
            if (uptime_ms() - last > idle_limit) { wipe(); return LS_SLEEP; }
            if (S.msg_clear_due) { S.msg_clear_due = false; draw_message(); refresh_part(FB_TEXT); continue; }
            /* a running wait: count down */
            if (S.mode == M_ENTER && users_wait_seconds(S.users[S.sel].name) && (uptime_ms() / 1000) % 5 == 0) {
                wait_message(S.users[S.sel].name);
                draw_message();
                refresh_part(FB_TEXT);
            } else if (S.mode == M_ENTER && S.msg_bad && !users_wait_seconds(S.users[S.sel].name) && S.waiting) {
                S.msg[0] = 0; S.msg_bad = false; draw_message(); refresh_part(FB_TEXT);
            }
            continue;
        }
        if (ev.type != EV_BATTERY && ev.type != EV_COVER_CLOSED && ev.type != EV_COVER_OPENED) last = uptime_ms();
        if (ev.type == EV_POWER_SHORT || ev.type == EV_POWER_HOLD || ev.type == EV_POWER_LONG ||
            ev.type == EV_POWER_RESTART) {
            if (power_hook && power_hook(&ev)) {
                LOGI("lock screen: power button event %d handled by the system (wake press or hold)", ev.type);
                continue;
            }
            if (ev.type != EV_POWER_SHORT) continue;
            LOGI("lock screen: power button pressed: back to sleep");
            wipe();
            return LS_SLEEP;
        }
        if (ev.type != EV_TOUCH_DOWN) continue;
        int x = ev.x, y = ev.y;
        if (ui_hit(&S.power_btn, x, y, 10)) { wipe(); return at_boot ? LS_POWEROFF : LS_SLEEP; }
        if (ui_hit(&S.switch_btn, x, y, 10)) {
            if (S.cancelable && S.mode == M_CHOOSE) { wipe(); return LS_CANCEL; }
            if (S.mode == M_ENTER) S.mode = M_CHOOSE; else S.mode = M_ENTER;
            wipe();
            draw(); fb_refresh_sync(FB_FULL);
            continue;
        }
        if (S.mode == M_CHOOSE) {
            for (int i = 0; i < S.nusers; i++) if (ui_hit(&S.user_cards[i], x, y, 0)) {
                select_user(i);
                draw(); fb_refresh_sync(FB_FULL);
                break;
            }
            continue;
        }
        struct user_info *u = &S.users[S.sel];
        if (u->lock == ULOCK_NONE) {
            if (ui_hit(&S.cont_btn, x, y, 20)) {
                char err[96];
                if (users_unlock(u->name, "", err, sizeof(err)) == 0) { ksnprintf(out_user, n, "%s", u->name); return LS_UNLOCKED; }
            }
            continue;
        }
        if (users_wait_seconds(u->name)) { wait_message(u->name); draw_message(); refresh_part(FB_TEXT); continue; }
        if (u->lock == ULOCK_PASSWORD && ui_hit(&S.show_btn, x, y, 10)) { S.show = !S.show; draw_entry_line(); refresh_part(FB_TEXT); continue; }
        int k = key_at(x, y);
        if (k < 0) continue;
        const char *c = S.key_ch[k];
        bool submit = false;
        if (u->lock == ULOCK_PIN) {
            /* The dots first, on the finger's touch: a small pure black/white
             * area, shown with the fastest waveform. No key highlight (it
             * would cost two more updates per digit and delay the dots when
             * typing quickly). The display merges taps that come faster
             * than it can show them, so the dots always catch up at once. */
            bool was_ready = S.len >= PIN_MIN;
            if (!strcmp(c, "del")) { if (S.len) S.secret[--S.len] = 0; }
            else if (!strcmp(c, "ok")) submit = S.len >= PIN_MIN;
            else if (S.len < 12) { S.secret[S.len++] = c[0]; S.secret[S.len] = 0; }
            if (!submit) {
                draw_entry_line();
                if ((S.len >= PIN_MIN) != was_ready) draw_pin_key(11);
                refresh_part(FB_FAST);
            }
            if (!strcmp(c, "ok") && !submit) {
                ksnprintf(S.msg, sizeof(S.msg), T("A PIN has at least %d digits"), PIN_MIN);
                S.msg_bad = true;
                draw_message();
                refresh_part(FB_TEXT);
            } else if (S.msg_bad && !submit) {
                S.msg[0] = 0; S.msg_bad = false;
                S.msg_clear_due = true;                  /* when typing pauses: gray text is slow */
            }
        } else {
            bool relayout = false;
            if (c[0] == '\x01') { S.layer = S.layer == K_LOWER ? K_UPPER : S.layer == K_UPPER ? K_LOWER : S.layer == K_DIGITS ? K_SYMBOLS : K_DIGITS; relayout = true; }
            else if (c[0] == '\x02') { S.layer = S.layer >= K_DIGITS ? K_LOWER : K_DIGITS; relayout = true; }
            else if (c[0] == '\x08') { if (S.len) S.secret[--S.len] = 0; }
            else if (c[0] == '\r') submit = S.len >= 1;
            else if (S.len < 128) {
                S.secret[S.len++] = c[0];
                S.secret[S.len] = 0;
                if (S.layer == K_UPPER) { S.layer = K_LOWER; relayout = true; }   /* one capital, like a phone */
            }
            if (S.msg_bad && !submit) { S.msg[0] = 0; S.msg_bad = false; S.msg_clear_due = true; }
            if (!submit) {
                draw_entry_line();
                refresh_part(FB_FAST);
                if (relayout) {                          /* every key changes: a normal update */
                    S.nkeys = 0;
                    fb_fill_rect(36, 810, W - 72, H - 810 - 110, GRAY_WHITE);
                    draw_keyboard(-1);
                    refresh_part(FB_TEXT);
                }
            }
        }
        if (submit) {
            if (try_unlock(out_user, n, secret_out, sn) == 0) return LS_UNLOCKED;
            draw(); fb_refresh_sync(FB_TEXT);
        }
    }
}

/* gxsim: a picture of each screen (tools/sim) */
void lockscreen_preview(int what)
{
    memset(&S, 0, sizeof(S));
    S.nusers = 0;                              /* always the two sample users */
    {
        S.nusers = 2;
        ksnprintf(S.users[0].name, 33, "alex"); ksnprintf(S.users[0].display, 48, "Alex"); S.users[0].lock = ULOCK_PIN;
        S.users[0].encrypted = true;
        ksnprintf(S.users[1].name, 33, "sam"); ksnprintf(S.users[1].display, 48, "Sam"); S.users[1].lock = ULOCK_PASSWORD;
    }
    S.allow_switch = true;
    S.at_boot = what == 0;
    if (what == 2) { S.mode = M_CHOOSE; }
    else {
        S.sel = what == 1 ? 1 : 0;
        S.users[1].lock = ULOCK_PASSWORD;
        ksnprintf(S.secret, sizeof(S.secret), what == 1 ? "hunter" : "123");
        S.len = (int)strlen(S.secret);
    }
    if (what == 3) { ksnprintf(S.msg, sizeof(S.msg), "Wrong PIN. 3 tries before a pause."); S.msg_bad = true; }
    draw();
}
