/*
 * GlyphexOS - SD memory card protocol (SD Physical Layer spec, simplified).
 */
#define LOG_TAG "sd"
#include <glyphex/mmc.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <string.h>

/* Extract bits [start, start+len) of a 128-bit register stored as resp[0..3]
 * (resp[0] = bits 127..96). */
static uint32_t rbits(const uint32_t r[4], unsigned start, unsigned len)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < len; i++) {
        unsigned b = start + i;
        v |= ((r[3 - b / 32] >> (b % 32)) & 1u) << i;
    }
    return v;
}

static int cmd(struct usdhc *h, uint8_t op, uint32_t arg, uint8_t rsp, uint32_t *resp)
{
    struct mmc_cmd c = { .opcode = op, .arg = arg, .rsp = rsp };
    int r = usdhc_cmd(h, &c, NULL);
    if (resp)
        memcpy(resp, c.resp, sizeof(c.resp));
    return r;
}

static int app_cmd(struct sd_card *card, uint8_t op, uint32_t arg, uint8_t rsp, uint32_t *resp)
{
    int r = cmd(card->host, 55, card->rca << 16, MMC_RSP_R1, NULL);
    if (r < 0)
        return r;
    return cmd(card->host, op, arg, rsp, resp);
}

static int wait_ready(struct sd_card *card, uint32_t timeout_us)
{
    uint64_t t0 = uptime_us();
    uint32_t resp[4];
    if (card->inherited) {
        /* RCA unknown: wait for the card to release DAT0 (busy). */
        while (!usdhc_dat0_high(card->host)) {
            if (uptime_us() - t0 > timeout_us) {
                LOGE("card still busy (DAT0 low) after %lu ms", (unsigned long)(timeout_us / 1000));
                return -1;
            }
        }
        return 0;
    }
    for (;;) {
        if (cmd(card->host, 13, card->rca << 16, MMC_RSP_R1, resp) == 0) {
            uint32_t state = (resp[0] >> 9) & 0xF;
            if ((resp[0] & (1u << 8)) && state == 4)
                return 0;
            if (resp[0] & 0xFDF90000u) {
                LOGE("card status error 0x%08lx", (unsigned long)resp[0]);
                return -1;
            }
        }
        if (uptime_us() - t0 > timeout_us) {
            LOGE("card not ready after %lu ms", (unsigned long)(timeout_us / 1000));
            return -1;
        }
        if (can_block())
            msleep(1);
    }
}

static void parse_cid_csd(struct sd_card *card)
{
    /* CID */
    card->manufacturer = (uint8_t)rbits(card->cid, 120, 8);
    card->oem = (uint16_t)rbits(card->cid, 104, 16);
    for (int i = 0; i < 5; i++)
        card->product[i] = (char)rbits(card->cid, 96 - 8 * i, 8);
    card->product[5] = '\0';
    for (int i = 0; i < 5; i++)
        if (card->product[i] < 32 || card->product[i] > 126) card->product[i] = '?';
    uint32_t prv = rbits(card->cid, 56, 8);
    card->rev_major = prv >> 4;
    card->rev_minor = prv & 0xF;
    card->serial = rbits(card->cid, 24, 32);
    card->mfg_year = (uint16_t)(2000 + rbits(card->cid, 12, 8));
    card->mfg_month = (uint8_t)rbits(card->cid, 8, 4);

    /* CSD capacity */
    uint32_t csd_ver = rbits(card->csd, 126, 2);
    if (csd_ver == 1) {
        uint32_t c_size = rbits(card->csd, 48, 22);
        card->sectors = (uint64_t)(c_size + 1) * 1024;
    } else {
        uint32_t c_size = rbits(card->csd, 62, 12);
        uint32_t mult = rbits(card->csd, 47, 3);
        uint32_t bl_len = rbits(card->csd, 80, 4);
        card->sectors = ((uint64_t)(c_size + 1) << (mult + 2 + bl_len)) / 512;
    }

}

/* Use the card exactly as the boot loader left it: probe by reading sector 0
 * (works with both byte and block addressing), then sector 1 to tell SDHC
 * (block addressing) from SDSC. */
/*
 * Learn the card's size and identity without resetting it. U-Boot leaves
 * the card selected (transfer state) and we do not know the RCA it got, so:
 *   CMD7(0)   deselect           -> stand-by state
 *   CMD3      publish a new RCA  (allowed in stand-by, SD spec 4.3.2)
 *   CMD9/10   read CSD / CID with that RCA
 *   CMD7(RCA) select again       -> transfer state
 * The bus width (ACMD6) and block length survive this. If anything fails the
 * card is left deselected and the caller falls back to a full initialisation.
 */
static int identify_inherited(struct sd_card *card)
{
    struct usdhc *h = card->host;
    uint32_t resp[4];
    cmd(h, 7, 0, MMC_RSP_NONE, NULL);                       /* no response by design */
    if (cmd(h, 3, 0, MMC_RSP_R1, resp) < 0) {
        LOGW("identify: CMD3 (new RCA) failed: %s", h->last_err);
        return -1;
    }
    card->rca = resp[0] >> 16;
    if (cmd(h, 9, card->rca << 16, MMC_RSP_R2, card->csd) < 0) {
        LOGW("identify: CMD9 (CSD) failed: %s", h->last_err);
        return -1;
    }
    if (cmd(h, 10, card->rca << 16, MMC_RSP_R2, card->cid) < 0)
        LOGW("identify: CMD10 (CID) failed: %s (continuing)", h->last_err);
    if (cmd(h, 7, card->rca << 16, MMC_RSP_R1B, NULL) < 0) {
        LOGW("identify: CMD7 (re-select RCA 0x%04lx) failed: %s", (unsigned long)card->rca, h->last_err);
        return -1;
    }
    parse_cid_csd(card);
    LOGI("identify: card \"%s\" mfr 0x%02x, %llu sectors (%llu MB), RCA 0x%04lx, CSD v%lu",
         card->product, card->manufacturer, (unsigned long long)card->sectors,
         (unsigned long long)(card->sectors / 2048), (unsigned long)card->rca,
         (unsigned long)rbits(card->csd, 126, 2) + 1);
    return 0;
}

int sd_attach_inherited(struct sd_card *card, struct usdhc *h)
{
    memset(card, 0, sizeof(*card));
    card->host = h;
    static uint8_t buf[512] __attribute__((aligned(4)));
    struct mmc_cmd c = { .opcode = 17, .arg = 0, .rsp = MMC_RSP_R1 };
    struct mmc_data d = { .buf = buf, .blksz = 512, .blocks = 1, .write = false };
    if (usdhc_cmd(h, &c, &d) < 0) {
        LOGW("reading sector 0 with the boot loader's setup failed (%s)", h->last_err);
        return -1;
    }
    if (buf[510] != 0x55 || buf[511] != 0xAA) {
        LOGW("sector 0 read with the boot loader's setup has no MBR signature (%02x%02x)",
             buf[510], buf[511]);
        klog_hexdump(KLOG_WARN, LOG_TAG, "sector 0", buf, 64);
        return -1;
    }
    /* Block (SDHC) or byte (SDSC) addressing? Decide by content: the NTX
     * HW CONFIG block sits at sector 1024 on every Kobo card (and ours). */
    int mode = -1;
    for (int m = 0; m < 2 && mode < 0; m++) {
        c = (struct mmc_cmd){ .opcode = 17, .arg = m == 0 ? 1024u : 1024u * 512u, .rsp = MMC_RSP_R1 };
        if (usdhc_cmd(h, &c, &d) == 0 && !memcmp(buf, "HW CONFIG ", 10))
            mode = m;
    }
    if (mode < 0) {
        LOGW("cannot find HW CONFIG at sector 1024 in either addressing mode; not using the boot loader's setup");
        return -1;
    }
    card->high_capacity = mode == 0;
    usdhc_reset_lines(h);
    card->inherited = true;
    card->present = true;
    card->sectors = 0xFFFFFFFFu;                            /* unknown: bounded by the partitions */
    strcpy(card->product, "boot");
    if (identify_inherited(card) < 0)
        return -1;                                          /* card deselected: caller re-initialises */
    LOGI("using the boot loader's card setup: %s addressing, %d-bit bus, ~%lu Hz",
         card->high_capacity ? "block (SDHC)" : "byte (SDSC)", h->bus_width,
         (unsigned long)h->clock_hz);
    return 0;
}

int sd_init(struct sd_card *card, struct usdhc *h, uint32_t max_hz, int max_width)
{
    memset(card, 0, sizeof(*card));
    card->host = h;
    uint32_t resp[4];

    cmd(h, 0, 0, MMC_RSP_NONE, NULL);
    mdelay(2);

    bool v2 = false;
    if (cmd(h, 8, 0x1AA, MMC_RSP_R1, resp) == 0) {
        if ((resp[0] & 0xFFF) != 0x1AA) {
            LOGE("CMD8 echo mismatch: 0x%08lx", (unsigned long)resp[0]);
            return -1;
        }
        v2 = true;
    }
    LOGD("CMD8: %s card", v2 ? "SD v2+" : "SD v1 / no response");

    uint64_t t0 = uptime_us();
    for (;;) {
        int r = app_cmd(card, 41, (v2 ? (1u << 30) : 0) | 0x00FF8000u, MMC_RSP_R3, resp);
        if (r < 0) {
            LOGE("ACMD41 failed (%d): no SD card responding", r);
            return -1;
        }
        if (resp[0] & (1u << 31))
            break;
        if (uptime_us() - t0 > 2000000) {
            LOGE("card stayed busy during power-up (OCR=0x%08lx)", (unsigned long)resp[0]);
            return -1;
        }
        mdelay(10);
    }
    card->ocr = resp[0];
    card->high_capacity = (resp[0] >> 30) & 1;

    if (cmd(h, 2, 0, MMC_RSP_R2, card->cid) < 0) { LOGE("CMD2 (CID) failed"); return -1; }
    if (cmd(h, 3, 0, MMC_RSP_R1, resp) < 0)       { LOGE("CMD3 (RCA) failed"); return -1; }
    card->rca = resp[0] >> 16;
    if (cmd(h, 9, card->rca << 16, MMC_RSP_R2, card->csd) < 0) { LOGE("CMD9 (CSD) failed"); return -1; }

    parse_cid_csd(card);

    if (cmd(h, 7, card->rca << 16, MMC_RSP_R1B, NULL) < 0) { LOGE("CMD7 (select) failed"); return -1; }
    if (!card->high_capacity && cmd(h, 16, 512, MMC_RSP_R1, NULL) < 0) {
        LOGE("CMD16 failed");
        return -1;
    }
    if (max_width >= 4) {
        if (app_cmd(card, 6, 2, MMC_RSP_R1, NULL) == 0)
            usdhc_set_bus_width(h, 4);
        else
            LOGW("ACMD6 (4-bit bus) failed, staying at 1 bit");
    }
    usdhc_set_clock(h, max_hz);
    card->present = true;

    LOGI("card: \"%s\" mfr 0x%02x oem 0x%04x rev %u.%u serial 0x%08lx made %u-%02u",
         card->product, card->manufacturer, card->oem, card->rev_major, card->rev_minor,
         (unsigned long)card->serial, card->mfg_year, card->mfg_month);
    LOGI("card: %s, %llu sectors (%llu MB), OCR 0x%08lx, RCA 0x%04lx, %d-bit @ %lu Hz",
         card->high_capacity ? "SDHC/SDXC" : "SDSC", (unsigned long long)card->sectors,
         (unsigned long long)(card->sectors / 2048), (unsigned long)card->ocr,
         (unsigned long)card->rca, h->bus_width, (unsigned long)h->clock_hz);
    return 0;
}

#define MAX_BLOCKS_PER_CMD 128

int sd_read(struct sd_card *card, uint64_t lba, uint32_t count, void *buf)
{
    if (!card->present) return -1;
    if (lba + count > card->sectors) {
        LOGE("read beyond end of card: lba %llu + %lu", (unsigned long long)lba, (unsigned long)count);
        return -1;
    }
    struct usdhc *h = card->host;
    kmutex_lock(&h->lock);
    int err = 0;
    uint8_t *p = buf;
    while (count && !err) {
        uint32_t n = count > MAX_BLOCKS_PER_CMD ? MAX_BLOCKS_PER_CMD : count;
        for (int attempt = 0; attempt < 3; attempt++) {
            struct mmc_cmd c = { .opcode = n > 1 ? 18 : 17,
                                 .arg = card->high_capacity ? (uint32_t)lba : (uint32_t)(lba * 512),
                                 .rsp = MMC_RSP_R1 };
            struct mmc_data d = { .buf = p, .blksz = 512, .blocks = n, .write = false };
            err = usdhc_cmd(h, &c, &d);
            if (!err) break;
            LOGW("read lba %llu x%lu failed (attempt %d)", (unsigned long long)lba, (unsigned long)n, attempt + 1);
            if (n > 1) cmd(h, 12, 0, MMC_RSP_R1B, NULL);
            wait_ready(card, 500000);
        }
        lba += n; p += n * 512; count -= n;
    }
    kmutex_unlock(&h->lock);
    return err;
}

int sd_write(struct sd_card *card, uint64_t lba, uint32_t count, const void *buf)
{
    if (!card->present) return -1;
    if (lba + count > card->sectors) {
        LOGE("write beyond end of card: lba %llu + %lu", (unsigned long long)lba, (unsigned long)count);
        return -1;
    }
    struct usdhc *h = card->host;
    kmutex_lock(&h->lock);
    int err = 0;
    const uint8_t *p = buf;
    while (count && !err) {
        uint32_t n = count > MAX_BLOCKS_PER_CMD ? MAX_BLOCKS_PER_CMD : count;
        for (int attempt = 0; attempt < 3; attempt++) {
            struct mmc_cmd c = { .opcode = n > 1 ? 25 : 24,
                                 .arg = card->high_capacity ? (uint32_t)lba : (uint32_t)(lba * 512),
                                 .rsp = MMC_RSP_R1 };
            struct mmc_data d = { .buf = (void *)p, .blksz = 512, .blocks = n, .write = true };
            err = usdhc_cmd(h, &c, &d);
            if (!err)
                err = wait_ready(card, 1000000);
            if (!err) break;
            LOGW("write lba %llu x%lu failed (attempt %d)", (unsigned long long)lba, (unsigned long)n, attempt + 1);
            if (n > 1) cmd(h, 12, 0, MMC_RSP_R1B, NULL);
            wait_ready(card, 1000000);
        }
        lba += n; p += n * 512; count -= n;
    }
    kmutex_unlock(&h->lock);
    return err;
}
