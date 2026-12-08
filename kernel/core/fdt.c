/*
 * GlyphexOS - minimal flattened device tree reader for the U-Boot handover
 * (memory size, model, bootargs). Read-only and bounds-checked.
 */
#define LOG_TAG "fdt"
#include <glyphex/bootinfo.h>
#include <glyphex/imx6sll.h>
#include <glyphex/klog.h>
#include <string.h>

#define FDT_MAGIC       0xd00dfeedu
#define FDT_BEGIN_NODE  1
#define FDT_END_NODE    2
#define FDT_PROP        3
#define FDT_NOP         4
#define FDT_END         9

static uint32_t be32(const void *p)
{
    const uint8_t *b = p;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

int fdt_parse_bootinfo(uint32_t addr)
{
    if (addr < DRAM_BASE || addr >= DRAM_BASE + DRAM_SIZE - 64) {
        LOGW("no device tree from the boot loader (r2=0x%08lx)", (unsigned long)addr);
        return -1;
    }
    const uint8_t *fdt = (const uint8_t *)addr;
    if (be32(fdt) != FDT_MAGIC) {
        LOGW("r2=0x%08lx is not a device tree (magic 0x%08lx)", (unsigned long)addr,
             (unsigned long)be32(fdt));
        return -1;
    }
    uint32_t total = be32(fdt + 4), off_struct = be32(fdt + 8), off_strings = be32(fdt + 12);
    uint32_t size_struct = be32(fdt + 36);
    if (total > 1024 * 1024 || off_struct >= total || off_strings >= total) {
        LOGW("device tree header looks corrupt");
        return -1;
    }
    if (!size_struct)
        size_struct = total - off_struct;

    const uint8_t *p = fdt + off_struct, *end = p + size_struct;
    const char *strings = (const char *)fdt + off_strings;
    int depth = 0;
    int in_memory = 0, in_chosen = 0;
    uint32_t addr_cells = 1, size_cells = 1;

    while (p + 4 <= end) {
        uint32_t tok = be32(p);
        p += 4;
        if (tok == FDT_BEGIN_NODE) {
            const char *name = (const char *)p;
            size_t l = strnlen(name, (size_t)(end - p));
            p += (l + 4) & ~3u;
            depth++;
            if (depth == 2) {
                in_memory = !strncmp(name, "memory", 6);
                in_chosen = !strcmp(name, "chosen");
            }
        } else if (tok == FDT_END_NODE) {
            if (depth == 2) in_memory = in_chosen = 0;
            depth--;
        } else if (tok == FDT_PROP) {
            uint32_t len = be32(p), nameoff = be32(p + 4);
            const uint8_t *val = p + 8;
            p += 8 + ((len + 3) & ~3u);
            if (p > end || nameoff >= total - off_strings) break;
            const char *pname = strings + nameoff;
            if (depth == 1) {
                if (!strcmp(pname, "#address-cells") && len == 4) addr_cells = be32(val);
                else if (!strcmp(pname, "#size-cells") && len == 4) size_cells = be32(val);
                else if (!strcmp(pname, "model")) {
                    strncpy(g_bootinfo.model, (const char *)val, sizeof(g_bootinfo.model) - 1);
                }
            } else if (depth == 2 && in_memory && !strcmp(pname, "reg") &&
                       len >= 4 * (addr_cells + size_cells)) {
                uint64_t base = 0, size = 0;
                for (uint32_t i = 0; i < addr_cells; i++) base = (base << 32) | be32(val + 4 * i);
                for (uint32_t i = 0; i < size_cells; i++) size = (size << 32) | be32(val + 4 * (addr_cells + i));
                g_bootinfo.mem_base = base;
                g_bootinfo.mem_size = size;
            } else if (depth == 2 && in_chosen && !strcmp(pname, "bootargs")) {
                size_t n = len < sizeof(g_bootinfo.bootargs) - 1 ? len : sizeof(g_bootinfo.bootargs) - 1;
                memcpy(g_bootinfo.bootargs, val, n);
                g_bootinfo.bootargs[n] = '\0';
            }
        } else if (tok == FDT_NOP) {
            continue;
        } else {
            break;
        }
    }
    LOGI("device tree at 0x%08lx (%lu bytes): model \"%s\"", (unsigned long)addr,
         (unsigned long)total, g_bootinfo.model);
    LOGI("memory: base 0x%08llx size %llu MB", (unsigned long long)g_bootinfo.mem_base,
         (unsigned long long)(g_bootinfo.mem_size >> 20));
    if (g_bootinfo.bootargs[0])
        LOGI("bootargs: %s", g_bootinfo.bootargs);
    return 0;
}
