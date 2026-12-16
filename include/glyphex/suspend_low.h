/*
 * GlyphexOS - between kernel/arch/suspend.c and suspend_low.S (the offsets
 * are repeated there).
 */
#ifndef GLYPHEX_SUSPEND_LOW_H
#define GLYPHEX_SUSPEND_LOW_H

#include <stdint.h>

#define PM_LOW_MAX_IO 16
#define PM_LOW_SIM    1u            /* QEMU: take the "core was off" way without sleeping */

struct pm_low {
    uint32_t flags;
    uint32_t resume;                /* pm_low_resume */
    uint32_t status;                /* 0 = slept; 1 = the DDR refused self-refresh */
    uint32_t via_rom;               /* 1 = the core had lost its power */
    uint32_t sum_before, sum_after;
    uint32_t text_start, text_end, stride;
    uint32_t crumb;                 /* SNVS_LPGPR value without the step */
    uint32_t mapsr;
    uint32_t io_count;
    struct { uint32_t off, on, off_val; } io[PM_LOW_MAX_IO];
};

int  pm_low_enter(struct pm_low *ctx, void *ocram_code);
void pm_low_resume(void);
extern char pm_ocram_code[], pm_ocram_rom_entry[], pm_ocram_end[];

#endif
