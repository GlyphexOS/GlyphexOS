/*
 * GlyphexOS - ARM GIC (PL390) driver and interrupt dispatch.
 *
 * The FreeRTOS Cortex-A9 port acknowledges the interrupt and calls
 * vApplicationFPUSafeIRQHandler() with the ICCIAR value; it writes ICCEOIR
 * itself afterwards.
 */
#define LOG_TAG "gic"
#include <glyphex/arch.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>

#define GICD_CTLR        0x000
#define GICD_TYPER       0x004
#define GICD_IIDR        0x008
#define GICD_ISENABLER   0x100
#define GICD_ICENABLER   0x180
#define GICD_ICPENDR     0x280
#define GICD_IPRIORITYR  0x400
#define GICD_ITARGETSR   0x800
#define GICD_ICFGR       0xC00

#define GICC_CTLR        0x00
#define GICC_PMR         0x04
#define GICC_BPR         0x08

struct irq_slot {
    irq_handler_t fn;
    void         *arg;
    uint32_t      count;
};

static struct irq_slot slots[GIC_NUM_IRQS];
static unsigned        num_irqs = 32;
static uint32_t        spurious;

void gic_init(void)
{
    writel(0, GICD_BASE + GICD_CTLR);
    num_irqs = 32 * ((readl(GICD_BASE + GICD_TYPER) & 0x1F) + 1);
    if (num_irqs > GIC_NUM_IRQS)
        num_irqs = GIC_NUM_IRQS;

    for (unsigned i = 32; i < num_irqs; i += 32) {
        writel(0xFFFFFFFFu, GICD_BASE + GICD_ICENABLER + i / 8);
        writel(0xFFFFFFFFu, GICD_BASE + GICD_ICPENDR + i / 8);
    }
    for (unsigned i = 32; i < num_irqs; i += 4) {
        uint32_t p = (uint32_t)(IRQ_PRIO_DEFAULT << 3);
        writel(p | p << 8 | p << 16 | p << 24, GICD_BASE + GICD_IPRIORITYR + i);
        writel(0x01010101u, GICD_BASE + GICD_ITARGETSR + i);
    }
    for (unsigned i = 32; i < num_irqs; i += 16)
        writel(0, GICD_BASE + GICD_ICFGR + i / 4);          /* level-sensitive */

    writel(1, GICD_BASE + GICD_CTLR);
    writel(0xFF, GICC_BASE + GICC_PMR);
    writel(0, GICC_BASE + GICC_BPR);                        /* FreeRTOS requires 0 */
    writel(1, GICC_BASE + GICC_CTLR);
}

unsigned gic_num_irqs(void) { return num_irqs; }

/* The distributor and the CPU interface lose their registers when the ARM
 * core is powered off in deep sleep (kernel/arch/suspend.c). */
void gic_save(struct gic_state *g)
{
    for (unsigned i = 0; i < num_irqs / 32; i++) g->enable[i] = readl(GICD_BASE + GICD_ISENABLER + 4 * i);
    for (unsigned i = 0; i < num_irqs / 4; i++) {
        g->prio[i] = readl(GICD_BASE + GICD_IPRIORITYR + 4 * i);
        g->target[i] = readl(GICD_BASE + GICD_ITARGETSR + 4 * i);
    }
    for (unsigned i = 0; i < num_irqs / 16; i++) g->cfg[i] = readl(GICD_BASE + GICD_ICFGR + 4 * i);
    g->pmr = readl(GICC_BASE + GICC_PMR);
    g->bpr = readl(GICC_BASE + GICC_BPR);
    g->cctlr = readl(GICC_BASE + GICC_CTLR);
    g->dctlr = readl(GICD_BASE + GICD_CTLR);
}

void gic_restore(const struct gic_state *g)
{
    writel(0, GICD_BASE + GICD_CTLR);
    for (unsigned i = 0; i < num_irqs / 32; i++) writel(0xFFFFFFFFu, GICD_BASE + GICD_ICENABLER + 4 * i);
    for (unsigned i = 0; i < num_irqs / 4; i++) {
        writel(g->prio[i], GICD_BASE + GICD_IPRIORITYR + 4 * i);
        if (i >= 8) writel(g->target[i], GICD_BASE + GICD_ITARGETSR + 4 * i);    /* 0-31 are read-only */
    }
    for (unsigned i = 1; i < num_irqs / 16; i++) writel(g->cfg[i], GICD_BASE + GICD_ICFGR + 4 * i);
    for (unsigned i = 0; i < num_irqs / 32; i++) writel(g->enable[i], GICD_BASE + GICD_ISENABLER + 4 * i);
    writel(g->dctlr, GICD_BASE + GICD_CTLR);
    writel(g->pmr, GICC_BASE + GICC_PMR);
    writel(g->bpr, GICC_BASE + GICC_BPR);
    writel(g->cctlr, GICC_BASE + GICC_CTLR);
}

int irq_register(unsigned irq, irq_handler_t fn, void *arg, unsigned prio)
{
    if (irq >= num_irqs)
        return -1;
    slots[irq].fn = fn;
    slots[irq].arg = arg;
    writeb((uint8_t)(prio << 3), GICD_BASE + GICD_IPRIORITYR + irq);
    return 0;
}

void irq_enable(unsigned irq)
{
    if (irq < num_irqs)
        writel(1u << (irq % 32), GICD_BASE + GICD_ISENABLER + (irq / 32) * 4);
}

void irq_disable(unsigned irq)
{
    if (irq < num_irqs)
        writel(1u << (irq % 32), GICD_BASE + GICD_ICENABLER + (irq / 32) * 4);
}

void irq_set_edge(unsigned irq, bool edge)
{
    if (irq < 32 || irq >= num_irqs)
        return;
    uintptr_t r = GICD_BASE + GICD_ICFGR + (irq / 16) * 4;
    unsigned sh = (irq % 16) * 2 + 1;
    if (edge) setbits32(r, 1u << sh);
    else      clrbits32(r, 1u << sh);
}

uint32_t irq_count(unsigned irq)
{
    return irq < GIC_NUM_IRQS ? slots[irq].count : 0;
}

void vApplicationFPUSafeIRQHandler(uint32_t iccIAR)
{
    unsigned irq = iccIAR & 0x3FF;
    if (irq >= GIC_NUM_IRQS) {
        spurious++;
        return;
    }
    slots[irq].count++;
    if (slots[irq].fn)
        slots[irq].fn(slots[irq].arg);
    else
        irq_disable(irq);                  /* unexpected: stop it from storming */
}

void gic_log_summary(void)
{
    LOGI("GIC: %u interrupt lines, IIDR=0x%08lx, distributor %08lx, cpu if %08lx",
         num_irqs, (unsigned long)readl(GICD_BASE + GICD_IIDR),
         (unsigned long)GICD_BASE, (unsigned long)GICC_BASE);
}
