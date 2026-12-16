/*
 * GlyphexOS - CPU architecture support (Cortex-A9).
 */
#ifndef GLYPHEX_ARCH_H
#define GLYPHEX_ARCH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

void mmu_init(void);
void mmu_log_summary(void);

void dcache_invalidate_all(void);
void dcache_clean_invalidate_all(void);
void dcache_clean_range(const void *start, size_t len);       /* CPU -> device */
void dcache_invalidate_range(void *start, size_t len);        /* device -> CPU */
void dcache_flush_range(const void *start, size_t len);       /* clean + invalidate */
void icache_invalidate_all(void);

/* Fault frame filled by boot/vectors.S. */
struct fault_frame {
    uint32_t r[13];
    uint32_t sp, lr, pc, cpsr, type;
};
extern struct fault_frame g_fault_frame;
void fault_handler(void);

/* Interrupts (GIC). */
typedef void (*irq_handler_t)(void *arg);

#define IRQ_PRIO_DEFAULT  24        /* may call FreeRTOS ...FromISR() APIs */
#define IRQ_PRIO_TICK     30        /* lowest usable */

void gic_init(void);
int  irq_register(unsigned irq, irq_handler_t fn, void *arg, unsigned prio);
void irq_enable(unsigned irq);
void irq_disable(unsigned irq);
void irq_set_edge(unsigned irq, bool edge);
uint32_t irq_count(unsigned irq);
unsigned gic_num_irqs(void);
void gic_log_summary(void);
struct gic_state {                  /* lost with the ARM core's power in deep sleep */
    uint32_t enable[8], prio[64], target[64], cfg[16];
    uint32_t pmr, bpr, cctlr, dctlr;
};
void gic_save(struct gic_state *g);
void gic_restore(const struct gic_state *g);

/* Uncached DMA memory (bump allocator over 0x9C000000-0x9FFFFFFF). */
void *dma_alloc(size_t size, size_t align);
size_t dma_used(void);

#endif
