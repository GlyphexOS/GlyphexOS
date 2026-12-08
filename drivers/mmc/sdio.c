/*
 * GlyphexOS - minimal SDIO enumeration (used to detect the Wi-Fi chip).
 */
#define LOG_TAG "sdio"
#include <glyphex/mmc.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <string.h>

static int cmd52(struct usdhc *h, bool write, unsigned fn, uint32_t addr, uint8_t in, uint8_t *out)
{
    struct mmc_cmd c = {
        .opcode = 52,
        .arg = ((uint32_t)write << 31) | ((uint32_t)fn << 28) | (addr << 9) | in,
        .rsp = MMC_RSP_R1,
    };
    int r = usdhc_cmd(h, &c, NULL);
    if (r < 0)
        return r;
    if (c.resp[0] & 0xCB00) {               /* COM_CRC / ILLEGAL / ERROR / FN / OUT_OF_RANGE */
        LOGD("CMD52 fn%u addr 0x%05lx response flags 0x%04lx", fn, (unsigned long)addr,
             (unsigned long)(c.resp[0] >> 8));
        return -1;
    }
    if (out)
        *out = (uint8_t)c.resp[0];
    return 0;
}

int sdio_probe(struct usdhc *h, struct sdio_info *info)
{
    memset(info, 0, sizeof(*info));

    /* I/O reset (CCCR 0x06 bit 3) in case the card was used by the boot
     * loader; it does not answer, which is expected. */
    cmd52(h, true, 0, 0x06, 0x08, NULL);
    mdelay(2);

    struct mmc_cmd c = { .opcode = 5, .arg = 0, .rsp = MMC_RSP_R3 };
    if (usdhc_cmd(h, &c, NULL) < 0) {
        LOGE("CMD5 got no response: no SDIO card");
        return -1;
    }
    uint32_t ocr = c.resp[0] & 0x00FFFFFF;
    info->num_funcs = (c.resp[0] >> 28) & 7;
    LOGI("CMD5: OCR 0x%06lx, %u I/O function(s)", (unsigned long)ocr, info->num_funcs);

    uint64_t t0 = uptime_us();
    for (;;) {
        c = (struct mmc_cmd){ .opcode = 5, .arg = ocr & 0x00300000u, .rsp = MMC_RSP_R3 };
        if (usdhc_cmd(h, &c, NULL) < 0) {
            LOGE("CMD5 (set voltage) failed");
            return -1;
        }
        if (c.resp[0] & (1u << 31))
            break;
        if (uptime_us() - t0 > 1000000) {
            LOGE("SDIO card never became ready (resp 0x%08lx)", (unsigned long)c.resp[0]);
            return -1;
        }
        mdelay(10);
    }
    info->ocr = c.resp[0];

    c = (struct mmc_cmd){ .opcode = 3, .arg = 0, .rsp = MMC_RSP_R1 };
    if (usdhc_cmd(h, &c, NULL) < 0) { LOGE("CMD3 failed"); return -1; }
    info->rca = c.resp[0] >> 16;
    c = (struct mmc_cmd){ .opcode = 7, .arg = info->rca << 16, .rsp = MMC_RSP_R1B };
    if (usdhc_cmd(h, &c, NULL) < 0) { LOGE("CMD7 failed"); return -1; }

    uint8_t rev = 0;
    if (cmd52(h, false, 0, 0x00, 0, &rev) < 0) { LOGE("cannot read CCCR"); return -1; }
    info->cccr_rev = rev & 0xF;
    info->sdio_rev = rev >> 4;

    /* Common CIS pointer (CCCR 0x09..0x0B), walk tuples for CISTPL_MANFID. */
    uint8_t b0 = 0, b1 = 0, b2 = 0;
    cmd52(h, false, 0, 0x09, 0, &b0);
    cmd52(h, false, 0, 0x0A, 0, &b1);
    cmd52(h, false, 0, 0x0B, 0, &b2);
    uint32_t cis = (uint32_t)b0 | (uint32_t)b1 << 8 | (uint32_t)b2 << 16;
    for (int n = 0; n < 32 && cis < 0x20000; n++) {
        uint8_t code = 0, len = 0;
        if (cmd52(h, false, 0, cis, 0, &code) < 0 || code == 0xFF)
            break;
        if (cmd52(h, false, 0, cis + 1, 0, &len) < 0)
            break;
        if (code == 0x20 && len >= 4) {
            uint8_t m[4];
            for (int i = 0; i < 4; i++)
                cmd52(h, false, 0, cis + 2 + i, 0, &m[i]);
            info->vendor = (uint16_t)(m[0] | m[1] << 8);
            info->device = (uint16_t)(m[2] | m[3] << 8);
            break;
        }
        cis += 2 + len;
    }
    LOGI("SDIO card: RCA 0x%04lx, CCCR rev %u, SDIO rev %u, vendor 0x%04x device 0x%04x",
         (unsigned long)info->rca, info->cccr_rev, info->sdio_rev, info->vendor, info->device);
    return 0;
}
