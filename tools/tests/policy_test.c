/* Host unit test of the display refresh policy (userspace/ui/fb.c):
 * which waveform each request ends up with, and when ghosting forces a
 * full refresh. The EPDC is simulated by a shadow buffer. */
#define LOG_TAG "policy"
#include <glyphex/fb.h>
#include <glyphex/epdc.h>
#include <glyphex/powermon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int g_log_errors;
static uint8_t shadow[EPD_WIDTH * EPD_HEIGHT];
static enum wf_role last_role; static bool last_full; static int last_w, last_h, n_upd;
bool epdc_ready(void) { return true; }
uint32_t epdc_count_changed(const uint8_t *s, int x, int y, int w, int h)
{
    uint32_t n = 0;
    for (int r = y; r < y + h; r++) for (int c = x; c < x + w; c++) n += s[r * EPD_WIDTH + c] != shadow[r * EPD_WIDTH + c];
    return n;
}
bool epdc_region_is_bw(const uint8_t *s, int x, int y, int w, int h, bool *pbw)
{
    bool nb = true, ob = true;
    for (int r = y; r < y + h; r++) for (int c = x; c < x + w; c++) {
        uint8_t a = s[r * EPD_WIDTH + c], b = shadow[r * EPD_WIDTH + c];
        if (a != 0 && a != 0xFF) nb = false;
        if (b != 0 && b != 0xFF) ob = false;
    }
    *pbw = ob; return nb;
}
int epdc_update(const uint8_t *s, int x, int y, int w, int h, enum wf_role r, bool f)
{
    if (!f && !epdc_count_changed(s, x, y, w, h)) return 0;
    for (int row = y; row < y + h; row++) memcpy(shadow + row * EPD_WIDTH + x, s + row * EPD_WIDTH + x, w);
    last_role = r; last_full = f; last_w = w; last_h = h; n_upd++;
    return 0;
}
void epdc_set_power_off_delay(uint32_t ms) {}
bool epdc_busy(void) { return false; }
void epdc_poll_idle(void) {}
const char *waveform_role_name(enum wf_role r) { static const char *n[] = {"INIT","DU","GC16","GL16","REAGL","A2","DU4"}; return n[r]; }
const char *config_get(const char *k, const char *d) { return d; }
int config_get_int(const char *k, int d) { return d; }
bool config_get_bool(const char *k, bool d) { return d; }
bool powermon_status(struct pm_status *st) { return false; }

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else printf("ok: " __VA_ARGS__), printf("\n"); } while (0)

int main(void)
{
    memset(shadow, 0xFF, sizeof(shadow));
    fb_init(FB_ROT_CW);
    fb_load_policy_config();

    fb_clear(GRAY_WHITE); fb_text(100, 100, &font_body, "Hello", GRAY_BLACK, GRAY_WHITE);
    fb_refresh_sync(FB_FULL);
    CHECK(last_role == WF_GC16 && last_full && last_w == EPD_WIDTH, "FB_FULL -> GC16 full screen");

    fb_fill_rect(300, 300, 50, 50, GRAY_BLACK); fb_refresh_sync(FB_FAST);
    CHECK(last_role == WF_A2 && !last_full, "black square on white, FB_FAST -> A2");

    fb_text(100, 100, &font_body, "Hello", GRAY_BLACK, GRAY_WHITE);   /* unchanged */
    int before = n_upd; fb_refresh_sync(FB_TEXT);
    CHECK(n_upd == before, "unchanged area -> no update at all");

    fb_text(100, 400, &font_body, "anti-aliased", GRAY_BLACK, GRAY_WHITE); fb_refresh_sync(FB_FAST);
    CHECK(last_role == WF_GL16, "gray text with FB_FAST -> upgraded to GL16 (never DU/A2)");

    fb_fill_rect(90, 95, 200, 40, GRAY_BLACK); fb_refresh_sync(FB_FAST);
    CHECK(last_role == WF_DU, "B/W content over gray pixels, FB_FAST -> DU (A2 cannot leave gray)");

    /* Page turns: alternate two pages of text; after 6 the 7th is a full refresh. */
    int promoted_at = -1;
    for (int i = 0; i < 10 && promoted_at < 0; i++) {
        fb_clear(GRAY_WHITE);
        for (int line = 0; line < 40; line++)
            fb_text(40, 40 + line * 34, &font_body, (i & 1) ? "The quick brown fox jumps over the dog" :
                    "Lorem ipsum dolor sit amet, consectetur", GRAY_BLACK, GRAY_WHITE);
        fb_refresh_sync(FB_TEXT);
        if (last_full) promoted_at = i + 1;
    }
    CHECK(promoted_at > 1 && promoted_at <= 8, "page turns: full GC16 refresh after a few pages (at page %d)", promoted_at);
    CHECK(last_role == WF_GC16, "promotion uses GC16");

    /* Starting: nothing may flash, however it is asked for. */
    fb_set_calm(true);
    bool flashed = false;
    for (int i = 0; i < 12; i++) {
        fb_clear(GRAY_WHITE);
        for (int line = 0; line < 40; line++)
            fb_text(40, 40 + line * 34, &font_body, (i & 1) ? "The quick brown fox" : "Lorem ipsum dolor sit", GRAY_BLACK, GRAY_WHITE);
        fb_refresh_sync(i % 3 == 0 ? FB_FULL : i % 3 == 1 ? FB_CLEAN : FB_TEXT);
        if (last_full || last_role != WF_GL16) flashed = true;
    }
    CHECK(!flashed && last_w == EPD_WIDTH, "calm: full refreshes and clean-ups do not flash");
    fb_set_calm(false);
    fb_fill_rect(10, 10, 60, 60, GRAY_BLACK); fb_refresh_sync(FB_FULL);
    CHECK(last_full && last_role == WF_GC16, "after that they flash again");

    char buf[1024]; fb_format_stats(buf, sizeof(buf)); printf("%s", buf);
    printf(fails ? "POLICY TEST FAILED (%d)\n" : "POLICY TEST PASSED\n", fails);
    return fails != 0;
}
