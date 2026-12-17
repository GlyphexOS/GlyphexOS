/*
 * GlyphexOS - starting without flashing.
 *
 * E Ink keeps its picture without power, so the panel still shows what the
 * last session left there ("Powered off", "Restarting"). That picture is
 * saved on the card right after it was drawn; the next start reads it, tells
 * the display driver that this is what the pixels show now, and goes on with
 * ordinary updates. Without it (first start of a card, battery ran out, a
 * crash) the state of the pixels is unknown and the driver has to clear the
 * panel once with the flashing INIT waveform.
 *
 * The file is deleted as soon as it was read: a start that ends in a crash
 * must not leave an old picture behind for the next one.
 *
 * While starting, the screen shows the logo and a line that fills up. The
 * list of hardware steps is in the boot menu under "Hardware"
 * (debug.boot_details = 1 in /etc/glyphex.conf shows it while starting).
 */
#define LOG_TAG "splash"
#include <glyphex/ui.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/paths.h>

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ------------------------------------------------------------ the logo */

/* The mark (brand/logo.svg) on a 256 x 256 field: a hexagon that is a G. */
static const float MARK[][2] = {
    { 207.0f, 56.3f }, { 128.0f, 10.7f }, { 26.4f, 69.3f }, { 26.4f, 186.7f }, { 128.0f, 245.3f },
    { 229.6f, 186.7f }, { 229.6f, 113.0f }, { 128.0f, 113.0f }, { 128.0f, 143.0f }, { 199.6f, 143.0f },
    { 199.6f, 169.3f }, { 128.0f, 210.7f }, { 56.4f, 169.3f }, { 56.4f, 86.7f }, { 128.0f, 45.3f },
    { 207.0f, 90.9f },
};

void ui_draw_logo(int x, int y, int size, uint8_t ink, uint8_t paper)
{
    enum { SUB = 4, N = ARRAY_SIZE(MARK) };
    static uint16_t cov[512];
    if (size < 8 || size > (int)ARRAY_SIZE(cov)) return;
    float k = (float)size / 256.0f;
    for (int row = 0; row < size; row++) {
        memset(cov, 0, (size_t)size * sizeof(cov[0]));
        for (int s = 0; s < SUB; s++) {
            float fy = ((float)row + ((float)s + 0.5f) / SUB) / k;
            float xs[N];
            int n = 0;
            for (int i = 0, j = N - 1; i < N; j = i++) {
                float ay = MARK[i][1], by = MARK[j][1];
                if ((ay > fy) == (by > fy)) continue;
                float t = (fy - ay) / (by - ay), fx = MARK[i][0] + t * (MARK[j][0] - MARK[i][0]);
                int p = n++;
                while (p > 0 && xs[p - 1] > fx) { xs[p] = xs[p - 1]; p--; }
                xs[p] = fx;
            }
            for (int i = 0; i + 1 < n; i += 2) {
                int a = (int)(xs[i] * k * 16.0f), b = (int)(xs[i + 1] * k * 16.0f);   /* 1/16 pixel */
                a = CLAMP(a, 0, size * 16); b = CLAMP(b, 0, size * 16);
                for (int px = a / 16; px < size && px * 16 < b; px++)
                    cov[px] = (uint16_t)(cov[px] + MIN(b, px * 16 + 16) - MAX(a, px * 16));
            }
        }
        for (int px = 0; px < size; px++)
            if (cov[px]) fb_poke(x + px, y + row, (uint8_t)(paper + ((int)ink - (int)paper) * (int)cov[px] / (16 * SUB)));
    }
    fb_damage(x, y, size, size);
}

/* ------------------------------------------------------------ the starting screen */

#define BAR_W 320
#define BAR_H 8
static int bar_px = -1;
static bool shown;

static int bar_y(void) { return fb_height() * 2 / 3 + 40; }

void splash_draw(void)
{
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    int size = 260;
    ui_draw_logo((w - size) / 2, h / 2 - size - 10, size, GRAY_BLACK, GRAY_WHITE);
    const struct pfont *f = gfx_font("sans", 48, true);
    gfx_text((w - gfx_text_width(f, GLYPHEX_NAME)) / 2, h / 2 + 34, f, GLYPHEX_NAME, GRAY_BLACK);
    bar_px = 0;
    fb_fill_rect((w - BAR_W) / 2, bar_y() + BAR_H - 2, BAR_W, 2, GRAY_BLACK);
    shown = true;
}

/* 0..100. Pure black on white, so the fastest waveform shows it. */
void splash_progress(int pct)
{
    if (!shown || !epdc_ready()) return;
    int px = BAR_W * CLAMP(pct, 0, 100) / 100;
    if (px - bar_px < BAR_W / 8 && pct < 100) return;         /* few, visible steps: each one costs an update */
    if (px <= bar_px) return;
    fb_fill_rect((fb_width() - BAR_W) / 2 + bar_px, bar_y(), px - bar_px, BAR_H, GRAY_BLACK);
    bar_px = px;
    fb_refresh(FB_FAST);
}

void splash_end(void) { shown = false; }
bool splash_shown(void) { return shown; }

/* ------------------------------------------------------------ what the panel shows */

#define PANEL_FILE  GX_STATE_DIR "/panel.img"
#define PANEL_MAGIC 0x31505847u              /* "GXP1" */
#define PIXELS      ((size_t)EPD_WIDTH * EPD_HEIGHT)

struct panel_head { uint32_t magic; uint16_t w, h; uint32_t len, sum; };

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

/* Runs of the 16 gray levels: gray << 4 | length 1..15, or | 0 and two more
 * bytes for lengths up to 65535. A page of text needs some 80 KB. */
size_t panel_pack(const uint8_t *img, size_t n, uint8_t *out, size_t room)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        uint8_t g = img[i] >> 4;
        size_t run = 1;
        while (i + run < n && run < 65535 && (img[i + run] >> 4) == g) run++;
        if (o + 3 > room) return 0;
        if (run < 16) out[o++] = (uint8_t)(g << 4 | run);
        else {
            out[o++] = (uint8_t)(g << 4);
            out[o++] = (uint8_t)run;
            out[o++] = (uint8_t)(run >> 8);
        }
        i += run;
    }
    return o;
}

bool panel_unpack(const uint8_t *in, size_t len, uint8_t *img, size_t n)
{
    size_t i = 0;
    for (size_t p = 0; p < len;) {
        uint8_t b = in[p++];
        size_t run = b & 15;
        if (!run) {
            if (p + 2 > len) return false;
            run = in[p] | (size_t)in[p + 1] << 8;
            p += 2;
        }
        if (!run || i + run > n) return false;
        memset(img + i, (b >> 4) * 0x11, run);
        i += run;
    }
    return i == n;
}

void panel_state_save(void)
{
    const uint8_t *img = epdc_panel_image();
    if (!img) return;
    uint8_t *b = malloc(sizeof(struct panel_head) + PIXELS);
    if (!b) return;
    size_t len = panel_pack(img, PIXELS, b + sizeof(struct panel_head), PIXELS);
    if (len) {
        struct panel_head h = { PANEL_MAGIC, EPD_WIDTH, EPD_HEIGHT, (uint32_t)len, fnv(b + sizeof(h), len) };
        memcpy(b, &h, sizeof(h));
        if (vfs_write_file(PANEL_FILE, b, sizeof(h) + len, false) < 0) {
            LOGW("could not save what the panel shows: the next start clears it");
            vfs_unlink(PANEL_FILE);
        } else LOGI("the picture on the panel is saved (%lu bytes): the next start does not flash", (unsigned long)len);
    }
    free(b);
}

/* True: the display driver knows what the panel shows. */
bool panel_state_restore(void)
{
    struct stat st;
    if (vfs_stat(PANEL_FILE, &st) < 0) {
        LOGI("nothing is known about the picture on the panel (no %s)", PANEL_FILE);
        return false;
    }
    size_t n = (size_t)st.st_size;
    bool ok = false;
    uint8_t *b = n > sizeof(struct panel_head) && n <= sizeof(struct panel_head) + PIXELS ? malloc(n) : NULL;
    uint8_t *img = b ? malloc(PIXELS) : NULL;
    struct panel_head h;
    if (img && vfs_read_file(PANEL_FILE, b, n) == (ssize_t)n) {
        memcpy(&h, b, sizeof(h));
        ok = h.magic == PANEL_MAGIC && h.w == EPD_WIDTH && h.h == EPD_HEIGHT && h.len == n - sizeof(h) &&
             h.sum == fnv(b + sizeof(h), h.len) && panel_unpack(b + sizeof(h), h.len, img, PIXELS);
    }
    /* gone before anything is drawn: the panel changes from here on */
    if (vfs_unlink(PANEL_FILE) < 0) { LOGW("cannot delete %s", PANEL_FILE); ok = false; }
    if (ok) ok = epdc_adopt_image(img) == 0;
    LOGI("%s", ok ? "the panel still shows the picture of the last session: no clearing" :
                    "the saved picture of the panel is not usable");
    free(img);
    free(b);
    return ok;
}
