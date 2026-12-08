/*
 * GlyphexOS - read-only ZIP archives (stored and deflated entries).
 * Used for app packages (.gxa) and EPUB books.
 */
#ifndef GLYPHEX_ZIP_H
#define GLYPHEX_ZIP_H

#include <stddef.h>
#include <stdint.h>

struct zip;

struct zip *zip_open(const char *path, char *err, size_t errlen);
void        zip_close(struct zip *z);
int         zip_count(const struct zip *z);
const char *zip_name(const struct zip *z, int index);
uint32_t    zip_size(const struct zip *z, int index);          /* uncompressed */
int         zip_find(const struct zip *z, const char *name);   /* exact match, -1 if absent */
/* Whole entry, malloc'd, with an extra NUL byte after the data. */
void       *zip_read(struct zip *z, int index, size_t *len);
void       *zip_read_name(struct zip *z, const char *name, size_t *len);

#endif
