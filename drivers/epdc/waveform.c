/*
 * GlyphexOS - EPDC waveform loader.
 *
 * The stock card stores the panel waveform at sector 14336, preceded by a
 * Netronix binary header in the last 16 bytes of sector 14335 (magic
 * ff f5 af ff 78 56 34 12, then a 32-bit little-endian size). The data is
 * already in the i.MX EPDC format: a 48-byte header (same layout as an E Ink
 * .wbf header), (trc + 1) temperature range bounds, one checksum byte, then
 * the waveform tables that the EPDC reads directly via EPDC_WVADDR.
 */
#define LOG_TAG "waveform"
#include <glyphex/imx6sll.h>
#include <glyphex/bootinfo.h>
#include <glyphex/epdc.h>
#include <glyphex/block.h>
#include <glyphex/arch.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <stdlib.h>
#include <string.h>

#define NTX_MAGIC_LO 0xFFAFF5FFu
#define NTX_MAGIC_HI 0x12345678u

static struct waveform_info info;
static uint8_t *wf_dma;

const struct waveform_info *waveform_info(void) { return &info; }
const void *waveform_data(void) { return wf_dma; }

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int waveform_load(struct blockdev *disk, uint32_t sector)
{
    uint8_t hdr[512];
    if (block_read(disk, sector - 1, 1, hdr) < 0) {
        LOGE("cannot read sector %lu", (unsigned long)(sector - 1));
        return -1;
    }
    if (le32(hdr + 0x1F0) != NTX_MAGIC_LO || le32(hdr + 0x1F4) != NTX_MAGIC_HI) {
        LOGE("no Netronix header before sector %lu (got %08lx %08lx): waveform missing! "
             "The image must contain the stock boot area.", (unsigned long)sector,
             (unsigned long)le32(hdr + 0x1F0), (unsigned long)le32(hdr + 0x1F4));
        return -1;
    }
    uint32_t size = le32(hdr + 0x1F8);
    if (size < 4096 || size > 16 * 1024 * 1024) {
        LOGE("implausible waveform size %lu", (unsigned long)size);
        return -1;
    }
    uint32_t nsect = (size + 511) / 512;
    uint8_t *raw = malloc((size_t)nsect * 512);
    if (!raw) {
        LOGE("out of memory for waveform (%lu bytes)", (unsigned long)size);
        return -1;
    }
    if (block_read(disk, sector, nsect, raw) < 0) {
        LOGE("read error loading waveform");
        free(raw);
        return -1;
    }
    char src[32];
    ksnprintf(src, sizeof(src), "SD sector %lu", (unsigned long)sector);
    int r = waveform_parse(raw, size, src);
    free(raw);
    return r;
}

/* Fallback when the SD card cannot be read: the copy the stock U-Boot
 * (load_ntxbins) already put in RAM and announces in the boot arguments
 * ("waveform_p=0x9fd6f800 waveform_sz=2688328"). Up to 0.5.0-pre the kernel
 * carried its own 2.7 MB copy, which pushed the image over the 4.5 MiB
 * U-Boot loads. The copy sits at the top of RAM, inside our uncached DMA
 * region: it is only used while the DMA allocator has not reached it. */
static unsigned long bootarg_hex(const char *args, const char *key)
{
    const char *p = strstr(args, key);
    return p ? strtoul(p + strlen(key), NULL, 0) : 0;
}

int waveform_load_builtin(void)
{
    const char *args = g_bootinfo.bootargs;
    unsigned long addr = bootarg_hex(args, "waveform_p="), size = bootarg_hex(args, "waveform_sz=");
    if (!addr || size < 4096 || size > (8u << 20)) {
        LOGE("no waveform from U-Boot in the boot arguments");
        return -1;
    }
    if (addr < DMA_REGION_BASE + dma_used() || addr + size > DMA_REGION_BASE + DMA_REGION_SIZE) {
        LOGE("U-Boot's waveform copy at 0x%08lx is no longer intact (device buffers use it)", addr);
        return -1;
    }
    LOGI("using U-Boot's waveform copy at 0x%08lx (%lu bytes)", addr, size);
    return waveform_parse((const uint8_t *)addr, (uint32_t)size, "U-Boot's copy in RAM");
}

/* ------------------------------------------------------------------ analysis
 *
 * Every (mode, temperature) entry is: a 64-bit frame count, then one 512-byte
 * table per frame. A table holds a 4-bit drive code per (from, to) gray pair,
 * index = to << 4 | from, low nibble first (0 = no drive, 1 = towards black,
 * 2 = towards white); the 256 pairs are repeated 4 times. This was verified on
 * this unit's waveform (docs/waveform.md).
 */
#define FRAME_BYTES 512
#define MAX_FRAMES  1000

static const char *const role_names[WF_ROLE_COUNT] = {
    "INIT", "DU", "GC16", "GL16", "REAGL", "A2", "DU4",
};

const char *waveform_role_name(enum wf_role r)
{
    return (unsigned)r < WF_ROLE_COUNT ? role_names[r] : "?";
}

static bool q64(const uint8_t *d, uint32_t size, uint32_t off, uint32_t *out)
{
    if (off + 8 > size) return false;
    if (le32(d + off + 4)) return false;               /* > 4 GB: junk */
    *out = le32(d + off);
    return true;
}

static inline unsigned drive(const uint8_t *frame, unsigned from, unsigned to)
{
    unsigned i = to << 4 | from;
    uint8_t b = frame[i >> 1];
    return (i & 1) ? b >> 4 : b & 0xF;
}

struct mode_class {
    uint16_t frames;
    uint16_t targets;          /* bit t: some pair drives towards target t */
    uint16_t pairs;            /* driven (from, to) pairs */
    bool     white_flash;      /* 15 -> 15 is driven (flashing waveform) */
};

/* Validate the tables and classify each mode; returns the number of valid
 * modes (stops at the first invalid one: the rest of the table is junk). */
static int analyse(const uint8_t *d, uint32_t size)
{
    uint32_t first = le32(d);
    int n = 0;
    struct mode_class mc[16];
    for (uint32_t m = 0; m < info.header_modes && m < 16; m++) {
        uint32_t mo;
        if (!q64(d, size, 8 * m, &mo) || mo < first || mo + 8u * info.trt_entries > size) {
            LOGI("mode table entry %lu (offset 0x%08lx) is not a valid mode: %lu usable modes",
                 (unsigned long)m, (unsigned long)mo, (unsigned long)m);
            break;
        }
        bool ok = true;
        for (int t = 0; t < info.trt_entries && ok; t++) {
            uint32_t p, nf;
            ok = q64(d, size, mo + 8u * t, &p) && p >= first && q64(d, size, p, &nf) &&
                 nf >= 1 && nf <= MAX_FRAMES && p + 8 + nf * FRAME_BYTES <= size;
            if (ok) info.frames[m][t] = (uint16_t)nf;
        }
        if (!ok) {
            LOGW("mode %lu has an invalid temperature table: %lu usable modes",
                 (unsigned long)m, (unsigned long)m);
            break;
        }
        n = (int)m + 1;
    }
    info.mode_count = (uint32_t)n;
    if (n < (int)info.header_modes)
        LOGW("waveform header lists %lu modes but only %d have valid tables; modes >= %d are "
             "never used (they would drive the panel with garbage)",
             (unsigned long)info.header_modes, n, n);
    if (n < 3) return n;

    /* Classify at the temperature range closest to 24 C. */
    int ti = waveform_temp_index(24);
    for (int m = 0; m < n; m++) {
        uint32_t mo, p, nf;
        q64(d, size, 8u * m, &mo);
        q64(d, size, mo + 8u * ti, &p);
        q64(d, size, p, &nf);
        struct mode_class *c = &mc[m];
        memset(c, 0, sizeof(*c));
        c->frames = (uint16_t)nf;
        uint16_t driven[16] = { 0 };                 /* bit 'to' per 'from' */
        for (uint32_t f = 0; f < nf; f++) {
            const uint8_t *fr = d + p + 8 + f * FRAME_BYTES;
            for (unsigned from = 0; from < 16; from++)
                for (unsigned to = 0; to < 16; to++)
                    if (drive(fr, from, to))
                        driven[from] |= (uint16_t)(1u << to);
        }
        for (unsigned from = 0; from < 16; from++) {
            c->targets |= driven[from];
            c->pairs += (uint16_t)__builtin_popcount(driven[from]);
        }
        c->white_flash = driven[15] & (1u << 15);
    }

    for (int r = 0; r < WF_ROLE_COUNT; r++) info.role_mode[r] = -1;
    info.role_mode[WF_INIT] = 0;                     /* by definition of the format */
    int gl_long = -1, gl_short = -1;
    for (int m = 1; m < n; m++) {
        const struct mode_class *c = &mc[m];
        if (c->targets == 0x8001) {                  /* black and white only */
            if (c->pairs <= 2) { if (info.role_mode[WF_A2] < 0) info.role_mode[WF_A2] = (int8_t)m; }
            else if (info.role_mode[WF_DU] < 0) info.role_mode[WF_DU] = (int8_t)m;
        } else if (c->targets == 0x8421) {           /* 0, 5, 10, 15 */
            if (info.role_mode[WF_DU4] < 0) info.role_mode[WF_DU4] = (int8_t)m;
        } else if (c->targets == 0xFFFF) {
            if (c->white_flash) {
                if (info.role_mode[WF_GC16] < 0) info.role_mode[WF_GC16] = (int8_t)m;
            } else {
                if (gl_long < 0 || c->frames > mc[gl_long].frames) gl_long = m;
                if (gl_short < 0 || c->frames < mc[gl_short].frames) gl_short = m;
            }
        }
    }
    info.role_mode[WF_GL16] = (int8_t)gl_long;
    if (gl_short >= 0 && gl_long >= 0 && mc[gl_short].frames < mc[gl_long].frames)
        info.role_mode[WF_REAGL] = (int8_t)gl_short;

    for (int r = 0; r < WF_ROLE_COUNT; r++)
        info.role_native[r] = info.role_mode[r] >= 0;
    /* Substitutes for missing roles, always towards higher fidelity. */
    if (info.role_mode[WF_GC16] < 0) info.role_mode[WF_GC16] = 2;
    if (info.role_mode[WF_GL16] < 0) info.role_mode[WF_GL16] = info.role_mode[WF_GC16];
    if (info.role_mode[WF_REAGL] < 0) info.role_mode[WF_REAGL] = info.role_mode[WF_GL16];
    if (info.role_mode[WF_DU] < 0) info.role_mode[WF_DU] = info.role_mode[WF_GL16];
    if (info.role_mode[WF_A2] < 0) info.role_mode[WF_A2] = info.role_mode[WF_DU];
    if (info.role_mode[WF_DU4] < 0) info.role_mode[WF_DU4] = info.role_mode[WF_GL16];

    for (int m = 0; m < n; m++) {
        char roles[48] = "";
        int pos = 0;
        for (int r = 0; r < WF_ROLE_COUNT; r++)
            if (info.role_mode[r] == m && info.role_native[r])
                pos += ksnprintf(roles + pos, sizeof(roles) - pos, "%s%s", pos ? "/" : "", role_names[r]);
        const struct mode_class *c = &mc[m];
        LOGI("mode %d: %3u frames (%lu ms at %u C), %2d target grays, %3u pairs, %s -> %s", m,
             c->frames, (unsigned long)(c->frames * 1000u / 85u), info.temps[ti],
             __builtin_popcount(c->targets), c->pairs, c->white_flash ? "flashing" : "no flash",
             roles[0] ? roles : "unused");
    }
    for (int r = 0; r < WF_ROLE_COUNT; r++)
        if (!info.role_native[r])
            LOGW("no %s waveform in this file; using mode %d instead", role_names[r], info.role_mode[r]);
    return n;
}

int waveform_mode(enum wf_role r)
{
    if ((unsigned)r >= WF_ROLE_COUNT || !info.loaded) return 2;
    return info.role_mode[r];
}

uint32_t waveform_duration_ms(enum wf_role r, int ti)
{
    int m = waveform_mode(r);
    if (m < 0 || m >= 16 || ti < 0 || ti >= 32) return 0;
    return info.frames[m][ti] * 1000u / 85u;        /* 85 Hz frame rate */
}

int waveform_parse(const uint8_t *raw, uint32_t size, const char *source)
{
    memset(&info, 0, sizeof(info));
    info.file_size = size;
    info.checksum = le32(raw + 0);
    info.serial = le32(raw + 8);
    info.run_type = raw[12];
    info.fpl_platform = raw[13];
    info.fpl_lot = (uint16_t)(raw[14] | raw[15] << 8);
    info.mode_version = raw[16];
    info.wf_version = raw[17];
    info.wf_subversion = raw[18];
    info.wf_type = raw[19];
    info.fpl_size = raw[20];
    info.mfg_code = raw[21];
    info.wf_revision = raw[22];
    info.frame_rate = raw[23];
    info.luts_flags = raw[0x24];
    info.advanced = (raw[0x24] & 0x0C) != 0;
    uint8_t trc = raw[0x26];
    info.trt_entries = (uint8_t)(trc + 1);
    if (info.trt_entries > sizeof(info.temps)) {
        LOGE("too many temperature ranges (%u)", info.trt_entries);
        return -1;
    }
    memcpy(info.temps, raw + 48, info.trt_entries);
    uint32_t data_off = 48 + info.trt_entries + 1;
    info.data_size = size - data_off;

    /* The mode table: one 64-bit offset per mode, each pointing to one
     * 64-bit offset per temperature range. The first entry is the offset of
     * the first temperature table, i.e. the size of the mode table. */
    uint32_t first = le32(raw + data_off);
    info.header_modes = first / 8;
    if (first % 8 || info.header_modes < 3 || info.header_modes > 32 || first >= info.data_size) {
        LOGE("waveform mode table looks wrong (first entry 0x%08lx)", (unsigned long)first);
        return -1;
    }
    if (analyse(raw + data_off, info.data_size) < 3) {
        LOGE("waveform has fewer than 3 usable modes; refusing to drive the panel with it");
        return -1;
    }

    wf_dma = dma_alloc(info.data_size, 4096);
    if (!wf_dma) {
        LOGE("no DMA memory for waveform");
        return -1;
    }
    memcpy(wf_dma, raw + data_off, info.data_size);
    info.loaded = true;

    char temps[160];
    int pos = 0;
    for (int i = 0; i < info.trt_entries && pos < (int)sizeof(temps) - 5; i++)
        pos += ksnprintf(temps + pos, sizeof(temps) - pos, "%s%d", i ? "," : "", info.temps[i]);
    LOGI("loaded %lu bytes from %s: %lu usable modes, %u temperature ranges (%s C)",
         (unsigned long)size, source, (unsigned long)info.mode_count,
         info.trt_entries, temps);
    LOGI("header: checksum 0x%08lx serial %lu run 0x%02x platform 0x%02x lot %u mode-ver 0x%02x "
         "wf-ver 0x%02x.%02x type 0x%02x fpl-size 0x%02x mfg 0x%02x rev 0x%02x frame-rate 0x%02x "
         "luts 0x%02x%s",
         (unsigned long)info.checksum, (unsigned long)info.serial, info.run_type,
         info.fpl_platform, info.fpl_lot, info.mode_version, info.wf_version,
         info.wf_subversion, info.wf_type, info.fpl_size, info.mfg_code, info.wf_revision,
         info.frame_rate, info.luts_flags, info.advanced ? " (advanced algorithm)" : "");
    LOGI("waveform data at %p (%lu bytes, uncached)", wf_dma, (unsigned long)info.data_size);
    return 0;
}

int waveform_temp_index(int c)
{
    int idx = 0;
    for (int i = 0; i < info.trt_entries; i++)
        if (c >= info.temps[i])
            idx = i;
    return idx;
}
