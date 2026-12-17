/*
 * GlyphexOS - i.MX6SLL EPDC (Electrophoretic Display Controller) driver.
 *
 * Register map: i.MX6SLL reference manual EPDC chapter (cross-checked with
 * NXP's epdc_v2_regs.h). Panel timing ("PENG060D", 1448x1072 @ 85 Hz,
 * 80 MHz pixel clock) was recovered from the stock Kobo kernel's EPDC mode
 * table, since this exact panel needs exactly these values.
 *
 * The controller runs in NXP's "standard mode", exactly like the stock Kobo
 * kernel on this SoC (EPDC rev 3.0): the PXP waveform engine computes the
 * 16-bit working buffer for every update (drivers/epdc/pxp.c) and the EPDC
 * only scans it (FORMAT = external 16-bit working buffer). The EPDC's own
 * working-buffer processing, used by GlyphexOS <= 0.1.1, is not what this SoC
 * is meant to run: it left old content on screen and inverted the image.
 *
 * Every update gets a fresh LUT number; LUT numbers are only reused after a
 * PXP clean-up pass has removed them from the working buffer (otherwise the
 * pixels of an old update would be driven again). LUT 0 is the INIT clear.
 *
 * One update runs at a time and is always allowed to finish (an interrupted
 * update leaves pixels DC-unbalanced). Panel-health rules implemented here
 * (docs/display-refresh.md):
 *  - only waveform modes with valid tables are ever used;
 *  - the panel temperature is re-read before an update when the last reading
 *    is older than 60 s, and updates outside 0..50 C are logged;
 *  - partial updates where no pixel changed are skipped entirely;
 *  - the high-voltage rails are switched off shortly after the last update
 *    and never while an update is running.
 */
#define LOG_TAG "epdc"
#include <glyphex/epdc.h>
#include <glyphex/imx6sll.h>
#include <glyphex/ccm.h>
#include <glyphex/arch.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include "pxp.h"

#include <stdlib.h>
#include <string.h>

/* Registers */
#define CTRL        0x000
#define CTRL_SET    0x004
#define CTRL_CLR    0x008
#define WB_ADDR_TCE 0x010
#define WVADDR      0x020
#define WB_ADDR     0x030
#define RES         0x040
#define FORMAT      0x050
#define WB_FIELD3   0x090
#define FIFOCTRL    0x0A0
#define UPD_ADDR    0x100
#define UPD_STRIDE  0x110
#define UPD_CORD    0x120
#define UPD_SIZE    0x140
#define UPD_CTRL    0x160
#define UPD_FIXED   0x180
#define TEMP        0x1A0
#define AUTOWV_LUT  0x1C0
#define TCE_CTRL    0x200
#define TCE_SDCFG   0x220
#define TCE_GDCFG   0x240
#define TCE_HSCAN1  0x260
#define TCE_HSCAN2  0x280
#define TCE_VSCAN   0x2A0
#define TCE_OE      0x2C0
#define TCE_POLARITY 0x2E0
#define TCE_TIMING1 0x300
#define TCE_TIMING2 0x310
#define TCE_TIMING3 0x320
#define IRQ_MASK1   0x3C0
#define IRQ_MASK2   0x3D0
#define IRQ1        0x3E0
#define IRQ1_CLR    0x3E8
#define IRQ2        0x3F0
#define IRQ2_CLR    0x3F8
#define IRQ_MASK    0x400
#define IRQ         0x420
#define IRQ_CLR     0x428
#define STATUS_LUTS 0x440
#define STATUS_LUTS2 0x450
#define STATUS_NEXTLUT 0x460
#define STATUS_COL  0x480
#define STATUS      0x4A0
#define DEBUG       0x500
#define DEBUG_LUT   0x530
#define GPIO        0x700
#define VERSION     0x7F0

#define CTRL_SFTRST          (1u << 31)
#define CTRL_CLKGATE         (1u << 30)
#define CTRL_UPD_DATA_SWIZZLE_MASK  0xC0u
#define CTRL_UPD_DATA_ALL_BYTES_SWAP 0x40u
#define FORMAT_TFT_2BIT      0x0u
#define FORMAT_WB_EXTERNAL16 0x2000u
#define FORMAT_BUF_P4N       0x400u
#define UPD_CTRL_STANDARD    (1u << 31)      /* NXP standard-mode marker (= USE_FIXED bit) */
#define UPD_CTRL_USE_FIXED   (1u << 31)
#define UPD_CTRL_FULL        (1u << 0)
#define UPD_FIXED_FIXNP_EN   (1u << 31)
#define UPD_FIXED_FIXCP_EN   (1u << 30)
#define IRQ_WB_CMPLT         (1u << 16)
#define IRQ_LUT_COL          (1u << 17)
#define IRQ_TCE_UNDERRUN     (1u << 18)
#define IRQ_FRAME_END        (1u << 19)
#define IRQ_BUS_ERROR        (1u << 20)
#define IRQ_TCE_IDLE         (1u << 21)
#define IRQ_UPD_DONE         (1u << 22)
#define STATUS_WB_BUSY       (1u << 0)
#define STATUS_LUTS_BUSY     (1u << 1)
#define NEXTLUT_VALID        (1u << 8)

/* Panel "PENG060D" from the stock kernel's mode table. */
static const struct {
    uint32_t pixclk, left, right, upper, lower, hsync, vsync;
    uint32_t vscan_holdoff, sdoed_width, sdoed_delay, sdoez_width, sdoez_delay;
    uint32_t gdclk_hp, gdsp_offs, gdoe_offs, gdclk_offs, num_ce;
} panel = {
    80000000, 16, 102, 4, 4, 28, 2,
    4, 10, 20, 10, 20,
    562, 662, 0, 225, 3,
};

static bool     ready;
static uint32_t version, rev;
static uint8_t *working_buf;      /* 16 bpp, uncached */
static uint8_t *update_buf;       /* 8 bpp, uncached, EPD_WIDTH stride */
static uint8_t *y4c_buf;          /* PXP side output, 8 bpp */
static uint8_t *black_buf;        /* all-zero source for the LUT clean-up pass */
static uint64_t used_luts = 1;    /* LUT numbers present in the working buffer (bit 0: INIT) */
static uint32_t n_cleanups;
static uint8_t *shadow;           /* what the panel shows now (cached copy) */
static int      temp_index, temp_c = 20;
static uint64_t last_update_us, last_temp_us;
static uint32_t n_updates, power_off_delay_ms = 1000;
static volatile bool in_update;
static kmutex_t epdc_lock;         /* one user of the controller at a time */
static struct epdc_stats st;

static inline uint32_t rd(uint32_t r)              { return readl(EPDC_BASE + r); }
static inline void     wr(uint32_t r, uint32_t v)  { writel(v, EPDC_BASE + r); }

bool epdc_ready(void) { return ready; }
uint32_t epdc_version(void) { return version; }
uint32_t epdc_update_count(void) { return n_updates; }
int epdc_temperature(void) { return temp_c; }
bool epdc_busy(void) { return in_update; }
void epdc_set_power_off_delay(uint32_t ms) { power_off_delay_ms = ms < 100 ? 100 : ms; }

void epdc_get_stats(struct epdc_stats *s)
{
    *s = st;
    s->temp_c = temp_c;
    s->temp_index = temp_index;
}

int epdc_format_stats(char *b, size_t n)
{
    const struct waveform_info *wf = waveform_info();
    int pos = ksnprintf(b, n, "panel_temperature_c: %d (waveform range %d)\n", temp_c, temp_index);
    pos += ksnprintf(b + pos, n - pos, "rails_on_ms: %llu\npower_cycles: %lu\nbusy_ms: %llu\n",
                     (unsigned long long)tps65185_rails_on_ms(), (unsigned long)tps65185_power_cycles(),
                     (unsigned long long)st.busy_ms);
    pos += ksnprintf(b + pos, n - pos, "skipped_unchanged: %lu\nfailures: %lu\npixels_driven: %llu\n",
                     (unsigned long)st.skipped, (unsigned long)st.failures,
                     (unsigned long long)st.pixels_driven);
    pos += ksnprintf(b + pos, n - pos, "temperature_reads: %lu\nout_of_range_updates: %lu\n",
                     (unsigned long)st.temp_reads, (unsigned long)st.out_of_range_updates);
    pos += ksnprintf(b + pos, n - pos, "pxp_jobs: %lu\npxp_collisions: %lu\nlut_cleanups: %lu\nluts_in_use: %d\n",
                     (unsigned long)pxp_job_count(), (unsigned long)pxp_collision_count(),
                     (unsigned long)n_cleanups, __builtin_popcountll(used_luts));
    pos += ksnprintf(b + pos, n - pos, "\nrole   mode  ms@now  updates\n");
    for (int r = 0; r < WF_ROLE_COUNT; r++)
        pos += ksnprintf(b + pos, n - pos, "%-6s %4d %7lu %8lu%s\n", waveform_role_name(r),
                         waveform_mode(r), (unsigned long)waveform_duration_ms(r, temp_index),
                         (unsigned long)st.updates[r], wf->role_native[r] ? "" : "  (substitute)");
    return pos;
}

void epdc_log_regs(const char *why)
{
    LOGI("register dump (%s):", why);
    LOGI("  CTRL=%08lx FORMAT=%08lx RES=%08lx WVADDR=%08lx WB_ADDR=%08lx WB_TCE=%08lx",
         (unsigned long)rd(CTRL), (unsigned long)rd(FORMAT), (unsigned long)rd(RES),
         (unsigned long)rd(WVADDR), (unsigned long)rd(WB_ADDR), (unsigned long)rd(WB_ADDR_TCE));
    LOGI("  UPD_ADDR=%08lx STRIDE=%08lx CORD=%08lx SIZE=%08lx CTRL=%08lx FIXED=%08lx TEMP=%08lx",
         (unsigned long)rd(UPD_ADDR), (unsigned long)rd(UPD_STRIDE), (unsigned long)rd(UPD_CORD),
         (unsigned long)rd(UPD_SIZE), (unsigned long)rd(UPD_CTRL), (unsigned long)rd(UPD_FIXED),
         (unsigned long)rd(TEMP));
    LOGI("  TCE_CTRL=%08lx SDCFG=%08lx GDCFG=%08lx HSCAN1=%08lx HSCAN2=%08lx VSCAN=%08lx OE=%08lx",
         (unsigned long)rd(TCE_CTRL), (unsigned long)rd(TCE_SDCFG), (unsigned long)rd(TCE_GDCFG),
         (unsigned long)rd(TCE_HSCAN1), (unsigned long)rd(TCE_HSCAN2), (unsigned long)rd(TCE_VSCAN),
         (unsigned long)rd(TCE_OE));
    LOGI("  POL=%08lx TIMING1=%08lx TIMING2=%08lx TIMING3=%08lx FIFOCTRL=%08lx GPIO=%08lx",
         (unsigned long)rd(TCE_POLARITY), (unsigned long)rd(TCE_TIMING1),
         (unsigned long)rd(TCE_TIMING2), (unsigned long)rd(TCE_TIMING3),
         (unsigned long)rd(FIFOCTRL), (unsigned long)rd(GPIO));
    LOGI("  IRQ=%08lx IRQ1=%08lx IRQ2=%08lx MASK=%08lx STATUS=%08lx LUTS=%08lx LUTS2=%08lx "
         "NEXTLUT=%08lx COL=%08lx DEBUG=%08lx DEBUG_LUT=%08lx",
         (unsigned long)rd(IRQ), (unsigned long)rd(IRQ1), (unsigned long)rd(IRQ2),
         (unsigned long)rd(IRQ_MASK), (unsigned long)rd(STATUS), (unsigned long)rd(STATUS_LUTS),
         (unsigned long)rd(STATUS_LUTS2), (unsigned long)rd(STATUS_NEXTLUT),
         (unsigned long)rd(STATUS_COL), (unsigned long)rd(DEBUG), (unsigned long)rd(DEBUG_LUT));
}

void epdc_set_temperature(int celsius)
{
    kmutex_lock(&epdc_lock);              /* TEMP must not change under a running update */
    int idx = waveform_temp_index(celsius);
    const struct waveform_info *wf = waveform_info();
    if (idx != temp_index || st.temp_reads == 0) {
        if (st.temp_reads) st.temp_range_changes++;
        int lo = wf->temps[idx], hi = idx + 1 < wf->trt_entries ? wf->temps[idx + 1] - 1 : 50;
        LOGI("panel %d C -> waveform temperature range %d (%d..%d C), GC16 %lu ms, GL16 %lu ms",
             celsius, idx, lo, hi, (unsigned long)waveform_duration_ms(WF_GC16, idx),
             (unsigned long)waveform_duration_ms(WF_GL16, idx));
    }
    if (celsius < 0 || celsius > 50)
        LOGW("panel temperature %d C is outside the E Ink operating range (0..50 C): "
             "updates may be slow, faint or ghost", celsius);
    temp_index = idx;
    temp_c = celsius;
    st.temp_reads++;
    last_temp_us = uptime_us();
    if (ready) wr(TEMP, (uint32_t)temp_index);
    kmutex_unlock(&epdc_lock);
}

/* The waveform depends strongly on temperature; re-read it when stale. */
static void refresh_temperature(void)
{
    if (last_temp_us && uptime_us() - last_temp_us < 60000000ull)
        return;
    int t;
    if (tps65185_read_temp(&t) == 0)
        epdc_set_temperature(t);
    else {
        LOGW("panel temperature read failed; keeping %d C", temp_c);
        last_temp_us = uptime_us();
    }
}

static void hw_setup(void)
{
    /* Soft reset, then release clock gating. */
    wr(CTRL_SET, CTRL_SFTRST);
    if (!WAIT_UNTIL(rd(CTRL) & CTRL_CLKGATE, 10000))
        LOGW("reset: CLKGATE did not assert (CTRL=0x%08lx)", (unsigned long)rd(CTRL));
    wr(CTRL_CLR, CTRL_SFTRST);
    wr(CTRL_CLR, CTRL_CLKGATE);
    if (!WAIT_UNTIL(!(rd(CTRL) & (CTRL_SFTRST | CTRL_CLKGATE)), 10000))
        LOGW("reset: controller did not leave reset (CTRL=0x%08lx)", (unsigned long)rd(CTRL));

    /* As NXP's driver in standard mode: update data byte swap, LUT data
     * not swapped, external 16-bit working buffer built by the PXP. */
    wr(CTRL_SET, CTRL_UPD_DATA_ALL_BYTES_SWAP);
    uint32_t fmt = FORMAT_TFT_2BIT | FORMAT_WB_EXTERNAL16 | FORMAT_BUF_P4N;
    wr(FORMAT, fmt);
    if (rd(FORMAT) != fmt)
        LOGW("FORMAT reads back 0x%08lx after writing 0x%08lx", (unsigned long)rd(FORMAT), (unsigned long)fmt);
    /* Advanced-algorithm waveforms use WB bit 8 as "PTS" (waveform header
     * byte 0x24 & 0x0C, as in mxc_epdc_v2_fb.c). */
    wr(WB_FIELD3, waveform_info()->advanced ? ((7u << 13) | (8u << 8) | (8u << 4) | 1u) : 0);
    wr(FIFOCTRL, (100u << 16) | (200u << 8) | 100u);
    wr(TEMP, (uint32_t)temp_index);
    wr(RES, ((uint32_t)EPD_HEIGHT << 16) | EPD_WIDTH);

    wr(TCE_CTRL, (panel.vscan_holdoff << 16) | 2 /* 4 pixels per SDCLK */);
    wr(TCE_HSCAN1, (panel.hsync << 16) | panel.hsync);
    wr(TCE_HSCAN2, (panel.right << 16) | panel.left);
    wr(TCE_VSCAN, (panel.lower << 16) | (panel.upper << 8) | panel.vsync);
    wr(TCE_OE, (panel.sdoed_width << 24) | (panel.sdoed_delay << 16) |
               (panel.sdoez_width << 8) | panel.sdoez_delay);
    wr(TCE_TIMING1, 0);
    wr(TCE_TIMING2, (panel.gdclk_hp << 16) | panel.gdsp_offs);
    wr(TCE_TIMING3, (panel.gdoe_offs << 16) | panel.gdclk_offs);
    wr(TCE_SDCFG, (1u << 21) /* SDCLK_HOLD */ | (1u << 20) /* SDSHR */ |
                  (panel.num_ce << 16) | (1u << 14) /* FLIP_PIXELS */ |
                  (EPD_WIDTH / panel.num_ce));
    wr(TCE_GDCFG, 0x10);                                   /* GDRL */
    wr(TCE_POLARITY, 0x2 | 0x4 | 0x8);                     /* SDLE, SDOE, GDOE active high */
    wr(IRQ_MASK, IRQ_TCE_UNDERRUN);
    wr(GPIO, 0);

    wr(WVADDR, (uint32_t)(uintptr_t)waveform_data());
    wr(WB_ADDR, (uint32_t)(uintptr_t)working_buf);
    wr(WB_ADDR_TCE, (uint32_t)(uintptr_t)working_buf);
}

int epdc_init(void)
{
    kmutex_init(&epdc_lock);
    const struct waveform_info *wf = waveform_info();
    if (!wf->loaded) {
        LOGE("no waveform loaded; display cannot be driven");
        return -1;
    }
    if (!ccm_enable_pll3()) {
        LOGE("PLL3 unavailable for the pixel clock");
        return -1;
    }
    uint32_t pix = ccm_set_epdc_pix(panel.pixclk);
    if (pix < panel.pixclk / 100 * 99 || pix > panel.pixclk / 100 * 101)
        LOGW("pixel clock %lu Hz differs from the panel's %lu Hz", (unsigned long)pix,
             (unsigned long)panel.pixclk);

    version = rd(VERSION);
    rev = ((version >> 24) & 0xFF) * 10 + ((version >> 16) & 0xFF);
    LOGI("EPDC version register 0x%08lx (rev %lu.%lu, step %lu)", (unsigned long)version,
         (unsigned long)(rev / 10), (unsigned long)(rev % 10), (unsigned long)(version & 0xFFFF));
    if (version == 0 || version == 0xFFFFFFFFu) {
        LOGE("EPDC does not respond (no EPDC on this SoC / clock off?)");
        return -1;
    }

    working_buf = dma_alloc((size_t)EPD_WIDTH * EPD_HEIGHT * 2, 4096);
    update_buf = dma_alloc((size_t)EPD_WIDTH * EPD_HEIGHT, 4096);
    shadow = malloc((size_t)EPD_WIDTH * EPD_HEIGHT);
    y4c_buf = dma_alloc((size_t)EPD_WIDTH * EPD_HEIGHT, 4096);
    black_buf = dma_alloc((size_t)EPD_WIDTH * EPD_HEIGHT, 4096);
    if (!working_buf || !update_buf || !shadow || !y4c_buf || !black_buf) {
        LOGE("out of DMA memory");
        return -1;
    }
    uint16_t *wb = (uint16_t *)working_buf;
    for (size_t i = 0; i < (size_t)EPD_WIDTH * EPD_HEIGHT; i++)
        wb[i] = 0x00F0;                                     /* all pixels white */
    memset(update_buf, 0xFF, (size_t)EPD_WIDTH * EPD_HEIGHT);
    memset(shadow, 0xFF, (size_t)EPD_WIDTH * EPD_HEIGHT);
    memset(black_buf, 0x00, (size_t)EPD_WIDTH * EPD_HEIGHT);
    if (pxp_init() < 0) {
        LOGE("PXP waveform engine unavailable: the display cannot be driven correctly");
        return -1;
    }

    int t = 20;
    if (tps65185_read_temp(&t) < 0)
        LOGW("panel temperature unknown, assuming 20 C");
    epdc_set_temperature(t);

    hw_setup();
    LOGI("panel PENG060D %dx%d, pixclk %lu Hz, %lu chip enables, temperature range %d",
         EPD_WIDTH, EPD_HEIGHT, (unsigned long)pix, (unsigned long)panel.num_ce, temp_index);
    epdc_log_regs("after init");
    ready = true;
    return 0;
}

static uint64_t active_luts(void)
{
    return (uint64_t)rd(STATUS_LUTS) | ((uint64_t)rd(STATUS_LUTS2) << 32);
}

/* A LUT number not present in the working buffer. When all 63 are used, a
 * PXP pass removes the finished ones first (NXP epdc_choose_next_lut). */
static int pick_lut(void)
{
    if (used_luts == ~0ull) {
        uint64_t done = used_luts & ~active_luts() & ~1ull;
        struct pxp_wfe_job j = {
            .src_paddr = (uint32_t)(uintptr_t)black_buf, .src_stride = EPD_WIDTH,
            .wb_paddr = (uint32_t)(uintptr_t)working_buf, .wb_stride = EPD_WIDTH,
            .y4c_paddr = (uint32_t)(uintptr_t)y4c_buf,
            .x = 0, .y = 0, .w = EPD_WIDTH, .h = EPD_HEIGHT, .lut = 0,
            .cleanup = true, .cleanup_luts = done, .active_luts = active_luts(),
        };
        uint64_t t0 = uptime_us();
        if (pxp_wfe_run(&j) < 0) {
            LOGE("LUT clean-up pass failed");
            return -1;
        }
        used_luts &= ~done;
        used_luts |= 1;
        n_cleanups++;
        LOGD("LUT clean-up #%lu: freed %d LUTs in %lu us", (unsigned long)n_cleanups,
             __builtin_popcountll(done), (unsigned long)(uptime_us() - t0));
    }
    int lut = __builtin_ctzll(~used_luts);
    used_luts |= 1ull << lut;
    return lut;
}

static bool lut_done(int lut)
{
    if (rev < 20)
        return rd(IRQ) & (1u << lut);
    return lut < 32 ? (rd(IRQ1) & (1u << lut)) : (rd(IRQ2) & (1u << (lut - 32)));
}

static void lut_clear(int lut)
{
    if (rev < 20) wr(IRQ_CLR, 1u << lut);
    else if (lut < 32) wr(IRQ1_CLR, 1u << lut);
    else wr(IRQ2_CLR, 1u << (lut - 32));
}

static int submit_and_wait(int lut, uint32_t upd_ctrl, uint32_t fixed, const char *what)
{
    uint64_t t0 = uptime_us();
    in_update = true;
    lut_clear(lut);
    wr(IRQ_CLR, IRQ_WB_CMPLT | IRQ_LUT_COL | IRQ_TCE_UNDERRUN | IRQ_BUS_ERROR | IRQ_UPD_DONE);
    wr(UPD_FIXED, fixed);
    wr(UPD_CTRL, upd_ctrl | ((uint32_t)lut << 16));

    /* The EPDC has taken the update once its working-buffer stage is idle
     * (standard mode: WB_CMPLT is only reliable for fixed-value updates). */
    if (!WAIT_UNTIL(!(rd(STATUS) & STATUS_WB_BUSY) || (rd(IRQ) & IRQ_WB_CMPLT), 1000000)) {
        LOGE("%s: working buffer stage still busy after 1 s", what);
        epdc_log_regs("WB timeout");
        st.failures++;
        in_update = false;
        return -1;
    }
    uint64_t t_wb = uptime_us();
    /* Panel refresh finished when the LUT's completion bit is set. */
    uint64_t start = uptime_us();
    while (!lut_done(lut)) {
        if (uptime_us() - start > 5000000) {
            LOGE("%s: LUT %d did not complete within 5 s", what, lut);
            epdc_log_regs("LUT timeout");
            st.failures++;
            in_update = false;
            return -1;
        }
        msleep(2);
    }
    uint32_t irq = rd(IRQ);
    if (irq & (IRQ_TCE_UNDERRUN | IRQ_BUS_ERROR))
        LOGW("%s: IRQ status 0x%08lx (underrun/bus error)", what, (unsigned long)irq);
    lut_clear(lut);
    wr(IRQ_CLR, IRQ_WB_CMPLT | IRQ_LUT_COL | IRQ_UPD_DONE);
    uint64_t total = uptime_us() - t0;
    LOGD("%s: LUT %d, WB %lu us, total %lu ms", what, lut,
         (unsigned long)(t_wb - t0), (unsigned long)(total / 1000));
    n_updates++;
    st.busy_ms += total / 1000;
    last_update_us = uptime_us();
    in_update = false;
    return 0;
}

static int prepare_power(void)
{
    refresh_temperature();
    if (temp_c < 0 || temp_c > 50)
        st.out_of_range_updates++;
    if (tps65185_power_up() < 0) {
        LOGE("panel power rails failed to start");
        return -1;
    }
    wr(TEMP, (uint32_t)temp_index);
    return 0;
}

static int clear_init_locked(void);
int epdc_clear_init(void)
{
    if (!ready) return -1;
    kmutex_lock(&epdc_lock);
    int r = clear_init_locked();
    kmutex_unlock(&epdc_lock);
    return r;
}

static int clear_init_locked(void)
{
    if (prepare_power() < 0) return -1;
    int lut = 0;                       /* as NXP draw_mode0: LUT 0, fixed values */
    wr(UPD_ADDR, 0);
    wr(UPD_STRIDE, 0);
    wr(UPD_CORD, 0);
    wr(UPD_SIZE, ((uint32_t)EPD_HEIGHT << 16) | EPD_WIDTH);
    LOGI("full-screen INIT clear (mode %d, fixed white)...", waveform_mode(WF_INIT));
    int r = submit_and_wait(lut,
                            UPD_CTRL_USE_FIXED | ((uint32_t)waveform_mode(WF_INIT) << 8) | UPD_CTRL_FULL,
                            UPD_FIXED_FIXNP_EN | UPD_FIXED_FIXCP_EN | (0xFFu << 8) | 0xFFu,
                            "INIT clear");
    /* The panel is white now. The working buffer keeps its initial 0x00F0
     * entries (next state = white, LUT 0), as in NXP's driver. */
    if (r == 0) {
        memset(shadow, 0xFF, (size_t)EPD_WIDTH * EPD_HEIGHT);
        memset(update_buf, 0xFF, (size_t)EPD_WIDTH * EPD_HEIGHT);
        st.updates[WF_INIT]++;
        LOGI("INIT clear done");
    }
    return r;
}

const uint8_t *epdc_panel_image(void) { return ready ? shadow : NULL; }

int epdc_adopt_image(const uint8_t *img)
{
    if (!ready || !shadow) return -1;
    kmutex_lock(&epdc_lock);
    volatile uint16_t *wb = (volatile uint16_t *)working_buf;
    for (size_t i = 0; i < (size_t)EPD_WIDTH * EPD_HEIGHT; i++) wb[i] = (uint16_t)(img[i] & 0xF0);
    memcpy(shadow, img, (size_t)EPD_WIDTH * EPD_HEIGHT);
    memcpy(update_buf, img, (size_t)EPD_WIDTH * EPD_HEIGHT);
    kmutex_unlock(&epdc_lock);
    return 0;
}

static bool clip(int *x, int *y, int *w, int *h)
{
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*x + *w > EPD_WIDTH) *w = EPD_WIDTH - *x;
    if (*y + *h > EPD_HEIGHT) *h = EPD_HEIGHT - *y;
    return *w > 0 && *h > 0;
}

uint32_t epdc_count_changed(const uint8_t *src, int x, int y, int w, int h)
{
    if (!shadow || !clip(&x, &y, &w, &h)) return 0;
    uint32_t n = 0;
    for (int row = y; row < y + h; row++) {
        const uint8_t *a = src + (size_t)row * EPD_WIDTH + x, *b = shadow + (size_t)row * EPD_WIDTH + x;
        if (!memcmp(a, b, (size_t)w)) continue;
        for (int i = 0; i < w; i++)
            n += a[i] != b[i];
    }
    return n;
}

static inline bool is_bw(uint8_t v) { return v == 0x00 || v == 0xFF; }

bool epdc_region_is_bw(const uint8_t *src, int x, int y, int w, int h, bool *panel_bw)
{
    bool nbw = true, obw = true;
    if (shadow && clip(&x, &y, &w, &h)) {
        for (int row = y; row < y + h && (nbw || obw); row++) {
            const uint8_t *a = src + (size_t)row * EPD_WIDTH + x, *b = shadow + (size_t)row * EPD_WIDTH + x;
            for (int i = 0; i < w; i++) {
                if (!is_bw(a[i])) nbw = false;
                if (!is_bw(b[i])) obw = false;
            }
        }
    }
    if (panel_bw) *panel_bw = obw;
    return nbw;
}

/*
 * DU4 only drives the grays 0, 5, 10 and 15. Anti-aliased text has its
 * edges on the other 12 levels, which DU4 leaves half-driven: typed letters
 * came out fuzzy, and since the shadow then claimed the panel showed the
 * exact pixels, the crisp GL16 redraw after a typing pause found "no pixel
 * changed" and was skipped. So the update buffer (and with it the shadow)
 * gets each pixel snapped to the nearest DU4 gray: the panel shows exactly
 * that, sharp, and the next GL16 update of the area sees the difference to
 * the real anti-aliased pixels and restores them.
 */
static void copy_snapped_du4(uint8_t *dst, const uint8_t *src, int w)
{
    static uint8_t row[EPD_WIDTH];               /* cached: update_buf is not */
    for (int i = 0; i < w; i++) {
        uint8_t v = src[i];
        row[i] = (v == 0x00 || v == 0xFF) ? v : (uint8_t)(((v + 42) / 85) * 85);   /* 0x00 0x55 0xAA 0xFF */
    }
    memcpy(dst, row, (size_t)w);
}

static int update_locked(const uint8_t *src, int x, int y, int w, int h, enum wf_role role, bool full);
static int submit_region(int x, int y, int w, int h, enum wf_role role, int mode, bool full,
                         uint32_t changed);
int epdc_update(const uint8_t *src, int x, int y, int w, int h, enum wf_role role, bool full)
{
    if (!ready) return -1;
    kmutex_lock(&epdc_lock);
    int r = update_locked(src, x, y, w, h, role, full);
    kmutex_unlock(&epdc_lock);
    return r;
}

static int update_locked(const uint8_t *src, int x, int y, int w, int h, enum wf_role role, bool full)
{
    int mode = waveform_mode(role);
    if (mode < 0 || (uint32_t)mode >= waveform_info()->mode_count) {
        LOGE("waveform mode %d (%s) not valid in this waveform (%lu usable modes); refusing",
             mode, waveform_role_name(role), (unsigned long)waveform_info()->mode_count);
        return -1;
    }
    /* Clip and align x/width to 8 pixels (EPDC v2 restriction). */
    if (!clip(&x, &y, &w, &h)) return 0;
    int x0 = x & ~7, x1 = (x + w + 7) & ~7;
    if (x1 > EPD_WIDTH) x1 = EPD_WIDTH;
    x = x0;
    w = x1 - x0;

    uint32_t changed = epdc_count_changed(src, x, y, w, h);
    if (!changed && !full) {
        st.skipped++;
        LOGD("update %dx%d+%d+%d %s: no pixel changed, skipped", w, h, x, y, waveform_role_name(role));
        return 0;
    }

    for (int row = 0; row < h; row++) {
        uint8_t *d = update_buf + (size_t)(y + row) * EPD_WIDTH + x;
        const uint8_t *sr = src + (size_t)(y + row) * EPD_WIDTH + x;
        if (role == WF_DU4) copy_snapped_du4(d, sr, w);
        else memcpy(d, sr, (size_t)w);
    }
    return submit_region(x, y, w, h, role, mode, full, changed);
}

/* update_buf holds the new pixels of the region: let the PXP build the
 * working buffer, then start the EPDC on it. */
static int submit_region(int x, int y, int w, int h, enum wf_role role, int mode, bool full,
                         uint32_t changed)
{
    if (prepare_power() < 0) return -1;
    int lut = pick_lut();
    if (lut < 0) return -1;
    struct pxp_wfe_job j = {
        .src_paddr = (uint32_t)(uintptr_t)update_buf, .src_stride = EPD_WIDTH,
        .src_left = x, .src_top = y,
        .wb_paddr = (uint32_t)(uintptr_t)working_buf, .wb_stride = EPD_WIDTH,
        .y4c_paddr = (uint32_t)(uintptr_t)y4c_buf,
        .x = x, .y = y, .w = w, .h = h, .lut = lut, .partial = !full,
        .active_luts = active_luts(),
    };
    /* For the first updates, log what the PXP made of 8 working-buffer
     * entries in the middle of the region (CP bits 3:0, NP 7:4, LUT 15:10). */
    static unsigned n_diag;
    const uint16_t *wbp = (const uint16_t *)working_buf + (size_t)(y + h / 2) * EPD_WIDTH + x + w / 2;
    const uint8_t *np = update_buf + (size_t)(y + h / 2) * EPD_WIDTH + x + w / 2;
    uint16_t before[8];
    bool diag = n_diag < 4 && x + w / 2 + 8 <= EPD_WIDTH;
    if (diag) memcpy(before, wbp, sizeof(before));
    uint64_t t_pxp = uptime_us();
    if (pxp_wfe_run(&j) < 0) {
        st.failures++;
        return -1;
    }
    t_pxp = uptime_us() - t_pxp;
    if (diag) {
        n_diag++;
        LOGI("WB check (update %u, lut %d, pixel %d,%d): new %02x %02x %02x %02x %02x %02x %02x %02x | "
             "before %04x %04x %04x %04x %04x %04x %04x %04x | after %04x %04x %04x %04x %04x %04x %04x %04x",
             n_diag, lut, x + w / 2, y + h / 2, np[0], np[1], np[2], np[3], np[4], np[5], np[6], np[7],
             before[0], before[1], before[2], before[3], before[4], before[5], before[6], before[7],
             wbp[0], wbp[1], wbp[2], wbp[3], wbp[4], wbp[5], wbp[6], wbp[7]);
    }
    wr(UPD_ADDR, 0);
    wr(UPD_STRIDE, 0);
    wr(UPD_CORD, ((uint32_t)y << 16) | (uint32_t)x);
    wr(UPD_SIZE, ((uint32_t)h << 16) | (uint32_t)w);
    char what[96];
    ksnprintf(what, sizeof(what), "update %dx%d+%d+%d %s(%d)%s, %lu px changed, PXP %lu us", w, h, x, y,
              waveform_role_name(role), mode, full ? " full" : "", (unsigned long)changed,
              (unsigned long)t_pxp);
    int r = submit_and_wait(lut, UPD_CTRL_STANDARD | ((uint32_t)mode << 8) | (full ? UPD_CTRL_FULL : 0),
                            0, what);
    if (r == 0) {
        /* The panel now shows what was submitted. On failure the shadow
         * keeps the old state. */
        for (int row = 0; row < h; row++)
            memcpy(shadow + (size_t)(y + row) * EPD_WIDTH + x,
                   update_buf + (size_t)(y + row) * EPD_WIDTH + x, (size_t)w);
        st.updates[role]++;
        st.pixels_driven += full ? (uint64_t)w * h : changed;
    }
    return r;
}

/* Drive a rectangle from one fixed gray to another without using the update
 * buffer (EPDC fixed-value mode, the same mechanism as the INIT clear). */
static int fill_fixed_locked(int x, int y, int w, int h, uint8_t from, uint8_t to, enum wf_role role);
int epdc_fill_fixed(int x, int y, int w, int h, uint8_t from, uint8_t to, enum wf_role role)
{
    if (!ready) return -1;
    kmutex_lock(&epdc_lock);
    int r = fill_fixed_locked(x, y, w, h, from, to, role);
    kmutex_unlock(&epdc_lock);
    return r;
}

static int fill_fixed_locked(int x, int y, int w, int h, uint8_t from, uint8_t to, enum wf_role role)
{
    (void)from;
    int mode = waveform_mode(role);
    if (!clip(&x, &y, &w, &h)) return 0;
    int x0 = x & ~7, x1 = (x + w + 7) & ~7;
    if (x1 > EPD_WIDTH) x1 = EPD_WIDTH;
    for (int row = y; row < y + h; row++)
        memset(update_buf + (size_t)row * EPD_WIDTH + x0, to, (size_t)(x1 - x0));
    return submit_region(x0, y, x1 - x0, h, role, mode, true, (uint32_t)((x1 - x0) * h));
}

/* Never cut the rails while the panel is being driven: the update would be
 * left half done and the pixels DC-unbalanced. */
static bool panel_idle(void)
{
    return !in_update && !(rd(STATUS) & (STATUS_WB_BUSY | STATUS_LUTS_BUSY)) &&
           rd(STATUS_LUTS) == 0 && rd(STATUS_LUTS2) == 0;
}

void epdc_power_off_idle(void)
{
    if (!tps65185_powered()) return;
    if (ready) kmutex_lock(&epdc_lock);
    if (ready && !WAIT_UNTIL(panel_idle(), 5000000))
        LOGE("panel still busy after 5 s; switching the rails off anyway");
    tps65185_power_down();
    if (ready) kmutex_unlock(&epdc_lock);
}

void epdc_poll_idle(void)
{
    if (!tps65185_powered() || !ready || in_update) return;
    uint64_t idle = uptime_us() - last_update_us;
    if (idle <= (uint64_t)power_off_delay_ms * 1000) return;
    if (!kmutex_trylock(&epdc_lock)) return;            /* an update is starting */
    if (!tps65185_powered() || in_update) { kmutex_unlock(&epdc_lock); return; }
    if (panel_idle()) {
        tps65185_power_down();
    } else if (idle > (uint64_t)power_off_delay_ms * 1000 + 10000000ull) {
        LOGE("EPDC reports busy 10 s after the last update (STATUS=0x%08lx LUTS=0x%08lx); "
             "switching the rails off", (unsigned long)rd(STATUS), (unsigned long)rd(STATUS_LUTS));
        tps65185_power_down();
    }
    kmutex_unlock(&epdc_lock);
}
