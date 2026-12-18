/*
 * Host test of the system updater (userspace/system/update.c) on the real
 * ext2 + VFS code: an old system and the user's files in an ext2 image, an
 * update file built by run_update_test.sh, and a second "disk" for the
 * kernel area. Checks that the install replaces system files, removes what
 * the new system no longer has, writes and verifies the kernel, and never
 * touches the user's files - also when the power is cut after the commit
 * (finished by update_init() on the "next boot").
 *
 * Usage: update_test <rootfs.img> <disk.img> <expected-kernel.bin> [cut | download <ini> <gxu> [<releases.ini>]]
 *
 * "download" starts with nothing downloaded and runs check -> download ->
 * install through the real tasks against a fake server, with the update
 * information still fresh when the download starts (what the automatic
 * download always does; 0.8.1-0.9.1 never downloaded in that case).
 */
#define LOG_TAG "test"
#include <glyphex/vfs.h>
#include <glyphex/block.h>
#include <glyphex/ext2.h>
#include <glyphex/klog.h>
#include <glyphex/update.h>
#include <glyphex/https.h>
#include <glyphex/runtime.h>
#include <glyphex/packages.h>
#include <glyphex/powermon.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/wifi.h>
#include <glyphex/usbms.h>
#include <glyphex/settings.h>
#include "mbedtls/sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

int g_log_errors;
int update_test_cut_after_commit;
static FILE *img, *dsk;
static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } else fprintf(stderr, "ok: " #cond "\n"); } while (0)

/* ---- block devices: the root image (ext2) and the card's boot area ---- */
static struct blockdev root = { .name = "img", .used = true }, disk = { .name = "mmcblk0", .used = true };
static FILE *fp_of(struct blockdev *bd) { return bd == &disk ? dsk : img; }
int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf)
{
    if (lba + count > bd->sectors) return -EIO;
    FILE *f = fp_of(bd);
    if (fseeko(f, (off_t)lba * 512, SEEK_SET) || fread(buf, 512, count, f) != count) return -EIO;
    return 0;
}
int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf)
{
    if (lba + count > bd->sectors) return -EIO;
    FILE *f = fp_of(bd);
    if (fseeko(f, (off_t)lba * 512, SEEK_SET) || fwrite(buf, 512, count, f) != count) return -EIO;
    fflush(f);
    return 0;
}
uint64_t block_abs_lba(struct blockdev *bd, uint64_t lba) { (void)bd; return lba; }
struct blockdev *blockdev_find(const char *name) { return !strcmp(name, "mmcblk0") ? &disk : NULL; }

/* ---- the zip reader's file calls (zip_vfs.o): on the device newlib sends them to the VFS ---- */
int zt_open(const char *p, int f, ...) { return vfs_open(p, f, 0); }
ssize_t zt_read(int fd, void *b, size_t n) { return vfs_read(fd, b, n); }
off_t zt_lseek(int fd, off_t o, int w) { return vfs_lseek(fd, o, w); }
int zt_close(int fd) { return vfs_close(fd); }

/* ---- what the updater uses from the rest of the system ---- */
const char *config_get(const char *k, const char *def) { (void)k; return def; }
int settings_get_int(const char *k, int def) { (void)k; return def; }
static int notes_available, notes_ready;
uint32_t notify_post(const char *a, const char *b, const char *t, const char *body, const char *act)
{
    (void)a; (void)b; (void)body; (void)act;
    if (strstr(t, "is available")) notes_available++;
    if (strstr(t, "is ready to install")) notes_ready++;
    fprintf(stderr, "notification: %s\n", t); return 1;
}
/* 0.11: an update notification replaces the previous one, and installed
 * versions lose theirs (no stale "ready to install") */
static int update_notes_cleared;
int notify_clear_action(const char *app, const char *action)
{ (void)app; if (!strcmp(action, "system:update")) update_notes_cleared++; return 0; }
void session_broadcast(const struct gx_event *ev) { (void)ev; }
const struct package *packages_find(const char *id) { (void)id; return NULL; }
const char *gx_home(void) { return "/home/reader"; }
bool proc_is_open(const char *pkg_id) { (void)pkg_id; return false; }
void runtime_packages_changed_later(void) {}
bool powermon_status(struct pm_status *st) { memset(st, 0, sizeof(*st)); st->valid = true; st->percent = 80; return true; }
int host_task_run_sync;
uint32_t host_uptime_ms = 3214;
static bool test_online;
const char *i18n_tr(const char *t) { return t; }
static const char *served_releases;              /* several versions behind: the list of all releases */
static const char *served_ini, *served_gxu;      /* "download" mode: what the fake server answers */
bool https_online(void) { return test_online; }
/* automatic checks (0.8): never due in this test */
bool settings_get(const char *k, char *buf, size_t n) { (void)k; if (n) buf[0] = 0; return false; }
int packages_scan(void) { return 0; }
bool session_sleeping(void) { return false; }
void session_note_activity(void) {}
void vpn_set_task_owner(const char *id) { (void)id; }
enum usb_conn usbms_state(void) { return USBC_NONE; }
void wifi_status(struct wifi_status *st) { memset(st, 0, sizeof(*st)); }
int wifi_saved_count(void) { return 0; }
int wifi_background_on(void) { return -1; }
void wifi_background_off(void) {}
static bool ends_with(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }
static char *host_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f); b[n] = 0; *len = (size_t)n;
    return b;
}
int https_sha256_file(const char *path, char out[65]);
/* A fake GitHub: the release .ini and the .gxu; everything else 404. */
int https_get(struct https_req *rq)
{
    if (!test_online) { snprintf(rq->err, sizeof(rq->err), "offline (test)"); return -1; }
    size_t n;
    if (served_ini && ends_with(rq->url, "/glyphexos-update.ini") && !rq->to_file) {
        rq->body = host_file(served_ini, &n);
        rq->body_len = n; rq->status = 200; rq->done = rq->total = (int64_t)n;
        return rq->body ? 0 : -1;
    }
    if (served_releases && ends_with(rq->url, "/releases.ini") && !rq->to_file) {
        rq->body = host_file(served_releases, &n);
        rq->body_len = n; rq->status = 200; rq->done = rq->total = (int64_t)n;
        return rq->body ? 0 : -1;
    }
    if (served_gxu && ends_with(rq->url, ".gxu") && rq->to_file) {
        char *d = host_file(served_gxu, &n);
        if (!d) return -1;
        vfs_write_file(rq->to_file, d, n, false);
        free(d);
        rq->status = 200; rq->done = rq->total = (int64_t)n;
        char sum[65];
        if (rq->sha256 && (https_sha256_file(rq->to_file, sum) < 0 || strcasecmp(sum, rq->sha256))) {
            snprintf(rq->err, sizeof(rq->err), "checksum mismatch"); return -1;
        }
        fprintf(stderr, "fake server: %s -> %s (%zu bytes)\n", rq->url, rq->to_file, n);
        return 0;
    }
    rq->status = 404;
    snprintf(rq->err, sizeof(rq->err), "404 (test server)");
    return -1;
}
int https_sha256_file(const char *path, char out[65])
{
    int fd = vfs_open(path, O_RDONLY, 0);
    if (fd < 0) return -1;
    static unsigned char b[65536];
    unsigned char s[32];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c); mbedtls_sha256_starts(&c, 0);
    ssize_t r;
    while ((r = vfs_read(fd, b, sizeof(b))) > 0) mbedtls_sha256_update(&c, b, (size_t)r);
    mbedtls_sha256_finish(&c, s); vfs_close(fd);
    for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", s[i]);
    return 0;
}
/* the progress screen: nothing to draw on */
void fb_clear(uint8_t g) { (void)g; }
void fb_rect(int x, int y, int w, int h, int t, uint8_t g) { (void)x; (void)y; (void)w; (void)h; (void)t; (void)g; }
void fb_fill_rect(int x, int y, int w, int h, uint8_t g) { (void)x; (void)y; (void)w; (void)h; (void)g; }
int fb_width(void) { return 1072; }
int fb_height(void) { return 1448; }
int fb_refresh_sync(enum fb_refresh_kind k) { (void)k; return 0; }
const struct pfont *gfx_font(const char *f, int s, bool b) { (void)f; (void)s; (void)b; return NULL; }
int gfx_text_width(const struct pfont *f, const char *s) { (void)f; return (int)strlen(s); }
int gfx_text(int x, int y, const struct pfont *f, const char *s, uint8_t g) { (void)x; (void)y; (void)f; (void)g; return (int)strlen(s); }

static bool file_is(const char *path, const char *want)
{
    char b[512];
    ssize_t n = vfs_read_file(path, b, sizeof(b) - 1);
    if (n < 0) return want == NULL;
    b[n] = 0;
    return want && !strcmp(b, want);
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: %s rootfs.img disk.img kernel.bin [cut]\n", argv[0]); return 2; }
    img = fopen(argv[1], "r+b");
    dsk = fopen(argv[2], "r+b");
    if (!img || !dsk) { perror("open images"); return 2; }
    fseeko(img, 0, SEEK_END); root.sectors = (uint64_t)ftello(img) / 512;
    fseeko(dsk, 0, SEEK_END); disk.sectors = (uint64_t)ftello(dsk) / 512;
    update_test_cut_after_commit = argc > 4 && !strcmp(argv[4], "cut");
    bool download_mode = argc > 6 && !strcmp(argv[4], "download");
    if (download_mode) { served_ini = argv[5]; served_gxu = argv[6]; }
    if (argc > 7) served_releases = argv[7];

    vfs_init();
    struct ext2_fs *fs;
    if (ext2_open_fs(&root, true, &fs)) { fprintf(stderr, "ext2_open_fs failed\n"); return 1; }
    vfs_mount("/", "img", &ext2_ops, fs, false);

    /* Where the update file is downloaded from (0.8.1): never from the
     * redirected, signed address of the .ini (0.7.0 could not download 0.8.0). */
    {
        char out[600];
        const char *req = "https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini";
        update_resolve_url("", req, "glyphexos-0.8.1.gxu", out, sizeof(out));
        CHECK(!strcmp(out, "https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-0.8.1.gxu"),
              "next to the .ini: %s", out);
        update_resolve_url("https://github.com/GlyphexOS/GlyphexOS/releases/download/v0.8.1/glyphexos-0.8.1.gxu", req,
                           "glyphexos-0.8.1.gxu", out, sizeof(out));
        CHECK(!strcmp(out, "https://github.com/GlyphexOS/GlyphexOS/releases/download/v0.8.1/glyphexos-0.8.1.gxu"),
              "the .ini's url wins: %s", out);
        update_resolve_url("", "https://example.org/updates/glyphexos-update.ini?token=a/b", "x.gxu", out, sizeof(out));
        CHECK(!strcmp(out, "https://example.org/updates/x.gxu"), "query ignored: %s", out);
    }
    update_init();
    struct update_info u;
    if (download_mode) {
        update_get(&u);
        CHECK(u.state == UPD_IDLE, "start: state %s (expected idle)", update_state_name(u.state));
        test_online = true;
        host_task_run_sync = 1;
        host_uptime_ms = 226000;                /* the device log: check at 226 s ... */
        CHECK(update_check(true) == 0, "check started");
        host_uptime_ms = 229000;                /* ... automatic download 3 s later */
        update_get(&u);
        CHECK(u.state == UPD_AVAILABLE, "after the check: state %s (expected available) %s",
              update_state_name(u.state), u.error);
        if (served_releases) {
            /* 0.9.0 needs 0.8.0, which needs 0.7.0: this one comes first */
            CHECK(!strcmp(u.latest, "0.7.0") && !strcmp(u.newest, "0.9.0") && u.steps == 3,
                  "the way: next %s, newest %s, %d steps", u.latest, u.newest, u.steps);
            update_start_chain();
            CHECK(update_chain_running(), "going on by itself");
        }
        CHECK(update_download() == 0, "download started");
        update_get(&u);
        CHECK(u.state == UPD_READY, "after the download: state %s (expected ready) %s",
              update_state_name(u.state), u.error);
        /* a second download is refused, the state stays ready */
        CHECK(update_download() < 0, "nothing more to download");
        CHECK(update_notes_cleared >= 2, "update notifications replaced (%d clears: before \"available\" and \"ready\")",
              update_notes_cleared);
        CHECK(notes_available == 1 && notes_ready == 1, "one \"available\" for Check now, one \"ready\" for the download "
              "(%d, %d)", notes_available, notes_ready);
        update_get(&u);
        CHECK(u.state == UPD_READY, "still ready: %s", update_state_name(u.state));
        test_online = false;
        host_task_run_sync = 0;
    }
    update_get(&u);
    CHECK(u.state == UPD_READY, "state %s (expected ready)", update_state_name(u.state));
    char err[200];
    CHECK(update_request_install(err, sizeof(err)) == 0, "request: %s", err);
    update_install_now();
    if (update_test_cut_after_commit) {
        /* the "power cut": nothing renamed yet, the journal is committed */
        CHECK(file_is("/usr/lib/glyphex/lua/ui.lua", "old ui\n"), "ui.lua must still be the old one before the reboot");
        fprintf(stderr, "--- power cut; next boot\n");
        update_test_cut_after_commit = 0;
        update_init();
    }
    if (served_releases) {
        CHECK(update_chain_running() && file_is("/var/lib/glyphex/update/continue", "0.9.0"), "the next start goes on to 0.9.0");
    }
    /* system files */
    CHECK(file_is("/usr/lib/glyphex/lua/ui.lua", "new ui\n"), "ui.lua replaced");
    CHECK(file_is("/usr/share/glyphex/new.txt", "added\n"), "new file added");
    CHECK(file_is("/usr/share/glyphex/old.txt", NULL), "old system file removed");
    CHECK(file_is("/usr/lib/glyphex/lua/ui.lua.gxnew", NULL), "no staged leftovers");
    /* user files untouched, even though the update listed them */
    CHECK(file_is("/home/reader/Books/book.txt", "my book\n"), "user book kept");
    CHECK(file_is("/etc/glyphex.conf", "my settings\n"), "user settings kept");
    CHECK(file_is("/var/lib/glyphex/update/journal", NULL), "journal removed");
    char res[96];
    CHECK(vfs_read_file("/var/lib/glyphex/update/result", res, sizeof(res)) > 0, "result written");
    /* kernel at sector 2048, header at the end of sector 2047 */
    FILE *kf = fopen(argv[3], "rb");
    static uint8_t want[4 << 20], got[4 << 20];
    size_t kn = fread(want, 1, sizeof(want), kf);
    fclose(kf);
    block_read(&disk, 2048, (uint32_t)((kn + 511) / 512), got);
    CHECK(!memcmp(want, got, kn), "kernel written");
    uint8_t hdr[512];
    block_read(&disk, 2047, 1, hdr);
    uint32_t len;
    memcpy(&len, hdr + 504, 4);
    CHECK(hdr[496] == 0xff && hdr[497] == 0xf5 && len == kn, "NTX kernel header");
    vfs_sync_all();
    fprintf(stderr, "%s: %d failure(s), %d error line(s)\n", failures ? "FAILED" : "PASSED", failures, g_log_errors);
    return failures ? 1 : 0;
}
