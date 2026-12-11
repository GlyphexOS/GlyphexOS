/*
 * GlyphexOS - common kernel definitions.
 */
#ifndef GLYPHEX_KERNEL_H
#define GLYPHEX_KERNEL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <glyphex/io.h>

#define GLYPHEX_NAME     "GlyphexOS"
#define GLYPHEX_VERSION  "0.9.1"
#define GLYPHEX_CODENAME "keystone"

extern const char g_build_info[];        /* set by the Makefile: date + git rev */

/* Set once a fatal error is being handled; drivers then avoid the scheduler
 * (no mutexes, no sleeping) and fall back to polling. */
extern volatile int g_kernel_panicking;

/* FreeRTOS port interrupt nesting counter (portASM.S). */
extern volatile uint32_t ulPortInterruptNesting;

bool sched_running(void);

static inline bool in_irq(void)
{
    return ulPortInterruptNesting != 0;
}

/* True when the caller may block (sleep, take a mutex). */
static inline bool can_block(void)
{
    return sched_running() && !in_irq() && !g_kernel_panicking;
}

static inline uint32_t irq_save(void)
{
    uint32_t flags;
    __asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(flags) :: "memory");
    return flags;
}

static inline void irq_restore(uint32_t flags)
{
    if (!(flags & 0x80))
        __asm__ volatile("cpsie i" ::: "memory");
}

void panic(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void kernel_assert_failed(const char *file, int line, const char *expr) __attribute__((noreturn));

#define KASSERT(x) do { if (!(x)) kernel_assert_failed(__FILE__, __LINE__, #x); } while (0)

/* Optional mutex helpers that degrade to no-ops before the scheduler runs or
 * during a panic. Implemented in kernel/core/sync.c. */
typedef struct kmutex {
    void *handle;            /* FreeRTOS recursive mutex */
} kmutex_t;

void kmutex_init(kmutex_t *m);
void kmutex_lock(kmutex_t *m);
bool kmutex_trylock(kmutex_t *m);
void kmutex_unlock(kmutex_t *m);
bool kmutex_held_by_me(kmutex_t *m);

#endif
