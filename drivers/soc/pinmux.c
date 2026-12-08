/*
 * GlyphexOS - IOMUXC pin configuration (Linux "fsl,pins" semantics).
 */
#define LOG_TAG "pinmux"
#include <glyphex/pinmux.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/klog.h>
#include <string.h>

void pinmux_apply_group(const struct pinmux_group *g)
{
    for (unsigned i = 0; i < g->count; i++) {
        const struct pinmux_pin *p = &g->pins[i];
        uint32_t mux = p->mux_val;
        if (p->config & PAD_SION)
            mux |= 0x10;
        writel(mux, IOMUXC_BASE + p->mux_reg);
        if (p->input_reg)
            writel(p->input_val, IOMUXC_BASE + p->input_reg);
        if (!(p->config & PAD_NO_PAD_CTL))
            writel(p->config & ~(PAD_SION | PAD_NO_PAD_CTL), IOMUXC_BASE + p->conf_reg);
    }
}

int pinmux_apply_named(const char *name)
{
    for (unsigned i = 0; i < clarahd_pin_group_count; i++)
        if (!strcmp(clarahd_pin_groups[i].name, name)) {
            pinmux_apply_group(&clarahd_pin_groups[i]);
            return 0;
        }
    LOGE("unknown pin group %s", name);
    return -1;
}

void pinmux_apply_all(void)
{
    unsigned pins = 0;
    for (unsigned i = 0; i < clarahd_pin_group_count; i++) {
        pinmux_apply_group(&clarahd_pin_groups[i]);
        pins += clarahd_pin_groups[i].count;
    }
    LOGI("applied %u pin groups (%u pads) from the stock E60K00 device tree",
         clarahd_pin_group_count, pins);
}
