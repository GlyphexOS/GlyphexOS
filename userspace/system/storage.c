/*
 * GlyphexOS - what uses the card, cleaning up, and retention of logs and
 * statistics (include/glyphex/storage.h, docs/storage.md).
 *
 * Measuring walks the card once and sorts every file into one category by
 * where it is (and, in Books, by its extension). Sizes are counted in whole
 * file system blocks, like the free space is.
 *
 * Retention (Settings > Storage):
 *   logs.max_mb     all of /var/log together (default 20 MB)
 *   logs.max_boots  logs of the last N starts, this one included (default 3)
 *                   whichever limit is reached first. Old boots go first,
 *                   then rotated power/battery logs; a single boot that
 *                   outgrows the limit is continued in a new part and its
 *                   older parts are deleted. Checked at boot and every
 *                   5 minutes, so logs shrink steadily, never all at once.
 *   stats.keep_days reading statistics older than this are dropped from
 *                   the reading journal (default 0 = keep forever).
 */
#define LOG_TAG "storage"
#include <glyphex/storage.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/settings.h>
#include <glyphex/packages.h>
#include <glyphex/notify.h>
#include <glyphex/reading.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define LOG_DIR   "/var/log"
#define UPD_DIR   GX_STATE_DIR "/update"

static const struct { const char *id, *label; } cats[SC_COUNT] = {
    [SC_BOOKS] = { "books", "Books" },
    [SC_COMICS] = { "comics", "Comics and manga" },
    [SC_DOCUMENTS] = { "documents", "Documents (PDF)" },
    [SC_NOTES] = { "notes", "Notes and highlights" },
    [SC_PICTURES] = { "pictures", "Pictures and drawings" },
    [SC_DOWNLOADS] = { "downloads", "Downloads" },
    [SC_APPS] = { "apps", "Apps" },
    [SC_APP_DATA] = { "app_data", "App data" },
    [SC_DICTIONARIES] = { "dictionaries", "Dictionaries" },
    [SC_FONTS] = { "fonts", "Fonts" },
    [SC_STATS] = { "stats", "Reading statistics" },
    [SC_CACHE] = { "cache", "Caches (covers, web pages)" },
    [SC_LOGS] = { "logs", "Logs" },
    [SC_UPDATES] = { "updates", "Downloaded updates" },
    [SC_SYSTEM] = { "system", "GlyphexOS" },
    [SC_OTHER_USERS] = { "other_users", "Other users" },
    [SC_OTHER] = { "other", "Other files" },
};

const char *storage_cat_id(int c) { return c >= 0 && c < SC_COUNT ? cats[c].id : "?"; }
const char *storage_cat_label(int c) { return c >= 0 && c < SC_COUNT ? cats[c].label : "?"; }
int storage_cat_from_id(const char *id)
{
    for (int i = 0; i < SC_COUNT; i++) if (id && !strcmp(cats[i].id, id)) return i;
    return -1;
}

static uint64_t blk = 4096;
static uint64_t on_disk(uint64_t size) { return (size + blk - 1) / blk * blk; }

static bool starts(const char *s, const char *prefix, const char **rest)
{
    size_t n = strlen(prefix);
    if (strncmp(s, prefix, n) || (s[n] && s[n] != '/')) return false;
    if (rest) *rest = s + n;
    return true;
}

static int ext_cat(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return SC_BOOKS;
    dot++;
    static const char *const comic[] = { "cbz", "cbr", "cb7", "cbt", NULL };
    static const char *const doc[] = { "pdf", "djvu", "xps", "oxps", NULL };
    static const char *const pic[] = { "jpg", "jpeg", "png", "gif", "bmp", "webp", NULL };
    for (int i = 0; comic[i]; i++) if (!strcasecmp(dot, comic[i])) return SC_COMICS;
    for (int i = 0; doc[i]; i++) if (!strcasecmp(dot, doc[i])) return SC_DOCUMENTS;
    for (int i = 0; pic[i]; i++) if (!strcasecmp(dot, pic[i])) return SC_COMICS;    /* pages of a comic folder */
    if (!strcasecmp(dot, "notes") || !strcasecmp(dot, "md")) return SC_NOTES;
    return SC_BOOKS;
}

/* The category of a path (absolute, normalized). */
static int classify(const char *path)
{
    const char *home = gx_home(), *r;
    if (starts(path, home, &r)) {
        char top[64] = "";
        const char *p = r[0] == '/' ? r + 1 : r;
        size_t i = 0;
        while (p[i] && p[i] != '/' && i < sizeof(top) - 1) { top[i] = p[i]; i++; }
        top[i] = 0;
        const char *rest = p + i;
        if (!strcmp(top, "Books")) return ext_cat(path);
        if (!strcmp(top, "Apps") || !strcmp(top, "Homes") || !strcmp(top, "Readers")) return SC_APPS;
        if (!strcmp(top, "Notes")) return SC_NOTES;
        if (!strcmp(top, "Pictures") || !strcmp(top, "Sketches") || !strcmp(top, "Screenshots")) return SC_PICTURES;
        if (!strcmp(top, "Downloads")) return SC_DOWNLOADS;
        if (!strcmp(top, "Dictionaries")) return SC_DICTIONARIES;
        if (!strcmp(top, "Fonts")) return SC_FONTS;
        if (!strcmp(top, ".cache")) return SC_CACHE;
        if (!strcmp(top, ".local") || !strcmp(top, ".config")) {
            if (strstr(rest, "/glyphex/reading-log.tsv") || strstr(rest, "/glyphex/reading.tsv") ||
                strstr(rest, "/glyphex/stats")) return SC_STATS;
            return SC_APP_DATA;
        }
        return SC_OTHER;
    }
    if (starts(path, "/home", &r)) return SC_OTHER_USERS;
    if (starts(path, LOG_DIR, NULL)) return SC_LOGS;
    if (starts(path, UPD_DIR, NULL)) return SC_UPDATES;
    if (starts(path, "/usr/share/dict", NULL)) return SC_DICTIONARIES;
    if (starts(path, GX_STATE_DIR "/battery.dat", NULL)) return SC_STATS;
    return SC_SYSTEM;
}

/* ------------------------------------------------------------ walking */

struct walk {
    uint32_t entries, limit;
    void (*fn)(struct walk *w, const char *path, const struct stat *st, bool dir);
    void *arg;
};

static void walk_dir(struct walk *w, char *path, size_t cap, int depth)
{
    if (depth > 24 || w->entries >= w->limit) return;
    vfs_dir_t *d;
    if (vfs_opendir(path, &d) < 0) return;
    size_t len = strlen(path);
    struct vfs_dirent de;
    while (vfs_readdir(d, &de) > 0 && w->entries < w->limit) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        if (len + 1 + strlen(de.name) + 1 > cap) continue;
        snprintf(path + len, cap - len, "%s%s", len == 1 ? "" : "/", de.name);
        w->entries++;
        if (de.type == DT_LNK) { path[len] = 0; continue; }
        struct stat st;
        if (vfs_stat(path, &st) == 0) {
            bool dir = S_ISDIR(st.st_mode);
            if (dir) {
                /* the virtual file systems, and nothing twice (an encrypted home is
                 * counted through its open, decrypted view at /home/<user>) */
                char own[80];
                ksnprintf(own, sizeof(own), "%s.crypt", gx_home());
                if (strcmp(path, "/dev") && strcmp(path, "/proc") && strcmp(path, "/lost+found") && strcmp(path, own) &&
                    strncmp(path, "/mnt/.crypt-", 12))
                    walk_dir(w, path, cap, depth + 1);
            } else if (S_ISREG(st.st_mode)) {
                w->fn(w, path, &st, false);
            }
        }
        path[len] = 0;
    }
    vfs_closedir(d);
}

static void walk(const char *root, struct walk *w)
{
    char path[512];
    snprintf(path, sizeof(path), "%s", root);
    walk_dir(w, path, sizeof(path), 0);
}

static void count_file(struct walk *w, const char *path, const struct stat *st, bool dir)
{
    (void)dir;
    struct storage_usage *u = w->arg;
    int c = classify(path);
    u->bytes[c] += on_disk((uint64_t)st->st_size);
    u->files[c]++;
}

int storage_measure(struct storage_usage *u)
{
    memset(u, 0, sizeof(*u));
    uint32_t t0 = uptime_ms();
    struct vfs_statfs sf;
    if (vfs_statfs("/", &sf) == 0) {
        u->total = sf.blocks * sf.block_size;
        u->free = sf.blocks_free * sf.block_size;
        u->block = sf.block_size;
        if (sf.block_size) blk = sf.block_size;
    }
    struct walk w = { .limit = 400000, .fn = count_file, .arg = u };
    walk("/", &w);
    u->scanned = w.entries;
    u->ms = uptime_ms() - t0;
    LOGI("measured %lu files and folders in %lu ms", (unsigned long)u->scanned, (unsigned long)u->ms);
    return 0;
}

static void sum_file(struct walk *w, const char *path, const struct stat *st, bool dir)
{
    (void)path; (void)dir;
    *(uint64_t *)w->arg += on_disk((uint64_t)st->st_size);
}

static uint64_t tree_size(const char *path)
{
    uint64_t n = 0;
    struct stat st;
    if (vfs_stat(path, &st) < 0) return 0;
    if (!S_ISDIR(st.st_mode)) return on_disk((uint64_t)st.st_size);
    struct walk w = { .limit = 100000, .fn = sum_file, .arg = &n };
    walk(path, &w);
    return n;
}

int storage_apps(struct storage_app *out, int max)
{
    int n = 0;
    char p[320];
    for (int i = 0; i < packages_count() && n < max; i++) {
        const struct package *pk = packages_at(i);
        struct storage_app *a = &out[n++];
        memset(a, 0, sizeof(*a));
        snprintf(a->id, sizeof(a->id), "%s", pk->id);
        snprintf(a->name, sizeof(a->name), "%s", pk->name);
        a->system = pk->system;
        a->package = on_disk(pk->size);
        snprintf(p, sizeof(p), "%s/.local/share/%s", gx_home(), pk->id);
        a->data = tree_size(p);
        snprintf(p, sizeof(p), "%s/.config/%s", gx_home(), pk->id);
        a->data += tree_size(p);
        snprintf(p, sizeof(p), "%s/.cache/%s", gx_home(), pk->id);
        a->cache = tree_size(p);
    }
    return n;
}

/* ------------------------------------------------------------ largest */

struct top { struct storage_item *it; int n, max, cat; };

static void top_add(struct top *t, const char *path, uint64_t bytes)
{
    if (t->n < t->max) t->n++;
    else if (bytes <= t->it[t->n - 1].bytes) return;
    int i = t->n - 1;
    while (i > 0 && t->it[i - 1].bytes < bytes) { t->it[i] = t->it[i - 1]; i--; }
    snprintf(t->it[i].path, sizeof(t->it[i].path), "%s", path);
    t->it[i].bytes = bytes;
}

static void top_file(struct walk *w, const char *path, const struct stat *st, bool dir)
{
    (void)dir;
    struct top *t = w->arg;
    if (classify(path) == t->cat) top_add(t, path, on_disk((uint64_t)st->st_size));
}

static const char *cat_root(int cat, char *b, size_t n)
{
    const char *h = gx_home();
    switch (cat) {
    case SC_BOOKS: case SC_COMICS: case SC_DOCUMENTS: snprintf(b, n, "%s/Books", h); break;
    case SC_NOTES: snprintf(b, n, "%s/Notes", h); break;
    case SC_DOWNLOADS: snprintf(b, n, "%s/Downloads", h); break;
    case SC_CACHE: snprintf(b, n, "%s/.cache", h); break;
    case SC_LOGS: snprintf(b, n, LOG_DIR); break;
    case SC_UPDATES: snprintf(b, n, UPD_DIR); break;
    case SC_FONTS: snprintf(b, n, "%s/Fonts", h); break;
    case SC_PICTURES: case SC_APP_DATA: case SC_STATS: case SC_DICTIONARIES: snprintf(b, n, "%s", h); break;
    case SC_OTHER_USERS: snprintf(b, n, "/home"); break;
    default: snprintf(b, n, "/"); break;
    }
    return b;
}

int storage_largest(int cat, struct storage_item *out, int max)
{
    if (cat < 0 || cat >= SC_COUNT || max <= 0) return 0;
    struct top t = { .it = out, .max = max, .cat = cat };
    if (cat == SC_APPS || cat == SC_APP_DATA) {
        /* per package: data folders are what grows */
        char p[320];
        for (int i = 0; i < packages_count(); i++) {
            const struct package *pk = packages_at(i);
            if (cat == SC_APPS) { if (!pk->system) top_add(&t, pk->path, on_disk(pk->size)); continue; }
            snprintf(p, sizeof(p), "%s/.local/share/%s", gx_home(), pk->id);
            uint64_t s = tree_size(p);
            snprintf(p, sizeof(p), "%s/.config/%s", gx_home(), pk->id);
            s += tree_size(p);
            snprintf(p, sizeof(p), "%s/.local/share/%s", gx_home(), pk->id);
            if (s) top_add(&t, p, s);
        }
        return t.n;
    }
    if (cat == SC_OTHER_USERS) {
        vfs_dir_t *d;
        if (vfs_opendir("/home", &d) < 0) return 0;
        struct vfs_dirent de;
        char p[320];
        while (vfs_readdir(d, &de) > 0) {
            if (de.name[0] == '.' && (!de.name[1] || !strcmp(de.name, ".."))) continue;
            snprintf(p, sizeof(p), "/home/%s", de.name);
            if (!strcmp(p, gx_home())) continue;
            top_add(&t, p, tree_size(p));
        }
        vfs_closedir(d);
        return t.n;
    }
    char root[320];
    struct walk w = { .limit = 400000, .fn = top_file, .arg = &t };
    walk(cat_root(cat, root, sizeof(root)), &w);
    return t.n;
}

/* ------------------------------------------------------------ cleaning */

static char cur_log[64];
static unsigned cur_boot;

static bool keep_in_cache(const char *path)
{
    /* the library index is rebuilt by a rescan; keep it so the library does not empty for a while */
    return strstr(path, "/.cache/glyphex/library.tsv") || strstr(path, "/.cache/glyphex/open-at");
}

struct del { uint64_t freed; uint32_t files; };

static void del_file(struct walk *w, const char *path, const struct stat *st, bool dir)
{
    (void)dir;
    struct del *d = w->arg;
    if (keep_in_cache(path)) return;
    if (vfs_unlink(path) == 0) { d->freed += on_disk((uint64_t)st->st_size); d->files++; }
}

static void remove_empty_dirs(char *path, size_t cap, int depth)
{
    if (depth > 24) return;
    vfs_dir_t *d;
    if (vfs_opendir(path, &d) < 0) return;
    size_t len = strlen(path);
    struct vfs_dirent de;
    char names[16][VFS_NAME_MAX + 1];
    int nn = 0;
    while (vfs_readdir(d, &de) > 0 && nn < 16) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..") || de.type != DT_DIR) continue;
        snprintf(names[nn++], sizeof(names[0]), "%s", de.name);
    }
    vfs_closedir(d);
    for (int i = 0; i < nn; i++) {
        snprintf(path + len, cap - len, "/%s", names[i]);
        remove_empty_dirs(path, cap, depth + 1);
        vfs_rmdir(path);                       /* fails (and stays) if not empty */
        path[len] = 0;
    }
}

static uint64_t delete_tree_files(const char *root, uint32_t *files)
{
    struct del d = { 0 };
    struct walk w = { .limit = 400000, .fn = del_file, .arg = &d };
    walk(root, &w);
    char p[512];
    snprintf(p, sizeof(p), "%s", root);
    remove_empty_dirs(p, sizeof(p), 0);
    if (files) *files = d.files;
    return d.freed;
}

static uint64_t file_size(const char *path)
{
    struct stat st;
    return vfs_stat(path, &st) == 0 && S_ISREG(st.st_mode) ? on_disk((uint64_t)st.st_size) : 0;
}

static uint64_t delete_file(const char *path)
{
    uint64_t s = file_size(path);
    return s && vfs_unlink(path) == 0 ? s : 0;
}

/* Boot logs: boot-NNNN.log and the earlier parts of a long boot, boot-NNNN.K.log. */
struct logf { char name[48]; unsigned boot, part; uint64_t size; };

static int list_logs(struct logf *out, int max, uint64_t *total)
{
    int n = 0;
    *total = 0;
    vfs_dir_t *d;
    if (vfs_opendir(LOG_DIR, &d) < 0) return 0;
    struct vfs_dirent de;
    char p[128];
    while (vfs_readdir(d, &de) > 0) {
        if (de.type == DT_LNK || de.name[0] == '.') continue;
        snprintf(p, sizeof(p), LOG_DIR "/%s", de.name);
        uint64_t s = file_size(p);
        *total += s;
        unsigned b = 0, part = 0;
        if (n < max && (sscanf(de.name, "boot-%u.%u.log", &b, &part) == 2 || sscanf(de.name, "boot-%u.log", &b) == 1) &&
            strlen(de.name) < sizeof(out[0].name)) {
            if (!strstr(de.name, ".log")) continue;
            if (sscanf(de.name, "boot-%u.%u.log", &b, &part) != 2) part = 1000000;   /* the live file is the newest part */
            snprintf(out[n].name, sizeof(out[n].name), "%s", de.name);
            out[n].boot = b; out[n].part = part; out[n].size = s;
            n++;
        }
    }
    vfs_closedir(d);
    /* oldest first */
    for (int i = 1; i < n; i++) {
        struct logf x = out[i];
        int j = i;
        while (j > 0 && (out[j - 1].boot > x.boot || (out[j - 1].boot == x.boot && out[j - 1].part > x.part))) { out[j] = out[j - 1]; j--; }
        out[j] = x;
    }
    return n;
}

static void rotate_current_log(void)
{
    if (!cur_log[0]) return;
    char part[80];
    unsigned k = 1;
    for (; k < 1000; k++) {
        snprintf(part, sizeof(part), LOG_DIR "/boot-%04u.%u.log", cur_boot, k);
        struct stat st;
        if (vfs_stat(part, &st) < 0) break;
    }
    char next[80];
    snprintf(next, sizeof(next), "%s.new", cur_log);
    vfs_unlink(next);
    if (klog_switch_file(next) < 0) return;
    vfs_rename(cur_log, part);
    vfs_rename(next, cur_log);
    LOGI("log rotated: the earlier part of this boot's log is %s (Settings > Storage > Logs)", part);
}

void storage_set_current_log(const char *path, unsigned boot_number)
{
    snprintf(cur_log, sizeof(cur_log), "%s", path ? path : "");
    cur_boot = boot_number;
}

static void logs_retention(bool verbose)
{
    int max_mb = settings_get_int("logs.max_mb", 20);
    int max_boots = settings_get_int("logs.max_boots", 3);
    static struct logf lf[160];
    uint64_t total;
    int n = list_logs(lf, 160, &total);
    uint64_t limit = max_mb > 0 ? (uint64_t)max_mb << 20 : 0;
    uint64_t freed = 0;
    int deleted = 0;
    /* 1. whole boots beyond the newest max_boots (the running boot counts) */
    if (max_boots > 0) {
        unsigned boots[160];
        int nb = 0;
        for (int i = 0; i < n; i++) if (!nb || boots[nb - 1] != lf[i].boot) boots[nb++] = lf[i].boot;
        int excess = nb - max_boots;
        for (int i = 0; i < n && excess > 0; i++) {
            if (lf[i].boot == cur_boot) continue;
            unsigned b = lf[i].boot;
            for (int j = i; j < n && lf[j].boot == b; j++) {
                char p[96];
                snprintf(p, sizeof(p), LOG_DIR "/%s", lf[j].name);
                uint64_t s = delete_file(p);
                if (s) { freed += s; total -= s; deleted++; lf[j].size = 0; }
                i = j;
            }
            excess--;
        }
    }
    /* 2. over the size limit: rotated power/battery logs, then oldest boots and parts */
    if (limit && total > limit) {
        static const char *const extra[] = { LOG_DIR "/power.log.1", LOG_DIR "/battery.log.1", NULL };
        for (int i = 0; extra[i] && total > limit; i++) {
            uint64_t s = delete_file(extra[i]);
            if (s) { freed += s; total -= s; deleted++; }
        }
        for (int i = 0; i < n && total > limit; i++) {
            if (!lf[i].size) continue;
            bool live = lf[i].boot == cur_boot && lf[i].part == 1000000;
            if (live) continue;
            char p[96];
            snprintf(p, sizeof(p), LOG_DIR "/%s", lf[i].name);
            uint64_t s = delete_file(p);
            if (s) { freed += s; total -= s; deleted++; lf[i].size = 0; }
        }
    }
    /* 3. this boot alone is too big: continue in a new part (the old part goes next time) */
    if (limit && cur_log[0]) {
        uint64_t live = file_size(cur_log);
        if (live > limit / 2 && live > (1u << 20)) rotate_current_log();
    }
    if (deleted || verbose)
        LOGI("logs: %d file(s) deleted (%llu KB), %llu KB in %s now (limit %d MB, %d boots)", deleted,
             (unsigned long long)(freed >> 10), (unsigned long long)(total >> 10), LOG_DIR, max_mb, max_boots);
}

static void stats_retention(void)
{
    int days = settings_get_int("stats.keep_days", 0);
    if (days <= 0 || !time_wallclock_valid()) return;
    uint32_t before = (uint32_t)time_wallclock() - (uint32_t)days * 86400u;
    int dropped = reading_journal_prune(before);
    if (dropped > 0) LOGI("reading statistics: %d entr%s older than %d days removed", dropped, dropped == 1 ? "y" : "ies", days);
}

void storage_retention(bool at_boot)
{
    static uint32_t last_stats;
    logs_retention(at_boot);
    if (at_boot || uptime_ms() - last_stats > 6u * 3600u * 1000u) {
        last_stats = uptime_ms();
        stats_retention();
    }
}

void storage_check_space(void)
{
    static bool warned;
    int mb = settings_get_int("storage.warn_mb", 200);
    struct vfs_statfs sf;
    if (mb <= 0 || vfs_statfs("/", &sf) < 0) return;
    uint64_t free_ = sf.blocks_free * sf.block_size;
    if (free_ < ((uint64_t)mb << 20)) {
        if (!warned) {
            warned = true;
            char body[160];
            ksnprintf(body, sizeof(body), "Only %llu MB left on the card. Settings > Storage shows what uses the space.",
                      (unsigned long long)(free_ >> 20));
            notify_post("org.glyphex.system", "GlyphexOS", "The card is almost full", body, "settings:storage");
            LOGW("low storage: %llu MB free (warning below %d MB)", (unsigned long long)(free_ >> 20), mb);
        }
    } else if (free_ > ((uint64_t)mb << 20) + (16u << 20)) {
        warned = false;
    }
}

long long storage_clean(const char *what, char *msg, size_t n)
{
    uint64_t freed = 0;
    uint32_t files = 0;
    char p[320];
    if (!what) return -1;
    if (!strcmp(what, "cache")) {
        snprintf(p, sizeof(p), "%s/.cache", gx_home());
        freed = delete_tree_files(p, &files);
        snprintf(msg, n, "%lu cached file%s deleted", (unsigned long)files, files == 1 ? "" : "s");
    } else if (!strcmp(what, "logs")) {
        static struct logf lf[160];
        uint64_t total;
        int k = list_logs(lf, 160, &total);
        for (int i = 0; i < k; i++) {
            if (lf[i].boot == cur_boot && lf[i].part == 1000000) continue;
            snprintf(p, sizeof(p), LOG_DIR "/%s", lf[i].name);
            uint64_t s = delete_file(p);
            if (s) { freed += s; files++; }
        }
        static const char *const extra[] = { LOG_DIR "/power.log.1", LOG_DIR "/battery.log.1", NULL };
        for (int i = 0; extra[i]; i++) { uint64_t s = delete_file(extra[i]); if (s) { freed += s; files++; } }
        snprintf(msg, n, "%lu old log%s deleted (this start's log is kept)", (unsigned long)files, files == 1 ? "" : "s");
    } else if (!strcmp(what, "updates")) {
        vfs_dir_t *d;
        if (vfs_opendir(UPD_DIR, &d) == 0) {
            struct vfs_dirent de;
            char names[16][64];
            int nn = 0;
            while (vfs_readdir(d, &de) > 0 && nn < 16)
                if (strstr(de.name, ".gxu")) snprintf(names[nn++], sizeof(names[0]), "%.63s", de.name);
            vfs_closedir(d);
            for (int i = 0; i < nn; i++) {
                snprintf(p, sizeof(p), UPD_DIR "/%s", names[i]);
                uint64_t s = delete_file(p);
                if (s) { freed += s; files++; }
            }
        }
        snprintf(msg, n, files ? "Downloaded update deleted (it is downloaded again when needed)" : "No downloaded update");
    } else if (!strcmp(what, "stats")) {
        snprintf(p, sizeof(p), "%s/.local/share/glyphex/reading-log.tsv", gx_home());
        uint64_t before = file_size(p);
        reading_journal_prune(0xFFFFFFFFu);
        freed = before > file_size(p) ? before - file_size(p) : 0;
        snprintf(msg, n, "Reading statistics deleted");
    } else if (!strncmp(what, "app_cache:", 10) || !strncmp(what, "app_data:", 9)) {
        bool data = what[4] == 'd';
        const char *id = strchr(what, ':') + 1;
        if (!id[0] || strchr(id, '/') || strstr(id, "..")) return -1;
        snprintf(p, sizeof(p), "%s/.cache/%s", gx_home(), id);
        freed = delete_tree_files(p, &files);
        if (data) {
            uint32_t f2 = 0;
            snprintf(p, sizeof(p), "%s/.local/share/%s", gx_home(), id);
            freed += delete_tree_files(p, &f2);
            files += f2;
            snprintf(p, sizeof(p), "%s/.config/%s", gx_home(), id);
            freed += delete_tree_files(p, &f2);
            files += f2;
        }
        snprintf(msg, n, "%lu file%s deleted", (unsigned long)files, files == 1 ? "" : "s");
    } else {
        return -1;
    }
    LOGI("clean %s: %s, %llu KB freed", what, msg, (unsigned long long)(freed >> 10));
    return (long long)freed;
}
