/*
 * GlyphexOS - PDF fonts (see pdf.h).
 *
 *  - Embedded TrueType (FontFile2) and OpenType (FontFile3/OpenType): loaded
 *    with stb_truetype. Symbolic subsets often have only (3,0) or (1,0) cmaps,
 *    which stb_truetype refuses; the cmap record is relabelled (3,1) in a copy.
 *  - Embedded CFF (FontFile3/Type1C, CIDFontType0C): wrapped into a minimal
 *    OpenType file so stb_truetype can draw it; the CFF charset gives glyph
 *    names (simple fonts) or CIDs (CID-keyed fonts).
 *  - Type 1 programs (FontFile) and fonts that are not embedded: drawn with a
 *    metric-compatible stand-in (Liberation Serif / Sans / Mono for Times,
 *    Helvetica, Courier...), positioned with the PDF's own widths.
 */
#define LOG_TAG "pdf"
#include "pdf.h"
#include <glyphex/ttf.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>


/* ------------------------------------------------------------ glyph names */

static const struct { const char *n; uint16_t u; } agl[] = {
    { "space", 0x20 }, { "exclam", 0x21 }, { "quotedbl", 0x22 }, { "numbersign", 0x23 }, { "dollar", 0x24 },
    { "percent", 0x25 }, { "ampersand", 0x26 }, { "quotesingle", 0x27 }, { "quoteright", 0x2019 },
    { "parenleft", 0x28 }, { "parenright", 0x29 }, { "asterisk", 0x2A }, { "plus", 0x2B }, { "comma", 0x2C },
    { "hyphen", 0x2D }, { "period", 0x2E }, { "slash", 0x2F }, { "zero", 0x30 }, { "one", 0x31 }, { "two", 0x32 },
    { "three", 0x33 }, { "four", 0x34 }, { "five", 0x35 }, { "six", 0x36 }, { "seven", 0x37 }, { "eight", 0x38 },
    { "nine", 0x39 }, { "colon", 0x3A }, { "semicolon", 0x3B }, { "less", 0x3C }, { "equal", 0x3D },
    { "greater", 0x3E }, { "question", 0x3F }, { "at", 0x40 }, { "bracketleft", 0x5B }, { "backslash", 0x5C },
    { "bracketright", 0x5D }, { "asciicircum", 0x5E }, { "underscore", 0x5F }, { "grave", 0x60 },
    { "quoteleft", 0x2018 }, { "braceleft", 0x7B }, { "bar", 0x7C }, { "braceright", 0x7D }, { "asciitilde", 0x7E },
    { "exclamdown", 0xA1 }, { "cent", 0xA2 }, { "sterling", 0xA3 }, { "fraction", 0x2044 }, { "yen", 0xA5 },
    { "florin", 0x192 }, { "section", 0xA7 }, { "currency", 0xA4 }, { "quotedblleft", 0x201C },
    { "guillemotleft", 0xAB }, { "guilsinglleft", 0x2039 }, { "guilsinglright", 0x203A }, { "fi", 0xFB01 },
    { "fl", 0xFB02 }, { "ff", 0xFB00 }, { "ffi", 0xFB03 }, { "ffl", 0xFB04 }, { "endash", 0x2013 },
    { "dagger", 0x2020 }, { "daggerdbl", 0x2021 }, { "periodcentered", 0xB7 }, { "paragraph", 0xB6 },
    { "bullet", 0x2022 }, { "quotesinglbase", 0x201A }, { "quotedblbase", 0x201E }, { "quotedblright", 0x201D },
    { "guillemotright", 0xBB }, { "ellipsis", 0x2026 }, { "perthousand", 0x2030 }, { "questiondown", 0xBF },
    { "acute", 0xB4 }, { "circumflex", 0x2C6 }, { "tilde", 0x2DC }, { "macron", 0xAF }, { "breve", 0x2D8 },
    { "dotaccent", 0x2D9 }, { "dieresis", 0xA8 }, { "ring", 0x2DA }, { "cedilla", 0xB8 }, { "hungarumlaut", 0x2DD },
    { "ogonek", 0x2DB }, { "caron", 0x2C7 }, { "emdash", 0x2014 }, { "AE", 0xC6 }, { "ordfeminine", 0xAA },
    { "Lslash", 0x141 }, { "Oslash", 0xD8 }, { "OE", 0x152 }, { "ordmasculine", 0xBA }, { "ae", 0xE6 },
    { "dotlessi", 0x131 }, { "lslash", 0x142 }, { "oslash", 0xF8 }, { "oe", 0x153 }, { "germandbls", 0xDF },
    { "onesuperior", 0xB9 }, { "logicalnot", 0xAC }, { "mu", 0xB5 }, { "trademark", 0x2122 }, { "Eth", 0xD0 },
    { "onehalf", 0xBD }, { "plusminus", 0xB1 }, { "Thorn", 0xDE }, { "onequarter", 0xBC }, { "divide", 0xF7 },
    { "brokenbar", 0xA6 }, { "degree", 0xB0 }, { "thorn", 0xFE }, { "threequarters", 0xBE },
    { "twosuperior", 0xB2 }, { "registered", 0xAE }, { "minus", 0x2212 }, { "eth", 0xF0 }, { "multiply", 0xD7 },
    { "threesuperior", 0xB3 }, { "copyright", 0xA9 }, { "Aacute", 0xC1 }, { "Acircumflex", 0xC2 },
    { "Adieresis", 0xC4 }, { "Agrave", 0xC0 }, { "Aring", 0xC5 }, { "Atilde", 0xC3 }, { "Ccedilla", 0xC7 },
    { "Eacute", 0xC9 }, { "Ecircumflex", 0xCA }, { "Edieresis", 0xCB }, { "Egrave", 0xC8 }, { "Iacute", 0xCD },
    { "Icircumflex", 0xCE }, { "Idieresis", 0xCF }, { "Igrave", 0xCC }, { "Ntilde", 0xD1 }, { "Oacute", 0xD3 },
    { "Ocircumflex", 0xD4 }, { "Odieresis", 0xD6 }, { "Ograve", 0xD2 }, { "Otilde", 0xD5 }, { "Scaron", 0x160 },
    { "Uacute", 0xDA }, { "Ucircumflex", 0xDB }, { "Udieresis", 0xDC }, { "Ugrave", 0xD9 }, { "Yacute", 0xDD },
    { "Ydieresis", 0x178 }, { "Zcaron", 0x17D }, { "aacute", 0xE1 }, { "acircumflex", 0xE2 }, { "adieresis", 0xE4 },
    { "agrave", 0xE0 }, { "aring", 0xE5 }, { "atilde", 0xE3 }, { "ccedilla", 0xE7 }, { "eacute", 0xE9 },
    { "ecircumflex", 0xEA }, { "edieresis", 0xEB }, { "egrave", 0xE8 }, { "iacute", 0xED }, { "icircumflex", 0xEE },
    { "idieresis", 0xEF }, { "igrave", 0xEC }, { "ntilde", 0xF1 }, { "oacute", 0xF3 }, { "ocircumflex", 0xF4 },
    { "odieresis", 0xF6 }, { "ograve", 0xF2 }, { "otilde", 0xF5 }, { "scaron", 0x161 }, { "uacute", 0xFA },
    { "ucircumflex", 0xFB }, { "udieresis", 0xFC }, { "ugrave", 0xF9 }, { "yacute", 0xFD }, { "ydieresis", 0xFF },
    { "zcaron", 0x17E }, { "nbspace", 0xA0 }, { "sfthyphen", 0xAD }, { "Euro", 0x20AC }, { "notequal", 0x2260 },
    { "lessequal", 0x2264 }, { "greaterequal", 0x2265 }, { "infinity", 0x221E }, { "arrowright", 0x2192 },
    { "arrowleft", 0x2190 }, { "quoteleftreversed", 0x201B }, { "dotlessj", 0x237 }, { "emspace", 0x2003 },
    { "endash.alt", 0x2013 },
};

static uint32_t glyph_unicode(const char *n)
{
    if (!n || !*n) return 0;
    if (n[1] == 0 && isalpha((unsigned char)n[0])) return (uint8_t)n[0];
    if (!strncmp(n, "uni", 3) && strlen(n) >= 7) return (uint32_t)strtoul(n + 3, NULL, 16);
    if (n[0] == 'u' && strlen(n) >= 5 && isxdigit((unsigned char)n[1])) return (uint32_t)strtoul(n + 1, NULL, 16);
    char base[48];
    size_t l = 0;
    while (n[l] && n[l] != '.' && n[l] != '_' && l < sizeof(base) - 1) { base[l] = n[l]; l++; }
    base[l] = 0;
    if (base[1] == 0 && isalpha((unsigned char)base[0])) return (uint8_t)base[0];
    for (unsigned i = 0; i < sizeof(agl) / sizeof(agl[0]); i++) if (!strcmp(agl[i].n, base)) return agl[i].u;
    return 0;
}

/* WinAnsi = CP1252 */
static uint32_t win_ansi(int c)
{
    static const uint16_t hi[32] = { 0x20AC, 0x2022, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030,
        0x160, 0x2039, 0x152, 0x2022, 0x17D, 0x2022, 0x2022, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x2022, 0x17E, 0x178 };
    if (c >= 0x80 && c < 0xA0) return hi[c - 0x80];
    if (c == 0xAD) return 0x2D;
    return (uint32_t)c;
}

static uint32_t mac_roman(int c)
{
    static const uint16_t hi[128] = {
        0xC4, 0xC5, 0xC7, 0xC9, 0xD1, 0xD6, 0xDC, 0xE1, 0xE0, 0xE2, 0xE4, 0xE3, 0xE5, 0xE7, 0xE9, 0xE8, 0xEA, 0xEB, 0xED,
        0xEC, 0xEE, 0xEF, 0xF1, 0xF3, 0xF2, 0xF4, 0xF6, 0xF5, 0xFA, 0xF9, 0xFB, 0xFC, 0x2020, 0xB0, 0xA2, 0xA3, 0xA7,
        0x2022, 0xB6, 0xDF, 0xAE, 0xA9, 0x2122, 0xB4, 0xA8, 0x2260, 0xC6, 0xD8, 0x221E, 0xB1, 0x2264, 0x2265, 0xA5,
        0xB5, 0x2202, 0x2211, 0x220F, 0x3C0, 0x222B, 0xAA, 0xBA, 0x3A9, 0xE6, 0xF8, 0xBF, 0xA1, 0xAC, 0x221A, 0x192,
        0x2248, 0x2206, 0xAB, 0xBB, 0x2026, 0xA0, 0xC0, 0xC3, 0xD5, 0x152, 0x153, 0x2013, 0x2014, 0x201C, 0x201D,
        0x2018, 0x2019, 0xF7, 0x25CA, 0xFF, 0x178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02, 0x2021, 0xB7,
        0x201A, 0x201E, 0x2030, 0xC2, 0xCA, 0xC1, 0xCB, 0xC8, 0xCD, 0xCE, 0xCF, 0xCC, 0xD3, 0xD4, 0xF8FF, 0xD2, 0xDA,
        0xDB, 0xD9, 0x131, 0x2C6, 0x2DC, 0xAF, 0x2D8, 0x2D9, 0x2DA, 0xB8, 0x2DD, 0x2DB, 0x2C7 };
    return c < 128 ? (uint32_t)c : hi[c - 128];
}

/* Adobe StandardEncoding differs from Latin-1 in the upper half and for quotes. */
static uint32_t standard(int c)
{
    if (c == 0x27) return 0x2019;
    if (c == 0x60) return 0x2018;
    static const struct { uint8_t c; uint16_t u; } hi[] = {
        { 0xA1, 0xA1 }, { 0xA2, 0xA2 }, { 0xA3, 0xA3 }, { 0xA4, 0x2044 }, { 0xA5, 0xA5 }, { 0xA6, 0x192 },
        { 0xA7, 0xA7 }, { 0xA8, 0xA4 }, { 0xA9, 0x27 }, { 0xAA, 0x201C }, { 0xAB, 0xAB }, { 0xAC, 0x2039 },
        { 0xAD, 0x203A }, { 0xAE, 0xFB01 }, { 0xAF, 0xFB02 }, { 0xB1, 0x2013 }, { 0xB2, 0x2020 }, { 0xB3, 0x2021 },
        { 0xB4, 0xB7 }, { 0xB6, 0xB6 }, { 0xB7, 0x2022 }, { 0xB8, 0x201A }, { 0xB9, 0x201E }, { 0xBA, 0x201D },
        { 0xBB, 0xBB }, { 0xBC, 0x2026 }, { 0xBD, 0x2030 }, { 0xBF, 0xBF }, { 0xC1, 0x60 }, { 0xC2, 0xB4 },
        { 0xC3, 0x2C6 }, { 0xC4, 0x2DC }, { 0xC5, 0xAF }, { 0xC6, 0x2D8 }, { 0xC7, 0x2D9 }, { 0xC8, 0xA8 },
        { 0xCA, 0x2DA }, { 0xCB, 0xB8 }, { 0xCD, 0x2DD }, { 0xCE, 0x2DB }, { 0xCF, 0x2C7 }, { 0xD0, 0x2014 },
        { 0xE1, 0xC6 }, { 0xE3, 0xAA }, { 0xE8, 0x141 }, { 0xE9, 0xD8 }, { 0xEA, 0x152 }, { 0xEB, 0xBA },
        { 0xF1, 0xE6 }, { 0xF5, 0x131 }, { 0xF8, 0x142 }, { 0xF9, 0xF8 }, { 0xFA, 0x153 }, { 0xFB, 0xDF },
    };
    if (c < 0x80) return (uint32_t)c;
    for (unsigned i = 0; i < sizeof(hi) / sizeof(hi[0]); i++) if (hi[i].c == c) return hi[i].u;
    return 0;
}

/* ------------------------------------------------------------ CFF */

static const char *const cff_std[] = {
    ".notdef", "space", "exclam", "quotedbl", "numbersign", "dollar", "percent", "ampersand", "quoteright",
    "parenleft", "parenright", "asterisk", "plus", "comma", "hyphen", "period", "slash", "zero", "one", "two",
    "three", "four", "five", "six", "seven", "eight", "nine", "colon", "semicolon", "less", "equal", "greater",
    "question", "at", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S",
    "T", "U", "V", "W", "X", "Y", "Z", "bracketleft", "backslash", "bracketright", "asciicircum", "underscore",
    "quoteleft", "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t",
    "u", "v", "w", "x", "y", "z", "braceleft", "bar", "braceright", "asciitilde", "exclamdown", "cent", "sterling",
    "fraction", "yen", "florin", "section", "currency", "quotesingle", "quotedblleft", "guillemotleft",
    "guilsinglleft", "guilsinglright", "fi", "fl", "endash", "dagger", "daggerdbl", "periodcentered", "paragraph",
    "bullet", "quotesinglbase", "quotedblbase", "quotedblright", "guillemotright", "ellipsis", "perthousand",
    "questiondown", "grave", "acute", "circumflex", "tilde", "macron", "breve", "dotaccent", "dieresis", "ring",
    "cedilla", "hungarumlaut", "ogonek", "caron", "emdash", "AE", "ordfeminine", "Lslash", "Oslash", "OE",
    "ordmasculine", "ae", "dotlessi", "lslash", "oslash", "oe", "germandbls", "onesuperior", "logicalnot", "mu",
    "trademark", "Eth", "onehalf", "plusminus", "Thorn", "onequarter", "divide", "brokenbar", "degree", "thorn",
    "threequarters", "twosuperior", "registered", "minus", "eth", "multiply", "threesuperior", "copyright",
    "Aacute", "Acircumflex", "Adieresis", "Agrave", "Aring", "Atilde", "Ccedilla", "Eacute", "Ecircumflex",
    "Edieresis", "Egrave", "Iacute", "Icircumflex", "Idieresis", "Igrave", "Ntilde", "Oacute", "Ocircumflex",
    "Odieresis", "Ograve", "Otilde", "Scaron", "Uacute", "Ucircumflex", "Udieresis", "Ugrave", "Yacute",
    "Ydieresis", "Zcaron", "aacute", "acircumflex", "adieresis", "agrave", "aring", "atilde", "ccedilla", "eacute",
    "ecircumflex", "edieresis", "egrave", "iacute", "icircumflex", "idieresis", "igrave", "ntilde", "oacute",
    "ocircumflex", "odieresis", "ograve", "otilde", "scaron", "uacute", "ucircumflex", "udieresis", "ugrave",
    "yacute", "ydieresis", "zcaron",
};
#define CFF_NSTD 391

struct cff {
    const uint8_t *d;
    size_t len;
    int nglyphs;
    bool cid;
    uint16_t *sid;           /* per glyph: SID (or CID for CID-keyed fonts) */
    const uint8_t *strings;  /* String INDEX */
    uint8_t enc[256];        /* built-in encoding: code -> glyph (0 = none) */
    bool has_enc;
};

static size_t idx_size(const uint8_t *p, size_t avail, int *count, const uint8_t **data_start, int *offsize)
{
    if (avail < 2) return 0;
    int c = p[0] << 8 | p[1];
    *count = c;
    if (!c) { *data_start = p + 2; return 2; }
    if (avail < 3) return 0;
    int os = p[2];
    *offsize = os;
    if (os < 1 || os > 4 || 3 + (size_t)(c + 1) * (size_t)os > avail) return 0;
    const uint8_t *offs = p + 3;
    uint32_t last = 0;
    for (int k = 0; k < os; k++) last = last << 8 | offs[c * os + k];
    *data_start = p + 3 + (size_t)(c + 1) * (size_t)os - 1;
    size_t total = 3 + (size_t)(c + 1) * (size_t)os + last - 1;
    return total <= avail ? total : 0;
}

static bool idx_item(const uint8_t *p, int i, const uint8_t **s, size_t *n)
{
    int c = p[0] << 8 | p[1];
    if (i >= c) return false;
    int os = p[2];
    const uint8_t *offs = p + 3;
    uint32_t a = 0, b = 0;
    for (int k = 0; k < os; k++) { a = a << 8 | offs[i * os + k]; b = b << 8 | offs[(i + 1) * os + k]; }
    *s = p + 3 + (size_t)(c + 1) * (size_t)os - 1 + a;
    *n = b - a;
    return true;
}

/* Top DICT: read integer operands of the operators we need. */
static void top_dict(const uint8_t *p, size_t n, long *charset, long *encoding, long *charstrings, bool *cid)
{
    long ops[48];
    int no = 0;
    for (size_t i = 0; i < n;) {
        int b = p[i];
        if (b >= 32 && b <= 246) { if (no < 48) ops[no++] = b - 139; i++; }
        else if (b >= 247 && b <= 250 && i + 1 < n) { if (no < 48) ops[no++] = (b - 247) * 256 + p[i + 1] + 108; i += 2; }
        else if (b >= 251 && b <= 254 && i + 1 < n) { if (no < 48) ops[no++] = -(b - 251) * 256 - p[i + 1] - 108; i += 2; }
        else if (b == 28 && i + 2 < n) { if (no < 48) ops[no++] = (int16_t)(p[i + 1] << 8 | p[i + 2]); i += 3; }
        else if (b == 29 && i + 4 < n) { if (no < 48) ops[no++] = (int32_t)((uint32_t)p[i + 1] << 24 | p[i + 2] << 16 | p[i + 3] << 8 | p[i + 4]); i += 5; }
        else if (b == 30) { i++; while (i < n) { uint8_t q = p[i++]; if ((q & 0xF) == 0xF || (q >> 4) == 0xF) break; } if (no < 48) ops[no++] = 0; }
        else {
            int op = b;
            if (b == 12 && i + 1 < n) { op = 1200 + p[i + 1]; i += 2; } else i++;
            if (op == 15 && no) *charset = ops[no - 1];
            else if (op == 16 && no) *encoding = ops[no - 1];
            else if (op == 17 && no) *charstrings = ops[no - 1];
            else if (op == 1230) *cid = true;
            no = 0;
        }
    }
}

static bool cff_parse(const uint8_t *d, size_t len, struct cff *c)
{
    memset(c, 0, sizeof(*c));
    c->d = d; c->len = len;
    if (len < 4) return false;
    size_t pos = d[2];
    int cnt, os;
    const uint8_t *ds;
    size_t sz = idx_size(d + pos, len - pos, &cnt, &ds, &os);            /* Name INDEX */
    if (!sz) return false;
    pos += sz;
    const uint8_t *top = d + pos;
    sz = idx_size(d + pos, len - pos, &cnt, &ds, &os);                    /* Top DICT INDEX */
    if (!sz || cnt < 1) return false;
    pos += sz;
    c->strings = d + pos;
    sz = idx_size(d + pos, len - pos, &cnt, &ds, &os);                    /* String INDEX */
    if (!sz) c->strings = NULL;
    const uint8_t *tp;
    size_t tn;
    if (!idx_item(top, 0, &tp, &tn)) return false;
    long charset = 0, encoding = 0, charstrings = 0;
    top_dict(tp, tn, &charset, &encoding, &charstrings, &c->cid);
    if (charstrings <= 0 || (size_t)charstrings + 2 > len) return false;
    c->nglyphs = d[charstrings] << 8 | d[charstrings + 1];
    if (c->nglyphs <= 0) return false;
    c->sid = calloc((size_t)c->nglyphs, sizeof(uint16_t));
    if (!c->sid) return false;
    /* charset */
    if (charset == 0) {                          /* ISOAdobe: gid i -> sid i */
        for (int g = 0; g < c->nglyphs; g++) c->sid[g] = (uint16_t)(g < 229 ? g : 0);
    } else if (charset > 2 && (size_t)charset < len) {
        const uint8_t *p = d + charset, *end = d + len;
        int fmt = *p++;
        int g = 1;
        if (fmt == 0) {
            while (g < c->nglyphs && p + 1 < end) { c->sid[g++] = (uint16_t)(p[0] << 8 | p[1]); p += 2; }
        } else if (fmt == 1 || fmt == 2) {
            while (g < c->nglyphs && p + 2 + fmt <= end) {
                int first = p[0] << 8 | p[1];
                int left = fmt == 1 ? p[2] : (p[2] << 8 | p[3]);
                p += 2 + fmt;
                for (int k = 0; k <= left && g < c->nglyphs; k++) c->sid[g++] = (uint16_t)(first + k);
            }
        }
    }
    /* encoding (simple fonts) */
    if (!c->cid && encoding > 1 && (size_t)encoding < len) {
        const uint8_t *p = d + encoding, *end = d + len;
        int fmt = *p++ & 0x7F;
        if (fmt == 0 && p < end) {
            int n = *p++;
            for (int k = 0; k < n && p < end; k++) c->enc[*p++] = (uint8_t)(k + 1);
            c->has_enc = true;
        } else if (fmt == 1 && p < end) {
            int n = *p++, g = 1;
            for (int k = 0; k < n && p + 1 < end; k++) {
                int first = p[0], left = p[1];
                p += 2;
                for (int j = 0; j <= left && first + j < 256; j++) c->enc[first + j] = (uint8_t)(g++ < 256 ? g - 1 : 0);
            }
            c->has_enc = true;
        }
    }
    return true;
}

static const char *cff_name(struct cff *c, int gid, char *buf, size_t n)
{
    if (gid < 0 || gid >= c->nglyphs) return NULL;
    int sid = c->sid[gid];
    if (sid < CFF_NSTD) return sid < (int)(sizeof(cff_std) / sizeof(cff_std[0])) ? cff_std[sid] : NULL;
    const uint8_t *s;
    size_t l;
    if (!c->strings || !idx_item(c->strings, sid - CFF_NSTD, &s, &l)) return NULL;
    if (l >= n) l = n - 1;
    memcpy(buf, s, l);
    buf[l] = 0;
    return buf;
}

static int cff_gid_by_name(struct cff *c, const char *name)
{
    char buf[64];
    for (int g = 0; g < c->nglyphs; g++) {
        const char *n = cff_name(c, g, buf, sizeof(buf));
        if (n && !strcmp(n, name)) return g;
    }
    return -1;
}

static void w16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* Minimal OpenType wrapper around a bare CFF table. */
static uint8_t *wrap_cff(const uint8_t *cff, size_t len, int nglyphs, size_t *outlen)
{
    static const char *const tags[] = { "CFF ", "cmap", "head", "hhea", "hmtx", "maxp" };
    uint8_t cmap[32] = { 0 }, head[54] = { 0 }, hhea[36] = { 0 }, hmtx[4] = { 0 }, maxp[6] = { 0 };
    /* cmap: one (3,1) format 4 subtable with only the 0xFFFF segment */
    w16(cmap + 0, 0); w16(cmap + 2, 1); w16(cmap + 4, 3); w16(cmap + 6, 1); w32(cmap + 8, 12);
    uint8_t *f4 = cmap + 12;
    w16(f4 + 0, 4); w16(f4 + 2, 20); w16(f4 + 6, 2); w16(f4 + 8, 2); w16(f4 + 14, 0xFFFF);
    w16(f4 + 16, 0); w16(f4 + 18, 0xFFFF);
    /* head */
    w32(head + 0, 0x00010000); w32(head + 12, 0x5F0F3CF5); w16(head + 18, 1000); w16(head + 50, 0);
    /* hhea */
    w32(hhea + 0, 0x00010000); w16(hhea + 4, 800); w16(hhea + 6, (unsigned)(uint16_t)-200); w16(hhea + 34, 1);
    w16(hmtx + 0, 500);
    w32(maxp + 0, 0x00005000); w16(maxp + 4, (unsigned)nglyphs);
    const uint8_t *tdata[6] = { cff, cmap, head, hhea, hmtx, maxp };
    size_t tlen[6] = { len, 32, 54, 36, 4, 6 };
    size_t off = 12 + 16 * 6, total = off;
    for (int i = 0; i < 6; i++) total += (tlen[i] + 3) & ~(size_t)3;
    uint8_t *f = calloc(1, total);
    if (!f) return NULL;
    w32(f, 0x4F54544F);                         /* 'OTTO' */
    w16(f + 4, 6); w16(f + 6, 64); w16(f + 8, 2); w16(f + 10, 32);
    for (int i = 0; i < 6; i++) {
        uint8_t *rec = f + 12 + 16 * i;
        memcpy(rec, tags[i], 4);
        w32(rec + 8, (uint32_t)off);
        w32(rec + 12, (uint32_t)tlen[i]);
        memcpy(f + off, tdata[i], tlen[i]);
        off += (tlen[i] + 3) & ~(size_t)3;
    }
    *outlen = total;
    return f;
}

/* TrueType subsets with only symbol / Mac cmaps: relabel the first cmap record
 * as (3,1) so stb_truetype accepts the font. */
static void fix_cmap(uint8_t *d, size_t len)
{
    if (len < 12) return;
    int n = d[4] << 8 | d[5];
    for (int i = 0; i < n && 12 + 16 * (size_t)(i + 1) <= len; i++) {
        uint8_t *t = d + 12 + 16 * i;
        if (memcmp(t, "cmap", 4)) continue;
        uint32_t off = (uint32_t)t[8] << 24 | t[9] << 16 | t[10] << 8 | t[11];
        if (off + 4 > len) return;
        uint8_t *c = d + off;
        int nsub = c[2] << 8 | c[3];
        for (int k = 0; k < nsub && off + 4 + 8 * (size_t)(k + 1) <= len; k++) {
            uint8_t *r = c + 4 + 8 * k;
            int pid = r[0] << 8 | r[1], eid = r[2] << 8 | r[3];
            if ((pid == 3 && (eid == 1 || eid == 10)) || pid == 0) return;      /* has Unicode: fine */
        }
        if (nsub > 0 && off + 12 <= len) { w16(c + 4, 3); w16(c + 6, 1); }
        return;
    }
}

/* ------------------------------------------------------------ substitutes */

static struct tface *substitute(const char *base, bool *mono)
{
    char lower[96];
    size_t i = 0;
    for (; base && base[i] && i < sizeof(lower) - 1; i++) lower[i] = (char)tolower((unsigned char)base[i]);
    lower[i] = 0;
    bool bold = strstr(lower, "bold") || strstr(lower, "black") || strstr(lower, "heavy") || strstr(lower, "semibold");
    bool italic = strstr(lower, "italic") || strstr(lower, "oblique");
    const char *fam = "Serif";
    if (strstr(lower, "courier") || strstr(lower, "mono") || strstr(lower, "consol")) fam = "Mono";
    else if (strstr(lower, "helvetica") || strstr(lower, "arial") || strstr(lower, "sans") || strstr(lower, "verdana")
             || strstr(lower, "calibri") || strstr(lower, "tahoma") || strstr(lower, "frutiger") || strstr(lower, "univers")
             || strstr(lower, "gill") || strstr(lower, "futura") || strstr(lower, "myriad"))
        fam = "Sans";
    *mono = !strcmp(fam, "Mono");
    const char *style = bold && italic ? "BoldItalic" : bold ? "Bold" : italic ? "Italic" : "Regular";
    if (*mono && italic) style = bold ? "Bold" : "Regular";
    char path[96];
    ksnprintf(path, sizeof(path), "/usr/share/fonts/Liberation%s-%s.ttf", fam, style);
    struct tface *f = ttf_face_load(path, NULL, 0);
    if (!f) f = ttf_face_load("/usr/share/fonts/LiberationSerif-Regular.ttf", NULL, 0);
    if (!f) f = ttf_face_load("/usr/share/fonts/NotoSerif-Regular.ttf", NULL, 0);
    return f;
}

/* ------------------------------------------------------------ ToUnicode */

static uint32_t hexnum(const pobj *s)
{
    uint32_t v = 0;
    for (int i = 0; i < s->u.str.len && i < 4; i++) v = v << 8 | (uint8_t)s->u.str.s[i];
    return v;
}

static uint32_t utf16_first(const pobj *s)
{
    if (s->u.str.len < 2) return s->u.str.len ? (uint8_t)s->u.str.s[0] : 0;
    uint32_t c = (uint32_t)((uint8_t)s->u.str.s[0] << 8 | (uint8_t)s->u.str.s[1]);
    if (c >= 0xD800 && c < 0xDC00 && s->u.str.len >= 4) {
        uint32_t c2 = (uint32_t)((uint8_t)s->u.str.s[2] << 8 | (uint8_t)s->u.str.s[3]);
        c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
    }
    return c;
}

static void add_tou(struct pdf_font *f, uint32_t c0, uint32_t c1, uint32_t u)
{
    if (c1 < c0 || c1 - c0 > 65535) return;
    void *n = realloc(f->tou, sizeof(*f->tou) * (size_t)(f->ntou + 1));
    if (!n) return;
    f->tou = n;
    f->tou[f->ntou].c0 = c0; f->tou[f->ntou].c1 = c1; f->tou[f->ntou].u = u;
    f->ntou++;
}

static void parse_tounicode(struct pdf *pdf, struct pdf_font *f, pobj *stm)
{
    size_t len;
    uint8_t *d = pdf_stream(pdf, stm, &len, NULL);
    if (!d) return;
    struct arena *a = arena_new();
    struct lex L = { d, d + len, pdf, a };
    pobj *prev[3] = { 0 };
    int mode = 0;                                  /* 1 bfchar, 2 bfrange */
    for (;;) {
        pobj *t = pdf_parse_obj(&L);
        if (!t) break;
        if (t->type == P_KEYWORD) {
            if (!strcmp(t->u.str.s, "beginbfchar")) mode = 1;
            else if (!strcmp(t->u.str.s, "beginbfrange")) mode = 2;
            else if (!strncmp(t->u.str.s, "end", 3)) mode = 0;
            prev[0] = prev[1] = prev[2] = NULL;
            continue;
        }
        if (mode == 1) {
            if (!prev[0]) { prev[0] = t; continue; }
            if (prev[0]->type == P_STRING && t->type == P_STRING) {
                uint32_t c = hexnum(prev[0]);
                add_tou(f, c, c, utf16_first(t));
            }
            prev[0] = NULL;
        } else if (mode == 2) {
            if (!prev[0]) { prev[0] = t; continue; }
            if (!prev[1]) { prev[1] = t; continue; }
            if (prev[0]->type == P_STRING && prev[1]->type == P_STRING) {
                uint32_t c0 = hexnum(prev[0]), c1 = hexnum(prev[1]);
                if (t->type == P_STRING) add_tou(f, c0, c1, utf16_first(t));
                else if (t->type == P_ARRAY)
                    for (int k = 0; k < t->u.arr.n && c0 + (uint32_t)k <= c1; k++)
                        if (t->u.arr.v[k]->type == P_STRING) add_tou(f, c0 + (uint32_t)k, c0 + (uint32_t)k, utf16_first(t->u.arr.v[k]));
            }
            prev[0] = prev[1] = NULL;
        }
    }
    arena_free(a);
    free(d);
}

uint32_t pdf_font_unicode(struct pdf_font *f, uint32_t code)
{
    for (int i = f->ntou - 1; i >= 0; i--)
        if (code >= f->tou[i].c0 && code <= f->tou[i].c1) return f->tou[i].u + (code - f->tou[i].c0);
    if (!f->cid && code < 256) return f->uni[code];
    return 0;
}

/* ------------------------------------------------------------ loading */

static uint8_t *font_file(struct pdf *pdf, pobj *desc, const char **kind, size_t *len)
{
    pobj *ff;
    if ((ff = pdf_get(pdf, desc, "FontFile2"))) { *kind = "truetype"; return pdf_stream(pdf, ff, len, NULL); }
    if ((ff = pdf_get(pdf, desc, "FontFile3"))) {
        pobj *st = pdf_get(pdf, ff, "Subtype");
        *kind = pdf_is_name(st, "OpenType") ? "opentype" : "cff";
        return pdf_stream(pdf, ff, len, NULL);
    }
    if ((ff = pdf_get(pdf, desc, "FontFile"))) { *kind = "type1"; return NULL; }
    *kind = "none";
    return NULL;
}

static struct tface *face_from(uint8_t *data, size_t len, const char *kind, const char *name, struct cff *cff)
{
    if (!data) return NULL;
    if (!strcmp(kind, "cff")) {
        if (!cff_parse(data, len, cff)) { free(data); return NULL; }
        size_t wl;
        uint8_t *w = wrap_cff(data, len, cff->nglyphs, &wl);
        /* cff->d points into data, which the wrapped copy replaces: re-point it */
        if (!w) { free(data); free(cff->sid); cff->sid = NULL; return NULL; }
        size_t cff_off = 12 + 16 * 6;
        cff->d = w + cff_off;
        cff->strings = cff->strings ? w + cff_off + (cff->strings - data) : NULL;
        free(data);
        struct tface *f = ttf_face_from_memory(w, wl, 0, name, NULL, 0);
        if (!f) { free(w); free(cff->sid); cff->sid = NULL; }
        return f;
    }
    if (!strcmp(kind, "truetype")) fix_cmap(data, len);
    struct tface *f = ttf_face_from_memory(data, len, 0, name, NULL, 0);
    if (!f) free(data);
    return f;
}

static void read_encoding(struct pdf *pdf, pobj *enc, uint32_t uni[256], const char *names[256], struct arena *a)
{
    (void)a;
    enc = pdf_resolve(pdf, enc);
    pobj *base = enc && enc->type == P_DICT ? pdf_get(pdf, enc, "BaseEncoding") : enc;
    for (int c = 0; c < 256; c++) {
        if (pdf_is_name(base, "MacRomanEncoding")) uni[c] = mac_roman(c);
        else if (pdf_is_name(base, "StandardEncoding")) uni[c] = standard(c);
        else if (pdf_is_name(base, "WinAnsiEncoding") || !base || base->type != P_NAME) uni[c] = win_ansi(c);
        else uni[c] = win_ansi(c);
    }
    if (enc && enc->type == P_DICT) {
        pobj *diff = pdf_get(pdf, enc, "Differences");
        if (diff && diff->type == P_ARRAY) {
            int code = 0;
            for (int i = 0; i < diff->u.arr.n; i++) {
                pobj *v = pdf_resolve(pdf, diff->u.arr.v[i]);
                if (v->type == P_INT) code = (int)v->u.i;
                else if (v->type == P_NAME && code >= 0 && code < 256) {
                    names[code] = v->u.str.s;
                    uni[code] = glyph_unicode(v->u.str.s);
                    code++;
                }
            }
        }
    }
}

static void load_cid_widths(struct pdf *pdf, struct pdf_font *f, pobj *cidfont)
{
    f->dw = (float)pdf_num(pdf_get(pdf, cidfont, "DW"), 1000);
    pobj *w = pdf_get(pdf, cidfont, "W");
    if (!w || w->type != P_ARRAY) return;
    for (int i = 0; i < w->u.arr.n;) {
        pobj *a = pdf_resolve(pdf, w->u.arr.v[i]);
        pobj *b = i + 1 < w->u.arr.n ? pdf_resolve(pdf, w->u.arr.v[i + 1]) : NULL;
        if (!a || !b) break;
        if (b->type == P_ARRAY) {
            int c0 = (int)pdf_int(a, 0);
            for (int k = 0; k < b->u.arr.n; k++) {
                void *n = realloc(f->cidw, sizeof(*f->cidw) * (size_t)(f->ncidw + 1));
                if (!n) return;
                f->cidw = n;
                f->cidw[f->ncidw].c0 = f->cidw[f->ncidw].c1 = c0 + k;
                f->cidw[f->ncidw].w = (float)pdf_num(pdf_resolve(pdf, b->u.arr.v[k]), f->dw);
                f->ncidw++;
            }
            i += 2;
        } else {
            pobj *c = i + 2 < w->u.arr.n ? pdf_resolve(pdf, w->u.arr.v[i + 2]) : NULL;
            if (!c) break;
            void *n = realloc(f->cidw, sizeof(*f->cidw) * (size_t)(f->ncidw + 1));
            if (!n) return;
            f->cidw = n;
            f->cidw[f->ncidw].c0 = (int)pdf_int(a, 0);
            f->cidw[f->ncidw].c1 = (int)pdf_int(b, 0);
            f->cidw[f->ncidw].w = (float)pdf_num(c, f->dw);
            f->ncidw++;
            i += 3;
        }
    }
}

struct pdf_font *pdf_font_load(struct pdf *pdf, pobj *fd)
{
    fd = pdf_resolve(pdf, fd);
    if (!fd || fd->type != P_DICT) return NULL;
    for (int i = 0; i < pdf->nfonts; i++) if (pdf->fonts[i].dict == fd) return pdf->fonts[i].font;
    struct pdf_font *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->dict = fd;
    pobj *sub = pdf_get(pdf, fd, "Subtype");
    pobj *basefont = pdf_get(pdf, fd, "BaseFont");
    const char *base = basefont && basefont->type == P_NAME ? basefont->u.str.s : "";
    if (strlen(base) > 7 && base[6] == '+') base += 7;              /* subset tag */
    struct cff cff = { 0 };

    if (pdf_is_name(sub, "Type0")) {
        f->cid = true;
        pobj *desc_arr = pdf_get(pdf, fd, "DescendantFonts");
        pobj *cidfont = desc_arr && desc_arr->type == P_ARRAY && desc_arr->u.arr.n ? pdf_resolve(pdf, desc_arr->u.arr.v[0]) : NULL;
        pobj *desc = cidfont ? pdf_get(pdf, cidfont, "FontDescriptor") : NULL;
        if (cidfont) load_cid_widths(pdf, f, cidfont);
        else f->dw = 1000;
        const char *kind;
        size_t len;
        uint8_t *data = desc ? font_file(pdf, desc, &kind, &len) : NULL;
        f->face = face_from(data, len, data ? kind : "none", base, &cff);
        if (f->face && cff.sid && cff.cid) {
            /* CID -> GID through the charset */
            int maxcid = 0;
            for (int g = 0; g < cff.nglyphs; g++) if (cff.sid[g] > maxcid) maxcid = cff.sid[g];
            f->cid2gid = calloc((size_t)maxcid + 1, sizeof(uint16_t));
            if (f->cid2gid) {
                f->ncid2gid = maxcid + 1;
                for (int g = 0; g < cff.nglyphs; g++) f->cid2gid[cff.sid[g]] = (uint16_t)g;
            }
        } else if (f->face && cidfont) {
            pobj *map = pdf_get(pdf, cidfont, "CIDToGIDMap");
            if (map && map->type == P_STREAM) {
                size_t ml;
                uint8_t *md = pdf_stream(pdf, map, &ml, NULL);
                if (md) {
                    f->ncid2gid = (int)(ml / 2);
                    f->cid2gid = malloc(sizeof(uint16_t) * (size_t)(f->ncid2gid ? f->ncid2gid : 1));
                    if (f->cid2gid) for (int k = 0; k < f->ncid2gid; k++) f->cid2gid[k] = (uint16_t)(md[2 * k] << 8 | md[2 * k + 1]);
                    free(md);
                }
            }
        }
        if (!f->face) { bool mono; f->face = substitute(base, &mono); f->substitute = true; }
    } else if (pdf_is_name(sub, "Type3")) {
        f->type3 = true;
        f->t3_procs = pdf_get(pdf, fd, "CharProcs");
        f->t3_res = pdf_get(pdf, fd, "Resources");
        pobj *m = pdf_get(pdf, fd, "FontMatrix");
        float dm[6] = { 0.001f, 0, 0, 0.001f, 0, 0 };
        for (int k = 0; k < 6; k++) f->t3_matrix[k] = m && m->type == P_ARRAY && k < m->u.arr.n ? (float)pdf_num(pdf_resolve(pdf, m->u.arr.v[k]), dm[k]) : dm[k];
    } else {
        pobj *desc = pdf_get(pdf, fd, "FontDescriptor");
        long flags = pdf_int(pdf_get(pdf, desc, "Flags"), 0);
        f->symbolic = (flags & 4) && !(flags & 32);
        const char *kind = "none";
        size_t len = 0;
        uint8_t *data = desc ? font_file(pdf, desc, &kind, &len) : NULL;
        f->face = face_from(data, len, kind, base, &cff);
        if (!f->face) {
            bool mono;
            if (strstr(base, "Symbol") || strstr(base, "Dingbats")) f->face = NULL;
            else { f->face = substitute(base, &mono); f->substitute = true; }
        }
    }

    /* simple fonts: widths, encoding, glyphs */
    if (!f->cid) {
        long first = pdf_int(pdf_get(pdf, fd, "FirstChar"), 0);
        pobj *w = pdf_get(pdf, fd, "Widths");
        pobj *desc = pdf_get(pdf, fd, "FontDescriptor");
        float missing = (float)pdf_num(pdf_get(pdf, desc, "MissingWidth"), 0);
        for (int c = 0; c < 256; c++) f->widths[c] = -1;
        if (w && w->type == P_ARRAY)
            for (int k = 0; k < w->u.arr.n && first + k < 256; k++)
                if (first + k >= 0) f->widths[first + k] = (float)pdf_num(pdf_resolve(pdf, w->u.arr.v[k]), missing);
        if (f->type3 && w && w->type == P_ARRAY) {
            /* Type 3 widths are in glyph space: convert with the font matrix */
            for (int c = 0; c < 256; c++) if (f->widths[c] >= 0) f->widths[c] *= f->t3_matrix[0] * 1000;
        }
        const char *names[256] = { 0 };
        pobj *enc = pdf_get(pdf, fd, "Encoding");
        read_encoding(pdf, enc, f->uni, names, NULL);
        if (f->symbolic && !enc) for (int c = 0; c < 256; c++) f->uni[c] = (uint32_t)c;
        if (f->type3) {
            for (int c = 0; c < 256; c++) f->gid[c] = names[c] ? (uint16_t)c : 0;
            /* store names in uni[] is not possible; keep the Differences names via the encoding again at draw time */
        } else if (f->face) {
            for (int c = 0; c < 256; c++) {
                int g = 0;
                if (cff.sid) {
                    const char *n = names[c];
                    if (n) g = cff_gid_by_name(&cff, n);
                    else if (cff.has_enc && (!enc || f->symbolic)) g = cff.enc[c];
                    if (g <= 0 && f->uni[c]) {
                        /* by standard name of the Unicode value */
                        for (unsigned k = 0; k < sizeof(agl) / sizeof(agl[0]) && g <= 0; k++)
                            if (agl[k].u == f->uni[c]) g = cff_gid_by_name(&cff, agl[k].n);
                        if (g <= 0 && f->uni[c] < 128 && isalnum((int)f->uni[c])) {
                            char nm[2] = { (char)f->uni[c], 0 };
                            g = cff_gid_by_name(&cff, nm);
                        }
                    }
                    if (g < 0) g = 0;
                } else {
                    if (!f->substitute && f->symbolic) {
                        g = ttf_face_glyph_index(f->face, (uint32_t)c);
                        if (!g) g = ttf_face_glyph_index(f->face, 0xF000u | (uint32_t)c);
                        if (!g && f->uni[c]) g = ttf_face_glyph_index(f->face, f->uni[c]);
                    } else {
                        if (f->uni[c]) g = ttf_face_glyph_index(f->face, f->uni[c]);
                        if (!g && !f->substitute) {
                            g = ttf_face_glyph_index(f->face, (uint32_t)c);
                            if (!g) g = ttf_face_glyph_index(f->face, 0xF000u | (uint32_t)c);
                        }
                    }
                }
                f->gid[c] = (uint16_t)g;
            }
            /* missing widths: from the face */
            int upem = ttf_face_units_per_em(f->face);
            for (int c = 0; c < 256; c++)
                if (f->widths[c] < 0) f->widths[c] = f->gid[c] ? ttf_face_glyph_advance(f->face, f->gid[c]) * 1000.0f / (float)upem : missing;
        }
        for (int c = 0; c < 256; c++) if (f->widths[c] < 0) f->widths[c] = missing ? missing : 500;
    }
    free(cff.sid);
    pobj *tu = pdf_get(pdf, fd, "ToUnicode");
    if (tu && tu->type == P_STREAM) parse_tounicode(pdf, f, tu);
    /* substitutes for CID fonts draw by Unicode */
    struct font_cache *nc = realloc(pdf->fonts, sizeof(*nc) * (size_t)(pdf->nfonts + 1));
    if (nc) {
        pdf->fonts = nc;
        pdf->fonts[pdf->nfonts].dict = fd;
        pdf->fonts[pdf->nfonts].font = f;
        pdf->nfonts++;
    }
    return f;
}

void pdf_font_free(struct pdf_font *f)
{
    if (!f) return;
    ttf_face_unref(f->face);
    free(f->cidw); free(f->cid2gid); free(f->tou);
    free(f);
}

int pdf_font_next(struct pdf_font *f, const uint8_t *s, int n, uint32_t *code)
{
    if (f->cid && n >= 2) { *code = (uint32_t)(s[0] << 8 | s[1]); return 2; }
    *code = s[0];
    return 1;
}

float pdf_font_width(struct pdf_font *f, uint32_t code)
{
    if (!f->cid) return code < 256 ? f->widths[code] : 500;
    for (int i = 0; i < f->ncidw; i++) if ((int)code >= f->cidw[i].c0 && (int)code <= f->cidw[i].c1) return f->cidw[i].w;
    return f->dw;
}

int pdf_font_glyph(struct pdf_font *f, uint32_t code)
{
    if (!f->face) return -1;
    if (!f->cid) return code < 256 ? f->gid[code] : -1;
    if (f->substitute) {
        uint32_t u = pdf_font_unicode(f, code);
        return u ? ttf_face_glyph_index(f->face, u) : -1;
    }
    if (f->cid2gid) return (int)code < f->ncid2gid ? f->cid2gid[code] : -1;
    return (int)code;                                    /* Identity */
}
