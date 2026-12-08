/*
 * GlyphexOS - PXP waveform engine (internal to the EPDC driver).
 */
#ifndef GLYPHEX_DRIVERS_PXP_H
#define GLYPHEX_DRIVERS_PXP_H

#include <stdint.h>
#include <stdbool.h>

struct pxp_wfe_job {
    uint32_t src_paddr, src_stride;  /* 8 bpp new pixels */
    int      src_left, src_top;      /* region origin inside the source */
    uint32_t wb_paddr, wb_stride;    /* working buffer, stride in pixels */
    uint32_t y4c_paddr;              /* side output, wb_stride bytes per line */
    int      x, y, w, h;             /* region in panel coordinates */
    int      lut;                    /* LUT for the changed pixels */
    bool     partial;                /* only pixels whose value changes */
    bool     cleanup;                /* LUT clean-up pass (src = all black) */
    uint64_t cleanup_luts;           /* finished LUTs to remove (cleanup) */
    uint64_t active_luts;            /* LUTs still running on the EPDC */
};

int  pxp_init(void);
bool pxp_ready(void);
int  pxp_wfe_run(const struct pxp_wfe_job *job);   /* blocking, 500 ms timeout */
uint32_t pxp_job_count(void);
uint32_t pxp_collision_count(void);

#endif
