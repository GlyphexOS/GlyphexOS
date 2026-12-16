/*
 * GlyphexOS - deep sleep of the SoC (kernel/arch/suspend.c, docs/power.md).
 */
#ifndef GLYPHEX_SUSPEND_H
#define GLYPHEX_SUSPEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PM_WAKE_OTHER = 0, PM_WAKE_POWER = 1, PM_WAKE_COVER = 2, PM_WAKE_ALARM = 3 };
/* From least to most saving: WAIT, STOP, DEEP (as the stock firmware, core
 * powered), OFF (as the stock firmware, core power-gated). */
enum { PM_DEPTH_STOP = 0, PM_DEPTH_WAIT = 1, PM_DEPTH_DEEP = 2, PM_DEPTH_OFF = 3 };

/* Sleep until a wake source (or max_seconds, 0 = no alarm). Interrupts are
 * off while asleep; devices must already be switched off. Returns PM_WAKE_*. */
int  pm_deep_sleep(int depth, uint32_t max_seconds, uint32_t *slept_ms, char *why, size_t whylen);
/* At boot: report a deep sleep that never woke up (and the last step it
 * reached). Returns the depth that failed, or -1 if the last sleep was fine,
 * was ended by the user or ended with an empty battery. */
int  pm_check_last_sleep(void);
void pm_set_trial(bool on);                      /* this depth is new: restart sooner if it cannot wake */
const char *pm_depth_name(int depth);
int  pm_depth_from_name(const char *name);
int  pm_depth_safer(int depth);                  /* the one to use after this one failed */
bool pm_low_selftest(void);                      /* QEMU: DEEP/OFF with a simulated power loss */
/* Shutdown: leave a breadcrumb so the next boot can tell whether the PMIC
 * really cut the power. */
void pm_note_poweroff(void);

/* Touch controller power (drivers/touch/cyttsp5.c) */
void touch_power(bool on);

#endif
