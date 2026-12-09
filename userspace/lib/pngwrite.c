/*
 * GlyphexOS - PNG encoding (stb_image_write, in memory; no stdio).
 * Used by gx.screen.save / gx.image:save (sketches, screenshots).
 */
#include <stdlib.h>
#include <string.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_STATIC
#define STBIW_ASSERT(x) ((void)0)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wshadow=local"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "stb_image_write.h"

/* 8-bit gray (comp 1) or gray+alpha (2). Returns malloc'd PNG bytes. */
unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len)
{
    stbi_write_png_compression_level = 6;
    return stbi_write_png_to_mem(pix, stride, w, h, comp, out_len);
}
