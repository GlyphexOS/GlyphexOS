/*
 * GlyphexOS kernel linker script.
 *
 * U-Boot loads the flat binary to 0x80800000. Everything from the image
 * start up to _image_end is in the file; .bss, the exception stacks and the
 * heap follow. 0x9C000000-0x9FFFFFFF is reserved for uncached DMA buffers
 * (mapped non-cacheable by kernel/arch/mmu.c).
 */
OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x80800000, LENGTH = 0x1B800000
}

SECTIONS
{
    .text : {
        _image_start = .;
        KEEP(*(.text.boot))
        . = ALIGN(32);
        KEEP(*(.vectors))
        *(.text .text.*)
        *(.glue_7 .glue_7t .vfp11_veneer .v4_bx)
        KEEP(*(.init))
        KEEP(*(.fini))
    } > RAM

    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    } > RAM

    .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > RAM
    .ARM.exidx : {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } > RAM

    .preinit_array : ALIGN(4) {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > RAM
    .init_array : ALIGN(4) {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > RAM
    .fini_array : ALIGN(4) {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > RAM

    .data : ALIGN(8) {
        *(.data .data.*)
        . = ALIGN(8);
    } > RAM

    /* Last bytes of the image: kmain checks them to detect a kernel that
     * U-Boot did not load completely (it reads a fixed 4.5 MiB). */
    .image_tail : ALIGN(8) {
        KEEP(*(.image_tail))
    } > RAM

    _image_end = .;
    _image_size = _image_end - _image_start;

    .bss (NOLOAD) : ALIGN(8) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > RAM

    .stacks (NOLOAD) : ALIGN(16) {
        . += 0x1000;  _stack_fiq_top = .;
        . += 0x2000;  _stack_irq_top = .;
        . += 0x4000;  _stack_abt_top = .;
        . += 0x1000;  _stack_und_top = .;
        . += 0x4000;  _stack_sys_top = .;
        . += 0x10000; _stack_svc_top = .;   /* also the interrupt stack */
    } > RAM

    . = ALIGN(4096);
    _heap_start = .;
    _heap_end = 0x9C000000;

    _dma_start = 0x9C000000;
    _dma_end   = 0xA0000000;

    /DISCARD/ : { *(.note.GNU-stack) *(.comment) }
}
