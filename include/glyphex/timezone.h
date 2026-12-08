/*
 * GlyphexOS - time zones.
 *
 * Users pick a city (grouped by region, like the stock Kobo firmware) instead
 * of a raw UTC offset. Each city carries a POSIX TZ rule (the same strings
 * the IANA tz database generates for the TZ environment variable, e.g.
 * "EST5EDT,M3.2.0,M11.1.0"), so daylight saving time switches by itself.
 * The setting "time.zone" stores the city id; see userspace/system/timezone.c.
 */
#ifndef GLYPHEX_TIMEZONE_H
#define GLYPHEX_TIMEZONE_H

#include <stdbool.h>
#include <stdint.h>

struct tz_city {
    const char *id;        /* "America/New_York", or "America/New_York:Boston" for extra cities */
    const char *region;    /* "North America" */
    const char *city;      /* "New York" */
    const char *rule;      /* POSIX TZ rule */
};

int  tz_count(void);
const struct tz_city *tz_at(int i);
const struct tz_city *tz_find(const char *id);
const struct tz_city *tz_current(void);        /* from the "time.zone" setting */

/* Offset of local time from UTC, in minutes, at the UTC instant 'utc'
 * (seconds since 1970), for a rule / for the configured zone. */
int  tz_rule_offset_min(const char *rule, int64_t utc, bool *is_dst);
int  tz_offset_min(int64_t utc);
/* Local time of the configured zone as seconds since 1970 (for unix_to_ktm). */
int64_t tz_local(int64_t utc);
/* "UTC−05:00" style label of an offset in minutes. */
void tz_format_offset(int minutes, char *buf, int n);

#endif
