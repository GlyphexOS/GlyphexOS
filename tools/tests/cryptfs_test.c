/* Host test of the encrypted home file system (userspace/system/cryptfs.c)
 * over a POSIX stand-in for the card's ext2:
 *   1. gocryptfs's example volume (v1.3, password "test") read through it;
 *   2. a new volume: files of every interesting size, random writes checked
 *      against a model, truncation, renames, long names, directories,
 *      symlinks; then tools/glyphex-crypt.py decrypts the volume on its own
 *      (written to <out>/plain-expected for run_cryptfs_test.sh to compare).
 * Usage: cryptfs_test <gocryptfs v1.3 dir> <work dir> */
#include <glyphex/gcfs.h>
#include <glyphex/cryptfs.h>
#include <glyphex/vfs.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

int g_log_errors;
static int fails;
#define CHECK(c) do { if (c) { if (verbose) printf("ok: %s\n", #c); } else { printf("FAIL: %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
static int verbose = 1;

void gcfs_random(void *out, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, out, n) != (ssize_t)n) abort();
    close(fd);
}
int mbedtls_hardware_poll(void *d, unsigned char *o, size_t l, size_t *ol) { (void)d; gcfs_random(o, l); *ol = l; return 0; }

/* ------------------------------------------------------------ POSIX lower fs */

struct pf { int fd; };
static int p_open(struct mount *m, const char *path, int flags, mode_t mode, void **priv)
{
    (void)m;
    int fd = open(path, flags, mode);
    if (fd < 0) return -errno;
    struct pf *f = malloc(sizeof(*f)); f->fd = fd; *priv = f; return 0;
}
static int p_close(void *p) { close(((struct pf *)p)->fd); free(p); return 0; }
static ssize_t p_read(void *p, void *b, size_t l, off_t o) { ssize_t r = pread(((struct pf *)p)->fd, b, l, o); return r < 0 ? -errno : r; }
static ssize_t p_write(void *p, const void *b, size_t l, off_t o) { ssize_t r = pwrite(((struct pf *)p)->fd, b, l, o); return r < 0 ? -errno : r; }
static int p_fstat(void *p, struct stat *st) { return fstat(((struct pf *)p)->fd, st) < 0 ? -errno : 0; }
static int p_ftrunc(void *p, off_t l) { return ftruncate(((struct pf *)p)->fd, l) < 0 ? -errno : 0; }
static int p_fsync(void *p) { (void)p; return 0; }
static int p_stat(struct mount *m, const char *path, struct stat *st) { (void)m; return lstat(path, st) < 0 ? -errno : 0; }
static int p_unlink(struct mount *m, const char *path) { (void)m; return unlink(path) < 0 ? -errno : 0; }
static int p_mkdir(struct mount *m, const char *path, mode_t mo) { (void)m; return mkdir(path, mo) < 0 ? -errno : 0; }
static int p_rmdir(struct mount *m, const char *path) { (void)m; return rmdir(path) < 0 ? -errno : 0; }
static int p_rename(struct mount *m, const char *a, const char *b) { (void)m; return rename(a, b) < 0 ? -errno : 0; }
static int p_symlink(struct mount *m, const char *t, const char *p) { (void)m; return symlink(t, p) < 0 ? -errno : 0; }
static int p_readlink(struct mount *m, const char *p, char *b, size_t l) { (void)m; ssize_t r = readlink(p, b, l); return r < 0 ? -errno : (int)r; }
static int p_opendir(struct mount *m, const char *path, void **d) { (void)m; DIR *x = opendir(path); if (!x) return -errno; *d = x; return 0; }
static int p_readdir(void *d, struct vfs_dirent *de)
{
    struct dirent *e = readdir(d);
    if (!e) return 0;
    snprintf(de->name, sizeof(de->name), "%s", e->d_name);
    de->type = e->d_type;
    return 1;
}
static int p_closedir(void *d) { closedir(d); return 0; }
static const struct fs_ops posix_ops = {
    .name = "posix", .open = p_open, .close = p_close, .read = p_read, .write = p_write, .fstat = p_fstat,
    .ftruncate = p_ftrunc, .fsync = p_fsync, .stat = p_stat, .unlink = p_unlink, .mkdir = p_mkdir,
    .rmdir = p_rmdir, .rename = p_rename, .symlink = p_symlink, .readlink = p_readlink,
    .opendir = p_opendir, .readdir = p_readdir, .closedir = p_closedir,
};
static struct mount lower = { .used = true, .path = "/", .ops = &posix_ops };

static ssize_t rf(const char *p, void *b, size_t m) { int fd = open(p, O_RDONLY); if (fd < 0) return -1; ssize_t n = read(fd, b, m); close(fd); return n; }
static int wf(const char *p, const void *b, size_t l) { int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600); if (fd < 0) return -1; ssize_t n = write(fd, b, l); close(fd); return n == (ssize_t)l ? 0 : -1; }
static const struct gcfs_io io = { rf, wf };

/* ------------------------------------------------------------ helpers over cryptfs */

static struct mount cm = { .used = true, .path = "/x", .ops = &cryptfs_ops };

static int cwrite(const char *path, const void *b, size_t len, off_t off, int flags)
{
    void *f;
    int r = cryptfs_ops.open(&cm, path, flags, 0644, &f);
    if (r < 0) return r;
    ssize_t n = cryptfs_ops.write(f, b, len, off);
    cryptfs_ops.close(f);
    return n == (ssize_t)len ? 0 : -1;
}
static ssize_t cread(const char *path, void *b, size_t len, off_t off)
{
    void *f;
    int r = cryptfs_ops.open(&cm, path, O_RDONLY, 0, &f);
    if (r < 0) return r;
    ssize_t n = cryptfs_ops.read(f, b, len, off);
    cryptfs_ops.close(f);
    return n;
}
static int64_t csize(const char *path) { struct stat st; return cryptfs_ops.stat(&cm, path, &st) < 0 ? -1 : st.st_size; }
static int clist(const char *path, char names[][256], int max)
{
    void *d;
    if (cryptfs_ops.opendir(&cm, path, &d) < 0) return -1;
    struct vfs_dirent de;
    int n = 0;
    while (cryptfs_ops.readdir(d, &de) > 0 && n < max) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        snprintf(names[n++], 256, "%s", de.name);
    }
    cryptfs_ops.closedir(d);
    return n;
}
static bool has(char names[][256], int n, const char *x) { for (int i = 0; i < n; i++) if (!strcmp(names[i], x)) return true; return false; }

static void save_expected(const char *out, const char *rel, const uint8_t *b, size_t n)
{
    char p[1024];
    snprintf(p, sizeof(p), "%s/plain-expected/%s", out, rel);
    char *s = strrchr(p, '/'); *s = 0;
    char cmd[1200]; snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", p); if (system(cmd)) {}
    *s = '/';
    wf(p, b, n);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: cryptfs_test <v1.3 dir> <work dir>\n"); return 2; }
    const char *example = argv[1], *work = argv[2];
    char names[64][256];
    uint8_t mk[32];

    /* 1. the gocryptfs example */
    CHECK(gcfs_unlock(&io, example, "test", mk) == 0);
    cm.fs = cryptfs_new(&lower, example, mk);
    int n = clist("/", names, 64);
    CHECK(n == 4 && has(names, n, "status.txt") && has(names, n, "rel") && has(names, n, "abs"));
    char buf[256] = { 0 };
    CHECK(cread("/status.txt", buf, sizeof(buf), 0) == 10 && !strcmp(buf, "It works!\n"));
    CHECK(csize("/status.txt") == 10);
    char lt[64] = { 0 };
    CHECK(cryptfs_ops.readlink(&cm, "/abs", lt, sizeof(lt)) > 0 && !strcmp(lt, "/a/b/c/d"));
    bool longname = false;
    for (int i = 0; i < n; i++) if (strlen(names[i]) == 255) longname = true;
    CHECK(longname);
    cryptfs_ops.umount(&cm);

    /* 2. a new volume */
    char vol[600];
    snprintf(vol, sizeof(vol), "%s/home.crypt", work);
    mkdir(work, 0755);
    CHECK(mkdir(vol, 0700) == 0);
    CHECK(gcfs_create(&io, vol, "4821", 10, mk) == 0);
    cm.fs = cryptfs_new(&lower, vol, mk);
    srand(42);
    static const size_t sizes[] = { 0, 1, 15, 16, 4095, 4096, 4097, 8191, 8192, 8193, 70000, 300000 };
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        size_t sz = sizes[i];
        uint8_t *b = malloc(sz + 1);
        for (size_t k = 0; k < sz; k++) b[k] = (uint8_t)rand();
        char p[64]; snprintf(p, sizeof(p), "/size-%zu.bin", sz);
        CHECK(cwrite(p, b, sz, 0, O_WRONLY | O_CREAT | O_TRUNC) == 0);
        uint8_t *r = malloc(sz + 10);
        verbose = 0;
        CHECK(csize(p) == (int64_t)sz);
        CHECK(cread(p, r, sz + 10, 0) == (ssize_t)sz && !memcmp(r, b, sz));
        verbose = 1;
        save_expected(work, p + 1, b, sz);
        free(b); free(r);
    }
    printf("ok: 12 file sizes written and read back\n");
    /* random writes against a model */
    size_t msz = 0;
    uint8_t *model = calloc(1, 200000);
    void *f;
    CHECK(cryptfs_ops.open(&cm, "/random.bin", O_RDWR | O_CREAT, 0644, &f) == 0);
    verbose = 0;
    for (int it = 0; it < 400; it++) {
        size_t off = (size_t)rand() % 150000, len = 1 + (size_t)rand() % 9000;
        uint8_t chunk[9100];
        for (size_t k = 0; k < len; k++) chunk[k] = (uint8_t)rand();
        if (it % 37 == 36) {                            /* sometimes truncate */
            size_t t = (size_t)rand() % 160000;
            CHECK(cryptfs_ops.ftruncate(f, (off_t)t) == 0);
            if (t > msz) memset(model + msz, 0, t - msz);
            msz = t;
            continue;
        }
        CHECK(cryptfs_ops.write(f, chunk, len, (off_t)off) == (ssize_t)len);
        if (off > msz) memset(model + msz, 0, off - msz);
        memcpy(model + off, chunk, len);
        if (off + len > msz) msz = off + len;
        struct stat st;
        cryptfs_ops.fstat(f, &st);
        CHECK(st.st_size == (off_t)msz);
        size_t ro = (size_t)rand() % (msz + 1), rl = (size_t)rand() % 12000;
        uint8_t rb[12100];
        ssize_t got = cryptfs_ops.read(f, rb, rl, (off_t)ro);
        size_t exp = ro >= msz ? 0 : (ro + rl > msz ? msz - ro : rl);
        CHECK(got == (ssize_t)exp && !memcmp(rb, model + ro, exp));
    }
    verbose = 1;
    uint8_t *all = malloc(msz + 1);
    CHECK(cryptfs_ops.read(f, all, msz + 100, 0) == (ssize_t)msz && !memcmp(all, model, msz));
    cryptfs_ops.close(f);
    save_expected(work, "random.bin", model, msz);
    printf("ok: 400 random writes and truncations match the model (%zu bytes)\n", msz);
    /* directories, long names, rename, symlinks */
    CHECK(cryptfs_ops.mkdir(&cm, "/Books", 0755) == 0);
    CHECK(cryptfs_ops.mkdir(&cm, "/Books/Fantasy", 0755) == 0);
    char lname[256];
    memset(lname, 'L', 200); strcpy(lname + 200, " - a very long title of a book.epub");
    char lp[300]; snprintf(lp, sizeof(lp), "/Books/Fantasy/%s", lname);
    CHECK(cwrite(lp, "long", 4, 0, O_WRONLY | O_CREAT) == 0);
    CHECK(cwrite("/Books/Fantasy/The Hobbit.epub", "hobbit", 6, 0, O_WRONLY | O_CREAT) == 0);
    n = clist("/Books/Fantasy", names, 64);
    CHECK(n == 2 && has(names, n, lname) && has(names, n, "The Hobbit.epub"));
    CHECK(cryptfs_ops.rename(&cm, "/Books/Fantasy/The Hobbit.epub", "/Books/hobbit-moved.epub") == 0);
    CHECK(cread("/Books/hobbit-moved.epub", buf, 10, 0) == 6 && !memcmp(buf, "hobbit", 6));
    char lname2[256]; memset(lname2, 'M', 240); lname2[240] = 0;
    char lp2[300]; snprintf(lp2, sizeof(lp2), "/Books/%s", lname2);
    CHECK(cryptfs_ops.rename(&cm, lp, lp2) == 0);
    n = clist("/Books/Fantasy", names, 64);
    CHECK(n == 0);
    CHECK(cryptfs_ops.rmdir(&cm, "/Books/Fantasy") == 0);
    CHECK(cryptfs_ops.rmdir(&cm, "/Books") == -ENOTEMPTY);
    CHECK(cryptfs_ops.symlink(&cm, "hobbit-moved.epub", "/Books/link") == 0);
    CHECK(cryptfs_ops.readlink(&cm, "/Books/link", lt, sizeof(lt)) == 17 && !strcmp(lt, "hobbit-moved.epub"));
    CHECK(cryptfs_ops.unlink(&cm, "/Books/link") == 0);
    save_expected(work, "Books/hobbit-moved.epub", (const uint8_t *)"hobbit", 6);
    char ep[300]; snprintf(ep, sizeof(ep), "Books/%s", lname2);
    save_expected(work, ep, (const uint8_t *)"long", 4);
    /* wrong master key cannot read */
    uint8_t bad[32]; memcpy(bad, mk, 32); bad[0] ^= 1;
    cryptfs_ops.umount(&cm);
    cm.fs = cryptfs_new(&lower, vol, bad);
    /* no real name decrypts (a wrong key gives valid-looking padding now and then: garbage names) */
    { int k = clist("/", names, 64); CHECK(k >= 0 && k <= 2 && !has(names, k, "Books")); }
    cryptfs_ops.umount(&cm);
    /* the stored file is not plaintext */
    char cmd[800];
    snprintf(cmd, sizeof(cmd), "grep -rq hobbit '%s'", vol);
    CHECK(system(cmd) != 0);
    printf(fails ? "CRYPTFS TEST FAILED (%d)\n" : "CRYPTFS TEST PASSED\n", fails);
    return fails != 0;
}
