/*
 * GlyphexOS - i.MX6SLL PXP waveform engine (WFE), used to build the EPDC
 * working buffer ("EPDC standard mode").
 *
 * The EPDC on the i.MX6SLL (rev 3.0) is driven exactly as the stock Kobo
 * kernel (NXP 4.1.15 mxc_epdc_v2_fb + pxp_dma_v3) drives it: for every update
 * the PXP reads the new pixels (8 bpp, upper nibble = 4-bit gray) and the
 * current 16-bit working-buffer entries, and writes back new entries:
 *
 *   bits  3..0  current pixel state (CP)
 *   bits  7..4  next pixel state (NP)
 *   bits  9..8  flags (bit 8: "PTS" for advanced waveforms)
 *   bits 15..10 LUT number driving the pixel (0 = none)
 *
 * The EPDC then only scans the working buffer. On this SoC the PXP is the
 * "V3P" variant (DT compatible "fsl,imx6ull-pxp-dma"), whose WFE-B unit
 * replaces WFE-A. The fixed engine configuration comes from NXP's driver,
 * evaluated by tools/gen_pxp_regs.py into pxp_wfe_tables.h.
 */
#define LOG_TAG "pxp"
#include "pxp.h"
#include "pxp_wfe_tables.h"
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>

static bool ready;
static uint32_t n_jobs, n_timeouts, n_collisions;

static inline uint32_t rd(uint32_t r)             { return readl(PXP_BASE + r); }
static inline void     wr(uint32_t r, uint32_t v) { writel(v, PXP_BASE + r); }

bool pxp_ready(void) { return ready; }
uint32_t pxp_job_count(void) { return n_jobs; }
uint32_t pxp_collision_count(void) { return n_collisions; }

static void write_table(const struct pxp_reg_write *t, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        wr(t[i].reg, t[i].val);
}

static bool soft_reset(void)
{
    wr(HW_PXP_CTRL_CLR, PXP_CTRL_SFTRST);
    wr(HW_PXP_CTRL_CLR, PXP_CTRL_CLKGATE);
    wr(HW_PXP_CTRL_SET, PXP_CTRL_SFTRST);
    bool ok = WAIT_UNTIL(rd(HW_PXP_CTRL) & PXP_CTRL_CLKGATE, 10000);
    wr(HW_PXP_CTRL_CLR, PXP_CTRL_SFTRST);
    wr(HW_PXP_CTRL_CLR, PXP_CTRL_CLKGATE);
    return ok;
}

/* State NXP's driver leaves the PXP in between operations. */
static void idle_state(void)
{
    wr(HW_PXP_CTRL, 0);
    soft_reset();
    write_table(pxp_data_path, sizeof(pxp_data_path) / sizeof(pxp_data_path[0]));
    wr(HW_PXP_IRQ_MASK, 0xFFFF);
}

int pxp_init(void)
{
    uint32_t ver = rd(HW_PXP_VERSION);
    LOGI("PXP version register 0x%08lx (major %lu, minor %lu)", (unsigned long)ver,
         (unsigned long)(ver >> 24), (unsigned long)((ver >> 16) & 0xFF));
    if (ver == 0 || ver == 0xFFFFFFFFu) {
        LOGE("PXP does not respond (clock gated?)");
        return -1;
    }
    if (!soft_reset()) {
        LOGE("PXP soft reset did not complete (CTRL=0x%08lx)", (unsigned long)rd(HW_PXP_CTRL));
        return -1;
    }
    idle_state();
    ready = true;
    LOGI("waveform engine ready (%u configuration registers from the NXP driver)",
         (unsigned)(sizeof(pxp_wfe_config) / sizeof(pxp_wfe_config[0])));
    return 0;
}

int pxp_wfe_run(const struct pxp_wfe_job *j)
{
    if (!ready) return -1;
    uint64_t t0 = uptime_us();

    if (!j->cleanup) {
        /* Histogram (waveform hint) and collision detection, as NXP enables
         * them for every standard-mode update. */
        wr(HW_PXP_HIST_B_BUF_SIZE, PXP_HIST_B_BUF_SIZE_HEIGHT(j->h) | PXP_HIST_B_BUF_SIZE_WIDTH(j->w));
        wr(HW_PXP_HIST_B_MASK, PXP_HIST_B_MASK_ENABLE);
        wr(HW_PXP_HIST_B_CTRL, PXP_HIST_B_CTRL_ENABLE);
        wr(HW_PXP_HIST_A_BUF_SIZE, PXP_HIST_A_BUF_SIZE_HEIGHT(j->h) | PXP_HIST_A_BUF_SIZE_WIDTH(j->w));
        wr(HW_PXP_HIST_A_MASK, PXP_HIST_A_MASK_ENABLE);
        wr(HW_PXP_HIST_A_CTRL, PXP_HIST_A_CTRL_ENABLE);
    }

    /* Which LUTs the EPDC is still running (pixels on those must not be
     * touched); written before the fixed configuration, as NXP does. */
    wr(HW_PXP_WFE_B_STG1_8X1_OUT0_0, (uint32_t)j->active_luts);
    wr(HW_PXP_WFE_B_STG1_8X1_OUT0_1, (uint32_t)(j->active_luts >> 32));

    write_table(pxp_wfe_config, sizeof(pxp_wfe_config) / sizeof(pxp_wfe_config[0]));
    if (j->cleanup) {
        /* Remove these (finished) LUT numbers from the working buffer. */
        wr(HW_PXP_WFE_B_STG1_8X1_OUT1_0, (uint32_t)j->cleanup_luts);
        wr(HW_PXP_WFE_B_STG1_8X1_OUT1_1, (uint32_t)(j->cleanup_luts >> 32));
    }

    /* Fetch 1: new pixels (8 bpp); fetch 2: working buffer (16 bpp). */
    wr(HW_PXP_WFB_FETCH_BUF1_ADDR, j->src_paddr);
    wr(HW_PXP_WFB_FETCH_BUF1_CORD, PXP_WFB_FETCH_BUF1_CORD_YCORD(j->src_top) |
                                   PXP_WFB_FETCH_BUF1_CORD_XCORD(j->src_left));
    wr(HW_PXP_WFB_FETCH_BUF1_PITCH, j->src_stride);
    wr(HW_PXP_WFB_FETCH_BUF1_SIZE, PXP_WFB_FETCH_BUF1_SIZE_BUF_HEIGHT(j->h - 1) |
                                   PXP_WFB_FETCH_BUF1_SIZE_BUF_WIDTH(j->w - 1));
    wr(HW_PXP_WFB_FETCH_BUF2_ADDR, j->wb_paddr);
    wr(HW_PXP_WFB_FETCH_BUF2_CORD, PXP_WFB_FETCH_BUF2_CORD_YCORD(j->y) |
                                   PXP_WFB_FETCH_BUF2_CORD_XCORD(j->x));
    wr(HW_PXP_WFB_FETCH_BUF2_PITCH, j->wb_stride * 2);
    wr(HW_PXP_WFB_FETCH_BUF2_SIZE, PXP_WFB_FETCH_BUF2_SIZE_BUF_HEIGHT(j->h - 1) |
                                   PXP_WFB_FETCH_BUF2_SIZE_BUF_WIDTH(j->w - 1));

    /* Store 0: Y4C side output (unused but must be valid); store 1: WB. */
    wr(HW_PXP_WFE_B_STORE_SIZE_CH0, PXP_WFE_B_STORE_SIZE_CH0_OUT_WIDTH(j->w - 1) |
                                    PXP_WFE_B_STORE_SIZE_CH0_OUT_HEIGHT(j->h - 1));
    wr(HW_PXP_WFE_B_STORE_SIZE_CH1, PXP_WFE_B_STORE_SIZE_CH1_OUT_WIDTH(j->w - 1) |
                                    PXP_WFE_B_STORE_SIZE_CH1_OUT_HEIGHT(j->h - 1));
    wr(HW_PXP_WFE_B_STORE_PITCH, PXP_WFE_B_STORE_PITCH_CH0_OUT_PITCH(j->wb_stride) |
                                 PXP_WFE_B_STORE_PITCH_CH1_OUT_PITCH(j->wb_stride * 2));
    wr(HW_PXP_WFE_B_STORE_ADDR_0_CH0, j->y4c_paddr);
    wr(HW_PXP_WFE_B_STORE_ADDR_1_CH0, 0);
    wr(HW_PXP_WFE_B_STORE_ADDR_0_CH1, j->wb_paddr + ((uint32_t)j->x + (uint32_t)j->y * j->wb_stride) * 2);
    wr(HW_PXP_WFE_B_STORE_ADDR_1_CH1, 0);

    wr(HW_PXP_ALU_B_BUF_SIZE, PXP_ALU_B_BUF_SIZE_BUF_WIDTH(j->w) | PXP_ALU_B_BUF_SIZE_BUF_HEIGHT(j->h));
    wr(HW_PXP_WFE_B_DIMENSIONS, PXP_WFE_B_DIMENSIONS_WIDTH(j->w) | PXP_WFE_B_DIMENSIONS_HEIGHT(j->h));
    wr(HW_PXP_WFE_B_OFFSET, PXP_WFE_B_OFFSET_X_OFFSET(j->x) | PXP_WFE_B_OFFSET_Y_OFFSET(j->y));
    wr(HW_PXP_WFE_B_SW_DATA_REGS, ((uint32_t)j->lut & 0xFF) | 0xF00);
    wr(HW_PXP_WFE_B_SW_FLAG_REGS, (j->partial ? 1u : 0u));
    wr(HW_PXP_WFE_B_CTRL, PXP_WFE_B_CTRL_START);
    wr(HW_PXP_WFB_ARRAY_FLAG0_MASK, j->cleanup ? PXP_FLAG0_MASK_ALPHA : PXP_FLAG0_MASK_NO_ALPHA);
    wr(HW_PXP_WFE_B_STORE_CTRL_CH1, rd(HW_PXP_WFE_B_STORE_CTRL_CH1) | PXP_WFE_B_STORE_CTRL_CH1_CH_EN(1));

    write_table(pxp_start_wfe, sizeof(pxp_start_wfe) / sizeof(pxp_start_wfe[0]));

    /* Done when the WFE store finished (or the PXP raised its main IRQ). */
    uint32_t irq = 0, stat = 0;
    bool ok = WAIT_UNTIL(((irq = rd(HW_PXP_IRQ)) & (PXP_IRQ_WFE_B_STORE | PXP_IRQ_WFE_B_CH1_STORE)) ||
                         ((stat = rd(HW_PXP_STAT)) & PXP_STAT_IRQ0), 500000);
    uint64_t dt = uptime_us() - t0;
    if (!ok) {
        n_timeouts++;
        LOGE("WFE %dx%d+%d+%d lut %d%s did not finish in 500 ms: CTRL=0x%08lx STAT=0x%08lx IRQ=0x%08lx",
             j->w, j->h, j->x, j->y, j->lut, j->cleanup ? " (cleanup)" : "",
             (unsigned long)rd(HW_PXP_CTRL), (unsigned long)rd(HW_PXP_STAT), (unsigned long)rd(HW_PXP_IRQ));
    }
    if (stat & PXP_STAT_IRQ0) wr(HW_PXP_STAT_CLR, PXP_STAT_IRQ0);
    if (!j->cleanup) {
        /* Pixels that belonged to a still-running LUT were left alone.
         * GlyphexOS runs one update at a time, so this should stay 0. */
        uint32_t col = rd(HW_PXP_HIST_A_TOTAL_PIXEL);
        if (col) {
            n_collisions++;
            LOGW("WFE: %lu pixels collided with running LUTs (x %lu..%lu, y %lu..%lu, LUTs %08lx%08lx)",
                 (unsigned long)col, (unsigned long)(rd(HW_PXP_HIST_A_ACTIVE_AREA_X) & 0xFFFF),
                 (unsigned long)(rd(HW_PXP_HIST_A_ACTIVE_AREA_X) >> 16),
                 (unsigned long)(rd(HW_PXP_HIST_A_ACTIVE_AREA_Y) & 0xFFFF),
                 (unsigned long)(rd(HW_PXP_HIST_A_ACTIVE_AREA_Y) >> 16),
                 (unsigned long)rd(HW_PXP_HIST_A_RAW_STAT1), (unsigned long)rd(HW_PXP_HIST_A_RAW_STAT0));
        }
        wr(HW_PXP_HIST_A_CTRL, PXP_HIST_A_CTRL_DISABLE);
        wr(HW_PXP_HIST_B_CTRL, PXP_HIST_B_CTRL_DISABLE);
    }
    wr(HW_PXP_IRQ_CLR, rd(HW_PXP_IRQ));
    wr(HW_PXP_CTRL_CLR, PXP_CTRL_ENABLE);
    idle_state();
    n_jobs++;
    if (n_jobs <= 3 || !ok)
        LOGD("WFE job %lu: %dx%d+%d+%d lut %d%s%s, %lu us, IRQ 0x%08lx", (unsigned long)n_jobs, j->w, j->h,
             j->x, j->y, j->lut, j->partial ? " partial" : " full", j->cleanup ? " cleanup" : "",
             (unsigned long)dt, (unsigned long)irq);
    return ok ? 0 : -1;
}
