/*
 * wl_trace - run GlyphexOS's RTL8189FS bring-up (drivers/wifi/rtl8189.c) on a
 * PC against a fake chip and print every register / RF write.
 *
 *   build/tests/wl_trace <rtl8189fs.bin> [channel] > ours.log
 *
 * The output uses the format of the stock-driver emulation
 * (tools/wifi-emulate.py, which runs Kobo's own 8189fs.ko init in Unicorn),
 * so tools/wifi-compare.py can diff the register state both leave behind.
 */
#define WL_TRACE 1
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

/* ------------------------------------------------------------ fake chip */

static uint8_t mac[0x10000];          /* MAC/BB register space */
static uint8_t local[0x1000];         /* SDIO local registers */
static uint32_t rfreg[256];
static uint64_t fake_us;
static uint32_t lssi_addr;             /* latched on a rising read edge (0x824 bit 31) */
static bool lssi_edge;

void wl_trace(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

static uint32_t rd32m(uint32_t a) { return mac[a] | mac[a + 1] << 8 | mac[a + 2] << 16 | (uint32_t)mac[a + 3] << 24; }

static uint8_t chip_read(int dev, uint32_t off)
{
    if (dev == 0) {
        off &= 0xFFF;
        uint8_t v = local[off];
        if (off == 0x86) v = (v & 1) ? (v & ~2) : (v | 2);          /* suspend state follows the request */
        return v;
    }
    if (dev != 8) return 0;
    off &= 0xFFFF;
    uint8_t v = mac[off];
    switch (off) {
    case 0x06: v |= 0x02; break;                                  /* power ready */
    case 0x05: v &= ~0x03; break;                                 /* power on/off done */
    case 0x80: v = (v & ~0x80) | 0x44; break;                     /* fw checksum ok, WINTINI ready */
    case 0x33: v |= 0x80; break;                                  /* eFuse read done */
    case 0x226: v &= ~0x01; break;                                /* auto LLT done */
    case 0x8A0: case 0x8A1: case 0x8A2: case 0x8B8: case 0x8B9: case 0x8BA: {
        uint32_t ra = lssi_addr;
        uint32_t r = rfreg[ra];
        v = (uint8_t)(r >> (8 * (off & 3)));
        break;
    }
    }
    return v;
}

static void chip_write(int dev, uint32_t off, uint8_t v)
{
    if (dev == 0) { local[off & 0xFFF] = v; return; }
    if (dev != 8) return;
    off &= 0xFFFF;
    mac[off] = v;
    if (off == 0x843) {                                           /* LSSI write complete */
        uint32_t w = rd32m(0x840);
        rfreg[(w >> 20) & 0xFF] = w & 0xFFFFF;
    }
    if (off == 0x227 || off == 0x226) mac[0x226] &= ~1;
    if (off == 0x827) {
        bool e = v & 0x80;
        if (e && !lssi_edge) lssi_addr = (rd32m(0x824) >> 23) & 0xFF;
        lssi_edge = e;
    }
}

/* ------------------------------------------------------------ stubs the driver needs */
#include <glyphex/mmc.h>

int usdhc_cmd(struct usdhc *h, struct mmc_cmd *c, struct mmc_data *d)
{
    (void)h;
    uint32_t arg = c->arg;
    c->resp[0] = 0;
    if (c->opcode == 52) {
        bool w = arg >> 31;
        int fn = (arg >> 28) & 7;
        uint32_t addr = (arg >> 9) & 0x1FFFF;
        uint8_t data = arg & 0xFF;
        if (fn == 0) {
            if (addr == 0x03) c->resp[0] = 0x02;              /* function 1 ready */
            else if (addr == 0x07) c->resp[0] = w ? data : 0x02;
            return 0;
        }
        int dev = (addr >> 13) & 0xF;
        uint32_t off = dev == 8 ? (addr & 0xFFFF & 0x7FFF) | (addr & 0x10000 ? 0 : 0) : addr & 0x1FFF;
        if (dev == 8) off = addr - 0x10000;
        if (w) chip_write(dev, off, data);
        c->resp[0] = chip_read(dev, off);
        return 0;
    }
    if (c->opcode == 53 && d) {
        bool w = arg >> 31;
        uint32_t addr = (arg >> 9) & 0x1FFFF;
        int dev = (addr >> 13) & 0xF;
        uint32_t off = dev == 8 ? addr - 0x10000 : addr & 0x1FFF;
        uint32_t n = d->blksz * d->blocks;
        uint8_t *b = d->buf;
        if (dev != 0 && dev != 8) return 0;                       /* TX/RX FIFOs */
        for (uint32_t i = 0; i < n; i++) {
            if (w) chip_write(dev, off + i, b[i]);
            else b[i] = chip_read(dev, off + i);
        }
        return 0;
    }
    return 0;
}

int usdhc_init(struct usdhc *h, const char *name, uintptr_t base, int index) { (void)h; (void)name; (void)base; (void)index; return 0; }
int usdhc_set_clock(struct usdhc *h, uint32_t hz) { (void)h; (void)hz; return 0; }
void usdhc_set_bus_width(struct usdhc *h, int w) { h->bus_width = w; }
void usdhc_reset_lines(struct usdhc *h) { (void)h; }
int sdio_probe(struct usdhc *h, struct sdio_info *si) { (void)h; si->vendor = 0x024C; si->device = 0xF179; return 0; }

#include <glyphex/gpio.h>
void udelay(uint32_t us) { (void)us; }
int g_log_errors;
void gpio_direction_output(unsigned pin, int v) { (void)pin; (void)v; }
void gpio_set(unsigned pin, int v) { (void)pin; (void)v; }


int ksnprintf(char *b, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(b, n, fmt, ap);
    va_end(ap);
    return r;
}


#include <glyphex/soc.h>
static struct soc_info fake_soc;
const struct soc_info *soc_info(void) { return &fake_soc; }

static const char *fw_path;
#include <sys/stat.h>
int vfs_stat(const char *p, struct stat *st) { (void)p; return stat(fw_path, st); }
ssize_t vfs_read_file(const char *p, void *buf, size_t max)
{
    (void)p;
    FILE *f = fopen(fw_path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, max, f);
    fclose(f);
    return (ssize_t)n;
}


#include "../../drivers/wifi/rtl8189.c"

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: wl_trace <rtl8189fs.bin> [channel]\n"); return 2; }
    fw_path = argv[1];
    int ch = argc > 2 ? atoi(argv[2]) : 1;
    mac[0xF0] = 0x23; mac[0xF1] = 0x15; mac[0xF2] = 0x44; mac[0xF3] = 0x10;    /* SYS_CFG as on the device */
    memset(mac + 0x30, 0, 4);
    uint8_t m[6];
    char err[128] = "";
    if (wl_power_on(m, err, sizeof(err)) < 0) { fprintf(stderr, "power on failed: %s\n", err); return 1; }
    printf("---- channel %d\n", ch);
    wl_set_channel(ch);
    return 0;
}
