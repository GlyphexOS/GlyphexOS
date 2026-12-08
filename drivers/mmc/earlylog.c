/*
 * GlyphexOS - early boot log written straight to the SD card.
 *
 * Problem it solves: if the kernel dies before the root filesystem is mounted,
 * the normal log never reaches the card and there is no serial console.
 *
 * The image builder preallocates /var/log/early.log (a normal file, so it is
 * readable on a PC) and stores where its sectors are in a small descriptor at
 * raw sector 2040 (unused by the stock layout):
 *     "GLXEARLY" | u32 version | u32 first_lba | u32 sector_count | u32 checksum
 * From the first lines of kmain() every kernel log line is written to those
 * sectors with single-block polled writes, using the SD controller exactly as
 * U-Boot left it (it has just loaded the kernel from this card). No MMU, timer,
 * interrupt, scheduler, filesystem or SD-driver code is involved; every wait is
 * bounded by a loop count.
 *
 * It is switched off before the real SD driver takes the controller over.
 */
#include <glyphex/earlylog.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <string.h>

#define DESC_SECTOR  2040u
#define DESC_MAGIC   "GLXEARLY"

#define BLK_ATT        0x04
#define CMD_ARG        0x08
#define CMD_XFR_TYP    0x0C
#define CMD_RSP0       0x10
#define DATA_BUFF      0x20
#define PRES_STATE     0x24
#define INT_STATUS     0x30
#define INT_STATUS_EN  0x34
#define WTMK_LVL       0x44
#define MIX_CTRL       0x48
#define SYS_CTRL       0x2C

#define PS_CIHB   (1u << 0)
#define PS_CDIHB  (1u << 1)
#define PS_BWEN   (1u << 10)
#define PS_BREN   (1u << 11)
#define PS_DAT0   (1u << 24)
#define IS_CC     (1u << 0)
#define IS_TC     (1u << 1)
#define IS_ERRS   0x117F0000u          /* command + data error bits */

#define SPIN      4000000u             /* loop-count timeout (well over 100 ms) */

#ifdef GLYPHEX_QEMU
static uintptr_t base = 0x0219C000u;   /* QEMU attaches the card to uSDHC4 */
#else
static uintptr_t base = USDHC2_BASE;
#endif
static bool      active, block_addr, busy;
static uint32_t  first_lba, nsect;
static uint64_t  flushed;              /* log bytes already on the card */
static char      state[64] = "not started";
static uint32_t  sec[128];             /* one sector, word aligned */

static inline uint32_t rd(uint32_t r)              { return readl(base + r); }
static inline void     wr(uint32_t r, uint32_t v)  { writel(v, base + r); }

static bool spin_until(uint32_t reg, uint32_t mask, uint32_t want)
{
    for (uint32_t i = 0; i < SPIN; i++)
        if ((rd(reg) & mask) == want)
            return true;
    return false;
}

/* One single-block command (CMD17 read / CMD24 write). 0 or a negative step. */
static int xfer(bool write, uint32_t lba, uint32_t *buf)
{
    if (!spin_until(PRES_STATE, PS_CIHB | PS_CDIHB, 0)) return -1;
    wr(INT_STATUS, 0xFFFFFFFFu);
    wr(BLK_ATT, (1u << 16) | 512u);
    wr(WTMK_LVL, (8u << 24) | (16u << 16) | (8u << 8) | 16u);
    uint32_t mix = rd(MIX_CTRL) & ~0xFFu;               /* no DMA, single block */
    if (!write) mix |= 1u << 4;                         /* DTDSEL = read */
    wr(MIX_CTRL, mix);
    wr(CMD_ARG, block_addr ? lba : lba * 512u);
    /* R1 (48-bit, CRC + index check), data present */
    wr(CMD_XFR_TYP, ((write ? 24u : 17u) << 24) | (2u << 16) | (1u << 19) | (1u << 20) | (1u << 21));
    uint32_t i;
    for (i = 0; i < SPIN; i++) {
        uint32_t st = rd(INT_STATUS);
        if (st & IS_ERRS) return -2;
        if (st & IS_CC) break;
    }
    if (i == SPIN) return -3;
    for (uint32_t w = 0; w < 128; w += 16) {
        if (!spin_until(PRES_STATE, write ? PS_BWEN : PS_BREN, write ? PS_BWEN : PS_BREN)) return -4;
        for (uint32_t k = 0; k < 16; k++) {
            if (write) writel(buf[w + k], base + DATA_BUFF);
            else       buf[w + k] = readl(base + DATA_BUFF);
        }
    }
    for (i = 0; i < SPIN; i++) {
        uint32_t st = rd(INT_STATUS);
        if (st & IS_ERRS) return -5;
        if (st & IS_TC) break;
    }
    if (i == SPIN) return -6;
    if (write && !spin_until(PRES_STATE, PS_DAT0, PS_DAT0)) return -7;   /* card busy */
    wr(INT_STATUS, 0xFFFFFFFFu);
    return 0;
}

static bool read_desc(void)
{
    if (xfer(false, DESC_SECTOR, sec) < 0)
        return false;
    const char *c = (const char *)sec, *m = DESC_MAGIC;
    for (int i = 0; i < 8; i++)            /* byte compare: memory may still be uncached/strongly ordered */
        if (c[i] != m[i])
            return false;
    uint32_t ver = sec[2], lba = sec[3], cnt = sec[4], sum = sec[5];
    if (ver != 1 || sum != (lba ^ cnt ^ 0x474C5845u) || cnt == 0 || cnt > 4096)
        return false;
    first_lba = lba;
    nsect = cnt;
    return true;
}

int earlylog_init(void)
{
    /* Leave U-Boot's configuration alone; just make sure we are in PIO mode
     * and that status bits are reported. */
    wr(INT_STATUS_EN, 0xFFFFFFFFu);
    wr(INT_STATUS, 0xFFFFFFFFu);
    block_addr = true;                                  /* SDHC/SDXC */
    if (!read_desc()) {
        block_addr = false;                             /* maybe SDSC (byte addressing) */
        if (!read_desc()) {
            ksnprintf(state, sizeof(state), "no descriptor at sector %u (SYS_CTRL %08lx)",
                      DESC_SECTOR, (unsigned long)rd(SYS_CTRL));
            return -1;
        }
    }
    active = true;
    flushed = 0;
    ksnprintf(state, sizeof(state), "active: %lu sectors at LBA %lu, %s addressing",
              (unsigned long)nsect, (unsigned long)first_lba, block_addr ? "block" : "byte");
    earlylog_flush();
    return 0;
}

void earlylog_flush(void)
{
    if (!active || busy)
        return;
    busy = true;
    uint64_t total = klog_total_bytes();
    uint64_t cap = (uint64_t)nsect * 512u;
    if (total > cap) total = cap;                       /* keep the beginning */
    /* Rewrite from the sector holding the first unflushed byte. */
    for (uint64_t s = flushed / 512u; s * 512u < total; s++) {
        uint64_t pos = s * 512u;
        const char *ring; size_t ring_size; uint64_t ring_total;
        klog_ring(&ring, &ring_size, &ring_total);
        char *c = (char *)sec;
        for (uint32_t k = 0; k < 512; k++) {
            uint64_t p = pos + k;
            c[k] = (p < total && p + ring_size >= ring_total) ? ring[p % ring_size] : '\n';
        }
        int r = xfer(true, first_lba + (uint32_t)s, sec);
        if (r < 0) {
            ksnprintf(state, sizeof(state), "write error %d at sector %lu; stopped",
                      r, (unsigned long)(first_lba + s));
            active = false;
            break;
        }
    }
    if (active)
        flushed = total;
    busy = false;
}

void earlylog_stop(void)
{
    if (active)
        earlylog_flush();
    active = false;
    if (state[0] == 'a')
        ksnprintf(state, sizeof(state), "handed over to the SD driver");
}

bool earlylog_active(void) { return active; }
const char *earlylog_state(void) { return state; }
