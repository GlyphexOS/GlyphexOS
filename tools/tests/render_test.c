/* Host render of the boot screen (layout + font check). Writes a PGM in
 * logical orientation: build/tests/render_test build/tests/bootscreen.pgm */
#define LOG_TAG "render"
#include <glyphex/fb.h>
#include <glyphex/ui.h>
#include <glyphex/hwstatus.h>
#include <glyphex/epdc.h>
#include <glyphex/powermon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

const char *i18n_tr(const char *t) { return t; }   /* the test is in English */
int g_log_errors;
bool epdc_ready(void) { return true; }
int epdc_update(const uint8_t *s, int x, int y, int w, int h, enum wf_role r, bool f) { return 0; }
uint32_t epdc_count_changed(const uint8_t *s, int x, int y, int w, int h) { return 0; }
bool epdc_region_is_bw(const uint8_t *s, int x, int y, int w, int h, bool *p) { return false; }
void epdc_set_power_off_delay(uint32_t ms) {}
bool epdc_busy(void) { return false; }
void epdc_poll_idle(void) {}
const char *waveform_role_name(enum wf_role r) { return "GL16"; }
const char *config_get(const char *k, const char *d) { return d; }
int config_get_int(const char *k, int d) { return d; }
bool config_get_bool(const char *k, bool d) { return d; }
bool powermon_status(struct pm_status *st)
{
    memset(st, 0, sizeof(*st));
    st->valid = true; st->percent = 58; st->voltage_mv = 3846; st->current_ma = -74;
    st->minutes_left = 640; st->charging = getenv("CHARGING") != NULL; st->usb = st->charging;
    return true;
}
/* splash.c: the saved picture of the panel */
static uint8_t file[2 << 20]; static size_t file_len; static uint8_t *panel; static uint8_t adopted[EPD_WIDTH * EPD_HEIGHT];
const uint8_t *epdc_panel_image(void) { return panel; }
int epdc_adopt_image(const uint8_t *i) { memcpy(adopted, i, sizeof(adopted)); return 0; }
long vfs_write_file(const char *p, const void *d, size_t n, bool a) { memcpy(file, d, n); file_len = n; return (long)n; }
long vfs_read_file(const char *p, void *d, size_t n) { memcpy(d, file, n); return (long)n; }
int vfs_unlink(const char *p) { file_len = 0; return 0; }
int vfs_stat(const char *p, struct stat *st) { memset(st, 0, sizeof(*st)); st->st_size = (long)file_len; return file_len ? 0 : -2; }

static int panel_test(void)
{
    int bad = 0;
    size_t n = EPD_WIDTH * EPD_HEIGHT;
    panel = malloc(n);
    for (int k = 0; k < 3; k++) {
        if (k == 0) memcpy(panel, fb_native(), n);
        else for (size_t i = 0; i < n; i++) panel[i] = (uint8_t)((k == 1 ? (i / 20 * 7919) >> 4 & 15 : rand() >> 5 & 15) * 0x11);
        panel_state_save();
        size_t len = file_len;
        memset(adopted, 1, n);
        bool ok = panel_state_restore();
        bool same = !memcmp(adopted, panel, n);
        /* noise does not fit in one byte per pixel: then nothing is saved and the panel gets cleared */
        bool good = ok ? same : (k == 2 && !len);
        printf("%s: panel picture %d: %zu bytes, %s\n", good ? "ok" : "FAIL", k, len, ok ? "adopted" : "cleared instead");
        if (!good || panel_state_restore()) bad = 1;             /* used once only */
    }
    panel_state_save(); if (file_len) { file[file_len / 2] ^= 0x10; if (panel_state_restore()) { printf("FAIL: damaged picture used\n"); bad = 1; } }
    return bad;
}

int main(int argc, char **argv)
{
    fb_init(FB_ROT_CW);
    const char *names[] = { "CPU / SoC", "Memory", "IRQs & timers", "Pin mux", "SD card",
        "Root filesystem", "Board config", "I2C buses", "Power PMIC", "E-Ink power", "Waveform",
        "Display", "Touchscreen", "Front light", "Buttons & cover", "LED", "USB", "Wi-Fi",
        "Temperatures", "Clock (RTC)", "Watchdog" };
    const char *details[] = { "i.MX6SLL, ARM 792 MHz, AHB 132 MHz", "512 MB, 435 MB free, test passed",
        "GIC 160 IRQs, 1000 Hz tick, GPT timer", "16 groups from stock device tree",
        "4-bit 49 MHz, 1 partition(s), U-Boot setup", "ext2 rw, 243/256 MB free, boot #2", "NTX HW CONFIG v3.0 present",
        "i2c1: 1, i2c2: 1, i2c3: 1 device(s)", "battery 58% 3846 mV, charger off", "TPS65185, VCOM -2680 mV, panel 28 C",
        "SD card: 2625 KB, 8 modes, 14 temps", "EPDC v3.0, 8 waveform modes OK", "Cypress 0006:04b4, 1448x1072, 4 touches",
        "LM3630A warm+cold, tested, now off", "power key up, cover open", "heartbeat: 2 blinks every 3 s",
        "OTG1 rev 161, VBUS absent", "SDIO 024c:f179 Realtek, powered off", "CPU 42.9 C, panel 28 C",
        "2026-12-08 03:35:50 UTC", "off, last reset: other" };
    for (int i = 0; i < 21; i++) { int id = hwstatus_add(names[i]); hwstatus_set(id, HW_OK, "%s", details[i]); }
    bootscreen_finish(21, 0, 0);
    if (argc > 2 && !strcmp(argv[2], "off"))
        ui_message("Powered off", "GlyphexOS has shut down.", "Press the power button to start.");
    else if (argc > 2 && !strcmp(argv[2], "splash")) {
        splash_draw();
        splash_progress(60);
        if (panel_test()) return 1;
    } else
        bootscreen_draw_all();
    FILE *f = fopen(argv[1], "wb");
    int w = fb_width(), h = fb_height();
    fprintf(f, "P5 %d %d 255\n", w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { int nx, ny; fb_to_native(x, y, &nx, &ny); fputc(fb_native()[ny * EPD_WIDTH + nx], f); }
    fclose(f);
    return 0;
}
