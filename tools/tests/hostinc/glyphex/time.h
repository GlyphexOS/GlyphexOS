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
#ifdef TPS_TEST
/* tps_test.c: a clock that moves (every reading costs 20 us, msleep adds),
 * so WAIT_UNTIL timeouts expire like on the device. */
extern uint64_t host_now_us;
static inline uint64_t uptime_us(void) { return host_now_us += 20; }
static inline void msleep(uint32_t ms) { host_now_us += (uint64_t)ms * 1000u; }
#else
static inline uint64_t uptime_us(void) { return 3214000; }
static inline void msleep(uint32_t ms) { (void)ms; }
#endif
static inline bool time_wallclock_valid(void) { return true; }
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
static inline uint64_t time_wallclock(void) { return (uint64_t)time(NULL); }
#endif
