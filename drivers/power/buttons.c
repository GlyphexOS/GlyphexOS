/*
 * GlyphexOS - power button, Hall (cover) sensor, white LED and the input
 * event queue shared with the touch driver.
 */
#define LOG_TAG "input"
#include <glyphex/power.h>
#include <glyphex/gpio.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "timers.h"

#define LONG_PRESS_MS 2000          /* release after this: power off */
#define RESTART_PRESS_MS 7000       /* keep holding (5 s more): restart, like the stock firmware */

static QueueHandle_t queue;
static uint32_t dropped;

void input_init(void)
{
    if (!queue)
        queue = xQueueCreate(64, sizeof(struct input_event));
}

void input_post(const struct input_event *ev)
{
    if (!queue) return;
    if (xQueueSend(queue, ev, 0) != pdTRUE)
        dropped++;
}

bool input_wait(struct input_event *ev, uint32_t timeout_ms)
{
    if (!queue) return false;
    return xQueueReceive(queue, ev, timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

bool power_button_pressed(void) { return gpio_get(PIN_POWER_KEY) == 0; }
bool cover_closed(void)         { return gpio_get(PIN_HALL) == 0; }

void led_set(bool on) { gpio_set(PIN_LED, on ? 0 : 1); }

static void post_simple(uint8_t type)
{
    struct input_event ev = { .type = type, .time_ms = uptime_ms() };
    input_post(&ev);
}

static void buttons_task(void *arg)
{
    (void)arg;
    bool pressed = power_button_pressed();
    bool closed = cover_closed();
    uint32_t press_start = 0;
    bool long_sent = false, restart_sent = false;
    /* A button that reads "pressed" at boot (held, or a pin problem) is
     * ignored until it has been released once, so it cannot power us off. */
    bool armed = !pressed;
    if (!armed)
        LOGW("power button reads pressed at start; ignoring it until released");
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));
        bool p = power_button_pressed();
        if (!armed) {
            if (!p) {
                armed = true;
                LOGI("power button released; now armed");
            }
            pressed = p;
            continue;
        }
        if (p && !pressed) {
            press_start = uptime_ms();
            long_sent = false;
            LOGI("power button pressed");
        } else if (p && pressed && !long_sent && uptime_ms() - press_start >= LONG_PRESS_MS) {
            long_sent = true;
            restart_sent = false;
            LOGI("power button held %u ms: release to power off, keep holding to restart", LONG_PRESS_MS);
            post_simple(EV_POWER_HOLD);
        } else if (p && pressed && long_sent && !restart_sent && uptime_ms() - press_start >= RESTART_PRESS_MS) {
            restart_sent = true;
            LOGI("power button held %u ms -> restart", RESTART_PRESS_MS);
            post_simple(EV_POWER_RESTART);
        } else if (!p && pressed) {
            uint32_t held = uptime_ms() - press_start;
            LOGI("power button released after %lu ms", (unsigned long)held);
            if (!long_sent)
                post_simple(EV_POWER_SHORT);
            else if (!restart_sent)
                post_simple(EV_POWER_LONG);          /* released between 2 and 7 s: power off */
        }
        pressed = p;

        bool c = cover_closed();
        if (c != closed) {
            LOGI("cover %s (Hall sensor)", c ? "closed" : "opened");
            post_simple(c ? EV_COVER_CLOSED : EV_COVER_OPENED);
            closed = c;
        }
    }
}

void buttons_init(void)
{
    input_init();
    gpio_direction_input(PIN_POWER_KEY);
    gpio_direction_input(PIN_HALL);
    LOGI("power button %s, cover %s", power_button_pressed() ? "pressed" : "released",
         cover_closed() ? "closed" : "open");
    xTaskCreate(buttons_task, "buttons", 1024, NULL, tskIDLE_PRIORITY + 6, NULL);
}

static volatile int blink_count = 2;

void led_set_blinks(int n) { blink_count = n; }

static void heartbeat_cb(TimerHandle_t t)
{
    static int phase;
    (void)t;
    /* Every 3 s, N short blinks: 2 = all fine, 3 = SD card/log unavailable,
     * 4 = display failed, 5 = both (see docs/building.md). */
    phase = (phase + 1) % 30;
    led_set(phase < 2 * blink_count && !(phase & 1));
}

static TimerHandle_t hb_timer;

void led_heartbeat_start(void)
{
    if (!hb_timer)
        hb_timer = xTimerCreate("led", pdMS_TO_TICKS(100), pdTRUE, NULL, heartbeat_cb);
    if (hb_timer) xTimerStart(hb_timer, 0);
}

void led_heartbeat_stop(void)
{
    if (hb_timer) xTimerStop(hb_timer, 0);
    led_set(false);
}

bool led_heartbeat_running(void)
{
    return hb_timer && xTimerIsTimerActive(hb_timer);
}
