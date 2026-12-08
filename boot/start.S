/*
 * GlyphexOS - kernel entry point.
 *
 * The stock Netronix U-Boot loads the image found at SD sector 2048 to
 * 0x80800000 and starts it with "bootz", so the image begins with an ARM
 * zImage header (magic at 0x24, start/end at 0x28/0x2c). U-Boot enters in SVC
 * mode with the MMU and data cache off and passes r0 = 0, r1 = machine id,
 * r2 = device tree address.
 */
    .syntax unified
    .arm

    .set MODE_USR, 0x10
    .set MODE_FIQ, 0x11
    .set MODE_IRQ, 0x12
    .set MODE_SVC, 0x13
    .set MODE_ABT, 0x17
    .set MODE_UND, 0x1B
    .set MODE_SYS, 0x1F
    .set PSR_I,    0x80
    .set PSR_F,    0x40
    .set PSR_A,    0x100

    .section .text.boot, "ax"
    .global _start
_start:
    b       reset                       /* 0x00 */
    .word   0, 0, 0, 0, 0, 0, 0, 0      /* 0x04 .. 0x20 */
    .word   0x016F2818                  /* 0x24: zImage magic */
    .word   0                           /* 0x28: start (position = load address) */
    .word   _image_size                 /* 0x2c: end = image size in bytes */
    .word   0x04030201                  /* 0x30: little-endian marker */
    .word   0                           /* 0x34 */
    .ascii  "GLYPHEXOS"                 /* human-readable tag for image tools */
    .align  2

reset:
    /* Keep the boot arguments. */
    mov     r10, r0
    mov     r11, r1
    mov     r12, r2

    /* SVC mode, IRQ/FIQ/async aborts masked. */
    cpsid   aif, #MODE_SVC

    /* MMU, D-cache and alignment checking off (U-Boot normally did this). */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #0x7                /* M, A, C */
    bic     r0, r0, #(1 << 13)          /* V: vectors via VBAR */
    mcr     p15, 0, r0, c1, c0, 0
    isb
    mov     r0, #0
    mcr     p15, 0, r0, c8, c7, 0       /* TLBIALL */
    mcr     p15, 0, r0, c7, c5, 0       /* ICIALLU */
    mcr     p15, 0, r0, c7, c5, 6       /* BPIALL */
    dsb
    isb

    /* Vector base. */
    ldr     r0, =_vectors
    mcr     p15, 0, r0, c12, c0, 0
    isb

    /* One stack per exception mode. */
    cps     #MODE_FIQ
    ldr     sp, =_stack_fiq_top
    cps     #MODE_IRQ
    ldr     sp, =_stack_irq_top
    cps     #MODE_ABT
    ldr     sp, =_stack_abt_top
    cps     #MODE_UND
    ldr     sp, =_stack_und_top
    cps     #MODE_SYS
    ldr     sp, =_stack_sys_top
    cps     #MODE_SVC
    ldr     sp, =_stack_svc_top

    /* Clear .bss (word aligned by the linker script). */
    ldr     r0, =__bss_start
    ldr     r1, =__bss_end
    mov     r2, #0
1:  cmp     r0, r1
    strlo   r2, [r0], #4
    blo     1b

    /* Enable VFP/NEON: CPACR cp10/cp11 full access, then FPEXC.EN. */
    mrc     p15, 0, r0, c1, c0, 2
    orr     r0, r0, #(0xF << 20)
    mcr     p15, 0, r0, c1, c0, 2
    isb
    mov     r0, #0x40000000
    vmsr    fpexc, r0

    /* kmain(r0, machid, dtb) */
    mov     r0, r10
    mov     r1, r11
    mov     r2, r12
    ldr     r3, =kmain
    blx     r3

    /* kmain never returns. */
2:  wfi
    b       2b
    .ltorg
