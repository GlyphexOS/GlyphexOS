/* Host-test stub of <glyphex/kernel.h>. */
#ifndef GLYPHEX_KERNEL_H
#define GLYPHEX_KERNEL_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
typedef struct kmutex { void *handle; } kmutex_t;
static inline void kmutex_init(kmutex_t *m) { (void)m; }
static inline void kmutex_lock(kmutex_t *m) { (void)m; }
static inline bool kmutex_trylock(kmutex_t *m) { (void)m; return true; }
static inline void kmutex_unlock(kmutex_t *m) { (void)m; }
static inline bool can_block(void) { return false; }
static inline bool in_irq(void) { return false; }
#include <glyphex/io.h>
#define GLYPHEX_NAME "GlyphexOS"
#define GLYPHEX_VERSION "0.1.2"
#define GLYPHEX_CODENAME "bring-up"
static inline uint32_t irq_save(void) { return 0; }
static inline void irq_restore(uint32_t f) { (void)f; }
#define KASSERT(x) do { if (!(x)) { fprintf(stderr, "assert %s\n", #x); abort(); } } while (0)
#endif
