/*
 * GlyphexOS - Cypress TT21000 / cyttsp5 touch controller (I2C2 @ 0x24).
 *
 * Protocol: HID over I2C with Cypress extensions (see mainline
 * drivers/input/touchscreen/cyttsp5.c). Reset = GPIO5_IO13 (active low),
 * interrupt = GPIO5_IO06 (low while a report is pending).
 */
#define LOG_TAG "touch"
#include <glyphex/touch.h>
#include <glyphex/suspend.h>
#include <glyphex/power.h>
#include <glyphex/i2c.h>
#include <glyphex/gpio.h>
#include <glyphex/fb.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#define ADDR              0x24
#define REG_HID_DESC      0x0001
#define REG_INPUT         0x0003
#define REG_OUTPUT        0x0004
#define REG_COMMAND       0x0005

#define RID_TOUCH         0x01
#define RID_BTN           0x03
#define RID_APP_RESPONSE  0x1F
#define RID_APP_OUTPUT    0x2F
#define RID_BL_RESPONSE   0x30
#define RID_BL_OUTPUT     0x40
#define RID_RESPONSE      0xF0

#define MAX_INPUT 512
#define MAX_CONTACTS 10

static struct i2c_bus *bus;
static struct touch_info info;
static struct touch_calibration cal = { .swap_xy = true, .invert_x = true, .invert_y = false };
static uint8_t inbuf[MAX_INPUT];
static SemaphoreHandle_t irq_sem;
static uint32_t n_events, n_reports, n_errors, n_recoveries, n_retried_ok;

struct contact { bool down; uint16_t x, y, rx, ry; };
static struct contact contacts[MAX_CONTACTS];

const struct touch_info *touch_info(void) { return &info; }
uint32_t touch_event_count(void) { return n_events; }
void touch_get_stats(uint32_t *r, uint32_t *e, uint32_t *rec) { *r = n_reports; *e = n_errors; *rec = n_recoveries; }
void touch_set_calibration(const struct touch_calibration *c) { cal = *c; }
void touch_get_calibration(struct touch_calibration *c) { *c = cal; }

static uint16_t crc_itu_t(const uint8_t *d, size_t n)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint16_t)d[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

/* Read one report: size first, then the whole report. Returns length or <0. */
static int read_report_once(void);

/* A read that fails (clock stretched past the timeout, arbitration lost) is
 * retried once before it counts as an error, so a touch is not dropped. */
static int read_report(void)
{
    int n = read_report_once();
    if (n < 0) {
        udelay(500);
        int n2 = read_report_once();
        if (n2 >= 0) {
            n_retried_ok++;
            LOGD("report read retry succeeded (first attempt: %d, %lu retries so far)", n, (unsigned long)n_retried_ok);
            return n2;
        }
    }
    return n;
}

static int read_report_once(void)
{
    uint8_t reg = REG_INPUT;
    int r = i2c_transfer(bus, ADDR, &reg, 1, inbuf, 2);
    if (r) return r;
    uint16_t size = (uint16_t)(inbuf[0] | inbuf[1] << 8);
    if (size == 0 || size == 2)
        return size;
    if (size > MAX_INPUT) {
        LOGW("report size %u too large", size);
        return -1;
    }
    r = i2c_transfer(bus, ADDR, &reg, 1, inbuf, size);
    return r ? r : size;
}

static int write_reg(uint16_t reg, const uint8_t *data, size_t len)
{
    uint8_t buf[16];
    if (len + 2 > sizeof(buf)) return -1;
    buf[0] = (uint8_t)reg;
    buf[1] = (uint8_t)(reg >> 8);
    if (len) memcpy(buf + 2, data, len);
    return i2c_write(bus, ADDR, buf, len + 2);
}

/* Wait for the interrupt line and read the response. */
static int wait_response(uint32_t timeout_ms)
{
    uint64_t t0 = uptime_us();
    while (uptime_us() - t0 < (uint64_t)timeout_ms * 1000) {
        if (gpio_get(PIN_TOUCH_IRQ) == 0) {
            int n = read_report();
            if (n > 2) return n;
        }
        msleep(2);
    }
    return -1;
}

static int launch_app(void)
{
    uint8_t cmd[11] = { 11, 0, RID_BL_OUTPUT, 0, 0x01 /* SOP */, 0x3B /* launch */, 0, 0, 0, 0, 0x17 /* EOP */ };
    uint16_t crc = crc_itu_t(&cmd[4], 4);
    cmd[8] = (uint8_t)crc;
    cmd[9] = (uint8_t)(crc >> 8);
    int r = write_reg(REG_OUTPUT, cmd, sizeof(cmd));
    if (r) return r;
    int n = wait_response(500);
    if (n < 0) {
        LOGW("no response to 'launch application' (may already be running)");
        return 0;
    }
    LOGI("launch application: response report 0x%02x, %d bytes", inbuf[2], n);
    return 0;
}

static int get_hid_descriptor(void)
{
    if (write_reg(REG_HID_DESC, NULL, 0)) return -1;
    int n = wait_response(1000);
    if (n < 30) {
        LOGE("HID descriptor: no/short response (%d)", n);
        return -1;
    }
    uint16_t len = (uint16_t)(inbuf[0] | inbuf[1] << 8);
    uint16_t bcd = (uint16_t)(inbuf[4] | inbuf[5] << 8);
    info.vendor = (uint16_t)(inbuf[20] | inbuf[21] << 8);
    info.product = (uint16_t)(inbuf[22] | inbuf[23] << 8);
    info.version = (uint16_t)(inbuf[24] | inbuf[25] << 8);
    LOGI("HID descriptor: length %u, HID version 0x%04x, vendor 0x%04x product 0x%04x version 0x%04x",
         len, bcd, info.vendor, info.product, info.version);
    if (len != 30 || bcd != 0x0100)
        LOGW("unexpected HID descriptor contents");
    return 0;
}

static int get_sysinfo(void)
{
    uint8_t cmd[5] = { 5, 0, RID_APP_OUTPUT, 0, 0x02 /* GET_SYSINFO */ };
    if (write_reg(REG_OUTPUT, cmd, sizeof(cmd))) return -1;
    int n = wait_response(3000);
    if (n < 50) {
        LOGE("sysinfo: no/short response (%d)", n);
        return -1;
    }
    if (inbuf[2] != RID_APP_RESPONSE || (inbuf[4] & 0x7F) != 0x02)
        LOGW("sysinfo: unexpected response id 0x%02x cmd 0x%02x", inbuf[2], inbuf[4]);
    const uint8_t *s = inbuf + 33;
    info.electrodes_x = s[0];
    info.electrodes_y = s[1];
    info.res_x = (uint16_t)(s[6] | s[7] << 8);
    info.res_y = (uint16_t)(s[8] | s[9] << 8);
    info.max_z = (uint16_t)(s[10] | s[11] << 8);
    info.max_touches = s[17];
    LOGI("sysinfo: resolution %ux%u, max pressure %u, %u touches max, electrodes %ux%u, panel id %u",
         info.res_x, info.res_y, info.max_z, info.max_touches, info.electrodes_x,
         info.electrodes_y, s[14]);
    klog_hexdump(KLOG_DEBUG, LOG_TAG, "sysinfo response", inbuf, (size_t)(n < 64 ? n : 64));
    if (!info.res_x || !info.res_y) {
        info.res_x = 1072;
        info.res_y = 1448;
        LOGW("controller reported no resolution, assuming %ux%u", info.res_x, info.res_y);
    }
    return 0;
}

static void map_one(uint16_t rx, uint16_t ry, bool swap, bool ix, bool iy, int *x, int *y)
{
    int w = fb_width(), h = fb_height();
    uint32_t ax = rx, ay = ry, aw = info.res_x ? info.res_x : 1, ah = info.res_y ? info.res_y : 1;
    if (swap) {
        uint32_t t = ax; ax = ay; ay = t;
        t = aw; aw = ah; ah = t;
    }
    int px = (int)(ax * (uint32_t)w / aw);
    int py = (int)(ay * (uint32_t)h / ah);
    if (ix) px = w - 1 - px;
    if (iy) py = h - 1 - py;
    *x = CLAMP(px, 0, w - 1);
    *y = CLAMP(py, 0, h - 1);
}

void touch_map(uint16_t rx, uint16_t ry, int *x, int *y)
{
    map_one(rx, ry, cal.swap_xy, cal.invert_x, cal.invert_y, x, y);
}

void touch_map_candidates(uint16_t rx, uint16_t ry, int xs[8], int ys[8])
{
    for (int i = 0; i < 8; i++)
        map_one(rx, ry, i & 1, (i >> 1) & 1, (i >> 2) & 1, &xs[i], &ys[i]);
}

static void post(uint8_t type, int id, struct contact *c, uint16_t pressure)
{
    struct input_event ev = {
        .type = type, .id = (uint8_t)id, .x = c->x, .y = c->y,
        .raw_x = c->rx, .raw_y = c->ry, .pressure = pressure, .time_ms = uptime_ms(),
    };
    input_post(&ev);
    n_events++;
}

static void handle_touch_report(int len)
{
    int count = inbuf[5] & 0x1F;
    bool seen[MAX_CONTACTS] = { false };
    for (int i = 0; i < count; i++) {
        const uint8_t *rec = inbuf + 7 + i * 10;
        if (rec + 10 > inbuf + len) break;
        int id = rec[1] & 0x1F;
        int event = (rec[1] >> 5) & 3;             /* 1 down, 2 move, 3 liftoff */
        uint16_t rx = (uint16_t)(rec[2] | rec[3] << 8);
        uint16_t ry = (uint16_t)(rec[4] | rec[5] << 8);
        uint16_t p = rec[6];
        if (id >= MAX_CONTACTS) continue;
        struct contact *c = &contacts[id];
        int x, y;
        touch_map(rx, ry, &x, &y);
        if (event == 3) {
            if (c->down) {
                c->down = false;
                post(EV_TOUCH_UP, id, c, p);
                LOGD("contact %d up at raw (%u,%u)", id, rx, ry);
            }
            seen[id] = true;
            continue;
        }
        seen[id] = true;
        c->rx = rx; c->ry = ry; c->x = (uint16_t)x; c->y = (uint16_t)y;
        if (!c->down) {
            c->down = true;
            post(EV_TOUCH_DOWN, id, c, p);
            LOGI("touch down id %d raw (%u,%u) -> (%d,%d) pressure %u", id, rx, ry, x, y, p);
        } else {
            post(EV_TOUCH_MOVE, id, c, p);
        }
    }
    for (int id = 0; id < MAX_CONTACTS; id++)
        if (contacts[id].down && !seen[id]) {
            contacts[id].down = false;
            post(EV_TOUCH_UP, id, &contacts[id], 0);
            LOGI("touch up id %d at (%u,%u)", id, contacts[id].x, contacts[id].y);
        }
}

static void touch_irq(unsigned gpio, void *arg)
{
    (void)gpio; (void)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(irq_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

static void release_all_contacts(void)
{
    for (int id = 0; id < MAX_CONTACTS; id++)
        if (contacts[id].down) {
            contacts[id].down = false;
            post(EV_TOUCH_UP, id, &contacts[id], 0);
        }
}

/* The controller stopped answering (it can hold the bus after a failed read):
 * hardware-reset it, which also releases SDA/SCL, reset the I2C controller
 * and restart the touch application. */
static void recover(int consecutive, int last_err)
{
    n_recoveries++;
    LOGW("controller not answering (%d consecutive read errors, last %d): resetting it "
         "(recovery #%lu)", consecutive, last_err, (unsigned long)n_recoveries);
    gpio_irq_enable(PIN_TOUCH_IRQ, false);
    release_all_contacts();
    gpio_set(PIN_TOUCH_RST, 0);
    msleep(10);
    i2c_recover(bus);
    gpio_set(PIN_TOUCH_RST, 1);
    msleep(60);
    int drained = 0, r = 0;
    for (int i = 0; i < 4 && gpio_get(PIN_TOUCH_IRQ) == 0; i++, drained++)
        if ((r = read_report()) < 0) break;
    if (r >= 0) launch_app();
    LOGI("recovery %s (drained %d reports, INT line %s)", r < 0 ? "FAILED" : "done", drained,
         gpio_get(PIN_TOUCH_IRQ) ? "high" : "low");
    gpio_irq_enable(PIN_TOUCH_IRQ, true);
}

static void touch_task(void *arg)
{
    (void)arg;
    int consecutive = 0;
    uint32_t window_start = uptime_ms(), window_recoveries = 0;
    for (;;) {
        xSemaphoreTake(irq_sem, pdMS_TO_TICKS(50));
        /* Drain while the line stays low (level semantics). */
        for (int guard = 0; guard < 16 && gpio_get(PIN_TOUCH_IRQ) == 0; guard++) {
            int n = read_report();
            if (n < 0) {
                n_errors++;
                if (++consecutive <= 3) LOGW("report read failed (%d)", n);
                if (consecutive >= 3) {
                    if (uptime_ms() - window_start > 60000) {
                        window_start = uptime_ms();
                        window_recoveries = 0;
                    }
                    if (++window_recoveries > 5) {
                        LOGE("touch keeps failing (%lu recoveries in a minute); pausing 5 s",
                             (unsigned long)window_recoveries);
                        vTaskDelay(pdMS_TO_TICKS(5000));
                    }
                    recover(consecutive, n);
                    consecutive = 0;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
                break;
            }
            consecutive = 0;
            if (n <= 2) {
                if (n == 0) LOGI("controller reset sentinel");
                continue;
            }
            n_reports++;
            if (inbuf[2] == RID_TOUCH)
                handle_touch_report(n);
            else if (inbuf[2] == RID_BTN)
                LOGD("button report");
            else
                LOGD("unsolicited report id 0x%02x (%d bytes)", inbuf[2], n);
        }
    }
}

/* HID SET_POWER: the controller stops scanning (deep sleep) or resumes.
 * Used around the system's deep sleep (kernel/arch/suspend.c). */
/* A controller that does not answer its wake-up command leaves the reader on
 * a lock screen nobody can type into: repeat it, then reset the chip. */
void touch_power(bool on)
{
    if (!info.present) return;
    uint8_t cmd[2] = { on ? 0x00 : 0x01, 0x08 };
    int r = 0;
    for (int i = 0; i < (on ? 5 : 2); i++) {
        r = write_reg(REG_COMMAND, cmd, sizeof(cmd));
        if (!r) break;
        msleep(10);
    }
    if (on) {
        if (r) {
            LOGW("no answer to the wake-up command (%d): resetting the controller", r);
            gpio_set(PIN_TOUCH_RST, 0);
            msleep(10);
            gpio_set(PIN_TOUCH_RST, 1);
            msleep(60);
            for (int i = 0; i < 4 && gpio_get(PIN_TOUCH_IRQ) == 0; i++) read_report();
            launch_app();
            uint8_t reg = REG_INPUT, probe[2];
            r = i2c_transfer(bus, ADDR, &reg, 1, probe, 2);
        }
        msleep(20);
        release_all_contacts();
    }
    LOGI("controller %s%s", on ? "awake" : "asleep", r ? " (command failed)" : "");
}

int touch_init(void)
{
    bus = i2c_get(2);
    gpio_direction_input(PIN_TOUCH_IRQ);
    gpio_direction_output(PIN_TOUCH_RST, 0);           /* assert reset */
    msleep(10);
    gpio_set(PIN_TOUCH_RST, 1);
    msleep(60);
    LOGI("reset done, INT line %s", gpio_get(PIN_TOUCH_IRQ) ? "high" : "low (report pending)");

    /* Clear any pending report (the post-reset sentinel). */
    for (int i = 0; i < 4 && gpio_get(PIN_TOUCH_IRQ) == 0; i++) {
        int n = read_report();
        if (n < 0) {
            LOGE("no response at i2c2 0x%02x (%d)", ADDR, n);
            return -1;
        }
        LOGD("drained %d-byte report after reset", n);
    }
    uint8_t probe[2];
    uint8_t reg = REG_INPUT;
    if (i2c_transfer(bus, ADDR, &reg, 1, probe, 2)) {
        LOGE("no response at i2c2 0x%02x", ADDR);
        return -1;
    }
    info.present = true;
    launch_app();
    if (get_hid_descriptor() < 0) LOGW("continuing without HID descriptor");
    if (get_sysinfo() < 0) {
        info.res_x = 1072;
        info.res_y = 1448;
        LOGW("continuing with assumed resolution %ux%u", info.res_x, info.res_y);
    }

    irq_sem = xSemaphoreCreateBinary();
    gpio_irq_request(PIN_TOUCH_IRQ, GPIO_IRQ_FALLING, touch_irq, NULL);
    gpio_irq_enable(PIN_TOUCH_IRQ, true);
    xTaskCreate(touch_task, "touch", 2048, NULL, tskIDLE_PRIORITY + 7, NULL);
    LOGI("calibration: swap_xy=%d invert_x=%d invert_y=%d", cal.swap_xy, cal.invert_x, cal.invert_y);
    return 0;
}
