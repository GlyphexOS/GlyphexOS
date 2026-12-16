/*
 * GlyphexOS - the last steps into deep sleep and the first ones out of it
 * (kernel/arch/suspend.c, docs/power.md "Deep sleep, 0.12").
 *
 * The memory itself sleeps: the DDR goes into self-refresh and its pins are
 * switched off, so this code cannot run from it. pm_low_enter() saves the CPU,
 * writes the caches back, switches the MMU off (the kernel is identity
 * mapped, so nothing moves) and jumps to a copy of pm_ocram_code in the
 * on-chip RAM. That copy uses no stack and touches no DDR between "DDR
 * asleep" and "DDR awake".
 *
 * Two ways back:
 *   - WFI returns (the ARM core kept its power): fall through;
 *   - the core was powered off: the boot ROM finds SRC_GPR1 (entry) and
 *     SRC_GPR2 (argument) and jumps to the OCRAM copy again.
 * Both restore the DDR pins, compare a checksum of the memory with the one
 * taken before, and continue in pm_low_resume(), which restores the whole CPU
 * state and returns to the caller of pm_low_enter().
 *
 * If the memory did not survive, nothing may run from it, least of all the SD
 * card driver: the watchdog restarts the reader at once and the next boot
 * reads the reason from SNVS_LPGPR.
 *
 * Register sequence: i.MX6SLL reference manual (CCM, GPC, MMDC, "DSM"),
 * cross-checked with the disassembled stock Kobo kernel for this board.
 */
    .syntax unified
    .arm

    /* struct pm_low (include/glyphex/suspend_low.h) */
    .set C_FLAGS,    0x00
    .set C_RESUME,   0x04
    .set C_STATUS,   0x08
    .set C_VIA_ROM,  0x0C
    .set C_SUM1,     0x10
    .set C_SUM2,     0x14
    .set C_TEXT0,    0x18
    .set C_TEXT1,    0x1C
    .set C_STRIDE,   0x20
    .set C_CRUMB,    0x24
    .set C_MAPSR,    0x28
    .set C_IO_N,     0x2C
    .set C_IO,       0x30               /* { offset, value awake, value asleep } */

    .set F_SIM,      1                  /* QEMU: no DSM, go through the ROM path */

    .set MMDC,       0x021B0000
    .set IOMUXC,     0x020E0000
    .set GPR2,       0x020E4008
    .set GPC,        0x020DC000
    .set CCM,        0x020C4000
    .set ANATOP,     0x020C8000
    .set SRC,        0x020D8000
    .set WDOG1,      0x020BC000
    .set LPGPR,      0x020CC068

    /* breadcrumbs (step numbers of suspend.c) */
    .set S_SELFREF,  0x20
    .set S_PINS,     0x21
    .set S_DSM,      0x22
    .set S_ROM,      0x23
    .set S_PINS_ON,  0x24
    .set S_DDR_ON,   0x25
    .set S_SUM_BAD,  0x26
    .set S_DDR_FAIL, 0x27
    .set S_RESUMED,  0x28

    .macro crumb step
    ldr     r1, [r0, #C_CRUMB]
    orr     r1, r1, #\step
    ldr     r2, =LPGPR
    str     r1, [r2]
    .endm

    /* L1 data cache by set/way, without a stack (a stack frame written while
     * the cache is switched off would be overwritten by its own old line).
     * op: c7, c14, 2 = clean + invalidate; c7, c6, 2 = invalidate.
     * Uses r2-r9. */
    .macro l1_all crm
    mov     r2, #0
    mcr     p15, 2, r2, c0, c0, 0       /* CSSELR: L1 data */
    isb
    mrc     p15, 1, r3, c0, c0, 0       /* CCSIDR */
    and     r4, r3, #7
    add     r4, r4, #4                  /* line shift */
    ubfx    r5, r3, #3, #10             /* ways - 1 */
    ubfx    r6, r3, #13, #15            /* sets - 1 */
    clz     r7, r5                      /* way shift */
1:  mov     r8, r6
2:  lsl     r9, r5, r7
    orr     r9, r9, r8, lsl r4
    mcr     p15, 0, r9, c7, \crm, 2
    subs    r8, r8, #1
    bge     2b
    subs    r5, r5, #1
    bge     1b
    dsb
    isb
    .endm

    .section .bss.pm_cpu, "aw", %nobits
    .align  3
pm_cpu:     .space 256

    .text

/* int pm_low_enter(struct pm_low *ctx, void *ocram_code); both in OCRAM.
 * Interrupts off. Returns ctx->status. */
    .global pm_low_enter
    .type pm_low_enter, %function
pm_low_enter:
    push    {r4-r11, lr}
    vmrs    r2, fpscr
    push    {r2, r3}
    vpush   {d8-d15}

    ldr     r12, =pm_cpu
    mrs     r2, cpsr
    str     r2, [r12], #4
    str     sp, [r12], #4
    mrc     p15, 0, r2, c1, c0, 0       /* SCTLR */
    mrc     p15, 0, r3, c1, c0, 1       /* ACTLR */
    mrc     p15, 0, r4, c1, c0, 2       /* CPACR */
    mrc     p15, 0, r5, c2, c0, 0       /* TTBR0 */
    mrc     p15, 0, r6, c2, c0, 1       /* TTBR1 */
    mrc     p15, 0, r7, c2, c0, 2       /* TTBCR */
    mrc     p15, 0, r8, c3, c0, 0       /* DACR */
    mrc     p15, 0, r9, c12, c0, 0      /* VBAR */
    mrc     p15, 0, r10, c13, c0, 1     /* CONTEXTIDR */
    mrc     p15, 0, r11, c15, c0, 1     /* Cortex-A9 diagnostic register */
    stmia   r12!, {r2-r11}
    mrc     p15, 0, r2, c13, c0, 2      /* TPIDRURW */
    mrc     p15, 0, r3, c13, c0, 3      /* TPIDRURO */
    mrc     p15, 0, r4, c13, c0, 4      /* TPIDRPRW */
    vmrs    r5, fpexc
    stmia   r12!, {r2-r5}

    /* the banked registers of every mode */
    mrs     r10, cpsr
    mov     r5, r12                     /* r8-r12 are banked in FIQ mode */
    .irp    mode, 0x11, 0x12, 0x13, 0x17, 0x1B
    cps     #\mode
    mov     r2, sp
    mov     r3, lr
    mrs     r4, spsr
    stmia   r5!, {r2-r4}
    .endr
    cps     #0x1F
    mov     r2, sp
    mov     r3, lr
    stmia   r5!, {r2-r3}
    msr     cpsr_c, r10
    dsb

    /* everything to the DDR, then run uncached and untranslated */
    l1_all  c14
    mrc     p15, 0, r2, c1, c0, 0
    bic     r2, r2, #0x0005             /* M, C */
    bic     r2, r2, #0x0800             /* Z */
    mcr     p15, 0, r2, c1, c0, 0
    dsb
    isb
    l1_all  c14
    mov     r2, #0
    mcr     p15, 0, r2, c8, c7, 0       /* TLBIALL */
    mcr     p15, 0, r2, c7, c5, 0       /* ICIALLU */
    mcr     p15, 0, r2, c7, c5, 6       /* BPIALL */
    dsb
    isb
    bx      r1

/* MMU and caches off, r0 = ctx. Restores the CPU, returns from pm_low_enter. */
    .global pm_low_resume
    .type pm_low_resume, %function
pm_low_resume:
    cpsid   aif, #0x13
    l1_all  c6                          /* after a power-off the tags are random */
    ldr     r12, =pm_cpu
    ldr     r10, [r12], #4              /* CPSR */
    ldr     r11, [r12], #4              /* SP */
    ldmia   r12!, {r2-r9}
    mcr     p15, 0, r3, c1, c0, 1       /* ACTLR */
    mcr     p15, 0, r4, c1, c0, 2       /* CPACR */
    mcr     p15, 0, r5, c2, c0, 0
    mcr     p15, 0, r6, c2, c0, 1
    mcr     p15, 0, r7, c2, c0, 2
    mcr     p15, 0, r8, c3, c0, 0
    mcr     p15, 0, r9, c12, c0, 0
    ldmia   r12!, {r3, r4}
    mcr     p15, 0, r3, c13, c0, 1
    mcr     p15, 0, r4, c15, c0, 1
    mov     r3, #0
    mcr     p15, 0, r3, c8, c7, 0
    mcr     p15, 0, r3, c7, c5, 0
    mcr     p15, 0, r3, c7, c5, 6
    dsb
    isb
    mcr     p15, 0, r2, c1, c0, 0       /* SCTLR: MMU and caches on again */
    isb
    ldmia   r12!, {r2-r5}
    mcr     p15, 0, r2, c13, c0, 2
    mcr     p15, 0, r3, c13, c0, 3
    mcr     p15, 0, r4, c13, c0, 4
    vmsr    fpexc, r5
    mov     r5, r12
    .irp    mode, 0x11, 0x12, 0x13, 0x17, 0x1B
    cps     #\mode
    ldmia   r5!, {r2-r4}
    mov     sp, r2
    mov     lr, r3
    msr     spsr_cxsf, r4
    .endr
    cps     #0x1F
    ldmia   r5!, {r2-r3}
    mov     sp, r2
    mov     lr, r3
    msr     cpsr_cxsf, r10
    mov     sp, r11
    isb
    ldr     r0, [r0, #C_STATUS]
    vpop    {d8-d15}
    pop     {r2, r3}
    vmsr    fpscr, r2
    pop     {r4-r11, pc}
    .ltorg

/* ------------------------------------------------------------ copied to OCRAM */

    .align  3
    .global pm_ocram_code
pm_ocram_code:
    bl      sum                         /* the memory as it is now */
    str     r3, [r0, #C_SUM1]
    mov     r3, #0
    str     r3, [r0, #C_STATUS]
    str     r3, [r0, #C_VIA_ROM]

    /* DDR: self-refresh by request (not the automatic one) */
    crumb   S_SELFREF
    ldr     r11, =MMDC
    ldr     r7, [r11, #0x404]           /* MAPSR */
    str     r7, [r0, #C_MAPSR]
    orr     r7, r7, #1
    str     r7, [r11, #0x404]
    orr     r7, r7, #(1 << 21)
    str     r7, [r11, #0x404]
    ldr     r6, [r0, #C_FLAGS]
    tst     r6, #F_SIM
    bne     2f
    ldr     r5, =2000000
1:  ldr     r7, [r11, #0x404]
    tst     r7, #(1 << 25)
    bne     2f
    subs    r5, r5, #1
    bne     1b
    /* refused: take the request back and report it; nothing was switched off */
    mov     r3, #1
    str     r3, [r0, #C_STATUS]
    ldr     r7, [r0, #C_MAPSR]
    bic     r7, r7, #(1 << 21)
    str     r7, [r11, #0x404]
    dsb
    b       leave
2:
    /* its pins: off, except the clock enables, which stay pulled low */
    ldr     r10, =IOMUXC
    ldr     r6, [r0, #C_IO_N]
    add     r8, r0, #C_IO
    cmp     r6, #0
    beq     4f
3:  ldmia   r8!, {r2, r3, r4}
    str     r4, [r10, r2]
    subs    r6, r6, #1
    bne     3b
    ldr     r10, =GPR2                  /* hold CKE and RESET inside the pad ring */
    ldr     r6, [r10]
    orr     r6, r6, #(1 << 28)
    str     r6, [r10]
    orr     r6, r6, #(1 << 27)
    str     r6, [r10]
    orr     r6, r6, #(1 << 31)
    str     r6, [r10]
4:  crumb   S_PINS

    /* RBC: hold wake interrupts back for ~1 ms, until the analog regulators
     * are really down (an interrupt in between would hang the sequence) */
    ldr     r11, =GPC
    add     r12, r11, #8
    ldmia   r12, {r6-r9}
    mvn     r5, #0
    str     r5, [r12]
    str     r5, [r12, #4]
    str     r5, [r12, #8]
    str     r5, [r12, #12]
    ldr     r10, =CCM
    ldr     r5, [r10]
    bic     r5, r5, #(0x3F << 21)
    orr     r5, r5, #(0x20 << 21)
    str     r5, [r10]
    orr     r5, r5, #(1 << 27)
    str     r5, [r10]
    str     r6, [r12]
    str     r7, [r12, #4]
    str     r8, [r12, #8]
    str     r9, [r12, #12]
    ldr     r5, =2000
5:  subs    r5, r5, #1
    bne     5b

    /* ERR005852: with the ARM LDO bypassed, use the analog bypass in DSM */
    ldr     r11, =ANATOP
    ldr     r5, [r11, #0x140]
    and     r6, r5, #0x1F
    cmp     r6, #0x1F
    biceq   r5, r5, #1
    streq   r5, [r11, #0x140]

    crumb   S_DSM
    ldr     r6, [r0, #C_FLAGS]
    tst     r6, #F_SIM
    bne     sim_power_loss
    dsb
    wfi
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    isb
    b       awake

/* QEMU cannot power the core off: lose everything it would lose and enter
 * like the ROM does. */
sim_power_loss:
    ldr     r1, =SRC
    mvn     r3, #0
    .irp    mode, 0x11, 0x12, 0x17, 0x1B, 0x1F, 0x13
    cps     #\mode
    mov     sp, r3
    mov     lr, r3
    .endr
    mov     r2, #0
    mcr     p15, 0, r2, c12, c0, 0
    mcr     p15, 0, r2, c2, c0, 0
    mcr     p15, 0, r2, c3, c0, 0
    mcr     p15, 0, r2, c1, c0, 2
    isb
    ldr     r0, [r1, #0x24]
    ldr     r2, [r1, #0x20]
    bx      r2

/* from the boot ROM: r0 = SRC_GPR2 = ctx */
    .align  3
    .global pm_ocram_rom_entry
pm_ocram_rom_entry:
    cpsid   aif, #0x13
    mov     r6, #0
    mcr     p15, 0, r6, c7, c5, 0       /* ICIALLU */
    mcr     p15, 0, r6, c7, c5, 6       /* BPIALL */
    mov     r6, #0x1000                 /* only the instruction cache */
    mcr     p15, 0, r6, c1, c0, 0
    dsb
    isb
    mov     r3, #1
    str     r3, [r0, #C_VIA_ROM]
    crumb   S_ROM
    ldr     r1, =SRC
    mov     r2, #0
    str     r2, [r1, #0x20]
    str     r2, [r1, #0x24]

awake:
    ldr     r11, =ANATOP
    ldr     r5, [r11, #0x140]
    and     r6, r5, #0x1F
    cmp     r6, #0x1E
    orreq   r5, r5, #0x1F
    streq   r5, [r11, #0x140]

    /* DDR pins back on, then the read FIFO (twice, as the manual asks) */
    ldr     r10, =IOMUXC
    ldr     r6, [r0, #C_IO_N]
    add     r8, r0, #C_IO
    cmp     r6, #0
    beq     2f
1:  ldmia   r8!, {r2, r3, r4}
    str     r3, [r10, r2]
    subs    r6, r6, #1
    bne     1b
    ldr     r10, =GPR2
    ldr     r6, [r10]
    bic     r6, r6, #(1 << 27)
    str     r6, [r10]
    bic     r6, r6, #(1 << 31)
    str     r6, [r10]
2:  crumb   S_PINS_ON
    ldr     r11, =MMDC
    ldr     r6, [r0, #C_FLAGS]
    tst     r6, #F_SIM
    bne     6f
    mov     r9, #2
3:  ldr     r6, [r11, #0x83C]           /* MPDGCTRL0.RST_RD_FIFO */
    orr     r6, r6, #(1 << 31)
    str     r6, [r11, #0x83C]
    ldr     r5, =2000000
4:  ldr     r6, [r11, #0x83C]
    tst     r6, #(1 << 31)
    beq     5f
    subs    r5, r5, #1
    bne     4b
    b       ddr_fail
5:  subs    r9, r9, #1
    bne     3b
6:  ldr     r7, [r11, #0x404]
    bic     r7, r7, #(1 << 21)
    str     r7, [r11, #0x404]
    ldr     r6, [r0, #C_FLAGS]
    tst     r6, #F_SIM
    bne     8f
    ldr     r5, =2000000
7:  ldr     r7, [r11, #0x404]
    tst     r7, #(1 << 25)
    beq     8f
    subs    r5, r5, #1
    bne     7b
    b       ddr_fail
8:  ldr     r7, [r0, #C_MAPSR]
    bic     r7, r7, #(1 << 21)
    str     r7, [r11, #0x404]
    dsb
    crumb   S_DDR_ON

    bl      sum                         /* is it still the same memory? */
    str     r3, [r0, #C_SUM2]
    ldr     r4, [r0, #C_SUM1]
    cmp     r3, r4
    beq     leave
    crumb   S_SUM_BAD
    b       reset
ddr_fail:
    crumb   S_DDR_FAIL
reset:                                  /* WDOG1: software reset request */
    ldr     r1, =WDOG1
    mov     r2, #(1 << 2)
    strh    r2, [r1]
    mov     r2, #0x0004
    strh    r2, [r1]
9:  b       9b

leave:
    crumb   S_RESUMED
    ldr     r2, [r0, #C_RESUME]
    bx      r2

/* r3 = checksum: the kernel's code and constants (every C_STRIDE bytes) and
 * one word in every 64 KB of the whole 512 MB. Uses r4-r7. */
sum:
    mov     r3, #0
    ldr     r4, [r0, #C_TEXT0]
    ldr     r5, [r0, #C_TEXT1]
    ldr     r6, [r0, #C_STRIDE]
1:  ldr     r7, [r4], r6
    add     r3, r7, r3, ror #31
    cmp     r4, r5
    blo     1b
    mov     r4, #0x80000000
    mov     r5, #0xA0000000
    mov     r6, #0x10000
2:  ldr     r7, [r4], r6
    add     r3, r7, r3, ror #31
    cmp     r4, r5
    blo     2b
    bx      lr
    .ltorg
    .align  3
    .global pm_ocram_end
pm_ocram_end:
