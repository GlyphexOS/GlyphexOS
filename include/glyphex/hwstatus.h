/*
 * GlyphexOS - hardware bring-up status registry (shown on the boot screen,
 * in /proc/hw and in the log).
 */
#ifndef GLYPHEX_HWSTATUS_H
#define GLYPHEX_HWSTATUS_H

#include <stddef.h>

struct fs_ops;

enum hw_state { HW_PENDING, HW_RUNNING, HW_OK, HW_WARN, HW_FAIL, HW_SKIP };

#define HW_MAX_ITEMS 40

struct hw_item {
    char          name[24];
    char          detail[72];
    enum hw_state state;
    unsigned      ms;          /* time taken */
};

int  hwstatus_add(const char *name);                     /* returns item id */
void hwstatus_set(int id, enum hw_state st, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int  hwstatus_count(void);
const struct hw_item *hwstatus_get(int id);
int  hwstatus_format(char *buf, size_t n);
const char *hwstatus_state_name(enum hw_state st);
void hwstatus_set_listener(void (*fn)(int id));

extern const struct fs_ops procfs_ops;

#endif
