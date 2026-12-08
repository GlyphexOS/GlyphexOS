/*
 * GlyphexOS - information handed over by the boot loader.
 */
#ifndef GLYPHEX_BOOTINFO_H
#define GLYPHEX_BOOTINFO_H

#include <stdint.h>

struct bootinfo {
    uint32_t r0, machid, dtb;     /* registers at entry */
    uint64_t mem_base, mem_size;  /* from the U-Boot device tree */
    char     model[64];           /* DT /model */
    char     bootargs[256];       /* DT /chosen/bootargs */
};

extern struct bootinfo g_bootinfo;

/* Parse the flattened device tree U-Boot passed in r2 (fills g_bootinfo). */
int fdt_parse_bootinfo(uint32_t dtb_addr);

#endif
