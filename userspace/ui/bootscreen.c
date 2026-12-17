/*
 * GlyphexOS - boot status screen: every hardware bring-up step with its
 * result, and the touch test button.
 */
#define LOG_TAG "bootscreen"
#include <glyphex/ui.h>
#include <glyphex/gfx.h>
#include <glyphex/i18n.h>
#include <glyphex/hwstatus.h>
#include <glyphex/epdc.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/powermon.h>

#include <string.h>

#define MARGIN     36
#define HEADER_H   190
#define ROW_H      38
#define BADGE_W    104
#define NAME_X     (MARGIN + BADGE_W + 18)
#define DETAIL_X   440

static struct button test_button, light_button, back_button;
static char summary[96];
static bool finished, visible;

const struct button *bootscreen_test_button(void) { return &test_button; }
const struct button *bootscreen_back_button(void) { return &back_button; }
const struct button *bootscreen_light_button(void) { return &light_button; }

bool ui_hit(const struct rect *r, int x, int y, int m)
{
    return x >= r->x - m && x < r->x + r->w + m && y >= r->y - m && y < r->y + r->h + m;
}

bool ui_hit_any_orientation(const struct rect *r, uint16_t rx, uint16_t ry, int m);

void ui_draw_button(const struct button *b, bool pressed)
{
    const struct rect *r = &b->r;
    uint8_t bg = pressed ? GRAY_BLACK : GRAY_WHITE, fg = pressed ? GRAY_WHITE : GRAY_BLACK;
    fb_fill_rect(r->x, r->y, r->w, r->h, bg);
    fb_rect(r->x, r->y, r->w, r->h, 5, GRAY_BLACK);
    fb_rect(r->x + 9, r->y + 9, r->w - 18, r->h - 18, 2, pressed ? GRAY_WHITE : GRAY_BLACK);
    int ty = r->y + (r->h - font_bold.height) / 2;
    int tx = r->x + (r->w - fb_text_width(&font_bold, b->label)) / 2;
    /* The pressed state is shown with a fast black/white update, so its
     * label is drawn without gray anti-aliasing pixels. */
    if (pressed) fb_text_mono(tx, ty, &font_bold, b->label, fg, bg);
    else fb_text(tx, ty, &font_bold, b->label, fg, bg);
}

#define BATT_W 236
#define BATT_H 74

int ui_draw_battery(int right, int y)
{
    struct pm_status st;
    bool ok = powermon_status(&st);
    fb_fill_rect(right - BATT_W, y, BATT_W, BATT_H, GRAY_WHITE);
    /* Icon: outline, terminal nub, fill proportional to the charge. */
    int iw = 66, ih = 32, ix = right - iw - 8, iy = y + 2;
    fb_rect(ix, iy, iw, ih, 3, GRAY_BLACK);
    fb_fill_rect(ix + iw, iy + 9, 7, ih - 18, GRAY_BLACK);
    char pct[16];
    if (ok) {
        int fill = (iw - 10) * (st.percent < 0 ? 0 : st.percent > 100 ? 100 : st.percent) / 100;
        fb_fill_rect(ix + 5, iy + 5, fill, ih - 10, GRAY_BLACK);
        ksnprintf(pct, sizeof(pct), "%d%%", st.percent);
    } else {
        ksnprintf(pct, sizeof(pct), "?");
    }
    fb_text_right(ix - 12, iy + (ih - font_bold.height) / 2, &font_bold, pct, GRAY_BLACK, GRAY_WHITE);
    const char *line = !ok ? NULL : st.full || (st.reason && !strcmp(st.reason, "limit")) ? "charged" : st.charging ? "charging"
                     : st.usb ? "USB power" : NULL;
    char left[24];
    if (!line && ok && st.minutes_left >= 0) {
        ksnprintf(left, sizeof(left), "~%d h left", st.minutes_left / 60);
        line = left;
    }
    if (line)
        fb_text_right(right, iy + ih + 8, &font_small, line, GRAY_BLACK, GRAY_WHITE);
    return BATT_H;
}

static int row_y(int id) { return HEADER_H + id * ROW_H; }

static void draw_header(void)
{
    int w = fb_width();
    fb_text_centered(w / 2, 34, &font_title, GLYPHEX_NAME, GRAY_BLACK, GRAY_WHITE);
    char line[96];
    ksnprintf(line, sizeof(line), "version %s - hardware bring-up", GLYPHEX_VERSION);
    fb_text_centered(w / 2, 112, &font_small, line, GRAY_BLACK, GRAY_WHITE);
    ui_draw_battery(w - MARGIN + 6, 30);
    fb_hline(MARGIN, HEADER_H - 22, w - 2 * MARGIN, 3, GRAY_BLACK);
}

static void draw_row(int id)
{
    const struct hw_item *it = hwstatus_get(id);
    if (!it) return;
    int w = fb_width();
    int y = row_y(id);
    if (y + ROW_H > fb_height() - 300) return;           /* list full */
    fb_fill_rect(0, y, w, ROW_H, GRAY_WHITE);

    /* Status badge */
    const char *label;
    uint8_t bg = GRAY_WHITE, fg = GRAY_BLACK;
    switch (it->state) {
    case HW_OK:      label = "OK";   break;
    case HW_WARN:    label = "WARN"; bg = GRAY_MID; fg = GRAY_BLACK; break;
    case HW_FAIL:    label = "FAIL"; bg = GRAY_BLACK; fg = GRAY_WHITE; break;
    case HW_SKIP:    label = "SKIP"; fg = GRAY_DARK; break;
    case HW_RUNNING: label = "...";  fg = GRAY_DARK; break;
    default:         label = "";     break;
    }
    int by = y + 3, bh = ROW_H - 6;
    fb_fill_rect(MARGIN, by, BADGE_W, bh, bg);
    fb_text_centered(MARGIN + BADGE_W / 2, y + (ROW_H - font_bold.height) / 2, &font_bold, label, fg, bg);
    fb_rect(MARGIN, by, BADGE_W, bh, 2, GRAY_BLACK);           /* border last: on top of the text cell */

    fb_text(NAME_X, y + (ROW_H - font_body.height) / 2, &font_body, it->name, GRAY_BLACK, GRAY_WHITE);

    char detail[80];
    int max_chars = (w - MARGIN - DETAIL_X) / font_small.width;
    if (max_chars > (int)sizeof(detail) - 1) max_chars = sizeof(detail) - 1;
    strncpy(detail, it->detail, (size_t)max_chars);
    detail[max_chars] = '\0';
    if ((int)strlen(it->detail) > max_chars && max_chars > 3)
        memcpy(detail + max_chars - 3, "...", 3);
    fb_text(DETAIL_X, y + (ROW_H - font_small.height) / 2 + 2, &font_small, detail, GRAY_BLACK, GRAY_WHITE);
}

/* Last error messages, in the space between the list and the footer. */
static void draw_errors(void)
{
    int w = fb_width(), h = fb_height();
    int top = row_y(hwstatus_count()) + 8, bottom = h - 296;
    int lines = (bottom - top - font_bold.height) / (font_small.height + 2);
    if (lines <= 0) return;
    if (lines > 6) lines = 6;
    char errs[6][96];
    int n = klog_recent_errors(errs, lines);
    fb_fill_rect(0, top, w, bottom - top, GRAY_WHITE);
    if (!n) return;
    fb_text(MARGIN, top, &font_bold, "Last errors:", GRAY_BLACK, GRAY_WHITE);
    int max_chars = (w - 2 * MARGIN) / font_small.width;
    for (int i = 0; i < n; i++) {
        errs[i][max_chars < 95 ? max_chars : 95] = '\0';
        fb_text(MARGIN, top + font_bold.height + i * (font_small.height + 2), &font_small, errs[i],
                GRAY_BLACK, GRAY_WHITE);
    }
}

static void draw_footer(void)
{
    int w = fb_width(), h = fb_height();
    int y = h - 290;
    draw_errors();
    fb_fill_rect(0, y, w, h - y, GRAY_WHITE);
    fb_hline(MARGIN, y, w - 2 * MARGIN, 3, GRAY_BLACK);
    if (summary[0])
        fb_text_centered(w / 2, y + 18, &font_bold, summary, GRAY_BLACK, GRAY_WHITE);
    if (finished) {
        ui_draw_button(&test_button, false);
        ui_draw_button(&light_button, false);
        ui_draw_button(&back_button, false);
    }
    fb_text_centered(w / 2, h - 72, &font_small, "Hold the power button for 2 seconds to power off.",
                     GRAY_BLACK, GRAY_WHITE);
    fb_text_centered(w / 2, h - 42, &font_small, "Logs: /var/log/ on the SD card (latest.log, power.log)",
                     GRAY_BLACK, GRAY_WHITE);
}

void bootscreen_draw_all(void)
{
    int w = fb_width(), h = fb_height();
    test_button.r = (struct rect){ (w - 960) / 2, h - 230, 300, 130 };
    test_button.label = "TOUCH TEST";
    light_button.r = (struct rect){ (w - 960) / 2 + 330, h - 230, 300, 130 };
    light_button.label = "LIGHT TEST";
    back_button.r = (struct rect){ (w - 960) / 2 + 660, h - 230, 300, 130 };
    back_button.label = "BACK";
    fb_clear(GRAY_WHITE);
    visible = true;
    draw_header();
    for (int i = 0; i < hwstatus_count(); i++)
        draw_row(i);
    draw_footer();
}

void bootscreen_update_item(int id)
{
    if (!epdc_ready()) return;
    draw_row(id);
    fb_refresh(FB_TEXT);            /* asynchronous: boot does not wait for the panel */
}

void bootscreen_update_battery(void)
{
    if (!epdc_ready() || !visible) return;
    ui_draw_battery(fb_width() - MARGIN + 6, 30);
    fb_refresh(FB_TEXT);
}

void bootscreen_finish(int ok, int warn, int fail)
{
    ksnprintf(summary, sizeof(summary), "%d OK, %d warnings, %d failures  (%lu ms)",
              ok, warn, fail, (unsigned long)uptime_ms());
    finished = true;
}

void bootscreen_show(void)
{
    if (!epdc_ready()) return;
    bootscreen_draw_all();
    visible = true;
    fb_refresh_sync(FB_FULL);      /* new screen: one clean flashing refresh */
}

/* A message that fills the screen. No battery level: "Powered off" and
 * "Restarting" stay as they are for minutes or weeks, and the number was
 * wrong soon after (E Ink keeps the last picture). */
void ui_message(const char *title, const char *line1, const char *line2)
{
    if (!epdc_ready()) return;
    int w = fb_width(), h = fb_height();
    visible = false;
    fb_clear(GRAY_WHITE);
    const struct pfont *ft = gfx_font("sans", 64, true), *fb = gfx_font("sans", 32, false);
    const char *line[2] = { line1, line2 };
    ui_draw_logo((w - 200) / 2, h / 2 - 430, 200, GRAY_BLACK, GRAY_WHITE);
    title = T(title);
    gfx_text((w - gfx_text_width(ft, title)) / 2, h / 2 - 170, ft, title, GRAY_BLACK);
    int y = h / 2 - 40;
    for (int i = 0; i < 2; i++) {
        if (!line[i]) continue;
        const char *t = T(line[i]);
        if (gfx_text_width(fb, t) <= w - 120) gfx_text((w - gfx_text_width(fb, t)) / 2, y, fb, t, GRAY_BLACK);
        else y += (gfx_text_wrap(60, y, fb, t, w - 120, 4, 6, GRAY_BLACK, true) - 1) * (gfx_line_height(fb) + 6);
        y += gfx_line_height(fb) + 16;
    }
    fb_refresh_sync(FB_FULL);
}
