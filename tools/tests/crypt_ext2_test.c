/* End to end on the device's code: ext2 driver + VFS + an encrypted home
 * (cryptfs) mounted at /home/alice over /home/alice.crypt. Files with long
 * names, deep folders, renames, big files; then run_crypt_ext2_test.sh checks
 * the image with e2fsck and decrypts /home/alice.crypt with glyphex-crypt.py. */
#define LOG_TAG "test"
#include <glyphex/vfs.h>
#include <glyphex/block.h>
#include <glyphex/ext2.h>
#include <glyphex/klog.h>
#include <glyphex/gcfs.h>
#include <glyphex/cryptfs.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int g_log_errors;
static FILE *img;
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static struct blockdev disk = { .name = "img", .used = true };
int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf)
{ if (lba + count > bd->sectors) return -EIO; if (fseeko(img, (off_t)lba * 512, SEEK_SET) || fread(buf, 512, count, img) != count) return -EIO; return 0; }
int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf)
{ if (lba + count > bd->sectors) return -EIO; if (fseeko(img, (off_t)lba * 512, SEEK_SET) || fwrite(buf, 512, count, img) != count) return -EIO; return 0; }
uint64_t block_abs_lba(struct blockdev *bd, uint64_t lba) { (void)bd; return lba; }

void gcfs_random(void *out, size_t n) { FILE *f = fopen("/dev/urandom", "rb"); if (!f || fread(out, 1, n, f) != n) abort(); fclose(f); }
int mbedtls_hardware_poll(void *d, unsigned char *o, size_t l, size_t *ol) { (void)d; gcfs_random(o, l); *ol = l; return 0; }

static ssize_t rf(const char *p, void *b, size_t m) { return vfs_read_file(p, b, m); }
static int wf(const char *p, const void *b, size_t l) { return vfs_write_file(p, b, l, false); }
static const struct gcfs_io io = { rf, wf };

static void pattern(uint8_t *b, size_t n, uint32_t seed) { for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); } }

static void put(const char *path, size_t n, uint32_t seed, const char *expect_dir, const char *rel)
{
    uint8_t *b = malloc(n + 1);
    pattern(b, n, seed);
    int fd = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    size_t o = 0;
    while (o < n) { size_t k = n - o > 3000 ? 3000 : n - o; CHECK(vfs_write(fd, b + o, k) == (ssize_t)k); o += k; }
    vfs_close(fd);
    uint8_t *r = malloc(n + 10);
    fd = vfs_open(path, O_RDONLY, 0);
    CHECK(fd >= 0 && vfs_read(fd, r, n + 10) == (ssize_t)n && !memcmp(r, b, n));
    vfs_close(fd);
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s", expect_dir, rel);
    char d[1024]; snprintf(d, sizeof(d), "%s", p); *strrchr(d, '/') = 0;
    char cmd[1200]; snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", d); if (system(cmd)) {}
    FILE *f = fopen(p, "wb"); fwrite(b, 1, n, f); fclose(f);
    free(b); free(r);
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    img = fopen(argv[1], "r+b");
    fseeko(img, 0, SEEK_END);
    disk.sectors = (uint64_t)ftello(img) / 512;
    vfs_init();
    struct ext2_fs *fs;
    CHECK(ext2_open_fs(&disk, true, &fs) == 0);
    vfs_mount("/", "img", &ext2_ops, fs, false);
    vfs_mkdir_p("/home/alice.crypt", 0700);
    vfs_mkdir_p("/home/alice", 0700);
    uint8_t mk[32];
    CHECK(gcfs_create(&io, "/home/alice.crypt", "correct horse", 10, mk) == 0);
    struct mount *root = (struct mount *)vfs_mount_at(0);
    void *cf = cryptfs_new(root, "/home/alice.crypt", mk);
    CHECK(vfs_mount("/home/alice", "/home/alice.crypt", &cryptfs_ops, cf, false) == 0);
    const char *exp = argv[2];
    /* a library */
    CHECK(vfs_mkdir_p("/home/alice/Books/Brandon Sanderson/The Stormlight Archive", 0755) == 0);
    put("/home/alice/Books/Brandon Sanderson/The Stormlight Archive/01 - The Way of Kings - Brandon Sanderson (2010).epub",
        1234567, 1, exp, "Books/Brandon Sanderson/The Stormlight Archive/01 - The Way of Kings - Brandon Sanderson (2010).epub");
    char longname[300] = "/home/alice/Books/";
    memset(longname + strlen(longname), 'x', 180);
    strcat(longname, ".cbz");
    put(longname, 70000, 2, exp, longname + strlen("/home/alice/"));
    put("/home/alice/notes.txt", 10, 3, exp, "notes.txt");
    put("/home/alice/empty.txt", 0, 4, exp, "empty.txt");
    /* rename between folders */
    CHECK(vfs_mkdir_p("/home/alice/Notes/Books", 0755) == 0);
    put("/home/alice/tmp.md", 5000, 5, exp, "unused/tmp.md");
    CHECK(vfs_rename("/home/alice/tmp.md", "/home/alice/Notes/Books/The Way of Kings.md") == 0);
    put("/home/alice/Notes/Books/The Way of Kings.md", 5000, 5, exp, "Notes/Books/The Way of Kings.md");
    /* listing */
    vfs_dir_t *d;
    CHECK(vfs_opendir("/home/alice", &d) == 0);
    struct vfs_dirent de;
    int n = 0, books = 0;
    while (vfs_readdir(d, &de) > 0) { if (de.name[0] == '.') continue; n++; if (!strcmp(de.name, "Books")) books++; }
    vfs_closedir(d);
    CHECK(n == 4 && books == 1);        /* Books, Notes, notes.txt, empty.txt */
    /* stat sizes are plaintext sizes */
    struct stat st;
    CHECK(vfs_stat("/home/alice/notes.txt", &st) == 0 && st.st_size == 10);
    /* how apps save state (Matrix keys): write <name>.tmp, remove <name>, rename; again and again,
     * the file growing and shrinking, next to a small key file read every time */
    {
        const char *dir = "/home/alice/.local/share/org.example.chat";
        CHECK(vfs_mkdir_p(dir, 0755) == 0);
        char key[256], tmp[256], fin[256];
        snprintf(key, sizeof(key), "%s/pickle.key", dir);
        snprintf(tmp, sizeof(tmp), "%s/crypto.json.tmp", dir);
        snprintf(fin, sizeof(fin), "%s/crypto.json", dir);
        CHECK(vfs_write_file(key, "0123456789abcdef0123456789abcdef0123456789a=", 44, false) == 0);
        size_t cap = 700000;
        uint8_t *b = malloc(cap), *r = malloc(cap + 16);
        int bad = 0;
        for (int i = 0; i < 120 && !bad; i++) {
            size_t len = (size_t)(1000 + (i * 7919u) % 600000);
            pattern(b, len, (uint32_t)i + 100);
            if (vfs_write_file(tmp, b, len, false) != 0) { bad = 1; break; }
            vfs_unlink(fin);
            if (vfs_rename(tmp, fin) != 0) { bad = 2; break; }
            if (vfs_read_file(fin, r, cap + 16) != (ssize_t)len || memcmp(r, b, len)) bad = 3;
            char k[64] = { 0 };
            if (vfs_read_file(key, k, sizeof(k)) != 44 || memcmp(k, "0123456789abcdef", 16)) bad = 4;
            /* sometimes overwritten in place (O_TRUNC) and renamed over an existing file */
            if (i % 5 == 0) {
                if (vfs_write_file(tmp, b, len / 3, false) != 0 || vfs_rename(tmp, fin) != 0) bad = 5;
                else if (vfs_read_file(fin, r, cap + 16) != (ssize_t)(len / 3) || memcmp(r, b, len / 3)) bad = 6;
            }
            if (bad) fprintf(stderr, "app state save pattern: round %d failed (%d)\n", i, bad);
        }
        CHECK(bad == 0);
        free(b); free(r);
        { struct stat s1; CHECK(vfs_remove_tree("/home/alice/.local") == 0 && vfs_stat("/home/alice/.local", &s1) < 0); }
    }
    /* busy: cannot unmount with an open file */
    int fd = vfs_open("/home/alice/notes.txt", O_RDONLY, 0);
    CHECK(vfs_umount("/home/alice") == -EBUSY);
    vfs_close(fd);
    CHECK(vfs_umount("/home/alice") == 0);
    /* nothing readable without the key: the folder is empty */
    CHECK(vfs_opendir("/home/alice", &d) == 0);
    n = 0;
    while (vfs_readdir(d, &de) > 0) if (de.name[0] != '.') n++;
    vfs_closedir(d);
    CHECK(n == 0);
    /* unlock again with the password: everything back */
    uint8_t mk2[32];
    CHECK(gcfs_unlock(&io, "/home/alice.crypt", "wrong", mk2) == -EACCES);
    CHECK(gcfs_unlock(&io, "/home/alice.crypt", "correct horse", mk2) == 0 && !memcmp(mk, mk2, 32));
    cf = cryptfs_new(root, "/home/alice.crypt", mk2);
    CHECK(vfs_mount("/home/alice", "/home/alice.crypt", &cryptfs_ops, cf, false) == 0);
    CHECK(vfs_stat("/home/alice/Books/Brandon Sanderson/The Stormlight Archive/01 - The Way of Kings - Brandon Sanderson (2010).epub", &st) == 0
          && st.st_size == 1234567);
    vfs_umount("/home/alice");
    vfs_sync_all();
    vfs_umount("/");
    fclose(img);
    printf(fails ? "CRYPT EXT2 TEST FAILED (%d)\n" : "CRYPT EXT2 TEST PASSED\n", fails);
    return fails != 0;
}
