/*
 * Downloads: the job list - saved in DL_STATE_DIR/jobs.tsv (one line per
 * download), the settings in config.txt, notifications when something is
 * done or fails.
 */
#include "dl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct dl_job *dl_jobs;
struct dl_config dl_cfg = { DL_DEFAULT_DIR, true, 2, 8, true, true, true, true, 0 };
static int next_id = 1;

struct dl_job *dl_job_find(int id)
{
    for (struct dl_job *j = dl_jobs; j; j = j->next) if (j->id == id && !j->removed) return j;
    return NULL;
}

struct dl_job *dl_job_new(int kind)
{
    struct dl_job *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->id = next_id++;
    j->kind = kind;
    j->state = DS_QUEUED;
    j->added = dl_time();
    /* appended: the list shows them in the order they were added */
    struct dl_job **pp = &dl_jobs;
    while (*pp) pp = &(*pp)->next;
    *pp = j;
    return j;
}

/* take a job out of the list and free it (locked; the thread that owns it calls this) */
void dl_job_free(struct dl_job *j)
{
    for (struct dl_job **pp = &dl_jobs; *pp; pp = &(*pp)->next)
        if (*pp == j) { *pp = j->next; break; }
    free(j);
    dl_jobs_save();
}

static void esc(char *o, size_t n, const char *s)
{
    size_t k = 0;
    for (; s && *s && k + 1 < n; s++) o[k++] = (*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s;
    o[k] = 0;
}

void dl_jobs_save(void)
{
    struct dlbuf b = { 0 };
    dlb_str(&b, "#glyphex-downloads 1\n");
    for (struct dl_job *j = dl_jobs; j; j = j->next) {
        if (j->removed) continue;
        char name[220], dir[280], path[540], url[1520], err[180], hex[41] = "";
        esc(name, sizeof(name), j->name); esc(dir, sizeof(dir), j->dir); esc(path, sizeof(path), j->path);
        esc(url, sizeof(url), j->url); esc(err, sizeof(err), j->err);
        if (j->have_hash) for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", j->hash[i]);
        int st = j->state == DS_DONE ? DS_DONE : j->state == DS_ERROR ? DS_ERROR : DS_QUEUED;
        dlb_fmt(&b, "%d\t%d\t%d\t%d\t%d\t%lu\t%lu\t%lld\t%lld\t%s\t", j->id, j->kind, st, j->paused, j->to_books,
                 (unsigned long)j->added, (unsigned long)j->finished, (long long)j->size, (long long)j->done, hex);
        dlb_str(&b, name); dlb_str(&b, "\t");
        dlb_str(&b, dir); dlb_str(&b, "\t");
        dlb_str(&b, path); dlb_str(&b, "\t");
        dlb_str(&b, url); dlb_str(&b, "\t");
        dlb_str(&b, err); dlb_str(&b, "\n");
    }
    dl_mkdirs(DL_STATE_DIR);
    if (dl_write_file(DL_STATE_DIR "/jobs.tsv", b.p, b.len) < 0) dl_log("cannot save the download list");
    dlb_free(&b);
}

static int unhex(const char *h, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(h + 2 * i, "%2x", &v) != 1) return -1;
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void jobs_load(void)
{
    size_t n;
    char *d = dl_read_file(DL_STATE_DIR "/jobs.tsv", &n, 4 << 20);
    if (!d) return;
    int count = 0;
    for (char *line = d, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (line[0] == '#') continue;
        char *f[15];
        int k = 0;
        f[k++] = line;
        for (char *p = line; *p && k < 15; p++) if (*p == '\t') { *p = 0; f[k++] = p + 1; }
        if (k < 15) continue;
        struct dl_job *j = calloc(1, sizeof(*j));
        if (!j) break;
        j->id = atoi(f[0]);
        j->kind = atoi(f[1]);
        j->state = atoi(f[2]);
        j->paused = atoi(f[3]) != 0;
        j->to_books = atoi(f[4]) != 0;
        j->added = (uint32_t)strtoul(f[5], NULL, 10);
        j->finished = (uint32_t)strtoul(f[6], NULL, 10);
        j->size = strtoll(f[7], NULL, 10);
        j->done = strtoll(f[8], NULL, 10);
        if (strlen(f[9]) == 40 && unhex(f[9], j->hash, 20) == 0) j->have_hash = true;
        snprintf(j->name, sizeof(j->name), "%s", f[10]);
        snprintf(j->dir, sizeof(j->dir), "%s", f[11]);
        snprintf(j->path, sizeof(j->path), "%s", f[12]);
        snprintf(j->url, sizeof(j->url), "%s", f[13]);
        snprintf(j->err, sizeof(j->err), "%s", f[14]);
        if (j->state != DS_DONE && j->state != DS_ERROR) j->state = j->paused ? DS_PAUSED : DS_QUEUED;
        if (j->id >= next_id) next_id = j->id + 1;
        struct dl_job **pp = &dl_jobs;
        while (*pp) pp = &(*pp)->next;
        *pp = j;
        count++;
    }
    free(d);
    dl_log("%d downloads in the list", count);
}

void dl_config_save(void)
{
    struct dlbuf b = { 0 };
    dlb_fmt(&b, "dir=%s\nbooks_to_library=%d\nmax_http=%d\nmax_peers=%d\nkeep_awake=%d\ndht=%d\npex=%d\nnotify=%d\nrate_limit_kb=%d\n",
             dl_cfg.dir, dl_cfg.books_to_library, dl_cfg.max_http, dl_cfg.max_peers, dl_cfg.keep_awake, dl_cfg.dht,
             dl_cfg.pex, dl_cfg.notify, dl_cfg.rate_limit_kb);
    dl_mkdirs(DL_STATE_DIR);
    dl_write_file(DL_STATE_DIR "/config.txt", b.p, b.len);
    dlb_free(&b);
}

static void config_load(void)
{
    char *d = dl_read_file(DL_STATE_DIR "/config.txt", NULL, 65536);
    if (!d) return;
    for (char *line = strtok(d, "\n"); line; line = strtok(NULL, "\n")) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "dir") && *v) snprintf(dl_cfg.dir, sizeof(dl_cfg.dir), "%s", v);
        else if (!strcmp(k, "books_to_library")) dl_cfg.books_to_library = atoi(v);
        else if (!strcmp(k, "max_http")) dl_cfg.max_http = atoi(v);
        else if (!strcmp(k, "max_peers")) dl_cfg.max_peers = atoi(v);
        else if (!strcmp(k, "keep_awake")) dl_cfg.keep_awake = atoi(v);
        else if (!strcmp(k, "dht")) dl_cfg.dht = atoi(v);
        else if (!strcmp(k, "pex")) dl_cfg.pex = atoi(v);
        else if (!strcmp(k, "notify")) dl_cfg.notify = atoi(v);
        else if (!strcmp(k, "rate_limit_kb")) dl_cfg.rate_limit_kb = atoi(v);
    }
    free(d);
    if (dl_cfg.max_http < 1) dl_cfg.max_http = 1;
    if (dl_cfg.max_http > 4) dl_cfg.max_http = 4;
    if (dl_cfg.max_peers < 2) dl_cfg.max_peers = 2;
    if (dl_cfg.max_peers > 12) dl_cfg.max_peers = 12;     /* lwIP has 16 TCP connections for everything */
}

/* ------------------------------------------------------------ names */

bool dl_is_book(const char *name)
{
    static const char *ext[] = { "epub", "kepub", "mobi", "azw", "azw3", "pdf", "cbz", "cbr", "cb7", "fb2", "djvu", NULL };
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    for (int i = 0; ext[i]; i++) if (!strcasecmp(dot + 1, ext[i])) return true;
    return false;
}

void dl_sanitize_name(char *s)
{
    for (char *p = s; *p; p++) if (*p == '/' || *p == '\\' || (unsigned char)*p < 32 || *p == ':' || *p == '*' ||
                                   *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') *p = '_';
    while (*s == '.' || *s == ' ') memmove(s, s + 1, strlen(s));
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '.')) s[--n] = 0;
    if (!*s) strcpy(s, "download");
    if (n > 180) {                                       /* keep the extension */
        const char *dot = strrchr(s, '.');
        char ext[16] = "";
        if (dot && strlen(dot) < sizeof(ext)) snprintf(ext, sizeof(ext), "%s", dot);
        s[180 - strlen(ext)] = 0;
        strcat(s, ext);
    }
}

void dl_unique_path(char *path, size_t n)
{
    if (!dl_exists(path)) {
        char part[600];
        snprintf(part, sizeof(part), "%s.part", path);
        if (!dl_exists(part)) return;
    }
    char base[512], ext[32] = "";
    snprintf(base, sizeof(base), "%s", path);
    char *slash = strrchr(base, '/');
    char *dot = strrchr(base, '.');
    if (dot && (!slash || dot > slash) && strlen(dot) < sizeof(ext)) { snprintf(ext, sizeof(ext), "%s", dot); *dot = 0; }
    for (int i = 1; i < 1000; i++) {
        snprintf(path, n, "%s (%d)%s", base, i, ext);
        char part[600];
        snprintf(part, sizeof(part), "%s.part", path);
        if (!dl_exists(path) && !dl_exists(part)) return;
    }
}

/* ------------------------------------------------------------ done / failed */

static void size_text(int64_t n, char *b, size_t bl)
{
    if (n >= 1073741824LL) snprintf(b, bl, "%.1f GB", n / 1073741824.0);
    else if (n >= 1048576) snprintf(b, bl, "%.1f MB", n / 1048576.0);
    else if (n >= 1024) snprintf(b, bl, "%d KB", (int)(n / 1024));
    else snprintf(b, bl, "%d bytes", (int)n);
}

void dl_job_finished(struct dl_job *j)          /* locked */
{
    j->state = DS_DONE;
    j->finished = dl_time();
    j->rate = 0;
    j->err[0] = 0;
    dl_jobs_save();
    dl_log("done: %s (%lld bytes) -> %s", j->name, (long long)j->size, j->path);
    if (j->to_books || !strncmp(j->path, "/home/reader/Books", 18)) dl_library_changed();
    if (dl_cfg.notify) {
        char sz[32], body[400], action[600];
        size_text(j->size, sz, sizeof(sz));
        const char *where = !strncmp(j->path, "/home/reader/Books", 18) ? "in your library" : "in Downloads";
        snprintf(body, sizeof(body), "%s (%s) is %s.", j->name, sz, where);
        snprintf(action, sizeof(action), "app:org.glyphex.files %s", j->path);
        dl_notify("Download complete", body, action);
    }
}

void dl_job_failed(struct dl_job *j, const char *why)     /* locked */
{
    j->state = DS_ERROR;
    j->rate = 0;
    snprintf(j->err, sizeof(j->err), "%s", why);
    dl_jobs_save();
    dl_log("failed: %s: %s", j->name, why);
    if (dl_cfg.notify) {
        char body[400];
        snprintf(body, sizeof(body), "%s: %s", j->name, why);
        dl_notify("Download failed", body, "app:" DL_APP_ID);
    }
}

/* ------------------------------------------------------------ speed limit */

void dl_rate_take(size_t bytes)
{
    static uint32_t window_ms;
    static int64_t used;
    for (;;) {
        int limit = dl_cfg.rate_limit_kb;
        if (limit <= 0) return;
        dl_lock();
        uint32_t now = dl_now_ms();
        if (now - window_ms >= 1000) { window_ms = now; used = 0; }
        bool ok = used < (int64_t)limit * 1024;
        if (ok) used += (int64_t)bytes;
        uint32_t wait = 1000 - (now - window_ms);
        dl_unlock();
        if (ok) return;
        dl_sleep_ms(wait > 1000 ? 100 : wait + 5);
    }
}

/* for the torrent thread, which must not sleep: count what arrived, and ask
 * whether this second's allowance is used up (then it stops reading for a moment) */
static uint32_t acc_window;
static int64_t acc_used;
void dl_rate_account(size_t bytes)
{
    uint32_t now = dl_now_ms();
    if (now - acc_window >= 1000) { acc_window = now; acc_used = 0; }
    acc_used += (int64_t)bytes;
}
bool dl_rate_over(void)
{
    if (dl_cfg.rate_limit_kb <= 0) return false;
    uint32_t now = dl_now_ms();
    if (now - acc_window >= 1000) { acc_window = now; acc_used = 0; }
    return acc_used >= (int64_t)dl_cfg.rate_limit_kb * 1024;
}

/* ------------------------------------------------------------ start */

void dl_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    dl_lock();
    config_load();
    jobs_load();
    dl_unlock();
    dl_bt_start();                 /* reloads the torrents of the list */
    dl_http_start();
}
