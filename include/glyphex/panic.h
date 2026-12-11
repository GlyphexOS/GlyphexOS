/*
 * GlyphexOS - fatal error handling.
 *
 * Subsystems register hooks so the panic path can persist the log, show a
 * message on screen and power off, without the core depending on them. Every
 * hook must work with interrupts disabled and without the scheduler.
 */
#ifndef GLYPHEX_PANIC_H
#define GLYPHEX_PANIC_H

#include <stdbool.h>

struct panic_hooks {
    void (*persist_log)(const char *reason);    /* write the log ring to the card */
    void (*show_message)(const char *reason);   /* draw a panic screen */
    bool (*power_button_pressed)(void);
    void (*power_off)(void);
    void (*restart)(void);                      /* NULL: halt instead of restarting */
    /* restart after the message (15 s) instead of waiting for the power button?
     * NULL: only after the first minute of uptime */
    bool (*may_restart)(void);
};

void panic_set_hooks(const struct panic_hooks *hooks);
void panic_finish(const char *reason) __attribute__((noreturn));

#endif
