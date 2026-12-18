/*
 * GlyphexOS - battery usage: what used the battery since it was last charged
 * (kernel/core/energy.c, docs/power.md "Battery usage").
 *
 * Every 15 s on battery the power monitor's model (processor, display rails,
 * front light, Wi-Fi, touch, LED) is split by who caused it:
 *   - processor time per task; a task counts for the package it works for
 *     (its VPN/owner slot, inherited by worker threads) or for a system part
 *   - display updates for the app in front
 *   - Wi-Fi for the apps that opened connections in that time, the rest is
 *     "staying connected"
 *   - front light, sleep and the base drain (memory, regulators) on their own
 * The measured battery power scales the model, so the parts add up to what
 * the fuel gauge saw. Kept in /var/lib/glyphex/battery-usage.txt; reset when
 * the reader is unplugged after charging. Text report: /proc/battery_usage.
 */
#ifndef GLYPHEX_ENERGY_H
#define GLYPHEX_ENERGY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum energy_part {
    EP_SCREEN, EP_LIGHT, EP_WIFI, EP_CPU, EP_TOUCH, EP_LED, EP_SLEEP, EP_BASE, EP_COUNT
};
const char *energy_part_name(enum energy_part p);     /* "screen", "light", ... */

#define ENERGY_WHO 40
struct energy_who {
    char     id[40];          /* package id, or "sys.*": sys.kernel, sys.display, sys.network,
                                 sys.wifi_idle, sys.light, sys.sleep, sys.base, sys.touch */
    uint64_t uwh;             /* total, micro watt hours */
    uint64_t cpu_uwh, screen_uwh, net_uwh;
    uint32_t cpu_ms;          /* processor time */
    uint32_t front_s;         /* seconds in front (apps) */
    uint32_t conns;           /* connections opened */
};

struct energy_report {
    uint32_t since;           /* wall clock of the reset (0 unknown) */
    int      since_percent;   /* battery level then (-1 unknown) */
    uint32_t on_battery_s, asleep_s, screen_on_s;
    uint64_t total_uwh;
    uint64_t part[EP_COUNT];
    int      nwho;
    struct energy_who who[ENERGY_WHO];   /* sorted, biggest first */
    struct { uint32_t hour; uint32_t uwh; uint16_t part_mwh[EP_COUNT]; } hours[24];   /* oldest first */
    int      nhours;
};

void energy_init(void);
/* Called by the power monitor every few seconds. */
void energy_tick(bool on_battery, int battery_mw_out, int percent);
void energy_sleep(uint32_t slept_ms, int uwh_used);
void energy_charger(bool plugged, int percent);
void energy_save(void);
void energy_reset(void);
/* A connection was opened for this package (NULL: the system). */
void energy_note_net(const char *owner);
/* The package in front (set by the runtime): the screen counts for it. */
void energy_set_front_fn(void (*fn)(char *id, size_t n));
int  energy_report(struct energy_report *r);
int  energy_format(char *b, size_t n);

#endif
