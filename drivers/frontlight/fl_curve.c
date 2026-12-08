/*
 * GlyphexOS - ComfortLight PRO brightness/colour curves.
 *
 * The stock Kobo kernel (Netronix lm3630a_bl.c, "dual colour" mode) does not
 * split one brightness value between the two LED banks. Instead the factory
 * calibrates the panel and stores the result in the NTX firmware blob that
 * sits on the SD card at sector 1030 (U-Boot also passes it to Linux as
 * ntxfw_p/ntxfw_sz):
 *
 *   NTX_FIRMWARE_HDR            "{NTXFW-->", name, item count
 *   item type 6 (DUALFL_HDR)    number of colours (11), default LED currents
 *                               for channel 1 (bank A, warm) and channel 2
 *                               (bank B, cold)
 *   item type 7 (DUALFL_PERCENTTAB), one 844-byte table per colour T0..T10:
 *       name[32], default currents/frequency/flags (4 bytes),
 *       bC1_Brightness[100], bC1_Current[100],
 *       bC2_Brightness[100], bC2_Current[100], dwCurrent[100] (uA), reserved[8]
 *
 * T0 is the warmest (warm bank only), T10 the coldest (cold bank only). For
 * a percentage p (1..100) and colour c the stock driver writes
 *   BRT_A = C1_Brightness[p-1], BRT_B = C2_Brightness[p-1]
 * with the banks in *exponential* mapping mode and the full-scale currents
 * taken from the table (0 = use the colour default, then the header default).
 * Every (p, c) pair was measured so the panel has the same perceived
 * brightness at every colour, which is why brightness on its own felt wrong
 * with a linear split.
 *
 * GlyphexOS keeps the warmth setting continuous (0..100) by interpolating
 * between the two neighbouring colour tables. If the blob is missing or
 * damaged, a fitted model of the stock E60K02 tables is used instead.
 */
#define LOG_TAG "frontlight"
#include <glyphex/frontlight.h>
#include <glyphex/klog.h>

#include <math.h>
#include <string.h>

#define FL_COLOURS_MAX  16
#define FL_TAB_SIZE     844
#define FW_HDR_SIZE     52          /* signature[10] name[36] items(2) version[4] */
#define ITEM_HDR_SIZE   56          /* magic[8] 0x12345678 type(2) res(2) size(4) name[36] */

static const uint8_t item_magic[8] = { 0xff, 0xfc, 0x5c, 0xc5, 0x5c, 0xc5, 0xcf, 0xff };

static struct {
    bool    loaded;
    int     colours;
    char    name[40];
    uint8_t brt[FL_COLOURS_MAX][2][100];   /* [colour][bank A/B][percent-1] */
    uint8_t cur[FL_COLOURS_MAX][2][100];   /* full-scale current code, 0 = default */
    uint8_t def_cur[FL_COLOURS_MAX][2];
    uint8_t hdr_cur[2];
} tab;

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool fl_curve_loaded(void) { return tab.loaded; }
const char *fl_curve_name(void) { return tab.loaded ? tab.name : "built-in model"; }

int fl_curve_load(const void *buf, size_t len)
{
    const uint8_t *b = buf;
    memset(&tab, 0, sizeof(tab));
    if (len < FW_HDR_SIZE || memcmp(b, "{NTXFW-->", 10)) {
        LOGW("no NTX firmware blob (signature missing): using the built-in brightness model");
        return -1;
    }
    unsigned items = le16(b + 46);
    size_t off = FW_HDR_SIZE;
    bool have_hdr = false;
    for (unsigned i = 0; i < items; i++) {
        if (off + ITEM_HDR_SIZE > len || memcmp(b + off, item_magic, 8)) {
            LOGW("NTX firmware: item %u at offset %u is damaged", i, (unsigned)off);
            break;
        }
        unsigned type = le16(b + off + 12);
        uint32_t size = le32(b + off + 16);
        const uint8_t *body = b + off + ITEM_HDR_SIZE;
        char iname[37];
        memcpy(iname, b + off + 20, 36);
        iname[36] = 0;
        if (off + ITEM_HDR_SIZE + size > len) {
            LOGW("NTX firmware: item %u (%s) runs past the end (%u bytes)", i, iname, (unsigned)size);
            break;
        }
        LOGD("NTX firmware item %u: type %u, %u bytes, \"%s\"", i, type, (unsigned)size, iname);
        if (type == 6 && size >= 8) {                     /* DUALFL_HDR */
            tab.colours = (int)le32(body);
            tab.hdr_cur[0] = body[4];
            tab.hdr_cur[1] = body[5];
            have_hdr = true;
        } else if (type == 7 && have_hdr) {               /* DUALFL_PERCENTTAB */
            int n = (int)(size / FL_TAB_SIZE);
            if (n < tab.colours) tab.colours = n;
            if (tab.colours > FL_COLOURS_MAX) tab.colours = FL_COLOURS_MAX;
            for (int c = 0; c < tab.colours; c++) {
                const uint8_t *t = body + c * FL_TAB_SIZE;
                tab.def_cur[c][0] = t[32];
                tab.def_cur[c][1] = t[33];
                memcpy(tab.brt[c][0], t + 36, 100);
                memcpy(tab.cur[c][0], t + 136, 100);
                memcpy(tab.brt[c][1], t + 236, 100);
                memcpy(tab.cur[c][1], t + 336, 100);
            }
            strncpy(tab.name, iname, sizeof(tab.name) - 1);
            tab.loaded = tab.colours >= 2;
        }
        off += ITEM_HDR_SIZE + size;
    }
    if (!tab.loaded) {
        LOGW("NTX firmware has no dual-colour front light table: using the built-in model");
        return -1;
    }
    LOGI("stock calibration \"%s\": %d colour tables, default currents A=%u B=%u",
         tab.name, tab.colours, tab.hdr_cur[0], tab.hdr_cur[1]);
    for (int c = 0; c < tab.colours; c += tab.colours - 1)
        LOGI("  T%d: 1%% A=%u B=%u, 50%% A=%u B=%u, 100%% A=%u B=%u", c,
             tab.brt[c][0][0], tab.brt[c][1][0], tab.brt[c][0][49], tab.brt[c][1][49],
             tab.brt[c][0][99], tab.brt[c][1][99]);
    return 0;
}

/* Fallback: the stock single-bank curve (exponential codes, measured from the
 * E60K02 tables) plus a log2 term for the share of the other bank. */
static float model_curve(int p)
{
    static const int px[] = { 1, 2, 3, 5, 10, 20, 30, 50, 70, 100 };
    static const int py[] = { 55, 74, 87, 104, 132, 157, 179, 199, 219, 249 };
    for (int i = 1; i < 10; i++)
        if (p <= px[i])
            return py[i - 1] + (float)(py[i] - py[i - 1]) * (p - px[i - 1]) / (px[i] - px[i - 1]);
    return 249;
}

static uint8_t model_code(int p, float share)
{
    if (share <= 0.005f) return 0;
    float v = model_curve(p) + 26.0f * log2f(share);
    if (v < 1) v = 1;
    if (v > 255) v = 255;
    return (uint8_t)(v + 0.5f);
}

static uint8_t current_for(int c, int bank, int p)
{
    uint8_t v = tab.cur[c][bank][p - 1];
    if (!v) v = tab.def_cur[c][bank];
    if (!v) v = tab.hdr_cur[bank];
    if (!v) v = bank == 0 ? 4 : 7;       /* stock driver's last resort */
    return v;
}

void fl_curve_lookup(int percent, int warmth, struct fl_levels *out)
{
    memset(out, 0, sizeof(*out));
    if (percent <= 0) return;
    if (percent > 100) percent = 100;
    if (warmth < 0) warmth = 0;
    if (warmth > 100) warmth = 100;

    if (!tab.loaded) {
        float w = warmth / 100.0f;
        out->brt_warm = model_code(percent, w);
        out->brt_cold = model_code(percent, 1.0f - w);
        out->cur_warm = 8;
        out->cur_cold = 3;
        return;
    }
    /* warmth 100 = T0 (warmest) ... warmth 0 = T(n-1) (coldest) */
    float x = (100 - warmth) * (tab.colours - 1) / 100.0f;
    int c0 = (int)x;
    if (c0 >= tab.colours - 1) c0 = tab.colours - 2;
    float f = x - c0;
    int c1 = c0 + 1;
    for (int bank = 0; bank < 2; bank++) {
        float a = tab.brt[c0][bank][percent - 1], b = tab.brt[c1][bank][percent - 1];
        float v = a + (b - a) * f;
        uint8_t code = (uint8_t)(v + 0.5f);
        /* A bank that is off in both neighbouring tables stays off. */
        if (a == 0 && b == 0) code = 0;
        uint8_t cur = current_for(f < 0.5f ? c0 : c1, bank, percent);
        if (bank == 0) { out->brt_warm = code; out->cur_warm = cur; }
        else           { out->brt_cold = code; out->cur_cold = cur; }
    }
}
