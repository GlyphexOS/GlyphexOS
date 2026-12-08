/* gxsim: host version of <glyphex/kernel.h> (no ARM assembly, no RTOS). */
#ifndef GLYPHEX_KERNEL_H
#define GLYPHEX_KERNEL_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <glyphex/io.h>

#define GLYPHEX_NAME     "GlyphexOS"
#define GLYPHEX_VERSION  "0.2.0"
#define GLYPHEX_CODENAME "atrium"

extern const char g_build_info[];
extern volatile int g_kernel_panicking;
bool sched_running(void);
static inline bool in_irq(void) { return false; }
static inline bool can_block(void) { return false; }
static inline uint32_t irq_save(void) { return 0; }
static inline void irq_restore(uint32_t f) { (void)f; }
void panic(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
#define KASSERT(x) do { if (!(x)) panic("assert %s", #x); } while (0)
typedef struct kmutex { void *handle; } kmutex_t;
void kmutex_init(kmutex_t *m);
void kmutex_lock(kmutex_t *m);
bool kmutex_trylock(kmutex_t *m);
void kmutex_unlock(kmutex_t *m);
bool kmutex_held_by_me(kmutex_t *m);
#endif
