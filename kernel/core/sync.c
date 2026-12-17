/*
 * GlyphexOS - scheduler glue: tick timer (EPIT1), mutex helpers, idle/tick
 * hooks and newlib malloc locking.
 */
#define LOG_TAG "sched"
#include <glyphex/soc.h>
#include <glyphex/kernel.h>
#include <glyphex/arch.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/time.h>
#include <glyphex/klog.h>

#include <reent.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

/* ---- Tick: GPT output compare 1 ----
 * The GPT free-runs at 1 MHz from the 24 MHz crystal (kernel/core/time.c)
 * and also provides uptime, so the tick shares the one reliable time base. */

#define GPT_SR   0x08
#define GPT_IR   0x0C
#define GPT_OCR1 0x10
#define GPT_CNT  0x24
#define TICK_US  (1000000u / configTICK_RATE_HZ)
#define TICK_MARGIN_US 10

extern void FreeRTOS_Tick_Handler(void);

static void tick_isr(void *arg)
{
    (void)arg;
    FreeRTOS_Tick_Handler();
}

/* Fallback tick: Cortex-A9 private timer (PPI 29), used when the GPT does
 * not count (time_source() == TS_GLOBAL). */
#define PT_LOAD 0x600
#define PT_CTRL 0x608
#define PT_ISR  0x60C
#define IRQ_PRIVATE_TIMER 29

void vConfigureTickInterrupt(void)
{
    if (time_source() != TS_GPT) {
        uint32_t periph = ccm_arm_hz() / 2;
        if (periph < 1000000) periph = 396000000;
        writel(0, SCU_BASE + PT_CTRL);
        writel(periph / configTICK_RATE_HZ - 1, SCU_BASE + PT_LOAD);
        writel(1, SCU_BASE + PT_ISR);
        irq_register(IRQ_PRIVATE_TIMER, tick_isr, NULL, IRQ_PRIO_TICK);
        irq_enable(IRQ_PRIVATE_TIMER);
        writel(0x7, SCU_BASE + PT_CTRL);                /* enable, auto-reload, IRQ */
        return;
    }
    writel(1, GPT_BASE + GPT_SR);
    writel(readl(GPT_BASE + GPT_CNT) + TICK_US, GPT_BASE + GPT_OCR1);
    irq_register(IRQ_GPT, tick_isr, NULL, IRQ_PRIO_TICK);
    irq_enable(IRQ_GPT);
    writel(1, GPT_BASE + GPT_IR);                       /* OF1IE */
}

/* After sleep the counter may have gone on, stood still or started again:
 * make sure the next tick is near. Interrupts off. Returns how far it was off
 * in us, 0: fine (kernel/arch/suspend.c). */
int32_t tick_check(void)
{
    if (time_source() != TS_GPT || (readl(GPT_BASE + GPT_SR) & 1)) return 0;
    uint32_t left = readl(GPT_BASE + GPT_OCR1) - readl(GPT_BASE + GPT_CNT);
    if (left != 0 && left <= TICK_US) return 0;
    writel(readl(GPT_BASE + GPT_CNT) + TICK_US, GPT_BASE + GPT_OCR1);
    writel(1, GPT_BASE + GPT_IR);
    return left ? (int32_t)left : 1;
}

void vClearTickInterrupt(void)
{
    if (time_source() != TS_GPT) {
        writel(1, SCU_BASE + PT_ISR);
        return;
    }
    /* The compare is "equal", not "past": when the counter slips by before the
     * new value is in place, the next match is 2^32 us (71 minutes) away and
     * everything stands still until then. So: take the flag back first (a
     * match right after the write must not be wiped), never aim at the next
     * few microseconds, and look again after writing. */
    writel(1, GPT_BASE + GPT_SR);
    uint32_t next = readl(GPT_BASE + GPT_OCR1) + TICK_US;
    for (;;) {
        uint32_t now = readl(GPT_BASE + GPT_CNT);
        if ((int32_t)(next - now) < TICK_MARGIN_US) next = now + TICK_US;      /* fell behind: resync */
        writel(next, GPT_BASE + GPT_OCR1);
        if ((int32_t)(next - readl(GPT_BASE + GPT_CNT)) > 0 || (readl(GPT_BASE + GPT_SR) & 1)) return;
    }
}

bool sched_running(void)
{
    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

/* ---- Hooks ---- */

static void (*idle_hook_fn)(void);
static void (*tick_hook_fn)(void);

void sched_set_idle_hook(void (*fn)(void)) { idle_hook_fn = fn; }
void sched_set_tick_hook(void (*fn)(void)) { tick_hook_fn = fn; }

void vApplicationIdleHook(void)
{
    if (idle_hook_fn)
        idle_hook_fn();
    wfi();
}

void vApplicationTickHook(void)
{
    (void)uptime_us();              /* keeps the 64-bit GPT extension current */
    static unsigned wd;
    if (++wd >= configTICK_RATE_HZ) {   /* the deep-sleep guard leaves WDOG1 on */
        wd = 0;
        wdog_service();
    }
    if (tick_hook_fn)
        tick_hook_fn();
}

/* ---- Mutex helpers ---- */

void kmutex_init(kmutex_t *m)
{
    m->handle = NULL;
}

static SemaphoreHandle_t kmutex_get(kmutex_t *m)
{
    if (!m->handle) {
        /* Created lazily on first use. Allocate outside the IRQ-off window
         * (malloc takes the scheduler lock), then publish atomically. */
        SemaphoreHandle_t h = xSemaphoreCreateRecursiveMutex();
        configASSERT(h);
        uint32_t f = irq_save();
        if (!m->handle) {
            m->handle = h;
            h = NULL;
        }
        irq_restore(f);
        if (h)
            vSemaphoreDelete(h);
    }
    return (SemaphoreHandle_t)m->handle;
}

void kmutex_lock(kmutex_t *m)
{
    if (!can_block())
        return;
    xSemaphoreTakeRecursive(kmutex_get(m), portMAX_DELAY);
}

bool kmutex_trylock(kmutex_t *m)
{
    if (!can_block())
        return true;
    return xSemaphoreTakeRecursive(kmutex_get(m), 0) == pdTRUE;
}

void kmutex_unlock(kmutex_t *m)
{
    if (!can_block())
        return;
    xSemaphoreGiveRecursive(kmutex_get(m));
}

bool kmutex_held_by_me(kmutex_t *m)
{
    if (!can_block() || !m->handle)
        return false;
    return xSemaphoreGetMutexHolder((SemaphoreHandle_t)m->handle) == xTaskGetCurrentTaskHandle();
}

/* ---- newlib malloc lock ---- */

/* Note: while the lock is held the scheduler state reads "suspended", so
 * test for "started" rather than "running" or the unlock would be skipped. */
static inline bool sched_started(void)
{
    return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED;
}

void __malloc_lock(struct _reent *r)
{
    (void)r;
    if (sched_started() && !in_irq())
        vTaskSuspendAll();
}

void __malloc_unlock(struct _reent *r)
{
    (void)r;
    if (sched_started() && !in_irq())
        (void)xTaskResumeAll();
}
