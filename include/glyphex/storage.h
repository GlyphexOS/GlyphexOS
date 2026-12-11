/*
 * GlyphexOS - what uses the card, cleaning up, and how long logs and
 * statistics are kept (userspace/system/storage.c, docs/storage.md).
 */
#ifndef GLYPHEX_STORAGE_H
#define GLYPHEX_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum storage_cat {
    SC_BOOKS, SC_COMICS, SC_DOCUMENTS, SC_NOTES, SC_PICTURES, SC_DOWNLOADS, SC_APPS, SC_APP_DATA,
    SC_DICTIONARIES, SC_FONTS, SC_STATS, SC_CACHE, SC_LOGS, SC_UPDATES, SC_SYSTEM, SC_OTHER_USERS, SC_OTHER,
    SC_COUNT
};

struct storage_usage {
    uint64_t total, free, block;            /* the card's root file system */
    uint64_t bytes[SC_COUNT];
    uint32_t files[SC_COUNT];
    uint32_t scanned, ms;                   /* entries looked at, time it took */
};

struct storage_app {                       /* one installed package */
    char     id[64], name[48];
    uint64_t package, data, cache;
    bool     system;
};

struct storage_item { char path[256]; uint64_t bytes; };

const char *storage_cat_id(int c);         /* "books", ... */
const char *storage_cat_label(int c);      /* "Books", ... */
int  storage_cat_from_id(const char *id);  /* -1 if unknown */

/* Measure everything (walks the card: up to a few seconds). */
int  storage_measure(struct storage_usage *u);
/* Installed packages with their own size, data and cache. */
int  storage_apps(struct storage_app *out, int max);
/* The biggest files (or folders, for apps) of a category, largest first. */
int  storage_largest(int cat, struct storage_item *out, int max);

/* Free space: "cache", "logs", "updates", "stats", "app_cache:<id>",
 * "app_data:<id>". Returns the bytes freed, or <0. msg says what happened. */
long long storage_clean(const char *what, char *msg, size_t n);

/* Retention (settings logs.max_mb, logs.max_boots, stats.keep_days):
 * at boot and every few minutes from the session. */
void storage_set_current_log(const char *path, unsigned boot_number);
void storage_retention(bool at_boot);
/* Low space: a notification once when free space drops under storage.warn_mb. */
void storage_check_space(void);

#endif
