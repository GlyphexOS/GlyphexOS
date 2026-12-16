/*
 * GlyphexOS - Realtek RTL8189FS Wi-Fi (RTL8188F core on SDIO, uSDHC3).
 *
 * Power: GPIO4_IO29 (3V3 switch, active high), reset GPIO5_IO00 (active low).
 *
 * Bring-up follows the Realtek rtl8189fs driver Kobo ships (8189fs.ko):
 *   power sequence CARDDIS -> CARDEMU -> ACT, firmware download (the stock
 *   firmware and MAC/BB/AGC/RF tables are extracted from 8189fs.ko into
 *   /lib/firmware/rtl8189fs.bin by tools/extract-wifi.py), queue and page
 *   setup, eFuse (MAC address, TX power), channel and filters.
 * TX: 40-byte descriptor + 802.11 frame written to the high (management) or
 *   low (data) TX FIFO with CMD53; fixed rates with hardware fallback.
 * RX: polled RX request (SDIO HISR) -> CMD53 read of the RX FIFO; 24-byte
 *   descriptor, PHY status, frame. CCMP en/decryption runs in the chip (CAM).
 *
 * Every step logs what it read; failures say which step and register.
 */
#define LOG_TAG "wifi"
#include <glyphex/rtl8189.h>
#include <glyphex/soc.h>
#include <glyphex/mmc.h>
#include <glyphex/gpio.h>
#include <glyphex/pinmux.h>
#include <glyphex/imx6sll.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>
#include "FreeRTOS.h"
#include "task.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static struct usdhc host3;
static bool host_ready, powered;
volatile bool wl_cancel;            /* set by the manager to stop a power-on in progress */
static kmutex_t io_lock;
static uint8_t rx_seq;
static uint8_t *fwblob;
static size_t fwblob_len;
static uint32_t st_tx, st_rx, st_txerr, st_rxdrop;
static uint32_t rf18;               /* shadow of RF reg 0x18 (channel / bandwidth) */
static uint8_t txpwr_cck[14], txpwr_ofdm[14];
static uint32_t rcr_link;
static uint8_t dm_igi = 0x20, dm_cck_th;   /* gain control state (wl_dm_watchdog) */
static uint8_t xtal_cap = 0x20;

/* ------------------------------------------------------------ registers */

#define REG_SYS_FUNC_EN   0x0002
#define REG_APS_FSMCO     0x0004
#define REG_RF_CTRL       0x001F
#define REG_EFUSE_CTRL    0x0030
#define REG_MCUFWDL       0x0080
#define REG_SYS_CFG       0x00F0
#define REG_CR            0x0100
#define REG_PBP           0x0104
#define REG_TRXDMA_CTRL   0x010C
#define REG_TRXFF_BNDY    0x0114
#define REG_RQPN          0x0200
#define REG_TDECTRL       0x0208
#define REG_RQPN_NPQ      0x0214
#define REG_AUTO_LLT      0x0224
#define REG_FWHW_TXQ_CTRL 0x0420
#define REG_HWSEQ_CTRL    0x0423
#define REG_BCNQ_BDNY     0x0424
#define REG_MGQ_BDNY      0x0425
#define REG_SPEC_SIFS     0x0428
#define REG_RETRY_LIMIT   0x042A
#define REG_RRSR          0x0440
#define REG_LBK_BF_HD     0x045D
#define REG_EDCA_VO       0x0500
#define REG_EDCA_VI       0x0504
#define REG_EDCA_BE       0x0508
#define REG_EDCA_BK       0x050C
#define REG_TXPAUSE       0x0522
#define REG_BCN_CTRL      0x0550
#define REG_USTIME_TSF    0x055C
#define REG_USTIME_EDCA   0x0638
#define REG_RCR           0x0608
#define REG_RX_DRVINFO_SZ 0x060F
#define REG_MACID         0x0610
#define REG_BSSID         0x0618
#define REG_MAR           0x0620
#define REG_MAC_SPEC_SIFS 0x063A
#define REG_ACKTO         0x0640
#define REG_CAMCMD        0x0670
#define REG_CAMWRITE      0x0674
#define REG_SECCFG        0x0680
#define REG_RXFLTMAP0     0x06A0
#define REG_RXFLTMAP1     0x06A2
#define REG_RXFLTMAP2     0x06A4
#define FW_START          0x1000

/* SDIO local registers (device id 0) */
#define SDIO_TX_CTRL      0x0000
#define SDIO_HIMR         0x0014
#define SDIO_HISR         0x0018
#define SDIO_RX0_REQ_LEN  0x001C
#define SDIO_FREE_TXPG    0x0020
#define SDIO_HSUS_CTRL    0x0086

#define DEV_LOCAL 0
#define DEV_HIQ   4
#define DEV_MIQ   5
#define DEV_LOQ   6
#define DEV_RX0   7
#define DEV_IOREG 8

#define TXDESC 40
#define RXDESC 24
#define TOTAL_PAGES  0xF0          /* stock: HPQ 12 + LPQ 2 + NPQ 2 + public 0xE0; pages above are the firmware's */
#define NUM_HPQ 0x0C
#define NUM_LPQ 0x02
#define NUM_NPQ 0x02
#define RX_BNDY 0x3F7F

/* ------------------------------------------------------------ SDIO access */

static uint32_t ftaddr(int dev, uint32_t off)
{
    switch (dev) {
    case DEV_LOCAL: return off & 0x0FFF;
    case DEV_HIQ: case DEV_MIQ: case DEV_LOQ: return ((uint32_t)dev << 13) | (off & 0x1FFF);
    case DEV_RX0: return ((uint32_t)dev << 13) | (off & 0x3);
    default: return (8u << 13) | (off & 0x7FFF);
    }
}

static int cmd52(uint32_t addr, bool write, uint8_t in, uint8_t *out)
{
    struct mmc_cmd c = { .opcode = 52, .rsp = MMC_RSP_R1,
                         .arg = ((uint32_t)write << 31) | (1u << 28) | ((addr & 0x1FFFF) << 9) | in };
    int r = usdhc_cmd(&host3, &c, NULL);
    if (r < 0) return r;
    if (c.resp[0] & 0xCB00) return -5;
    if (out) *out = (uint8_t)c.resp[0];
    return 0;
}

/* After a failed CMD53 the card may still be in its data state (every
 * further command then times out). The SDIO way out is CCCR "I/O abort"
 * (register 0x06, function number) followed by a host line reset. */
static uint32_t cmd53_errors;
static void sdio_abort(void)
{
    struct mmc_cmd c = { .opcode = 52, .rsp = MMC_RSP_R1, .arg = (1u << 31) | (0x06 << 9) | 0x01 };
    usdhc_cmd(&host3, &c, NULL);
    usdhc_reset_lines(&host3);
}

/* CMD53, function 1, incrementing address; byte mode up to 512, else 512-byte blocks */
static int cmd53(uint32_t addr, bool write, void *buf, uint32_t len)
{
    len = (len + 3) & ~3u;
    struct mmc_data d = { .buf = buf, .write = write };
    uint32_t arg = ((uint32_t)write << 31) | (1u << 28) | (1u << 26) | ((addr & 0x1FFFF) << 9);
    if (len <= 512) { d.blksz = len; d.blocks = 1; arg |= len == 512 ? 0 : len; }
    else { len = (len + 511) & ~511u; d.blksz = 512; d.blocks = len / 512; arg |= (1u << 27) | d.blocks; }
    struct mmc_cmd c = { .opcode = 53, .rsp = MMC_RSP_R1, .arg = arg };
    int r = usdhc_cmd(&host3, &c, &d);
    if (r == 0 && (c.resp[0] & 0xCB00)) r = -5;
    if (r < 0) {
        if (++cmd53_errors <= 5 || cmd53_errors % 500 == 0)
            LOGW("CMD53 %s %lu bytes at 0x%05lx failed (%d), %lu so far", write ? "write" : "read", (unsigned long)len,
                 (unsigned long)addr, r, (unsigned long)cmd53_errors);
        sdio_abort();
    }
    return r;
}

/* Host test build (tools/tests/wl_trace.c): log every register / RF write
 * in the format of the stock-driver emulation, to diff the two inits. */
#ifdef WL_TRACE
void wl_trace(const char *fmt, ...);
static int trace_depth;
#define TRACE(...) do { if (!trace_depth) wl_trace(__VA_ARGS__); } while (0)
#define TRACE_IN() (trace_depth++)
#define TRACE_OUT() (trace_depth--)
#else
#define TRACE(...) do { } while (0)
#define TRACE_IN() do { } while (0)
#define TRACE_OUT() do { } while (0)
#endif

static uint8_t rd8(uint32_t a)
{
    uint8_t v = 0;
    if (cmd52(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), false, 0, &v) < 0) LOGD("read8 0x%04lx failed", (unsigned long)a);
    return v;
}
static void wr8(uint32_t a, uint8_t v)
{
    TRACE("W8 %05lx = %02x", (unsigned long)(a & 0xFFFFF), v);
    if (cmd52(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), true, v, NULL) < 0) LOGD("write8 0x%04lx failed", (unsigned long)a);
}
#define LOCAL(x) (0x10000u | (x))      /* address flag: SDIO local register */

/* Like the Realtek driver: block transfers (CMD53) only once the MAC is
 * powered, and never for MAC registers below 0x100; otherwise byte CMD52s.
 * (0.4.0 sent a CMD53 before power-on: the chip never delivered the data and
 * every later CMD53 timed out.) */
static bool mac_on;
static bool use_cmd53(uint32_t a)
{
    if (!mac_on) return false;
    if (!(a >> 16) && (a & 0xFFFF) < 0x100) return false;
    return true;
}
/* 32-bit reads like the stock sdio_read32: CMD53 above 0xFF once the MAC is
 * on. (0.4.1-0.4.4 read the baseband with CMD52 bytes because CMD53 reads
 * "timed out" - that was the host driver's PIO bug, fixed in usdhc.c.) */
static bool read_cmd53(uint32_t a)
{
    return use_cmd53(a);
}

static uint32_t rd32(uint32_t a)
{
    uint32_t v = 0;
    if (!read_cmd53(a) || cmd53(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), false, &v, 4) < 0)
        v = (uint32_t)rd8(a) | (uint32_t)rd8(a + 1) << 8 | (uint32_t)rd8(a + 2) << 16 | (uint32_t)rd8(a + 3) << 24;
    return v;
}
static void wr32(uint32_t a, uint32_t v)
{
    TRACE("W32 %05lx = %08lx", (unsigned long)(a & 0xFFFFF), (unsigned long)v);
    TRACE_IN();
    if (!use_cmd53(a) || cmd53(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), true, &v, 4) < 0) {
        wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8)); wr8(a + 2, (uint8_t)(v >> 16)); wr8(a + 3, (uint8_t)(v >> 24));
    }
    TRACE_OUT();
}
static uint16_t rd16(uint32_t a) { return (uint16_t)(rd8(a) | rd8(a + 1) << 8); }
static void wr16(uint32_t a, uint16_t v)
{
    TRACE("W16 %05lx = %04x", (unsigned long)(a & 0xFFFFF), v);
    TRACE_IN();
    wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8));
    TRACE_OUT();
}

static bool poll8(uint32_t a, uint8_t mask, uint8_t want, uint32_t ms)
{
    uint64_t t0 = uptime_us();
    while ((rd8(a) & mask) != want) {
        if (uptime_us() - t0 > (uint64_t)ms * 1000) return false;
        udelay(50);
    }
    return true;
}

/* BB (baseband) registers are 32-bit MAC-space registers; RF via the 3-wire LSSI port */
static void bb_write(uint32_t a, uint32_t v) { wr32(a, v); }
static void bb_set(uint32_t a, uint32_t mask, uint32_t v)
{
    uint32_t cur = rd32(a);
    int sh = __builtin_ctz(mask);
    wr32(a, (cur & ~mask) | ((v << sh) & mask));
}
static void rf_write(uint32_t reg, uint32_t v)
{
    TRACE("RF0 %02lx = %05lx", (unsigned long)(reg & 0xFF), (unsigned long)(v & 0xFFFFF));
    TRACE_IN();
    bb_write(0x840, (((reg & 0xFF) << 20) | (v & 0xFFFFF)) & 0x0FFFFFFF);
    udelay(1);
    if ((reg & 0xFF) == 0x18) rf18 = v & 0xFFFFF;
    TRACE_OUT();
}

/* RF read-back through the LSSI port (phy_RFSerialRead_8188F): the read
 * address goes into HSSI parameter 2 with an edge on bit 31; the value
 * comes back in 0x8A0 (or 0x8B8 when the PI interface is selected). */
static uint32_t rf_read(uint32_t reg)
{
    TRACE_IN();
    uint32_t p2 = rd32(0x824);
    wr32(0x824, p2 & ~0x80000000u);
    udelay(10);
    wr32(0x824, (p2 & ~0x7F800000u) | ((reg & 0xFF) << 23) | 0x80000000u);
    udelay(100);
    wr32(0x824, p2 | 0x80000000u);
    udelay(10);
    bool pi = rd32(0x820) & 0x100;
    uint32_t v = rd32(pi ? 0x8B8 : 0x8A0) & 0xFFFFF;
    TRACE_OUT();
    return v;
}

/* ------------------------------------------------------------ firmware blob */

static const uint8_t *blob(const char *name, uint32_t *len)
{
    if (!fwblob || fwblob_len < 12 || memcmp(fwblob, "GXWF", 4)) return NULL;
    uint32_t count;
    memcpy(&count, fwblob + 8, 4);
    size_t p = 12;
    for (uint32_t i = 0; i < count && p + 28 <= fwblob_len; i++) {
        uint32_t l;
        memcpy(&l, fwblob + p + 24, 4);
        if (!strncmp((const char *)fwblob + p, name, 24)) { *len = l; return fwblob + p + 28; }
        p += 28 + ((l + 3) & ~3u);
    }
    return NULL;
}

static int load_blob(char *err, size_t n)
{
    if (fwblob) return 0;
    struct stat st;
    if (vfs_stat(WL_FW_PATH, &st) < 0) {
        ksnprintf(err, n, "firmware %s is missing (rebuild the image with stock-firmware/)", WL_FW_PATH);
        return -1;
    }
    fwblob = malloc(64 * 1024);
    ssize_t r = fwblob ? vfs_read_file(WL_FW_PATH, fwblob, 64 * 1024) : -1;
    if (r < 64) { free(fwblob); fwblob = NULL; ksnprintf(err, n, "cannot read %s", WL_FW_PATH); return -1; }
    fwblob_len = (size_t)r;
    LOGI("firmware file %s: %lu bytes", WL_FW_PATH, (unsigned long)r);
    return 0;
}

/* ------------------------------------------------------------ init tables */

/* Realtek table conditions: a word with bit 31 starts IF/ELSE IF/ELSE/ENDIF,
 * bit 30 carries the comparison. We are: SDIO interface, normal board. */
/* phydm check_positive(): the tables have branches per chip cut (A..)
 * and interface. 0.4.x ignored the cut and loaded the cut-A RF gain values
 * (RF 0x35/0x36/0x51/0x53) into this cut-B chip. */
static uint8_t chip_cut;               /* SYS_CFG[15:12]: 0 = A, 1 = B, ... */
static bool cond_true(uint32_t c1)
{
    uint32_t cut = chip_cut == 0 ? 15 : chip_cut;
    uint32_t drv = cut << 24 | 0x04u << 16 /* platform CE */ | 15u << 12 /* package: default */ |
                   0x04u << 8 /* SDIO */ | 0x00 /* board type */;
    if ((c1 & 0x0000F000) && (c1 & 0x0000F000) != (drv & 0x0000F000)) return false;
    if ((c1 & 0x0F000000) && (c1 & 0x0F000000) != (drv & 0x0F000000)) return false;
    uint32_t c = c1 & 0x00FF0FFF, d = drv & 0x00FF0FFF;
    return (c & d) == c;
}

static int run_table(const char *name, int kind)    /* 0 MAC (8-bit), 1 BB, 2 AGC, 3 RF */
{
    uint32_t len;
    const uint8_t *t = blob(name, &len);
    if (!t) { LOGE("table %s missing in %s", name, WL_FW_PATH); return -1; }
    uint32_t n = len / 4, writes = 0;
    bool matched = true, skipped = false;
    uint32_t pre = 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        uint32_t v1, v2;
        memcpy(&v1, t + 4 * i, 4);
        memcpy(&v2, t + 4 * i + 4, 4);
        if (v1 & 0x80000000u) {                    /* condition word */
            uint32_t c = (v1 >> 28) & 3;
            if (c == 3) { matched = true; skipped = false; }               /* ENDIF */
            else if (c == 2) { matched = !skipped; }                       /* ELSE */
            else {                                                         /* IF / ELSE IF */
                pre = v1;
                if (v2 & 0x40000000u) {
                    if (!skipped && cond_true(pre)) { matched = true; skipped = true; }
                    else matched = false;
                }
            }
            continue;
        }
        if (v1 & 0x40000000u) {                    /* comparison word (older format) */
            if (!skipped && cond_true(pre)) { matched = true; skipped = true; } else matched = false;
            continue;
        }
        if (!matched) continue;
        if (kind == 0) { wr8(v1, (uint8_t)v2); writes++; continue; }
        if (v1 >= 0xF9 && v1 <= 0xFE) {           /* delays */
            static const uint32_t us[] = { 1, 5, 50, 1000, 5000, 50000 };
            uint32_t d = us[v1 - 0xF9];
            if (d >= 1000) msleep(d / 1000); else udelay(d);
            continue;
        }
        if (kind == 3) { if (v1 == 0xFFE) msleep(50); else rf_write(v1, v2); }
        else bb_write(v1, v2);
        writes++;
    }
    LOGI("table %s: %lu writes", name, (unsigned long)writes);
    return 0;
}

/* ------------------------------------------------------------ power, firmware */

static int card_enable(char *err, size_t n)
{
    /* CARDDIS -> CARDEMU */
    wr8(LOCAL(SDIO_HSUS_CTRL), rd8(LOCAL(SDIO_HSUS_CTRL)) & ~0x01);
    if (!poll8(LOCAL(SDIO_HSUS_CTRL), 0x02, 0x02, 100)) {
        ksnprintf(err, n, "chip did not leave suspend (SDIO 0x86=0x%02x)", rd8(LOCAL(SDIO_HSUS_CTRL)));
        return -1;
    }
    wr8(0x05, rd8(0x05) & ~(0x08 | 0x10));
    wr8(0xC4, rd8(0xC4) & ~0x10);                /* vendor table: 0xC4[4] = 0 */
    /* CARDEMU -> ACT */
    wr8(0x05, rd8(0x05) & ~0x04);
    if (!poll8(0x06, 0x02, 0x02, 100)) { ksnprintf(err, n, "power not ready (0x06=0x%02x)", rd8(0x06)); return -1; }
    wr8(0x05, rd8(0x05) & ~0x80);
    wr8(0x05, rd8(0x05) & ~0x08);
    wr8(0x05, rd8(0x05) | 0x01);
    if (!poll8(0x05, 0x01, 0x00, 100)) { ksnprintf(err, n, "MAC power-on timed out (0x05=0x%02x)", rd8(0x05)); return -1; }
    wr8(0x27, 0x35);
    LOGI("power sequence done: APS_FSMCO=0x%08lx SYS_CFG=0x%08lx", (unsigned long)rd32(REG_APS_FSMCO),
         (unsigned long)rd32(REG_SYS_CFG));
    return 0;
}

/* The vendor's sdio_power_on_check: REG_CR read with CMD52 bytes and with
 * one CMD53 must agree, and a CMD53 write/read of 0x1B8 must round-trip. */
static int power_on_check(char *err, size_t n)
{
    uint32_t b = (uint32_t)rd8(REG_CR) | (uint32_t)rd8(REG_CR + 1) << 8 | (uint32_t)rd8(REG_CR + 2) << 16 |
                 (uint32_t)rd8(REG_CR + 3) << 24;
    if ((b & 0xFF) == 0xEA) { ksnprintf(err, n, "chip did not power on (REG_CR=0x%08lx)", (unsigned long)b); return -1; }
    uint32_t w = 0;
    int r = cmd53(ftaddr(DEV_IOREG, REG_CR), false, &w, 4);
    uint32_t t = 0x12345678, back = 0;
    int r2 = r == 0 ? cmd53(ftaddr(DEV_IOREG, 0x1B8), true, &t, 4) : -1;
    int r3 = r2 == 0 ? cmd53(ftaddr(DEV_IOREG, 0x1B8), false, &back, 4) : -1;
    LOGI("SDIO check: REG_CR byte reads 0x%08lx, block read 0x%08lx (%d); 0x1B8 test %s (read 0x%08lx)",
         (unsigned long)b, (unsigned long)w, r, r3 == 0 && back == 0x12345678 ? "passed" : "FAILED", (unsigned long)back);
    if (r || w != b || r3 || back != 0x12345678) {
        ksnprintf(err, n, "SDIO block transfers do not work (REG_CR 0x%08lx vs 0x%08lx)", (unsigned long)b, (unsigned long)w);
        return -1;
    }
    return 0;
}

static void card_disable(void)
{
    wr8(0x1F, 0);                                /* RF off */
    wr8(0x4E, rd8(0x4E) & ~0x80);
    wr8(0x27, 0x34);
    wr8(0x05, rd8(0x05) | 0x02);                 /* MAC off by the state machine */
    poll8(0x05, 0x02, 0x00, 100);
    wr8(0x07, 0x00);
    wr8(0x05, (rd8(0x05) & ~0x18) | 0x08);       /* enable WL suspend */
    wr8(LOCAL(SDIO_HSUS_CTRL), rd8(LOCAL(SDIO_HSUS_CTRL)) | 0x01);
    poll8(LOCAL(SDIO_HSUS_CTRL), 0x02, 0x00, 100);
}

static int fw_download(char *err, size_t n)
{
    uint32_t len;
    const uint8_t *fw = blob("FW_NIC", &len);
    if (!fw) { ksnprintf(err, n, "no firmware in %s", WL_FW_PATH); return -1; }
    uint16_t sig = (uint16_t)(fw[0] | fw[1] << 8);
    LOGI("firmware: signature 0x%04x version %u.%u, %lu bytes", sig, fw[4] | fw[5] << 8, fw[6], (unsigned long)len);
    if ((sig & 0xFFF0) == 0x88F0) { fw += 32; len -= 32; }
    /* a firmware still running from the boot loader: reset the MCU */
    if (rd8(REG_MCUFWDL) & 0x80) {
        wr8(REG_MCUFWDL, 0);
        wr8(REG_SYS_FUNC_EN + 1, rd8(REG_SYS_FUNC_EN + 1) & ~0x04);
        wr8(REG_SYS_FUNC_EN + 1, rd8(REG_SYS_FUNC_EN + 1) | 0x04);
        LOGI("firmware: reset the running MCU");
    }
    for (int attempt = 1; attempt <= 2; attempt++) {
        wr8(REG_MCUFWDL, rd8(REG_MCUFWDL) | 0x01);              /* download enable */
        wr8(REG_MCUFWDL + 2, rd8(REG_MCUFWDL + 2) & 0xF7);
        uint32_t off = 0;
        int failed = 0;
        for (uint32_t page = 0; off < len; page++) {
            wr8(REG_MCUFWDL + 2, (uint8_t)((rd8(REG_MCUFWDL + 2) & 0xF8) | (page & 7)));
            uint32_t chunk = MIN(4096u, len - off);
            for (uint32_t i = 0; i < chunk && failed < 4 && !wl_cancel; i += 4) {
                uint32_t w = 0;
                memcpy(&w, fw + off + i, MIN(4u, chunk - i));
                if (cmd53(ftaddr(DEV_IOREG, FW_START + i), true, &w, 4) < 0) failed++;
            }
            off += chunk;
            if (failed >= 4 || wl_cancel) break;
        }
        wr8(REG_MCUFWDL, rd8(REG_MCUFWDL) & ~0x01);             /* download disable */
        if (wl_cancel) { ksnprintf(err, n, "cancelled"); return -1; }
        if (failed >= 4) { LOGW("firmware attempt %d: block writes fail, stopped after page %lu", attempt,
                                (unsigned long)(off / 4096)); continue; }
        /* checksum report, then MCU free to go */
        uint64_t t0 = uptime_us();
        while (!(rd32(REG_MCUFWDL) & 0x04) && uptime_us() - t0 < 200000) udelay(100);
        uint32_t v = rd32(REG_MCUFWDL);
        if (!(v & 0x04)) { LOGW("firmware attempt %d: no checksum report (MCUFWDL=0x%08lx, %d write errors)", attempt,
                                (unsigned long)v, failed); continue; }
        v = (v | 0x02) & ~0x40;
        wr32(REG_MCUFWDL, v);
        wr8(REG_SYS_FUNC_EN + 1, rd8(REG_SYS_FUNC_EN + 1) & ~0x04);   /* self reset: the MCU starts the firmware */
        wr8(REG_SYS_FUNC_EN + 1, rd8(REG_SYS_FUNC_EN + 1) | 0x04);
        t0 = uptime_us();
        while (!(rd32(REG_MCUFWDL) & 0x40) && uptime_us() - t0 < 500000) msleep(2);
        v = rd32(REG_MCUFWDL);
        if (v & 0x40) { LOGI("firmware running (MCUFWDL=0x%08lx, attempt %d)", (unsigned long)v, attempt); return 0; }
        LOGW("firmware attempt %d: did not start (MCUFWDL=0x%08lx)", attempt, (unsigned long)v);
    }
    ksnprintf(err, n, "firmware did not start (MCUFWDL=0x%08lx)", (unsigned long)rd32(REG_MCUFWDL));
    return -1;
}

/* ------------------------------------------------------------ eFuse */

static uint8_t efuse_phys(uint16_t a)
{
    wr8(REG_EFUSE_CTRL + 1, (uint8_t)a);
    wr8(REG_EFUSE_CTRL + 2, (uint8_t)(((a >> 8) & 0x03) | (rd8(REG_EFUSE_CTRL + 2) & 0xFC)));
    wr8(REG_EFUSE_CTRL + 3, rd8(REG_EFUSE_CTRL + 3) & 0x7F);
    for (int i = 0; i < 1000 && !(rd8(REG_EFUSE_CTRL + 3) & 0x80); i++) udelay(10);
    return rd8(REG_EFUSE_CTRL);
}

/* the logical 512-byte map from the 256 physical bytes (header + enabled words) */
static void efuse_map(uint8_t map[512])
{
    memset(map, 0xFF, 512);
    uint16_t p = 0;
    int sections = 0;
    while (p < 256) {
        uint8_t h = efuse_phys(p++);
        if (h == 0xFF) break;
        uint16_t off;
        uint8_t wren;
        if ((h & 0x1F) == 0x0F) {
            uint8_t h2 = efuse_phys(p++);
            if ((h2 & 0x0F) == 0x0F) continue;
            off = (uint16_t)(((h & 0xE0) >> 5) | ((h2 & 0xF0) >> 1));
            wren = h2 & 0x0F;
        } else {
            off = h >> 4;
            wren = h & 0x0F;
        }
        for (int w = 0; w < 4; w++) {
            if (wren & (1 << w)) continue;
            uint16_t la = (uint16_t)(off * 8 + w * 2);
            uint8_t lo = efuse_phys(p++), hi = efuse_phys(p++);
            if (la + 1 < 512) { map[la] = lo; map[la + 1] = hi; }
        }
        sections++;
    }
    LOGI("eFuse: %d sections, %u bytes used", sections, p);
}

static void read_efuse(uint8_t mac[6])
{
    static uint8_t map[512];
    efuse_map(map);
    memcpy(mac, map + 0x11A, 6);
    bool valid = !(mac[0] & 1) && memcmp(mac, "\xff\xff\xff\xff\xff\xff", 6) && memcmp(mac, "\0\0\0\0\0\0", 6);
    if (!valid) {
        const struct soc_info *si = soc_info();
        uint8_t m[6] = { 0x02, 0x4b, (uint8_t)(si->uid[0] >> 24), (uint8_t)(si->uid[0] >> 16), (uint8_t)(si->uid[0] >> 8),
                         (uint8_t)si->uid[0] };
        memcpy(mac, m, 6);
        LOGW("eFuse has no MAC address; using locally administered %02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3],
             m[4], m[5]);
    }
    /* TX power: CCK groups at 0x10, HT40 1S groups at 0x16, diffs at 0x1B */
    static const uint8_t group[14] = { 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 5 };
    int8_t ofdm_diff = (int8_t)((map[0x1B] & 0x0F) << 4) >> 4;
    if (map[0x1B] == 0xFF) ofdm_diff = 2;
    for (int ch = 0; ch < 14; ch++) {
        uint8_t c = map[0x10 + group[ch]], h = map[0x16 + MIN(group[ch], 4)];
        txpwr_cck[ch] = c == 0xFF ? 0x20 : MIN(c, 0x3F);
        int o = (h == 0xFF ? 0x20 : h) + ofdm_diff;
        txpwr_ofdm[ch] = (uint8_t)CLAMP(o, 0, 0x3F);
    }
    xtal_cap = map[0xB8] == 0xFF ? 0x20 : (map[0xB8] & 0x3F);
    LOGI("eFuse: MAC %02x:%02x:%02x:%02x:%02x:%02x, TX power ch1 CCK %u OFDM %u, ch11 CCK %u OFDM %u, xtal 0x%02x",
         mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], txpwr_cck[0], txpwr_ofdm[0], txpwr_cck[10], txpwr_ofdm[10],
         map[0xB8]);
}

static void set_txpower(int ch)
{
    uint32_t c = txpwr_cck[ch - 1], o = txpwr_ofdm[ch - 1];
    uint32_t c4 = c | c << 8 | c << 16 | c << 24, o4 = o | o << 8 | o << 16 | o << 24;
    bb_set(0xE08, 0x0000FF00, c);            /* CCK 1M */
    bb_set(0x86C, 0xFFFFFF00, c4 & 0xFFFFFF);  /* CCK 2, 5.5, 11M */
    bb_write(0xE00, o4);                     /* OFDM 6..18M */
    bb_write(0xE04, o4);                     /* OFDM 24..54M */
    bb_write(0xE10, o4);                     /* MCS0..3 */
    bb_write(0xE14, o4);                     /* MCS4..7 */
}

/* ------------------------------------------------------------ MAC setup */

/* phy_PostSetBwMode8188F + PHY_RF6052SetBandwidth8188F for 20 MHz. The
 * stock driver runs both on every channel change; the RF part sets the
 * receive filter / ADC (the RF table leaves the 40 MHz values 0x87 = 0x25,
 * 0xDF = 0x180: 0.4.x received frames but decoded none - 163 OFDM CRC
 * errors, 0 good in the 0.4.3 log). */
static void set_bw20(void)
{
    bb_set(0x800, 0x00000001, 0); bb_set(0x900, 0x00000001, 0);
    bb_set(0x800, 0x00000700, 7); bb_set(0x800, 0x00007000, 5);
    bb_set(0xCE4, 0xC0000000, 0); bb_set(0xCE4, 0x30000000, 1);
    bb_set(0xC10, 0x30000000, 1);
    bb_set(0x954, 0x00080000, 0); bb_set(0x954, 0x00F00000, 3);
    rf18 |= 0xC00;
    rf_write(0x18, rf18);
    rf_write(0x87, 0x65);
    rf_write(0x1C, 0x00);
    rf_write(0xDF, 0x140);
    rf_write(0x1B, 0xC6C);
}

/* phy_SpurCalibration_8188F: channels 5-8, 11, 13, 14 can have a spur from
 * the crystal; the power at the spur frequency is measured and, above 22,
 * a notch filter (CSI mask) is put on it. */
static void spur_calibration(int ch)
{
    static const uint32_t probe[7] = { 0xFCCD, 0xFC4D, 0xFFCD, 0xFF4D, 0xFCCD, 0xFF9A, 0xFDCD };
    int idx = ch == 5 ? 0 : ch == 6 ? 1 : ch == 7 ? 2 : ch == 8 ? 3 : ch == 13 ? 4 : ch == 14 ? 5 : ch == 11 ? 6 : -1;
    uint32_t r948 = rd32(0x948);
    bool path = (r948 & 0x40) ? ((rd32(0x864) >> 3) & 7) == 1 : !(r948 & 0x200);
    uint32_t psd = 0;
    if (idx >= 0 && path) {
        uint32_t igi = rd32(0xC50) & 0x7F;
        bb_set(0x800, 0x01000000, 0);                       /* CCK off while measuring */
        bb_set(0xC50, 0x7F, 0x30);
        wr32(0x88C, 0xCCF000C0);
        wr32(0x808, probe[idx]);
        wr32(0x808, probe[idx] | 0x400000);
        msleep(30);
        psd = rd32(0x8B4);
        wr32(0x808, probe[idx]);
        wr32(0x88C, 0xCCC000C0);
        bb_set(0x800, 0x01000000, 1);
        bb_set(0xC50, 0x7F, igi);
    }
    if (idx < 0 || !path || psd < 22) {
        bb_set(0xC40, 0x200, 0);
        bb_set(0xD2C, 0x10000000, 0);
        return;
    }
    uint32_t pos = 0, d40 = 0, d44 = 0, d48 = 0, d4c = 0;
    switch (ch) {
    case 5: case 13: pos = 11; d40 = 0x06000000; break;
    case 6: pos = 4; d40 = 0x600; break;
    case 7: pos = 3; d4c = 0x06000000; break;
    case 8: pos = 10; d4c = 0x380; break;
    case 11: pos = 25; d44 = 0x04000000; break;
    case 14: pos = 5; d4c = 0x180000; break;
    }
    bb_set(0xC40, 0x1F000000, pos);
    bb_set(0xC40, 0x200, 1);
    wr32(0xD40, d40); wr32(0xD44, d44); wr32(0xD48, d48); wr32(0xD4C, d4c);
    bb_set(0xD2C, 0x10000000, 1);
    LOGD("channel %d: spur %lu, notch at %lu", ch, (unsigned long)psd, (unsigned long)pos);
}

/* MAC setup in the order and with the values of the stock driver's
 * rtl8188fs_hal_init (8189fs.ko run in an emulator against a fake chip:
 * tools/wifi-emulate.py; tools/tests/wl_trace.c diffs our writes with it). */
static int mac_init(char *err, size_t n)
{
    /* _InitQueueReservedPage, _InitTxBufferBoundary, LLT */
    wr8(REG_RQPN_NPQ, NUM_NPQ);
    uint32_t pub = TOTAL_PAGES - NUM_HPQ - NUM_LPQ - NUM_NPQ;
    wr32(REG_RQPN, NUM_HPQ | (NUM_LPQ << 8) | (pub << 16) | 0x80000000u);
    uint8_t bndy = TOTAL_PAGES + 1;
    wr8(REG_BCNQ_BDNY, bndy); wr8(REG_MGQ_BDNY, bndy); wr8(REG_LBK_BF_HD, bndy);
    wr8(REG_TRXFF_BNDY, bndy); wr8(REG_TDECTRL + 1, bndy);
    wr32(REG_AUTO_LLT, rd32(REG_AUTO_LLT) | (1u << 16));
    uint64_t t0 = uptime_us();
    while (rd32(REG_AUTO_LLT) & (1u << 16)) {
        if (uptime_us() - t0 > 1000000) { ksnprintf(err, n, "LLT table init timed out"); return -1; }
        udelay(10);
    }
    /* _InitQueuePriority: VO, management, high -> high queue; VI -> normal; BE, BK -> low */
    wr16(REG_TRXDMA_CTRL, 0xF5B0);
    wr16(REG_TRXFF_BNDY + 2, RX_BNDY);
    wr8(REG_PBP, 0x11);
    wr8(REG_RX_DRVINFO_SZ, 4);
    /* MAC/BB DMA, protocol, scheduler, security engine, calibration timer; MSR = station.
     * (0.4.x wrote 0x0B0202FF: no calibration timer, junk in the top byte.) */
    wr32(REG_CR, 0x0002063F);
    /* _InitWMACSetting: our address, multicast, broadcast, management + data, PHY status, ICV/MIC */
    rcr_link = 0x700060CEu;
    wr32(REG_RCR, rcr_link & ~(0x40u | 0x80u));                 /* no BSSID filter while scanning */
    wr32(REG_MAR, 0xFFFFFFFF); wr32(REG_MAR + 4, 0xFFFFFFFF);
    wr16(REG_RXFLTMAP2, 0xFFFF); wr16(REG_RXFLTMAP1, 0x0400); wr16(REG_RXFLTMAP0, 0xFFFF);
    /* _InitAdaptiveCtrl, _InitEDCA, _InitRetryFunction */
    wr32(REG_RRSR, 0x000FFFF1);
    wr16(REG_RETRY_LIMIT, 0x3030);
    wr16(REG_SPEC_SIFS, 0x100A); wr16(REG_MAC_SPEC_SIFS, 0x100A);
    wr16(0x0514, 0x100A); wr16(0x0516, 0x100A);
    wr32(REG_EDCA_BE, 0x005EA42B); wr32(REG_EDCA_BK, 0x0000A44F);
    wr32(REG_EDCA_VI, 0x005EA324); wr32(REG_EDCA_VO, 0x002FA226);
    wr8(REG_USTIME_EDCA, 0x28); wr8(REG_USTIME_TSF, 0x28);
    wr8(REG_FWHW_TXQ_CTRL, 0x80);
    wr8(REG_ACKTO, 0x40);
    /* _initSdioAggregationSetting: RX DMA aggregation (wl_rx walks several frames per read) */
    wr16(0x0280, 0x010F);
    wr8(REG_TRXDMA_CTRL, (uint8_t)(rd8(REG_TRXDMA_CTRL) | 0x04));
    wr8(0x0290, 0x0E);
    /* _InitOperationMode, rtl8188f_InitBeaconParameters / MaxError */
    wr8(0x0603, 0x00);
    wr16(REG_BCN_CTRL, 0x1010);                                  /* no TSF update until we have a BSS */
    wr16(0x0540, 0x6404);
    wr8(0x0558, 0x05); wr8(0x0559, 0x02);
    wr16(0x0510, 0x660F);
    /* _InitBurstPktLen_8188FS */
    wr8(0x04C7, (uint8_t)(rd8(0x04C7) | 0x80));
    wr8(0x060C, 0x18);
    wr8(0x04CA, 0x1F);
    wr8(0x0512, 0x00);
    wr8(REG_FWHW_TXQ_CTRL, (uint8_t)(rd8(REG_FWHW_TXQ_CTRL) & 0x7F));
    wr8(0x0456, 0x70);
    wr32(0x0444, 0x00000010); wr32(0x0448, 0xFFFFF000);
    wr32(0x044C, 0x00000010); wr32(0x0450, 0x003FF000);
    wr8(0x0577, 0x03);                                          /* secondary CCA */
    wr8(0x0976, 0x00);
    wr16(0x04C0, 0x0400); wr16(0x04C2, 0x0400);                 /* packet lifetimes */
    wr32(REG_CAMCMD, 0xC0000000);                               /* invalidate the whole key CAM */
    wr8(REG_SECCFG, 0);
    LOGI("MAC set up: RQPN=0x%08lx TRXDMA=0x%04x RCR=0x%08lx CR=0x%08lx", (unsigned long)rd32(REG_RQPN),
         rd16(REG_TRXDMA_CTRL), (unsigned long)rd32(REG_RCR), (unsigned long)rd32(REG_CR));
    return 0;
}

/* After the channel: what rtl8188fs_hal_init does from the antenna
 * selection to the LC calibration (DM, NHM, adaptivity / EDCCA). */
static void late_init(void)
{
    wr32(0x04CC, 0x0201FFFF);                                   /* BAR mode */
    wr8(REG_HWSEQ_CTRL, 0xFF);
    wr32(LOCAL(SDIO_TX_CTRL), rd32(LOCAL(SDIO_TX_CTRL)) & 0x0000FFF8);
    wr32(LOCAL(SDIO_HIMR), 0x01);                               /* RX request latches in HISR (we poll it) */
    /* odm_DIGInit: noise histogram (NHM) setup */
    wr16(0x0896, 0xC350); wr16(0x0892, 0xFFFF);
    wr32(0x0898, 0xFFFFFF50); wr32(0x089C, 0xFFFFFFFF);
    bb_set(0x0E28, 0x000000FF, 0xFF);
    wr32(0x0890, 0xFFFF0900);
    bb_set(0x0C0C, 0x00000080, 1);
    /* Phydm_AdaptivityInit: MAC EDCCA state, EDCCA mode */
    wr32(0x0524, 0x00004F00);
    wr32(0x0908, 0x00000208);
    bb_set(0x0E24, 0x00300000, 1);
    wr8(REG_CR, 0xFF);                                          /* MAC TX and RX on */
    wr8(0x0652, 0xEB);
    wr32(REG_FWHW_TXQ_CTRL, 0xFF001F00 | (1u << 12));
}

/* ------------------------------------------------------------ public */

int wifi_probe(struct sdio_info *si) { return wl_detect(si); }

static volatile bool module_on;

/* Power off. The SDIO pins must let go too: driven or pulled up, they feed
 * the dead module through its input protection (the stock kernel switches
 * them to its "sleep" pin group for the same reason). */
static void module_off(void)
{
    gpio_set(PIN_WIFI_RST, 0);
    pinmux_usdhc3_idle();
    gpio_set(PIN_WIFI_PWR, 0);
    module_on = false;
}

static int host_up(struct sdio_info *si)
{
    module_on = true;
    pinmux_apply_named("usdhc3grp");
    gpio_direction_output(PIN_WIFI_RST, 0);
    gpio_direction_output(PIN_WIFI_PWR, 1);
    msleep(20);
    gpio_set(PIN_WIFI_RST, 1);
    msleep(20);
    int r = usdhc_init(&host3, "usdhc3", USDHC3_BASE, 3);      /* full reset: 1-bit, 400 kHz */
    if (r == 0) r = sdio_probe(&host3, si);
    if (r == 0) host_ready = true;
    return r;
}

int wl_detect(struct sdio_info *si)
{
    int r = host_up(si);
    if (r == 0) {
        const char *chip = si->vendor == 0x024C ? (si->device == 0xF179 ? "Realtek RTL8189FS" : "Realtek (other)") : "unknown";
        LOGI("detected: %s (vendor 0x%04x device 0x%04x)", chip, si->vendor, si->device);
    } else {
        LOGE("no SDIO response from the Wi-Fi module");
    }
    module_off();
    LOGI("module powered off until Wi-Fi is switched on");
    return r;
}

bool wl_powered(void) { return powered; }
bool wl_module_on(void) { return module_on; }

int wl_power_on(uint8_t mac[6], char *err, size_t n)
{
    kmutex_lock(&io_lock);
    uint64_t t0 = uptime_us();
    struct sdio_info si;
    int r = -1;
    wl_cancel = false;
    mac_on = false;
    cmd53_errors = 0;
    if (load_blob(err, n) < 0) goto out;
    if (host_up(&si) < 0 || si.vendor != 0x024C) { ksnprintf(err, n, "the Wi-Fi chip does not answer on SDIO"); goto fail; }
    /* function 1 on, 4-bit bus, block size 512, faster clock */
    struct mmc_cmd c = { .opcode = 52, .rsp = MMC_RSP_R1, .arg = (1u << 31) | (0x02 << 9) | 0x02 };   /* CCCR IOEx: fn1 */
    usdhc_cmd(&host3, &c, NULL);
    bool fn1 = false;
    for (int i = 0; i < 100 && !fn1; i++) {
        c = (struct mmc_cmd){ .opcode = 52, .rsp = MMC_RSP_R1, .arg = (0x03 << 9) };                     /* IORx */
        fn1 = usdhc_cmd(&host3, &c, NULL) == 0 && (c.resp[0] & 0x02);
        if (!fn1) msleep(2);
    }
    if (!fn1) { ksnprintf(err, n, "SDIO function 1 did not become ready"); goto fail; }
    c = (struct mmc_cmd){ .opcode = 52, .rsp = MMC_RSP_R1, .arg = (0x07 << 9) };                          /* bus ctrl */
    uint8_t bic = usdhc_cmd(&host3, &c, NULL) == 0 ? (uint8_t)c.resp[0] : 0;
    c = (struct mmc_cmd){ .opcode = 52, .rsp = MMC_RSP_R1, .arg = (1u << 31) | (1u << 27) | (0x07 << 9) | ((bic & ~3u) | 0x82) };
    if (usdhc_cmd(&host3, &c, NULL) == 0 && (c.resp[0] & 3) == 2) usdhc_set_bus_width(&host3, 4);   /* RAW: reads back */
    else LOGW("card did not switch to 4-bit (CCCR 0x07 = 0x%02lx); staying 1-bit", (unsigned long)(c.resp[0] & 0xFF));
    c = (struct mmc_cmd){ .opcode = 52, .rsp = MMC_RSP_R1, .arg = (1u << 31) | (0x110 << 9) | 0x00 };     /* fn1 block 512 */
    usdhc_cmd(&host3, &c, NULL);
    c = (struct mmc_cmd){ .opcode = 52, .rsp = MMC_RSP_R1, .arg = (1u << 31) | (0x111 << 9) | 0x02 };
    usdhc_cmd(&host3, &c, NULL);
    usdhc_set_clock(&host3, 25000000);
    LOGI("SDIO ready: %d-bit, 25 MHz", host3.bus_width);
    wr8(0x1C, 0x00);                             /* RSV_CTRL unlock, as the vendor power-on does first */
    if (card_enable(err, n) < 0) goto fail;
    mac_on = true;
    /* rtl8188f_read_chip_version: the cut picks the table branches */
    uint32_t syscfg = rd32(REG_SYS_CFG);
    chip_cut = (uint8_t)((syscfg >> 12) & 0xF);
    LOGI("chip: SYS_CFG=0x%08lx, cut %c, %s chip", (unsigned long)syscfg, 'A' + chip_cut,
         syscfg & 0x00800000 ? "normal" : "test");
    wr8(REG_CR, 0);
    wr16(REG_CR, (uint16_t)(rd16(REG_CR) | 0x063F));
    if (power_on_check(err, n) < 0) goto fail;
    wr8(0x4D0, 0x00);                            /* vendor: before the firmware download */
    if (fw_download(err, n) < 0) goto fail;
    read_efuse(mac);
    if (run_table("MAC_REG", 0) < 0) { ksnprintf(err, n, "MAC table missing"); goto fail; }
    /* PHY_BBConfig8188F: BB/RF enable, RF reg 1, SYS_FUNC_EN = 0x17, tables */
    wr16(REG_SYS_FUNC_EN, (uint16_t)(rd16(REG_SYS_FUNC_EN) | 0x2003));
    wr8(REG_RF_CTRL, 0x07);
    udelay(10);
    rf_write(0x01, 0x780);
    wr8(REG_SYS_FUNC_EN, 0x17);
    if (run_table("PHY_REG", 1) < 0 || run_table("AGC_TAB", 2) < 0) {
        ksnprintf(err, n, "baseband tables missing");
        goto fail;
    }
    /* the AGC table takes effect with an IGI change (phydm does +2 and back) */
    uint32_t igi = rd32(0xC50) & 0x7F;
    bb_set(0xC50, 0x7F, igi + 2);
    bb_set(0xC50, 0x7F, igi);
    /* crystal trim from the eFuse (hal_set_crystal_cap): 0x24[22:11] */
    bb_set(0x24, 0x007FF800, (uint32_t)xtal_cap | (uint32_t)xtal_cap << 6);
    /* phy_RF6052_Config_ParaFile: RF_ENV output enabled while the RF table
     * is written over the 3-wire bus, 4-bit address / 12-bit data. */
    uint32_t rfenv = rd32(0x870) & 0x10;
    bb_set(0x860, 0x00100000, 1); udelay(1);
    bb_set(0x860, 0x00000010, 1); udelay(1);
    bb_set(0x824, 0x00000400, 0); udelay(1);
    bb_set(0x824, 0x00000800, 0); udelay(1);
    if (run_table("RadioA", 3) < 0) { ksnprintf(err, n, "RF table missing"); goto fail; }
    bb_set(0x870, 0x10, rfenv ? 1 : 0);
    uint32_t r18 = rf_read(0x18);
    LOGI("RF: reg 0x00 = 0x%05lx, 0x18 = 0x%05lx (table 0x%05lx), xtal cap 0x%02x", (unsigned long)rf_read(0x00),
         (unsigned long)r18, (unsigned long)rf18, xtal_cap);
    if (r18 && r18 != 0xFFFFF) rf18 = r18;       /* the vendor keeps the chip's own value (RfRegChnlVal) */
    if (mac_init(err, n) < 0) goto fail;
    for (int i = 0; i < 6; i++) wr8(REG_MACID + i, mac[i]);
    /* BBTurnOnBlock_8188F: CCK and OFDM receivers on (0x800 bits 24/25) */
    bb_set(0x800, 0x03000000, 0x3);
    /* PHY_SetSwChnlBWMode8188F(channel 1, 20 MHz): channel, then
     * phy_PostSetBwMode8188F (baseband) and PHY_RF6052SetBandwidth8188F (RF) */
    rf18 = (rf18 & ~0xFFu) | 1;
    rf_write(0x18, rf18);
    spur_calibration(1);
    set_bw20();
    /* rtl8188f_InitAntenna_Selection: route the antenna / T-R switch pins */
    bb_set(0x64, 0x00100000, 0); bb_set(0x64, 0x01000000, 0);
    bb_set(0x40, 0x10, 0); bb_set(0x40, 0x08, 1);
    bb_set(0x4C, 0x01000000, 1); bb_set(0x4C, 0x00800000, 0);
    bb_set(0x944, 0x3, 3);
    bb_set(0x930, 0xFF, 0x77);
    bb_set(0x38, 0x800, 1);
    late_init();
    /* PHY_LCCalibrate_8188F: LC calibration of the RF synthesizer */
    wr8(REG_TXPAUSE, 0xFF);
    uint32_t lc = rf18;
    rf_write(0x18, lc | 0x08000);
    msleep(100);
    rf_write(0x18, lc);
    wr8(REG_TXPAUSE, 0x00);
    LOGI("baseband on: RFMOD 0x800=0x%08lx CR=0x%08lx RF87=0x%05lx RFDF=0x%05lx RF51=0x%05lx, LC calibration done "
         "(RF18 0x%05lx)", (unsigned long)rd32(0x800), (unsigned long)rd32(REG_CR), (unsigned long)rf_read(0x87),
         (unsigned long)rf_read(0xDF), (unsigned long)rf_read(0x51), (unsigned long)lc);
    wl_clear_keys();
    dm_igi = (uint8_t)(rd32(0xC50) & 0x7F);
    dm_cck_th = rd8(0xA0A);
    powered = true;
    kmutex_unlock(&io_lock);
    wl_set_channel(1);
    LOGI("radio ready in %lu ms", (unsigned long)((uptime_us() - t0) / 1000));
    return 0;
fail:
    mac_on = false;
    LOGE("power on failed: %s", err);
    module_off();
out:
    kmutex_unlock(&io_lock);
    return r;
}

void wl_power_off(void)
{
    kmutex_lock(&io_lock);
    if (powered) card_disable();
    powered = false;
    mac_on = false;
    module_off();
    kmutex_unlock(&io_lock);
    LOGI("radio off, module powered down");
}

int wl_set_channel(int ch)
{
    if (!powered || ch < 1 || ch > 13) return -1;
    kmutex_lock(&io_lock);
    /* phy_SwChnlAndSetBwMode8188F: channel, spur notch, 20 MHz setup, TX power */
    rf18 = (rf18 & ~0xFFu) | (uint32_t)ch;
    rf_write(0x18, rf18);
    spur_calibration(ch);
    set_bw20();
    set_txpower(ch);
    kmutex_unlock(&io_lock);
    return 0;
}

void wl_set_scan(bool scanning)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    /* sitesurvey_set_igi: initial gain 0x1E while scanning, back afterwards */
    static uint32_t igi_saved;
    if (scanning) { igi_saved = dm_igi; bb_set(0xC50, 0x7F, 0x1E); }
    else if (igi_saved) bb_set(0xC50, 0x7F, igi_saved);
    wr32(REG_RCR, scanning ? (rcr_link & ~(0x40u | 0x80u)) : rcr_link);
    kmutex_unlock(&io_lock);
}

/* Join start / end as the stock hw_var_set_mlme_join + HW_VAR_BSSID:
 * BSSID, MSR = station, all data frames, BSSID filters, short retry limit
 * (0x0707) while joining. The beacon function (BCN_CTRL bit 3) is an AP /
 * ad-hoc feature the stock driver never turns on as a station: 0.4.x set it
 * before authenticating, which runs the chip's beacon / TBTT logic. */
void wl_set_bssid(const uint8_t b[6])
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    for (int i = 0; i < 6; i++) wr8(REG_BSSID + i, b ? b[i] : 0);
    wr8(REG_CR + 2, b ? 0x02 : 0x00);            /* MSR: station / no link */
    wr8(REG_BCN_CTRL, 0x10);                     /* DIS_TSF_UDT until joined */
    if (b) {
        wr16(REG_RXFLTMAP2, 0xFFFF);
        wr32(REG_RCR, rcr_link);
        wr16(REG_RETRY_LIMIT, 0x0707);
    }
    kmutex_unlock(&io_lock);
}

/* Join finished: on success follow the AP's TSF (clear DIS_TSF_UDT); the
 * normal retry limit either way. */
void wl_join_done(bool ok)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    if (ok) wr8(REG_BCN_CTRL, (uint8_t)(rd8(REG_BCN_CTRL) & ~0x10));
    wr16(REG_RETRY_LIMIT, 0x3030);
    kmutex_unlock(&io_lock);
}

/* TX queue state, for the log: free pages (high / low / public) and output
 * queue slots, and the SDIO interrupt status (bit 2 TX error, bit 4 TX FIFO
 * overflow). Pages come back once a frame has left the chip. */
void wl_tx_state(char *out, size_t n)
{
    if (!powered) { ksnprintf(out, n, "off"); return; }
    kmutex_lock(&io_lock);
    ksnprintf(out, n, "free pages hi %u lo %u pub %u, OQT %u, HISR 0x%02x, TXPAUSE 0x%02x", rd8(LOCAL(SDIO_FREE_TXPG)),
              rd8(LOCAL(SDIO_FREE_TXPG + 4)), rd8(LOCAL(SDIO_FREE_TXPG + 6)), rd8(LOCAL(0x2A)), rd8(LOCAL(SDIO_HISR)),
              rd8(REG_TXPAUSE));
    kmutex_unlock(&io_lock);
}

/* ODM_DMWatchdog (every 2 s) as far as it matters here:
 * odm_FalseAlarmCounterStatistics, odm_DIG and odm_CCKPacketDetectionThresh
 * of the stock phydm. Without it the receiver stays at the initial gain
 * (IGI 0x20, CCK threshold 0x03 from the table): very sensitive, many false
 * alarms, the medium looks busy. rssi: the AP's signal in dBm when linked. */
void wl_dm_watchdog(bool linked, int rssi_dbm)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    /* false alarm counters: hold, read, reset */
    bb_set(0xC00, 0x80000000, 1); bb_set(0xD00, 0x80000000, 1);
    uint32_t cf0 = rd32(0xCF0), da0 = rd32(0xDA0), da4 = rd32(0xDA4), da8 = rd32(0xDA8);
    uint32_t ofdm_fa = (cf0 & 0xFFFF) + (cf0 >> 16) + (da0 >> 16) + (da4 & 0xFFFF) + (da4 >> 16) + (da8 & 0xFFFF);
    bb_set(0xA2C, 0x1000, 1); bb_set(0xA2C, 0x4000, 1);
    uint32_t cck_fa = (rd32(0xA5C) & 0xFF) + ((rd32(0xA58) >> 24) << 8);
    bb_set(0xC0C, 0x80000000, 1); bb_set(0xC0C, 0x80000000, 0);
    bb_set(0xD00, 0x08000000, 1); bb_set(0xD00, 0x08000000, 0);
    bb_set(0xC00, 0x80000000, 0); bb_set(0xD00, 0x80000000, 0);
    bb_set(0xA2C, 0x3000, 0); bb_set(0xA2C, 0x3000, 2);
    bb_set(0xA2C, 0xC000, 0); bb_set(0xA2C, 0xC000, 2);
    uint32_t fa = ofdm_fa + cck_fa;
    /* DIG: bounds 0x1E..0x5A; before linking at most 0x2A; linked: up to
     * RSSI + 15, at least min(RSSI, 0x3E) (RSSI in phydm percent = dBm + 100) */
    int rssi = CLAMP(rssi_dbm + 100, 0, 100);
    int lo = 0x1E, hi = 0x2A;
    if (linked) {
        hi = CLAMP(rssi + 15, 0x1E, 0x5A);
        lo = rssi < 0x1E ? 0x1E : MIN(rssi, 0x3E);
    }
    uint32_t th0 = linked ? 0x200 : 2000, th1 = linked ? 0x300 : 4000, th2 = linked ? 0x400 : 5000;
    int igi = dm_igi;
    if (fa > th2) igi += 4;
    else if (fa > th1) igi += 2;
    else if (fa < th0) igi -= 2;
    igi = CLAMP(igi, lo, hi);
    if (igi != dm_igi || (rd32(0xC50) & 0x7F) != (uint32_t)igi) bb_set(0xC50, 0x7F, (uint32_t)igi);
    dm_igi = (uint8_t)igi;
    /* CCK packet detection threshold */
    uint8_t th = cck_fa > 1000 ? 0x83 : 0x40;
    if (linked && rssi > 55) th = 0xCD;
    else if (linked && rssi > 44) th = 0x83;
    if (th != dm_cck_th) { wr8(0xA0A, th); dm_cck_th = th; }
    kmutex_unlock(&io_lock);
    static uint32_t n;
    if (++n <= 3 || n % 30 == 0)
        LOGD("dm: false alarms OFDM %lu CCK %lu -> IGI 0x%02x (range 0x%02x-0x%02x), CCK threshold 0x%02x",
             (unsigned long)ofdm_fa, (unsigned long)cck_fa, igi, lo, hi, th);
}

void wl_set_link(bool up)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    wr32(REG_RCR, up ? rcr_link : (rcr_link & ~(0x40u | 0x80u)));
    kmutex_unlock(&io_lock);
}

static void cam_write(int entry, uint16_t ctrl, const uint8_t mac[6], const uint8_t *key)
{
    uint32_t w[6];
    w[0] = ctrl | (uint32_t)mac[0] << 16 | (uint32_t)mac[1] << 24;
    w[1] = mac[2] | (uint32_t)mac[3] << 8 | (uint32_t)mac[4] << 16 | (uint32_t)mac[5] << 24;
    for (int i = 0; i < 4; i++) w[2 + i] = key ? (key[4 * i] | key[4 * i + 1] << 8 | key[4 * i + 2] << 16 | (uint32_t)key[4 * i + 3] << 24) : 0;
    for (int j = 5; j >= 0; j--) {               /* word 0 (valid bit) last */
        wr32(REG_CAMWRITE, w[j]);
        wr32(REG_CAMCMD, 0x80000000u | 0x00010000u | (uint32_t)(entry * 8 + j));
    }
}

int wl_set_key(int keyid, bool pairwise, int cipher, const uint8_t *key, const uint8_t mac[6])
{
    if (!powered) return -1;
    kmutex_lock(&io_lock);
    static const uint8_t bc[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    int entry = pairwise ? 4 : (keyid & 3);
    uint16_t ctrl = (uint16_t)((keyid & 3) | (cipher << 2) | 0x8000 | (pairwise ? 0 : 0x40));
    cam_write(entry, ctrl, pairwise ? mac : bc, key);
    wr16(REG_SECCFG, 0x1CC);                     /* TX/RX en/decryption, broadcast uses default keys, check key id */
    kmutex_unlock(&io_lock);
    LOGI("key installed: %s, id %d, CAM entry %d", pairwise ? "pairwise" : "group", keyid, entry);
    return 0;
}

void wl_clear_keys(void)
{
    if (!host_ready) return;
    static const uint8_t z[6];
    for (int e = 0; e < 8; e++) cam_write(e, 0, z, NULL);
    wr16(REG_SECCFG, 0);
}

int wl_tx(const uint8_t *frame, size_t len, int flags, int key_id)
{
    if (!powered || len > 2300) return -1;
    static uint8_t buf[TXDESC + 2400] __attribute__((aligned(4)));
    kmutex_lock(&io_lock);
    memset(buf, 0, TXDESC);
    uint32_t *d = (uint32_t *)buf;
    bool bcast = frame[4] & 1;
    bool mgmt = flags & WL_TX_MGMT;
    /* as rtl8188f_update_txdesc (stock): DW0 length, offset, broadcast;
     * DW1 queue + rate id (+ security); DW3 USE_RATE; DW4 rate, retry limit
     * 12; DW8 hardware sequence numbers. */
    d[0] = (uint32_t)len | (TXDESC << 16) | (bcast ? (1u << 24) : 0);
    d[1] = ((mgmt ? 0x12u : 0x00u) << 8) | ((mgmt ? 8u : 6u) << 16);     /* QSEL management / BE; RATEID B / BG */
    if (flags & WL_TX_ENCRYPT) d[1] |= 3u << 22; /* AES */
    d[3] = (1u << 8);                            /* USE_RATE: the rate below */
    int rate = mgmt || bcast ? 0 : 8;            /* 1 Mb/s for management, 24 Mb/s for data */
    d[4] = (uint32_t)rate | (1u << 17) | (12u << 18);
    d[8] = 1u << 15;                             /* hardware sequence numbers */
    /* checksum over the first 32 bytes */
    uint16_t sum = 0;
    for (int i = 0; i < 16; i++) sum ^= (uint16_t)(buf[2 * i] | buf[2 * i + 1] << 8);
    d[7] = (d[7] & 0xFFFF0000u) | sum;
    memcpy(buf + TXDESC, frame, len);
    uint32_t total = (uint32_t)(TXDESC + len);
    int dev = mgmt ? DEV_HIQ : DEV_LOQ;
    /* Like HalQueryTxBufferStatus8188FSdio / ...OQTBufferStatus: free pages
     * are 16-bit fields at SDIO 0x20 (high), 0x22 (normal), 0x24 (low),
     * 0x26 (public), free output-queue slots at 0x2A. Never write into a
     * full queue (0.4.3 read the wrong bytes: "public 0", TX FIFO overflow). */
    uint32_t need = (total + 127) / 128;
    uint64_t tw = uptime_us();
    for (;;) {
        uint8_t own = rd8(LOCAL(SDIO_FREE_TXPG + (mgmt ? 0 : 4))), pub = rd8(LOCAL(SDIO_FREE_TXPG + 6));
        uint8_t oqt = rd8(LOCAL(0x2A));
        if ((uint32_t)own + pub >= need && oqt > 0) break;
        if (uptime_us() - tw > 50000) {
            st_txerr++;
            kmutex_unlock(&io_lock);
            if (st_txerr <= 5) LOGW("tx: queue full (own pages %u, public %u, OQT %u)", own, pub, oqt);
            return -1;
        }
        udelay(200);
    }
    int r = cmd53(ftaddr(dev, ((total + 3) & ~3u) >> 2), true, buf, total);
    if (r < 0) { st_txerr++; LOGD("tx %u bytes failed (%d)", (unsigned)len, r); }
    else st_tx++;
    (void)key_id;
    kmutex_unlock(&io_lock);
    return r;
}

int wl_rx(uint8_t *out, size_t max, struct wl_rxinfo *ri, uint32_t timeout_ms)
{
    static uint8_t buf[32768] __attribute__((aligned(4)));         /* aggregated RX (0x280: up to 15 KB + 1 frame) */
    static uint32_t have, pos;
    uint64_t t0 = uptime_us();
    for (;;) {
        if (!powered) return -1;
        if (pos + RXDESC <= have) {
            uint32_t *d = (uint32_t *)(buf + pos);
            uint32_t plen = d[0] & 0x3FFF, drv = ((d[0] >> 16) & 0xF) * 8, shift = (d[0] >> 24) & 3;
            uint32_t total = RXDESC + drv + shift + plen;
            uint32_t next = pos + ((total + 7) & ~7u);
            if (plen < 10 || pos + total > have) { have = pos = 0; st_rxdrop++; continue; }
            bool crc = d[0] & (1u << 14), icv = d[0] & (1u << 15);
            const uint8_t *phy = buf + pos + RXDESC;
            const uint8_t *frame = buf + pos + RXDESC + drv + shift;
            pos = next;
            if (crc) { st_rxdrop++; continue; }
            /* RCR has no APPFCS (as in the stock driver): the length is the frame
             * without FCS. 0.4.x cut 4 more bytes, so the AP's 30-byte
             * authentication reply arrived as 26 bytes and was ignored. */
            uint32_t flen = plen;
            if (flen > max) { st_rxdrop++; continue; }
            memcpy(out, frame, flen);
            if (ri) {
                int rate = d[3] & 0x7F;
                ri->rate = rate;
                ri->crc_error = crc;
                ri->icv_error = icv;
                ri->decrypted = ((d[0] >> 20) & 7) != 0 && !(d[0] & (1u << 27));
                if (drv >= 8) {
                    if (rate < 4) { uint8_t b = phy[5]; ri->rssi = -(2 * (b & 0x1F)) - 6 * ((b >> 5) & 7) - 10; }
                    else ri->rssi = (phy[4] >> 1) - 110;
                } else ri->rssi = -80;
            }
            st_rx++;
            return (int)flen;
        }
        have = pos = 0;
        kmutex_lock(&io_lock);
        static uint32_t polls;
        uint32_t hisr = rd8(LOCAL(SDIO_HISR));
        uint32_t len = 0;
        if (!(hisr & 0x01) && (++polls % 4) == 0 && (rd8(LOCAL(SDIO_RX0_REQ_LEN)) | rd8(LOCAL(SDIO_RX0_REQ_LEN + 1))))
            hisr |= 0x01;
        if (hisr & 0x01) {
            len = rd32(LOCAL(SDIO_RX0_REQ_LEN)) & 0xFFFF;
            if (len && len <= sizeof(buf)) {
                if (cmd53(ftaddr(DEV_RX0, rx_seq++), false, buf, len) == 0) have = len;
                else st_rxdrop++;
            }
            wr8(LOCAL(SDIO_HISR), (uint8_t)(hisr & 0x01));
        }
        kmutex_unlock(&io_lock);
        if (have) continue;
        if (uptime_us() - t0 >= (uint64_t)timeout_ms * 1000) return 0;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void wl_stats(uint32_t *tx, uint32_t *rx, uint32_t *te, uint32_t *rd)
{
    *tx = st_tx; *rx = st_rx; *te = st_txerr; *rd = st_rxdrop;
}

/* For the log when a scan hears nothing: the receive path state, read with
 * byte (CMD52) accesses only so a stuck block transfer cannot hide it. */
static uint32_t rd32b(uint32_t a)
{
    return (uint32_t)rd8(a) | (uint32_t)rd8(a + 1) << 8 | (uint32_t)rd8(a + 2) << 16 | (uint32_t)rd8(a + 3) << 24;
}

void wl_debug_dump(void)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    uint8_t hisr = rd8(LOCAL(SDIO_HISR));
    uint16_t rxlen = (uint16_t)(rd8(LOCAL(SDIO_RX0_REQ_LEN)) | rd8(LOCAL(SDIO_RX0_REQ_LEN + 1)) << 8);
    LOGI("rx state: RFMOD=0x%08lx RCR=0x%08lx CR=0x%08lx RXFLTMAP0=0x%04x HISR=0x%02x RX0_REQ_LEN=%u RXPKT_NUM=0x%08lx "
         "IGI(0xC50)=0x%08lx; frames %lu, dropped %lu, CMD53 errors %lu",
         (unsigned long)rd32b(0x800), (unsigned long)rd32b(REG_RCR), (unsigned long)rd32b(REG_CR), rd16(REG_RXFLTMAP0),
         hisr, rxlen, (unsigned long)rd32b(0x284), (unsigned long)rd32b(0xC50), (unsigned long)st_rx,
         (unsigned long)st_rxdrop, (unsigned long)cmd53_errors);
    /* RF state, and what the baseband itself heard: CCA (energy) and CRC counters */
    LOGI("rf state: RF00=0x%05lx RF18=0x%05lx (shadow 0x%05lx) RF87=0x%05lx RFDF=0x%05lx RF51=0x%05lx cut %c "
         "SYS_FUNC_EN=0x%04x RF_CTRL=0x%02x XTAL(0x24)=0x%08lx ant 0x930=0x%08lx 0x38=0x%08lx",
         (unsigned long)rf_read(0x00), (unsigned long)rf_read(0x18), (unsigned long)rf18, (unsigned long)rf_read(0x87),
         (unsigned long)rf_read(0xDF), (unsigned long)rf_read(0x51), 'A' + chip_cut, rd16(REG_SYS_FUNC_EN),
         rd8(REG_RF_CTRL), (unsigned long)rd32b(0x24), (unsigned long)rd32b(0x930), (unsigned long)rd32b(0x38));
    LOGI("baseband counters: CCK CCA %lu, OFDM CCA %lu, CCK FA %lu, OFDM FA 0x%08lx; CRC ok/err: CCK 0x%08lx OFDM 0x%08lx "
         "HT 0x%08lx; free TX pages hi %u lo %u pub %u, OQT %u",
         (unsigned long)(rd32b(0xA60) & 0xFFFF), (unsigned long)(rd32b(0xF08) & 0xFFFF),
         (unsigned long)(rd8(0xA5C) | rd8(0xA58) << 8), (unsigned long)rd32b(0xCF0), (unsigned long)rd32b(0xF84),
         (unsigned long)rd32b(0xF94), (unsigned long)rd32b(0xF90), rd8(LOCAL(SDIO_FREE_TXPG)),
         rd8(LOCAL(SDIO_FREE_TXPG + 4)), rd8(LOCAL(SDIO_FREE_TXPG + 6)), rd8(LOCAL(0x2A)));
    kmutex_unlock(&io_lock);
}
