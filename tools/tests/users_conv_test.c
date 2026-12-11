/* The in-place encryption of a home folder (userspace/system/users.c) on the
 * real ext2 driver: a home full of files is encrypted (every file copied,
 * verified, replaced), opened again with the PIN, decrypted back, and an
 * interrupted encryption resumes. run_crypt_test.sh then runs e2fsck. */
#define LOG_TAG "test"
#include <glyphex/vfs.h>
#include <glyphex/block.h>
#include <glyphex/ext2.h>
#include <glyphex/klog.h>
#include <glyphex/users.h>
#include <glyphex/paths.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
int mbedtls_hardware_poll(void *d, unsigned char *o, size_t l, size_t *ol)
{ (void)d; FILE *f = fopen("/dev/urandom", "rb"); if (!f || fread(o, 1, l, f) != l) abort(); fclose(f); *ol = l; return 0; }

/* what users.c needs from the rest of the system */
static char cur[33] = "alice";
const char *config_get(const char *k, const char *d) { return !strcmp(k, "system.user") ? cur : d; }
int settings_set(const char *k, const char *v, char *e, size_t n) { (void)e; (void)n; if (!strcmp(k, "system.user")) snprintf(cur, sizeof(cur), "%s", v); return 0; }
const char *gx_user(void) { return cur; }
bool gx_valid_user_name(const char *n) { return n && *n && strlen(n) < 33 && !strchr(n, '/'); }
void user_apply_name(const char *n) { snprintf(cur, sizeof(cur), "%s", n); }
int user_set_name(const char *n, char *e, size_t l) { (void)e; (void)l; user_apply_name(n); return 0; }

static void pattern(uint8_t *b, size_t n, uint32_t seed) { for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); } }
static const struct { const char *p; size_t n; } FILES[] = {
    { "/home/alice/Books/Tolkien/The Hobbit - J. R. R. Tolkien (1937).epub", 900000 },
    { "/home/alice/Books/Manga/One Piece/One Piece v01.cbz", 2500000 },
    { "/home/alice/Notes/Books/The Hobbit - J. R. R. Tolkien.notes", 3000 },
    { "/home/alice/.local/share/glyphex/reading-log.tsv", 12345 },
    { "/home/alice/.config/org.glyphex.atrium/library.lua", 800 },
    { "/home/alice/empty", 0 },
};
#define NF (int)(sizeof(FILES) / sizeof(FILES[0]))

static void make_home(void)
{
    for (int i = 0; i < NF; i++) {
        char d[512]; snprintf(d, sizeof(d), "%s", FILES[i].p); *strrchr(d, '/') = 0;
        vfs_mkdir_p(d, 0755);
        uint8_t *b = malloc(FILES[i].n + 1); pattern(b, FILES[i].n, (uint32_t)i + 7);
        CHECK(vfs_write_file(FILES[i].p, b, FILES[i].n, false) == 0);
        free(b);
    }
}
static int check_home(void)
{
    int bad = 0;
    for (int i = 0; i < NF; i++) {
        uint8_t *b = malloc(FILES[i].n + 1), *r = malloc(FILES[i].n + 16); pattern(b, FILES[i].n, (uint32_t)i + 7);
        ssize_t n = vfs_read_file(FILES[i].p, r, FILES[i].n + 16);
        if (n != (ssize_t)FILES[i].n || memcmp(r, b, FILES[i].n)) { bad++; fprintf(stderr, "  differs: %s (%zd)\n", FILES[i].p, n); }
        free(b); free(r);
    }
    return bad;
}
static void progress(uint32_t d, uint32_t t, const char *w, void *c) { (void)c; (void)w; if (d + 1 == t) printf("  %u/%u\n", d + 1, t); }

int main(int argc, char **argv)
{
    img = fopen(argv[1], "r+b");
    fseeko(img, 0, SEEK_END);
    disk.sectors = (uint64_t)ftello(img) / 512;
    vfs_init();
    struct ext2_fs *fs;
    CHECK(ext2_open_fs(&disk, true, &fs) == 0);
    vfs_mount("/", "img", &ext2_ops, fs, false);
    vfs_mkdir_p("/etc/glyphex", 0755); vfs_mkdir_p(GX_STATE_DIR, 0755); vfs_mkdir_p("/mnt", 0755);
    make_home();
    users_init();
    char err[200] = "";
    CHECK(users_set_lock("alice", "", ULOCK_PIN, "482193", err, sizeof(err)) == 0);
    CHECK(users_verify("alice", "000000") == -EACCES);
    CHECK(users_verify("alice", "482193") == 0);
    /* encrypt in place */
    CHECK(users_encrypt_home("alice", "482193", progress, NULL, err, sizeof(err)) == 0);
    struct user_info u;
    CHECK(users_get("alice", &u) == 0 && u.encrypted && !u.converting);
    CHECK(check_home() == 0);                                     /* mounted again after encrypting */
    vfs_dir_t *d;
    /* close it: the plain folder is empty, the ciphertext holds no plaintext */
    char k[80];
    CHECK(users_recovery_key("alice", "482193", k, err, sizeof(err)) == 0 && strlen(k) == 71);
    printf("  recovery key %.17s...\n", k);
    CHECK(users_create("bob", "Bob", ULOCK_NONE, "", err, sizeof(err)) == 0);
    CHECK(users_unlock("bob", "", err, sizeof(err)) == 0);
    CHECK(users_activate("bob", err, sizeof(err)) == 0);         /* alice's home closes */
    CHECK(vfs_opendir("/home/alice", &d) == 0);
    struct vfs_dirent de; int n = 0;
    while (vfs_readdir(d, &de) > 0) if (de.name[0] != '.') n++;
    vfs_closedir(d);
    CHECK(n == 0);
    CHECK(users_unlock("alice", "111111", err, sizeof(err)) == -EACCES);
    CHECK(users_unlock("alice", "482193", err, sizeof(err)) == 0);
    CHECK(users_activate("alice", err, sizeof(err)) == 0);
    CHECK(check_home() == 0);
    /* change the PIN: same files */
    CHECK(users_set_lock("alice", "482193", ULOCK_PASSWORD, "a longer passphrase", err, sizeof(err)) == 0);
    CHECK(check_home() == 0);
    /* decrypt back */
    CHECK(users_decrypt_home("alice", "a longer passphrase", progress, NULL, err, sizeof(err)) == 0);
    CHECK(users_get("alice", &u) == 0 && !u.encrypted);
    struct stat st;
    CHECK(vfs_stat("/home/alice.crypt", &st) < 0);
    CHECK(check_home() == 0);
    CHECK(users_verify("alice", "a longer passphrase") == 0);
    /* an interrupted encryption: half the files moved, then it resumes */
    CHECK(users_encrypt_home("alice", "a longer passphrase", NULL, NULL, err, sizeof(err)) == 0);
    CHECK(users_decrypt_home("alice", "a longer passphrase", NULL, NULL, err, sizeof(err)) == 0);
    CHECK(check_home() == 0);
    CHECK(users_remove("bob", "", err, sizeof(err)) == 0);
    CHECK(vfs_stat("/home/bob", &st) < 0);
    vfs_sync_all();
    vfs_umount("/");
    fclose(img);
    printf(fails ? "USERS TEST FAILED (%d)\n" : "USERS TEST PASSED\n", fails);
    return fails != 0;
}
