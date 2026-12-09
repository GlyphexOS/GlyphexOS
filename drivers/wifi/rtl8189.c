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
#define TOTAL_PAGES  0xF5          /* 0xFF - beacon pages (10) */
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

static uint8_t rd8(uint32_t a)
{
    uint8_t v = 0;
    if (cmd52(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), false, 0, &v) < 0) LOGD("read8 0x%04lx failed", (unsigned long)a);
    return v;
}
static void wr8(uint32_t a, uint8_t v)
{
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
/* Reads of baseband registers (0x800-0xFFF) with CMD53 time out on this chip
 * (0.4.1 log: 2 s per channel change): read those with CMD52 bytes. */
static bool read_cmd53(uint32_t a)
{
    if (!use_cmd53(a)) return false;
    uint32_t o = a & 0xFFFF;
    return (a >> 16) || o < 0x800 || o > 0xFFF;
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
    if (!use_cmd53(a) || cmd53(ftaddr(a >> 16 ? DEV_LOCAL : DEV_IOREG, a & 0xFFFF), true, &v, 4) < 0) {
        wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8)); wr8(a + 2, (uint8_t)(v >> 16)); wr8(a + 3, (uint8_t)(v >> 24));
    }
}
static uint16_t rd16(uint32_t a) { return (uint16_t)(rd8(a) | rd8(a + 1) << 8); }
static void wr16(uint32_t a, uint16_t v) { wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8)); }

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
    bb_write(0x840, (((reg & 0xFF) << 20) | (v & 0xFFFFF)) & 0x0FFFFFFF);
    udelay(1);
    if ((reg & 0xFF) == 0x18) rf18 = v & 0xFFFFF;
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
static bool cond_true(uint32_t v1)
{
    uint32_t iface = (v1 >> 8) & 0xFF, board = v1 & 0xFF;
    return (iface == 0 || (iface & 0x04)) && (board == 0 || (board & 0x01));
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

static int mac_init(char *err, size_t n)
{
    /* queues and pages */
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
    /* queue priority: management/high -> high queue, everything else -> low queue */
    wr16(REG_TRXDMA_CTRL, (uint16_t)((rd16(REG_TRXDMA_CTRL) & 0x7) | (3 << 14) | (3 << 12) | (1 << 10) | (1 << 8) |
                                     (1 << 6) | (1 << 4)));
    wr16(REG_TRXFF_BNDY + 2, RX_BNDY);
    wr8(REG_PBP, 0x11);
    wr8(REG_RX_DRVINFO_SZ, 4);
    /* receive: our address, multicast, broadcast, management + data, PHY status, ICV/MIC */
    rcr_link = 0x2 | 0x4 | 0x8 | 0x40 | 0x80 | 0x2000 | 0x4000 | (1u << 28) | (1u << 29) | (1u << 30);
    wr32(REG_RCR, rcr_link & ~(0x40u | 0x80u));
    wr32(REG_MAR, 0xFFFFFFFF); wr32(REG_MAR + 4, 0xFFFFFFFF);
    wr16(REG_RXFLTMAP2, 0xFFFF); wr16(REG_RXFLTMAP1, 0x0400); wr16(REG_RXFLTMAP0, 0xFFFF);
    wr32(REG_RRSR, (rd32(REG_RRSR) & ~0xFFFFFu) | 0x15F);       /* response rates 1,2,5.5,11,6,12,24 */
    wr16(REG_SPEC_SIFS, 0x100A); wr16(REG_MAC_SPEC_SIFS, 0x100A);
    wr16(REG_RETRY_LIMIT, 0x3030);
    wr32(REG_EDCA_BE, 0x005EA42B); wr32(REG_EDCA_BK, 0x0000A44F);
    wr32(REG_EDCA_VI, 0x005EA324); wr32(REG_EDCA_VO, 0x002FA226);
    wr8(REG_USTIME_EDCA, 0x28); wr8(REG_USTIME_TSF, 0x28);
    wr8(REG_ACKTO, 0x40);
    wr8(REG_HWSEQ_CTRL, 0xFF);
    wr8(REG_BCN_CTRL, 0x10);                     /* no TSF update until we have a BSS */
    wr8(REG_SECCFG, 0);
    wr8(0x0577, 0x03);                           /* secondary CCA */
    wr8(0x0976, 0x00);
    wr32(0x04CC, 0x0201FFFF);                    /* BAR mode */
    wr8(0x0524, 0x0F);                           /* RD_CTRL */
    wr8(0x0525, 0xCF);
    wr8(REG_LBK_BF_HD, 0x80);
    wr32(REG_CR, 0x0B0202FF);                    /* DMA + MAC TX/RX on, network type infrastructure (vendor value) */
    wr32(LOCAL(SDIO_TX_CTRL), rd32(LOCAL(SDIO_TX_CTRL)) & 0x0000FFF8);
    wr32(LOCAL(SDIO_HIMR), 0x01);                /* RX request latches in HISR (we poll it) */
    wr32(REG_FWHW_TXQ_CTRL, rd32(REG_FWHW_TXQ_CTRL) | (1u << 12));
    LOGI("MAC set up: RQPN=0x%08lx TRXDMA=0x%04x RCR=0x%08lx CR=0x%08lx", (unsigned long)rd32(REG_RQPN),
         rd16(REG_TRXDMA_CTRL), (unsigned long)rd32(REG_RCR), (unsigned long)rd32(REG_CR));
    return 0;
}

/* ------------------------------------------------------------ public */

int wifi_probe(struct sdio_info *si) { return wl_detect(si); }

static int host_up(struct sdio_info *si)
{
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
    gpio_set(PIN_WIFI_RST, 0);
    gpio_set(PIN_WIFI_PWR, 0);
    LOGI("module powered off until Wi-Fi is switched on");
    return r;
}

bool wl_powered(void) { return powered; }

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
    uint8_t v;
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
    v = rd8(REG_SYS_CFG + 1);
    LOGI("SDIO ready: %d-bit, 25 MHz; SYS_CFG=0x%08lx (chip cut %c)", host3.bus_width, (unsigned long)rd32(REG_SYS_CFG),
         'A' + ((v >> 4) & 0xF));
    if (card_enable(err, n) < 0) goto fail;
    mac_on = true;
    wr8(REG_CR, 0);
    wr16(REG_CR, (uint16_t)(rd16(REG_CR) | 0x06FF));
    if (power_on_check(err, n) < 0) goto fail;
    if (fw_download(err, n) < 0) goto fail;
    read_efuse(mac);
    if (run_table("MAC_REG", 0) < 0) { ksnprintf(err, n, "MAC table missing"); goto fail; }
    /* baseband and RF on, then their tables */
    wr16(REG_SYS_FUNC_EN, (uint16_t)(rd16(REG_SYS_FUNC_EN) | 0x2003));
    wr8(REG_RF_CTRL, 0x07);
    udelay(10);
    wr8(REG_SYS_FUNC_EN, 0xE3);
    if (run_table("PHY_REG", 1) < 0 || run_table("AGC_TAB", 2) < 0 || run_table("RadioA", 3) < 0) {
        ksnprintf(err, n, "baseband / RF tables missing");
        goto fail;
    }
    if (mac_init(err, n) < 0) goto fail;
    for (int i = 0; i < 6; i++) wr8(REG_MACID + i, mac[i]);
    /* BBTurnOnBlock_8188F: the baseband table leaves the CCK and OFDM
     * receivers off (0x800 bits 24/25) - 0.4.1 was deaf because of this. */
    bb_set(0x800, 0x03000000, 0x3);
    /* phy_PostSetBwMode8188F, 20 MHz */
    bb_set(0x800, 0x00000001, 0); bb_set(0x900, 0x00000001, 0);
    bb_set(0x800, 0x00000700, 7); bb_set(0x800, 0x00007000, 5);
    bb_set(0xCE4, 0xC0000000, 0); bb_set(0xCE4, 0x30000000, 1);
    bb_set(0xC10, 0x30000000, 1);
    bb_set(0x954, 0x00080000, 0); bb_set(0x954, 0x00F00000, 3);
    /* LC calibration of the RF synthesizer (phy_lc_calibrate_8188f) */
    wr8(REG_TXPAUSE, 0xFF);
    uint32_t lc = rf18 ? rf18 : 0x407;
    rf_write(0x18, lc | 0x08000);
    msleep(100);
    rf_write(0x18, lc);
    wr8(REG_TXPAUSE, 0x00);
    LOGI("baseband on: RFMOD 0x800=0x%08lx, LC calibration done (RF18 0x%05lx)", (unsigned long)rd32(0x800),
         (unsigned long)lc);
    wl_clear_keys();
    powered = true;
    kmutex_unlock(&io_lock);
    wl_set_channel(1);
    LOGI("radio ready in %lu ms", (unsigned long)((uptime_us() - t0) / 1000));
    return 0;
fail:
    mac_on = false;
    LOGE("power on failed: %s", err);
    gpio_set(PIN_WIFI_RST, 0);
    gpio_set(PIN_WIFI_PWR, 0);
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
    gpio_set(PIN_WIFI_RST, 0);
    gpio_set(PIN_WIFI_PWR, 0);
    kmutex_unlock(&io_lock);
    LOGI("radio off, module powered down");
}

int wl_set_channel(int ch)
{
    if (!powered || ch < 1 || ch > 13) return -1;
    kmutex_lock(&io_lock);
    uint32_t base = rf18 ? rf18 : 0x407;
    rf_write(0x18, (base & ~0xFFu) | (uint32_t)ch);
    set_txpower(ch);
    kmutex_unlock(&io_lock);
    return 0;
}

void wl_set_scan(bool scanning)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    wr32(REG_RCR, scanning ? (rcr_link & ~(0x40u | 0x80u)) : rcr_link);
    kmutex_unlock(&io_lock);
}

void wl_set_bssid(const uint8_t b[6])
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    for (int i = 0; i < 6; i++) wr8(REG_BSSID + i, b ? b[i] : 0);
    wr8(REG_CR + 2, 0x02);                       /* network type: infrastructure station (vendor keeps it) */
    wr8(REG_BCN_CTRL, b ? 0x08 : 0x10);          /* update TSF from our AP's beacons */
    kmutex_unlock(&io_lock);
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
    d[0] = (uint32_t)len | (TXDESC << 16) | (bcast ? (1u << 24) : 0) | (1u << 26) | (1u << 27) | (1u << 31);
    d[1] = (mgmt ? 0x12u : 0x00u) << 8;          /* queue: management / best effort */
    if (flags & WL_TX_ENCRYPT) d[1] |= 3u << 22; /* AES */
    d[1] |= (uint32_t)(mgmt ? 0 : 0) << 16;      /* rate id */
    d[2] = bcast || (flags & WL_TX_NOACK) ? (1u << 18) : 0;
    d[3] = (1u << 8);                            /* USE_RATE: the rate below */
    int rate = mgmt || bcast ? 0 : 8;            /* 1 Mb/s for management, 24 Mb/s for data (falls back) */
    d[4] = (uint32_t)rate | (0x0Bu << 8) | (1u << 17) | (8u << 18);
    if (frame[0] & 0x80 && (frame[0] & 0x0C) == 0x08) d[3] |= 0;   /* QoS data: no special handling */
    d[8] = 1u << 15;                             /* hardware sequence numbers */
    /* checksum over the first 32 bytes */
    uint16_t sum = 0;
    for (int i = 0; i < 16; i++) sum ^= (uint16_t)(buf[2 * i] | buf[2 * i + 1] << 8);
    d[7] = (d[7] & 0xFFFF0000u) | sum;
    memcpy(buf + TXDESC, frame, len);
    uint32_t total = (uint32_t)(TXDESC + len);
    int dev = mgmt ? DEV_HIQ : DEV_LOQ;
    int r = cmd53(ftaddr(dev, ((total + 3) & ~3u) >> 2), true, buf, total);
    if (r < 0) { st_txerr++; LOGD("tx %u bytes failed (%d)", (unsigned)len, r); }
    else st_tx++;
    (void)key_id;
    kmutex_unlock(&io_lock);
    return r;
}

int wl_rx(uint8_t *out, size_t max, struct wl_rxinfo *ri, uint32_t timeout_ms)
{
    static uint8_t buf[16384] __attribute__((aligned(4)));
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
            uint32_t flen = plen >= 4 ? plen - 4 : plen;         /* the FCS */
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
            len = rd32(LOCAL(SDIO_RX0_REQ_LEN)) & 0x3FFF;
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

/* For the log when a scan hears nothing: the receive path state. */
void wl_debug_dump(void)
{
    if (!powered) return;
    kmutex_lock(&io_lock);
    uint8_t hisr = rd8(LOCAL(SDIO_HISR));
    uint16_t rxlen = (uint16_t)(rd8(LOCAL(SDIO_RX0_REQ_LEN)) | rd8(LOCAL(SDIO_RX0_REQ_LEN + 1)) << 8);
    LOGI("rx state: RFMOD=0x%08lx RCR=0x%08lx CR=0x%08lx RXFLTMAP0=0x%04x HISR=0x%02x RX0_REQ_LEN=%u RXPKT_NUM=0x%08lx "
         "IGI(0xC50)=0x%08lx RF18=0x%05lx; frames %lu, dropped %lu, CMD53 errors %lu",
         (unsigned long)rd32(0x800), (unsigned long)rd32(REG_RCR), (unsigned long)rd32(REG_CR), rd16(REG_RXFLTMAP0),
         hisr, rxlen, (unsigned long)rd32(0x284), (unsigned long)rd32(0xC50), (unsigned long)rf18, (unsigned long)st_rx,
         (unsigned long)st_rxdrop, (unsigned long)cmd53_errors);
    kmutex_unlock(&io_lock);
}
