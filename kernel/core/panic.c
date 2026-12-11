/*
 * GlyphexOS - panic, assertions, CPU faults and FreeRTOS failure hooks.
 */
#define LOG_TAG "panic"
#include <glyphex/native.h>
#include <glyphex/panic.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/arch.h>
#include <glyphex/time.h>
#include <glyphex/imx6sll.h>

#include <stdarg.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

volatile int g_kernel_panicking;
struct fault_frame g_fault_frame;

static struct panic_hooks hooks;

void panic_set_hooks(const struct panic_hooks *h)
{
    hooks = *h;
}

static const char *task_name(void)
{
    if (!sched_running())
        return "(no scheduler)";
    TaskHandle_t t = xTaskGetCurrentTaskHandle();
    return t ? pcTaskGetName(t) : "?";
}

void panic_finish(const char *reason)
{
    __asm__ volatile("cpsid if" ::: "memory");
    g_kernel_panicking = 1;

    LOGE("==== KERNEL PANIC: %s ====", reason);
    LOGE("task: %s, uptime %lu ms", task_name(), (unsigned long)uptime_ms());

    if (hooks.persist_log)
        hooks.persist_log(reason);
    if (hooks.show_message)
        hooks.show_message(reason);

    /* A panic restarts the device after 15 s (the report is on the card), so
     * the reader is usable again without the user knowing to hold the power
     * button, and the boot menu (logs over USB or FTP) is always reachable.
     * The hook decides (userspace/panic_hooks.c): crashes in a row while
     * starting lead to safe mode, and only when even that crashes does the
     * reader halt instead of looping. */
    bool restart = hooks.restart && (hooks.may_restart ? hooks.may_restart() : uptime_ms() > 60000);
    if (restart)
        LOGE("restarting in 15 s (press the power button to power off instead)");
    else
        LOGE("halted. Press the power button to power off.");
    /* Wait for a power button press, or power off after 10 minutes to save
     * the battery. The screen keeps the panic message (E-Ink). */
    uint64_t t0 = uptime_us();
    bool was_pressed = hooks.power_button_pressed ? hooks.power_button_pressed() : false;
    for (;;) {
        if (hooks.power_button_pressed) {
            bool p = hooks.power_button_pressed();
            if (p && !was_pressed)
                break;
            was_pressed = p;
        }
        if (uptime_us() - t0 > 10ull * 60 * 1000000)
            break;
        if (restart && uptime_us() - t0 > 15ull * 1000000)
            hooks.restart();
        mdelay(20);
    }
    if (hooks.power_off)
        hooks.power_off();
    for (;;)
        wfi();
}

void panic(const char *fmt, ...)
{
    char reason[200];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(reason, sizeof(reason), fmt, ap);
    va_end(ap);
    panic_finish(reason);
}

void kernel_assert_failed(const char *file, int line, const char *expr)
{
    panic("assertion failed: %s at %s:%d", expr, file, line);
}

static const char *fault_name(uint32_t t)
{
    switch (t) {
    case 1:  return "undefined instruction";
    case 2:  return "prefetch abort";
    case 3:  return "data abort";
    case 4:  return "unexpected FIQ";
    default: return "unknown exception";
    }
}

static bool addr_in_ram(uint32_t a)
{
    return a >= DRAM_BASE && a < DRAM_BASE + DRAM_SIZE - 64;
}

void fault_handler(void)
{
    struct fault_frame *f = &g_fault_frame;
    g_kernel_panicking = 1;

    uint32_t dfsr, dfar, ifsr, ifar;
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(dfsr));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(dfar));
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(ifsr));
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(ifar));

    LOGE("CPU exception: %s at pc=0x%08lx (cpsr=0x%08lx, %s state)", fault_name(f->type),
         (unsigned long)f->pc, (unsigned long)f->cpsr, (f->cpsr & 0x20) ? "Thumb" : "ARM");
    if (f->type == 3)
        LOGE("  DFSR=0x%08lx DFAR=0x%08lx (%s access)", (unsigned long)dfsr,
             (unsigned long)dfar, (dfsr & (1u << 11)) ? "write" : "read");
    if (f->type == 2)
        LOGE("  IFSR=0x%08lx IFAR=0x%08lx", (unsigned long)ifsr, (unsigned long)ifar);
    for (int i = 0; i < 13; i += 4) {
        if (i + 3 < 13)
            LOGE("  r%-2d=%08lx r%-2d=%08lx r%-2d=%08lx r%-2d=%08lx",
                 i, (unsigned long)f->r[i], i + 1, (unsigned long)f->r[i + 1],
                 i + 2, (unsigned long)f->r[i + 2], i + 3, (unsigned long)f->r[i + 3]);
        else
            LOGE("  r%-2d=%08lx", i, (unsigned long)f->r[i]);
    }
    LOGE("  sp=%08lx lr=%08lx pc=%08lx", (unsigned long)f->sp,
         (unsigned long)f->lr, (unsigned long)f->pc);
    /* inside a package's native library? (userspace/runtime/native.c) */
    uintptr_t off;
    const char *lib = native_owner_of(f->pc, &off);
    if (lib) LOGE("  pc is in native library %s at offset 0x%lx", lib, (unsigned long)off);
    lib = native_owner_of(f->lr, &off);
    if (lib) LOGE("  lr is in native library %s at offset 0x%lx", lib, (unsigned long)off);
    if (addr_in_ram(f->sp)) {
        const uint32_t *s = (const uint32_t *)(f->sp & ~3u);
        for (int i = 0; i < 32 && addr_in_ram((uint32_t)&s[i + 4]); i += 4)
            LOGE("  stack[%02d]: %08lx %08lx %08lx %08lx", i, (unsigned long)s[i],
                 (unsigned long)s[i + 1], (unsigned long)s[i + 2], (unsigned long)s[i + 3]);
    }

    char reason[96];
    ksnprintf(reason, sizeof(reason), "%s at pc=0x%08lx", fault_name(f->type),
              (unsigned long)f->pc);
    panic_finish(reason);
}

/* ---- FreeRTOS hooks ---- */

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    panic("stack overflow in task '%s'", name ? name : "?");
}

void vApplicationMallocFailedHook(void)
{
    panic("out of memory (malloc failed in task '%s')", task_name());
}

void vAssertCalled(const char *file, int line)
{
    kernel_assert_failed(file, line, "configASSERT");
}
