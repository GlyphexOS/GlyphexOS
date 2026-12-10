/*
 * GlyphexOS - package failures (userspace/system/crash.c).
 *
 * Every time a package stops with an error, is stopped as "not responding",
 * or has to be removed because it was stuck in native code, the failure is
 * counted (in a row, per package, kept in /var/lib/glyphex/crashes.tsv
 * across restarts). A clean exit resets the count. Home managers use it to
 * offer "Reset <app>" when an app fails again and again
 * (gx.packages.health / gx.packages.reset).
 */
#ifndef GLYPHEX_CRASH_H
#define GLYPHEX_CRASH_H

#include <stdint.h>
#include <stddef.h>

void crash_record(const char *pkg_id, const char *error);
void crash_clear(const char *pkg_id);
/* Failures in a row (0 = fine); the last error message and when (Unix s). */
int  crash_count(const char *pkg_id, char *last_error, size_t errlen, uint32_t *when);
/* Move the package's data aside (~/.local/share/<id> -> <id>.reset-<time>,
 * same for ~/.config; ~/.cache is deleted) and clear its failures. The old
 * data is kept, never deleted. Returns 0 or -errno. */
int  crash_reset_package(const char *pkg_id, char *moved_to, size_t n);

#endif
