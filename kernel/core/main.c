/*
 * GlyphexOS - kernel entry.
 *
 * kmain() runs on the SVC stack with interrupts masked: it brings up the
 * CPU (MMU, caches), the console, time keeping, interrupts and the VFS, then
 * starts the scheduler with the init task (userspace/init.c), which does the
 * rest of the hardware bring-up.
 */
#define LOG_TAG "kernel"
#include <glyphex/kernel.h>
#include <glyphex/arch.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/uart.h>
#include <glyphex/ccm.h>
#include <glyphex/gpio.h>
#include <glyphex/pinmux.h>
#include <glyphex/vfs.h>
#include <glyphex/devfs.h>
#include <glyphex/imx6sll.h>
#include <glyphex/bootinfo.h>
#include <glyphex/earlylog.h>
#include <glyphex/mmc.h>

#include <fcntl.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

/* the image's last 8 bytes (boot/linker.ld .image_tail) */
#define IMAGE_TAIL_MAGIC0 0x4C584C47u   /* "GLXL" */
#define IMAGE_TAIL_MAGIC1 0x444E4521u   /* "!END" */
__attribute__((section(".image_tail"), used)) const uint32_t g_image_tail[2] = { IMAGE_TAIL_MAGIC0, IMAGE_TAIL_MAGIC1 };
extern char _image_start, _image_end;

extern void __libc_init_array(void);
extern void init_main(void *arg);

struct bootinfo g_bootinfo;

/* Visible proof that the GlyphexOS kernel itself is running: LED dark for
 * 1 s, three quick flashes, then on. (U-Boot leaves the LED on, so this
 * pattern can only come from here.) */
static void led_signature(void)
{
    ccm_gate(GATE_GPIO5, true);
    pinmux_apply_named("ledgrp");
    gpio_direction_output(PIN_LED, 1);          /* active low: off */
    mdelay(1000);
    for (int i = 0; i < 3; i++) {
        gpio_set(PIN_LED, 0);
        mdelay(150);
        gpio_set(PIN_LED, 1);
        mdelay(250);
    }
    gpio_set(PIN_LED, 0);                       /* on = kernel running */
}

void kmain(uint32_t r0, uint32_t machid, uint32_t dtb)
{
    ccm_init();
    uart_init();
    klog_set_console(uart_putc);
    time_init();                                /* verifies the timer counts */
    led_signature();

#ifdef GLYPHEX_QEMU
    /* No U-Boot under QEMU: set the card up the way U-Boot would. */
    {
        static struct usdhc qh;
        static struct sd_card qc;
        if (usdhc_init(&qh, "usdhc4", 0x0219C000u, 4) == 0)
            sd_init(&qc, &qh, 25000000, 4);
    }
#endif
    /* Persist every log line from here on, straight to the SD card. */
    int el = earlylog_init();
    if (el == 0)
        klog_set_line_hook(earlylog_flush);

    g_bootinfo.r0 = r0;
    g_bootinfo.machid = machid;
    g_bootinfo.dtb = dtb;

    klog(KLOG_INFO, "kernel", "%s %s (%s) starting", GLYPHEX_NAME, GLYPHEX_VERSION, GLYPHEX_CODENAME);
    LOGI("build: %s", g_build_info);
    LOGI("boot args from U-Boot: r0=0x%08lx machid=0x%08lx dtb=0x%08lx",
         (unsigned long)r0, (unsigned long)machid, (unsigned long)dtb);
    LOGI("time source: %s", time_source_name());
    LOGI("early SD log: %s", earlylog_state());
    {
        uint32_t cpsr, sctlr;
        __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
        LOGI("entry state: CPSR=0x%08lx (mode 0x%02lx) SCTLR=0x%08lx (I-cache %s)",
             (unsigned long)cpsr, (unsigned long)(cpsr & 0x1F), (unsigned long)sctlr,
             (sctlr & (1u << 12)) ? "on" : "off");
    }
    LOGI("stage: MMU setup");

    mmu_init();
    mmu_log_summary();
    LOGI("stage: MMU on");

    /* U-Boot's device tree sits in what becomes our heap: read it first. */
    fdt_parse_bootinfo(dtb);

    /* The stock U-Boot (load_ntxkernel) reads a fixed 9216 sectors (4.5 MiB)
     * from sector 2048. A larger kernel arrives cut off: its .data and
     * .init_array are then garbage (0.5.0 test build: prefetch abort in
     * __libc_init_array). Say so instead of crashing somewhere. */
    /* volatile: the compiler must read what is really in RAM, not the initialiser */
    uint32_t tail0 = *(volatile const uint32_t *)&g_image_tail[0], tail1 = *(volatile const uint32_t *)&g_image_tail[1];
    if (tail0 != IMAGE_TAIL_MAGIC0 || tail1 != IMAGE_TAIL_MAGIC1)
        panic("kernel image incomplete: U-Boot loaded only the first 4.5 MiB of %lu bytes "
              "(tail %08lx %08lx); the kernel must stay below 4718592 bytes",
              (unsigned long)((uintptr_t)&_image_end - (uintptr_t)&_image_start),
              (unsigned long)tail0, (unsigned long)tail1);
    LOGI("kernel image: %lu bytes, loaded completely",
         (unsigned long)((uintptr_t)&_image_end - (uintptr_t)&_image_start));

    __libc_init_array();

    vfs_init();
    klog_init();
    devfs_init();
    vfs_mount("/dev", "devfs", &devfs_ops, NULL, false);

    LOGI("stage: interrupts");
    gic_init();
    gic_log_summary();
    gpio_init();

    /* stdin/stdout/stderr -> /dev/console */
    vfs_open("/dev/console", O_RDONLY, 0);
    vfs_open("/dev/console", O_WRONLY, 0);
    vfs_open("/dev/console", O_WRONLY, 0);

    if (xTaskCreate(init_main, "init", 64 * 1024, NULL, tskIDLE_PRIORITY + 4, NULL) != pdPASS)
        panic("cannot create init task");
    LOGI("stage: starting scheduler");
    vTaskStartScheduler();
    panic("scheduler returned");
}
