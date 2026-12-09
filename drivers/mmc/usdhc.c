/*
 * GlyphexOS - i.MX6 uSDHC host controller driver (programmed I/O, polled).
 *
 * Register layout per the i.MX6SLL reference manual (uSDHC chapter). Data
 * goes through the buffer data port with the read/write watermark set to one
 * 512-byte block, so every BREN/BWEN means "one block ready".
 */
#define LOG_TAG "usdhc"
#include <glyphex/mmc.h>
#include <glyphex/ccm.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>

#define DS_ADDR        0x00
#define BLK_ATT        0x04
#define CMD_ARG        0x08
#define CMD_XFR_TYP    0x0C
#define CMD_RSP0       0x10
#define CMD_RSP1       0x14
#define CMD_RSP2       0x18
#define CMD_RSP3       0x1C
#define DATA_BUFF      0x20
#define PRES_STATE     0x24
#define PROT_CTRL      0x28
#define SYS_CTRL       0x2C
#define INT_STATUS     0x30
#define INT_STATUS_EN  0x34
#define INT_SIGNAL_EN  0x38
#define AUTOCMD12_ERR  0x3C
#define HOST_CTRL_CAP  0x40
#define WTMK_LVL       0x44
#define MIX_CTRL       0x48
#define DLL_CTRL       0x60
#define CLK_TUNE_CTRL  0x68
#define VEND_SPEC      0xC0
#define MMC_BOOT       0xC4
#define VEND_SPEC2     0xC8
#define HOST_VERSION   0xFC

/* PRES_STATE */
#define PS_CIHB        (1u << 0)
#define PS_CDIHB       (1u << 1)
#define PS_SDSTB       (1u << 3)
#define PS_BWEN        (1u << 10)
#define PS_BREN        (1u << 11)
#define PS_CINST       (1u << 16)
#define PS_DAT0        (1u << 24)

/* SYS_CTRL */
#define SC_DVS_SHIFT   4
#define SC_FS_SHIFT    8
#define SC_DTOCV_SHIFT 16
#define SC_RSTA        (1u << 24)
#define SC_RSTC        (1u << 25)
#define SC_RSTD        (1u << 26)
#define SC_INITA       (1u << 27)

/* INT_STATUS */
#define IS_CC          (1u << 0)
#define IS_TC          (1u << 1)
#define IS_CTOE        (1u << 16)
#define IS_CCE         (1u << 17)
#define IS_CEBE        (1u << 18)
#define IS_CIE         (1u << 19)
#define IS_DTOE        (1u << 20)
#define IS_DCE         (1u << 21)
#define IS_DEBE        (1u << 22)
#define IS_AC12E       (1u << 24)
#define IS_DMAE        (1u << 28)
#define IS_CMD_ERR     (IS_CTOE | IS_CCE | IS_CEBE | IS_CIE)
#define IS_DATA_ERR    (IS_DTOE | IS_DCE | IS_DEBE | IS_AC12E | IS_DMAE)

/* CMD_XFR_TYP */
#define XT_RSP_136     (1u << 16)
#define XT_RSP_48      (2u << 16)
#define XT_RSP_48_BUSY (3u << 16)
#define XT_CCCEN       (1u << 19)
#define XT_CICEN       (1u << 20)
#define XT_DPSEL       (1u << 21)
#define XT_ABORT       (3u << 22)

/* MIX_CTRL */
#define MC_BCEN        (1u << 1)
#define MC_AC12EN      (1u << 2)
#define MC_DTDSEL      (1u << 4)
#define MC_MSBSEL      (1u << 5)

/* VEND_SPEC clock enables */
#define VS_CLK_ENABLES (0xFu << 11)

/* PIO watermark in words. 16 is the read limit NXP's U-Boot uses; every
 * BREN/BWEN then means "16 words can be moved", whatever the block size. */
#define PIO_WML 16u

/* Words moved per BREN/BWEN for a block of 'words' words: the largest
 * divisor of the block that fits the watermark. The chunks must add up to
 * the block exactly. (Until 0.4.4 the last chunk of a block that was not a
 * multiple of 16 words was a full 16: a 100-byte SDIO write pushed 128
 * bytes, the extra words stayed in the FIFO and went out as the start of the
 * next transfer - every later Wi-Fi register write landed one transfer late,
 * and reads of such sizes stalled. SD card blocks are 512 bytes, unaffected.) */
static uint32_t pio_wml(uint32_t words)
{
    if (words <= PIO_WML) return words ? words : 1;
    for (uint32_t w = PIO_WML; w > 1; w--)
        if (words % w == 0) return w;
    return 1;
}

#define CMD_TIMEOUT_US   100000
#define DATA_TIMEOUT_US  1000000
#define BUSY_TIMEOUT_US  2000000

static inline uint32_t rd(struct usdhc *h, uint32_t r)          { return readl(h->base + r); }
static inline void     wr(struct usdhc *h, uint32_t r, uint32_t v) { writel(v, h->base + r); }

static const struct ccm_gate usdhc_gates[] = { GATE_USDHC1, GATE_USDHC2, GATE_USDHC3 };

void usdhc_log_regs(struct usdhc *h)
{
    LOGI("%s: PRES=%08lx PROT=%08lx SYS=%08lx INT=%08lx MIX=%08lx WTMK=%08lx VEND=%08lx CAP=%08lx VER=%08lx",
         h->name, (unsigned long)rd(h, PRES_STATE), (unsigned long)rd(h, PROT_CTRL),
         (unsigned long)rd(h, SYS_CTRL), (unsigned long)rd(h, INT_STATUS),
         (unsigned long)rd(h, MIX_CTRL), (unsigned long)rd(h, WTMK_LVL),
         (unsigned long)rd(h, VEND_SPEC), (unsigned long)rd(h, HOST_CTRL_CAP),
         (unsigned long)rd(h, HOST_VERSION));
}

void usdhc_reset_lines(struct usdhc *h)
{
    wr(h, SYS_CTRL, rd(h, SYS_CTRL) | SC_RSTC | SC_RSTD);
    WAIT_UNTIL(!(rd(h, SYS_CTRL) & (SC_RSTC | SC_RSTD)), 10000);
    wr(h, INT_STATUS, 0xFFFFFFFFu);
}

int usdhc_set_clock(struct usdhc *h, uint32_t hz)
{
    if (!hz || !h->base_hz)
        return -1;
    uint32_t best_pre = 0x80, best_div = 16, best = 0;
    for (uint32_t pre = 1; pre <= 256; pre <<= 1) {
        for (uint32_t div = 1; div <= 16; div++) {
            uint32_t f = h->base_hz / (pre * div);
            if (f <= hz && f > best) {
                best = f;
                best_pre = pre;
                best_div = div;
            }
        }
    }
    uint32_t fs = best_pre >> 1;           /* /1 -> 0x00, /2 -> 0x01, /4 -> 0x02 ... */
    uint32_t v = rd(h, SYS_CTRL);
    v &= ~(0xFFFu << SC_DVS_SHIFT);
    /* Bits 3..0 = SDCLKEN/PEREN/HCKEN/IPGEN (set like Linux does). */
    v |= (fs << SC_FS_SHIFT) | ((best_div - 1) << SC_DVS_SHIFT) | 0xFu;
    wr(h, SYS_CTRL, v);
    if (!WAIT_UNTIL(rd(h, PRES_STATE) & PS_SDSTB, 10000))
        LOGW("%s: SD clock not stable after change", h->name);
    wr(h, VEND_SPEC, rd(h, VEND_SPEC) | VS_CLK_ENABLES);
    h->clock_hz = best;
    LOGD("%s: card clock %lu Hz (base %lu / %lu / %lu)", h->name, (unsigned long)best,
         (unsigned long)h->base_hz, (unsigned long)best_pre, (unsigned long)best_div);
    return 0;
}

void usdhc_set_bus_width(struct usdhc *h, int width)
{
    uint32_t dtw = width == 8 ? 2 : width == 4 ? 1 : 0;
    wr(h, PROT_CTRL, (rd(h, PROT_CTRL) & ~(3u << 1)) | (dtw << 1));
    h->bus_width = width;
}

/* Take over the controller exactly as the boot loader left it (no reset):
 * U-Boot has already identified the card and configured clock and bus width. */
int usdhc_attach(struct usdhc *h, const char *name, uintptr_t base, int index)
{
    h->name = name;
    h->base = base;
    h->index = index;
    kmutex_init(&h->lock);
    if (index >= 1 && index <= 3)
        ccm_gate(usdhc_gates[index - 1], true);
    h->base_hz = ccm_usdhc_hz(index);
    if (h->base_hz < 1000000 || h->base_hz > 400000000)
        h->base_hz = 198000000;
    uint32_t sys = rd(h, SYS_CTRL), prot = rd(h, PROT_CTRL);
    uint32_t fs = (sys >> SC_FS_SHIFT) & 0xFF, dvs = (sys >> SC_DVS_SHIFT) & 0xF;
    uint32_t pre = fs ? fs * 2 : 1;
    h->clock_hz = h->base_hz / (pre * (dvs + 1));
    uint32_t dtw = (prot >> 1) & 3;
    h->bus_width = dtw == 2 ? 8 : dtw == 1 ? 4 : 1;
    LOGI("%s: boot loader state: SD clock ~%lu Hz, %d-bit bus", name,
         (unsigned long)h->clock_hz, h->bus_width);
    usdhc_log_regs(h);
    if (!(rd(h, PRES_STATE) & PS_CINST))
        LOGW("%s: controller reports no card inserted (CINST=0); trying anyway", name);
    wr(h, VEND_SPEC, rd(h, VEND_SPEC) | VS_CLK_ENABLES);
    wr(h, INT_STATUS_EN, 0xFFFFFFFFu);
    wr(h, INT_SIGNAL_EN, 0);
    wr(h, MIX_CTRL, rd(h, MIX_CTRL) & ~1u);            /* no DMA: we use PIO */
    wr(h, INT_STATUS, 0xFFFFFFFFu);
    h->last_err[0] = '\0';
    return 0;
}

bool usdhc_dat0_high(struct usdhc *h)
{
    return rd(h, PRES_STATE) & PS_DAT0;
}

int usdhc_init(struct usdhc *h, const char *name, uintptr_t base, int index)
{
    h->name = name;
    h->base = base;
    h->index = index;
    kmutex_init(&h->lock);
    if (index >= 1 && index <= 3)
        ccm_gate(usdhc_gates[index - 1], true);
    h->base_hz = ccm_usdhc_hz(index);
    if (h->base_hz < 1000000 || h->base_hz > 400000000) {
        LOGW("%s: implausible input clock %lu Hz, assuming 198 MHz", name, (unsigned long)h->base_hz);
        h->base_hz = 198000000;
    }

    LOGD("%s: state left by the boot loader:", name);
    usdhc_log_regs(h);

    wr(h, SYS_CTRL, rd(h, SYS_CTRL) | SC_RSTA);
    if (!WAIT_UNTIL(!(rd(h, SYS_CTRL) & SC_RSTA), 100000)) {
        LOGE("%s: controller reset timed out", name);
        return -1;
    }
    wr(h, MMC_BOOT, 0);
    wr(h, MIX_CTRL, 0);
    wr(h, CLK_TUNE_CTRL, 0);
    wr(h, DLL_CTRL, 0);
    wr(h, VEND_SPEC, rd(h, VEND_SPEC) | VS_CLK_ENABLES);
    wr(h, PROT_CTRL, 2u << 4);                         /* little endian, 1-bit */
    wr(h, SYS_CTRL, (rd(h, SYS_CTRL) & ~(0xFu << SC_DTOCV_SHIFT)) | (0xEu << SC_DTOCV_SHIFT));
    wr(h, INT_STATUS_EN, 0xFFFFFFFFu);
    wr(h, INT_SIGNAL_EN, 0);
    wr(h, INT_STATUS, 0xFFFFFFFFu);
    wr(h, WTMK_LVL, (8u << 24) | (PIO_WML << 16) | (8u << 8) | PIO_WML);
    h->bus_width = 1;
    usdhc_set_clock(h, 400000);

    /* 80 initialisation clocks. */
    wr(h, SYS_CTRL, rd(h, SYS_CTRL) | SC_INITA);
    WAIT_UNTIL(!(rd(h, SYS_CTRL) & SC_INITA), 10000);
    LOGI("%s: controller at 0x%08lx ready (input clock %lu Hz, version 0x%08lx)", name,
         (unsigned long)base, (unsigned long)h->base_hz, (unsigned long)rd(h, HOST_VERSION));
    return 0;
}

/* Programmed I/O in watermark-sized chunks: see PIO_WML at the top. */

static int wait_buffer(struct usdhc *h, struct mmc_data *d, uint32_t b)
{
    uint32_t need = d->write ? PS_BWEN : PS_BREN;
    uint64_t t0 = uptime_us();
    for (;;) {
        uint32_t st = rd(h, INT_STATUS);
        if (st & IS_DATA_ERR) {
            ksnprintf(h->last_err, sizeof(h->last_err), "data error INT=%08lx blk %lu",
                      (unsigned long)st, (unsigned long)b);
            LOGE("%s: data error INT_STATUS=0x%08lx at block %lu/%lu", h->name,
                 (unsigned long)st, (unsigned long)b, (unsigned long)d->blocks);
            return -1;
        }
        if (rd(h, PRES_STATE) & need)
            return 0;
        if (uptime_us() - t0 > 2000) msleep(1);       /* a slow or stuck card must not spin the CPU */
        if (uptime_us() - t0 > DATA_TIMEOUT_US) {
            ksnprintf(h->last_err, sizeof(h->last_err), "data %s timeout PRES=%08lx",
                      d->write ? "write" : "read", (unsigned long)rd(h, PRES_STATE));
            LOGE("%s: data %s timeout at block %lu/%lu (PRES=0x%08lx INT=0x%08lx WTMK=0x%08lx)", h->name,
                 d->write ? "write" : "read", (unsigned long)b, (unsigned long)d->blocks,
                 (unsigned long)rd(h, PRES_STATE), (unsigned long)st, (unsigned long)rd(h, WTMK_LVL));
            h->n_timeouts++;
            return -1;
        }
    }
}

static int pio_transfer(struct usdhc *h, struct mmc_data *d)
{
    uint32_t words = d->blksz / 4;
    uint32_t chunk = pio_wml(words);
    uint8_t *p = d->buf;
    for (uint32_t b = 0; b < d->blocks; b++) {
        for (uint32_t done = 0; done < words; done += chunk) {
            if (wait_buffer(h, d, b) < 0)
                return -1;
            for (uint32_t i = 0; i < chunk; i++) {
                uint32_t w;
                if (d->write) {
                    __builtin_memcpy(&w, p, 4);
                    writel(w, h->base + DATA_BUFF);
                } else {
                    w = readl(h->base + DATA_BUFF);
                    __builtin_memcpy(p, &w, 4);
                }
                p += 4;
            }
        }
    }
    /* Transfer complete (includes the auto CMD12 / card busy for writes). */
    uint64_t t0 = uptime_us();
    while (!(rd(h, INT_STATUS) & IS_TC)) {
        if (rd(h, INT_STATUS) & IS_DATA_ERR) {
            ksnprintf(h->last_err, sizeof(h->last_err), "data error at end INT=%08lx",
                      (unsigned long)rd(h, INT_STATUS));
            LOGE("%s: data error at completion INT_STATUS=0x%08lx", h->name,
                 (unsigned long)rd(h, INT_STATUS));
            return -1;
        }
        if (uptime_us() - t0 > 2000) msleep(1);
        if (uptime_us() - t0 > BUSY_TIMEOUT_US) {
            ksnprintf(h->last_err, sizeof(h->last_err), "transfer-complete timeout");
            LOGE("%s: transfer-complete timeout (INT=0x%08lx PRES=0x%08lx)", h->name,
                 (unsigned long)rd(h, INT_STATUS), (unsigned long)rd(h, PRES_STATE));
            h->n_timeouts++;
            return -1;
        }
    }
    if (d->write) h->bytes_written += (uint64_t)d->blksz * d->blocks;
    else          h->bytes_read += (uint64_t)d->blksz * d->blocks;
    return 0;
}

int usdhc_cmd(struct usdhc *h, struct mmc_cmd *cmd, struct mmc_data *data)
{
    h->n_cmds++;
    uint32_t inhibit = PS_CIHB | ((data || cmd->rsp == MMC_RSP_R1B) ? PS_CDIHB : 0);
    if (!WAIT_UNTIL(!(rd(h, PRES_STATE) & inhibit), CMD_TIMEOUT_US)) {
        LOGE("%s: CMD%u: controller busy (PRES=0x%08lx)", h->name, cmd->opcode,
             (unsigned long)rd(h, PRES_STATE));
        usdhc_reset_lines(h);
        h->n_errors++;
        return -1;
    }
    wr(h, INT_STATUS, 0xFFFFFFFFu);

    uint32_t xfr = (uint32_t)cmd->opcode << 24;
    switch (cmd->rsp) {
    case MMC_RSP_R1:  xfr |= XT_RSP_48 | XT_CCCEN | XT_CICEN; break;
    case MMC_RSP_R1B: xfr |= XT_RSP_48_BUSY | XT_CCCEN | XT_CICEN; break;
    case MMC_RSP_R2:  xfr |= XT_RSP_136 | XT_CCCEN; break;
    case MMC_RSP_R3:  xfr |= XT_RSP_48; break;
    default: break;
    }
    if (cmd->opcode == 12)
        xfr |= XT_ABORT;

    uint32_t mix = rd(h, MIX_CTRL) & ~0xFFu;
    if (data) {
        xfr |= XT_DPSEL;
        wr(h, BLK_ATT, (data->blocks << 16) | data->blksz);
        uint32_t wml = pio_wml(data->blksz / 4);
        wr(h, WTMK_LVL, (8u << 24) | (wml << 16) | (8u << 8) | wml);
        if (!data->write) mix |= MC_DTDSEL;
        if (data->blocks > 1) {
            mix |= MC_MSBSEL | MC_BCEN;
            if (cmd->opcode == 18 || cmd->opcode == 25)
                mix |= MC_AC12EN;
        }
    }
    wr(h, MIX_CTRL, mix);
    wr(h, CMD_ARG, cmd->arg);
    wr(h, CMD_XFR_TYP, xfr);

    uint64_t t0 = uptime_us();
    uint32_t st;
    for (;;) {
        st = rd(h, INT_STATUS);
        if (st & (IS_CC | IS_CMD_ERR))
            break;
        if (uptime_us() - t0 > CMD_TIMEOUT_US) {
            st |= IS_CTOE;
            break;
        }
    }
    if (st & IS_CMD_ERR) {
        if (st & IS_CTOE) h->n_timeouts++;
        else h->n_errors++;
        ksnprintf(h->last_err, sizeof(h->last_err), "CMD%u %s INT=%08lx", cmd->opcode,
                  (st & IS_CTOE) ? "timeout" : "error", (unsigned long)st);
        uint32_t nerr = h->n_errors + h->n_timeouts;
        if (nerr <= 20 || nerr % 1000 == 0)          /* a stuck card must not flood the log */
            LOGD("%s: CMD%u arg=0x%08lx failed: INT_STATUS=0x%08lx%s (%lu failures)", h->name, cmd->opcode,
                 (unsigned long)cmd->arg, (unsigned long)st, (st & IS_CTOE) ? " (timeout)" : "", (unsigned long)nerr);
        usdhc_reset_lines(h);
        return (st & IS_CTOE) ? -2 : -1;
    }

    if (cmd->rsp == MMC_RSP_R2) {
        uint32_t r0 = rd(h, CMD_RSP0), r1 = rd(h, CMD_RSP1);
        uint32_t r2 = rd(h, CMD_RSP2), r3 = rd(h, CMD_RSP3);
        cmd->resp[0] = (r3 << 8) | (r2 >> 24);
        cmd->resp[1] = (r2 << 8) | (r1 >> 24);
        cmd->resp[2] = (r1 << 8) | (r0 >> 24);
        cmd->resp[3] = r0 << 8;
    } else if (cmd->rsp != MMC_RSP_NONE) {
        cmd->resp[0] = rd(h, CMD_RSP0);
    }

    if (data) {
        if (pio_transfer(h, data) < 0) {
            h->n_errors++;
            usdhc_reset_lines(h);
            return -1;
        }
    } else if (cmd->rsp == MMC_RSP_R1B) {
        if (!WAIT_UNTIL(rd(h, PRES_STATE) & PS_DAT0, BUSY_TIMEOUT_US)) {
            LOGE("%s: CMD%u: card stayed busy", h->name, cmd->opcode);
            h->n_timeouts++;
            return -1;
        }
    }
    wr(h, INT_STATUS, 0xFFFFFFFFu);
    return 0;
}
