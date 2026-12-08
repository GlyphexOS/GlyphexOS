/*
 * Host test for kernel/vfs/ext2.c + kernel/vfs/vfs.c.
 *
 * Runs against an image made by mke2fs (same options as the SD card image),
 * performs a workload through the VFS API, and leaves the image for e2fsck
 * and debugfs checks (see run_ext2_test.sh).
 */
#define LOG_TAG "test"
#include <glyphex/vfs.h>
#include <glyphex/block.h>
#include <glyphex/ext2.h>
#include <glyphex/klog.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int g_log_errors;
static FILE *img;
static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- block layer backed by a file ---- */
static struct blockdev disk = { .name = "img", .used = true };

int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf)
{
    if (lba + count > bd->sectors) return -EIO;
    if (fseeko(img, (off_t)lba * 512, SEEK_SET) || fread(buf, 512, count, img) != count) return -EIO;
    return 0;
}

int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf)
{
    if (lba + count > bd->sectors) return -EIO;
    if (fseeko(img, (off_t)lba * 512, SEEK_SET) || fwrite(buf, 512, count, img) != count) return -EIO;
    return 0;
}

uint64_t block_abs_lba(struct blockdev *bd, uint64_t lba) { (void)bd; return lba; }

/* ---- helpers ---- */
static void fill_pattern(uint8_t *b, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        b[i] = (uint8_t)(seed >> 16);
    }
}

static void write_file(const char *path, const uint8_t *data, size_t n, size_t chunk)
{
    int fd = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0, "open %s: %d", path, fd);
    if (fd < 0) return;
    size_t done = 0;
    while (done < n) {
        size_t c = n - done < chunk ? n - done : chunk;
        ssize_t w = vfs_write(fd, data + done, c);
        CHECK(w == (ssize_t)c, "write %s at %zu: %zd", path, done, w);
        if (w <= 0) break;
        done += (size_t)w;
    }
    vfs_close(fd);
}

static void verify_file(const char *path, const uint8_t *data, size_t n)
{
    uint8_t *buf = malloc(n + 16);
    int fd = vfs_open(path, O_RDONLY, 0);
    CHECK(fd >= 0, "open %s for read: %d", path, fd);
    if (fd < 0) { free(buf); return; }
    ssize_t r = vfs_read(fd, buf, n + 16);
    CHECK(r == (ssize_t)n, "read %s: got %zd want %zu", path, r, n);
    CHECK(r <= 0 || memcmp(buf, data, (size_t)r) == 0, "content mismatch in %s", path);
    struct stat st;
    CHECK(vfs_fstat(fd, &st) == 0 && st.st_size == (off_t)n, "fstat size %s", path);
    vfs_close(fd);
    free(buf);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s image\n", argv[0]); return 2; }
    img = fopen(argv[1], "r+b");
    if (!img) { perror(argv[1]); return 2; }
    fseeko(img, 0, SEEK_END);
    disk.sectors = (uint64_t)ftello(img) / 512;

    if (argc > 2 && !strcmp(argv[2], "grow")) {
        uint64_t ob = 0, nb = 0;
        int g = ext2_grow(&disk, &ob, &nb);
        printf("grow: %d (%llu -> %llu blocks)\n", g, (unsigned long long)ob, (unsigned long long)nb);
        fclose(img);
        return g < 0;
    }

    vfs_init();
    struct ext2_fs *fs;
    int r = ext2_open_fs(&disk, true, &fs);
    CHECK(r == 0, "ext2_open_fs: %d", r);
    if (r) return 1;
    vfs_mount("/", "img", &ext2_ops, fs, false);

    /* Files placed by mke2fs -d. */
    char buf[256];
    ssize_t n = vfs_read_file("/etc/hostname", buf, sizeof(buf) - 1);
    CHECK(n > 0, "read /etc/hostname: %zd", n);
    if (n > 0) { buf[n] = 0; CHECK(!strcmp(buf, "glyphex\n"), "hostname content '%s'", buf); }
    n = vfs_readlink("/etc/link", buf, sizeof(buf));
    CHECK(n == 8 && !memcmp(buf, "hostname", 8), "readlink /etc/link: %zd", n);
    n = vfs_read_file("/etc/link", buf, sizeof(buf) - 1);
    CHECK(n == 8, "read through symlink: %zd", n);

    /* Small, medium (indirect) and large (double-indirect) files. */
    static uint8_t big[9 * 1024 * 1024];
    fill_pattern(big, sizeof(big), 1);
    write_file("/small.txt", big, 100, 7);
    write_file("/medium.bin", big, 200 * 1024, 4096);
    write_file("/large.bin", big, sizeof(big), 65536);
    verify_file("/small.txt", big, 100);
    verify_file("/medium.bin", big, 200 * 1024);
    verify_file("/large.bin", big, sizeof(big));

    /* Append like the logger does. */
    r = vfs_mkdir_p("/var/log/test", 0755);
    CHECK(r == 0, "mkdir -p: %d", r);
    for (int i = 0; i < 2000; i++) {
        char line[64];
        int l = snprintf(line, sizeof(line), "[%6d] log line number %d\n", i, i);
        CHECK(vfs_write_file("/var/log/test/boot.log", line, (size_t)l, true) == 0, "append %d", i);
    }
    struct stat st;
    CHECK(vfs_stat("/var/log/test/boot.log", &st) == 0, "stat log");
    printf("log size %lld\n", (long long)st.st_size);

    /* Truncate down (frees indirect blocks) and up. */
    int fd = vfs_open("/large.bin", O_RDWR, 0);
    CHECK(vfs_ftruncate(fd, 5000) == 0, "truncate 5000");
    vfs_close(fd);
    verify_file("/large.bin", big, 5000);
    fd = vfs_open("/medium.bin", O_RDWR, 0);
    CHECK(vfs_ftruncate(fd, 60 * 1024) == 0, "truncate medium");
    vfs_close(fd);
    verify_file("/medium.bin", big, 60 * 1024);

    /* Many files in one directory (forces extra directory blocks). */
    vfs_mkdir("/many", 0755);
    for (int i = 0; i < 300; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/many/file-with-a-longish-name-%04d", i);
        CHECK(vfs_write_file(p, p, strlen(p), false) == 0, "create %s", p);
    }
    for (int i = 0; i < 300; i += 2) {
        char p[64];
        snprintf(p, sizeof(p), "/many/file-with-a-longish-name-%04d", i);
        CHECK(vfs_unlink(p) == 0, "unlink %s", p);
    }
    int count = 0;
    vfs_dir_t *d;
    CHECK(vfs_opendir("/many", &d) == 0, "opendir");
    struct vfs_dirent de;
    while (vfs_readdir(d, &de) == 1) count++;
    vfs_closedir(d);
    CHECK(count == 152, "readdir count %d (want 150 + . + ..)", count);

    /* Directories: nested mkdir, rename across parents, rmdir. */
    CHECK(vfs_mkdir_p("/a/b/c", 0755) == 0, "mkdir a/b/c");
    CHECK(vfs_write_file("/a/b/c/x", "x", 1, false) == 0, "create x");
    CHECK(vfs_rename("/a/b/c", "/c") == 0, "rename dir");
    CHECK(vfs_stat("/c/x", &st) == 0, "stat moved file");
    CHECK(vfs_rmdir("/a/b") == 0, "rmdir a/b");
    CHECK(vfs_rmdir("/c") == -ENOTEMPTY, "rmdir non-empty");
    CHECK(vfs_unlink("/c/x") == 0, "unlink x");
    CHECK(vfs_rmdir("/c") == 0, "rmdir c");
    CHECK(vfs_rename("/small.txt", "/etc/small-renamed.txt") == 0, "rename file");
    verify_file("/etc/small-renamed.txt", big, 100);

    /* Symlinks: fast and slow. */
    CHECK(vfs_symlink("/etc/hostname", "/hn") == 0, "symlink fast");
    char longtarget[200];
    memset(longtarget, 'z', sizeof(longtarget) - 1);
    longtarget[sizeof(longtarget) - 1] = 0;
    CHECK(vfs_symlink(longtarget, "/longlink") == 0, "symlink slow");
    n = vfs_readlink("/longlink", buf, sizeof(buf));
    CHECK(n == 199, "readlink slow %zd", n);

    /* Deleting the big file returns all its blocks. */
    struct vfs_statfs sf1, sf2;
    write_file("/tmpbig", big, 3 * 1024 * 1024, 100000);
    vfs_statfs("/", &sf1);
    CHECK(vfs_unlink("/tmpbig") == 0, "unlink tmpbig");
    vfs_statfs("/", &sf2);
    printf("freed %llu blocks\n", (unsigned long long)(sf2.blocks_free - sf1.blocks_free));
    CHECK(sf2.blocks_free - sf1.blocks_free >= 3 * 1024 * 1024 / 4096, "blocks not freed");

    /* Leave a known file for debugfs to check. */
    write_file("/check.bin", big, 1234567, 4000);

    vfs_umount("/");
    fclose(img);
    printf("%d failures, %d logged errors\n", failures, g_log_errors);
    return failures || g_log_errors ? 1 : 0;
}
