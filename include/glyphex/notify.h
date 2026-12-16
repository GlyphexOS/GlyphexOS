/*
 * GlyphexOS - notifications (userspace/system/notify.c, docs/sdk/notifications.md).
 * Lua: gx.notify. File: /proc/notifications.
 */
#ifndef GLYPHEX_NOTIFY_H
#define GLYPHEX_NOTIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOTIFY_MAX 50

struct notification {
    uint32_t id, time;           /* time: Unix seconds (0 = clock not set) */
    bool     read;
    char     app[64];            /* package id */
    char     app_name[48];
    char     title[96];
    char     body[400];
    char     action[192];        /* what tapping it does: "app:<id> <argument>" or "" */
};

bool     notify_enabled(void);   /* setting notify.enabled */
/* 0 if notifications are off or nothing was given. Sends a "notify" event (key "new"). */
uint32_t notify_post(const char *app, const char *app_name, const char *title, const char *body, const char *action);
int      notify_list(struct notification *out, int max);     /* newest first */
bool     notify_get(uint32_t id, struct notification *out);
int      notify_unread(void);
void     notify_mark_read(const uint32_t *ids, int n);         /* n < 0: all */
void     notify_clear(uint32_t id);                           /* 0: all */
int      notify_clear_action(const char *app, const char *action);   /* app NULL: any app; returns the number removed */
void     notify_flush(bool force);                            /* save if changed (periodic / shutdown) */
int      notify_proc(char *b, size_t n);                      /* /proc/notifications */

#endif
