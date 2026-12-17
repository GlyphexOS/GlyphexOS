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
#include <glyphex/timezone.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

#define STATE_DIR  GX_DATA_DIR "/glyphex"
#define STATE_FILE STATE_DIR "/reading.tsv"
#define STATE_VER  "#glyphex-reading 1"

static struct reading_state *st;
static int nst, cap;
static bool loaded;
static kmutex_t lock;

/* reading sessions: path -> start time (still used when no page was turned) */
static struct { char path[320]; uint32_t start; } session[4];

/* ------------------------------------------------------------ the reading journal
 *
 * ~/.local/share/glyphex/reading-log.tsv, one line per reading session (for the
 * reading calendar and statistics):
 *   S <start> <end> <active seconds> <pages turned> <progress before> <progress after> <path>
 *   T <start> <end> <seconds> <pages> <words> <seconds on the words> <before> <after> <path>
 *                                           a session the reading manager measured itself (0.13)
 *   F <time> <path>                         a book was finished
 * Times are UTC seconds, progress 0..10000. Active time counts the gaps between
 * page turns (each at most JR_GAP_MAX: a book left open does not count for hours)
 * and stops while the device sleeps; a session is split at local midnight.
 */
#define JOURNAL_FILE STATE_DIR "/reading-log.tsv"
#define JR_GAP_MAX   300
#define JR_MIN       10          /* shorter sessions are not logged */

static struct {
    char     path[320];
    uint32_t start, last, active;
    int      pages, last_page, prog0, prog1;
    bool     on, paused;
    bool     measured;               /* the reading manager reports what was really read */
    int      words;
    uint32_t word_seconds;
} jr;

static uint32_t now(void) { return time_wallclock_valid() ? (uint32_t)time_wallclock() : 0; }

static int local_day(uint32_t t) { return (int)(tz_local((int64_t)t) / 86400); }

static void journal_append(const char *line, int len)
{
    vfs_mkdir_p(STATE_DIR, 0755);
    if (vfs_write_file(JOURNAL_FILE, line, (size_t)len, true) < 0) LOGW("cannot write %s", JOURNAL_FILE);
}

static struct reading_state *find(const char *path, bool create);
static void load(void);

/* write the running session (if long enough) and start counting afresh */
static void jr_flush(uint32_t t)
{
    if (!jr.on) return;
    if (jr.active >= JR_MIN) {
        char line[512];
        int l = jr.measured
            ? ksnprintf(line, sizeof(line), "T\t%lu\t%lu\t%lu\t%d\t%d\t%lu\t%d\t%d\t%s\n", (unsigned long)jr.start,
                        (unsigned long)(t ? t : jr.last), (unsigned long)jr.active, jr.pages, jr.words,
                        (unsigned long)jr.word_seconds, jr.prog0, jr.prog1, jr.path)
            : ksnprintf(line, sizeof(line), "S\t%lu\t%lu\t%lu\t%d\t%d\t%d\t%s\n", (unsigned long)jr.start,
                        (unsigned long)(t ? t : jr.last), (unsigned long)jr.active, jr.pages, jr.prog0, jr.prog1, jr.path);
        if (l > 0 && l < (int)sizeof(line)) journal_append(line, l);
        struct reading_state *r = find(jr.path, false);
        if (r) r->seconds += jr.active;
    }
    jr.start = jr.last = t;
    jr.active = 0;
    jr.pages = 0;
    jr.words = 0;
    jr.word_seconds = 0;
    jr.prog0 = jr.prog1;
}

static void jr_begin(const char *path, uint32_t t, int progress)
{
    if (jr.on && strcmp(jr.path, path)) jr_flush(t);
    if (!jr.on || strcmp(jr.path, path)) {
        memset(&jr, 0, sizeof(jr));
        doc_set(jr.path, sizeof(jr.path), path);
        jr.on = true;
        jr.start = jr.last = t;
        jr.prog0 = jr.prog1 = progress;
        jr.last_page = -1;
    }
}

/* a sign of life from the reading manager (page turn, position saved) */
static void jr_tick(const char *path, uint32_t t, int progress, int page)
{
    if (!t) return;
    if (!jr.on || strcmp(jr.path, path)) jr_begin(path, t, progress >= 0 ? progress : 0);
    if (jr.paused) { jr.paused = false; jr.start = jr.last = t; }
    if (local_day(t) != local_day(jr.start)) jr_flush(t);       /* past midnight: a new day's session */
    if (progress >= 0) jr.prog1 = progress;
    if (jr.measured) { jr.last = t; return; }                    /* reading_measured() does the counting */
    uint32_t gap = t > jr.last ? t - jr.last : 0;
    int turned = page > 0 && jr.last_page > 0 ? page - jr.last_page : 0;
    /* leafing through (more than a page a second) and jumps are not reading */
    if (turned > 1 && gap < (uint32_t)turned) gap = 0;
    jr.active += gap > JR_GAP_MAX ? JR_GAP_MAX : gap;
    jr.last = t;
    if (gap && page > 0 && page != jr.last_page) {
        /* saves are debounced (several quick turns arrive as one); jumps (contents, links) count little */
        int d = page - jr.last_page;
        if (jr.last_page > 0 && d > 0) jr.pages += d > 5 ? 1 : d;
    }
    if (page > 0) jr.last_page = page;
}

void reading_measured(const char *path, const struct reading_measure *m)
{
    kmutex_lock(&lock);
    load();
    uint32_t t = now();
    struct reading_state *r = find(path, true);
    if (r && m->words_total > 0) { r->words = m->words_total; r->words_left = m->words_left; }
    if (t) {
        if (!jr.on || strcmp(jr.path, path)) jr_begin(path, t, r ? r->progress : 0);
        if (!jr.measured) { jr.measured = true; jr.active = 0; jr.pages = 0; }   /* what the gaps said is not needed */
        if (jr.paused) { jr.paused = false; jr.start = t; }
        if (local_day(t) != local_day(jr.start)) jr_flush(t);
        jr.active += m->seconds;
        jr.pages += m->pages;
        jr.words += m->words;
        jr.word_seconds += m->word_seconds;
        jr.last = t;
    }
    kmutex_unlock(&lock);
}

static void journal_finished(const char *path, uint32_t t)
{
    if (!t) return;
    char line[400];
    int l = ksnprintf(line, sizeof(line), "F\t%lu\t%s\n", (unsigned long)t, path);
    if (l > 0 && l < (int)sizeof(line)) journal_append(line, l);
}

/* the device goes to sleep: the time asleep is not reading */
void reading_pause(void)
{
    kmutex_lock(&lock);
    if (jr.on && !jr.paused) {
        uint32_t t = now();
        if (!jr.measured && t > jr.last) jr.active += (t - jr.last) > JR_GAP_MAX ? JR_GAP_MAX : (t - jr.last);
        jr_flush(t);
        jr.paused = true;
    }
    kmutex_unlock(&lock);
}

/* awake again: count from now (the book is still open) */
void reading_resume(void)
{
    kmutex_lock(&lock);
    if (jr.on && jr.paused) { uint32_t t = now(); jr.paused = false; jr.start = jr.last = t; }
    kmutex_unlock(&lock);
}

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
        int l = ksnprintf(line, sizeof(line), "%s\t%u\t%u\t%lu\t%lu\t%ld\t%ld\t%s\t%s\t%s\t%s\t%ld\t%ld\n", r->path,
                          r->progress, r->status, (unsigned long)r->last_read, (unsigned long)r->seconds,
                          (long)r->page, (long)r->pages, r->reader, r->prefer, pos, ch, (long)r->words, (long)r->words_left);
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
        char *f[13] = { 0 };
        int k = 0;
        f[k++] = line;
        for (char *p = line; *p && k < 13; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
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
        if (k >= 13) { r->words = (int32_t)atol(f[11]); r->words_left = (int32_t)atol(f[12]); }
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
        uint32_t tt = now();
        jr_tick(path, tt, finished ? 10000 : progress, page);
        if (finished && r->status != RS_FINISHED) journal_finished(path, tt);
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
        if (s == RS_FINISHED && r->status != RS_FINISHED) journal_finished(path, now());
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
    load();
    const struct reading_state *rs = find(path, false);
    if (session[slot].start) jr_begin(path, session[slot].start, rs ? rs->progress : 0);
    kmutex_unlock(&lock);
    return 0;
}

void reading_session_end(const char *path)
{
    kmutex_lock(&lock);
    load();
    uint32_t t = now();
    if (jr.on && !strcmp(jr.path, path)) {
        /* the last page was read too (up to a minute of it) */
        if (!jr.measured && !jr.paused && t > jr.last) jr.active += (t - jr.last) > 60 ? 60 : (t - jr.last);
        LOGI("session with %s: %lu s active, %d pages", path, (unsigned long)jr.active, jr.pages);
        jr_flush(t);
        jr.on = false;
        save();
    }
    for (unsigned i = 0; i < ARRAY_SIZE(session); i++)
        if (!strcmp(session[i].path, path)) session[i].path[0] = 0;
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

/* ------------------------------------------------------------ reading the journal */

int reading_journal(uint32_t since, reading_journal_fn fn, void *ctx)
{
    struct stat sb;
    if (stat(JOURNAL_FILE, &sb) < 0 || sb.st_size <= 0) return 0;
    if (sb.st_size > 16 * 1024 * 1024) { LOGW("reading log too large (%ld bytes)", (long)sb.st_size); return -1; }
    char *data = malloc((size_t)sb.st_size + 1);
    if (!data) return -1;
    ssize_t n = vfs_read_file(JOURNAL_FILE, data, (size_t)sb.st_size);
    data[n > 0 ? n : 0] = 0;
    int count = 0;
    for (char *line = data, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *f[10];
        int k = 0, want = *line == 'T' ? 10 : 8;
        f[k++] = line;
        for (char *p = line; *p && k < want; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
        struct reading_journal_entry e = { 0 };
        if (f[0][0] == 'S' && k == 8) {
            e.finished = false;
            e.start = (uint32_t)strtoul(f[1], NULL, 10); e.end = (uint32_t)strtoul(f[2], NULL, 10);
            e.seconds = (uint32_t)strtoul(f[3], NULL, 10); e.pages = atoi(f[4]);
            e.progress_from = atoi(f[5]); e.progress_to = atoi(f[6]); e.path = f[7];
        } else if (f[0][0] == 'T' && k == 10) {
            e.measured = true;
            e.start = (uint32_t)strtoul(f[1], NULL, 10); e.end = (uint32_t)strtoul(f[2], NULL, 10);
            e.seconds = (uint32_t)strtoul(f[3], NULL, 10); e.pages = atoi(f[4]);
            e.words = atoi(f[5]); e.word_seconds = (uint32_t)strtoul(f[6], NULL, 10);
            e.progress_from = atoi(f[7]); e.progress_to = atoi(f[8]); e.path = f[9];
        } else if (f[0][0] == 'F' && k == 3) {
            e.finished = true;
            e.start = e.end = (uint32_t)strtoul(f[1], NULL, 10); e.path = f[2];
        } else continue;
        if (e.end < since) continue;
        fn(&e, ctx);
        count++;
    }
    free(data);
    return count;
}

/* Drop journal entries that ended before 'before' (UTC seconds; UINT32_MAX:
 * all of them). The file is rewritten next to the old one and renamed over
 * it, so a power cut leaves either the old or the new journal. Returns the
 * number of entries dropped, <0 on errors (Settings > Storage). */
int reading_journal_prune(uint32_t before)
{
    struct stat sb;
    kmutex_lock(&lock);
    if (stat(JOURNAL_FILE, &sb) < 0 || sb.st_size <= 0) { kmutex_unlock(&lock); return 0; }
    if (before == 0xFFFFFFFFu) {
        int r = vfs_unlink(JOURNAL_FILE);
        kmutex_unlock(&lock);
        LOGI("reading journal deleted");
        return r < 0 ? r : 1;
    }
    if (sb.st_size > 16 * 1024 * 1024) { kmutex_unlock(&lock); return -1; }
    char *data = malloc((size_t)sb.st_size + 1), *out = malloc((size_t)sb.st_size + 1);
    if (!data || !out) { free(data); free(out); kmutex_unlock(&lock); return -1; }
    ssize_t n = vfs_read_file(JOURNAL_FILE, data, (size_t)sb.st_size);
    data[n > 0 ? n : 0] = 0;
    size_t o = 0;
    int dropped = 0;
    for (char *line = data, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) : strlen(line);
        if (next) next++;
        uint32_t t = 0;
        if ((line[0] == 'S' || line[0] == 'T' || line[0] == 'F') && line[1] == '\t') {
            const char *f = line + 2;
            if (line[0] != 'F') { f = strchr(f, '\t'); f = f ? f + 1 : line + 2; }   /* S: the end time */
            t = (uint32_t)strtoul(f, NULL, 10);
        }
        if (t && t < before) { dropped++; continue; }
        memcpy(out + o, line, len);
        o += len;
        out[o++] = '\n';
    }
    int r = 0;
    if (dropped) {
        char tmp[sizeof(JOURNAL_FILE) + 8];
        ksnprintf(tmp, sizeof(tmp), "%s.new", JOURNAL_FILE);
        r = vfs_write_file(tmp, out, o, false);
        if (r >= 0) r = vfs_rename(tmp, JOURNAL_FILE);
        if (r < 0) LOGW("could not rewrite the reading journal (%d)", r);
    }
    free(data);
    free(out);
    kmutex_unlock(&lock);
    return r < 0 ? r : dropped;
}

