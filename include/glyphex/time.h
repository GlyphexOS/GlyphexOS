/*
 * GlyphexOS - time keeping.
 *
 * The GPT runs free at 1 MHz from the 24 MHz crystal and is the monotonic
 * clock. Wall-clock time comes from the RC5T619 RTC at boot.
 */
#ifndef GLYPHEX_TIME_H
#define GLYPHEX_TIME_H

#include <stdint.h>
#include <stdbool.h>

enum time_source { TS_NONE, TS_GPT, TS_GLOBAL };
void     time_init(void);               /* checks the timer really counts; falls back */
enum time_source time_source(void);
const char *time_source_name(void);
uint64_t uptime_us(void);
static inline uint32_t uptime_ms(void) { return (uint32_t)(uptime_us() / 1000u); }

void udelay(uint32_t us);            /* busy wait */
void mdelay(uint32_t ms);            /* busy wait */
void msleep(uint32_t ms);            /* sleeps if the scheduler runs, else busy waits */

/* Wait until cond() is true or the timeout expires; returns true if met. */
#define WAIT_UNTIL(cond, timeout_us) ({                                   \
        uint64_t __t0 = uptime_us();                                       \
        bool __ok;                                                         \
        for (;;) {                                                         \
            if (cond) { __ok = true; break; }                              \
            if (uptime_us() - __t0 > (uint64_t)(timeout_us)) {             \
                __ok = (cond); break;                                      \
            }                                                              \
        }                                                                  \
        __ok; })

/* Wall clock (seconds since 1970-01-01 UTC). 0 if unknown. */
void     time_set_wallclock(uint64_t unix_seconds);
uint64_t time_wallclock(void);
bool     time_wallclock_valid(void);

/* Calendar helpers. */
struct ktm { int year, mon, mday, hour, min, sec, wday; };
uint64_t ktm_to_unix(const struct ktm *t);
void     unix_to_ktm(uint64_t secs, struct ktm *t);

int32_t tick_check(void);        /* after sleep, interrupts off: is the next tick near? (kernel/core/sync.c) */
/* FreeRTOS run-time stats hook. */
uint64_t time_runtime_counter(void);

#endif
