/* Host-test stub of <glyphex/time.h>. */
#ifndef GLYPHEX_TIME_H
#define GLYPHEX_TIME_H
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
static inline uint32_t uptime_ms(void) { return 3214; }
static inline uint64_t uptime_us(void) { return 3214000; }
static inline void msleep(uint32_t ms) { (void)ms; }
static inline bool time_wallclock_valid(void) { return true; }
static inline uint64_t time_wallclock(void) { return (uint64_t)time(NULL); }
#endif
