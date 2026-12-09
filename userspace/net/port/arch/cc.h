/* GlyphexOS - lwIP compiler/platform glue */
#ifndef GLYPHEX_LWIP_CC_H
#define GLYPHEX_LWIP_CC_H

#include <stdint.h>
#include <stdlib.h>
#include <sys/time.h>

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif
#define LWIP_NO_INTTYPES_H 0
#define LWIP_RAND_DEFINED

void gx_lwip_diag(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void gx_lwip_assert(const char *msg, int line, const char *file) __attribute__((noreturn));
#define LWIP_PLATFORM_DIAG(x)   do { gx_lwip_diag x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) gx_lwip_assert((x), __LINE__, __FILE__)

#endif
