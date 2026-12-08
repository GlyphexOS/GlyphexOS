#!/usr/bin/env python3
"""Generate drivers/epdc/pxp_wfe_tables.h from NXP's public i.MX PXP driver.

GlyphexOS drives the i.MX6SLL EPDC in "standard mode", like the stock Kobo
kernel: the PXP's waveform engine (WFE, the "V3P" variant on i.MX6SLL/6ULL)
computes the EPDC working buffer. Its configuration is several hundred fixed
register values. Instead of copying them by hand, this script evaluates the
register writes of NXP's driver against NXP's register header and emits a
plain {offset, value} table plus the few field macros needed at run time.

Usage (sources from github.com/nxp-imx/linux-imx, branch lf-6.1.y):
  tools/gen_pxp_regs.py pxp_dma_v3.c regs-pxp_v3.h drivers/epdc/pxp_wfe_tables.h
"""
import re
import sys

src_c, src_h, out = sys.argv[1:4]
hdr = open(src_h).read()

consts = {}
for m in re.finditer(r'#define\s+((?:HW|BM|BP)_PXP_\w+)\s+\(?\s*(0x[0-9a-fA-F]+|\d+)\s*\)?', hdr):
    consts[m.group(1)] = int(m.group(2), 0)
bf = {}
for m in re.finditer(r'#define\s+BF_PXP_(\w+)\(v\)[ \t]*\\?\n?[ \t]*(.+)', hdr):
    body = m.group(2).strip().replace('(u32)', '').replace('(uint32_t)', '')
    body = re.sub(r'\b(BM_PXP_\w+)\b', lambda k: str(consts[k.group(1)]), body)
    bf[m.group(1)] = body


def BF(name, v):
    return eval(bf[name], {'v': v}) & 0xFFFFFFFF


def field(name):
    """(shift, mask) of a field, found by evaluating its BF macro."""
    mask = BF(name, 0xFFFFFFFF)
    sh = (mask & -mask).bit_length() - 1
    return sh, mask


def evaluate(expr):
    e = expr
    e = re.sub(r'BF_PXP_(\w+)\s*\(', lambda m: 'BF("%s",' % m.group(1), e)
    e = re.sub(r'\b(BM_PXP_\w+|HW_PXP_\w+)\b', lambda m: str(consts[m.group(1)]), e)
    e = e.replace('0X', '0x')
    e = ' '.join(e.split())
    return eval(e, {'BF': BF}) & 0xFFFFFFFF


def function_body(src, name):
    m = re.search(r'\n(?:static\s+)?void\s+' + name + r'\s*\([^;{]*\)\s*\{', src)
    i = m.end()
    depth = 1
    while depth:
        depth += {'{': 1, '}': -1}.get(src[i], 0)
        i += 1
    return src[m.end():i - 1]


def writes(body):
    res = []
    for m in re.finditer(r'__raw_writel\s*\((.*?),\s*pxp->base\s*\+\s*(HW_PXP_\w+)\s*\)\s*;', body, re.S):
        res.append((consts[m.group(2)], evaluate(m.group(1)), m.group(2)))
    return res


csrc = re.sub(r'/\*.*?\*/', ' ', open(src_c).read(), flags=re.S)
cfg = writes(function_body(csrc, 'pxp_wfe_a_configure_v3p'))
dpath = writes(function_body(csrc, 'pxp_data_path_config_v3p').replace('val,', '%d,' % evaluate(
    'BF_PXP_DATA_PATH_CTRL1_MUX17_SEL(1)|BF_PXP_DATA_PATH_CTRL1_MUX16_SEL(1)')))

fields = ['WFB_FETCH_BUF1_CORD_YCORD', 'WFB_FETCH_BUF1_CORD_XCORD', 'WFB_FETCH_BUF1_SIZE_BUF_HEIGHT',
          'WFB_FETCH_BUF1_SIZE_BUF_WIDTH', 'WFB_FETCH_BUF2_CORD_YCORD', 'WFB_FETCH_BUF2_CORD_XCORD',
          'WFB_FETCH_BUF2_SIZE_BUF_HEIGHT', 'WFB_FETCH_BUF2_SIZE_BUF_WIDTH',
          'WFE_B_STORE_SIZE_CH0_OUT_WIDTH', 'WFE_B_STORE_SIZE_CH0_OUT_HEIGHT',
          'WFE_B_STORE_SIZE_CH1_OUT_WIDTH', 'WFE_B_STORE_SIZE_CH1_OUT_HEIGHT',
          'WFE_B_STORE_PITCH_CH0_OUT_PITCH', 'WFE_B_STORE_PITCH_CH1_OUT_PITCH',
          'ALU_B_BUF_SIZE_BUF_WIDTH', 'ALU_B_BUF_SIZE_BUF_HEIGHT',
          'WFE_B_DIMENSIONS_WIDTH', 'WFE_B_DIMENSIONS_HEIGHT', 'WFE_B_OFFSET_X_OFFSET', 'WFE_B_OFFSET_Y_OFFSET',
          'WFE_B_STORE_CTRL_CH1_CH_EN', 'HIST_A_BUF_SIZE_HEIGHT', 'HIST_A_BUF_SIZE_WIDTH',
          'HIST_B_BUF_SIZE_HEIGHT', 'HIST_B_BUF_SIZE_WIDTH']
regs = ['HW_PXP_CTRL', 'HW_PXP_CTRL_SET', 'HW_PXP_CTRL_CLR', 'HW_PXP_CTRL2', 'HW_PXP_STAT', 'HW_PXP_STAT_CLR',
        'HW_PXP_IRQ_MASK', 'HW_PXP_IRQ', 'HW_PXP_IRQ_CLR', 'HW_PXP_VERSION',
        'HW_PXP_WFB_FETCH_BUF1_ADDR', 'HW_PXP_WFB_FETCH_BUF1_CORD', 'HW_PXP_WFB_FETCH_BUF1_PITCH',
        'HW_PXP_WFB_FETCH_BUF1_SIZE', 'HW_PXP_WFB_FETCH_BUF2_ADDR', 'HW_PXP_WFB_FETCH_BUF2_CORD',
        'HW_PXP_WFB_FETCH_BUF2_PITCH', 'HW_PXP_WFB_FETCH_BUF2_SIZE', 'HW_PXP_WFE_B_STORE_SIZE_CH0',
        'HW_PXP_WFE_B_STORE_SIZE_CH1', 'HW_PXP_WFE_B_STORE_PITCH', 'HW_PXP_WFE_B_STORE_ADDR_0_CH0',
        'HW_PXP_WFE_B_STORE_ADDR_1_CH0', 'HW_PXP_WFE_B_STORE_ADDR_0_CH1', 'HW_PXP_WFE_B_STORE_ADDR_1_CH1',
        'HW_PXP_ALU_B_BUF_SIZE', 'HW_PXP_WFE_B_DIMENSIONS', 'HW_PXP_WFE_B_OFFSET',
        'HW_PXP_WFE_B_SW_DATA_REGS', 'HW_PXP_WFE_B_SW_FLAG_REGS', 'HW_PXP_WFE_B_CTRL',
        'HW_PXP_WFB_ARRAY_FLAG0_MASK', 'HW_PXP_WFE_B_STORE_CTRL_CH1',
        'HW_PXP_WFE_B_STG1_8X1_OUT0_0', 'HW_PXP_WFE_B_STG1_8X1_OUT0_1',
        'HW_PXP_WFE_B_STG1_8X1_OUT1_0', 'HW_PXP_WFE_B_STG1_8X1_OUT1_1',
        'HW_PXP_HIST_A_BUF_SIZE', 'HW_PXP_HIST_A_MASK', 'HW_PXP_HIST_A_CTRL', 'HW_PXP_HIST_A_TOTAL_PIXEL',
        'HW_PXP_HIST_A_ACTIVE_AREA_X', 'HW_PXP_HIST_A_ACTIVE_AREA_Y', 'HW_PXP_HIST_A_RAW_STAT0',
        'HW_PXP_HIST_A_RAW_STAT1', 'HW_PXP_HIST_B_BUF_SIZE', 'HW_PXP_HIST_B_MASK', 'HW_PXP_HIST_B_CTRL']

flag0 = {}
for alpha, sel in ((1, 0), (0, 2)):
    flag0[alpha] = evaluate('BF_PXP_WFB_ARRAY_FLAG0_MASK_BUF_SEL(%d)' % sel)
start = writes(function_body(csrc, 'pxp_start2').split('if (pxp_is_v3(pxp))\n\t\tval = BF_PXP_CTRL_ENABLE_WFE_A(wfe_a_enable) |\n\t\t      BF_PXP_CTRL_ENABLE_WFE_B')[-1]
               .replace('val,', '%d,' % evaluate('BF_PXP_CTRL_ENABLE_WFE_B(1)'), 1)
               .replace('BF_PXP_CTRL_ENABLE_DITHER(dither_enable)', '0')
               .replace('val,', '%d,' % evaluate('BF_PXP_CTRL2_ENABLE_WFE_B(0)'), 1))

L = ['/* GENERATED by tools/gen_pxp_regs.py from NXP linux-imx (lf-6.1.y)',
     ' * drivers/dma/pxp/pxp_dma_v3.c and regs-pxp_v3.h - do not edit.',
     ' * PXP V3P (i.MX6SLL/6ULL) waveform engine set-up for EPDC standard mode. */',
     '#ifndef GLYPHEX_PXP_WFE_TABLES_H', '#define GLYPHEX_PXP_WFE_TABLES_H', '',
     '#include <stdint.h>', '']
for r in regs:
    L.append('#define %-40s 0x%04x' % (r, consts[r]))
L.append('')
for f in fields:
    sh, mask = field(f)
    L.append('#define PXP_%s(v) (((uint32_t)(v) << %d) & 0x%08xu)' % (f, sh, mask))
L += ['', '#define PXP_IRQ_WFE_B_STORE      0x%08xu' % consts['BM_PXP_IRQ_WFE_B_STORE_IRQ'],
      '#define PXP_IRQ_WFE_B_CH0_STORE  0x%08xu' % consts['BM_PXP_IRQ_WFE_B_CH0_STORE_IRQ'],
      '#define PXP_IRQ_WFE_B_CH1_STORE  0x%08xu' % consts['BM_PXP_IRQ_WFE_B_CH1_STORE_IRQ'],
      '#define PXP_CTRL_SFTRST          0x%08xu' % consts['BM_PXP_CTRL_SFTRST'],
      '#define PXP_CTRL_CLKGATE         0x%08xu' % consts['BM_PXP_CTRL_CLKGATE'],
      '#define PXP_CTRL_ENABLE          0x%08xu' % consts['BM_PXP_CTRL_ENABLE'],
      '#define PXP_STAT_IRQ0            0x%08xu' % consts['BM_PXP_STAT_IRQ0'],
      '#define PXP_WFE_B_CTRL_START     0x%08xu   /* ENABLE | SW_RESET */' % evaluate(
          'BF_PXP_WFE_B_CTRL_ENABLE(1)|BF_PXP_WFE_B_CTRL_SW_RESET(1)'),
      '/* pxp_histogram_enable / pxp_collision_detection_enable (V3P offsets) */',
      '#define PXP_HIST_B_MASK_ENABLE   0x%08xu' % evaluate('BF_PXP_HIST_B_MASK_MASK_EN(1)|BF_PXP_HIST_B_MASK_MASK_MODE(0)|BF_PXP_HIST_B_MASK_MASK_OFFSET(68)|BF_PXP_HIST_B_MASK_MASK_WIDTH(0)|BF_PXP_HIST_B_MASK_MASK_VALUE0(1)|BF_PXP_HIST_B_MASK_MASK_VALUE1(0)'),
      '#define PXP_HIST_B_CTRL_ENABLE   0x%08xu' % evaluate('BF_PXP_HIST_B_CTRL_PIXEL_WIDTH(3)|BF_PXP_HIST_B_CTRL_PIXEL_OFFSET(8)|BF_PXP_HIST_B_CTRL_CLEAR(0)|BF_PXP_HIST_B_CTRL_ENABLE(1)'),
      '#define PXP_HIST_B_CTRL_DISABLE  0x%08xu' % evaluate('BF_PXP_HIST_B_CTRL_PIXEL_WIDTH(3)|BF_PXP_HIST_B_CTRL_PIXEL_OFFSET(4)|BF_PXP_HIST_B_CTRL_CLEAR(1)|BF_PXP_HIST_B_CTRL_ENABLE(0)'),
      '#define PXP_HIST_A_MASK_ENABLE   0x%08xu' % evaluate('BF_PXP_HIST_A_MASK_MASK_EN(1)|BF_PXP_HIST_A_MASK_MASK_MODE(0)|BF_PXP_HIST_A_MASK_MASK_OFFSET(69)|BF_PXP_HIST_A_MASK_MASK_WIDTH(0)|BF_PXP_HIST_A_MASK_MASK_VALUE0(1)|BF_PXP_HIST_A_MASK_MASK_VALUE1(0)'),
      '#define PXP_HIST_A_CTRL_ENABLE   0x%08xu' % evaluate('BF_PXP_HIST_A_CTRL_PIXEL_WIDTH(6)|BF_PXP_HIST_A_CTRL_PIXEL_OFFSET(24)|BF_PXP_HIST_A_CTRL_CLEAR(0)|BF_PXP_HIST_A_CTRL_ENABLE(1)'),
      '#define PXP_HIST_A_CTRL_DISABLE  0x%08xu' % evaluate('BF_PXP_HIST_A_CTRL_PIXEL_WIDTH(6)|BF_PXP_HIST_A_CTRL_PIXEL_OFFSET(24)|BF_PXP_HIST_A_CTRL_CLEAR(1)|BF_PXP_HIST_A_CTRL_ENABLE(0)'),
      '#define PXP_FLAG0_MASK_ALPHA     0x%08xu' % flag0[1],
      '#define PXP_FLAG0_MASK_NO_ALPHA  0x%08xu' % flag0[0], '']
L.append('struct pxp_reg_write { uint16_t reg; uint32_t val; };')
L.append('')
for name, ws in (('pxp_wfe_config', cfg), ('pxp_data_path', dpath), ('pxp_start_wfe', start)):
    L.append('static const struct pxp_reg_write %s[] = {' % name)
    for off, val, rn in ws:
        L.append('    { 0x%04x, 0x%08xu },   /* %s */' % (off, val, rn[7:]))
    L.append('};')
    L.append('')
L.append('#endif')
open(out, 'w').write('\n'.join(L) + '\n')
print('%s: %d config writes, %d data path writes, %d start writes' % (out, len(cfg), len(dpath), len(start)))
