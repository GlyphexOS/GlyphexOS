/*
 * gxsim: the system HTTP(S) client and the updater, for packages on a PC.
 * Downloads go through the host's curl (file:// works too, so the App Store
 * can be tested against a local folder: GXSIM_STORE_URL=file:///path/).
 */
#include <glyphex/https.h>
#include <glyphex/update.h>
#include <glyphex/runtime.h>
#include <glyphex/kernel.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

struct job { int id, state, status; char url[2048], file[400], sha[65], err[160]; char *body; size_t blen; int64_t done, total; struct job *next;
             char method[16], hfile[64], bfile[64], *answer; int api; };
static struct job *jobs;
static int next_id = 1;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
extern const char *sim_map_path(const char *p, char *buf, size_t n);   /* device path -> sysroot */

bool https_online(void) { return true; }

static int sha_file(const char *host_path, char out[65])
{
    char cmd[900];
    snprintf(cmd, sizeof(cmd), "sha256sum '%s' 2>/dev/null", host_path);
    FILE *f = popen(cmd, "r");
    if (!f) return -1;
    int ok = fscanf(f, "%64s", out) == 1;
    pclose(f);
    return ok ? 0 : -1;
}

int https_sha256_file(const char *path, char out[65]) { char hp[600]; return sha_file(sim_map_path(path, hp, sizeof(hp)), out); }

static void *run(void *arg)
{
    struct job *j = arg;
    char tmp[] = "/tmp/gxsim-netXXXXXX";
    int fd = mkstemp(tmp);
    if (fd >= 0) close(fd);
    char cmd[3600];
    if (j->api)
        snprintf(cmd, sizeof(cmd), "curl -g -sS%s --max-time 60 -A 'GlyphexOS/sim' -D '%s.h' -X %s %s%s%s %s%s%s -o '%s' -w '%%{http_code}' '%s' 2>/dev/null",
                 !strcmp(j->method, "GET") ? "L" : "", tmp, j->method, j->hfile[0] ? "-H @'" : "", j->hfile, j->hfile[0] ? "'" : "",
                 j->bfile[0] ? "--data-binary @'" : "", j->bfile, j->bfile[0] ? "'" : "", tmp, j->url);
    else
    snprintf(cmd, sizeof(cmd), "curl -g -sSL --max-time 120 -A 'GlyphexOS/sim' %s%s%s -o '%s' -w '%%{http_code}' '%s' 2>/dev/null",
             j->hfile[0] ? "-H @'" : "", j->hfile, j->hfile[0] ? "'" : "", tmp, j->url);
    FILE *p = popen(cmd, "r");
    int code = 0;
    if (p) { if (fscanf(p, "%d", &code) != 1) code = 0; pclose(p); }
    if (!strncmp(j->url, "file://", 7) && code == 0) { struct stat st; if (stat(tmp, &st) == 0 && st.st_size > 0) code = 200; }
    char hn[80];
    snprintf(hn, sizeof(hn), "%s.h", tmp);
    FILE *hf = fopen(hn, "rb");
    if (hf) { char *a = calloc(1, 4096); if (a && fread(a, 1, 4095, hf) > 0) j->answer = a; fclose(hf); unlink(hn); }
    struct stat st;
    int64_t size = stat(tmp, &st) == 0 ? st.st_size : 0;
    pthread_mutex_lock(&mx);
    j->status = code;
    j->done = j->total = size;
    if (j->hfile[0]) unlink(j->hfile);
    if (j->bfile[0]) unlink(j->bfile);
    if (j->api && code == 0) { snprintf(j->err, sizeof(j->err), "no answer"); j->state = HJ_FAILED; }
    else if (!j->api && (code < 200 || code >= 300)) { snprintf(j->err, sizeof(j->err), "answered %d", code); j->state = HJ_FAILED; }
    else {
        char got[65];
        if (j->sha[0] && (sha_file(tmp, got) < 0 || strcasecmp(got, j->sha))) {
            snprintf(j->err, sizeof(j->err), "the download is damaged (checksum does not match)");
            j->state = HJ_FAILED;
        } else if (j->file[0]) {
            char hp[600], c2[1400];
            sim_map_path(j->file, hp, sizeof(hp));
            snprintf(c2, sizeof(c2), "mkdir -p \"$(dirname '%s')\" && cp '%s' '%s'", hp, tmp, hp);
            j->state = system(c2) == 0 ? HJ_DONE : HJ_FAILED;
            if (j->state == HJ_FAILED) snprintf(j->err, sizeof(j->err), "cannot write %s", j->file);
        } else {
            FILE *f = fopen(tmp, "rb");
            j->body = malloc((size_t)size + 1);
            if (f && j->body) { j->blen = fread(j->body, 1, (size_t)size, f); j->body[j->blen] = 0; }
            if (f) fclose(f);
            j->state = HJ_DONE;
        }
    }
    pthread_mutex_unlock(&mx);
    unlink(tmp);
    struct gx_event ev = { .type = GXE_ASYNC, .id = (uint32_t)j->id };
    snprintf(ev.key, sizeof(ev.key), "net");
    session_broadcast(&ev);
    return NULL;
}

static void header_file(struct job *j, const char *headers, const char *content_type)
{
    char h[] = "/tmp/gxsim-hXXXXXX";
    int fd = mkstemp(h);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (headers) for (const char *p = headers; *p; p++) if (*p != '\r') fputc(*p, f);
    if (content_type) fprintf(f, "Content-Type: %s\n", content_type);
    fclose(f);
    snprintf(j->hfile, sizeof(j->hfile), "%s", h);
}
void https_job_headers(int id, char *buf, size_t n)
{
    buf[0] = 0;
    pthread_mutex_lock(&mx);
    for (struct job *j = jobs; j; j = j->next) if (j->id == id && j->answer) snprintf(buf, n, "%s", j->answer);
    pthread_mutex_unlock(&mx);
}

int https_job_start(const char *url, const char *to_file, const char *sha256, size_t max_body, const char *headers)
{
    (void)max_body;
    struct job *j = calloc(1, sizeof(*j));
    if (headers && *headers) header_file(j, headers, NULL);
    snprintf(j->url, sizeof(j->url), "%s", url);
    if (to_file) snprintf(j->file, sizeof(j->file), "%s", to_file);
    if (sha256) snprintf(j->sha, sizeof(j->sha), "%s", sha256);
    pthread_mutex_lock(&mx);
    j->id = next_id++;
    j->next = jobs; jobs = j;
    pthread_mutex_unlock(&mx);
    pthread_t t;
    pthread_create(&t, NULL, run, j);
    pthread_detach(t);
    return j->id;
}

int https_job_request(const char *url, const char *method, const char *headers, const char *body, size_t body_len,
                      const char *content_type, size_t max_body)
{
    (void)max_body;
    struct job *j = calloc(1, sizeof(*j));
    snprintf(j->url, sizeof(j->url), "%s", url);
    snprintf(j->method, sizeof(j->method), "%s", method ? method : "GET");
    j->api = 1;
    header_file(j, headers, content_type);
    if (body && body_len) {
        char b[] = "/tmp/gxsim-bXXXXXX";
        int bfd = mkstemp(b);
        if (bfd >= 0) { if (write(bfd, body, body_len) < 0) {} close(bfd); snprintf(j->bfile, sizeof(j->bfile), "%s", b); }
    }
    pthread_mutex_lock(&mx);
    j->id = next_id++;
    j->next = jobs; jobs = j;
    pthread_mutex_unlock(&mx);
    pthread_t t;
    pthread_create(&t, NULL, run, j);
    pthread_detach(t);
    return j->id;
}

bool https_job_status(int id, int *state, int64_t *done, int64_t *total, int *status, char *err, size_t errlen,
                      char **body, size_t *blen)
{
    pthread_mutex_lock(&mx);
    struct job *j = jobs;
    while (j && j->id != id) j = j->next;
    if (j) {
        *state = j->state; *done = j->done; *total = j->total; *status = j->status;
        snprintf(err, errlen, "%s", j->err);
        *body = NULL;
        if (j->body) { *body = malloc(j->blen + 1); memcpy(*body, j->body, j->blen + 1); *blen = j->blen; }
    }
    pthread_mutex_unlock(&mx);
    return j != NULL;
}
void https_job_cancel(int id) { (void)id; }
void https_job_forget(int id) { (void)id; }

/* the updater: "up to date" unless GXSIM_UPDATE=<version> */
static struct update_info ui_state = { .state = UPD_IDLE };
int version_compare(const char *a, const char *b)
{
    while (*a || *b) {
        while (*a && (*a < '0' || *a > '9')) a++;
        while (*b && (*b < '0' || *b > '9')) b++;
        if (!*a || !*b) return *a ? 1 : *b ? -1 : 0;
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}
const char *update_state_name(enum update_state s)
{
    static const char *const n[] = { "idle", "checking", "up_to_date", "available", "downloading", "ready", "installing", "failed" };
    return n[s];
}
void update_get(struct update_info *o) { *o = ui_state; snprintf(o->current, sizeof(o->current), "%s", GLYPHEX_VERSION); }
int update_check(bool by_user)
{
    (void)by_user;
    const char *v = getenv("GXSIM_UPDATE");
    if (v) { ui_state.state = UPD_AVAILABLE; snprintf(ui_state.latest, sizeof(ui_state.latest), "%s", v);
             snprintf(ui_state.notes, sizeof(ui_state.notes), "Simulated release notes for %s.", v); ui_state.size = 4 << 20; }
    else ui_state.state = UPD_UP_TO_DATE;
    return 0;
}
int update_download(void) { ui_state.state = UPD_READY; return 0; }
int update_request_install(char *err, size_t n) { snprintf(err, n, "installing is not simulated"); return -1; }

/* "What's new" and notices: GXSIM_WHATSNEW="0.7.0 0.8.0" shows the screen,
 * GXSIM_NOTICE="urgent|Title|Body" one waiting notice. */
static bool whats_new_done, notice_acked;
bool update_whats_new(char *from, size_t fn, char *to, size_t tn)
{
    const char *w = getenv("GXSIM_WHATSNEW");
    if (!w || whats_new_done) return false;
    char a[24] = "", b[24] = "";
    if (sscanf(w, "%23s %23s", a, b) != 2) return false;
    snprintf(from, fn, "%s", a);
    snprintf(to, tn, "%s", b);
    return true;
}
void update_whats_new_done(void) { whats_new_done = true; }
int update_notices(struct update_notice *out, int max)
{
    const char *n = getenv("GXSIM_NOTICE");
    if (!n || notice_acked || max < 1) return 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->id, sizeof(out->id), "sim-notice");
    sscanf(n, "%11[^|]|%95[^|]|%599[^\n]", out->level, out->title, out->body);
    return 1;
}
void update_notice_ack(const char *id) { (void)id; notice_acked = true; }
int update_status_text(char *b, size_t n) { return snprintf(b, n, "GlyphexOS %s is up to date. Last checked: 5 min ago. Next check in 55 min.", GLYPHEX_VERSION); }
int update_request_check(void) { return update_check(true); }
int update_request_download(void) { return update_download(); }
bool update_install_requested(void) { return false; }
void update_install_now(void) {}
void update_screen_run(void) {}       /* the C screen: previewed with gxsim --update */
