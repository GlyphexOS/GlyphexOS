/*
 * GlyphexOS - system updates (include/glyphex/update.h, docs/updates.md).
 */
#define LOG_TAG "update"
#include <glyphex/vpn.h>
#include <glyphex/update.h>
#include <glyphex/i18n.h>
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
#include <glyphex/wifi.h>
#include <glyphex/usbms.h>
#include <glyphex/paths.h>

#include "FreeRTOS.h"
#include "task.h"
#include "mbedtls/sha256.h"

#include <ctype.h>
#include <stddef.h>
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
#define WHATS_NEW     UPD_DIR "/whats-new"
#define NOTICES_SEEN  UPD_DIR "/notices-seen"
#define NOTICES_WAIT  UPD_DIR "/notices-pending"
#define KNOWN_APPS    UPD_DIR "/known-apps"
#define CHAIN_FILE    UPD_DIR "/continue"
#define DEFAULT_RELEASES "https://raw.githubusercontent.com/GlyphexOS/GlyphexOS/main/releases.ini"
#define DEFAULT_NOTICES "https://raw.githubusercontent.com/GlyphexOS/GlyphexOS/main/notices.ini"
#define WAKE_MIN_GAP_S  (30u * 60u)        /* a wake-up checks only if the last check is this old */
#define WIFI_WAIT_MS    75000u             /* background Wi-Fi: give up when not online by then */

bool proc_is_open(const char *pkg_id);     /* userspace/runtime/runtime.c */

#define KERNEL_SECTOR 2048u
#define KERNEL_MAX    (9216u * 512u)       /* what the stock U-Boot loads */
static const uint8_t NTX_MAGIC[8] = { 0xff, 0xf5, 0xaf, 0xff, 0x78, 0x56, 0x34, 0x12 };

static struct update_info info;
static char file_name[96], file_url[512], file_sha[65];
static uint32_t notified_version_hash;
static volatile bool busy, install_requested;
static struct https_req dl_req;
static bool chain;                       /* going on to the newest version by itself */
static volatile bool dl_stalled;          /* the watchdog in update_tick cancelled a stalled attempt */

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
    if (n > 0 && (size_t)n < sizeof(b))
        n += ksnprintf(b + n, sizeof(b) - (size_t)n, "newest = %s\nsteps = %d\n", info.newest, info.steps);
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
        ini_get(b, "newest", info.newest, sizeof(info.newest));
        if (ini_get(b, "steps", v, sizeof(v))) info.steps = atoi(v);
    }
    free(b);
    struct stat cs;
    chain = vfs_stat(CHAIN_FILE, &cs) == 0;
    if (info.latest[0] && version_compare(info.latest, GLYPHEX_VERSION) > 0) {
        char path[200];
        ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
        struct stat st;
        info.state = (file_name[0] && vfs_stat(path, &st) == 0 && st.st_size == info.size) ? UPD_READY : UPD_AVAILABLE;
    }
}

static uint32_t interval_s(void);
static uint32_t last_attempt_ms;
static bool first_tick_done;
/* "Check now" with Wi-Fi off: asked for, Wi-Fi is being switched on. Shown as
 * checking until there is an answer (not as the result of the last check). */
static volatile bool user_check;

void update_get(struct update_info *out)
{
    *out = info;
    if (user_check) out->state = UPD_CHECKING;
    ksnprintf(out->current, sizeof(out->current), "%s", GLYPHEX_VERSION);
    out->next_check_s = -1;
    if (settings_get_int("system.update_auto", 1) && first_tick_done) {
        int32_t left = (int32_t)(interval_s() - (uptime_ms() - last_attempt_ms) / 1000u);
        out->next_check_s = left < 0 ? 0 : left;
    }
    if (info.state == UPD_DOWNLOADING) { out->done = dl_req.done; if (dl_req.total > 0) out->size = dl_req.total; }
}

static void add_waiting_notice(const char *id, const char *level, const char *title, const char *body,
                               const char *action);

static void forget_update_notices(void);

static void notify_available(void)
{
    char title[96], body[400];
    bool critical = !strcmp(info.importance, "critical"), recommended = !strcmp(info.importance, "recommended");
    if (critical) ksnprintf(title, sizeof(title), T("Important update: GlyphexOS %s"), info.latest);
    else if (recommended) ksnprintf(title, sizeof(title), T("GlyphexOS %s is available (recommended)"), info.latest);
    else ksnprintf(title, sizeof(title), T("GlyphexOS %s is available"), info.latest);
    ksnprintf(body, sizeof(body), "%s%s%s%s%s", info.backup ? T("Back up your files before installing it. ") : "",
              info.notice, info.notice[0] ? " " : "", info.notice[0] ? "" : info.notes,
              info.notice[0] || info.notes[0] ? T(" Tap for details.") : T("Tap to see what is new and update."));
    notify_clear_action("org.glyphex.system", "system:update");      /* one update notification at a time */
    notify_post("org.glyphex.system", "GlyphexOS", title, body, "system:update");
    /* the home manager shows releases that matter in a banner as well */
    if (critical || info.backup || info.notice[0]) {
        char id[48];
        ksnprintf(id, sizeof(id), "release-%s", info.latest);
        add_waiting_notice(id, critical ? "urgent" : "important", title, body, "system:update");
    }
}

/* ------------------------------------------------------------ app updates */

static uint32_t notified_apps_hash;

/* The App Store's sources (docs/sdk/app-repositories.md): the official one
 * plus the enabled ones in the store's repos.ini. An installed app counts
 * only for the source it was installed from (origins.tsv; the official one
 * when unknown). A notification when there are newer versions; with
 * update.apps_install = auto they are installed right away (apps that are
 * not open; verified against the catalogue's SHA-256). */
#define STORE_DATA "/.local/share/org.glyphex.store"
#define OFFICIAL_STORE "https://raw.githubusercontent.com/GlyphexOS/apps/main/"
#define APP_CAND_MAX 16

struct app_cand {
    char id[64], name[48], version[24], url[480], sha[65], changes[200];
    int64_t size;
};
static struct app_cand cands[APP_CAND_MAX];
static int ncands;
static volatile int apps_installed;           /* by the last check: the init task rescans */
static char apps_installed_names[200], apps_installed_changes[300];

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

/* one [section] of an index.ini, collected while parsing */
struct sect { char id[64], name[48], version[24], file[300], sha[65], changes[200], min_system[24], description[200]; int64_t size; };

/* Apps that appeared in the App Store since the last look (setting
 * update.new_apps). The first look only remembers what is there. */
static char *known_apps;                    /* "\nid\nid\n", NULL: never looked */
static char new_names[160], new_first[64], new_text[220];
static int  new_count;
static bool known_changed, first_look;

static void note_app(const struct sect *e)
{
    char key[72];
    ksnprintf(key, sizeof(key), "\n%s\n", e->id);
    if (known_apps && strstr(known_apps, key)) return;
    size_t l = known_apps ? strlen(known_apps) : 0;
    char *nk = realloc(known_apps, l + strlen(e->id) + 3);
    if (!nk) return;
    if (!l) { nk[0] = '\n'; nk[1] = 0; l = 1; }
    ksnprintf(nk + l, strlen(e->id) + 2, "%s\n", e->id);
    known_apps = nk;
    known_changed = true;
    if (first_look || packages_find(e->id)) return;
    if (e->min_system[0] && version_compare(GLYPHEX_VERSION, e->min_system) < 0) return;
    if (!new_count++) {
        ksnprintf(new_first, sizeof(new_first), "%s", e->id);
        ksnprintf(new_text, sizeof(new_text), "%s", e->description);
    }
    size_t k = strlen(new_names);
    ksnprintf(new_names + k, sizeof(new_names) - k, "%s%s", k ? ", " : "", e->name[0] ? e->name : e->id);
}

static void tell_new_apps(void)
{
    if (known_changed && known_apps) {
        vfs_mkdir_p(UPD_DIR, 0755);
        vfs_write_file(KNOWN_APPS, known_apps, strlen(known_apps), false);
    }
    if (new_count && settings_get_int("update.new_apps", 1)) {
        char t[128], b[300], a[96];
        if (new_count == 1) ksnprintf(t, sizeof(t), T("New in the App Store: %s"), new_names);
        else ksnprintf(t, sizeof(t), T("%d new apps in the App Store"), new_count);
        ksnprintf(b, sizeof(b), "%s", new_count == 1 ? new_text : new_names);
        ksnprintf(a, sizeof(a), "app:org.glyphex.store show %s", new_first);
        notify_post("org.glyphex.system", "GlyphexOS", t, b, new_count == 1 ? a : "app:org.glyphex.store new");
        LOGI("new in the App Store: %s", new_names);
    }
    free(known_apps);
    known_apps = NULL;
    known_changed = false;
    new_count = 0;
    new_names[0] = 0;
}

static void consider(const struct sect *e, const char *base, bool official, const char *origins, char *names,
                     size_t nn, uint32_t *h, int *n)
{
    if (!e->id[0] || !e->version[0]) return;
    if (official) note_app(e);
    const struct package *p = packages_find(e->id);
    if (!p || p->system) return;
    char org[400];
    origin_of(origins, e->id, org, sizeof(org));
    bool mine = org[0] ? !strcmp(org, base) : official;
    if (!mine || version_compare(e->version, p->version) <= 0) return;
    if (e->min_system[0] && version_compare(GLYPHEX_VERSION, e->min_system) < 0) {
        LOGI("app %s %s needs GlyphexOS %s", e->id, e->version, e->min_system);
        return;
    }
    (*n)++;
    if (strlen(names) + strlen(p->name) + 3 < nn) { if (names[0]) strcat(names, ", "); strcat(names, p->name); }
    *h = (*h ^ hash32(e->id) ^ hash32(e->version)) * 16777619u;
    if (ncands < APP_CAND_MAX && e->file[0] && strlen(e->sha) == 64) {
        struct app_cand *c = &cands[ncands++];
        ksnprintf(c->id, sizeof(c->id), "%s", e->id);
        ksnprintf(c->name, sizeof(c->name), "%s", p->name);
        ksnprintf(c->version, sizeof(c->version), "%s", e->version);
        ksnprintf(c->url, sizeof(c->url), "%s%s", base, e->file);
        ksnprintf(c->sha, sizeof(c->sha), "%s", e->sha);
        ksnprintf(c->changes, sizeof(c->changes), "%s", e->changes);
        c->size = e->size;
    }
    LOGI("app update: %s %s -> %s", e->id, p->version, e->version);
}

static int check_source(const char *base, bool official, const char *origins, char *names, size_t nn, uint32_t *h)
{
    char url[400];
    ksnprintf(url, sizeof(url), "%sindex.ini", base);
    struct https_req rq = { .url = url, .max_body = 2u << 20, .accept = "text/plain, */*" };
    if (https_get(&rq) < 0) { LOGW("app source %s: %s", base, rq.err); return 0; }
    int n = 0;
    struct sect e;
    memset(&e, 0, sizeof(e));
    for (char *l = rq.body, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (*l == '[') {
            consider(&e, base, official, origins, names, nn, h, &n);
            memset(&e, 0, sizeof(e));
            char *end = strchr(l, ']');
            ksnprintf(e.id, sizeof(e.id), "%.*s", end ? (int)(end - l - 1) : 0, l + 1);
            if (!strcmp(e.id, "repository")) e.id[0] = 0;
            continue;
        }
        char v[400];
        if (!e.id[0] || *l == '#' || *l == ';') continue;
        if (ini_get(l, "version", v, sizeof(v))) { v[strcspn(v, " \t")] = 0; ksnprintf(e.version, sizeof(e.version), "%s", v); }
        else if (ini_get(l, "file", v, sizeof(v))) ksnprintf(e.file, sizeof(e.file), "%s", v);
        else if (ini_get(l, "sha256", v, sizeof(v))) ksnprintf(e.sha, sizeof(e.sha), "%s", v);
        else if (ini_get(l, "size", v, sizeof(v))) e.size = strtoll(v, NULL, 10);
        else if (ini_get(l, "name", v, sizeof(v))) ksnprintf(e.name, sizeof(e.name), "%s", v);
        else if (ini_get(l, "description", v, sizeof(v))) ksnprintf(e.description, sizeof(e.description), "%s", v);
        else if (ini_get(l, "changes", v, sizeof(v))) ksnprintf(e.changes, sizeof(e.changes), "%s", v);
        else if (ini_get(l, "min_system", v, sizeof(v))) ksnprintf(e.min_system, sizeof(e.min_system), "%s", v);
    }
    consider(&e, base, official, origins, names, nn, h, &n);
    free(rq.body);
    return n;
}

/* Install the collected updates of apps that are not open (update task). */
static void install_app_updates(void)
{
    int done = 0;
    apps_installed_names[0] = apps_installed_changes[0] = 0;
    for (int i = 0; i < ncands; i++) {
        struct app_cand *c = &cands[i];
        const struct package *p = packages_find(c->id);
        if (!p || p->system) continue;
        /* in the background is fine: it starts again with the new version */
        if (proc_is_open(c->id)) { LOGI("app update %s: open, left for later", c->id); continue; }
        char dest[200], old[192];
        ksnprintf(dest, sizeof(dest), "%s/Apps/%s.gxa", gx_home(), c->id);
        ksnprintf(old, sizeof(old), "%s", p->path);
        if (p->type == PKG_HOME || p->type == PKG_READER) ksnprintf(dest, sizeof(dest), "%s", old);   /* stays in its folder */
        struct https_req rq = { .url = c->url, .to_file = dest, .sha256 = c->sha };
        LOGI("installing the update of %s (%s, %lld bytes)", c->id, c->version, (long long)c->size);
        if (https_get(&rq) < 0) { LOGW("app update %s failed: %s", c->id, rq.err); continue; }
        if (strcmp(old, dest) && !strncmp(old, gx_home(), strlen(gx_home()))) vfs_unlink(old);   /* the old copy */
        done++;
        size_t l = strlen(apps_installed_names);
        ksnprintf(apps_installed_names + l, sizeof(apps_installed_names) - l, "%s%s %s", l ? ", " : "", c->name, c->version);
        if (c->changes[0] && !apps_installed_changes[0])
            ksnprintf(apps_installed_changes, sizeof(apps_installed_changes), "%s: %s", c->name, c->changes);
    }
    if (done) apps_installed = done;
}

static void check_app_updates(bool by_user)
{
    char path[160];
    ksnprintf(path, sizeof(path), "%s" STORE_DATA "/repos.ini", gx_home());
    char *repos = read_small(path, 32768);
    ksnprintf(path, sizeof(path), "%s" STORE_DATA "/origins.tsv", gx_home());
    char *origins = read_small(path, 65536);
    int n = 0;
    char names[160] = "";
    uint32_t h = 2166136261u;
    ncands = 0;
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
    known_apps = read_small(KNOWN_APPS, 65536);
    first_look = known_apps == NULL;
    if (official_on)
        n += check_source(config_get("store.url", OFFICIAL_STORE), true, origins ? origins : "", names, sizeof(names), &h);
    tell_new_apps();
    free(repos);
    free(origins);
    LOGI("app updates: %d", n);
    info.app_updates = n;
    ksnprintf(info.app_names, sizeof(info.app_names), "%s", names);
    char mode[12] = "ask";
    settings_get("update.apps_install", mode, sizeof(mode));
    if (n && !strcmp(mode, "auto")) {
        install_app_updates();
        if (apps_installed) return;            /* the init task rescans and tells the user */
    }
    if (n && h != notified_apps_hash && !by_user) {
        notified_apps_hash = h;
        char t[96], b[300];
        if (n == 1) ksnprintf(t, sizeof(t), T("An update for %s"), names);
        else ksnprintf(t, sizeof(t), T("Updates for %d apps"), n);
        ksnprintf(b, sizeof(b), T("%s. Tap to update them in the App Store."), names);
        notify_post("org.glyphex.system", "GlyphexOS", t, b, "app:org.glyphex.store updates");
    }
}

/* ------------------------------------------------------------ notices */

/* notices.ini (docs/updates.md):
 *   [id]
 *   level = info | important | urgent
 *   title = ...
 *   body = ...              (\n for a new line)
 *   versions = *            (or 0.8.0, 0.7.0-0.7.9, <0.8.1, >=0.8.0; comma separated)
 *   expires = 2027-01-31    (optional)
 *   action = app:org.glyphex.store updates   (optional)
 */
static struct update_notice waiting[UPDATE_NOTICES_MAX];
static int nwaiting;
static bool waiting_loaded;
static kmutex_t notice_lock;
static bool notice_lock_ready;

static void nlock(void) { if (!notice_lock_ready) { kmutex_init(&notice_lock); notice_lock_ready = true; } kmutex_lock(&notice_lock); }
static void nunlock(void) { kmutex_unlock(&notice_lock); }

static void esc(char *out, size_t n, const char *s)
{
    size_t o = 0;
    for (; *s && o + 3 < n; s++) {
        if (*s == '\t') { out[o++] = ' '; }
        else if (*s == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else out[o++] = *s;
    }
    out[o] = 0;
}

static void unesc(char *s)              /* "\n" -> newline, in place */
{
    char *o = s;
    for (char *i = s; *i; i++) {
        if (i[0] == '\\' && i[1] == 'n') { *o++ = '\n'; i++; }
        else *o++ = *i;
    }
    *o = 0;
}

static void save_waiting(void)
{
    char *b = malloc(UPDATE_NOTICES_MAX * 1100 + 1);
    if (!b) return;
    size_t len = 0;
    for (int i = 0; i < nwaiting; i++) {
        char t[200], body[1300];
        esc(t, sizeof(t), waiting[i].title);
        esc(body, sizeof(body), waiting[i].body);
        len += (size_t)ksnprintf(b + len, 1100, "%s\t%s\t%s\t%s\t%s\n", waiting[i].id, waiting[i].level, t,
                                 body, waiting[i].action);
    }
    vfs_mkdir_p(UPD_DIR, 0755);
    vfs_write_file(NOTICES_WAIT, b, len, false);
    free(b);
}

static void load_waiting(void)
{
    if (waiting_loaded) return;
    waiting_loaded = true;
    char *b = read_small(NOTICES_WAIT, UPDATE_NOTICES_MAX * 1100);
    for (char *l = b, *nl; l && *l && nwaiting < UPDATE_NOTICES_MAX; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        char *f[5] = { l };
        for (int i = 1; i < 5; i++) { f[i] = f[i - 1] ? strchr(f[i - 1], '\t') : NULL; if (f[i]) *f[i]++ = 0; }
        if (!f[3]) continue;
        struct update_notice *w = &waiting[nwaiting++];
        ksnprintf(w->id, sizeof(w->id), "%s", f[0]);
        ksnprintf(w->level, sizeof(w->level), "%s", f[1]);
        ksnprintf(w->title, sizeof(w->title), "%s", f[2]); unesc(w->title);
        ksnprintf(w->body, sizeof(w->body), "%s", f[3]); unesc(w->body);
        ksnprintf(w->action, sizeof(w->action), "%s", f[4] ? f[4] : "");
    }
    free(b);
}

static void add_waiting_notice(const char *id, const char *level, const char *title, const char *body,
                               const char *action)
{
    nlock();
    load_waiting();
    for (int i = 0; i < nwaiting; i++) if (!strcmp(waiting[i].id, id)) { nunlock(); return; }
    if (nwaiting == UPDATE_NOTICES_MAX) memmove(waiting, waiting + 1, sizeof(waiting[0]) * --nwaiting);
    struct update_notice *w = &waiting[nwaiting++];
    ksnprintf(w->id, sizeof(w->id), "%s", id);
    ksnprintf(w->level, sizeof(w->level), "%s", level);
    ksnprintf(w->title, sizeof(w->title), "%s", title);
    ksnprintf(w->body, sizeof(w->body), "%s", body);
    ksnprintf(w->action, sizeof(w->action), "%s", action ? action : "");
    save_waiting();
    nunlock();
    struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "system.notice");
    session_broadcast(&ev);
}

/* Update notifications that no longer say anything true: "available" or
 * "ready to install" for this version or an older one (after the update was
 * installed, 0.10 and before kept "ready to install" in the list, unread),
 * and the home screen banner of such a release. */
static void forget_update_notices(void)
{
    notify_clear_action("org.glyphex.system", "system:update");
    nlock();
    load_waiting();
    bool any = false;
    for (int i = 0; i < nwaiting; i++)
        if (!strncmp(waiting[i].id, "release-", 8) && version_compare(waiting[i].id + 8, GLYPHEX_VERSION) <= 0) {
            memmove(waiting + i, waiting + i + 1, sizeof(waiting[0]) * (size_t)(nwaiting - i - 1));
            nwaiting--; i--; any = true;
        }
    if (any) save_waiting();
    nunlock();
}

int update_notices(struct update_notice *out, int max)
{
    nlock();
    load_waiting();
    int n = nwaiting < max ? nwaiting : max;
    memcpy(out, waiting, sizeof(waiting[0]) * (size_t)n);
    nunlock();
    return n;
}

void update_notice_ack(const char *id)
{
    nlock();
    load_waiting();
    for (int i = 0; i < nwaiting; i++)
        if (!strcmp(waiting[i].id, id)) {
            memmove(waiting + i, waiting + i + 1, sizeof(waiting[0]) * (size_t)(nwaiting - i - 1));
            nwaiting--;
            save_waiting();
            break;
        }
    nunlock();
}

/* Does a version pattern (one item of "versions") match this system? */
static bool version_matches(const char *pat)
{
    while (*pat == ' ') pat++;
    if (!*pat || !strcmp(pat, "*")) return true;
    const char *v = GLYPHEX_VERSION;
    if (!strncmp(pat, ">=", 2)) return version_compare(v, pat + 2) >= 0;
    if (!strncmp(pat, "<=", 2)) return version_compare(v, pat + 2) <= 0;
    if (*pat == '>') return version_compare(v, pat + 1) > 0;
    if (*pat == '<') return version_compare(v, pat + 1) < 0;
    const char *dash = strchr(pat, '-');
    if (dash) {
        char lo[24];
        ksnprintf(lo, sizeof(lo), "%.*s", (int)(dash - pat), pat);
        return version_compare(v, lo) >= 0 && version_compare(v, dash + 1) <= 0;
    }
    return version_compare(v, pat) == 0;
}

static bool versions_match(const char *list)
{
    if (!list[0]) return true;
    char b[160];
    ksnprintf(b, sizeof(b), "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(b, ",", &save); t; t = strtok_r(NULL, ",", &save))
        if (version_matches(t)) return true;
    return false;
}

static long days_from_civil(long y, unsigned m, unsigned d)     /* H. Hinnant */
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

static bool expired(const char *date)
{
    if (!date[0] || !time_wallclock_valid()) return false;
    long y = strtol(date, NULL, 10);
    const char *p = strchr(date, '-');
    unsigned m = p ? (unsigned)strtoul(p + 1, NULL, 10) : 12;
    p = p ? strchr(p + 1, '-') : NULL;
    unsigned d = p ? (unsigned)strtoul(p + 1, NULL, 10) : 31;
    long today = (long)(time_wallclock() / 86400u);
    return today > days_from_civil(y, m ? m : 12, d ? d : 31);
}

static int level_rank(const char *l) { return !strcmp(l, "urgent") ? 2 : !strcmp(l, "important") ? 1 : 0; }

struct nsect { char id[48], level[12], title[96], body[600], versions[160], expires[16], action[160]; };

static void handle_notice(struct nsect *e, char **seen)
{
    if (!e->id[0] || !e->title[0]) return;
    char key[56];
    ksnprintf(key, sizeof(key), "\n%s\n", e->id);
    if (*seen && strstr(*seen, key)) return;
    if (!versions_match(e->versions) || expired(e->expires)) return;
    unesc(e->body);
    char want[12] = "all";
    settings_get("update.notices", want, sizeof(want));
    int min = !strcmp(want, "urgent") ? 2 : !strcmp(want, "important") ? 1 : 0;
    int rank = level_rank(e->level);
    LOGI("notice %s (%s): %s%s", e->id, e->level, e->title, rank < min ? " (not shown: setting update.notices)" : "");
    if (rank >= min) {
        notify_post("org.glyphex.system", "GlyphexOS", e->title, e->body, e->action);
        if (rank >= 1) add_waiting_notice(e->id, e->level, e->title, e->body, e->action);
    }
    /* remember it either way */
    size_t l = *seen ? strlen(*seen) : 0;
    char *ns = realloc(*seen, l + strlen(e->id) + 3);
    if (!ns) return;
    if (!l) { ns[0] = '\n'; ns[1] = 0; l = 1; }
    ksnprintf(ns + l, strlen(e->id) + 2, "%s\n", e->id);
    *seen = ns;
    vfs_mkdir_p(UPD_DIR, 0755);
    vfs_write_file(NOTICES_SEEN, ns, strlen(ns), false);
}

static void check_notices(void)
{
    const char *url = config_get("update.notices_url", DEFAULT_NOTICES);
    struct https_req rq = { .url = url, .max_body = 65536, .accept = "text/plain, */*" };
    if (https_get(&rq) < 0) {
        if (rq.status != 404) LOGW("notices: %s", rq.err);
        free(rq.body);
        return;
    }
    char *seen = read_small(NOTICES_SEEN, 32768);
    struct nsect e;
    memset(&e, 0, sizeof(e));
    for (char *l = rq.body, *nl; l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (*l == '#' || *l == ';') continue;
        if (*l == '[') {
            handle_notice(&e, &seen);
            memset(&e, 0, sizeof(e));
            strcpy(e.level, "info");
            char *end = strchr(l, ']');
            ksnprintf(e.id, sizeof(e.id), "%.*s", end ? (int)(end - l - 1) : 0, l + 1);
            continue;
        }
        if (!e.id[0]) continue;
        static const struct { const char *k; size_t off, n; } F[] = {
            { "level", offsetof(struct nsect, level), sizeof(e.level) },
            { "title", offsetof(struct nsect, title), sizeof(e.title) },
            { "body", offsetof(struct nsect, body), sizeof(e.body) },
            { "versions", offsetof(struct nsect, versions), sizeof(e.versions) },
            { "expires", offsetof(struct nsect, expires), sizeof(e.expires) },
            { "action", offsetof(struct nsect, action), sizeof(e.action) },
        };
        char v[600];
        for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++)
            if (ini_get(l, F[i].k, v, sizeof(v))) { ksnprintf((char *)&e + F[i].off, F[i].n, "%s", v); break; }
    }
    handle_notice(&e, &seen);
    free(seen);
    free(rq.body);
}

/* ------------------------------------------------------------ check */

/* Where the update file is. Never derived from where the .ini request was
 * redirected to: GitHub answers with a signed, per-file address
 * (release-assets.githubusercontent.com/.../<uuid>?sig=...), and replacing
 * its last part with the file name gives an address that does not exist -
 * the reason 0.7.0 could not download 0.8.0 (the server answered 618). The
 * .ini's own `url =` wins; else the file sits next to the .ini at the address
 * that was asked for (…/releases/latest/download/<file>). */
void update_resolve_url(const char *ini_url, const char *request_url, const char *file, char *out, size_t n)
{
    if (ini_url && ini_url[0]) { ksnprintf(out, n, "%s", ini_url); return; }
    size_t keep = strcspn(request_url, "?#");
    const char *sl = NULL;
    for (const char *p = request_url; p < request_url + keep; p++) if (*p == '/') sl = p;
    if (!sl) { ksnprintf(out, n, "%s", file); return; }
    ksnprintf(out, n, "%.*s/%s", (int)(sl - request_url), request_url, file);
}

/* ---- several versions behind
 *
 * A release is a whole system, so most of the time the newest one can be
 * installed at once. When it says it needs a certain version first
 * (min_version), or the user wants every version in turn (setting
 * update.path = each), releases.ini in the repository lists all of them:
 *   [0.13.0]
 *   file = glyphexos-0.13.0.gxu
 *   url, size, sha256, min_version, notes
 * plan_steps() finds the next one to install and how many there are. */
struct release { char version[24], min[24], file[96], url[300], sha[65], notes[600]; int64_t size; };
#define RELEASES_MAX 64

static const struct release *next_release(const struct release *r, int n, const char *from, bool each)
{
    const struct release *best = NULL;
    for (int i = 0; i < n; i++) {
        if (version_compare(r[i].version, from) <= 0 || strlen(r[i].sha) != 64 || !r[i].url[0] || !r[i].file[0] || strchr(r[i].file, '/')) continue;
        if (r[i].min[0] && version_compare(from, r[i].min) < 0) continue;
        if (!best || (version_compare(r[i].version, best->version) < 0) == each) best = &r[i];
    }
    return best;
}

/* One line of the list. (Not ini_get: it empties what it does not find.) */
static void release_line(struct release *e, const char *l)
{
    const struct { const char *key; char *out; size_t n; } f[] = {
        { "min_version", e->min, sizeof(e->min) }, { "file", e->file, sizeof(e->file) }, { "url", e->url, sizeof(e->url) },
        { "sha256", e->sha, sizeof(e->sha) }, { "notes", e->notes, sizeof(e->notes) },
    };
    char v[600];
    if (ini_get(l, "size", v, sizeof(v))) e->size = strtoll(v, NULL, 10);
    for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++)
        if (ini_get(l, f[i].key, v, sizeof(v))) { ksnprintf(f[i].out, f[i].n, "%s", v); return; }
}

/* 0 ok: info and file_* describe the next step. */
static int plan_steps(bool each)
{
    const char *url = config_get("update.releases_url", DEFAULT_RELEASES);
    struct https_req rq = { .url = url, .max_body = 512 * 1024, .accept = "text/plain, */*" };
    if (https_get(&rq) < 0) { LOGW("list of releases: %s", rq.err); free(rq.body); return -1; }
    struct release *r = calloc(RELEASES_MAX, sizeof(*r));
    int n = 0;
    struct release *e = NULL;
    for (char *l = rq.body, *nl; r && l && *l; l = nl) {
        nl = strchr(l, '\n'); if (nl) *nl++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (*l == '[') {
            char *end = strchr(l, ']');
            e = end && n < RELEASES_MAX ? &r[n++] : NULL;
            if (e) ksnprintf(e->version, sizeof(e->version), "%.*s", (int)(end - l - 1), l + 1);
            continue;
        }
        if (e && *l != '#') release_line(e, l);
    }
    free(rq.body);
    int steps = 0;
    char at[24];
    ksnprintf(at, sizeof(at), "%s", GLYPHEX_VERSION);
    const struct release *first = NULL, *s;
    while (r && (s = next_release(r, n, at, each)) != NULL && steps < RELEASES_MAX) {
        if (!first) first = s;
        ksnprintf(at, sizeof(at), "%s", s->version);
        steps++;
    }
    int ret = -1;
    if (first && version_compare(at, info.newest) >= 0) {      /* the way leads to the newest one */
        ksnprintf(info.newest, sizeof(info.newest), "%s", at);
        ksnprintf(info.latest, sizeof(info.latest), "%s", first->version);
        ksnprintf(info.name, sizeof(info.name), "GlyphexOS %s", first->version);
        ksnprintf(info.notes, sizeof(info.notes), "%s", first->notes);
        ksnprintf(file_name, sizeof(file_name), "%s", first->file);
        ksnprintf(file_url, sizeof(file_url), "%s", first->url);
        ksnprintf(file_sha, sizeof(file_sha), "%s", first->sha);
        info.size = first->size;
        info.steps = steps;
        ret = 0;
        LOGI("way to GlyphexOS %s: %d step(s), next %s", at, steps, first->version);
    } else {
        LOGW("no way from %s to %s in the list of releases (%d entries)", GLYPHEX_VERSION, info.newest, n);
    }
    free(r);
    return ret;
}

void update_start_chain(void)
{
    if (chain) return;
    chain = true;
    vfs_mkdir_p(UPD_DIR, 0755);
    vfs_write_file(CHAIN_FILE, info.newest, strlen(info.newest), false);
    LOGI("updating step by step to %s", info.newest);
}
void update_stop_chain(void)
{
    if (!chain) return;
    chain = false;
    vfs_unlink(CHAIN_FILE);
    LOGI("step by step update: stopped at %s", GLYPHEX_VERSION);
}
bool update_chain_running(void) { return chain; }

static uint32_t info_fetched_ms;           /* uptime of the last successful .ini fetch (0: none this boot) */

/* Read glyphexos-update.ini (body) fetched from request_url into info. */
static void apply_info(const char *body, const char *request_url, bool by_user)
{
    char v[512], ini_url[512] = "";
    ini_get(body, "version", info.latest, sizeof(info.latest));
    ini_get(body, "name", info.name, sizeof(info.name));
    ini_get(body, "notes", info.notes, sizeof(info.notes));
    ini_get(body, "file", file_name, sizeof(file_name));
    ini_get(body, "sha256", file_sha, sizeof(file_sha));
    info.size = ini_get(body, "size", v, sizeof(v)) ? strtoll(v, NULL, 10) : -1;
    ini_get(body, "url", ini_url, sizeof(ini_url));
    update_resolve_url(ini_url, request_url, file_name, file_url, sizeof(file_url));
    char min[24];
    ini_get(body, "min_version", min, sizeof(min));
    /* 0.8: what the release says about itself (tools/mkrelease.py) */
    if (!ini_get(body, "importance", info.importance, sizeof(info.importance))) strcpy(info.importance, "normal");
    ini_get(body, "notice", info.notice, sizeof(info.notice));
    info.backup = ini_get(body, "backup", v, sizeof(v)) && (!strcasecmp(v, "yes") || !strcmp(v, "1"));
    info.last_check = (uint32_t)time_wallclock();
    info_fetched_ms = uptime_ms() | 1;
    ksnprintf(info.newest, sizeof(info.newest), "%s", info.latest);
    info.steps = 1;
    char way[12] = "newest";
    settings_get("update.path", way, sizeof(way));
    bool behind = info.latest[0] && version_compare(info.latest, GLYPHEX_VERSION) > 0;
    bool blocked = behind && min[0] && version_compare(GLYPHEX_VERSION, min) < 0;
    if (behind && (blocked || !strcmp(way, "each")) && plan_steps(!strcmp(way, "each")) == 0) min[0] = 0;
    if (!info.latest[0] || !file_name[0] || strlen(file_sha) != 64 || strchr(file_name, '/')) {
        ksnprintf(info.error, sizeof(info.error), T("The update information is incomplete."));
        info.state = UPD_FAILED;
        LOGE("bad update information: %.200s", body);
    } else if (version_compare(info.latest, GLYPHEX_VERSION) <= 0) {
        info.state = UPD_UP_TO_DATE;
        info.error[0] = 0;
        info.steps = 0;
        if (chain) update_stop_chain();
        LOGI("up to date (%s, latest %s)", GLYPHEX_VERSION, info.latest);
        forget_update_notices();
    } else if (min[0] && version_compare(GLYPHEX_VERSION, min) < 0) {
        info.state = UPD_FAILED;
        ksnprintf(info.error, sizeof(info.error), T("GlyphexOS %s needs %s or newer first, and the list of versions in between could not be read. Try again later."),
                  info.latest, min);
    } else {
        char path[200];
        struct stat st;
        ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
        bool have = vfs_stat(path, &st) == 0 && st.st_size == info.size;
        info.state = have ? UPD_READY : UPD_AVAILABLE;
        info.error[0] = 0;
        LOGI("GlyphexOS %s is available (%lld bytes, %s)%s", info.latest, (long long)info.size, file_url,
             have ? ", already downloaded" : "");
        if (!by_user && notified_version_hash != hash32(info.latest)) {
            notified_version_hash = hash32(info.latest);
            notify_available();
        }
    }
}

/* Fetch the .ini; 0 ok. */
static int fetch_info(bool by_user)
{
    const char *url = config_get("update.url", DEFAULT_URL);
    struct https_req rq = { .url = url, .max_body = 16384, .accept = "text/plain, */*" };
    LOGI("checking for a new version (%s)", url);
    if (https_get(&rq) < 0) {
        ksnprintf(info.error, sizeof(info.error), "%s", rq.status == 404 ? T("No release has been published yet.") : rq.err);
        info.state = UPD_FAILED;
        LOGW("check failed: %s", info.error);
        free(rq.body);
        return -1;
    }
    apply_info(rq.body, url, by_user);
    free(rq.body);
    save_state();
    return 0;
}

static void check_task(void *arg)
{
    bool by_user = (bool)(uintptr_t)arg;
    vpn_set_task_owner(NULL);           /* the system's, even when an app asked: never through an app's VPN */
    /* 0.11: "Check now" gets the notification too (automatic checks: once per
     * version, in apply_info). Here and not in apply_info: a download also looks
     * at the release again and must not announce it once more. */
    if (fetch_info(by_user) == 0 && by_user && (info.state == UPD_AVAILABLE || info.state == UPD_READY)) {
        notified_version_hash = hash32(info.latest);
        notify_available();
        save_state();
    }
    if (!by_user || settings_get_int("update.apps", 1)) {
        if (settings_get_int("update.apps", 1)) check_app_updates(by_user);
        check_notices();
    }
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
        ksnprintf(info.error, sizeof(info.error), T("Connect to Wi-Fi to check for updates."));
        if (by_user) info.state = UPD_FAILED;
        return -1;
    }
    busy = true;
    info.background = !by_user;
    info.state = UPD_CHECKING;
    if (xTaskCreate(check_task, "update", 6144, (void *)(uintptr_t)by_user, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        busy = false;
        info.state = UPD_FAILED;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ automatic checks
 *
 * Settings (category "updates"):
 *   system.update_auto   check at all
 *   update.interval      hours between checks while the reader is in use (1)
 *   update.on_wake       also when it wakes up (if the last check is 30 min old)
 *   update.wifi          "auto": switch Wi-Fi on for the check and off again;
 *                        "connected": only when Wi-Fi is on anyway
 *   update.download      "connected" | "always" | "ask": fetch a new system in the background
 *   update.min_battery   no automatic check below this level (unless charging)
 * The job runs from update_tick() in the init task's session loop and never
 * blocks it: Wi-Fi on -> wait until online (75 s at most) -> check (own task)
 * -> maybe download -> Wi-Fi off again if it was switched on for the job.
 */
enum job { J_IDLE, J_WAIT_WIFI, J_CHECKING, J_DOWNLOADING };
static enum job job;
static bool job_wifi;                 /* Wi-Fi was switched on for this job */
static uint32_t job_since_ms;
static volatile bool wake_pending;

static uint32_t interval_s(void)
{
    int h = settings_get_int("update.interval", 1);
    return (uint32_t)(h < 1 ? 1 : h) * 3600u;
}

static void user_check_failed(const char *why)
{
    if (!user_check) return;
    user_check = false;
    info.state = UPD_FAILED;
    ksnprintf(info.error, sizeof(info.error), "%s", why);
}

static void job_end(const char *why)
{
    user_check_failed(T("Could not connect to Wi-Fi."));
    if (job_wifi) {
        job_wifi = false;
        info.wifi_for_check = false;
        wifi_background_off();
        LOGI("background check %s: Wi-Fi off again", why);
    }
    job = J_IDLE;
}

void update_on_wake(void) { wake_pending = true; }

static volatile bool force_check, want_download;

/* "Download": at once when online, else Wi-Fi on, a fresh check, the
 * download, Wi-Fi off again (update_tick). <0 if impossible. */
int update_request_download(void)
{
    if (https_online()) return update_download();
    want_download = true;
    if (update_request_check() < 0) { want_download = false; return -1; }
    return 0;
}

int update_request_check(void)
{
    if (busy || job != J_IDLE) return 0;
    if (https_online()) return update_check(true);
    struct wifi_status w;
    wifi_status(&w);
    if (w.enabled || !w.hardware || !wifi_saved_count()) {
        ksnprintf(info.error, sizeof(info.error), T("Connect to Wi-Fi to check for updates."));
        info.state = UPD_FAILED;
        return -1;
    }
    user_check = true;
    force_check = true;                    /* update_tick switches Wi-Fi on for it */
    return 0;
}

void update_before_sleep(void)
{
    if (job == J_WAIT_WIFI || job_wifi) {
        if (dl_req.url && info.state == UPD_DOWNLOADING) dl_req.cancel = true;
        job_end("interrupted by sleep");
    }
}

static bool battery_ok(void)
{
    struct pm_status st;
    int min = settings_get_int("update.min_battery", 15);
    if (!powermon_status(&st) || !st.valid || st.charging || st.usb) return true;
    return st.percent >= min;
}

static bool want_background_download(void)
{
    char m[12] = "connected";
    settings_get("update.download", m, sizeof(m));
    if (!strcmp(m, "ask")) return false;
    if (!strcmp(m, "always")) return true;
    return !job_wifi;                                   /* "connected": only on Wi-Fi the user switched on */
}

static void after_apps_installed(void)
{
    int n = apps_installed;
    apps_installed = 0;
    packages_scan();
    runtime_packages_changed_later();
    struct gx_event ev = { .type = GXE_PACKAGES, .time = uptime_ms() };
    session_broadcast(&ev);
    char t[96], b[400];
    if (n == 1) ksnprintf(t, sizeof(t), T("Updated: %s"), apps_installed_names);
    else ksnprintf(t, sizeof(t), T("%d apps were updated"), n);
    ksnprintf(b, sizeof(b), "%s%s%s", n == 1 ? "" : apps_installed_names, n == 1 ? "" : ". ",
              apps_installed_changes[0] ? apps_installed_changes : T("Installed automatically (Settings > Updates)."));
    notify_post("org.glyphex.system", "GlyphexOS", t, b, "app:org.glyphex.store installed");
    info.app_updates = 0;
    info.app_names[0] = 0;
}

void update_tick(void)
{
    uint32_t now = uptime_ms();
    if (!first_tick_done) {               /* the first automatic check about 90 s after the start */
        first_tick_done = true;
        last_attempt_ms = now - interval_s() * 1000u + 90000u;
    }
    if (apps_installed && !busy) after_apps_installed();
    /* Watchdog: "checking"/"downloading" with no task behind it is a bug;
     * never let the update screen hang on it. */
    if (!busy && (info.state == UPD_DOWNLOADING || info.state == UPD_CHECKING)) {
        LOGE("update state %s with no task running: marking it failed", update_state_name(info.state));
        if (!info.error[0]) ksnprintf(info.error, sizeof(info.error), "The update stopped. Try again.");
        info.state = UPD_FAILED;
    }
    if (info.state == UPD_DOWNLOADING && busy) {
        /* a download keeps the reader awake: the idle sleep would switch
         * Wi-Fi off in the middle of it (0.9.3) */
        if (!session_sleeping()) session_note_activity();
        static int64_t seen_done = -1;
        static uint32_t seen_ms, logged_ms;
        int64_t d = dl_req.done;
        if (d != seen_done) { seen_done = d; seen_ms = now; }
        if (now - logged_ms >= 30000u) {
            logged_ms = now;
            LOGI("downloading GlyphexOS %s: %lld of %lld bytes", info.latest, (long long)d, (long long)dl_req.total);
        }
        if (dl_req.url && now - seen_ms > 120000u && !dl_req.cancel) {
            LOGE("download stalled: no data for 120 s at %lld bytes, cancelling this attempt", (long long)d);
            dl_stalled = true;
            dl_req.cancel = true;
        }
    }
    switch (job) {
    case J_WAIT_WIFI:
        if (https_online() && time_wallclock_valid()) {
            LOGI("background check: online after %lu ms", (unsigned long)(now - job_since_ms));
            bool by_user = user_check && !want_download;
            user_check = false;
            if (update_check(by_user) == 0) job = J_CHECKING; else job_end("could not start");
        } else if (now - job_since_ms > WIFI_WAIT_MS) {
            LOGW("background check: not online after %u s (saved networks out of reach?)", WIFI_WAIT_MS / 1000);
            job_end("gave up");
        }
        return;
    case J_CHECKING:
        if (busy) return;
        if ((info.state == UPD_AVAILABLE || (want_download && info.state == UPD_FAILED && info.latest[0] &&
             version_compare(info.latest, GLYPHEX_VERSION) > 0)) &&
            (want_download || (want_background_download() && battery_ok())) && update_download() == 0) {
            want_download = false;
            LOGI("background download of GlyphexOS %s started", info.latest);
            job = J_DOWNLOADING;
            return;
        }
        job_end("done");
        return;
    case J_DOWNLOADING:
        want_download = false;
        if (busy) return;
        job_end(info.state == UPD_READY ? "downloaded" : "download failed");
        return;
    case J_IDLE:
        break;
    }
    bool forced = force_check;
    force_check = false;
    if (busy) user_check = false;          /* a check is running already: its answer counts */
    if (busy || (!forced && !settings_get_int("system.update_auto", 1))) { wake_pending = false; return; }
    bool due = now - last_attempt_ms >= interval_s() * 1000u;
    if (due && info.last_check && time_wallclock_valid() &&
        (uint32_t)time_wallclock() - info.last_check < interval_s() - 300u) {
        due = false;                      /* checked recently (by hand, or before a restart) */
        last_attempt_ms = now - (interval_s() - ((uint32_t)time_wallclock() - info.last_check)) * 1000u;
    }
    if (wake_pending) {
        wake_pending = false;
        /* not "now - last_attempt_ms": the uptime stands still in deep sleep */
        if (settings_get_int("update.on_wake", 1) &&
            (!info.last_check || !time_wallclock_valid() ||
             (uint32_t)time_wallclock() - info.last_check >= WAKE_MIN_GAP_S)) {
            LOGI("woke up: checking for updates");
            due = true;
        }
    }
    if (forced) due = true;
    if (!due) return;
    last_attempt_ms = now;
    if (session_sleeping() || usbms_state() == USBC_HOST || (!forced && !battery_ok())) {
        user_check_failed(T("Not possible now: unplug the USB cable and try again."));
        LOGI("automatic check skipped (%s)", session_sleeping() ? "asleep" : !battery_ok() ? "battery low" : "USB");
        return;
    }
    if (https_online()) {
        if (!time_wallclock_valid()) { job = J_WAIT_WIFI; job_since_ms = now; return; }
        bool by_user = user_check && !want_download;
        user_check = false;
        if (update_check(by_user) == 0) job = J_CHECKING;
        return;
    }
    struct wifi_status w;
    wifi_status(&w);
    char mode[12] = "auto";
    settings_get("update.wifi", mode, sizeof(mode));
    if (w.enabled && w.hardware && wifi_saved_count()) {
        /* On, but not connected (yet): right after waking the radio needs 5 to
         * 10 seconds. Until 0.12 that ended the check, so with Wi-Fi switched
         * on no check after waking ever happened. */
        LOGI("automatic check: waiting for Wi-Fi (%s)", w.state == WIFI_CONNECTED ? "getting an address" : "connecting");
        job = J_WAIT_WIFI;
        job_since_ms = now;
        return;
    }
    if (w.enabled || (strcmp(mode, "auto") && !forced) || !wifi_saved_count() || !w.hardware) {
        LOGI("automatic check skipped: %s", w.enabled ? "Wi-Fi is on but not connected" :
             strcmp(mode, "auto") ? "Wi-Fi is off (setting update.wifi)" : !w.hardware ? "no Wi-Fi hardware" :
             "no saved Wi-Fi network");
        user_check_failed(T("Connect to Wi-Fi to check for updates."));
        return;
    }
    LOGI("automatic check: switching Wi-Fi on for it");
    if (wifi_background_on() < 0) { user_check_failed(T("Could not switch Wi-Fi on.")); return; }
    job_wifi = true;
    info.wifi_for_check = true;
    job = J_WAIT_WIFI;
    job_since_ms = now;
}

/* ------------------------------------------------------------ download */

/* Download with a fresh look at the release first (its information may be
 * hours old, and a stored address may have been wrong: 0.7.0), then up to
 * three attempts, checking the release again after an address error. */
static void download_task(void *arg)
{
    (void)arg;
    vpn_set_task_owner(NULL);
    bool fresh = info_fetched_ms && uptime_ms() - info_fetched_ms < 10u * 60u * 1000u;
    LOGI("download task: GlyphexOS %s, update information %s", info.latest,
         fresh ? "fetched in the last 10 minutes" : "old: fetching it again");
    if (!fresh) {
        if (fetch_info(true) < 0) goto out;
        /* fetch_info decided again: nothing to do when up to date or already
         * downloaded, and it must not have failed for a missing file. */
        if (info.state == UPD_UP_TO_DATE || info.state == UPD_READY) {
            LOGI("download task: nothing to download (%s)", update_state_name(info.state));
            goto out;
        }
        if (info.state == UPD_FAILED) goto out;
    }
    /* update_download() set the state to "downloading" before this task ran:
     * that is the normal case, not a reason to stop (0.8.1-0.9.1 stopped here
     * without a word whenever the information was fresh, i.e. always for the
     * automatic download, and the screen said "downloading" forever). */
    if (!info.latest[0] || !file_name[0] || !file_url[0] || strlen(file_sha) != 64) {
        ksnprintf(info.error, sizeof(info.error), T("The update information is incomplete: check again."));
        LOGE("download task: incomplete update information (version \"%s\", file \"%s\", url \"%s\")",
             info.latest, file_name, file_url);
        info.state = UPD_FAILED;
        goto out;
    }
    char path[200];
    ksnprintf(path, sizeof(path), UPD_DIR "/%s", file_name);
    for (int attempt = 1; attempt <= 3; attempt++) {
        info.state = UPD_DOWNLOADING;
        memset(&dl_req, 0, sizeof(dl_req));
        dl_stalled = false;
        dl_req.url = file_url;
        dl_req.to_file = path;
        dl_req.sha256 = file_sha;
        info.done = 0;
        LOGI("downloading GlyphexOS %s, attempt %d: %s", info.latest, attempt, file_url);
        if (https_get(&dl_req) == 0) {
            info.state = UPD_READY;
            info.error[0] = 0;
            LOGI("GlyphexOS %s downloaded and verified (%lld bytes)", info.latest, (long long)dl_req.done);
            char t[96];
            ksnprintf(t, sizeof(t), T("GlyphexOS %s is ready to install"), info.latest);
            notify_clear_action("org.glyphex.system", "system:update");   /* replaces "is available" */
            notify_post("org.glyphex.system", "GlyphexOS", t,
                        T("Tap to install it. It takes a minute and the reader restarts."), "system:update");
            goto out;
        }
        LOGW("download attempt %d failed: %s (HTTP %d)", attempt, dl_req.err, dl_req.status);
        ksnprintf(info.error, sizeof(info.error), T("Download failed: %s"), dl_req.err);
        if ((dl_req.cancel && !dl_stalled) || attempt == 3) break;
        msleep(5000u * (unsigned)attempt);
        if ((dl_req.status >= 400 || dl_req.status == 0) && fetch_info(true) < 0) break;   /* maybe a new address */
        if (info.state == UPD_UP_TO_DATE) goto out;
    }
    info.state = UPD_FAILED;
out:
    /* Never leave the screen on "downloading" when nothing downloads. */
    if (info.state == UPD_DOWNLOADING || info.state == UPD_CHECKING) {
        LOGE("download task ended in state %s: marking the download as failed", update_state_name(info.state));
        if (!info.error[0]) ksnprintf(info.error, sizeof(info.error), T("The download stopped. Try again."));
        info.state = UPD_FAILED;
    }
    LOGI("download task done: %s%s%s", update_state_name(info.state), info.error[0] ? ": " : "", info.error);
    busy = false;
    struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "system.update");
    session_broadcast(&ev);
    vTaskDelete(NULL);
}

int update_download(void)
{
    if (!busy && (info.state == UPD_DOWNLOADING || info.state == UPD_CHECKING)) {
        /* nothing is running but the state says otherwise: let it be retried */
        LOGW("update state %s with no task running: resetting it", update_state_name(info.state));
        info.state = UPD_FAILED;
    }
    if (busy || (info.state != UPD_AVAILABLE && info.state != UPD_FAILED) || !info.latest[0]) {
        LOGW("download not started: %s, state %s, version \"%s\"", busy ? "busy" : "not needed",
             update_state_name(info.state), info.latest);
        return -1;
    }
    if (!https_online()) { ksnprintf(info.error, sizeof(info.error), T("Connect to Wi-Fi first.")); return -1; }
    struct vfs_statfs fs;
    if (vfs_statfs("/", &fs) == 0 && info.size > 0 &&
        fs.blocks_free * fs.block_size < (uint64_t)info.size * 3 + (8u << 20)) {
        ksnprintf(info.error, sizeof(info.error), T("Not enough free space on the card (needs %lld MB)."),
                  (long long)(info.size * 3 / 1048576 + 8));
        info.state = UPD_FAILED;
        return -1;
    }
    busy = true;
    info.state = UPD_DOWNLOADING;
    info.error[0] = 0;
    vfs_mkdir_p(UPD_DIR, 0755);
    if (xTaskCreate(download_task, "update-dl", 6144, NULL, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        busy = false;
        info.state = UPD_FAILED;
        ksnprintf(info.error, sizeof(info.error), T("Not enough memory to start the download."));
        LOGE("download not started: could not create the download task");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ install */

int update_request_install(char *err, size_t errlen)
{
    if (info.state != UPD_READY) { ksnprintf(err, errlen, T("No update has been downloaded.")); return -1; }
    struct pm_status st;
    if (powermon_status(&st) && st.valid && st.percent < 20 && !st.charging && !st.usb) {
        ksnprintf(err, errlen, T("The battery is at %d%%. Charge it to at least 20%% or connect the cable first."), st.percent);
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
    const char *warn = T("Do not switch the reader off.");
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
    screen(T("Updating GlyphexOS"), T("Checking the update…"), 0);
    char sum[65];
    struct zip *z = NULL;
    char *manifest = NULL, *journal = NULL;
    size_t jlen = 0, jcap = 0;
    if (https_sha256_file(path, sum) < 0 || strcasecmp(sum, file_sha)) {
        ksnprintf(err, sizeof(err), T("The update file is damaged. Download it again."));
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
        if (pct / 10 != last_pct / 10) { last_pct = pct; screen(T("Updating GlyphexOS"), T("Copying the new system…"), pct); }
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
    screen(T("Updating GlyphexOS"), T("Installing…"), 90);
    if (apply_journal(err, sizeof(err)) < 0) {
        screen(T("Update not finished"), err, -1);
        LOGE("install: %s (the journal stays; the next start retries)", err);
        msleep(8000);
        return;
    }
    vfs_unlink(path);
    vfs_unlink(STATE_FILE);
    if (chain && info.steps > 1) {
        char more[96];
        ksnprintf(more, sizeof(more), T("Restarting, then %d more to go…"), info.steps - 1);
        screen(T("GlyphexOS updated"), more, 100);
    } else screen(T("GlyphexOS updated"), T("Restarting…"), 100);
    msleep(1500);
    return;                                 /* the caller restarts */
fail:
    update_stop_chain();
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
    screen(T("Update failed"), info.error, -1);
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
    char from[24];
    ksnprintf(from, sizeof(from), "%.*s", (int)strcspn(b, "\n"), b);
    char *nl = strchr(b, '\n');
    const char *to = nl ? nl + 1 : "";
    char ver[24];
    ksnprintf(ver, sizeof(ver), "%.*s", (int)strcspn(to, "\n"), to);
    if (!ver[0]) ksnprintf(ver, sizeof(ver), "%s", GLYPHEX_VERSION);
    LOGI("updated from %s to %s", from[0] ? from : "?", ver);
    forget_update_notices();
    /* "What's new" for the home manager (shown once, then update_whats_new_done) */
    if (settings_get_int("update.whats_new", 1)) {
        char w[80];
        int wl = ksnprintf(w, sizeof(w), "from = %s\nto = %s\n", from, ver);
        vfs_mkdir_p(UPD_DIR, 0755);
        vfs_write_file(WHATS_NEW, w, (size_t)wl, false);
    }
    char t[96];
    ksnprintf(t, sizeof(t), T("GlyphexOS was updated to %s"), ver);
    notify_post("org.glyphex.system", "GlyphexOS", t, T("Your books, apps and settings were kept. Tap to see what is new."),
                "system:whatsnew");
}

bool update_whats_new(char *from, size_t fn, char *to, size_t tn)
{
    char b[96];
    ssize_t n = vfs_read_file(WHATS_NEW, b, sizeof(b) - 1);
    if (n <= 0) return false;
    b[n] = 0;
    ini_get(b, "from", from, fn);
    ini_get(b, "to", to, tn);
    return to[0] != 0;
}

void update_whats_new_done(void) { vfs_unlink(WHATS_NEW); }

static void ago(char *b, size_t n, uint32_t t)
{
    if (!t || !time_wallclock_valid()) { ksnprintf(b, n, T("never")); return; }
    uint32_t d = (uint32_t)time_wallclock() - t;
    if (d < 90) ksnprintf(b, n, T("just now"));
    else if (d < 5400) ksnprintf(b, n, T("%lu min ago"), (unsigned long)(d / 60));
    else if (d < 2 * 86400) ksnprintf(b, n, T("%lu h ago"), (unsigned long)(d / 3600));
    else ksnprintf(b, n, T("%lu days ago"), (unsigned long)(d / 86400));
}

int update_status_text(char *b, size_t n)
{
    struct update_info u;
    update_get(&u);
    char when[32];
    ago(when, sizeof(when), u.last_check);
    const char *state;
    char sb[160];
    switch (u.state) {
    case UPD_CHECKING: state = u.wifi_for_check ? T("Checking now (Wi-Fi on for it)") : T("Checking now"); break;
    case UPD_AVAILABLE: ksnprintf(sb, sizeof(sb), T("GlyphexOS %s is available"), u.latest); state = sb; break;
    case UPD_DOWNLOADING: ksnprintf(sb, sizeof(sb), T("Downloading GlyphexOS %s"), u.latest); state = sb; break;
    case UPD_READY: ksnprintf(sb, sizeof(sb), T("GlyphexOS %s is ready to install"), u.latest); state = sb; break;
    case UPD_FAILED: ksnprintf(sb, sizeof(sb), T("Last check failed: %s"), u.error); state = sb; break;
    case UPD_UP_TO_DATE: ksnprintf(sb, sizeof(sb), T("GlyphexOS %s is up to date"), u.current); state = sb; break;
    default: ksnprintf(sb, sizeof(sb), "GlyphexOS %s", u.current); state = sb; break;
    }
    int l = ksnprintf(b, n, T("%s. Last checked: %s."), state, when);
    if (u.app_updates > 0 && (size_t)l < n)
        l += ksnprintf(b + l, n - (size_t)l, T(" App updates: %s."), u.app_names);
    if (u.next_check_s >= 0 && (size_t)l < n && u.state != UPD_CHECKING) {
        if (u.next_check_s < 120) l += ksnprintf(b + l, n - (size_t)l, T(" Next check: in a moment."));
        else if (u.next_check_s < 5400) l += ksnprintf(b + l, n - (size_t)l, T(" Next check in %ld min."), (long)u.next_check_s / 60);
        else l += ksnprintf(b + l, n - (size_t)l, T(" Next check in %ld h."), (long)(u.next_check_s + 1800) / 3600);
    } else if (u.next_check_s < 0 && (size_t)l < n) {
        l += ksnprintf(b + l, n - (size_t)l, T(" Automatic checks are off."));
    }
    return l;
}
