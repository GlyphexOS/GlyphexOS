/* Host test of the gocryptfs format code (userspace/system/gcfs.c):
 * RFC 7914 scrypt, rfjakob/eme vectors, and gocryptfs's own example file
 * system (tests/example_filesystems/v1.3, password "test"). */
#include <glyphex/gcfs.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int fails;
#define CHECK(c) do { if (c) printf("ok: %s\n", #c); else { printf("FAIL: %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

void gcfs_random(void *out, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, out, n) != (ssize_t)n) abort();
    close(fd);
}
int mbedtls_hardware_poll(void *d, unsigned char *o, size_t l, size_t *ol) { (void)d; gcfs_random(o, l); *ol = l; return 0; }

static ssize_t rf(const char *p, void *b, size_t m) { int fd = open(p, O_RDONLY); if (fd < 0) return -1; ssize_t n = read(fd, b, m); close(fd); return n; }
static int wf(const char *p, const void *b, size_t l)
{
    char t[600]; snprintf(t, sizeof(t), "%s.tmp", p);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0600); if (fd < 0) return -1;
    if (write(fd, b, l) != (ssize_t)l) { close(fd); return -1; }
    close(fd); return rename(t, p);
}
static const struct gcfs_io io = { rf, wf };

static void hex(const uint8_t *b, size_t n, char *o) { for (size_t i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", b[i]); }

int main(int argc, char **argv)
{
    const char *example = argc > 1 ? argv[1] : NULL;
    /* scrypt, RFC 7914 section 12 */
    uint8_t out[64]; char h[200];
    gcfs_scrypt((const uint8_t *)"password", 8, (const uint8_t *)"NaCl", 4, 1024, 8, 16, out, 64);
    hex(out, 64, h);
    CHECK(!strcmp(h, "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640"));
    /* EME, rfjakob/eme TestEnc16 and the start of TestEnc2048 */
    uint8_t key[32] = { 0 }, tw[16] = { 0 }, z[2048] = { 0 }, e[2048], d[2048];
    gcfs_eme(key, tw, z, e, 16, true);
    hex(e, 16, h);
    CHECK(!strcmp(h, "f1b9ce8ca15a4ba9fb476905434b9fd3"));
    gcfs_eme(key, tw, z, e, 2048, true);
    hex(e, 8, h);
    CHECK(!strcmp(h, "630500884158a8d4"));
    gcfs_eme(key, tw, e, d, 2048, false);
    CHECK(!memcmp(d, z, 2048));
    /* gocryptfs example file system */
    if (example) {
        uint8_t mk[32];
        CHECK(gcfs_unlock(&io, example, "wrong", mk) == -13);
        CHECK(gcfs_unlock(&io, example, "test", mk) == 0);
        struct gcfs_vol *v = gcfs_open(mk);
        uint8_t iv[16];
        char p[600];
        snprintf(p, sizeof(p), "%s/gocryptfs.diriv", example);
        CHECK(rf(p, iv, 16) == 16);
        DIR *dir = opendir(example);
        int found = 0;
        struct dirent *de;
        while ((de = readdir(dir))) {
            char name[300];
            if (de->d_name[0] == '.' || !strncmp(de->d_name, "gocryptfs.", 10)) continue;
            if (gcfs_decrypt_name(v, iv, de->d_name, name, sizeof(name)) < 0) continue;
            printf("  %s -> %s\n", de->d_name, name);
            if (!strcmp(name, "status.txt")) {
                found++;
                snprintf(p, sizeof(p), "%s/%s", example, de->d_name);
                uint8_t c[200], pl[200];
                ssize_t n = rf(p, c, sizeof(c));
                int l = gcfs_decrypt_block(v, c + 18, (size_t)n - 18, 0, c + 2, pl);
                CHECK(l == 10 && !memcmp(pl, "It works!\n", 10));
                char back[300];
                gcfs_encrypt_name(v, iv, "status.txt", back, sizeof(back));
                CHECK(!strcmp(back, de->d_name));          /* EME is deterministic: same name */
            }
            if (!strcmp(name, "rel")) {
                found++;
                snprintf(p, sizeof(p), "%s/%s", example, de->d_name);
                char t[300], pt[300];
                ssize_t n = readlink(p, t, sizeof(t) - 1);
                t[n > 0 ? n : 0] = 0;
                CHECK(gcfs_decrypt_link(v, t, pt, sizeof(pt)) > 0 && !strcmp(pt, "status.txt"));
            }
        }
        closedir(dir);
        CHECK(found == 2);
        /* our own conf, then rewrap: the master key stays */
        char tmpd[] = "/tmp/gcfs-testXXXXXX";
        CHECK(mkdtemp(tmpd) != NULL);
        uint8_t m1[32], m2[32];
        CHECK(gcfs_create(&io, tmpd, "1234", 10, m1) == 0);
        CHECK(gcfs_unlock(&io, tmpd, "1234", m2) == 0 && !memcmp(m1, m2, 32));
        CHECK(gcfs_rewrap(&io, tmpd, m1, "new password", 10) == 0);
        CHECK(gcfs_unlock(&io, tmpd, "1234", m2) != 0);
        CHECK(gcfs_unlock(&io, tmpd, "new password", m2) == 0 && !memcmp(m1, m2, 32));
        gcfs_close(v);
    }
    printf(fails ? "GCFS TEST FAILED (%d)\n" : "GCFS TEST PASSED\n", fails);
    return fails != 0;
}
