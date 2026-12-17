/*
 * GlyphexOS - the lock screen (userspace/ui/lockscreen.c).
 */
#ifndef GLYPHEX_LOCKSCREEN_H
#define GLYPHEX_LOCKSCREEN_H

#include <stdbool.h>
#include <stddef.h>

enum { LS_UNLOCKED = 0, LS_SLEEP = 1, LS_POWEROFF = 2, LS_CANCEL = 3 };

/* Ask for the user's PIN or password (user NULL: choose who is reading).
 * LS_UNLOCKED: out_user is the user who unlocked; their encrypted home is
 * open (users_unlock). secret_out (may be NULL) gets the secret, for work
 * that needs it right away (an unfinished encryption); wipe it after use.
 * LS_SLEEP / LS_POWEROFF: the power button, the button on the screen or no
 * touch for a while (1 min after waking, 5 min at start). */
int  lockscreen_run(const char *user, bool at_boot, bool allow_switch, char *out_user, size_t n,
                    char *secret_out, size_t sn);
void lockscreen_preview(int what);
/* Choose who is reading (top bar > user > Switch user): LS_CANCEL when cancelled. */
int  lockscreen_choose(char *out_user, size_t n);

/* The system's power-button rules (init.c): every power event the lock screen
 * reads goes through this first; true = handled (or the release of the press
 * that woke the reader, which must not send it back to sleep). 0.9.0 read
 * that release as "sleep" after every wake from deep sleep, and swallowed the
 * 7 s restart hold. */
struct input_event;
/* called about once a second while the lock screen waits */
void lockscreen_set_tick_hook(void (*hook)(void));
void lockscreen_set_power_hook(bool (*hook)(const struct input_event *ev));    /* gxsim: 0 PIN at start, 1 password, 2 choose a user, 3 a wrong PIN */

#endif
