/*
 * GlyphexOS - small, allocation-free printf used by the kernel log.
 * Safe in interrupt and fault context. Supports %d %i %u %x %X %o %p %s %c %%
 * with flags '-', '0', ' ', '+', width, precision (for %s), and the length
 * modifiers h, hh, l, ll, z, j.
 */
#ifndef GLYPHEX_KPRINTF_H
#define GLYPHEX_KPRINTF_H

#include <stdarg.h>
#include <stddef.h>

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#endif
