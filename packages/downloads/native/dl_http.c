/*
 * Downloads: HTTP(S) downloads. Up to dl_cfg.max_http at the same time, each
 * in a worker thread: redirects, chunked bodies, the file name from
 * Content-Disposition or the URL, writing to "<name>.part" and renaming when
 * complete, resuming with Range after a pause, an error or a restart, three
 * attempts on network errors. dl_http_get() is a small GET into memory for
 * the torrent trackers.
 */
#define _GNU_SOURCE 1               /* strcasestr */
#include "dl.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define WORKERS 4

int dl_url_parse(const char *url, char *host, size_t hl, int *port, bool *tls, const char **path)
{
    const char *p;
    if (!strncasecmp(url, "https://", 8)) { *tls = true; *port = 443; p = url + 8; }
    else if (!strncasecmp(url, "http://", 7)) { *tls = false; *port = 80; p = url + 7; }
    else return -1;
    const char *end = p + strcspn(p, "/?#");
    const char *at = memchr(p, '@', (size_t)(end - p));       /* user:pass@ is dropped */
    if (at) p = at + 1;
    const char *colon = NULL;
    for (const char *q = p; q < end; q++) if (*q == ':') colon = q;
    size_t n = (size_t)((colon ? colon : end) - p);
    if (n == 0 || n >= hl) return -1;
    memcpy(host, p, n);
    host[n] = 0;
    if (colon) *port = atoi(colon + 1);
    *path = *end ? end : "/";
    return 0;
}

/* ------------------------------------------------------------ a response reader */

struct rd { struct dl_conn *c; char b[16384]; int pos, len; };

static int rd_fill(struct rd *r)
{
    if (r->pos < r->len) return r->len - r->pos;
    r->pos = 0;
    r->len = dl_conn_read(r->c, r->b, sizeof(r->b));
    if (r->len < 0) { r->len = 0; return -1; }
    return r->len;
}

static int rd_line(struct rd *r, char *out, size_t n)
{
    size_t k = 0;
    for (;;) {
        if (rd_fill(r) <= 0) return k ? (int)k : -1;
        char ch = r->b[r->pos++];
        if (ch == '\n') break;
        if (ch != '\r' && k + 1 < n) out[k++] = ch;
    }
    out[k] = 0;
    return (int)k;
}

struct resp {
    int status;
    int64_t length;          /* -1 unknown */
    bool chunked, close;
    char location[1500];
    char disposition[300];
    char ctype[100];
    char etag[96];
    int64_t range_start;     /* from Content-Range, -1 none */
    int64_t range_total;
};

static int read_head(struct rd *r, struct resp *rs)
{
    char line[2048];
    memset(rs, 0, sizeof(*rs));
    rs->length = -1;
    rs->range_start = rs->range_total = -1;
    if (rd_line(r, line, sizeof(line)) < 0) return -1;
    if (strncmp(line, "HTTP/", 5)) return -1;
    const char *sp = strchr(line, ' ');
    rs->status = sp ? atoi(sp + 1) : 0;
    if (!strncmp(line, "HTTP/1.0", 8)) rs->close = true;
    for (;;) {
        int n = rd_line(r, line, sizeof(line));
        if (n < 0) return -1;
        if (n == 0) break;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (!strcasecmp(line, "content-length")) rs->length = strtoll(v, NULL, 10);
        else if (!strcasecmp(line, "transfer-encoding") && strcasestr(v, "chunked")) rs->chunked = true;
        else if (!strcasecmp(line, "connection") && strcasestr(v, "close")) rs->close = true;
        else if (!strcasecmp(line, "location")) snprintf(rs->location, sizeof(rs->location), "%s", v);
        else if (!strcasecmp(line, "content-disposition")) snprintf(rs->disposition, sizeof(rs->disposition), "%s", v);
        else if (!strcasecmp(line, "content-type")) snprintf(rs->ctype, sizeof(rs->ctype), "%s", v);
        else if (!strcasecmp(line, "etag")) snprintf(rs->etag, sizeof(rs->etag), "%s", v);
        else if (!strcasecmp(line, "content-range")) {
            long long a = -1, b2 = -1, t = -1;
            if (sscanf(v, "bytes %lld-%lld/%lld", &a, &b2, &t) >= 2) { rs->range_start = a; rs->range_total = t; }
        }
    }
    return 0;
}

/* relative redirects */
static void resolve_url(const char *base, const char *loc, char *out, size_t n)
{
    if (strstr(loc, "://")) { snprintf(out, n, "%s", loc); return; }
    const char *scheme_end = strstr(base, "://");
    if (!scheme_end) { snprintf(out, n, "%s", loc); return; }
    if (loc[0] == '/' && loc[1] == '/') {
        snprintf(out, n, "%.*s:%s", (int)(scheme_end - base), base, loc);
        return;
    }
    const char *host_end = scheme_end + 3 + strcspn(scheme_end + 3, "/?#");
    if (loc[0] == '/') { snprintf(out, n, "%.*s%s", (int)(host_end - base), base, loc); return; }
    const char *q = base + strcspn(base, "?#");
    const char *last = q;
    while (last > host_end && last[-1] != '/') last--;
    if (last <= host_end) snprintf(out, n, "%.*s/%s", (int)(host_end - base), base, loc);
    else snprintf(out, n, "%.*s%s", (int)(last - base), base, loc);
}

static int hexv(int c) { return isdigit(c) ? c - '0' : (tolower(c) >= 'a' && tolower(c) <= 'f') ? tolower(c) - 'a' + 10 : -1; }

static void percent_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '%' && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) { *o++ = (char)(hexv(p[1]) * 16 + hexv(p[2])); p += 2; }
        else if (*p == '+') *o++ = ' ';
        else *o++ = *p;
    }
    *o = 0;
}

/* file name: Content-Disposition (filename*= or filename=), else the URL's last part */
static void name_of(const struct resp *rs, const char *url, char *out, size_t n)
{
    out[0] = 0;
    const char *d = rs->disposition;
    const char *f = strcasestr(d, "filename*=");
    if (f) {
        f += 10;
        const char *q = strstr(f, "''");
        if (q) f = q + 2;
        size_t k = strcspn(f, ";");
        snprintf(out, n, "%.*s", (int)k, f);
        percent_decode(out);
    } else if ((f = strcasestr(d, "filename="))) {
        f += 9;
        if (*f == '"') { f++; snprintf(out, n, "%.*s", (int)strcspn(f, "\""), f); }
        else snprintf(out, n, "%.*s", (int)strcspn(f, "; "), f);
    }
    if (!out[0]) {
        const char *p = strstr(url, "://");
        p = p ? p + 3 : url;
        p += strcspn(p, "/");
        const char *end = p + strcspn(p, "?#");
        const char *last = end;
        while (last > p && last[-1] != '/') last--;
        if (end > last) snprintf(out, n, "%.*s", (int)(end - last), last);
        percent_decode(out);
        if (!out[0]) {
            const char *h = strstr(url, "://");
            h = h ? h + 3 : url;
            snprintf(out, n, "%.*s", (int)strcspn(h, "/:?#"), h);
        }
        /* a missing extension from the content type */
        if (!strchr(out, '.')) {
            static const struct { const char *t, *e; } map[] = { { "application/epub", ".epub" }, { "application/pdf", ".pdf" },
                { "application/x-mobipocket", ".mobi" }, { "application/zip", ".zip" }, { "application/x-bittorrent", ".torrent" },
                { "text/plain", ".txt" }, { "text/html", ".html" }, { "image/png", ".png" }, { "image/jpeg", ".jpg" },
                { "application/json", ".json" }, { "application/vnd.comicbook+zip", ".cbz" }, { NULL, NULL } };
            for (int i = 0; map[i].t; i++)
                if (!strncasecmp(rs->ctype, map[i].t, strlen(map[i].t))) { strncat(out, map[i].e, n - strlen(out) - 1); break; }
        }
    }
    dl_sanitize_name(out);
}

/* ------------------------------------------------------------ one download */

static bool cancelled(struct dl_job *j)
{
    dl_lock();
    bool c = j->paused || j->removed;
    dl_unlock();
    return c;
}

/* returns 0 done, 1 stopped (paused/removed), -1 failed (err), -2 network error (retry) */
static int fetch(struct dl_job *j, char *err, size_t errlen)
{
    char url[1500];
    dl_lock();
    snprintf(url, sizeof(url), "%s", j->url);
    dl_unlock();
    for (int hop = 0; hop < 10; hop++) {
        char host[256];
        int port;
        bool tls;
        const char *path;
        if (dl_url_parse(url, host, sizeof(host), &port, &tls, &path) < 0) { snprintf(err, errlen, "not an http(s) link"); return -1; }
        /* resume? */
        int64_t have = 0;
        char part[600] = "";
        dl_lock();
        if (j->path[0]) { snprintf(part, sizeof(part), "%s.part", j->path); }
        dl_unlock();
        if (part[0]) { have = dl_file_size(part); if (have < 0) have = 0; }
        struct dl_conn *c = dl_conn_open(host, port, tls, 30000, err, errlen);
        if (!c) return -2;
        struct dlbuf rq = { 0 };
        dlb_fmt(&rq, "GET %s HTTP/1.1\r\nHost: %s", path, host);
        if ((tls && port != 443) || (!tls && port != 80)) dlb_fmt(&rq, ":%d", port);
        dlb_fmt(&rq, "\r\nUser-Agent: %s\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n", DL_UA);
        if (have > 0) {
            dlb_fmt(&rq, "Range: bytes=%lld-\r\n", (long long)have);
            dl_lock();
            if (j->etag[0]) dlb_fmt(&rq, "If-Range: %s\r\n", j->etag);
            dl_unlock();
        }
        dlb_str(&rq, "\r\n");
        int w = dl_conn_write(c, rq.p, rq.len);
        dlb_free(&rq);
        if (w < 0) { dl_conn_close(c); snprintf(err, errlen, "connection to %s lost", host); return -2; }
        struct rd *r = malloc(sizeof(*r));
        if (!r) { dl_conn_close(c); snprintf(err, errlen, "out of memory"); return -1; }
        r->c = c; r->pos = r->len = 0;
        struct resp rs;
        if (read_head(r, &rs) < 0) { free(r); dl_conn_close(c); snprintf(err, errlen, "no answer from %s", host); return -2; }
        if (rs.status >= 300 && rs.status < 400 && rs.location[0]) {
            char nu[1500];
            resolve_url(url, rs.location, nu, sizeof(nu));
            snprintf(url, sizeof(url), "%s", nu);
            free(r); dl_conn_close(c);
            continue;
        }
        if (rs.status == 416 && have > 0) {                 /* the .part is already complete */
            free(r); dl_conn_close(c);
            dl_lock();
            char final[512];
            snprintf(final, sizeof(final), "%s", j->path);
            dl_unlock();
            unlink(final);
            rename(part, final);
            return 0;
        }
        if (rs.status != 200 && rs.status != 206) {
            free(r); dl_conn_close(c);
            if (rs.status == 404) snprintf(err, errlen, "not found (404)");
            else if (rs.status == 403) snprintf(err, errlen, "the server refused it (403)");
            else if (rs.status >= 500) { snprintf(err, errlen, "server error (%d)", rs.status); return -2; }
            else snprintf(err, errlen, "the server answered %d", rs.status);
            return -1;
        }
        if (rs.length > 0x7fffffffLL || rs.range_total > 0x7fffffffLL) {
            free(r); dl_conn_close(c);
            snprintf(err, errlen, "files over 2 GB are not supported");
            return -1;
        }
        bool resumed = rs.status == 206 && have > 0 && rs.range_start == have;
        /* choose the file name the first time */
        dl_lock();
        if (!j->path[0]) {
            char name[200];
            if (j->name[0]) snprintf(name, sizeof(name), "%s", j->name);
            else name_of(&rs, url, name, sizeof(name));
            j->to_books = dl_cfg.books_to_library && dl_is_book(name) && !strcmp(j->dir, dl_cfg.dir);
            const char *dir = j->to_books ? DL_BOOKS_DIR : j->dir;
            snprintf(j->name, sizeof(j->name), "%s", name);
            snprintf(j->path, sizeof(j->path), "%s/%s", dir, name);
            dl_unique_path(j->path, sizeof(j->path));
            const char *slash = strrchr(j->path, '/');
            snprintf(j->name, sizeof(j->name), "%s", slash ? slash + 1 : j->path);
            snprintf(part, sizeof(part), "%s.part", j->path);
            dl_mkdirs(dir);
        }
        snprintf(j->etag, sizeof(j->etag), "%s", rs.etag);
        j->resumable = rs.status == 206 || rs.etag[0];
        j->size = resumed ? (rs.range_total > 0 ? rs.range_total : (rs.length >= 0 ? have + rs.length : -1))
                          : rs.length;
        j->done = resumed ? have : 0;
        j->state = DS_DOWNLOADING;
        dl_jobs_save();
        dl_unlock();
        int fd = open(part, O_WRONLY | O_CREAT | (resumed ? O_APPEND : O_TRUNC), 0644);
        if (fd < 0) { free(r); dl_conn_close(c); snprintf(err, errlen, "cannot write the file (card full?)"); return -1; }
        int64_t got = 0, chunk_left = -1;
        uint32_t t0 = dl_now_ms(), last_save = t0;
        int64_t rate_bytes = 0;
        uint32_t rate_t = t0;
        int result = 0;
        for (;;) {
            if (cancelled(j)) { result = 1; break; }
            if (rs.chunked) {
                if (chunk_left <= 0) {
                    char line[64];
                    if (chunk_left == 0 && rd_line(r, line, sizeof(line)) < 0) { result = -2; break; }   /* CRLF after a chunk */
                    if (rd_line(r, line, sizeof(line)) < 0) { result = -2; break; }
                    chunk_left = strtoll(line, NULL, 16);
                    if (chunk_left == 0) break;
                }
            } else if (rs.length >= 0 && got >= rs.length) break;
            int n = rd_fill(r);
            if (n < 0) { result = -2; break; }
            if (n == 0) {
                if (rs.length < 0 && !rs.chunked) break;      /* the end of a body without a length */
                result = -2;
                break;
            }
            int64_t take = n;
            if (rs.chunked && take > chunk_left) take = chunk_left;
            if (!rs.chunked && rs.length >= 0 && take > rs.length - got) take = rs.length - got;
            dl_rate_take((size_t)take);
            if (write(fd, r->b + r->pos, (size_t)take) != (ssize_t)take) {
                snprintf(err, errlen, "cannot write the file (card full?)");
                result = -1;
                break;
            }
            r->pos += (int)take;
            got += take;
            if (rs.chunked) chunk_left -= take;
            rate_bytes += take;
            uint32_t now = dl_now_ms();
            dl_lock();
            j->done += take;
            if (now - rate_t >= 1000) {
                uint32_t inst = (uint32_t)(rate_bytes * 1000 / (now - rate_t));
                j->rate = j->rate ? (j->rate * 3 + inst) / 4 : inst;
                rate_bytes = 0;
                rate_t = now;
                if (dl_cfg.keep_awake) dl_keep_awake();
            }
            if (now - last_save > 15000) { dl_jobs_save(); last_save = now; }
            dl_unlock();
        }
        close(fd);
        free(r);
        dl_conn_close(c);
        if (result == -2) snprintf(err, errlen, "the connection to %s was lost", host);
        if (result != 0) return result;
        dl_lock();
        char final[512];
        snprintf(final, sizeof(final), "%s", j->path);
        if (j->size < 0) j->size = j->done;
        dl_unlock();
        unlink(final);
        if (rename(part, final) < 0) { snprintf(err, errlen, "cannot rename the finished file"); return -1; }
        return 0;
    }
    snprintf(err, errlen, "too many redirects");
    return -1;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        struct dl_job *j = NULL;
        dl_lock();
        int running = 0;
        for (struct dl_job *x = dl_jobs; x; x = x->next) if (x->kind == DLK_HTTP && x->running) running++;
        if (running < dl_cfg.max_http) {
            for (struct dl_job *x = dl_jobs; x; x = x->next)
                if (x->kind == DLK_HTTP && !x->running && !x->paused && !x->removed && x->state == DS_QUEUED) { j = x; break; }
        }
        if (j) { j->running = true; j->state = DS_CONNECTING; j->err[0] = 0; }
        dl_unlock();
        if (!j) { dl_sleep_ms(700); continue; }
        if (!dl_wifi_up()) {
            dl_lock(); j->running = false; j->state = DS_QUEUED; snprintf(j->err, sizeof(j->err), "waiting for Wi-Fi"); dl_unlock();
            dl_sleep_ms(3000);
            continue;
        }
        char err[160] = "";
        int r = fetch(j, err, sizeof(err));
        dl_lock();
        j->running = false;
        j->rate = 0;
        if (j->removed) {
            /* removed while running: the list lets go of it here */
            if (j->delete_files) {
                char part[600];
                snprintf(part, sizeof(part), "%s.part", j->path);
                unlink(part);
                if (j->path[0]) unlink(j->path);
            }
            dl_job_free(j);
            dl_unlock();
            continue;
        } else if (r == 0) {
            j->done = j->size;
            dl_job_finished(j);
        } else if (r == 1) {
            j->state = DS_PAUSED;
            dl_jobs_save();
        } else if (r == -2 && ++j->retries <= 3) {
            j->state = DS_QUEUED;
            snprintf(j->err, sizeof(j->err), "%s - trying again", err);
            dl_unlock();
            dl_sleep_ms(4000u * (uint32_t)j->retries);
            continue;
        } else {
            dl_job_failed(j, err[0] ? err : "failed");
        }
        dl_unlock();
    }
}

void dl_http_start(void)
{
    for (int i = 0; i < WORKERS; i++) dl_thread(worker, "dl-http", 12288, NULL);
}

void dl_http_kick(void) {}

/* ------------------------------------------------------------ small GETs (trackers) */

int dl_http_get(const char *url0, char **out, size_t *outlen, uint32_t timeout_ms, char *err, size_t errlen)
{
    char url[2048];
    snprintf(url, sizeof(url), "%s", url0);
    *out = NULL;
    for (int hop = 0; hop < 5; hop++) {
        char host[256];
        int port;
        bool tls;
        const char *path;
        if (dl_url_parse(url, host, sizeof(host), &port, &tls, &path) < 0) { snprintf(err, errlen, "bad URL"); return -1; }
        struct dl_conn *c = dl_conn_open(host, port, tls, timeout_ms, err, errlen);
        if (!c) return -1;
        struct dlbuf rq = { 0 };
        dlb_fmt(&rq, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
                 path, host, DL_UA);
        if (dl_conn_write(c, rq.p, rq.len) < 0) { dlb_free(&rq); dl_conn_close(c); snprintf(err, errlen, "send failed"); return -1; }
        dlb_free(&rq);
        struct rd *r = malloc(sizeof(*r));
        if (!r) { dl_conn_close(c); return -1; }
        r->c = c; r->pos = r->len = 0;
        struct resp rs;
        if (read_head(r, &rs) < 0) { free(r); dl_conn_close(c); snprintf(err, errlen, "no answer"); return -1; }
        if (rs.status >= 300 && rs.status < 400 && rs.location[0]) {
            char nu[2048];
            resolve_url(url, rs.location, nu, sizeof(nu));
            snprintf(url, sizeof(url), "%s", nu);
            free(r); dl_conn_close(c);
            continue;
        }
        struct dlbuf body = { 0 };
        int64_t left = rs.length;
        if (rs.chunked) {
            char line[64];
            for (;;) {
                if (rd_line(r, line, sizeof(line)) < 0) break;
                int64_t k = strtoll(line, NULL, 16);
                if (k <= 0) break;
                while (k > 0 && rd_fill(r) > 0) {
                    int take = r->len - r->pos;
                    if (take > k) take = (int)k;
                    dlb_add(&body, r->b + r->pos, (size_t)take);
                    r->pos += take; k -= take;
                }
                rd_line(r, line, sizeof(line));
                if (body.len > (4u << 20)) break;
            }
        } else {
            while ((left < 0 || left > 0) && rd_fill(r) > 0) {
                int take = r->len - r->pos;
                if (left >= 0 && take > left) take = (int)left;
                dlb_add(&body, r->b + r->pos, (size_t)take);
                r->pos += take;
                if (left >= 0) left -= take;
                if (body.len > (4u << 20)) break;
            }
        }
        free(r);
        dl_conn_close(c);
        *out = (char *)body.p;
        if (!*out) *out = calloc(1, 1);
        *outlen = body.len;
        return rs.status;
    }
    snprintf(err, errlen, "too many redirects");
    return -1;
}
