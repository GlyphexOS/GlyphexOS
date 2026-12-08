/*
 * GlyphexOS - i.MX6 GPIO driver with interrupt support.
 */
#define LOG_TAG "gpio"
#include <glyphex/gpio.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/arch.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>

#define GPIO_DR       0x00
#define GPIO_GDIR     0x04
#define GPIO_PSR      0x08
#define GPIO_ICR1     0x0C
#define GPIO_ICR2     0x10
#define GPIO_IMR      0x14
#define GPIO_ISR      0x18
#define GPIO_EDGE_SEL 0x1C

struct gpio_irq_slot {
    gpio_irq_fn fn;
    void       *arg;
};

static struct gpio_irq_slot irq_slots[7][32];

static inline uintptr_t gbase(unsigned g) { return GPIO_BASE(GPIO_BANK(g)); }

void gpio_direction_output(unsigned g, int value)
{
    gpio_set(g, value);
    setbits32(gbase(g) + GPIO_GDIR, BIT(GPIO_PIN(g)));
}

void gpio_direction_input(unsigned g)
{
    clrbits32(gbase(g) + GPIO_GDIR, BIT(GPIO_PIN(g)));
}

void gpio_set(unsigned g, int value)
{
    uint32_t f = irq_save();
    if (value) setbits32(gbase(g) + GPIO_DR, BIT(GPIO_PIN(g)));
    else       clrbits32(gbase(g) + GPIO_DR, BIT(GPIO_PIN(g)));
    irq_restore(f);
}

int gpio_get(unsigned g)
{
    return (readl(gbase(g) + GPIO_PSR) >> GPIO_PIN(g)) & 1;
}

bool gpio_is_output(unsigned g)
{
    return (readl(gbase(g) + GPIO_GDIR) >> GPIO_PIN(g)) & 1;
}

static void gpio_bank_isr(void *arg)
{
    unsigned bank = (unsigned)(uintptr_t)arg >> 1;
    bool high = (uintptr_t)arg & 1;
    uintptr_t b = GPIO_BASE(bank);
    uint32_t pending = readl(b + GPIO_ISR) & readl(b + GPIO_IMR);
    pending &= high ? 0xFFFF0000u : 0x0000FFFFu;
    while (pending) {
        unsigned pin = 31 - __builtin_clz(pending);
        pending &= ~BIT(pin);
        writel(BIT(pin), b + GPIO_ISR);                 /* w1c before handling */
        struct gpio_irq_slot *s = &irq_slots[bank][pin];
        if (s->fn)
            s->fn(GPIO(bank, pin), s->arg);
    }
}

void gpio_init(void)
{
    for (unsigned bank = 1; bank <= 6; bank++) {
        writel(0, GPIO_BASE(bank) + GPIO_IMR);
        writel(0xFFFFFFFFu, GPIO_BASE(bank) + GPIO_ISR);
        irq_register(IRQ_GPIO_LO(bank), gpio_bank_isr, (void *)(uintptr_t)(bank << 1), IRQ_PRIO_DEFAULT);
        irq_register(IRQ_GPIO_HI(bank), gpio_bank_isr, (void *)(uintptr_t)((bank << 1) | 1), IRQ_PRIO_DEFAULT);
        irq_enable(IRQ_GPIO_LO(bank));
        irq_enable(IRQ_GPIO_HI(bank));
    }
}

int gpio_irq_request(unsigned g, enum gpio_irq_type type, gpio_irq_fn fn, void *arg)
{
    unsigned bank = GPIO_BANK(g), pin = GPIO_PIN(g);
    if (bank < 1 || bank > 6)
        return -1;
    uintptr_t b = GPIO_BASE(bank);
    uint32_t f = irq_save();
    irq_slots[bank][pin].fn = fn;
    irq_slots[bank][pin].arg = arg;
    clrbits32(b + GPIO_GDIR, BIT(pin));
    if (type == GPIO_IRQ_BOTH) {
        setbits32(b + GPIO_EDGE_SEL, BIT(pin));
    } else {
        clrbits32(b + GPIO_EDGE_SEL, BIT(pin));
        uintptr_t icr = b + (pin < 16 ? GPIO_ICR1 : GPIO_ICR2);
        unsigned sh = (pin % 16) * 2;
        clrsetbits32(icr, 3u << sh, (uint32_t)type << sh);
    }
    writel(BIT(pin), b + GPIO_ISR);
    irq_restore(f);
    return 0;
}

void gpio_irq_enable(unsigned g, bool on)
{
    uintptr_t b = gbase(g);
    if (on) {
        writel(BIT(GPIO_PIN(g)), b + GPIO_ISR);
        setbits32(b + GPIO_IMR, BIT(GPIO_PIN(g)));
    } else {
        clrbits32(b + GPIO_IMR, BIT(GPIO_PIN(g)));
    }
}
