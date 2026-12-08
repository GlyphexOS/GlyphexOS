/*
 * GlyphexOS - memory-mapped register access and barriers.
 */
#ifndef GLYPHEX_IO_H
#define GLYPHEX_IO_H

#include <stdint.h>

#define dsb()  __asm__ volatile("dsb" ::: "memory")
#define dmb()  __asm__ volatile("dmb" ::: "memory")
#define isb()  __asm__ volatile("isb" ::: "memory")
#define wfi()  __asm__ volatile("wfi" ::: "memory")

static inline uint32_t readl(uintptr_t addr)
{
    uint32_t v = *(volatile uint32_t *)addr;
    __asm__ volatile("" ::: "memory");
    return v;
}

/* The DSB makes prior normal-memory writes (DMA buffers) visible before the
 * device sees the register write. */
static inline void writel(uint32_t val, uintptr_t addr)
{
    dsb();
    *(volatile uint32_t *)addr = val;
}

static inline uint16_t readw(uintptr_t addr)
{
    uint16_t v = *(volatile uint16_t *)addr;
    __asm__ volatile("" ::: "memory");
    return v;
}

static inline void writew(uint16_t val, uintptr_t addr)
{
    dsb();
    *(volatile uint16_t *)addr = val;
}

static inline uint8_t readb(uintptr_t addr)
{
    uint8_t v = *(volatile uint8_t *)addr;
    __asm__ volatile("" ::: "memory");
    return v;
}

static inline void writeb(uint8_t val, uintptr_t addr)
{
    dsb();
    *(volatile uint8_t *)addr = val;
}

static inline void setbits32(uintptr_t addr, uint32_t bits)   { writel(readl(addr) | bits, addr); }
static inline void clrbits32(uintptr_t addr, uint32_t bits)   { writel(readl(addr) & ~bits, addr); }
static inline void clrsetbits32(uintptr_t addr, uint32_t clr, uint32_t set)
{
    writel((readl(addr) & ~clr) | set, addr);
}

#define BIT(n)            (1u << (n))
#define GENMASK(h, l)     (((~0u) << (l)) & (~0u >> (31 - (h))))
#define ARRAY_SIZE(a)     (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(x, a)    (((x) + ((a) - 1)) & ~((a) - 1))
#define ALIGN_DOWN(x, a)  ((x) & ~((a) - 1))
#define MIN(a, b)         ((a) < (b) ? (a) : (b))
#define MAX(a, b)         ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi)  ((v) < (lo) ? (lo) : ((v) > (hi) ? (hi) : (v)))

#endif
