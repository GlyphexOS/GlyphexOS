/*
 * GlyphexOS - the clipboard and its history (include/glyphex/clipboard.h,
 * docs/clipboard.md).
 *
 * The history lives in RAM (newest first) and is saved after every change to
 * ~/.local/share/glyphex/clipboard of the current user. It is loaded the
 * first time it is needed and again whenever the current user's home
 * changes (another user, or the same name after a restart). No task of its
 * own: everything runs in the caller's context under one lock.
 *
 * File format: "GXCLIP 1\n", then per entry (newest first) one header line
 *   <id> \t <unix ms> \t <pinned 0/1> \t <bytes> \t <source> \n
 * followed by exactly <bytes> of text and a "\n". Binary-safe for the text;
 * parsed without sscanf (newlib's is O(n) per call on big buffers).
 */
#define LOG_TAG "clipboard"
#include <glyphex/clipboard.h>
#include <glyphex/runtime.h>
#include <glyphex/settings.h>
#include <glyphex/devfs.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct clip {
    uint32_t id;
    uint64_t time_ms;
    bool     pinned;
    char     source[48];
    char    *text;
    size_t   len;
};

static struct clip *items[CLIP_MAX_ITEMS];
static int count;                     /* items[0] = the current clipboard */
static uint32_t next_id = 1, seq;
static char owner[160];               /* the home the history belongs to */
static kmutex_t lock;
static bool lock_ready;

static void lock_init(void) { if (!lock_ready) { kmutex_init(&lock); lock_ready = true; } }

static void store_path(char *b, size_t n) { ksnprintf(b, n, "%s/.local/share/glyphex/clipboard", gx_home()); }

static bool history_on(void) { return settings_get_int("clipboard.history", 1) != 0; }
static int history_size(void)
{
    int n = settings_get_int("clipboard.history_size", 50);
    return n < 1 ? 1 : n > CLIP_MAX_ITEMS ? CLIP_MAX_ITEMS : n;
}

static void free_clip(struct clip *c) { if (c) { free(c->text); free(c); } }

static void drop(int i)
{
    free_clip(items[i]);
    memmove(&items[i], &items[i + 1], (size_t)(count - i - 1) * sizeof(items[0]));
    count--;
}

static uint64_t now_ms(void) { return time_wallclock_valid() ? (uint64_t)time_wallclock() * 1000u : 0; }

/* ------------------------------------------------------------ the file */

static void save(void)
{
    char path[200], tmp[210];
    store_path(path, sizeof(path));
    if (!history_on()) {                /* nothing on the card: remove an old history */
        unlink(path);
        return;
    }
    char dir[200];
    ksnprintf(dir, sizeof(dir), "%s/.local/share/glyphex", gx_home());
    vfs_mkdir_p(dir, 0700);
    ksnprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { LOGW("cannot write %s (errno %d)", tmp, errno); return; }
    bool ok = write(fd, "GXCLIP 1\n", 9) == 9;
    for (int i = 0; ok && i < count; i++) {
        const struct clip *c = items[i];
        char h[128];
        int hn = ksnprintf(h, sizeof(h), "%lu\t%llu\t%d\t%lu\t%s\n", (unsigned long)c->id,
                           (unsigned long long)c->time_ms, c->pinned ? 1 : 0, (unsigned long)c->len, c->source);
        ok = write(fd, h, (size_t)hn) == hn && write(fd, c->text, c->len) == (ssize_t)c->len && write(fd, "\n", 1) == 1;
    }
    close(fd);
    if (!ok || rename(tmp, path) < 0) {
        LOGW("could not save the clipboard history to %s", path);
        unlink(tmp);
    }
}

static const char *field(const char *p, const char *end, unsigned long long *v)
{
    char *e;
    *v = strtoull(p, &e, 10);
    if (e == p || e >= end || *e != '\t') return NULL;
    return e + 1;
}

static void load(void)
{
    char path[200];
    store_path(path, sizeof(path));
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    off_t size = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (size <= 0 || size > CLIP_MAX_TOTAL + 64 * 1024) {
        if (size > 0) LOGW("%s is %ld bytes: too big, ignored", path, (long)size);
        close(fd);
        return;
    }
    char *buf = malloc((size_t)size + 1);
    ssize_t got = buf ? read(fd, buf, (size_t)size) : -1;
    close(fd);
    if (got != size || memcmp(buf, "GXCLIP 1\n", 9)) {
        LOGW("%s is not a clipboard history; ignored", path);
        free(buf);
        return;
    }
    const char *p = buf + 9, *end = buf + size;
    while (p < end && count < CLIP_MAX_ITEMS) {
        unsigned long long id, t, pin, len;
        const char *q = p;
        if (!(q = field(q, end, &id)) || !(q = field(q, end, &t)) || !(q = field(q, end, &pin)) ||
            !(q = field(q, end, &len)))
            break;
        const char *nl = memchr(q, '\n', (size_t)(end - q));
        if (!nl || len > CLIP_MAX_TEXT || (size_t)(end - (nl + 1)) < len + 1) break;
        struct clip *c = calloc(1, sizeof(*c));
        if (!c || !(c->text = malloc(len + 1))) { free(c); break; }
        c->id = (uint32_t)id;
        c->time_ms = t;
        c->pinned = pin != 0;
        size_t sl = (size_t)(nl - q) < sizeof(c->source) - 1 ? (size_t)(nl - q) : sizeof(c->source) - 1;
        memcpy(c->source, q, sl);
        memcpy(c->text, nl + 1, len);
        c->text[len] = 0;
        c->len = len;
        items[count++] = c;
        if (c->id >= next_id) next_id = c->id + 1;
        p = nl + 1 + len + 1;
    }
    free(buf);
    LOGI("history of %s: %d entries", gx_user(), count);
}

/* The history of the current user (lock held). */
static void ensure(void)
{
    if (!strcmp(owner, gx_home())) return;
    while (count) drop(count - 1);
    ksnprintf(owner, sizeof(owner), "%s", gx_home());
    if (history_on()) load();
}

static void announce(uint32_t id, const char *what)
{
    struct gx_event ev = { .type = GXE_CLIPBOARD, .time = uptime_ms(), .id = (int32_t)id };
    ksnprintf(ev.key, sizeof(ev.key), "%s", what);
    session_broadcast(&ev);
}

/* Keep the history within its limits: unpinned entries beyond the size,
 * then the oldest unpinned ones while the total is too big. Never [0]. */
static void trim(void)
{
    int keep = history_on() ? history_size() : 1;
    int unpinned = 0;
    for (int i = 0; i < count; i++) {
        if (items[i]->pinned) continue;
        if (++unpinned > keep && i > 0) { drop(i); i--; unpinned--; }
    }
    size_t total = 0;
    for (int i = 0; i < count; i++) total += items[i]->len;
    for (int i = count - 1; i > 0 && total > CLIP_MAX_TOTAL; i--)
        if (!items[i]->pinned) { total -= items[i]->len; drop(i); }
    while (count > CLIP_MAX_ITEMS) drop(count - 1);
}

static int find(uint32_t id)
{
    for (int i = 0; i < count; i++) if (items[i]->id == id) return i;
    return -1;
}

/* ------------------------------------------------------------ API */

int clipboard_set(const char *text, size_t len, const char *source)
{
    if (!text || !len) return -EINVAL;
    if (len > CLIP_MAX_TEXT) {
        size_t cut = CLIP_MAX_TEXT;
        while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) cut--;     /* whole characters */
        LOGW("text of %lu bytes cut to %lu", (unsigned long)len, (unsigned long)cut);
        len = cut;
    }
    lock_init();
    kmutex_lock(&lock);
    ensure();
    /* the same text again: move it to the top instead of a second copy */
    int i;
    for (i = 0; i < count; i++)
        if (items[i]->len == len && !memcmp(items[i]->text, text, len)) break;
    struct clip *c;
    if (i < count) {
        c = items[i];
        memmove(&items[1], &items[0], (size_t)i * sizeof(items[0]));
    } else {
        c = calloc(1, sizeof(*c));
        if (!c || !(c->text = malloc(len + 1))) { free(c); kmutex_unlock(&lock); return -ENOMEM; }
        memcpy(c->text, text, len);
        c->text[len] = 0;
        c->len = len;
        c->id = next_id++;
        if (count == CLIP_MAX_ITEMS) drop(count - 1);
        memmove(&items[1], &items[0], (size_t)count * sizeof(items[0]));
        count++;
    }
    items[0] = c;
    c->time_ms = now_ms();
    ksnprintf(c->source, sizeof(c->source), "%s", source && *source ? source : "GlyphexOS");
    for (char *s = c->source; *s; s++) if (*s == '\t' || *s == '\n') *s = ' ';
    trim();
    seq++;
    uint32_t id = c->id;
    save();
    kmutex_unlock(&lock);
    LOGI("copied %lu bytes from %s", (unsigned long)len, source && *source ? source : "GlyphexOS");
    announce(id, "copied");
    return (int)id;
}

static void fill_info(const struct clip *c, struct clip_info *info)
{
    if (!info) return;
    memset(info, 0, sizeof(*info));
    info->id = c->id;
    info->time_ms = c->time_ms;
    info->len = (uint32_t)c->len;
    info->pinned = c->pinned;
    ksnprintf(info->source, sizeof(info->source), "%s", c->source);
    /* the start of the text on one line: runs of white space become one space */
    size_t o = 0;
    bool sp = false;
    for (size_t k = 0; k < c->len && o < CLIP_PREVIEW; k++) {
        unsigned char ch = (unsigned char)c->text[k];
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') {
            if (o && !sp) info->preview[o++] = ' ';
            sp = true;
            continue;
        }
        sp = false;
        info->preview[o++] = (char)ch;
    }
    while (o > 0 && ((unsigned char)info->preview[o - 1] & 0xC0) == 0x80) o--;   /* no half character */
    if (o > 0 && ((unsigned char)info->preview[o - 1] & 0xC0) == 0xC0) o--;
    info->preview[o] = 0;
}

static char *copy_of(const struct clip *c, size_t *len, struct clip_info *info)
{
    char *t = malloc(c->len + 1);
    if (!t) return NULL;
    memcpy(t, c->text, c->len + 1);
    if (len) *len = c->len;
    fill_info(c, info);
    return t;
}

char *clipboard_get(size_t *len, struct clip_info *info)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    char *t = count ? copy_of(items[0], len, info) : NULL;
    kmutex_unlock(&lock);
    return t;
}

char *clipboard_get_entry(uint32_t id, size_t *len, struct clip_info *info)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    int i = find(id);
    char *t = i >= 0 ? copy_of(items[i], len, info) : NULL;
    kmutex_unlock(&lock);
    return t;
}

int clipboard_list(struct clip_info *out, int max)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    int n = 0;
    for (; n < count && n < max; n++) fill_info(items[n], &out[n]);
    kmutex_unlock(&lock);
    return n;
}

int clipboard_use(uint32_t id)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    int i = find(id);
    if (i < 0) { kmutex_unlock(&lock); return -ENOENT; }
    struct clip *c = items[i];
    memmove(&items[1], &items[0], (size_t)i * sizeof(items[0]));
    items[0] = c;
    c->time_ms = now_ms();
    seq++;
    save();
    kmutex_unlock(&lock);
    announce(id, "copied");
    return 0;
}

int clipboard_remove(uint32_t id)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    int i = find(id);
    if (i < 0) { kmutex_unlock(&lock); return -ENOENT; }
    drop(i);
    seq++;
    save();
    kmutex_unlock(&lock);
    announce(id, i == 0 ? "copied" : "changed");     /* removing the top one changes what is pasted */
    return 0;
}

int clipboard_pin(uint32_t id, bool pinned)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    int i = find(id);
    if (i < 0) { kmutex_unlock(&lock); return -ENOENT; }
    items[i]->pinned = pinned;
    if (!pinned) trim();
    seq++;
    save();
    kmutex_unlock(&lock);
    announce(id, "changed");
    return 0;
}

void clipboard_clear(bool keep_pinned)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    for (int i = count - 1; i >= 0; i--) if (!keep_pinned || !items[i]->pinned) drop(i);
    seq++;
    save();
    kmutex_unlock(&lock);
    LOGI("history cleared%s", keep_pinned ? " (pinned entries kept)" : "");
    announce(0, "copied");
}

uint32_t clipboard_seq(void) { return seq; }

void clipboard_settings_changed(void)
{
    lock_init();
    kmutex_lock(&lock);
    if (!strcmp(owner, gx_home())) {         /* loaded: apply the new limits now */
        trim();
        save();
    }
    kmutex_unlock(&lock);
}

int clipboard_proc(char *b, size_t n)
{
    lock_init();
    kmutex_lock(&lock);
    ensure();
    size_t o = 0;
    o += (size_t)ksnprintf(b + o, n - o, "%d entries (history %s, size %d)\n", count,
                           history_on() ? "on" : "off", history_size());
    for (int i = 0; i < count && o + 64 < n; i++) {
        struct clip_info ci;
        fill_info(items[i], &ci);
        o += (size_t)ksnprintf(b + o, n - o, "%lu\t%lu bytes\t%s\t%s\t%.60s\n", (unsigned long)ci.id,
                               (unsigned long)ci.len, ci.pinned ? "pinned" : "-", ci.source, ci.preview);
    }
    kmutex_unlock(&lock);
    return (int)(o < n ? o : n - 1);
}

/* ------------------------------------------------------------ /dev/clipboard */

/* Reading gives the text that was current when reading started (offset 0);
 * writing collects the text and puts it on the clipboard when the file is
 * closed, like `echo hello > /dev/clipboard`. */
static struct { char *rd; size_t rd_len; char *wr; size_t wr_len, wr_cap; bool writing; } dev;

static ssize_t dev_read(void *d, void *buf, size_t len, off_t off)
{
    (void)d;
    if (off == 0 || !dev.rd) {
        free(dev.rd);
        dev.rd = clipboard_get(&dev.rd_len, NULL);
        if (!dev.rd) dev.rd_len = 0;
    }
    if ((size_t)off >= dev.rd_len) return 0;
    size_t k = dev.rd_len - (size_t)off < len ? dev.rd_len - (size_t)off : len;
    memcpy(buf, dev.rd + off, k);
    return (ssize_t)k;
}

static ssize_t dev_write(void *d, const void *buf, size_t len, off_t off)
{
    (void)d;
    if (off == 0) dev.wr_len = 0;
    size_t need = (size_t)off + len;
    if (need > CLIP_MAX_TEXT) return -EFBIG;
    if (need > dev.wr_cap) {
        size_t cap = need < 4096 ? 4096 : need * 2;
        char *nb = realloc(dev.wr, cap);
        if (!nb) return -ENOMEM;
        dev.wr = nb;
        dev.wr_cap = cap;
    }
    memcpy(dev.wr + off, buf, len);
    if (need > dev.wr_len) dev.wr_len = need;
    dev.writing = true;
    return (ssize_t)len;
}

static int dev_close(void *d)
{
    (void)d;
    if (dev.writing && dev.wr_len) clipboard_set(dev.wr, dev.wr_len, "/dev/clipboard");
    dev.writing = false;
    dev.wr_len = 0;
    free(dev.rd);
    dev.rd = NULL;
    return 0;
}

static const struct dev_ops clip_ops = { .read = dev_read, .write = dev_write, .close = dev_close };

void clipboard_init(void)
{
    lock_init();
    devfs_register("clipboard", DEV_CHAR, &clip_ops, NULL, 0600);
}
