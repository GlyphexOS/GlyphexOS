/*
 * GlyphexOS - exception vector table and fatal exception entry.
 *
 * IRQ and SWI go straight to the FreeRTOS Cortex-A9 port. Undefined
 * instruction, prefetch abort, data abort and FIQ are fatal: the register
 * state is captured into g_fault_frame and fault_handler() (kernel/arch)
 * logs it, writes the log to the SD card and halts.
 */
    .syntax unified
    .arm

    .section .vectors, "ax"
    .align  5
    .global _vectors
_vectors:
    ldr     pc, _v_reset
    ldr     pc, _v_undef
    ldr     pc, _v_swi
    ldr     pc, _v_pabt
    ldr     pc, _v_dabt
    nop
    ldr     pc, _v_irq
    ldr     pc, _v_fiq
_v_reset:   .word _start
_v_undef:   .word undef_entry
_v_swi:     .word FreeRTOS_SWI_Handler
_v_pabt:    .word pabt_entry
_v_dabt:    .word dabt_entry
_v_unused:  .word 0
_v_irq:     .word FreeRTOS_IRQ_Handler
_v_fiq:     .word fiq_entry

    .text
    .set FAULT_UNDEF, 1
    .set FAULT_PABT,  2
    .set FAULT_DABT,  3
    .set FAULT_FIQ,   4

/* g_fault_frame layout (see kernel/arch/fault.h):
 *   0x00 r0..r12, 0x34 sp, 0x38 lr, 0x3c pc, 0x40 cpsr(spsr), 0x44 type */

undef_entry:
    /* lr points after the faulting instruction (4 for ARM, 2 for Thumb). */
    push    {r0}
    mrs     r0, spsr
    tst     r0, #0x20
    subne   lr, lr, #2
    subeq   lr, lr, #4
    pop     {r0}
    push    {r1}
    mov     r1, #FAULT_UNDEF
    b       fault_common

pabt_entry:
    sub     lr, lr, #4
    push    {r1}
    mov     r1, #FAULT_PABT
    b       fault_common

dabt_entry:
    sub     lr, lr, #8
    push    {r1}
    mov     r1, #FAULT_DABT
    b       fault_common

fiq_entry:
    sub     lr, lr, #4
    push    {r1}
    mov     r1, #FAULT_FIQ
    b       fault_common

/* Entry: r1 = fault type, original r1 on the mode stack, lr = faulting pc. */
fault_common:
    push    {r0}
    ldr     r0, =g_fault_frame
    str     r1, [r0, #0x44]             /* type */
    pop     {r1}                        /* original r0 */
    str     r1, [r0, #0x00]
    pop     {r1}                        /* original r1 */
    str     r1, [r0, #0x04]
    add     r1, r0, #0x08
    stmia   r1, {r2-r12}                /* r2..r12 at 0x08..0x30 */
    str     lr, [r0, #0x3c]             /* pc */
    mrs     r1, spsr
    str     r1, [r0, #0x40]

    /* Read sp/lr of the interrupted mode (user mode shares them with SYS). */
    and     r2, r1, #0x1F
    cmp     r2, #0x10
    moveq   r2, #0x1F
    mrs     r3, cpsr
    bic     r4, r3, #0x1F
    orr     r4, r4, r2
    orr     r4, r4, #0xC0               /* keep IRQ/FIQ masked */
    msr     cpsr_c, r4
    mov     r5, sp
    mov     r6, lr
    msr     cpsr_c, r3
    str     r5, [r0, #0x34]
    str     r6, [r0, #0x38]

    /* Give the C handler a known-good stack in this mode. */
    ldr     sp, =_stack_abt_top
    cpsid   if
    ldr     r1, =fault_handler
    blx     r1
1:  wfi
    b       1b
    .ltorg
