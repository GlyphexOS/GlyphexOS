/*
 * GlyphexOS - reading managers and reading state.
 *
 * A reading manager is a package of type "reader" (installed in ~/Readers)
 * that declares the formats it opens (manifest: formats = epub, pdf, ...).
 * When something asks to open a book (gx.books.open), the system picks the
 * reading manager in this order:
 *
 *   1. the one the caller asked for ("Open with...");
 *   2. the one the user chose for this book ("always open this book with");
 *   3. the one chosen for the book's format (setting reading.manager.<format>);
 *   4. the default reading manager (setting reading.manager), if it opens
 *      the format;
 *   5. any installed reading manager that opens the format (the bundled one,
 *      Lectern, first).
 *
 * The system also keeps every book's reading state (progress, position,
 * last opened, finished) so home managers can show it no matter which reading
 * manager was used. Stored in ~/.local/share/glyphex/reading.tsv.
 * See docs/sdk/reading-managers.md.
 */
#ifndef GLYPHEX_READING_H
#define GLYPHEX_READING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define READING_BUNDLED "org.glyphex.lectern"

enum reading_status { RS_NEW = 0, RS_READING = 1, RS_FINISHED = 2 };

struct reading_state {
    char     path[320];
    uint16_t progress;          /* 0..10000 (hundredths of a percent) */
    uint8_t  status;            /* enum reading_status */
    uint32_t last_read;         /* UTC seconds, 0 = never */
    uint32_t seconds;           /* total reading time */
    int32_t  page, pages;       /* as reported by the reader (0 = unknown) */
    char     reader[64];        /* reading manager last used */
    char     prefer[64];        /* "always open with" ("" = automatic) */
    char     position[200];     /* opaque location for the reading manager */
    char     chapter[96];       /* current chapter title */
};

void reading_init(void);

/* Reading state of a file (NULL if it was never opened). */
const struct reading_state *reading_state(const char *path);
/* Update from a reading manager. progress < 0 keeps the old value. */
void reading_update(const char *path, const char *reader, int progress, const char *position,
                    const char *chapter, int page, int pages, bool finished);
void reading_set_status(const char *path, enum reading_status st);
void reading_forget(const char *path);
void reading_set_preferred(const char *path, const char *reader_id);    /* NULL/"" = automatic */

/* Which reading manager opens this file (see above). Returns the package id
 * or NULL with a message in err. */
const char *reading_resolve(const char *path, const char *requested, char *err, size_t errlen);
/* Resolve and start it on top of the caller. */
int  reading_open(const char *path, const char *requested, char *err, size_t errlen);
/* Called by the runtime when a reading manager process ends. */
void reading_session_end(const char *path);

/* Settings registry glue: options for reading.manager and reading.manager.<fmt>. */
struct setting_option;
int  reading_manager_options(const char *format, struct setting_option *out, int max);

#endif
