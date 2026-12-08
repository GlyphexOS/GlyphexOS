/*
 * GlyphexOS - CCITT Group 3 / Group 4 fax decoding (PDF CCITTFaxDecode), the
 * compression of most black-and-white scanned books.
 *
 * Implements ITU-T T.4 (1-D modified Huffman and 2-D modified READ, K >= 0)
 * and T.6 (Group 4, K < 0) as used in PDF: Columns, Rows, K, BlackIs1,
 * EncodedByteAlign, EndOfLine. Uncompressed mode extensions are not
 * supported (the rest of the image is left white).
 *
 * Output: packed 1-bit rows, 1 = white (0 = black), unless BlackIs1.
 */
#include "pdf.h"
#include <stdlib.h>
#include <string.h>

struct code { uint16_t len; uint16_t bits; uint16_t run; };

static const struct code white[] = {
    {8,0x35,0},{6,0x07,1},{4,0x07,2},{4,0x08,3},{4,0x0B,4},{4,0x0C,5},{4,0x0E,6},{4,0x0F,7},{5,0x13,8},{5,0x14,9},
    {5,0x07,10},{5,0x08,11},{6,0x08,12},{6,0x03,13},{6,0x34,14},{6,0x35,15},{6,0x2A,16},{6,0x2B,17},{7,0x27,18},
    {7,0x0C,19},{7,0x08,20},{7,0x17,21},{7,0x03,22},{7,0x04,23},{7,0x28,24},{7,0x2B,25},{7,0x13,26},{7,0x24,27},
    {7,0x18,28},{8,0x02,29},{8,0x03,30},{8,0x1A,31},{8,0x1B,32},{8,0x12,33},{8,0x13,34},{8,0x14,35},{8,0x15,36},
    {8,0x16,37},{8,0x17,38},{8,0x28,39},{8,0x29,40},{8,0x2A,41},{8,0x2B,42},{8,0x2C,43},{8,0x2D,44},{8,0x04,45},
    {8,0x05,46},{8,0x0A,47},{8,0x0B,48},{8,0x52,49},{8,0x53,50},{8,0x54,51},{8,0x55,52},{8,0x24,53},{8,0x25,54},
    {8,0x58,55},{8,0x59,56},{8,0x5A,57},{8,0x5B,58},{8,0x4A,59},{8,0x4B,60},{8,0x32,61},{8,0x33,62},{8,0x34,63},
    {5,0x1B,64},{5,0x12,128},{6,0x17,192},{7,0x37,256},{8,0x36,320},{8,0x37,384},{8,0x64,448},{8,0x65,512},
    {8,0x68,576},{8,0x67,640},{9,0xCC,704},{9,0xCD,768},{9,0xD2,832},{9,0xD3,896},{9,0xD4,960},{9,0xD5,1024},
    {9,0xD6,1088},{9,0xD7,1152},{9,0xD8,1216},{9,0xD9,1280},{9,0xDA,1344},{9,0xDB,1408},{9,0x98,1472},
    {9,0x99,1536},{9,0x9A,1600},{6,0x18,1664},{9,0x9B,1728},
};
static const struct code black[] = {
    {10,0x37,0},{3,0x02,1},{2,0x03,2},{2,0x02,3},{3,0x03,4},{4,0x03,5},{4,0x02,6},{5,0x03,7},{6,0x05,8},{6,0x04,9},
    {7,0x04,10},{7,0x05,11},{7,0x07,12},{8,0x04,13},{8,0x07,14},{9,0x18,15},{10,0x17,16},{10,0x18,17},{10,0x08,18},
    {11,0x67,19},{11,0x68,20},{11,0x6C,21},{11,0x37,22},{11,0x28,23},{11,0x17,24},{11,0x18,25},{12,0xCA,26},
    {12,0xCB,27},{12,0xCC,28},{12,0xCD,29},{12,0x68,30},{12,0x69,31},{12,0x6A,32},{12,0x6B,33},{12,0xD2,34},
    {12,0xD3,35},{12,0xD4,36},{12,0xD5,37},{12,0xD6,38},{12,0xD7,39},{12,0x6C,40},{12,0x6D,41},{12,0xDA,42},
    {12,0xDB,43},{12,0x54,44},{12,0x55,45},{12,0x56,46},{12,0x57,47},{12,0x64,48},{12,0x65,49},{12,0x52,50},
    {12,0x53,51},{12,0x24,52},{12,0x37,53},{12,0x38,54},{12,0x27,55},{12,0x28,56},{12,0x58,57},{12,0x59,58},
    {12,0x2B,59},{12,0x2C,60},{12,0x5A,61},{12,0x66,62},{12,0x67,63},
    {10,0x0F,64},{12,0xC8,128},{12,0xC9,192},{12,0x5B,256},{12,0x33,320},{12,0x34,384},{12,0x35,448},
    {13,0x6C,512},{13,0x6D,576},{13,0x4A,640},{13,0x4B,704},{13,0x4C,768},{13,0x4D,832},{13,0x72,896},
    {13,0x73,960},{13,0x74,1024},{13,0x75,1088},{13,0x76,1152},{13,0x77,1216},{13,0x52,1280},{13,0x53,1344},
    {13,0x54,1408},{13,0x55,1472},{13,0x5A,1536},{13,0x5B,1600},{13,0x64,1664},{13,0x65,1728},
};
static const struct code ext[] = {
    {11,0x08,1792},{11,0x0C,1856},{11,0x0D,1920},{12,0x12,1984},{12,0x13,2048},{12,0x14,2112},{12,0x15,2176},
    {12,0x16,2240},{12,0x17,2304},{12,0x1C,2368},{12,0x1D,2432},{12,0x1E,2496},{12,0x1F,2560},
};

/* 13-bit lookup: (len << 12) | run, 0 = invalid */
static uint32_t *lut[2];

static void build(void)
{
    for (int c = 0; c < 2; c++) {
        lut[c] = calloc(8192, sizeof(uint32_t));
        if (!lut[c]) return;
        const struct code *t = c ? black : white;
        int n = c ? (int)(sizeof(black) / sizeof(black[0])) : (int)(sizeof(white) / sizeof(white[0]));
        for (int pass = 0; pass < 2; pass++) {
            const struct code *tt = pass ? ext : t;
            int nn = pass ? (int)(sizeof(ext) / sizeof(ext[0])) : n;
            for (int i = 0; i < nn; i++) {
                int shift = 13 - tt[i].len;
                uint32_t base = (uint32_t)tt[i].bits << shift;
                for (uint32_t k = 0; k < (1u << shift); k++) lut[c][base | k] = (uint32_t)tt[i].len << 16 | tt[i].run;
            }
        }
    }
}

struct br { const uint8_t *d; size_t n; size_t pos; };     /* bit position */

static uint32_t peek(struct br *b, int bits)
{
    uint32_t v = 0;
    for (int i = 0; i < bits; i++) {
        size_t p = b->pos + (size_t)i;
        int bit = p / 8 < b->n ? (b->d[p / 8] >> (7 - p % 8)) & 1 : 0;
        v = v << 1 | (uint32_t)bit;
    }
    return v;
}
static void skip(struct br *b, int bits) { b->pos += (size_t)bits; }
static bool done(struct br *b) { return b->pos / 8 >= b->n; }

/* One run length (makeup codes + terminating code). -1 on error. */
static int run(struct br *b, int color)
{
    int total = 0;
    for (int guard = 0; guard < 64; guard++) {
        uint32_t e = lut[color][peek(b, 13)];
        if (!e) return -1;
        skip(b, (int)(e >> 16));
        int r = (int)(e & 0xFFFF);
        total += r;
        if (r < 64) return total;
    }
    return -1;
}

enum { M_PASS, M_HORIZ, M_V0, M_VR1, M_VR2, M_VR3, M_VL1, M_VL2, M_VL3, M_EOL, M_ERR };

static int mode(struct br *b)
{
    uint32_t v = peek(b, 7);
    if (v & 0x40) { skip(b, 1); return M_V0; }
    if ((v >> 4) == 3) { skip(b, 3); return M_VR1; }
    if ((v >> 4) == 2) { skip(b, 3); return M_VL1; }
    if ((v >> 4) == 1) { skip(b, 3); return M_HORIZ; }
    if ((v >> 3) == 1) { skip(b, 4); return M_PASS; }
    if ((v >> 1) == 3) { skip(b, 6); return M_VR2; }
    if ((v >> 1) == 2) { skip(b, 6); return M_VL2; }
    if (v == 3) { skip(b, 7); return M_VR3; }
    if (v == 2) { skip(b, 7); return M_VL3; }
    if (peek(b, 12) == 1) { skip(b, 12); return M_EOL; }
    return M_ERR;
}

static void set_run(uint8_t *row, int a, int e, int columns)
{
    /* black pixels [a, e) -> clear bits */
    if (a < 0) a = 0;
    if (e > columns) e = columns;
    for (int x = a; x < e; x++) row[x >> 3] &= (uint8_t)~(0x80 >> (x & 7));
}

uint8_t *ccitt_decode(const uint8_t *in, size_t n, int K, int columns, int rows, bool black1, bool align, bool eol,
                      size_t *outlen)
{
    (void)eol;
    if (columns <= 0 || columns > 30000) return NULL;
    if (!lut[0]) build();
    if (!lut[0] || !lut[1]) return NULL;
    size_t rowbytes = (size_t)(columns + 7) / 8;
    int maxrows = rows > 0 ? rows : 20000;
    size_t cap = rowbytes * (size_t)(rows > 0 ? rows : 256);
    uint8_t *out = malloc(cap);
    int *ref = malloc(sizeof(int) * (size_t)(columns + 4));
    int *cur = malloc(sizeof(int) * (size_t)(columns + 4));
    if (!out || !ref || !cur) { free(out); free(ref); free(cur); return NULL; }
    int nref = 2;
    ref[0] = columns; ref[1] = columns;                     /* all-white reference line */
    struct br b = { in, n, 0 };
    int y = 0;
    for (; y < maxrows && !done(&b); y++) {
        if ((size_t)(y + 1) * rowbytes > cap) {
            cap *= 2;
            uint8_t *no = realloc(out, cap);
            if (!no) break;
            out = no;
        }
        uint8_t *row = out + (size_t)y * rowbytes;
        memset(row, 0xFF, rowbytes);
        if (align && K >= 0) { b.pos = (b.pos + 7) & ~(size_t)7; }
        /* EOLs (G3) */
        while (peek(&b, 12) == 1) skip(&b, 12);
        bool twod = K < 0;
        if (K > 0) { twod = peek(&b, 1) == 0; skip(&b, 1); }
        int ncur = 0;
        bool ok = true;
        if (!twod) {
            int a0 = 0, color = 0;
            while (a0 < columns) {
                int r = run(&b, color);
                if (r < 0) { ok = false; break; }
                int a1 = a0 + r;
                if (a1 > columns) a1 = columns;
                if (color) set_run(row, a0, a1, columns);
                if (a1 < columns) cur[ncur++] = a1;
                a0 = a1;
                color ^= 1;
                if (a0 >= columns) break;
            }
        } else {
            int a0 = -1, color = 0, ri = 0;
            while (a0 < columns) {
                /* b1: first change on the reference line right of a0 with the opposite colour */
                while (ri > 0 && ref[ri - 1] > a0) ri--;
                while (ri < nref && (ref[ri] <= a0 || (ri & 1) != color)) ri++;
                int b1 = ri < nref ? ref[ri] : columns;
                int b2 = ri + 1 < nref ? ref[ri + 1] : columns;
                int m = mode(&b);
                if (m == M_ERR || m == M_EOL) { ok = false; break; }
                if (m == M_PASS) {
                    if (color) set_run(row, a0 < 0 ? 0 : a0, b2, columns);
                    a0 = b2;
                } else if (m == M_HORIZ) {
                    int r1 = run(&b, color), r2 = run(&b, color ^ 1);
                    if (r1 < 0 || r2 < 0) { ok = false; break; }
                    int s = a0 < 0 ? 0 : a0;
                    int a1 = s + r1, a2 = a1 + r2;
                    if (a1 > columns) a1 = columns;
                    if (a2 > columns) a2 = columns;
                    if (color) set_run(row, s, a1, columns); else set_run(row, a1, a2, columns);
                    cur[ncur++] = a1;
                    cur[ncur++] = a2;
                    a0 = a2;
                } else {
                    static const int delta[] = { 0, 0, 0, 1, 2, 3, -1, -2, -3 };
                    int a1 = b1 + delta[m];
                    if (a1 < 0) a1 = 0;
                    if (a1 > columns) a1 = columns;
                    if (color) set_run(row, a0 < 0 ? 0 : a0, a1, columns);
                    cur[ncur++] = a1;
                    a0 = a1;
                    color ^= 1;
                }
                if (ncur > columns + 1) { ok = false; break; }
            }
        }
        if (!ok) break;
        /* the coding line becomes the reference line */
        int k = 0;
        for (int i = 0; i < ncur; i++) ref[k++] = cur[i];
        if (k == 0 || ref[k - 1] < columns) ref[k++] = columns;
        ref[k] = columns;
        nref = k + 1;
        if (align && K < 0) b.pos = (b.pos + 7) & ~(size_t)7;
    }
    free(ref);
    free(cur);
    if (black1) for (size_t i = 0; i < (size_t)y * rowbytes; i++) out[i] = (uint8_t)~out[i];
    if (rows > 0 && y < rows) {                    /* keep the declared size */
        uint8_t *no = realloc(out, (size_t)rows * rowbytes);
        if (no) { out = no; memset(out + (size_t)y * rowbytes, black1 ? 0 : 0xFF, (size_t)(rows - y) * rowbytes); y = rows; }
    }
    *outlen = (size_t)y * rowbytes;
    return out;
}
