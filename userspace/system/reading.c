/*
 * GlyphexOS - reading managers and reading state (see include/glyphex/reading.h).
 */
#define LOG_TAG "reading"
#include <glyphex/reading.h>
#include <glyphex/books.h>
#include <glyphex/config.h>
#include <glyphex/doc.h>
#include <glyphex/packages.h>
#include <glyphex/paths.h>
#include <glyphex/runtime.h>
#include <glyphex/settings.h>
#include <glyphex/time.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define STATE_DIR  GX_DATA_DIR "/glyphex"
#define STATE_FILE STATE_DIR "/reading.tsv"
#define STATE_VER  "#glyphex-reading 1"

static struct reading_state *st;
static int nst, cap;
static bool loaded;
static kmutex_t lock;

/* reading sessions: path -> start time, for the reading-time total */
static struct { char path[320]; uint32_t start; } session[4];

static uint32_t now(void) { return time_wallclock_valid() ? (uint32_t)time_wallclock() : 0; }

static void esc(char *o, size_t n, const char *s)
{
    size_t k = 0;
    for (; *s && k + 1 < n; s++) o[k++] = (*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s;
    o[k] = 0;
}

static void save(void)
{
    vfs_mkdir_p(STATE_DIR, 0755);
    int fd = open(STATE_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { LOGW("cannot write %s", STATE_FILE); return; }
    write(fd, STATE_VER "\n", sizeof(STATE_VER));
    for (int i = 0; i < nst; i++) {
        const struct reading_state *r = &st[i];
        char pos[200], ch[96];
        esc(pos, sizeof(pos), r->position);
        esc(ch, sizeof(ch), r->chapter);
        char line[1100];
        int l = ksnprintf(line, sizeof(line), "%s\t%u\t%u\t%lu\t%lu\t%ld\t%ld\t%s\t%s\t%s\t%s\n", r->path,
                          r->progress, r->status, (unsigned long)r->last_read, (unsigned long)r->seconds,
                          (long)r->page, (long)r->pages, r->reader, r->prefer, pos, ch);
        if (l > 0 && l < (int)sizeof(line)) write(fd, line, (size_t)l);
    }
    close(fd);
    rename(STATE_FILE ".tmp", STATE_FILE);
}

static void load(void)
{
    if (loaded) return;
    loaded = true;
    char *data = malloc(4 * 1024 * 1024);
    if (!data) return;
    ssize_t n = vfs_read_file(STATE_FILE, data, 4 * 1024 * 1024 - 1);
    data[n > 0 ? n : 0] = 0;
    if (n <= 0 || strncmp(data, STATE_VER, strlen(STATE_VER))) { free(data); return; }
    for (char *line = strchr(data, '\n'), *next; line && *++line; line = next) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        char *f[11];
        int k = 0;
        f[k++] = line;
        for (char *p = line; *p && k < 11; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
        if (k < 11) { if (!next) break; continue; }
        if (nst == cap) {
            int nc = cap ? cap * 2 : 64;
            struct reading_state *ns = realloc(st, sizeof(*ns) * (size_t)nc);
            if (!ns) break;
            st = ns; cap = nc;
        }
        struct reading_state *r = &st[nst++];
        memset(r, 0, sizeof(*r));
        doc_set(r->path, sizeof(r->path), f[0]);
        r->progress = (uint16_t)atoi(f[1]);
        r->status = (uint8_t)atoi(f[2]);
        r->last_read = (uint32_t)strtoul(f[3], NULL, 10);
        r->seconds = (uint32_t)strtoul(f[4], NULL, 10);
        r->page = (int32_t)atol(f[5]);
        r->pages = (int32_t)atol(f[6]);
        doc_set(r->reader, sizeof(r->reader), f[7]);
        doc_set(r->prefer, sizeof(r->prefer), f[8]);
        doc_set(r->position, sizeof(r->position), f[9]);
        doc_set(r->chapter, sizeof(r->chapter), f[10]);
        if (!next) break;
    }
    free(data);
    LOGI("reading state of %d books loaded", nst);
}

void reading_init(void) { kmutex_lock(&lock); load(); kmutex_unlock(&lock); }

static struct reading_state *find(const char *path, bool create)
{
    for (int i = 0; i < nst; i++) if (!strcmp(st[i].path, path)) return &st[i];
    if (!create) return NULL;
    if (nst == cap) {
        int nc = cap ? cap * 2 : 64;
        struct reading_state *ns = realloc(st, sizeof(*ns) * (size_t)nc);
        if (!ns) return NULL;
        st = ns; cap = nc;
    }
    struct reading_state *r = &st[nst++];
    memset(r, 0, sizeof(*r));
    doc_set(r->path, sizeof(r->path), path);
    return r;
}

const struct reading_state *reading_state(const char *path)
{
    kmutex_lock(&lock);
    load();
    const struct reading_state *r = find(path, false);
    kmutex_unlock(&lock);
    return r;
}

void reading_update(const char *path, const char *reader, int progress, const char *position, const char *chapter,
                    int page, int pages, bool finished)
{
    kmutex_lock(&lock);
    load();
    struct reading_state *r = find(path, true);
    if (r) {
        if (reader && *reader) doc_set(r->reader, sizeof(r->reader), reader);
        if (progress >= 0) r->progress = (uint16_t)(progress > 10000 ? 10000 : progress);
        if (position) doc_set(r->position, sizeof(r->position), position);
        if (chapter) doc_set(r->chapter, sizeof(r->chapter), chapter);
        if (page > 0) r->page = page;
        if (pages > 0) r->pages = pages;
        r->status = finished ? RS_FINISHED : (r->status == RS_FINISHED && progress >= 0 && progress < 9900) ? RS_READING
                  : r->status == RS_NEW ? RS_READING : r->status;
        if (finished) r->progress = 10000;
        uint32_t t = now();
        if (t) r->last_read = t;
        save();
    }
    kmutex_unlock(&lock);
}

void reading_set_status(const char *path, enum reading_status s)
{
    kmutex_lock(&lock);
    load();
    struct reading_state *r = find(path, true);
    if (r) {
        r->status = (uint8_t)s;
        if (s == RS_FINISHED) r->progress = 10000;
        if (s == RS_NEW) { r->progress = 0; r->position[0] = 0; r->chapter[0] = 0; r->page = 0; }
        save();
    }
    kmutex_unlock(&lock);
}

void reading_forget(const char *path)
{
    kmutex_lock(&lock);
    load();
    for (int i = 0; i < nst; i++)
        if (!strcmp(st[i].path, path)) { st[i] = st[--nst]; save(); break; }
    kmutex_unlock(&lock);
}

void reading_set_preferred(const char *path, const char *id)
{
    kmutex_lock(&lock);
    load();
    struct reading_state *r = find(path, true);
    if (r) { doc_set(r->prefer, sizeof(r->prefer), id ? id : ""); save(); }
    kmutex_unlock(&lock);
}

/* ------------------------------------------------------------ choosing a reading manager */

static const struct package *usable(const char *id, const char *format)
{
    if (!id || !*id || !strcmp(id, "auto")) return NULL;
    const struct package *p = packages_find(id);
    return p && packages_reader_supports(p, format) ? p : NULL;
}

const char *reading_resolve(const char *path, const char *requested, char *err, size_t errlen)
{
    const char *fmt = doc_format_of(path);
    if (!fmt) { ksnprintf(err, errlen, "GlyphexOS cannot open this type of file"); return NULL; }
    const struct package *p = NULL;
    if (requested && *requested) {
        p = usable(requested, fmt);
        if (!p) {
            ksnprintf(err, errlen, "%s cannot open %s files", requested, doc_format_label(fmt));
            return NULL;
        }
        return p->id;
    }
    const struct reading_state *r = reading_state(path);
    if (r && (p = usable(r->prefer, fmt))) return p->id;
    char key[48];
    ksnprintf(key, sizeof(key), "reading.manager.%s", fmt);
    if ((p = usable(config_get(key, "auto"), fmt))) return p->id;
    if ((p = usable(config_get("reading.manager", READING_BUNDLED), fmt))) return p->id;
    if ((p = usable(READING_BUNDLED, fmt))) return p->id;
    for (int i = 0; i < packages_count(); i++)
        if (packages_reader_supports(packages_at(i), fmt)) return packages_at(i)->id;
    ksnprintf(err, errlen, "No reading manager installed can open %s files. Install one in /home/reader/Readers.",
              doc_format_label(fmt));
    return NULL;
}

int reading_open(const char *path, const char *requested, char *err, size_t errlen)
{
    const char *id = reading_resolve(path, requested, err, errlen);
    if (!id) return -1;
    char rid[64];
    doc_set(rid, sizeof(rid), id);
    LOGI("opening %s with %s", path, rid);
    if (runtime_launch(rid, path, err, errlen) < 0) return -1;
    kmutex_lock(&lock);
    unsigned slot = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(session); i++) if (!session[i].path[0]) { slot = i; break; }
    doc_set(session[slot].path, sizeof(session[slot].path), path);
    session[slot].start = now();
    kmutex_unlock(&lock);
    return 0;
}

void reading_session_end(const char *path)
{
    kmutex_lock(&lock);
    load();
    for (unsigned i = 0; i < ARRAY_SIZE(session); i++) {
        if (strcmp(session[i].path, path)) continue;
        uint32_t t = now();
        struct reading_state *r = find(path, false);
        if (r && t && session[i].start && t > session[i].start && t - session[i].start < 24 * 3600) {
            r->seconds += t - session[i].start;
            save();
        }
        session[i].path[0] = 0;
    }
    kmutex_unlock(&lock);
}

/* ------------------------------------------------------------ settings */

int reading_manager_options(const char *format, struct setting_option *out, int max)
{
    static char labels[24][80];
    int n = 0, nl = 0;
    if (format && n < max) {
        const char *def = config_get("reading.manager", READING_BUNDLED);
        const struct package *dp = usable(def, format);
        if (!dp) dp = usable(READING_BUNDLED, format);
        if (dp) ksnprintf(labels[nl], sizeof(labels[nl]), "Automatic (%s)", dp->name);
        else ksnprintf(labels[nl], sizeof(labels[nl]), "Automatic");
        out[n++] = (struct setting_option){ "auto", labels[nl++], NULL, NULL };
    }
    for (int i = 0; i < packages_count() && n < max && nl < 24; i++) {
        const struct package *p = packages_at(i);
        if (p->type != PKG_READER || !p->valid) continue;
        if (format && !packages_reader_supports(p, format)) continue;
        ksnprintf(labels[nl], sizeof(labels[nl]), "%s %s", p->name, p->version);
        out[n++] = (struct setting_option){ p->id, labels[nl], NULL, p->formats };
        nl++;
    }
    return n;
}
