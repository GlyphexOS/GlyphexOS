/*
 * GlyphexOS - ZIP reader: central directory index + per-entry extraction
 * (method 0 stored, method 8 deflate via stb_image's inflater).
 */
#define LOG_TAG "zip"
#include <glyphex/zip.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int stbi_zlib_decode_noheader_buffer(char *obuffer, int olen, const char *ibuffer, int ilen);

#define MAX_ENTRIES   8192
#define MAX_ENTRY     (64u * 1024 * 1024)

struct zip_entry {
    char    *name;
    uint32_t csize, usize, local_off;
    uint16_t method;
};

struct zip {
    int fd;
    int count;
    struct zip_entry *e;
    char path[128];
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int pread_all(int fd, void *buf, size_t n, off_t off)
{
    if (lseek(fd, off, SEEK_SET) != off) return -1;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

#define FAIL(...) do { if (err) ksnprintf(err, errlen, __VA_ARGS__); goto fail; } while (0)

struct zip *zip_open(const char *path, char *err, size_t errlen)
{
    struct zip *z = calloc(1, sizeof(*z));
    uint8_t *cd = NULL;
    if (!z) return NULL;
    z->fd = open(path, O_RDONLY);
    if (z->fd < 0) FAIL("cannot open");
    strncpy(z->path, path, sizeof(z->path) - 1);
    off_t size = lseek(z->fd, 0, SEEK_END);
    if (size < 22) FAIL("not a ZIP file (too small)");
    /* End of central directory: last 22..(22+65535) bytes. */
    size_t tail = (size_t)(size < (off_t)65557 ? size : (off_t)65557);
    uint8_t *t = malloc(tail);
    if (!t || pread_all(z->fd, t, tail, size - (off_t)tail) < 0) { free(t); FAIL("read error"); }
    long eocd = -1;
    for (long i = (long)tail - 22; i >= 0; i--)
        if (le32(t + i) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) { free(t); FAIL("not a ZIP file (no end record)"); }
    uint32_t n = le16(t + eocd + 10), cd_size = le32(t + eocd + 12), cd_off = le32(t + eocd + 16);
    free(t);
    if (n > MAX_ENTRIES || (off_t)cd_off + (off_t)cd_size > size) FAIL("bad central directory");
    cd = malloc(cd_size ? cd_size : 1);
    if (!cd || pread_all(z->fd, cd, cd_size, cd_off) < 0) FAIL("cannot read central directory");
    z->e = calloc(n ? n : 1, sizeof(*z->e));
    if (!z->e) FAIL("out of memory");
    uint32_t p = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (p + 46 > cd_size || le32(cd + p) != 0x02014b50) FAIL("corrupt central directory");
        uint16_t flags = le16(cd + p + 8);
        struct zip_entry *e = &z->e[z->count];
        e->method = le16(cd + p + 10);
        e->csize = le32(cd + p + 20);
        e->usize = le32(cd + p + 24);
        uint16_t nlen = le16(cd + p + 28), xlen = le16(cd + p + 30), clen = le16(cd + p + 32);
        e->local_off = le32(cd + p + 42);
        if (p + 46 + nlen > cd_size) FAIL("corrupt central directory");
        e->name = malloc(nlen + 1u);
        if (!e->name) FAIL("out of memory");
        memcpy(e->name, cd + p + 46, nlen);
        e->name[nlen] = '\0';
        p += 46u + nlen + xlen + clen;
        if (flags & 1) { free(e->name); continue; }          /* encrypted: skip */
        z->count++;
    }
    free(cd);
    return z;
fail:
    free(cd);
    zip_close(z);
    return NULL;
}

void zip_close(struct zip *z)
{
    if (!z) return;
    if (z->fd >= 0) close(z->fd);
    for (int i = 0; i < z->count; i++) free(z->e[i].name);
    free(z->e);
    free(z);
}

int zip_count(const struct zip *z) { return z ? z->count : 0; }
const char *zip_name(const struct zip *z, int i) { return (z && i >= 0 && i < z->count) ? z->e[i].name : NULL; }
uint32_t zip_size(const struct zip *z, int i) { return (z && i >= 0 && i < z->count) ? z->e[i].usize : 0; }

int zip_find(const struct zip *z, const char *name)
{
    if (!z || !name) return -1;
    while (*name == '/') name++;
    for (int i = 0; i < z->count; i++)
        if (!strcmp(z->e[i].name, name)) return i;
    return -1;
}

void *zip_read(struct zip *z, int i, size_t *len)
{
    if (!z || i < 0 || i >= z->count) return NULL;
    struct zip_entry *e = &z->e[i];
    if (e->usize > MAX_ENTRY || e->csize > MAX_ENTRY) {
        LOGW("%s: %s too large (%lu bytes)", z->path, e->name, (unsigned long)e->usize);
        return NULL;
    }
    uint8_t lh[30];
    if (pread_all(z->fd, lh, 30, e->local_off) < 0 || le32(lh) != 0x04034b50) {
        LOGW("%s: bad local header for %s", z->path, e->name);
        return NULL;
    }
    off_t data = (off_t)e->local_off + 30 + le16(lh + 26) + le16(lh + 28);
    char *out = malloc(e->usize + 1u);
    if (!out) return NULL;
    if (e->method == 0) {
        if (pread_all(z->fd, out, e->usize, data) < 0) { free(out); return NULL; }
    } else if (e->method == 8) {
        char *in = malloc(e->csize ? e->csize : 1);
        if (!in || pread_all(z->fd, in, e->csize, data) < 0) { free(in); free(out); return NULL; }
        int r = stbi_zlib_decode_noheader_buffer(out, (int)e->usize, in, (int)e->csize);
        free(in);
        if (r != (int)e->usize) {
            LOGW("%s: inflating %s failed (%d of %lu bytes)", z->path, e->name, r, (unsigned long)e->usize);
            free(out);
            return NULL;
        }
    } else {
        LOGW("%s: %s uses unsupported compression method %u", z->path, e->name, e->method);
        free(out);
        return NULL;
    }
    out[e->usize] = '\0';
    if (len) *len = e->usize;
    return out;
}

void *zip_read_name(struct zip *z, const char *name, size_t *len)
{
    return zip_read(z, zip_find(z, name), len);
}
