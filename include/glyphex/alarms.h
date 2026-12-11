/*
 * GlyphexOS - alarms that wake the reader (userspace/system/alarms.c,
 * docs/sdk/lua-api.md gx.alarm).
 *
 * Apps (the Clock) set alarms with a time, a title and optionally weekdays to
 * repeat on. The system keeps them in /var/lib/glyphex/alarms.tsv, wakes from
 * deep sleep for the next one (SNVS alarm), and rings: a screen drawn by the
 * system with the front light and the LED flashing, Snooze and Dismiss, and a
 * notification. A repeating alarm is moved to its next day by the system, so
 * it works without the app running.
 */
#ifndef GLYPHEX_ALARMS_H
#define GLYPHEX_ALARMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ALARM_MAX 32

struct alarm {
    uint32_t id;
    char     owner[64];        /* package id */
    uint32_t when;             /* next ring, UTC seconds */
    uint8_t  days;             /* repeat: bit 0 = Sunday ... bit 6 = Saturday; 0 = once */
    uint16_t local_min;        /* repeating alarms: minute of the local day (0..1439) */
    uint8_t  snooze_min;       /* 0 = 10 */
    bool     enabled;
    bool     light;            /* flash the front light while ringing */
    char     title[64];
    char     body[128];
    char     action[128];      /* notification action, e.g. "app:org.glyphex.clock alarm" */
};

void alarms_init(void);
/* Add or replace (a->id != 0 and owned by the same package). Returns the id, 0 on error. */
uint32_t alarm_set(const struct alarm *a);
int  alarm_cancel(const char *owner, uint32_t id);
int  alarm_list(const char *owner, struct alarm *out, int max);   /* owner NULL: all */
/* The next ring of any enabled alarm (UTC), 0 if none. */
uint32_t alarms_next(void);
/* An alarm is due now (session loop / after a deep-sleep alarm). Fills *a and
 * advances it (next day, or disabled if it does not repeat). */
bool alarms_take_due(struct alarm *a);
/* Snooze: ring again in n minutes. */
void alarm_snooze(const struct alarm *a, int minutes);
/* The next time (UTC) after 'after' that local time 'local_min' falls on one of 'days'. */
uint32_t alarm_next_time(uint32_t after, uint16_t local_min, uint8_t days);

#endif
