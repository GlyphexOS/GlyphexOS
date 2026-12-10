/*
 * GlyphexOS - deep sleep of the SoC (kernel/arch/suspend.c, docs/power.md).
 */
#ifndef GLYPHEX_SUSPEND_H
#define GLYPHEX_SUSPEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PM_WAKE_OTHER = 0, PM_WAKE_POWER = 1, PM_WAKE_COVER = 2, PM_WAKE_ALARM = 3 };
enum { PM_DEPTH_STOP = 0, PM_DEPTH_WAIT = 1 };   /* power.sleep_depth = stop | wait */

/* Sleep until a wake source (or max_seconds, 0 = no alarm). Interrupts are
 * off while asleep; devices must already be switched off. Returns PM_WAKE_*. */
int  pm_deep_sleep(int depth, uint32_t max_seconds, uint32_t *slept_ms, char *why, size_t whylen);
/* At boot: report a deep sleep that never woke up (and the last step it
 * reached). Returns the depth that failed, or -1 if the last sleep was fine. */
int  pm_check_last_sleep(void);
const char *pm_depth_name(int depth);
/* Shutdown: leave a breadcrumb so the next boot can tell whether the PMIC
 * really cut the power. */
void pm_note_poweroff(void);

/* Touch controller power (drivers/touch/cyttsp5.c) */
void touch_power(bool on);

#endif
