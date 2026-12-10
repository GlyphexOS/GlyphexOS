/*
 * GlyphexOS - file managers and "open with" (userspace/system/handlers.c,
 * docs/sdk/files.md). Lua: gx.files.
 */
#ifndef GLYPHEX_HANDLERS_H
#define GLYPHEX_HANDLERS_H

#include <stdbool.h>
#include <stddef.h>

struct package;
struct handler { const struct package *pkg; bool is_default, reader; };

void handlers_ext(const char *path, char *ext, size_t n);         /* "json" (lowercase, no dot) */
const char *handlers_file_manager(void);                         /* package id or NULL */
const char *handlers_default(const char *ext);                   /* "always open with" choice or NULL */
void handlers_set_default(const char *ext, const char *app);     /* NULL / "" = forget */
int  handlers_list(const char *path, struct handler *out, int max);
const char *handlers_resolve(const char *path, bool *via_reading);
int  handlers_open(const char *path, const char *app, char *err, size_t errlen);
int  handlers_pick(const char *options, char *err, size_t errlen);
void handlers_picked(const char *paths);                          /* "\n"-separated */
const char *handlers_pick_result(bool *done);

#endif
