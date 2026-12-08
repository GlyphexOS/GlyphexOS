/*
 * GlyphexOS - power monitor (see include/glyphex/powermon.h, docs/power.md).
 *
 * Measured: battery voltage, current, charge, charger state (RC5T619 fuel
 * gauge), CPU busy time per task (FreeRTOS run-time stats), interrupt rates,
 * display rail time, touch/I2C activity, front light level, Wi-Fi power.
 * Estimated: a per-subsystem breakdown of the measured battery power using a
 * simple model; whatever the model cannot explain is the "platform idle
 * floor" (SoC, DRAM, regulators). The model's constants are documented in
 * docs/power.md and are deliberately labelled as estimates in every report.
 */
#define LOG_TAG "power"
#include <glyphex/powermon.h>
#include <glyphex/power.h>
#include <glyphex/epdc.h>
#include <glyphex/touch.h>
#include <glyphex/frontlight.h>
#include <glyphex/i2c.h>
#include <glyphex/gpio.h>
#include <glyphex/ccm.h>
#include <glyphex/arch.h>
#include <glyphex/imx6sll.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "FreeRTOS.h"
#include "task.h"

#define CSV_PATH       "/var/log/power.log"
#define CSV_MAX_BYTES  (1024 * 1024)
#ifndef PM_SAMPLE_MS
#define PM_SAMPLE_MS   60000u           /* full sample + log line */
#endif
#define SAMPLE_MS      PM_SAMPLE_MS
#define REPORT_MS      600000u          /* full report */
#define POLL_MS        5000u            /* charger / percentage change detection */
#define IRQ_TICK       29               /* Cortex-A9 private timer (scheduler tick) */
#define MAX_TASKS      32

/* Model constants (mW). Rough, from datasheets/typical values; docs/power.md. */
#define EST_CPU_ACTIVE_MW_792   200     /* Cortex-A9 executing at 792 MHz vs WFI */
#define EST_EPD_RAILS_MW        120     /* TPS65185 + panel while the rails are on */
#define EST_TOUCH_MW            4       /* cyttsp5 active scanning */
#define EST_LED_MW              10      /* white LED while lit */
#define EST_WIFI_ON_MW          60      /* RTL8189FS powered but idle */
#define EST_FL_MW_PER_STEP_X10  5       /* front light: 0.5 mW per brightness step per bank */

struct pm_snap {
    uint64_t t_us;
    uint64_t idle_rt;
    uint64_t rails_ms;
    uint32_t epd_updates;
    uint32_t touch_reports;
    uint32_t i2c_xfers;
};

struct pm_interval {
    bool     valid;
    uint32_t ms;
    uint32_t cpu_busy_pm;               /* per mille */
    uint32_t irq_per_s, tick_per_s;
    struct { uint16_t irq; uint32_t per_s; } top_irq[3];
    struct { char name[12]; uint32_t pm; } top_task[3];
    uint32_t rails_ms, epd_updates, touch_reports, i2c_per_s;
    uint8_t  fl_warm, fl_cold;
    bool     wifi_on, led_on;
    /* estimates, mW */
    int      est_cpu, est_display, est_touch, est_led, est_wifi, est_fl, est_floor;
};

static struct battery_info bat, bat_first;
static uint64_t bat_first_us;
static bool     have_bat;
static struct pm_snap prev;
static uint32_t prev_irq[GIC_NUM_IRQS];
static struct { UBaseType_t num; uint64_t rt; } prev_task[MAX_TASKS];
static int      n_prev_task;
static struct pm_interval last;
static unsigned boot_no;
static bool     boot_done_flag, csv_ok = true;
static uint64_t energy_out_mwh_x1000;    /* integrated discharge energy (uWh) */
static uint64_t energy_in_mwh_x1000;
static kmutex_t pm_lock;
static TaskHandle_t pm_task;

/* ------------------------------------------------------------ helpers */

static int battery_power_mw(const struct battery_info *b)
{
    return b->voltage_mv * b->current_ma / 1000;
}

/* Smoothed battery current (exponential moving average, 1/8 per 5 s
 * sample, in 1/16 mA). A single reading jumps with every display update or
 * busy CPU second, which made the time-left estimate swing (8 h -> 16 h). */
static int32_t ema_ma16;
static bool ema_valid;

static void ema_update(int current_ma)
{
    if (!ema_valid) { ema_ma16 = current_ma * 16; ema_valid = true; return; }
    ema_ma16 += (current_ma * 16 - ema_ma16) / 8;
}

static int minutes_left(const struct battery_info *b)
{
    int ma = ema_valid ? ema_ma16 / 16 : b->current_ma;
    if (ma >= -2 || b->remain_mah <= 0 || b->charging || b->usb_power) return -1;
    return b->remain_mah * 60 / -ma;
}

static const char *irq_name(unsigned irq)
{
    switch (irq) {
    case IRQ_TICK:          return "tick";
    case IRQ_GPT:           return "GPT";
    case IRQ_EPDC:          return "EPDC";
    case IRQ_USDHC2:        return "SD card";
    case IRQ_USDHC3:        return "Wi-Fi SDIO";
    case IRQ_UART1:         return "UART1";
    case IRQ_I2C1:          return "I2C1";
    case IRQ_I2C2:          return "I2C2";
    case IRQ_I2C3:          return "I2C3";
    case IRQ_USB_OTG1:      return "USB";
    case IRQ_GPIO_LO(5):    return "GPIO5 (touch/power key)";
    case IRQ_GPIO_HI(5):    return "GPIO5 hi";
    case IRQ_WDOG1:         return "watchdog";
    default:                return NULL;
    }
}

static void fmt_time(char *b, size_t n)
{
    if (!time_wallclock_valid()) { ksnprintf(b, n, "time unknown"); return; }
    struct ktm t;
    unix_to_ktm(time_wallclock(), &t);
    ksnprintf(b, n, "%04d-%02d-%02d %02d:%02d:%02d", t.year, t.mon, t.mday, t.hour, t.min, t.sec);
}

static void take_snap(struct pm_snap *s)
{
    s->t_us = uptime_us();
    s->idle_rt = ulTaskGetRunTimeCounter(xTaskGetIdleTaskHandle());
    s->rails_ms = tps65185_rails_on_ms();
    s->epd_updates = epdc_update_count();
    uint32_t e, r;
    touch_get_stats(&s->touch_reports, &e, &r);
    s->i2c_xfers = 0;
    for (int n = 1; n <= 3; n++) {
        uint32_t x, na, to;
        i2c_get_stats(i2c_get(n), &x, &na, &to);
        s->i2c_xfers += x;
    }
}

/* Per-task CPU use since the previous call (top 3). */
static void task_usage(struct pm_interval *iv, uint64_t dt_us)
{
    static TaskStatus_t ts[MAX_TASKS];
    uint64_t total;
    UBaseType_t n = uxTaskGetSystemState(ts, MAX_TASKS, &total);
    memset(iv->top_task, 0, sizeof(iv->top_task));
    for (UBaseType_t i = 0; i < n; i++) {
        uint64_t before = 0;
        for (int k = 0; k < n_prev_task; k++)
            if (prev_task[k].num == ts[i].xTaskNumber) { before = prev_task[k].rt; break; }
        if (!strcmp(ts[i].pcTaskName, "IDLE")) continue;
        uint32_t pm = dt_us ? (uint32_t)((ts[i].ulRunTimeCounter - before) * 1000 / dt_us) : 0;
        for (int j = 0; j < 3; j++) {
            if (pm > iv->top_task[j].pm) {
                memmove(&iv->top_task[j + 1], &iv->top_task[j], sizeof(iv->top_task[0]) * (size_t)(2 - j));
                iv->top_task[j].pm = pm;
                strncpy(iv->top_task[j].name, ts[i].pcTaskName, sizeof(iv->top_task[j].name) - 1);
                iv->top_task[j].name[sizeof(iv->top_task[j].name) - 1] = '\0';
                break;
            }
        }
    }
    n_prev_task = (int)(n < MAX_TASKS ? n : MAX_TASKS);
    for (int k = 0; k < n_prev_task; k++) {
        prev_task[k].num = ts[k].xTaskNumber;
        prev_task[k].rt = ts[k].ulRunTimeCounter;
    }
}

static void irq_usage(struct pm_interval *iv, uint64_t dt_us)
{
    uint64_t total = 0;
    memset(iv->top_irq, 0, sizeof(iv->top_irq));
    unsigned n = gic_num_irqs() < GIC_NUM_IRQS ? gic_num_irqs() : GIC_NUM_IRQS;
    for (unsigned i = 0; i < n; i++) {
        uint32_t c = irq_count(i), d = c - prev_irq[i];
        prev_irq[i] = c;
        total += d;
        uint32_t ps = dt_us ? (uint32_t)((uint64_t)d * 1000000 / dt_us) : 0;
        if ((i == IRQ_TICK || i == IRQ_GPT) && ps > iv->tick_per_s)
            iv->tick_per_s = ps;               /* the tick runs on one of the two */
        for (int j = 0; j < 3; j++) {
            if (ps > iv->top_irq[j].per_s) {
                memmove(&iv->top_irq[j + 1], &iv->top_irq[j], sizeof(iv->top_irq[0]) * (size_t)(2 - j));
                iv->top_irq[j].irq = (uint16_t)i;
                iv->top_irq[j].per_s = ps;
                break;
            }
        }
    }
    iv->irq_per_s = dt_us ? (uint32_t)(total * 1000000 / dt_us) : 0;
}

/* Measure the interval since the previous sample and estimate the split. */
static void measure(struct pm_interval *iv)
{
    struct pm_snap now;
    take_snap(&now);
    uint64_t dt = now.t_us - prev.t_us;
    memset(iv, 0, sizeof(*iv));
    if (!prev.t_us || dt < 200000) {           /* first call: baseline only */
        irq_usage(iv, 0);
        task_usage(iv, 0);
        prev = now;
        return;
    }
    iv->valid = true;
    iv->ms = (uint32_t)(dt / 1000);
    uint64_t idle = now.idle_rt - prev.idle_rt;
    iv->cpu_busy_pm = idle >= dt ? 0 : (uint32_t)((dt - idle) * 1000 / dt);
    irq_usage(iv, dt);
    task_usage(iv, dt);
    iv->rails_ms = (uint32_t)(now.rails_ms - prev.rails_ms);
    iv->epd_updates = now.epd_updates - prev.epd_updates;
    iv->touch_reports = now.touch_reports - prev.touch_reports;
    iv->i2c_per_s = (uint32_t)((uint64_t)(now.i2c_xfers - prev.i2c_xfers) * 1000000 / dt);
    frontlight_get(&iv->fl_warm, &iv->fl_cold);
    iv->wifi_on = gpio_get(PIN_WIFI_PWR) == 1;
    iv->led_on = led_heartbeat_running();
    prev = now;

    uint32_t mhz = ccm_arm_hz() / 1000000;
    iv->est_cpu = (int)((uint64_t)EST_CPU_ACTIVE_MW_792 * mhz / 792 * iv->cpu_busy_pm / 1000);
    iv->est_display = (int)((uint64_t)EST_EPD_RAILS_MW * iv->rails_ms / iv->ms);
    iv->est_touch = touch_info()->present ? EST_TOUCH_MW : 0;
    iv->est_led = iv->led_on ? EST_LED_MW * 2 * 2 / 30 : 0;     /* ~2 x 100 ms per 3 s */
    if (iv->est_led == 0 && iv->led_on) iv->est_led = 1;
    iv->est_wifi = iv->wifi_on ? EST_WIFI_ON_MW : 0;
    iv->est_fl = (iv->fl_warm + iv->fl_cold) * EST_FL_MW_PER_STEP_X10 / 10;
    int drawn = have_bat && bat.current_ma < 0 ? -battery_power_mw(&bat) : -1;
    if (drawn >= 0) {
        int rest = drawn - iv->est_cpu - iv->est_display - iv->est_touch - iv->est_led -
                   iv->est_wifi - iv->est_fl;
        iv->est_floor = rest > 0 ? rest : 0;
    } else {
        iv->est_floor = -1;
    }
}

/* ------------------------------------------------------------ reporting */

static int fmt_battery(char *b, size_t n, const struct battery_info *bi)
{
    int p = battery_power_mw(bi);
    int pos = ksnprintf(b, n, "%d%% (%d/%d mAh), %d mV, %+d mA = %d mW %s, %s%s", bi->percent,
                        bi->remain_mah, bi->full_mah, bi->voltage_mv, bi->current_ma, abs(p),
                        p < 0 ? "drawn from battery" : "into battery",
                        rc5t619_charge_state_name(bi->chgstate), bi->usb_power ? ", USB connected" : "");
    int m = minutes_left(bi);
    if (m >= 0)
        pos += ksnprintf(b + pos, n - pos, ", ~%d h %02d min left at this rate", m / 60, m % 60);
    return pos;
}

static int fmt_unoptimised(char *b, size_t n, const struct pm_interval *iv)
{
    int pos = 0;
    uint32_t clpcr = ccm_read(CCM_CLPCR);
    if ((clpcr & 3) == 0)
        pos += ksnprintf(b + pos, n - pos, "  - no low-power idle: the CPU only executes WFI; WAIT/STOP mode "
                         "and DRAM self-refresh are never used (CCM_CLPCR LPM=RUN). Biggest item.\n");
    if (iv->tick_per_s >= 500)
        pos += ksnprintf(b + pos, n - pos, "  - scheduler tick wakes the CPU %lu times/s (no tickless idle)\n",
                         (unsigned long)iv->tick_per_s);
    int on = 0;
    for (int r = 0; r < 7; r++) {
        uint32_t v = ccm_read(CCM_CCGR(r));
        for (int s = 0; s < 32; s += 2)
            on += ((v >> s) & 3) == 3;
    }
    if (on > 60)
        pos += ksnprintf(b + pos, n - pos, "  - %d of 112 peripheral clock gates are on: unused peripherals "
                         "stay clocked\n", on);
    uint32_t mhz = ccm_arm_hz() / 1000000;
    if (mhz > 400 && iv->cpu_busy_pm < 200)
        pos += ksnprintf(b + pos, n - pos, "  - ARM fixed at %lu MHz although the CPU is %lu.%lu%% idle (no DVFS)\n",
                         (unsigned long)mhz, (unsigned long)((1000 - iv->cpu_busy_pm) / 10),
                         (unsigned long)((1000 - iv->cpu_busy_pm) % 10));
    pos += ksnprintf(b + pos, n - pos, "  - L2 cache (PL310) off: more DRAM traffic per instruction\n");
    int dc = 0, ldo = 0;
    rc5t619_count_enabled(&dc, &ldo);
    if (ldo >= 8)
        pos += ksnprintf(b + pos, n - pos, "  - %d DC/DC + %d LDO regulators on (rails of idle devices are "
                         "not switched off)\n", dc, ldo);
    if (tps65185_present())
        pos += ksnprintf(b + pos, n - pos, "  - E-Ink PMIC kept in standby between updates instead of sleep\n");
    if (touch_info()->present)
        pos += ksnprintf(b + pos, n - pos, "  - touch controller scans continuously (no deep sleep when idle)\n");
    if (iv->led_on)
        pos += ksnprintf(b + pos, n - pos, "  - LED heartbeat is blinking (bring-up indicator; led.heartbeat = 0 "
                         "turns it off)\n");
    if (iv->wifi_on)
        pos += ksnprintf(b + pos, n - pos, "  - Wi-Fi module powered but unused\n");
    return pos;
}

static int fmt_report(char *b, size_t n, const char *why)
{
    char when[32];
    fmt_time(when, sizeof(when));
    int pos = ksnprintf(b, n, "power report (%s), %s, uptime %lu s\n", why, when,
                        (unsigned long)(uptime_us() / 1000000));
    if (!have_bat) {
        pos += ksnprintf(b + pos, n - pos, "battery: fuel gauge not readable\n");
    } else {
        pos += ksnprintf(b + pos, n - pos, "battery: ");
        pos += fmt_battery(b + pos, n - pos, &bat);
        pos += ksnprintf(b + pos, n - pos, "\n");
        uint64_t mins = (uptime_us() - bat_first_us) / 60000000ull;
        pos += ksnprintf(b + pos, n - pos, "since power-on: %+d%%, %+d mAh in %lu min; energy out %lu.%03lu mWh, "
                         "in %lu.%03lu mWh\n", bat.percent - bat_first.percent,
                         bat.remain_mah - bat_first.remain_mah, (unsigned long)mins,
                         (unsigned long)(energy_out_mwh_x1000 / 1000), (unsigned long)(energy_out_mwh_x1000 % 1000),
                         (unsigned long)(energy_in_mwh_x1000 / 1000), (unsigned long)(energy_in_mwh_x1000 % 1000));
    }
    const struct pm_interval *iv = &last;
    if (!iv->valid)
        return pos + ksnprintf(b + pos, n - pos, "(no activity interval measured yet)\n");
    pos += ksnprintf(b + pos, n - pos, "activity over the last %lu s:\n", (unsigned long)(iv->ms / 1000));
    pos += ksnprintf(b + pos, n - pos, "  CPU busy %lu.%lu%% at %lu MHz; busiest tasks:",
                     (unsigned long)(iv->cpu_busy_pm / 10), (unsigned long)(iv->cpu_busy_pm % 10),
                     (unsigned long)(ccm_arm_hz() / 1000000));
    for (int j = 0; j < 3 && iv->top_task[j].name[0]; j++)
        pos += ksnprintf(b + pos, n - pos, " %s %lu.%lu%%", iv->top_task[j].name,
                         (unsigned long)(iv->top_task[j].pm / 10), (unsigned long)(iv->top_task[j].pm % 10));
    pos += ksnprintf(b + pos, n - pos, "\n  wakeups: %lu interrupts/s:", (unsigned long)iv->irq_per_s);
    for (int j = 0; j < 3 && iv->top_irq[j].per_s; j++) {
        const char *nm = irq_name(iv->top_irq[j].irq);
        if (nm) pos += ksnprintf(b + pos, n - pos, " %s %lu/s", nm, (unsigned long)iv->top_irq[j].per_s);
        else pos += ksnprintf(b + pos, n - pos, " IRQ%u %lu/s", iv->top_irq[j].irq, (unsigned long)iv->top_irq[j].per_s);
    }
    pos += ksnprintf(b + pos, n - pos, "\n  display: %lu updates, high-voltage rails on %lu ms (%lu.%lu%% of the time)\n",
                     (unsigned long)iv->epd_updates, (unsigned long)iv->rails_ms,
                     (unsigned long)(iv->rails_ms * 100 / iv->ms), (unsigned long)(iv->rails_ms * 1000 / iv->ms % 10));
    pos += ksnprintf(b + pos, n - pos, "  touch: %lu reports; I2C: %lu transfers/s; front light: warm %u cold %u; "
                     "Wi-Fi: %s; LED heartbeat: %s\n", (unsigned long)iv->touch_reports,
                     (unsigned long)iv->i2c_per_s, iv->fl_warm, iv->fl_cold, iv->wifi_on ? "ON" : "off",
                     iv->led_on ? "on" : "off");

    pos += ksnprintf(b + pos, n - pos, "estimated breakdown (model, see docs/power.md):\n");
    struct { const char *name; int mw; } parts[] = {
        { "platform idle floor (SoC+DRAM+regulators)", iv->est_floor },
        { "CPU work", iv->est_cpu }, { "display refreshes", iv->est_display },
        { "front light", iv->est_fl }, { "Wi-Fi", iv->est_wifi },
        { "touch controller", iv->est_touch }, { "LED", iv->est_led },
    };
    int total = 0, top = -1;
    for (unsigned i = 0; i < ARRAY_SIZE(parts); i++)
        if (parts[i].mw > 0) {
            total += parts[i].mw;
            if (top < 0 || parts[i].mw > parts[top].mw) top = (int)i;
        }
    for (unsigned i = 0; i < ARRAY_SIZE(parts); i++) {
        if (parts[i].mw < 0) {
            pos += ksnprintf(b + pos, n - pos, "  %-42s   n/a (%s)\n", parts[i].name,
                             have_bat ? "battery is charging" : "no fuel gauge reading");
            continue;
        }
        pos += ksnprintf(b + pos, n - pos, "  %-42s %4d mW %3d%%\n", parts[i].name, parts[i].mw,
                         total ? parts[i].mw * 100 / total : 0);
    }
    if (top >= 0)
        pos += ksnprintf(b + pos, n - pos, "biggest consumer: %s (~%d mW)\n", parts[top].name, parts[top].mw);
    pos += ksnprintf(b + pos, n - pos, "not optimised yet:\n");
    pos += fmt_unoptimised(b + pos, n - pos, iv);
    return pos;
}

void powermon_log_report(const char *why)
{
    char *b = malloc(4096);
    if (!b) return;
    kmutex_lock(&pm_lock);
    fmt_report(b, 4096, why);
    kmutex_unlock(&pm_lock);
    for (char *line = b, *nl; line && *line; line = nl ? nl + 1 : NULL) {
        nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        LOGI("%s", line);
    }
    free(b);
}

int powermon_format(char *b, size_t n)
{
    kmutex_lock(&pm_lock);
    int r = fmt_report(b, n, "/proc/power");
    kmutex_unlock(&pm_lock);
    return r;
}

bool powermon_status(struct pm_status *st)
{
    memset(st, 0, sizeof(*st));
    if (!have_bat) return false;
    st->valid = true;
    st->percent = bat.percent;
    st->voltage_mv = bat.voltage_mv;
    st->current_ma = bat.current_ma;
    st->power_mw = battery_power_mw(&bat);
    st->charging = bat.charging;
    st->usb = bat.usb_power || bat.adapter_power;
    st->full = bat.charge_full;
    st->minutes_left = minutes_left(&bat);
    st->state = rc5t619_charge_state_name(bat.chgstate);
    return true;
}

/* ------------------------------------------------------------ CSV log */

static void csv_row(void)
{
    if (!csv_ok || !have_bat) return;
    struct stat sb;
    if (vfs_stat(CSV_PATH, &sb) == 0 && sb.st_size > CSV_MAX_BYTES) {
        vfs_unlink(CSV_PATH ".1");
        vfs_rename(CSV_PATH, CSV_PATH ".1");
        LOGI("rotated %s (%ld bytes)", CSV_PATH, (long)sb.st_size);
    }
    char line[640];                     /* header (~220) + row (~150) */
    int len = 0;
    if (vfs_stat(CSV_PATH, &sb) < 0)
        len = ksnprintf(line, sizeof(line), "time,boot,uptime_s,percent,voltage_mv,current_ma,power_mw,"
                        "remain_mah,batt_temp_c,charger,usb,cpu_busy_pct,irq_per_s,epd_updates,"
                        "epd_rails_ms,frontlight_warm,frontlight_cold,wifi,est_floor_mw,minutes_left\n");
    char when[32];
    fmt_time(when, sizeof(when));
    const struct pm_interval *iv = &last;
    len += ksnprintf(line + len, sizeof(line) - len,
                     "%s,%u,%lu,%d,%d,%d,%d,%d,%d.%d,\"%s\",%d,%lu.%lu,%lu,%lu,%lu,%u,%u,%d,%d,%d\n",
                     when, boot_no, (unsigned long)(uptime_us() / 1000000), bat.percent, bat.voltage_mv,
                     bat.current_ma, battery_power_mw(&bat), bat.remain_mah, bat.temp_dc / 10,
                     abs(bat.temp_dc % 10), rc5t619_charge_state_name(bat.chgstate), bat.usb_power,
                     (unsigned long)(iv->cpu_busy_pm / 10), (unsigned long)(iv->cpu_busy_pm % 10),
                     (unsigned long)iv->irq_per_s, (unsigned long)iv->epd_updates,
                     (unsigned long)iv->rails_ms, iv->fl_warm, iv->fl_cold, iv->wifi_on, iv->est_floor,
                     minutes_left(&bat));
    if (len >= (int)sizeof(line)) len = (int)sizeof(line) - 1;   /* never write past the buffer */
    if (vfs_write_file(CSV_PATH, line, (size_t)len, true) < 0) {
        LOGW("cannot write %s; CSV logging disabled", CSV_PATH);
        csv_ok = false;
    }
}

/* ------------------------------------------------------------ task */

static void post_battery_event(void)
{
    struct input_event ev = { .type = EV_BATTERY, .time_ms = uptime_ms() };
    input_post(&ev);
}

static bool read_battery(void)
{
    struct battery_info bi;
    if (rc5t619_read_battery(&bi) < 0) return false;
    uint64_t now = uptime_us();
    static uint64_t last_us;
    kmutex_lock(&pm_lock);
    bool first = !have_bat;
    struct battery_info old = bat;
    bat = bi;
    have_bat = true;
    /* Charger changes make the old average meaningless. */
    if (!first && (old.usb_power != bi.usb_power || (old.chgstate & 0x1F) != (bi.chgstate & 0x1F)))
        ema_valid = false;
    ema_update(bi.current_ma);
    if (first) { bat_first = bi; bat_first_us = now; }
    /* Integrate battery energy (uWh = mW * s / 3.6). */
    if (last_us) {
        uint64_t ds = (now - last_us) / 1000000ull;
        int p = battery_power_mw(&bi);
        if (p < 0) energy_out_mwh_x1000 += (uint64_t)(-p) * ds * 1000 / 3600;
        else energy_in_mwh_x1000 += (uint64_t)p * ds * 1000 / 3600;
    }
    last_us = now;
    kmutex_unlock(&pm_lock);

    if (!first) {
        bool ext_old = old.usb_power || old.adapter_power, ext_new = bi.usb_power || bi.adapter_power;
        if (ext_old != ext_new || (old.chgstate & 0x1F) != (bi.chgstate & 0x1F)) {
            char s[160];
            fmt_battery(s, sizeof(s), &bi);
            LOGI("charger: %s -> %s; %s", ext_old ? "power connected" : "on battery",
                 ext_new ? "power connected" : "on battery", s);
            post_battery_event();
        } else if (old.percent != bi.percent) {
            LOGI("battery %d%% -> %d%% (%d mV, %+d mA)", old.percent, bi.percent, bi.voltage_mv, bi.current_ma);
            post_battery_event();
        }
    }
    return true;
}

static void monitor_task(void *arg)
{
    (void)arg;
    uint32_t last_sample = uptime_ms(), last_report = uptime_ms();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        read_battery();
        if (!boot_done_flag) continue;
        uint32_t now = uptime_ms();
        if (now - last_sample >= SAMPLE_MS) {
            last_sample = now;
            kmutex_lock(&pm_lock);
            measure(&last);
            kmutex_unlock(&pm_lock);
            const struct pm_interval *iv = &last;
            int p = battery_power_mw(&bat);
            char bs[64] = "battery unknown";
            if (have_bat)
                ksnprintf(bs, sizeof(bs), "battery %d%% %d mV %+d mA (%d mW %s)", bat.percent,
                          bat.voltage_mv, bat.current_ma, abs(p), p < 0 ? "out" : "in");
            char fl[16] = "n/a";
            if (iv->est_floor >= 0) ksnprintf(fl, sizeof(fl), "%d mW", iv->est_floor);
            LOGI("sample: %s, CPU %lu.%lu%%, %lu IRQ/s, display %lu upd %lu ms rails, est. floor %s, "
                 "panel %d C", bs, (unsigned long)(iv->cpu_busy_pm / 10), (unsigned long)(iv->cpu_busy_pm % 10),
                 (unsigned long)iv->irq_per_s, (unsigned long)iv->epd_updates, (unsigned long)iv->rails_ms,
                 fl, epdc_temperature());
            csv_row();
        }
        if (now - last_report >= REPORT_MS) {
            last_report = now;
            powermon_log_report("periodic");
        }
    }
}

void powermon_init(void)
{
    kmutex_init(&pm_lock);
    if (!read_battery())
        LOGW("fuel gauge not readable; battery monitoring limited");
    kmutex_lock(&pm_lock);
    measure(&last);                     /* baseline */
    kmutex_unlock(&pm_lock);
    if (xTaskCreate(monitor_task, "powermon", 3072, NULL, tskIDLE_PRIORITY + 2, &pm_task) != pdPASS)
        LOGE("cannot start the power monitor task");
}

void powermon_boot_done(unsigned boot_number)
{
    boot_no = boot_number;
    read_battery();
    kmutex_lock(&pm_lock);
    measure(&last);
    kmutex_unlock(&pm_lock);
    boot_done_flag = true;
    powermon_log_report("boot finished");
    csv_row();
}

void powermon_shutdown(void)
{
    read_battery();
    kmutex_lock(&pm_lock);
    measure(&last);
    kmutex_unlock(&pm_lock);
    powermon_log_report("shutdown");
    csv_row();
}
