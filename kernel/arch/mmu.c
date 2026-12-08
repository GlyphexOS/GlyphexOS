/*
 * GlyphexOS - ARMv7-A MMU and cache setup (short-descriptor 1 MB sections).
 *
 *   0x00000000-0x000FFFFF  unmapped (catches NULL pointer accesses)
 *   0x00100000-0x7FFFFFFF  device memory (peripherals, OCRAM), execute-never
 *   0x80000000-0x9BFFFFFF  normal memory, write-back write-allocate
 *   0x9C000000-0x9FFFFFFF  normal memory, non-cacheable (DMA buffers)
 *   0xA0000000-0xFFFFFFFF  unmapped
 */
#define LOG_TAG "mmu"
#include <glyphex/arch.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>

#define SECT        0x2u
#define SECT_B      (1u << 2)
#define SECT_C      (1u << 3)
#define SECT_XN     (1u << 4)
#define SECT_AP_RW  (3u << 10)
#define SECT_TEX(x) ((uint32_t)(x) << 12)
#define SECT_S      (1u << 16)

#define ATTR_DEVICE      (SECT_B | SECT_XN)                  /* shareable device */
#define ATTR_NORMAL_WBWA (SECT_TEX(1) | SECT_C | SECT_B)
#define ATTR_NORMAL_NC   (SECT_TEX(1) | SECT_XN)

static uint32_t l1_table[4096] __attribute__((aligned(16384)));

static uint32_t dcache_line = 32;

void dcache_invalidate_all(void)
{
    uint32_t clidr;
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 1" : "=r"(clidr));
    uint32_t loc = (clidr >> 24) & 7;
    for (uint32_t level = 0; level < loc; level++) {
        uint32_t ctype = (clidr >> (level * 3)) & 7;
        if (ctype < 2)
            continue;                                   /* no data cache */
        __asm__ volatile("mcr p15, 2, %0, c0, c0, 0" :: "r"(level << 1));
        isb();
        uint32_t ccsidr;
        __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(ccsidr));
        uint32_t line_shift = (ccsidr & 7) + 4;
        uint32_t ways = ((ccsidr >> 3) & 0x3FF) + 1;
        uint32_t sets = ((ccsidr >> 13) & 0x7FFF) + 1;
        uint32_t way_shift = __builtin_clz(ways - 1);
        for (uint32_t w = 0; w < ways; w++)
            for (uint32_t s = 0; s < sets; s++) {
                uint32_t v = (level << 1) | (s << line_shift) | (ways > 1 ? (w << way_shift) : 0);
                __asm__ volatile("mcr p15, 0, %0, c7, c6, 2" :: "r"(v));   /* DCISW */
            }
    }
    dsb();
    isb();
}

void dcache_clean_invalidate_all(void)
{
    uint32_t clidr;
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 1" : "=r"(clidr));
    uint32_t loc = (clidr >> 24) & 7;
    for (uint32_t level = 0; level < loc; level++) {
        uint32_t ctype = (clidr >> (level * 3)) & 7;
        if (ctype < 2)
            continue;
        __asm__ volatile("mcr p15, 2, %0, c0, c0, 0" :: "r"(level << 1));
        isb();
        uint32_t ccsidr;
        __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(ccsidr));
        uint32_t line_shift = (ccsidr & 7) + 4;
        uint32_t ways = ((ccsidr >> 3) & 0x3FF) + 1;
        uint32_t sets = ((ccsidr >> 13) & 0x7FFF) + 1;
        uint32_t way_shift = __builtin_clz(ways - 1);
        for (uint32_t w = 0; w < ways; w++)
            for (uint32_t s = 0; s < sets; s++) {
                uint32_t v = (level << 1) | (s << line_shift) | (ways > 1 ? (w << way_shift) : 0);
                __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(v));  /* DCCISW */
            }
    }
    dsb();
    isb();
}

void dcache_clean_range(const void *start, size_t len)
{
    uintptr_t a = ALIGN_DOWN((uintptr_t)start, dcache_line);
    uintptr_t end = (uintptr_t)start + len;
    for (; a < end; a += dcache_line)
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a));      /* DCCMVAC */
    dsb();
}

void dcache_invalidate_range(void *start, size_t len)
{
    uintptr_t a = ALIGN_DOWN((uintptr_t)start, dcache_line);
    uintptr_t end = (uintptr_t)start + len;
    for (; a < end; a += dcache_line)
        __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(a));       /* DCIMVAC */
    dsb();
}

void dcache_flush_range(const void *start, size_t len)
{
    uintptr_t a = ALIGN_DOWN((uintptr_t)start, dcache_line);
    uintptr_t end = (uintptr_t)start + len;
    for (; a < end; a += dcache_line)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a));      /* DCCIMVAC */
    dsb();
}

void icache_invalidate_all(void)
{
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0));           /* ICIALLU */
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 6" :: "r"(0));           /* BPIALL */
    dsb();
    isb();
}

/* The PL310 outer cache must be off: our cache maintenance only covers L1.
 * U-Boot normally disables it before "bootz"; make sure. */
static uint32_t l2_was_enabled;

static void l2_disable(void)
{
    uint32_t ctrl = readl(PL310_BASE + 0x100);
    l2_was_enabled = ctrl & 1;
    if (!l2_was_enabled)
        return;
    uint32_t aux = readl(PL310_BASE + 0x104);
    uint32_t ways = (aux & (1u << 16)) ? 0xFFFF : 0xFF;
    writel(ways, PL310_BASE + 0x7FC);                      /* clean+invalidate by way */
    for (int i = 0; i < 10000000 && (readl(PL310_BASE + 0x7FC) & ways); i++)
        ;
    writel(0, PL310_BASE + 0x730);                         /* cache sync */
    writel(0, PL310_BASE + 0x100);
    dsb();
}

static void map_section(uint32_t va_mb, uint32_t attrs)
{
    l1_table[va_mb] = (va_mb << 20) | SECT | SECT_AP_RW | attrs;
}

void mmu_init(void)
{
    for (uint32_t mb = 0; mb < 4096; mb++) {
        uint32_t base = mb << 20;
        if (mb == 0)
            l1_table[mb] = 0;
        else if (base < DRAM_BASE)
            map_section(mb, ATTR_DEVICE);
        else if (base < DMA_REGION_BASE)
            map_section(mb, ATTR_NORMAL_WBWA);
        else if (base < DRAM_BASE + DRAM_SIZE)
            map_section(mb, ATTR_NORMAL_NC);
        else
            l1_table[mb] = 0;
    }

    uint32_t ctr;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));
    dcache_line = 4u << ((ctr >> 16) & 0xF);

    l2_disable();
    dcache_invalidate_all();
    icache_invalidate_all();

    /* Domain 0 = client; TTBCR = 0 (TTBR0 only); TTBR0 walks are inner
     * write-back write-allocate cacheable (IRGN = 01: bit 6), outer WBWA. */
    __asm__ volatile("mcr p15, 0, %0, c3, c0, 0" :: "r"(0x55555555u));
    __asm__ volatile("mcr p15, 0, %0, c2, c0, 2" :: "r"(0));
    __asm__ volatile("mcr p15, 0, %0, c2, c0, 0" :: "r"((uint32_t)l1_table | (1u << 6) | (1u << 3)));
    __asm__ volatile("mcr p15, 0, %0, c8, c7, 0" :: "r"(0));          /* TLBIALL */
    dsb();
    isb();

    uint32_t sctlr;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    sctlr |= (1u << 0) | (1u << 2) | (1u << 11) | (1u << 12);         /* M, C, Z, I */
    sctlr &= ~((1u << 1) | (1u << 13) | (1u << 28) | (1u << 29));     /* A, V, TRE, AFE */
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" :: "r"(sctlr));
    isb();
}

void mmu_log_summary(void)
{
    uint32_t midr, sctlr, actlr, ctr, clidr, mpidr;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(midr));
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(mpidr));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(actlr));
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));
    __asm__ volatile("mrc p15, 1, %0, c0, c0, 1" : "=r"(clidr));
    LOGI("CPU MIDR=0x%08lx (Cortex-A9 r%lup%lu) MPIDR=0x%08lx",
         (unsigned long)midr, (unsigned long)((midr >> 20) & 0xF),
         (unsigned long)(midr & 0xF), (unsigned long)mpidr);
    LOGI("SCTLR=0x%08lx ACTLR=0x%08lx CTR=0x%08lx CLIDR=0x%08lx, D-line %lu bytes",
         (unsigned long)sctlr, (unsigned long)actlr, (unsigned long)ctr,
         (unsigned long)clidr, (unsigned long)dcache_line);
    LOGI("MMU on, L1 I/D caches on, L2 (PL310) %s (was %s at entry)",
         (readl(PL310_BASE + 0x100) & 1) ? "on" : "off",
         l2_was_enabled ? "on" : "off");
}
