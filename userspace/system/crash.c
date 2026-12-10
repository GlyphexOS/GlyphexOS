/*
 * GlyphexOS - package failures (include/glyphex/crash.h).
 */
#define LOG_TAG "crash"
#include <glyphex/crash.h>
#include <glyphex/packages.h>
#include <glyphex/notify.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/time.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#define MAX_ENTRIES 32
#define CRASH_FILE GX_STATE_DIR "/crashes.tsv"

struct entry { char id[64]; int count; uint32_t when; char err[160]; };
static struct entry tab[MAX_ENTRIES];
static int ntab;
static bool loaded;
static kmutex_t lock;
static bool lock_ready;

static void lock_init(void) { if (!lock_ready) { kmutex_init(&lock); lock_ready = true; } }

static void load(void)
{
    if (loaded) return;
    loaded = true;
    char *t = malloc(32 * 1024);
    if (!t) return;
    ssize_t n = vfs_read_file(CRASH_FILE, t, 32 * 1024 - 1);
    if (n <= 0) { free(t); return; }
    t[n] = 0;
    for (char *line = t, *nl; line && *line && ntab < MAX_ENTRIES; line = nl) {
        nl = strchr(line, '\n');
        if (nl) *nl++ = 0;
        char *f[4] = { line, NULL, NULL, NULL };
        for (int i = 1; i < 4; i++) { f[i] = f[i - 1] ? strchr(f[i - 1], '\t') : NULL; if (f[i]) *f[i]++ = 0; }
        if (!f[1] || !*f[0]) continue;
        struct entry *e = &tab[ntab++];
        ksnprintf(e->id, sizeof(e->id), "%s", f[0]);
        e->count = atoi(f[1]);
        e->when = f[2] ? (uint32_t)strtoul(f[2], NULL, 10) : 0;
        ksnprintf(e->err, sizeof(e->err), "%s", f[3] ? f[3] : "");
    }
    free(t);
}

static void save(void)
{
    char *b = malloc(MAX_ENTRIES * 260 + 1);
    if (!b) return;
    size_t len = 0;
    for (int i = 0; i < ntab; i++)
        if (tab[i].count > 0)
            len += (size_t)ksnprintf(b + len, 260, "%s\t%d\t%lu\t%s\n", tab[i].id, tab[i].count,
                                     (unsigned long)tab[i].when, tab[i].err);
    vfs_mkdir_p(GX_STATE_DIR, 0755);
    if (vfs_write_file(CRASH_FILE, b, len, false) < 0) LOGW("cannot write %s", CRASH_FILE);
    free(b);
}

static struct entry *find(const char *id, bool create)
{
    for (int i = 0; i < ntab; i++) if (!strcmp(tab[i].id, id)) return &tab[i];
    if (!create) return NULL;
    if (ntab == MAX_ENTRIES) {                       /* forget the oldest */
        int o = 0;
        for (int i = 1; i < ntab; i++) if (tab[i].when < tab[o].when) o = i;
        tab[o] = tab[--ntab];
    }
    struct entry *e = &tab[ntab++];
    memset(e, 0, sizeof(*e));
    ksnprintf(e->id, sizeof(e->id), "%s", id);
    return e;
}

void crash_record(const char *id, const char *error)
{
    if (!id || !*id) return;
    lock_init();
    kmutex_lock(&lock);
    load();
    struct entry *e = find(id, true);
    e->count++;
    e->when = (uint32_t)time_wallclock();
    /* one line, no tabs: the first line of the error */
    ksnprintf(e->err, sizeof(e->err), "%s", error ? error : "");
    for (char *c = e->err; *c; c++) if (*c == '\n' || *c == '\t' || *c == '\r') { *c = 0; break; }
    int count = e->count;
    char err[160];
    ksnprintf(err, sizeof(err), "%s", e->err);
    save();
    kmutex_unlock(&lock);
    const struct package *p = packages_find(id);
    const char *name = p ? p->name : id;
    LOGW("%s failed (%d time(s) in a row): %s", id, count, err);
    if (p && p->type == PKG_HOME) return;            /* the boot menu shows those */
    char title[96], body[400], action[192];
    ksnprintf(title, sizeof(title), "%s stopped working", name);
    if (count >= 2)
        ksnprintf(body, sizeof(body), "It failed %d times in a row. Open it to reset it (its data is kept in a copy). %s",
                  count, err);
    else
        ksnprintf(body, sizeof(body), "%s", err);
    ksnprintf(action, sizeof(action), "app:%s", id);
    notify_post("org.glyphex.system", "GlyphexOS", title, body, action);
}

void crash_clear(const char *id)
{
    if (!id || !*id) return;
    lock_init();
    kmutex_lock(&lock);
    load();
    struct entry *e = find(id, false);
    if (e && e->count) {
        LOGI("%s works again (exited cleanly after %d failure(s))", id, e->count);
        e->count = 0;
        save();
    }
    kmutex_unlock(&lock);
}

int crash_count(const char *id, char *last_error, size_t errlen, uint32_t *when)
{
    lock_init();
    kmutex_lock(&lock);
    load();
    struct entry *e = find(id, false);
    int c = e ? e->count : 0;
    if (last_error && errlen) ksnprintf(last_error, errlen, "%s", e ? e->err : "");
    if (when) *when = e ? e->when : 0;
    kmutex_unlock(&lock);
    return c;
}

static int move_aside(const char *base, const char *id, const char *stamp, char *moved, size_t n)
{
    char from[256], to[288];
    ksnprintf(from, sizeof(from), "%s/%s", base, id);
    struct stat st;
    if (vfs_stat(from, &st) < 0) return 0;
    ksnprintf(to, sizeof(to), "%s/%s.reset-%s", base, id, stamp);
    int r = vfs_rename(from, to);
    if (r < 0) { LOGE("reset %s: cannot move %s to %s (%d)", id, from, to, r); return r; }
    LOGI("reset %s: moved %s to %s", id, from, to);
    if (moved && !moved[0]) ksnprintf(moved, n, "%s", to);
    return 0;
}

int crash_reset_package(const char *id, char *moved_to, size_t n)
{
    if (!id || !*id || strchr(id, '/') || !strcmp(id, ".") || !strcmp(id, "..")) return -EINVAL;
    if (moved_to && n) moved_to[0] = 0;
    char stamp[32];
    uint64_t now = time_wallclock();
    if (now > 1700000000ull) {
        struct ktm tm;
        unix_to_ktm(now, &tm);
        ksnprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d", tm.year, tm.mon, tm.mday, tm.hour, tm.min, tm.sec);
    } else {
        ksnprintf(stamp, sizeof(stamp), "t%lu", (unsigned long)uptime_ms());
    }
    int r = move_aside(GX_DATA_DIR, id, stamp, moved_to, n);
    if (r == 0) r = move_aside(GX_CONFIG_DIR, id, stamp, moved_to, n);
    char cache[256];
    ksnprintf(cache, sizeof(cache), "%s/%s", GX_CACHE_DIR, id);
    vfs_remove_tree(cache);
    lock_init();
    kmutex_lock(&lock);
    load();
    struct entry *e = find(id, false);
    if (e) { e->count = 0; save(); }
    kmutex_unlock(&lock);
    return r;
}
