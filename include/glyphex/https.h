/*
 * GlyphexOS - the system's HTTP(S) client (userspace/net/https.c).
 *
 * Used by the system updater and, through gx.net, by packages (the App
 * Store). GET only; redirects, chunked bodies, a progress counter, cancel,
 * and an optional SHA-256 check of what was downloaded. Certificates are
 * checked against /etc/ssl/certs/ca-certificates.crt.
 */
#ifndef GLYPHEX_HTTPS_H
#define GLYPHEX_HTTPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct https_req {
    char        answer[2048];    /* out: the header lines of the (last) answer */
    const char *url;
    const char *to_file;         /* write the body here (via <file>.part + rename), or */
    char       *body;            /* ... into memory: malloc'ed, NUL-terminated (free it) */
    size_t      body_len, max_body;   /* max_body default 2 MiB */
    const char *sha256;          /* expected SHA-256 (64 hex digits) of the body, or NULL */
    const char *accept;          /* Accept header, default any */
    volatile int64_t done, total;    /* progress: bytes received, Content-Length or -1 */
    volatile bool cancel;        /* set from another task to stop */
    int         status;          /* HTTP status of the final response */
    char        final_url[512];  /* after redirects */
    char        err[160];
    /* API requests (0.9, gx.net.request): any method, a body, extra headers;
     * with any_status the body of every answer is kept (4xx/5xx included) and
     * redirects are followed only for GET. */
    const char *method;          /* NULL = GET */
    const char *req_body;        /* sent after the headers */
    size_t      req_body_len;
    const char *content_type;    /* for req_body */
    const char *headers;         /* extra header lines, each ending in \r\n */
    bool        any_status;
};

/* Blocking. 0 on a 2xx answer with the body stored (and its hash checked),
 * else -1 with req->err. Needs a task with >= 12 KB of stack. */
int https_get(struct https_req *req);

/* SHA-256 of a file as 64 lowercase hex digits; 0 or -1. */
int https_sha256_file(const char *path, char out_hex[65]);

/* Is the device online (Wi-Fi connected with an address)? */
bool https_online(void);

/* Background jobs (gx.net): https_job_start() runs https_get on its own task
 * and, when it ends, broadcasts a GXE_ASYNC event (id = job id, key "net").
 * https_job_status() copies out the state; the job is freed by
 * https_job_forget() (or when its owner forgets it). */
enum { HJ_RUNNING = 0, HJ_DONE = 1, HJ_FAILED = 2 };
int  https_job_start(const char *url, const char *to_file, const char *sha256, size_t max_body, const char *headers);   /* headers: "Name: value\r\n"... or NULL */
/* The answer's header lines (up to 2 KB), "" while there are none. */
void https_job_headers(int id, char *buf, size_t n);
bool https_job_status(int id, int *state, int64_t *done, int64_t *total, int *status, char *err, size_t errlen,
                      char **body, size_t *body_len);   /* *body: malloc'ed copy (free it) or NULL */
/* An API request in the background (gx.net.request): the strings are copied. */
int  https_job_request(const char *url, const char *method, const char *headers, const char *body, size_t body_len,
                       const char *content_type, size_t max_body);
void https_job_cancel(int id);
void https_job_forget(int id);

#endif
