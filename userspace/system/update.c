/*
 * GlyphexOS - system updates (include/glyphex/update.h, docs/updates.md).
 */
#define LOG_TAG "update"
#include <glyphex/update.h>
#include <glyphex/https.h>
#include <glyphex/notify.h>
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/zip.h>
#include <glyphex/block.h>
#include <glyphex/powermon.h>
#include <glyphex/fb.h>
#include <glyphex/gfx.h>
#include <glyphex/time.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/runtime.h>
#include <glyphex/packages.h>

#include "FreeRTOS.h"
#include "task.h"
#include "mbedtls/sha256.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define DEFAULT_URL   "https://github.com/GlyphexOS/GlyphexOS/releases/latest/download/glyphexos-update.ini"
#define UPD_DIR       GX_STATE_DIR "/update"
#define STATE_FILE    UPD_DIR "/state.ini"
#define JOURNAL       UPD_DIR "/journal"
#define STAGED_KERNEL UPD_DIR "/kernel.bin"
#define RESULT_FILE   UPD_DIR "/result"
#define SYSTEM_LIST   "/usr/share/glyphex/system-files.txt"
#define CHECK_EVERY_S (24u * 3600u)

#define KERNEL_SECTOR 2048u
#define KERNEL_MAX    (9216u * 512u)       /* what the stock U-Boot loads */
static const uint8_t NTX_MAGIC[8] = { 0xff, 0xf5, 0xaf, 0xff, 0x78, 0x56, 0x34, 0x12 };

static struct update_info info;
static char file_name[96], file_url[512], file_sha[65];
static uint32_t notified_version_hash;
static volatile bool busy, install_requested;
static struct https_req dl_req;

/* ------------------------------------------------------------ helpers */

int version_compare(const char *a, const char *b)
{
    while (*a || *b) {
        while (*a && !isdigit((unsigned char)*a)) a++;
        while (*b && !isdigit((unsigned char)*b)) b++;
        if (!*a || !*b) return *a ? 1 : *b ? -1 : 0;
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

const char *update_state_name(enum update_state s)
{
    static const char *const n[] = { "idle", "checking", "up_to_date", "available", "downloading", "ready",
                                     "installing", "failed" };
    return (unsigned)s < sizeof(n) / sizeof(n[0]) ? n[s] : "idle";
}

static uint32_t hash32(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }

/* "key = value" lines; returns a pointer into a static copy of the value */
static bool ini_get(const char *text, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key);
    for (const char *l = text; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        while (*l == ' ' || *l == '\t') l++;
        if (strncasecmp(l, key, kl)) continue;
        const char *p = l + kl;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '=') continue;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        size_t len = strcspn(p, "\r\n");
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len >= n) len = n - 1;
        memcpy(out, p, len);
        out[len] = 0;
        return true;
    }
    if (n) out[0] = 0;
    return false;
}

static void save_state(void)
{
    char b[1400];
    int n = ksnprintf(b, sizeof(b), "last_check = %lu\nnotified = %lu\nlatest = %s\nname = %s\nfile = %s\nurl = %s\n"
                      "sha256 = %s\nsize = %lld\n", (unsigned long)info.last_check, (unsigned long)notified_version_hash,
                      info.latest, info.name, file_name, file_url, file_sha, (long long)info.size);
    vfs_mkdir_p(UPD_DIR, 0755);
    vfs_write_file(STATE_FILE, b, (size_t)n, false);
}

static void load_state(void)
{
    char *b = malloc(2048);
    if (!b) return;
    ssize_t n = vfs_read_file(STATE_FILE, b, 2047);
    if (n > 0) {
        b[n] = 0;
        char v[512];
        if (ini_get(b, "last_check", v, sizeof(v))) info.last_check = (uint32_t)strtoul(v, NULL, 10);
        if (ini_get(b, "notified", v, sizeof(v))) notified_version_hash = (uint32_t)strtoul(v, NULL, 10);
        ini_get(b, "latest", info.latest, sizeof(info.latest));
        ini_get(b, "name", info.name, sizeof(info.name));
        ini_get(b, "file", file_name, sizeof(file_name));
        ini_get(b, "url", file_url, sizeof(file_url));
        ini_get(b, "sha256", file_sha, sizeof(file_sha));
        if (ini_get(b, "size", v, sizeof(v))) info.size = strtoll(v, NULL, 10);
    }
    free(b);
    if (info.latest[0] && version_compare(info.latest, GLYPHEX_VERSION) > 0) {
        char path[200];
        ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
        struct stat st;
        info.state = (file_name[0] && vfs_stat(path, &st) == 0 && st.st_size == info.size) ? UPD_READY : UPD_AVAILABLE;
    }
}

void update_get(struct update_info *out)
{
    *out = info;
    ksnprintf(out->current, sizeof(out->current), "%s", GLYPHEX_VERSION);
    if (info.state == UPD_DOWNLOADING) { out->done = dl_req.done; if (dl_req.total > 0) out->size = dl_req.total; }
}

static void notify_available(void)
{
    char title[96], body[400];
    ksnprintf(title, sizeof(title), "GlyphexOS %s is available", info.latest);
    ksnprintf(body, sizeof(body), "%s%sTap to see what is new and update. Your books, apps and settings stay as they are.",
              info.notes, info.notes[0] ? " " : "");
    notify_post("org.glyphex.system", "GlyphexOS", title, body, "app:org.glyphex.store updates");
}

/* ------------------------------------------------------------ app updates */

static uint32_t notified_apps_hash;

/* The App Store's sources (docs/sdk/app-repositories.md): the official one
 * plus the enabled ones in the store's repos.ini. An installed app counts
 * only for the source it was installed from (origins.tsv; the official one
 * when unknown). A notification when there are newer versions. */
#define STORE_DATA "/.local/share/org.glyphex.store"
#define OFFICIAL_STORE "https://raw.githubusercontent.com/GlyphexOS/apps/main/"

static char *read_small(const char *path, size_t max)
{
    char *b = malloc(max + 1);
    ssize_t n = b ? vfs_read_file(path, b, max) : -1;
    if (n < 0) { free(b); return NULL; }
    b[n] = 0;
    return b;
}

static void origin_of(const char *origins, const char *id, char *out, size_t n)
{
    out[0] = 0;
    size_t il = strlen(id);
    for (const char *l = origins; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL)
        if (!strncmp(l, id, il) && l[il] == '\t') {
            const char *u = l + il + 1;
            ksnprintf(out, n, "%.*s", (int)strcspn(u, "\r\n"), u);
            return;
        }
}

static int check_source(const char *base, bool official, const char *origins, char *names, size_t nn, uint32_t *h)
{
    char url[400];
    ksnprintf(url, sizeof(url), "%sindex.ini", base);
    struct https_req rq = { .url = url, .max_body = 2u << 20, .accept = "text/plain, */*" };
    if (https_get(&rq) < 0) return 0;
    int n = 0;
    char id[64] = "", org[400];
    for (char *l = rq.body, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (*l == '[') {
            char *e = strchr(l, ']');
            ksnprintf(id, sizeof(id), "%.*s", e ? (int)(e - l - 1) : 0, l + 1);
            if (!strcmp(id, "repository")) id[0] = 0;
        } else if (id[0] && !strncmp(l, "version", 7) && strchr(l, '=')) {
            char *v = strchr(l, '=') + 1;
            while (*v == ' ') v++;
            v[strcspn(v, " \r\t")] = 0;
            const struct package *p = packages_find(id);
            origin_of(origins, id, org, sizeof(org));
            bool mine = org[0] ? !strcmp(org, base) : official;
            if (p && !p->system && mine && version_compare(v, p->version) > 0) {
                n++;
                if (strlen(names) + strlen(p->name) + 3 < nn) { if (names[0]) strcat(names, ", "); strcat(names, p->name); }
                *h = (*h ^ hash32(id) ^ hash32(v)) * 16777619u;
            }
            id[0] = 0;
        }
    }
    free(rq.body);
    return n;
}

static void check_app_updates(void)
{
    char path[160];
    ksnprintf(path, sizeof(path), "%s" STORE_DATA "/repos.ini", gx_home());
    char *repos = read_small(path, 32768);
    ksnprintf(path, sizeof(path), "%s" STORE_DATA "/origins.tsv", gx_home());
    char *origins = read_small(path, 65536);
    int n = 0;
    char names[160] = "";
    uint32_t h = 2166136261u;
    /* sections of repos.ini: [name] url = ..., enabled = yes|no, official = yes */
    bool official_on = true, enabled = true, official = false;
    char url[400] = "";
    #define FLUSH_SECTION() do { \
        if (url[0]) { \
            if (official) official_on = enabled; \
            else if (enabled) n += check_source(url, false, origins ? origins : "", names, sizeof(names), &h); \
        } \
        url[0] = 0; enabled = true; official = false; } while (0)
    for (char *l = repos, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n');
        if (nl) *nl++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        char v[400];
        if (*l == '[') FLUSH_SECTION();
        else if (*l == '#' || *l == ';') continue;
        else if (ini_get(l, "url", v, sizeof(v))) ksnprintf(url, sizeof(url), "%s", v);
        else if (ini_get(l, "enabled", v, sizeof(v))) enabled = strcmp(v, "no") && strcmp(v, "0") && strcmp(v, "false");
        else if (ini_get(l, "official", v, sizeof(v))) official = true;
    }
    FLUSH_SECTION();
    #undef FLUSH_SECTION
    if (official_on)
        n += check_source(config_get("store.url", OFFICIAL_STORE), true, origins ? origins : "", names, sizeof(names), &h);
    free(repos);
    free(origins);
    LOGI("app updates: %d", n);
    if (n && h != notified_apps_hash) {
        notified_apps_hash = h;
        char t[96], b[300];
        if (n == 1) ksnprintf(t, sizeof(t), "An update for %s", names);
        else ksnprintf(t, sizeof(t), "Updates for %d apps", n);
        ksnprintf(b, sizeof(b), "%s. Tap to update them in the App Store.", names);
        notify_post("org.glyphex.system", "GlyphexOS", t, b, "app:org.glyphex.store updates");
    }
}

/* ------------------------------------------------------------ check */

static void check_task(void *arg)
{
    bool by_user = (bool)(uintptr_t)arg;
    const char *url = config_get("update.url", DEFAULT_URL);
    struct https_req rq = { .url = url, .max_body = 16384, .accept = "text/plain, */*" };
    LOGI("checking for a new version (%s)", url);
    if (https_get(&rq) < 0) {
        ksnprintf(info.error, sizeof(info.error), "%s", rq.status == 404 ? "No release has been published yet." : rq.err);
        info.state = UPD_FAILED;
        LOGW("check failed: %s", info.error);
        goto done;
    }
    char v[512];
    ini_get(rq.body, "version", info.latest, sizeof(info.latest));
    ini_get(rq.body, "name", info.name, sizeof(info.name));
    ini_get(rq.body, "notes", info.notes, sizeof(info.notes));
    ini_get(rq.body, "file", file_name, sizeof(file_name));
    ini_get(rq.body, "sha256", file_sha, sizeof(file_sha));
    info.size = ini_get(rq.body, "size", v, sizeof(v)) ? strtoll(v, NULL, 10) : -1;
    if (!ini_get(rq.body, "url", file_url, sizeof(file_url)) && file_name[0]) {
        /* the update file next to the .ini (same release) */
        ksnprintf(file_url, sizeof(file_url), "%s", rq.final_url[0] ? rq.final_url : url);
        char *sl = strrchr(file_url, '/');
        if (sl) ksnprintf(sl + 1, sizeof(file_url) - (size_t)(sl + 1 - file_url), "%s", file_name);
    }
    char min[24];
    ini_get(rq.body, "min_version", min, sizeof(min));
    info.last_check = (uint32_t)time_wallclock();
    if (!info.latest[0] || !file_name[0] || strlen(file_sha) != 64 || strchr(file_name, '/')) {
        ksnprintf(info.error, sizeof(info.error), "The update information is incomplete.");
        info.state = UPD_FAILED;
        LOGE("bad update information: %.200s", rq.body);
    } else if (version_compare(info.latest, GLYPHEX_VERSION) <= 0) {
        info.state = UPD_UP_TO_DATE;
        info.error[0] = 0;
        LOGI("up to date (%s, latest %s)", GLYPHEX_VERSION, info.latest);
    } else if (min[0] && version_compare(GLYPHEX_VERSION, min) < 0) {
        info.state = UPD_FAILED;
        ksnprintf(info.error, sizeof(info.error), "GlyphexOS %s needs %s or newer first: flash it from a computer.",
                  info.latest, min);
    } else {
        info.state = UPD_AVAILABLE;
        info.error[0] = 0;
        LOGI("GlyphexOS %s is available (%lld bytes, %s)", info.latest, (long long)info.size, file_url);
        if (!by_user && notified_version_hash != hash32(info.latest)) {
            notified_version_hash = hash32(info.latest);
            notify_available();
        }
    }
    save_state();
done:
    free(rq.body);
    if (!by_user) check_app_updates();
    busy = false;
    struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "system.update");
    session_broadcast(&ev);
    vTaskDelete(NULL);
}

int update_check(bool by_user)
{
    if (busy) return 0;
    if (!https_online()) {
        ksnprintf(info.error, sizeof(info.error), "Connect to Wi-Fi to check for updates.");
        if (by_user) info.state = UPD_FAILED;
        return -1;
    }
    busy = true;
    info.state = UPD_CHECKING;
    if (xTaskCreate(check_task, "update", 6144, (void *)(uintptr_t)by_user, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        busy = false;
        info.state = UPD_FAILED;
        return -1;
    }
    return 0;
}

void update_tick(void)
{
    static uint32_t next_try_ms;
    if (busy || (int32_t)(uptime_ms() - next_try_ms) < 0) return;
    next_try_ms = uptime_ms() + 60000;
    if (!settings_get_int("system.update_auto", 1) || !https_online() || !time_wallclock_valid()) return;
    uint32_t now = (uint32_t)time_wallclock();
    if (info.last_check && now - info.last_check < CHECK_EVERY_S) return;
    update_check(false);
}

/* ------------------------------------------------------------ download */

static void download_task(void *arg)
{
    (void)arg;
    char path[200];
    ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
    memset(&dl_req, 0, sizeof(dl_req));
    dl_req.url = file_url;
    dl_req.to_file = path;
    dl_req.sha256 = file_sha;
    info.done = 0;
    if (https_get(&dl_req) == 0) {
        info.state = UPD_READY;
        info.error[0] = 0;
        LOGI("GlyphexOS %s downloaded and verified (%lld bytes)", info.latest, (long long)dl_req.done);
        char t[96];
        ksnprintf(t, sizeof(t), "GlyphexOS %s is ready to install", info.latest);
        notify_post("org.glyphex.system", "GlyphexOS", t, "Tap to install it. It takes a minute and the reader restarts.",
                    "app:org.glyphex.store updates");
    } else {
        info.state = UPD_FAILED;
        ksnprintf(info.error, sizeof(info.error), "Download failed: %s", dl_req.err);
    }
    busy = false;
    struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "system.update");
    session_broadcast(&ev);
    vTaskDelete(NULL);
}

int update_download(void)
{
    if (busy || (info.state != UPD_AVAILABLE && info.state != UPD_FAILED) || !file_name[0]) return -1;
    if (!https_online()) { ksnprintf(info.error, sizeof(info.error), "Connect to Wi-Fi first."); return -1; }
    struct vfs_statfs fs;
    if (vfs_statfs("/", &fs) == 0 && info.size > 0 &&
        fs.blocks_free * fs.block_size < (uint64_t)info.size * 3 + (8u << 20)) {
        ksnprintf(info.error, sizeof(info.error), "Not enough free space on the card (needs %lld MB).",
                  (long long)(info.size * 3 / 1048576 + 8));
        info.state = UPD_FAILED;
        return -1;
    }
    busy = true;
    info.state = UPD_DOWNLOADING;
    vfs_mkdir_p(UPD_DIR, 0755);
    if (xTaskCreate(download_task, "update-dl", 6144, NULL, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        busy = false;
        info.state = UPD_FAILED;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ install */

int update_request_install(char *err, size_t errlen)
{
    if (info.state != UPD_READY) { ksnprintf(err, errlen, "No update has been downloaded."); return -1; }
    struct pm_status st;
    if (powermon_status(&st) && st.valid && st.percent < 20 && !st.charging && !st.usb) {
        ksnprintf(err, errlen, "The battery is at %d%%. Charge it to at least 20%% or connect the cable first.", st.percent);
        return -1;
    }
    install_requested = true;
    return 0;
}

bool update_install_requested(void) { return install_requested; }

static void screen(const char *title, const char *line, int pct)
{
    int w = fb_width(), h = fb_height();
    fb_clear(GRAY_WHITE);
    const struct pfont *big = gfx_font("sans", 48, true), *mid = gfx_font("sans", 30, false);
    int y = h / 2 - 180;
    gfx_text((w - gfx_text_width(big, title)) / 2, y, big, title, GRAY_BLACK);
    if (line) gfx_text((w - gfx_text_width(mid, line)) / 2, y + 100, mid, line, GRAY_BLACK);
    const char *warn = "Do not switch the reader off.";
    gfx_text((w - gfx_text_width(mid, warn)) / 2, y + 150, mid, warn, 0x55);
    if (pct >= 0) {
        int bw = w - 240, bx = 120, by = y + 240;
        fb_rect(bx, by, bw, 40, 3, GRAY_BLACK);
        fb_fill_rect(bx + 6, by + 6, (bw - 12) * pct / 100, 28, GRAY_BLACK);
    }
    fb_refresh_sync(pct <= 0 ? FB_FULL : FB_TEXT);
}

/* write data to path.gxnew (mkdir -p) */
static int write_new(const char *path, const void *d, size_t n)
{
    char tmp[300], dir[300];
    ksnprintf(tmp, sizeof(tmp), "%s.gxnew", path);
    ksnprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl && sl != dir) { *sl = 0; vfs_mkdir_p(dir, 0755); }
    return vfs_write_file(tmp, d, n, false);
}

static void sha_hex(const void *d, size_t n, char out[65])
{
    unsigned char s[32];
    mbedtls_sha256(d, n, s, 0);
    for (int i = 0; i < 32; i++) ksnprintf(out + 2 * i, 3, "%02x", s[i]);
}

static int write_kernel(const uint8_t *k, size_t n, char *err, size_t errlen)
{
    if (n < 64 || n > KERNEL_MAX) { ksnprintf(err, errlen, "the new kernel has a bad size (%u bytes)", (unsigned)n); return -1; }
    struct blockdev *disk = blockdev_find("mmcblk0");
    if (!disk) { ksnprintf(err, errlen, "no SD card device"); return -1; }
    uint32_t sectors = (uint32_t)((n + 511) / 512);
    uint8_t *buf = calloc(sectors, 512), *back = malloc((size_t)sectors * 512);
    if (!buf || !back) { free(buf); free(back); ksnprintf(err, errlen, "out of memory"); return -1; }
    memcpy(buf, k, n);
    /* already there? (an update without a kernel change, or a resumed install) */
    if (block_read(disk, KERNEL_SECTOR, sectors, back) == 0 && !memcmp(buf, back, (size_t)sectors * 512)) {
        LOGI("kernel unchanged (%u bytes)", (unsigned)n);
        free(buf); free(back);
        return 0;
    }
    int r = -1;
    for (int attempt = 0; attempt < 3 && r < 0; attempt++) {
        LOGI("writing the kernel (%u bytes at sector %u), attempt %d", (unsigned)n, KERNEL_SECTOR, attempt + 1);
        if (block_write(disk, KERNEL_SECTOR, sectors, buf) < 0) continue;
        if (block_read(disk, KERNEL_SECTOR, sectors, back) < 0 || memcmp(buf, back, (size_t)sectors * 512)) {
            LOGE("kernel read-back differs");
            continue;
        }
        r = 0;
    }
    if (r == 0) {
        /* NTX header in the last 16 bytes of the sector before the kernel (tools/mksdimage.py) */
        uint8_t hdr[512];
        if (block_read(disk, KERNEL_SECTOR - 1, 1, hdr) == 0) {
            memcpy(hdr + 496, NTX_MAGIC, 8);
            uint32_t len = (uint32_t)n, zero = 0;
            memcpy(hdr + 504, &len, 4);
            memcpy(hdr + 508, &zero, 4);
            block_write(disk, KERNEL_SECTOR - 1, 1, hdr);
        }
    } else {
        ksnprintf(err, errlen, "the kernel could not be written to the card");
    }
    free(buf);
    free(back);
    return r;
}

/* Finish a committed install: rename every staged file, delete what the new
 * system no longer has, write the kernel, clean up. */
static int apply_journal(char *err, size_t errlen)
{
    char *j = malloc(512 * 1024);
    if (!j) { ksnprintf(err, errlen, "out of memory"); return -1; }
    ssize_t n = vfs_read_file(JOURNAL, j, 512 * 1024 - 1);
    if (n <= 0) { free(j); ksnprintf(err, errlen, "no journal"); return -1; }
    j[n] = 0;
    if (!strstr(j, "\ncommit\n")) {
        /* not committed: throw the staged files away, the old system stays */
        for (char *l = j, *nl; l && *l; l = nl) {
            nl = strchr(l, '\n'); if (nl) *nl++ = 0;
            if (!strncmp(l, "file ", 5)) { char t[300]; ksnprintf(t, sizeof(t), "%s.gxnew", l + 5); vfs_unlink(t); }
        }
        vfs_unlink(JOURNAL);
        free(j);
        ksnprintf(err, errlen, "an unfinished update was discarded");
        return -1;
    }
    char version[24] = "";
    int files = 0, removed = 0;
    for (char *l = j, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        if (!strncmp(l, "version ", 8)) ksnprintf(version, sizeof(version), "%s", l + 8);
        else if (!strncmp(l, "file ", 5)) {
            char t[300];
            ksnprintf(t, sizeof(t), "%s.gxnew", l + 5);
            struct stat st;
            if (vfs_stat(t, &st) == 0) {
                vfs_unlink(l + 5);
                if (vfs_rename(t, l + 5) < 0) LOGE("cannot move %s into place", l + 5);
                else files++;
            }
        } else if (!strncmp(l, "remove ", 7)) {
            if (vfs_unlink(l + 7) == 0) removed++;
        }
    }
    free(j);
    vfs_sync_all();
    LOGI("system files in place: %d written, %d removed", files, removed);
    /* the kernel last */
    struct stat st;
    if (vfs_stat(STAGED_KERNEL, &st) == 0) {
        uint8_t *k = malloc((size_t)st.st_size);
        ssize_t kn = k ? vfs_read_file(STAGED_KERNEL, k, (size_t)st.st_size) : -1;
        int r = kn > 0 ? write_kernel(k, (size_t)kn, err, errlen) : -1;
        free(k);
        if (r < 0) return -1;              /* the journal stays: retried at the next boot */
        vfs_unlink(STAGED_KERNEL);
    }
    char res[96];
    int rl = ksnprintf(res, sizeof(res), "%s\n%s\n", GLYPHEX_VERSION, version);
    vfs_write_file(RESULT_FILE, res, (size_t)rl, false);
    vfs_unlink(JOURNAL);
    vfs_sync_all();
    LOGI("update to %s complete", version);
    return 0;
}

void update_install_now(void)
{
    install_requested = false;
    char err[200] = "";
    char path[200];
    ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
    LOGI("installing GlyphexOS %s from %s", info.latest, path);
    info.state = UPD_INSTALLING;
    screen("Updating GlyphexOS", "Checking the update…", 0);
    char sum[65];
    struct zip *z = NULL;
    char *manifest = NULL, *journal = NULL;
    size_t jlen = 0, jcap = 0;
    if (https_sha256_file(path, sum) < 0 || strcasecmp(sum, file_sha)) {
        ksnprintf(err, sizeof(err), "The update file is damaged. Download it again.");
        vfs_unlink(path);
        goto fail;
    }
    z = zip_open(path, err, sizeof(err));
    if (!z) goto fail;
    size_t mlen;
    manifest = zip_read_name(z, "manifest.txt", &mlen);
    char *uini = zip_read_name(z, "update.ini", NULL);
    char kernel_sha[65] = "";
    if (uini) { ini_get(uini, "kernel_sha256", kernel_sha, sizeof(kernel_sha)); free(uini); }
    if (!manifest) { ksnprintf(err, sizeof(err), "The update has no file list."); goto fail; }
    /* count */
    int total = 0, done = 0;
    for (char *p = manifest; (p = strchr(p, '\n')); p++) total++;
    jcap = 64 * 1024;
    journal = malloc(jcap);
    if (!journal) { ksnprintf(err, sizeof(err), "out of memory"); goto fail; }
    jlen = (size_t)ksnprintf(journal, jcap, "version %s\n", info.latest);
    /* 1. stage every file next to its target, verified */
    int last_pct = -1;
    for (char *l = manifest, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        char hash[65], rel[256];
        unsigned long size;
        char *sp1 = strchr(l, ' '), *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        if (!sp1 || !sp2 || sp1 - l != 64) continue;
        memcpy(hash, l, 64); hash[64] = 0;
        size = strtoul(sp1 + 1, NULL, 10);
        ksnprintf(rel, sizeof(rel), "%s", sp2 + 1);
        /* system paths only: never the user's home, settings or state */
        if (rel[0] == '/' || strstr(rel, "..") || !strncmp(rel, "home/", 5) || !strncmp(rel, "var/", 4) ||
            !strcmp(rel, "etc/glyphex.conf") || !strcmp(rel, "etc/hostname") || !strcmp(rel, "etc/fstab")) {
            LOGW("skipping %s (not a system file)", rel);
            continue;
        }
        char zname[280];
        ksnprintf(zname, sizeof(zname), "files/%s", rel);
        size_t n;
        void *d = zip_read_name(z, zname, &n);
        char got[65];
        if (!d) { ksnprintf(err, sizeof(err), "%s is missing from the update", rel); goto fail; }
        sha_hex(d, n, got);
        if (n != size || strcmp(got, hash)) { free(d); ksnprintf(err, sizeof(err), "%s is damaged in the update", rel); goto fail; }
        char dest[300];
        ksnprintf(dest, sizeof(dest), "/%s", rel);
        int r = write_new(dest, d, n);
        free(d);
        if (r < 0) { ksnprintf(err, sizeof(err), "cannot write %s (card full?)", dest); goto fail; }
        if (jlen + strlen(dest) + 8 >= jcap) {
            char *nj = realloc(journal, jcap * 2);
            if (!nj) { ksnprintf(err, sizeof(err), "out of memory"); goto fail; }
            journal = nj; jcap *= 2;
        }
        jlen += (size_t)ksnprintf(journal + jlen, jcap - jlen, "file %s\n", dest);
        done++;
        int pct = 5 + done * 80 / (total ? total : 1);
        if (pct / 10 != last_pct / 10) { last_pct = pct; screen("Updating GlyphexOS", "Copying the new system…", pct); }
        vfs_write_file(JOURNAL, journal, jlen, false);   /* staged files are listed before they can be left behind */
    }
    /* 2. files of the old system the new one no longer has */
    {
        char *old = malloc(512 * 1024);
        ssize_t on = old ? vfs_read_file(SYSTEM_LIST, old, 512 * 1024 - 1) : -1;
        if (on > 0) {
            old[on] = 0;
            for (char *l = old, *nl; l && *l; l = nl) {
                nl = strchr(l, '\n'); if (nl) *nl++ = 0;
                if (!*l || l[0] != '/') continue;
                char key[300];
                ksnprintf(key, sizeof(key), "file %s\n", l);
                if (!strstr(journal, key) && strncmp(l, "/home/", 6) && strncmp(l, "/var/", 5) && strcmp(l, SYSTEM_LIST)) {
                    if (jlen + strlen(l) + 10 >= jcap) break;
                    jlen += (size_t)ksnprintf(journal + jlen, jcap - jlen, "remove %s\n", l);
                }
            }
        }
        free(old);
        /* the new list of system files */
        char *list = malloc(jlen + 1);
        if (list) {
            size_t ll = 0;
            for (char *l = journal; l && *l; ) {
                char *nl = strchr(l, '\n');
                if (!strncmp(l, "file ", 5)) {
                    size_t k = (size_t)((nl ? nl : l + strlen(l)) - (l + 5));
                    memcpy(list + ll, l + 5, k); ll += k; list[ll++] = '\n';
                }
                l = nl ? nl + 1 : NULL;
            }
            write_new(SYSTEM_LIST, list, ll);
            jlen += (size_t)ksnprintf(journal + jlen, jcap - jlen, "file %s\n", SYSTEM_LIST);
            free(list);
        }
    }
    /* 3. the kernel, staged */
    {
        size_t kn;
        void *k = zip_read_name(z, "kernel.bin", &kn);
        if (k) {
            char got[65];
            sha_hex(k, kn, got);
            if (kernel_sha[0] && strcmp(got, kernel_sha)) { free(k); ksnprintf(err, sizeof(err), "the new kernel is damaged"); goto fail; }
            if (kn > KERNEL_MAX) { free(k); ksnprintf(err, sizeof(err), "the new kernel is too large"); goto fail; }
            int r = vfs_write_file(STAGED_KERNEL, k, kn, false);
            free(k);
            if (r < 0) { ksnprintf(err, sizeof(err), "cannot stage the kernel"); goto fail; }
        }
    }
    zip_close(z); z = NULL;
    /* 4. commit: from here on the install is finished even after a power cut */
    jlen += (size_t)ksnprintf(journal + jlen, jcap - jlen, "commit\n");
    if (vfs_write_file(JOURNAL, journal, jlen, false) < 0) { ksnprintf(err, sizeof(err), "cannot write the journal"); goto fail; }
    vfs_sync_all();
    free(journal); journal = NULL;
    free(manifest); manifest = NULL;
#ifdef UPDATE_TEST
    {   /* tools/tests/update_test.c: a power cut right after the commit */
        extern int update_test_cut_after_commit;
        if (update_test_cut_after_commit) return;
    }
#endif
    screen("Updating GlyphexOS", "Installing…", 90);
    if (apply_journal(err, sizeof(err)) < 0) {
        screen("Update not finished", err, -1);
        LOGE("install: %s (the journal stays; the next start retries)", err);
        msleep(8000);
        return;
    }
    vfs_unlink(path);
    vfs_unlink(STATE_FILE);
    screen("GlyphexOS updated", "Restarting…", 100);
    msleep(1500);
    return;                                 /* the caller restarts */
fail:
    if (z) zip_close(z);
    free(manifest);
    if (journal) {
        /* not committed: remove what was staged */
        for (char *l = journal, *nl; l && *l; l = nl) {
            nl = strchr(l, '\n'); if (nl) *nl++ = 0;
            if (!strncmp(l, "file ", 5)) { char t[300]; ksnprintf(t, sizeof(t), "%s.gxnew", l + 5); vfs_unlink(t); }
        }
        free(journal);
    }
    vfs_unlink(JOURNAL);
    vfs_unlink(STAGED_KERNEL);
    info.state = UPD_FAILED;
    ksnprintf(info.error, sizeof(info.error), "%s", err[0] ? err : "the update failed");
    LOGE("install failed: %s (nothing was changed)", info.error);
    screen("Update failed", info.error, -1);
    msleep(6000);
}

/* ------------------------------------------------------------ boot */

void update_init(void)
{
    struct stat st;
    if (vfs_stat(JOURNAL, &st) == 0) {
        LOGW("an update was interrupted: finishing it");
        char err[160];
        if (apply_journal(err, sizeof(err)) < 0) LOGE("could not finish the update: %s", err);
    }
    load_state();
}

void update_boot_notice(void)
{
    char b[96];
    ssize_t n = vfs_read_file(RESULT_FILE, b, sizeof(b) - 1);
    if (n <= 0) return;
    b[n] = 0;
    vfs_unlink(RESULT_FILE);
    char *nl = strchr(b, '\n');
    const char *to = nl ? nl + 1 : "";
    char ver[24];
    ksnprintf(ver, sizeof(ver), "%.*s", (int)strcspn(to, "\n"), to);
    char t[96];
    ksnprintf(t, sizeof(t), "GlyphexOS was updated to %s", ver[0] ? ver : GLYPHEX_VERSION);
    notify_post("org.glyphex.system", "GlyphexOS", t, "Your books, apps and settings were kept.", "");
}
