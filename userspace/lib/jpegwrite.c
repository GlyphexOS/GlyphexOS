/*
 * GlyphexOS - baseline JPEG encoder for gray pictures (ITU T.81).
 *
 * stb_image_write always stores three components, even for gray input, and a
 * decoder then works through two empty colour planes. This one writes a
 * single component, which is the point of converting to gray.
 *
 * Standard luminance quantisation and Huffman tables (T.81 annex K), AAN
 * floating-point DCT.
 */
#include <glyphex/grayscale.h>

#include <stdlib.h>
#include <string.h>

struct out { uint8_t *p; size_t len, cap; bool oom; uint32_t bits; int nbits; };

static void put(struct out *o, uint8_t b)
{
    if (o->len == o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 65536;
        uint8_t *n = o->oom ? NULL : realloc(o->p, nc);
        if (!n) { o->oom = true; return; }
        o->p = n; o->cap = nc;
    }
    o->p[o->len++] = b;
}
static void put16(struct out *o, unsigned v) { put(o, (uint8_t)(v >> 8)); put(o, (uint8_t)v); }
static void put_bits(struct out *o, unsigned code, int n)
{
    o->nbits += n;
    o->bits |= (uint32_t)code << (24 - o->nbits);
    while (o->nbits >= 8) {
        uint8_t b = (uint8_t)(o->bits >> 16);
        put(o, b);
        if (b == 0xFF) put(o, 0);
        o->bits <<= 8;
        o->nbits -= 8;
    }
}

static const uint8_t ZIGZAG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };
static const uint8_t QUANT[64] = {
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99 };
static const uint8_t DC_N[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t DC_V[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static const uint8_t AC_N[16] = { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d };
static const uint8_t AC_V[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32,
    0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
    0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94,
    0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
    0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa };

struct huff { uint16_t code[256]; uint8_t size[256]; };

static void huff_build(struct huff *h, const uint8_t *counts, const uint8_t *vals)
{
    unsigned code = 0, k = 0;
    memset(h, 0, sizeof(*h));
    for (int len = 1; len <= 16; len++, code <<= 1)
        for (int i = 0; i < counts[len - 1]; i++, k++) {
            h->code[vals[k]] = (uint16_t)code++;
            h->size[vals[k]] = (uint8_t)len;
        }
}

static void dct8(float *d, int s)
{
    float t0 = d[0] + d[7 * s], t7 = d[0] - d[7 * s], t1 = d[s] + d[6 * s], t6 = d[s] - d[6 * s];
    float t2 = d[2 * s] + d[5 * s], t5 = d[2 * s] - d[5 * s], t3 = d[3 * s] + d[4 * s], t4 = d[3 * s] - d[4 * s];
    float a0 = t0 + t3, a3 = t0 - t3, a1 = t1 + t2, a2 = t1 - t2;
    d[0] = a0 + a1; d[4 * s] = a0 - a1;
    float z1 = (a2 + a3) * 0.707106781f;
    d[2 * s] = a3 + z1; d[6 * s] = a3 - z1;
    a0 = t4 + t5; a1 = t5 + t6; a2 = t6 + t7;
    float z5 = (a0 - a2) * 0.382683433f, z2 = a0 * 0.541196100f + z5, z4 = a2 * 1.306562965f + z5, z3 = a1 * 0.707106781f;
    float z11 = t7 + z3, z13 = t7 - z3;
    d[5 * s] = z13 + z2; d[3 * s] = z13 - z2; d[s] = z11 + z4; d[7 * s] = z11 - z4;
}

static int bit_size(int v) { v = abs(v); int n = 0; while (v) { n++; v >>= 1; } return n; }
static unsigned bit_value(int v, int n) { return (unsigned)(v < 0 ? v - 1 : v) & ((1u << n) - 1); }

uint8_t *jpeg_encode_gray(const uint8_t *gray, int w, int h, int quality, size_t *len)
{
    if (w <= 0 || h <= 0 || w > 65500 || h > 65500) return NULL;
    struct out o = { 0 };
    static const float AAN[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    int q = quality < 1 ? 1 : quality > 100 ? 100 : quality;
    q = q < 50 ? 5000 / q : 200 - q * 2;
    uint8_t qt[64];
    float scale[64];
    for (int i = 0; i < 64; i++) {
        int v = (QUANT[i] * q + 50) / 100;
        qt[i] = (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v);
        scale[i] = 1.0f / (qt[i] * AAN[i / 8] * AAN[i % 8] * 8.0f);
    }
    struct huff *dc = malloc(2 * sizeof(*dc)), *ac = dc ? dc + 1 : NULL;
    if (!dc) return NULL;
    huff_build(dc, DC_N, DC_V);
    huff_build(ac, AC_N, AC_V);

    static const uint8_t APP0[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0 };
    for (size_t i = 0; i < sizeof(APP0); i++) put(&o, APP0[i]);
    put16(&o, 0xFFDB); put16(&o, 67); put(&o, 0);
    for (int i = 0; i < 64; i++) put(&o, qt[ZIGZAG[i]]);
    put16(&o, 0xFFC0); put16(&o, 11); put(&o, 8); put16(&o, (unsigned)h); put16(&o, (unsigned)w);
    put(&o, 1); put(&o, 1); put(&o, 0x11); put(&o, 0);
    put16(&o, 0xFFC4); put16(&o, 2 + 17 + 12 + 17 + 162);
    put(&o, 0x00); for (int i = 0; i < 16; i++) put(&o, DC_N[i]); for (int i = 0; i < 12; i++) put(&o, DC_V[i]);
    put(&o, 0x10); for (int i = 0; i < 16; i++) put(&o, AC_N[i]); for (int i = 0; i < 162; i++) put(&o, AC_V[i]);
    put16(&o, 0xFFDA); put16(&o, 8); put(&o, 1); put(&o, 1); put(&o, 0); put(&o, 0); put(&o, 63); put(&o, 0);

    int last_dc = 0;
    for (int by = 0; by < h && !o.oom; by += 8)
        for (int bx = 0; bx < w; bx += 8) {
            float d[64];
            for (int y = 0; y < 8; y++) {
                const uint8_t *row = gray + (size_t)(by + y < h ? by + y : h - 1) * (size_t)w;
                for (int x = 0; x < 8; x++) d[y * 8 + x] = (float)row[bx + x < w ? bx + x : w - 1] - 128.0f;
            }
            for (int i = 0; i < 8; i++) dct8(d + i * 8, 1);
            for (int i = 0; i < 8; i++) dct8(d + i, 8);
            int c[64], end = 0;
            for (int i = 0; i < 64; i++) {
                int k = ZIGZAG[i];
                float v = d[k] * scale[k];
                c[i] = (int)(v < 0 ? v - 0.5f : v + 0.5f);
                if (c[i]) end = i;
            }
            int diff = c[0] - last_dc, n = bit_size(diff);
            last_dc = c[0];
            put_bits(&o, dc->code[n], dc->size[n]);
            if (n) put_bits(&o, bit_value(diff, n), n);
            int run = 0;
            for (int i = 1; i <= end; i++) {
                if (!c[i]) { run++; continue; }
                for (; run >= 16; run -= 16) put_bits(&o, ac->code[0xF0], ac->size[0xF0]);
                n = bit_size(c[i]);
                put_bits(&o, ac->code[run << 4 | n], ac->size[run << 4 | n]);
                put_bits(&o, bit_value(c[i], n), n);
                run = 0;
            }
            if (end < 63) put_bits(&o, ac->code[0], ac->size[0]);
        }
    put_bits(&o, 0x7F, 7);                                  /* fill the last byte with ones */
    put16(&o, 0xFFD9);
    free(dc);
    if (o.oom) { free(o.p); return NULL; }
    *len = o.len;
    return o.p;
}
