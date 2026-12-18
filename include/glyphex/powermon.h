/*
 * GlyphexOS - power monitor: battery level and charging state, measured
 * battery power, where the power goes (activity per subsystem plus an
 * estimated breakdown) and what is not optimised yet.
 *
 * Output:
 *   kernel log      one "power:" line per minute, a full report after boot,
 *                   every 10 minutes and at shutdown, every charger change
 *   /var/log/power.log  CSV, one row per minute, kept across boots
 *   /proc/power     the current full report
 *   /proc/battery   raw fuel gauge values
 * The UI gets an EV_BATTERY input event when the percentage or the charging
 * state changes (see docs/power.md).
 */
#ifndef GLYPHEX_POWERMON_H
#define GLYPHEX_POWERMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <glyphex/power.h>

/* Model constants (mW). Rough, from datasheets/typical values; docs/power.md. */
#define EST_CPU_ACTIVE_MW_792   200     /* Cortex-A9 executing at 792 MHz vs WFI */
#define EST_EPD_RAILS_MW        120     /* TPS65185 + panel while the rails are on */
#define EST_TOUCH_MW            4       /* cyttsp5 active scanning */
#define EST_LED_MW              10      /* white LED while lit */
#define EST_WIFI_ON_MW          60      /* RTL8189FS powered but idle */
#define EST_FL_MW_PER_STEP_X10  5       /* front light: 0.5 mW per brightness step per bank */

struct pm_status {
    bool valid;
    int  percent;
    int  voltage_mv;
    int  current_ma;          /* + charging, - discharging */
    int  power_mw;            /* battery power, + into the battery */
    bool charging, usb, full;
    int  minutes_left;        /* at the current drain, -1 unknown */
    const char *state;        /* charger state name */
    bool plugged;             /* a cable / charger is connected */
    bool paused;              /* plugged in but charging is stopped (note says why) */
    const char *note;         /* "", "Charging paused at 80 % ...", "Fully charged", ... */
    const char *reason;       /* why it does not charge: "", "limit", "full", "hot", "cold" */
    int  temp_dc;             /* battery temperature, tenths of a degree C */
};

/* What the battery monitor has learned over time (battery history, see
 * docs/power.md "Battery learning"). Fields are -1 until enough data. */
struct battery_stats {
    int design_mah;           /* from the fuel gauge (FA_CAP) */
    int capacity_mah;         /* learned full capacity (-1: calculating) */
    int health;               /* capacity / design, % (-1: calculating) */
    int health_progress;      /* 0..100: how much of the calculation is done */
    int awake_mw;             /* learned average drain while in use */
    int asleep_mw;            /* learned average drain while asleep */
    int minutes_left;         /* learned estimate for the current level (-1: learning) */
    int learn_progress;       /* 0..100 */
    int standby_days;         /* asleep, from the current level (-1: unknown) */
    int charge_minutes;       /* charging: minutes to full (-1: unknown) */
    int cycles_x10;           /* equivalent full cycles * 10 */
    int drain_pct_per_hour_x10;   /* in use, % per hour * 10 (-1: unknown) */
    bool ready;               /* minutes_left is from learned data */
};

void powermon_init(void);            /* after the PMIC; starts the monitor task */
void powermon_boot_done(unsigned boot_number);  /* full report now, then periodic */
void powermon_shutdown(void);        /* final report + log row */
bool powermon_status(struct pm_status *st);
int  powermon_format(char *b, size_t n);
void powermon_log_report(const char *why);
void powermon_stats(struct battery_stats *bs);
void powermon_poke(void);                 /* re-read the battery now */

/* Live view for System Monitor: CPU use since the previous call (at least
 * 0.5 s apart; shorter calls return the previous result). */
struct pm_live {
    int  cpu_busy_pm;                /* per mille */
    int  irq_per_s;
    int  ntasks;
    struct { char name[16]; int pm; int stack_free; int state; int prio; const char *owner; uint32_t cpu_s; } task[40];
};
void powermon_live(struct pm_live *l);
/* The device sleeps / wakes (deep sleep accounting for the learning). */
void powermon_sleep_begin(void);
void powermon_sleep_end(uint32_t slept_ms);

#endif
