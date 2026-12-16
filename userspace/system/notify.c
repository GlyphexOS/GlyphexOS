/*
 * GlyphexOS - the notification service (docs/sdk/notifications.md).
 *
 * Small on purpose: a fixed ring of NOTIFY_MAX entries in RAM (no
 * allocation after boot), saved to /var/lib/glyphex/notifications at most
 * every few seconds when something changed, a "notify" event to every
 * process when one arrives or the list changes, and /proc/notifications.
 * No task of its own: it runs in the caller's context.
 *
 * Any package posts with gx.notify.send{ title, body, action }. The UI toolkit
 * shows a banner below the top bar for a few seconds, and the bell in the
 * status bar counts the unread ones. Settings > Files & apps > Notifications
 * turns the whole service off (posts are then dropped).
 */
#define LOG_TAG "notify"
#include <glyphex/notify.h>
#include <glyphex/runtime.h>
#include <glyphex/settings.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STORE "/var/lib/glyphex/notifications"

static struct notification ring[NOTIFY_MAX];
static int count;                    /* entries in use, newest last */
static uint32_t next_id = 1;
static bool loaded, dirty;
static uint32_t dirty_since;
static kmutex_t lock;

static void announce(const char *what, uint32_t id)
{
    struct gx_event ev = { .type = GXE_NOTIFY, .time = uptime_ms(), .id = (int32_t)id };
    ksnprintf(ev.key, sizeof(ev.key), "%s", what);
    session_broadcast(&ev);
}

/* one line per notification: id \t time \t read \t app \t app name \t title \t body \t action (tabs/newlines escaped) */
static void put_field(char *out, size_t n, size_t *o, const char *s)
{
    for (; *s && *o + 3 < n; s++) {
        if (*s == '\t') { out[(*o)++] = '\\'; out[(*o)++] = 't'; }
        else if (*s == '\n') { out[(*o)++] = '\\'; out[(*o)++] = 'n'; }
        else if (*s == '\\') { out[(*o)++] = '\\'; out[(*o)++] = '\\'; }
        else out[(*o)++] = *s;
    }
    if (*o < n) out[(*o)++] = '\t';
}

static void get_field(char **p, char *dst, size_t n)
{
    size_t k = 0;
    char *s = *p;
    while (*s && *s != '\t' && *s != '\n') {
        char c = *s++;
        if (c == '\\' && *s) { c = *s++; c = c == 't' ? '\t' : c == 'n' ? '\n' : c; }
        if (k + 1 < n) dst[k++] = c;
    }
    dst[k] = 0;
    if (*s == '\t') s++;
    *p = s;
}

static void load(void)
{
    if (loaded) return;
    loaded = true;
    kmutex_init(&lock);
    char *buf = malloc(NOTIFY_MAX * 900);
    if (!buf) return;
    ssize_t n = vfs_read_file(STORE, buf, NOTIFY_MAX * 900 - 1);
    if (n > 0) {
        buf[n] = 0;
        for (char *line = buf, *next; line && *line && count < NOTIFY_MAX; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            struct notification *x = &ring[count];
            memset(x, 0, sizeof(*x));
            char num[16];
            char *p = line;
            get_field(&p, num, sizeof(num)); x->id = (uint32_t)strtoul(num, NULL, 10);
            get_field(&p, num, sizeof(num)); x->time = (uint32_t)strtoul(num, NULL, 10);
            get_field(&p, num, sizeof(num)); x->read = num[0] == '1';
            get_field(&p, x->app, sizeof(x->app));
            get_field(&p, x->app_name, sizeof(x->app_name));
            get_field(&p, x->title, sizeof(x->title));
            get_field(&p, x->body, sizeof(x->body));
            get_field(&p, x->action, sizeof(x->action));
            if (!x->id) continue;
            if (x->id >= next_id) next_id = x->id + 1;
            count++;
        }
    }
    free(buf);
    LOGI("%d notification(s) kept from the last session", count);
}

static void save_now(void)
{
    char *buf = malloc(NOTIFY_MAX * 900);
    if (!buf) return;
    size_t o = 0, n = NOTIFY_MAX * 900;
    for (int i = 0; i < count; i++) {
        struct notification *x = &ring[i];
        char num[16];
        ksnprintf(num, sizeof(num), "%lu", (unsigned long)x->id); put_field(buf, n, &o, num);
        ksnprintf(num, sizeof(num), "%lu", (unsigned long)x->time); put_field(buf, n, &o, num);
        put_field(buf, n, &o, x->read ? "1" : "0");
        put_field(buf, n, &o, x->app);
        put_field(buf, n, &o, x->app_name);
        put_field(buf, n, &o, x->title);
        put_field(buf, n, &o, x->body);
        put_field(buf, n, &o, x->action);
        if (o > 0) buf[o - 1] = '\n';
    }
    vfs_mkdir_p("/var/lib/glyphex", 0755);
    vfs_write_file(STORE, buf, o, false);
    free(buf);
    dirty = false;
}

static void changed(void)
{
    if (!dirty) dirty_since = uptime_ms();
    dirty = true;
}

void notify_flush(bool force)
{
    if (!loaded || !dirty) return;
    if (force || uptime_ms() - dirty_since > 3000) {
        kmutex_lock(&lock);
        save_now();
        kmutex_unlock(&lock);
    }
}

bool notify_enabled(void) { return settings_get_int("notify.enabled", 1) != 0; }

uint32_t notify_post(const char *app, const char *app_name, const char *title, const char *body, const char *action)
{
    load();
    if (!notify_enabled()) return 0;
    if ((!title || !*title) && (!body || !*body)) return 0;
    kmutex_lock(&lock);
    if (count == NOTIFY_MAX) { memmove(ring, ring + 1, sizeof(ring[0]) * (NOTIFY_MAX - 1)); count--; }
    struct notification *x = &ring[count++];
    memset(x, 0, sizeof(*x));
    x->id = next_id++;
    x->time = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
    ksnprintf(x->app, sizeof(x->app), "%s", app ? app : "system");
    ksnprintf(x->app_name, sizeof(x->app_name), "%s", app_name && *app_name ? app_name : x->app);
    ksnprintf(x->title, sizeof(x->title), "%s", title ? title : "");
    ksnprintf(x->body, sizeof(x->body), "%s", body ? body : "");
    ksnprintf(x->action, sizeof(x->action), "%s", action ? action : "");
    uint32_t id = x->id;
    changed();
    kmutex_unlock(&lock);
    LOGI("from %s: %s", app ? app : "system", title ? title : "");
    announce("new", id);
    return id;
}

int notify_list(struct notification *out, int max)
{
    load();
    kmutex_lock(&lock);
    int n = 0;
    for (int i = count - 1; i >= 0 && n < max; i--) out[n++] = ring[i];       /* newest first */
    kmutex_unlock(&lock);
    return n;
}

bool notify_get(uint32_t id, struct notification *out)
{
    load();
    bool ok = false;
    kmutex_lock(&lock);
    for (int i = 0; i < count; i++) if (ring[i].id == id) { *out = ring[i]; ok = true; break; }
    kmutex_unlock(&lock);
    return ok;
}

int notify_unread(void)
{
    load();
    int n = 0;
    kmutex_lock(&lock);
    for (int i = 0; i < count; i++) n += !ring[i].read;
    kmutex_unlock(&lock);
    return n;
}

void notify_mark_read(const uint32_t *ids, int n)
{
    load();
    bool any = false;
    kmutex_lock(&lock);
    for (int i = 0; i < count; i++) {
        if (ring[i].read) continue;
        bool hit = n < 0;
        for (int k = 0; k < n && !hit; k++) hit = ring[i].id == ids[k];
        if (hit) { ring[i].read = true; any = true; }
    }
    if (any) changed();
    kmutex_unlock(&lock);
    if (any) announce("read", 0);
}

void notify_clear(uint32_t id)
{
    load();
    kmutex_lock(&lock);
    if (id == 0) count = 0;
    else
        for (int i = 0; i < count; i++)
            if (ring[i].id == id) { memmove(&ring[i], &ring[i + 1], sizeof(ring[0]) * (size_t)(count - i - 1)); count--; break; }
    changed();
    kmutex_unlock(&lock);
    announce("cleared", id);
}

/* Remove every notification of an app with this action (0.11: an update that
 * is installed, or replaced by a newer one, must not stay in the list as
 * "ready to install"). Returns how many went. */
int notify_clear_action(const char *app, const char *action)
{
    load();
    int gone = 0;
    kmutex_lock(&lock);
    for (int i = 0; i < count; i++) {
        if (strcmp(ring[i].action, action) || (app && strcmp(ring[i].app, app))) continue;
        memmove(&ring[i], &ring[i + 1], sizeof(ring[0]) * (size_t)(count - i - 1));
        count--; i--; gone++;
    }
    if (gone) changed();
    kmutex_unlock(&lock);
    if (gone) { LOGI("%d old notification(s) \"%s\" removed", gone, action); announce("cleared", 0); }
    return gone;
}

int notify_proc(char *b, size_t n)
{
    load();
    size_t o = (size_t)ksnprintf(b, n, "# %d notification(s), %d unread%s\n", count, notify_unread(),
                                 notify_enabled() ? "" : " (notifications are turned off)");
    kmutex_lock(&lock);
    for (int i = count - 1; i >= 0 && o < n - 1; i--)
        o += (size_t)ksnprintf(b + o, n - o, "%lu\t%s\t%s\t%s\t%s\n", (unsigned long)ring[i].id, ring[i].read ? "read" : "new",
                               ring[i].app, ring[i].title, ring[i].body);
    kmutex_unlock(&lock);
    return (int)(o < n ? o : n - 1);
}
