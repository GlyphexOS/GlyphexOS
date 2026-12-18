/*
 * GlyphexOS - procfs, mounted at /proc. Each file is generated on open.
 */
#define LOG_TAG "procfs"
#include <glyphex/notify.h>
#include <glyphex/clipboard.h>
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/arch.h>
#include <glyphex/ccm.h>
#include <glyphex/bootinfo.h>
#include <glyphex/hwstatus.h>
#include <glyphex/power.h>
#include <glyphex/soc.h>
#include <glyphex/imx6sll.h>
#include <glyphex/powermon.h>
#include <glyphex/energy.h>
#include <glyphex/epdc.h>
#include <glyphex/fb.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>

#include "FreeRTOS.h"
#include "task.h"

extern size_t heap_used(void);
extern size_t heap_total(void);

#define GEN_MAX 16384

typedef int (*gen_fn)(char *b, size_t n);

static int g_version(char *b, size_t n)
{
    return ksnprintf(b, n, "%s version %s %s\n", GLYPHEX_NAME, GLYPHEX_VERSION, g_build_info);
}

static int g_uptime(char *b, size_t n)
{
    uint64_t us = uptime_us();
    return ksnprintf(b, n, "%lu.%02lu\n", (unsigned long)(us / 1000000), (unsigned long)(us / 10000 % 100));
}

static int g_meminfo(char *b, size_t n)
{
    return ksnprintf(b, n, "MemTotal:   %8lu kB\nHeapTotal:  %8lu kB\nHeapUsed:   %8lu kB\n"
                     "DmaTotal:   %8lu kB\nDmaUsed:    %8lu kB\n",
                     (unsigned long)(DRAM_SIZE / 1024), (unsigned long)(heap_total() / 1024),
                     (unsigned long)(heap_used() / 1024), (unsigned long)(DMA_REGION_SIZE / 1024),
                     (unsigned long)(dma_used() / 1024));
}

static int g_cpuinfo(char *b, size_t n)
{
    uint32_t midr;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(midr));
    return ksnprintf(b, n, "processor\t: 0\nmodel name\t: ARMv7 Cortex-A9 (MIDR 0x%08lx)\n"
                     "soc\t\t: %s\ncpu MHz\t\t: %lu\nfeatures\t: vfpv3 neon\n",
                     (unsigned long)midr, soc_name(), (unsigned long)(ccm_arm_hz() / 1000000));
}

static int g_mounts(char *b, size_t n)
{
    int pos = 0;
    for (int i = 0; ; i++) {
        const struct mount *m = vfs_mount_at(i);
        if (!m) break;
        pos += ksnprintf(b + pos, n - pos, "%s %s %s %s 0 0\n", m->source, m->path,
                         m->ops->name, m->readonly ? "ro" : "rw");
    }
    return pos;
}

static int g_interrupts(char *b, size_t n)
{
    int pos = 0;
    for (unsigned i = 0; i < gic_num_irqs(); i++) {
        uint32_t c = irq_count(i);
        if (c)
            pos += ksnprintf(b + pos, n - pos, "%4u: %10lu\n", i, (unsigned long)c);
    }
    return pos;
}

static int g_tasks(char *b, size_t n)
{
    if (n < 4096) return 0;
    int pos = ksnprintf(b, n, "Name          State Prio  Stack  Num\n");
    vTaskListTasks(b + pos, n - pos);
    pos += (int)strlen(b + pos);
    pos += ksnprintf(b + pos, n - pos, "\nName          Abs time        %% time\n");
    vTaskGetRunTimeStatistics(b + pos, n - pos);
    pos += (int)strlen(b + pos);
    return pos;
}

static int g_hw(char *b, size_t n)
{
    return hwstatus_format(b, n);
}

static int g_battery(char *b, size_t n)
{
    struct battery_info bi;
    if (rc5t619_read_battery(&bi) < 0)
        return ksnprintf(b, n, "unavailable\n");
    return ksnprintf(b, n, "capacity: %d%%\nvoltage_mv: %d\ncurrent_ma: %d\ntemp_c: %d.%d\n"
                     "full_mah: %d\nremaining_mah: %d\nstate: %s\nusb: %d\n",
                     bi.percent, bi.voltage_mv, bi.current_ma, bi.temp_dc / 10, abs(bi.temp_dc % 10),
                     bi.full_mah, bi.remain_mah, rc5t619_charge_state_name(bi.chgstate), bi.usb_power);
}

static int g_power(char *b, size_t n)
{
    return powermon_format(b, n);
}

static int g_battery_usage(char *b, size_t n) { return energy_format(b, n); }

static int g_display(char *b, size_t n)
{
    if (!epdc_ready()) return ksnprintf(b, n, "display not initialised\n");
    int pos = epdc_format_stats(b, n);
    pos += ksnprintf(b + pos, n - pos, "\n");
    pos += fb_format_stats(b + pos, n - pos);
    return pos;
}

static int g_cmdline(char *b, size_t n)
{
    return ksnprintf(b, n, "%s\n", g_bootinfo.bootargs);
}

static int g_notifications(char *b, size_t n) { return notify_proc(b, n); }
static int g_clipboard(char *b, size_t n) { return clipboard_proc(b, n); }

static const struct { const char *name; gen_fn fn; } entries[] = {
    { "notifications", g_notifications }, { "clipboard", g_clipboard },
    { "version", g_version }, { "uptime", g_uptime }, { "meminfo", g_meminfo },
    { "cpuinfo", g_cpuinfo }, { "mounts", g_mounts }, { "interrupts", g_interrupts },
    { "tasks", g_tasks }, { "hw", g_hw }, { "battery", g_battery }, { "cmdline", g_cmdline },
    { "power", g_power }, { "display", g_display }, { "battery_usage", g_battery_usage },
};

struct pfile { char *data; size_t len; };

static int find(const char *path)
{
    while (*path == '/') path++;
    for (unsigned i = 0; i < ARRAY_SIZE(entries); i++)
        if (!strcmp(entries[i].name, path))
            return (int)i;
    return -1;
}

static int p_open(struct mount *m, const char *path, int flags, mode_t mode, void **priv)
{
    (void)m; (void)flags; (void)mode;
    int i = find(path);
    if (i < 0) return (path[0] == '/' && path[1] == 0) ? -EISDIR : -ENOENT;
    struct pfile *f = malloc(sizeof(*f));
    char *buf = malloc(GEN_MAX);
    if (!f || !buf) { free(f); free(buf); return -ENOMEM; }
    int len = entries[i].fn(buf, GEN_MAX);
    if (len < 0) len = 0;
    if (len > GEN_MAX - 1) len = GEN_MAX - 1;
    f->data = buf;
    f->len = (size_t)len;
    *priv = f;
    return 0;
}

static int p_close(void *priv)
{
    struct pfile *f = priv;
    free(f->data);
    free(f);
    return 0;
}

static ssize_t p_read(void *priv, void *buf, size_t len, off_t off)
{
    struct pfile *f = priv;
    if ((size_t)off >= f->len) return 0;
    if (len > f->len - (size_t)off) len = f->len - (size_t)off;
    memcpy(buf, f->data + off, len);
    return (ssize_t)len;
}

static int p_fstat(void *priv, struct stat *st)
{
    struct pfile *f = priv;
    st->st_mode = S_IFREG | 0444;
    st->st_size = (off_t)f->len;
    st->st_nlink = 1;
    return 0;
}

static int p_stat(struct mount *m, const char *path, struct stat *st)
{
    (void)m;
    memset(st, 0, sizeof(*st));
    if (path[0] == '/' && path[1] == 0) {
        st->st_mode = S_IFDIR | 0555;
        st->st_nlink = 2;
        return 0;
    }
    if (find(path) < 0) return -ENOENT;
    st->st_mode = S_IFREG | 0444;
    st->st_nlink = 1;
    return 0;
}

static int p_opendir(struct mount *m, const char *path, void **dpriv)
{
    (void)m;
    if (!(path[0] == '/' && path[1] == 0)) return find(path) >= 0 ? -ENOTDIR : -ENOENT;
    int *idx = malloc(sizeof(int));
    if (!idx) return -ENOMEM;
    *idx = 0;
    *dpriv = idx;
    return 0;
}

static int p_readdir(void *dpriv, struct vfs_dirent *de)
{
    int *idx = dpriv;
    if (*idx >= (int)ARRAY_SIZE(entries)) return 0;
    strcpy(de->name, entries[*idx].name);
    de->type = DT_REG;
    de->ino = (uint32_t)(*idx + 2);
    (*idx)++;
    return 1;
}

static int p_closedir(void *dpriv)
{
    free(dpriv);
    return 0;
}

const struct fs_ops procfs_ops = {
    .name = "proc",
    .open = p_open, .close = p_close, .read = p_read, .fstat = p_fstat,
    .stat = p_stat, .opendir = p_opendir, .readdir = p_readdir, .closedir = p_closedir,
};
