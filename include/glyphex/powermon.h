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
#include <glyphex/power.h>

struct pm_status {
    bool valid;
    int  percent;
    int  voltage_mv;
    int  current_ma;          /* + charging, - discharging */
    int  power_mw;            /* battery power, + into the battery */
    bool charging, usb, full;
    int  minutes_left;        /* at the current drain, -1 unknown */
    const char *state;        /* charger state name */
};

void powermon_init(void);            /* after the PMIC; starts the monitor task */
void powermon_boot_done(unsigned boot_number);  /* full report now, then periodic */
void powermon_shutdown(void);        /* final report + log row */
bool powermon_status(struct pm_status *st);
int  powermon_format(char *b, size_t n);
void powermon_log_report(const char *why);

#endif
