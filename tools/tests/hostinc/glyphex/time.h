/* Host-test stub of <glyphex/time.h>. */
#ifndef GLYPHEX_TIME_H
#define GLYPHEX_TIME_H
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#ifdef UPDATE_TEST
/* update_test.c moves the clock like a running device (0.9.1: a download
 * started within 10 minutes of the check never ran). */
extern uint32_t host_uptime_ms;
static inline uint32_t uptime_ms(void) { return host_uptime_ms; }
#else
static inline uint32_t uptime_ms(void) { return 3214; }
#endif
static inline uint64_t uptime_us(void) { return 3214000; }
static inline void msleep(uint32_t ms) { (void)ms; }
static inline bool time_wallclock_valid(void) { return true; }
static inline uint64_t time_wallclock(void) { return (uint64_t)time(NULL); }
#endif
