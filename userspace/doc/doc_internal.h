/*
 * GlyphexOS - shared helpers of the document engines (userspace/doc).
 */
#ifndef GLYPHEX_DOC_INTERNAL_H
#define GLYPHEX_DOC_INTERNAL_H

#include <glyphex/doc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- a small, forgiving XML / HTML pull parser ---- */
enum { X_END = 0, X_OPEN, X_CLOSE, X_SELF, X_TEXT };

struct xml { const char *p, *end; };
struct xnode {
    int type;
    const char *name;  size_t nlen;     /* tag name (with prefix) */
    const char *attrs; size_t alen;     /* raw attribute text */
    const char *text;  size_t tlen;     /* X_TEXT: raw text (entities not decoded) */
};

void xml_init(struct xml *x, const char *s, size_t len);
int  xml_next(struct xml *x, struct xnode *n);
/* Local-name match (ignores "dc:" style prefixes), case-insensitive. */
bool xml_is(const struct xnode *n, const char *local);
/* Attribute by local name, entity-decoded into out. */
bool xml_attr(const struct xnode *n, const char *local, char *out, size_t outn);
/* Text until the matching close tag of the element just opened (decoded,
 * tags inside are skipped). Advances the parser past the close tag. */
size_t xml_inner_text(struct xml *x, const struct xnode *open, char *out, size_t outn);
/* Skip to after the matching close tag. */
void xml_skip(struct xml *x, const struct xnode *open);

/* Decode one entity at s ('&...;'); returns the code point and advances *s,
 * or 0 if it is not an entity (then *s is unchanged). */
uint32_t xml_entity(const char **s, const char *end);
void put_utf8(char **o, char *end, uint32_t c);

/* Growable string buffer. */
struct sbuf { char *s; size_t len, cap; bool oom; };
void sb_add(struct sbuf *b, const char *s, size_t n);
void sb_adds(struct sbuf *b, const char *s);
void sb_addc(struct sbuf *b, char c);
void sb_printf(struct sbuf *b, const char *fmt, ...);
/* Text with <, >, & escaped. */
void sb_esc(struct sbuf *b, const char *s, size_t n);
char *sb_finish(struct sbuf *b, size_t *len);    /* NUL-terminated, caller frees */

/* Images: is this entry name an image we can decode? */
bool doc_is_image_name(const char *name);

/* Read a whole file (NUL-terminated). */
void *doc_read_file(const char *path, size_t *len, size_t max);

/* Convert legacy 8-bit text (CP1252) to UTF-8 if it is not valid UTF-8. */
char *doc_to_utf8(const char *s, size_t n, size_t *outlen);

#endif
