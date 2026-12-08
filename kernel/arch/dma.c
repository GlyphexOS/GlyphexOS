/*
 * GlyphexOS - uncached memory for device buffers.
 *
 * 0x9C000000-0x9FFFFFFF is mapped normal non-cacheable, so buffers shared
 * with the EPDC/SD controller need no cache maintenance. Allocation is a
 * simple bump allocator; device buffers are allocated once at init.
 */
#include <glyphex/arch.h>
#include <glyphex/kernel.h>
#include <glyphex/imx6sll.h>

static uintptr_t dma_next = DMA_REGION_BASE;

void *dma_alloc(size_t size, size_t align)
{
    if (align < 64)
        align = 64;
    uint32_t f = irq_save();
    uintptr_t p = ALIGN_UP(dma_next, align);
    if (p + size > DMA_REGION_BASE + DMA_REGION_SIZE) {
        irq_restore(f);
        return NULL;
    }
    dma_next = p + size;
    irq_restore(f);
    return (void *)p;
}

size_t dma_used(void)
{
    return dma_next - DMA_REGION_BASE;
}
