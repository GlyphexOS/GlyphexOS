/*
 * Matrix client: HTTPS requests in the background.
 *
 * Two worker tasks with one kept-alive connection each: "mx-sync" runs the
 * long-polling /sync requests, "mx-http" everything else (sending, keys,
 * media), so a message goes out while /sync waits. A finished request
 * broadcasts an "async" event (id, key = the caller's tag); the app takes the
 * result with matrix.result(id). In gxsim requests run synchronously.
 */
#define LOG_TAG "matrix"
#include "mx.h"
#include <glyphex/runtime.h>

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/platform_time.h"
#include "psa/crypto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifdef GLYPHEX_SIM
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#define closesocket close
#define LOGI(...) (fprintf(stderr, "[matrix] " __VA_ARGS__), fputc('\n', stderr))
#define LOGW LOGI
static uint32_t now_ms(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000); }
#else
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/soc.h>
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#ifndef closesocket
#define closesocket lwip_close
#endif
static uint32_t now_ms(void) { return uptime_ms(); }
static kmutex_t mx_lock;
#endif

#define CA_PATH "/etc/ssl/certs/ca-certificates.crt"

/* ------------------------------------------------------------ TLS */

static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_x509_crt cacert;
static mbedtls_ssl_config conf;
static bool tls_ready, tls_tried;

#ifndef GLYPHEX_SIM
/* timing jitter, like the Browser (no TRNG driver yet) */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    static uint32_t mix = 0x3c6ef372u;
    const struct soc_info *si = soc_info();
    for (size_t i = 0; i < len; i++) {
        uint8_t b = 0;
        for (int bit = 0; bit < 8; bit++) {
            uint64_t t0 = uptime_us();
            volatile uint32_t x = mix;
            for (int k = 0; k < 40 + (int)(mix & 31); k++) x = x * 1103515245u + 12345u + (uint32_t)k;
            uint32_t d = (uint32_t)(uptime_us() - t0) ^ (uint32_t)time_runtime_counter();
            b = (uint8_t)((b << 1) | ((d ^ (d >> 1) ^ (d >> 3)) & 1));
            mix = (mix << 5 | mix >> 27) ^ d ^ x;
        }
        output[i] = b ^ (uint8_t)(si->uid[i & 1] >> ((i & 3) * 8)) ^ (uint8_t)mix;
    }
    *olen = len;
    return 0;
}
mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)now_ms(); }
#endif

static bool clock_valid(void) { return time(NULL) > 1735689600; }

static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)ctx; (void)crt; (void)depth;
    if (!clock_valid()) *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

static void tls_init(void)
{
    if (tls_tried) return;
    tls_tried = true;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_ssl_config_init(&conf);
    psa_crypto_init();
    static const char pers[] = "glyphex-matrix";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)pers, sizeof(pers))) {
        LOGW("random generator: seed failed");
        return;
    }
    int fd = open(CA_PATH, O_RDONLY);
    if (fd >= 0) {
        size_t cap = 300000, n = 0;
        char *b = malloc(cap);
        ssize_t r;
        while (b && (r = read(fd, b + n, cap - n - 1)) > 0) {
            n += (size_t)r;
            if (n + 4096 > cap) { char *nb = realloc(b, cap * 2); if (!nb) break; b = nb; cap *= 2; }
        }
        close(fd);
        if (b) { b[n] = 0; mbedtls_x509_crt_parse(&cacert, (const unsigned char *)b, n + 1); free(b); }
    } else LOGW("no certificate authorities (%s)", CA_PATH);
    mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &cacert, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_conf_verify(&conf, verify_cb, NULL);
    static const char *alpn[] = { "http/1.1", NULL };
    mbedtls_ssl_conf_alpn_protocols(&conf, alpn);
    tls_ready = true;
}

int mx_random(void *buf, size_t n)
{
#ifndef GLYPHEX_SIM
    kmutex_lock(&mx_lock);
#endif
    tls_init();
    int r = tls_ready ? 0 : -1;
    for (size_t off = 0; r == 0 && off < n; off += 1024)      /* the DRBG gives at most 1024 bytes per call */
        r = mbedtls_ctr_drbg_random(&drbg, (unsigned char *)buf + off, n - off > 1024 ? 1024 : n - off);
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
#endif
    return r ? -1 : 0;
}

/* ------------------------------------------------------------ connections */

struct conn {
    int fd;
    bool tls, ssl_init;
    char host[256];
    int port;
    mbedtls_ssl_context ssl;
    uint32_t timeout_ms;
};

static void conn_close(struct conn *c)
{
    if (!c) return;
    if (c->ssl_init) { mbedtls_ssl_close_notify(&c->ssl); mbedtls_ssl_free(&c->ssl); }
    if (c->fd >= 0) closesocket(c->fd);
    free(c);
}

static int wait_fd(int fd, bool wr, int ms)
{
    fd_set s;
    FD_ZERO(&s);
    FD_SET(fd, &s);
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    return select(fd + 1, wr ? NULL : &s, wr ? &s : NULL, NULL, &tv);
}

static int bio_send(void *ctx, const unsigned char *b, size_t n)
{
    struct conn *c = ctx;
    int r = (int)send(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    return r;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    struct conn *c = ctx;
    int w = wait_fd(c->fd, false, (int)c->timeout_ms);
    if (w == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    int r = (int)recv(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    if (r == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return r;
}

static struct conn *conn_open(const char *host, int port, bool tls, char *err, size_t errlen)
{
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) { snprintf(err, errlen, "cannot find %s (DNS)", host); return NULL; }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) < 0) { closesocket(fd); fd = -1; }
    freeaddrinfo(res);
    if (fd < 0) { snprintf(err, errlen, "%s does not answer", host); return NULL; }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct conn *c = calloc(1, sizeof(*c));
    if (!c) { closesocket(fd); snprintf(err, errlen, "out of memory"); return NULL; }
    c->fd = fd;
    c->tls = tls;
    c->port = port;
    c->timeout_ms = 30000;
    snprintf(c->host, sizeof(c->host), "%s", host);
    if (!tls) return c;
    if (!tls_ready) { snprintf(err, errlen, "no secure connections (random generator)"); conn_close(c); return NULL; }
    mbedtls_ssl_init(&c->ssl);
    c->ssl_init = true;
    mbedtls_ssl_setup(&c->ssl, &conf);
    mbedtls_ssl_set_hostname(&c->ssl, host);
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    int r;
    while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        char e[96];
        mbedtls_strerror(r, e, sizeof(e));
        uint32_t fl = mbedtls_ssl_get_verify_result(&c->ssl);
        if (fl && fl != (uint32_t)-1) snprintf(err, errlen, "the certificate of %s is not valid", host);
        else snprintf(err, errlen, "secure connection to %s failed (%s)", host, e);
        conn_close(c);
        return NULL;
    }
    return c;
}

static int conn_write(struct conn *c, const void *b, size_t n)
{
    const unsigned char *p = b;
    while (n) {
        int r = c->tls ? mbedtls_ssl_write(&c->ssl, p, n) : (int)send(c->fd, p, n, 0);
        if (c->tls && (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ)) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int conn_read(struct conn *c, void *b, size_t n)
{
    if (c->tls) {
        for (;;) {
            int r = mbedtls_ssl_read(&c->ssl, b, n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            return r;
        }
    }
    int w = wait_fd(c->fd, false, (int)c->timeout_ms);
    if (w <= 0) return -1;
    return (int)recv(c->fd, b, n, 0);
}

/* ------------------------------------------------------------ requests */

struct req {
    int id;
    char method[8];
    char *url, *headers, *body;
    size_t blen;
    char tag[40];
    uint32_t timeout_ms;
    bool long_poll;
    volatile bool cancelled;
    volatile int st;                 /* 0 queued, 1 running, 2 done */
    /* result */
    int status;
    char *resp, *rheaders;
    size_t rlen;
    char err[160];
    struct req *next;
};

static struct req *all;              /* every request until taken */
static int next_id = 1;

struct buf { char *p; size_t len, cap; };
static void badd(struct buf *b, const void *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->len + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) return;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

struct rd { struct conn *c; char b[8192]; int pos, len; };
static int rd_fill(struct rd *r)
{
    if (r->pos < r->len) return r->len - r->pos;
    r->pos = 0;
    r->len = conn_read(r->c, r->b, sizeof(r->b));
    if (r->len < 0) r->len = 0;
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
static int rd_bytes(struct rd *r, struct buf *out, size_t n)
{
    while (n) {
        if (rd_fill(r) <= 0) return -1;
        size_t k = (size_t)(r->len - r->pos);
        if (k > n) k = n;
        badd(out, r->b + r->pos, k);
        r->pos += (int)k;
        n -= k;
    }
    return 0;
}

static struct conn *keep[2];         /* per worker */

static void perform(struct req *q, int worker)
{
    char scheme[8] = "", host[256] = "", path[4096] = "/";
    int port = 0;
    const char *u = q->url;
    const char *p = strstr(u, "://");
    if (!p) { snprintf(q->err, sizeof(q->err), "bad URL"); return; }
    snprintf(scheme, sizeof(scheme), "%.*s", (int)(p - u), u);
    p += 3;
    const char *hs = p;
    while (*p && *p != '/' && *p != ':') p++;
    snprintf(host, sizeof(host), "%.*s", (int)(p - hs), hs);
    bool tls = !strcasecmp(scheme, "https");
    port = tls ? 443 : 80;
    if (*p == ':') { port = atoi(p + 1); while (*p && *p != '/') p++; }
    if (*p) snprintf(path, sizeof(path), "%s", p);
    for (int attempt = 0; attempt < 2; attempt++) {
        struct conn *c = keep[worker];
        bool reused = false;
        if (c && (c->port != port || c->tls != tls || strcmp(c->host, host))) { conn_close(c); keep[worker] = c = NULL; }
        if (c) reused = true;
        else {
            c = conn_open(host, port, tls, q->err, sizeof(q->err));
            if (!c) return;
        }
        keep[worker] = NULL;
        c->timeout_ms = q->timeout_ms;
        struct buf h = { 0 };
        char line[4200];
        int n = snprintf(line, sizeof(line), "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: GlyphexOS-Matrix/1.0\r\n"
                                             "Accept: application/json\r\nConnection: keep-alive\r\n",
                         q->method, path, host);
        badd(&h, line, (size_t)n);
        if (q->headers) badd(&h, q->headers, strlen(q->headers));
        if (q->body || strcmp(q->method, "GET")) {
            n = snprintf(line, sizeof(line), "Content-Length: %lu\r\n", (unsigned long)q->blen);
            badd(&h, line, (size_t)n);
        }
        badd(&h, "\r\n", 2);
        int r = conn_write(c, h.p, h.len);
        free(h.p);
        if (r == 0 && q->blen) r = conn_write(c, q->body, q->blen);
        if (r < 0) { conn_close(c); if (reused) continue; snprintf(q->err, sizeof(q->err), "connection lost while sending"); return; }
        struct rd *rd = malloc(sizeof(*rd));
        if (!rd) { conn_close(c); snprintf(q->err, sizeof(q->err), "out of memory"); return; }
        rd->c = c; rd->pos = rd->len = 0;
        int status = 0;
        do {
            if (rd_line(rd, line, sizeof(line)) < 0) break;
            if (sscanf(line, "HTTP/%*s %d", &status) != 1) status = 0;
            if (status == 100) while (rd_line(rd, line, sizeof(line)) > 0) {}
        } while (status == 100);
        if (!status) {
            free(rd);
            conn_close(c);
            if (reused && !q->cancelled) continue;
            snprintf(q->err, sizeof(q->err), q->cancelled ? "cancelled" : "no answer from %s", host);
            return;
        }
        long long clen = -1;
        bool chunked = false, close_after = false;
        struct buf hdr = { 0 };
        int ll;
        while ((ll = rd_line(rd, line, sizeof(line))) > 0) {
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ') v++;
            for (char *k = line; *k; k++) *k = (char)tolower((unsigned char)*k);
            if (!strcmp(line, "content-length")) clen = atoll(v);
            else if (!strcmp(line, "transfer-encoding") && strstr(v, "chunked")) chunked = true;
            else if (!strcmp(line, "connection") && !strncasecmp(v, "close", 5)) close_after = true;
            badd(&hdr, line, strlen(line));
            badd(&hdr, ": ", 2);
            badd(&hdr, v, strlen(v));
            badd(&hdr, "\n", 1);
        }
        struct buf body = { 0 };
        int err = 0;
        if (strcmp(q->method, "HEAD") && status != 204 && status != 304) {
            if (chunked) {
                for (;;) {
                    if (rd_line(rd, line, sizeof(line)) < 0) { err = -1; break; }
                    long k = strtol(line, NULL, 16);
                    if (k <= 0) { while (rd_line(rd, line, sizeof(line)) > 0) {} break; }
                    if (rd_bytes(rd, &body, (size_t)k) < 0) { err = -1; break; }
                    rd_line(rd, line, sizeof(line));
                }
            } else if (clen >= 0) {
                if (clen > (64 << 20)) err = -1;
                else err = rd_bytes(rd, &body, (size_t)clen);
            } else {
                close_after = true;
                while (rd_fill(rd) > 0) { badd(&body, rd->b + rd->pos, (size_t)(rd->len - rd->pos)); rd->pos = rd->len; }
            }
        }
        free(rd);
        if (err || close_after) conn_close(c); else keep[worker] = c;
        if (err) { free(body.p); free(hdr.p); snprintf(q->err, sizeof(q->err), "connection to %s interrupted", host); return; }
        q->status = status;
        q->resp = body.p ? body.p : strdup("");
        q->rlen = body.len;
        q->rheaders = hdr.p ? hdr.p : strdup("");
        return;
    }
}

static void req_free(struct req *q);

static void finish(struct req *q)
{
    struct gx_event ev = { .type = GXE_ASYNC, .id = q->id };
#ifndef GLYPHEX_SIM
    ev.time = uptime_ms();
    kmutex_lock(&mx_lock);
#endif
    snprintf(ev.key, sizeof(ev.key), "%s", q->tag);
    bool cancelled = q->cancelled;
    q->st = 2;
    if (cancelled) {                                  /* nobody wants it any more */
        for (struct req **pp = &all; *pp; pp = &(*pp)->next) if (*pp == q) { *pp = q->next; break; }
        req_free(q);
    }
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
#endif
    if (!cancelled) session_broadcast(&ev);
}

#ifndef GLYPHEX_SIM
static SemaphoreHandle_t wake[2];

static void worker(void *arg)
{
    int w = (int)(intptr_t)arg;
    for (;;) {
        xSemaphoreTake(wake[w], pdMS_TO_TICKS(60000));
        for (;;) {
            struct req *q = NULL;
            kmutex_lock(&mx_lock);
            for (struct req *x = all; x; x = x->next)
                if (x->st == 0 && !x->cancelled && x->long_poll == (w == 0) && (!q || x->id < q->id)) q = x;
            if (q) q->st = 1;
            kmutex_unlock(&mx_lock);
            if (!q) break;
            uint32_t t0 = now_ms();
            perform(q, w);
            if (q->status == 0 && !q->err[0]) snprintf(q->err, sizeof(q->err), "no answer");
            if (q->err[0] && !q->cancelled) LOGW("%s %s: %s", q->method, q->tag, q->err);
            else if (now_ms() - t0 > 20000 && !q->long_poll) LOGI("%s %s took %lu ms", q->method, q->tag, (unsigned long)(now_ms() - t0));
            finish(q);
        }
    }
}
#endif

void mx_http_init(void)
{
    static bool done;
    if (done) return;
    done = true;
#ifndef GLYPHEX_SIM
    kmutex_init(&mx_lock);
    kmutex_lock(&mx_lock);
#endif
    tls_init();
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
    for (int i = 0; i < 2; i++) {
        wake[i] = xSemaphoreCreateBinary();
        xTaskCreate(worker, i == 0 ? "mx-sync" : "mx-http", 4096, (void *)(intptr_t)i, tskIDLE_PRIORITY + 2, NULL);
    }
#endif
}

int mx_http_submit(const char *method, const char *url, const char *headers, const char *body, size_t blen,
                   const char *tag, uint32_t timeout_ms, bool long_poll)
{
    mx_http_init();
    struct req *q = calloc(1, sizeof(*q));
    if (!q) return -1;
    snprintf(q->method, sizeof(q->method), "%s", method);
    q->url = strdup(url);
    q->headers = headers && *headers ? strdup(headers) : NULL;
    if (body && blen) { q->body = malloc(blen); if (q->body) memcpy(q->body, body, blen); q->blen = blen; }
    snprintf(q->tag, sizeof(q->tag), "%s", tag ? tag : "");
    q->timeout_ms = timeout_ms ? timeout_ms : 60000;
    q->long_poll = long_poll;
#ifndef GLYPHEX_SIM
    kmutex_lock(&mx_lock);
#endif
    q->id = next_id++;
    int id = q->id;
    q->next = all;
    all = q;
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
    xSemaphoreGive(wake[long_poll ? 0 : 1]);
    return id;
#else
    q->st = 1;
    perform(q, long_poll ? 0 : 1);
    if (q->status == 0 && !q->err[0]) snprintf(q->err, sizeof(q->err), "no answer");
    finish(q);
    return id;
#endif
}

static void req_free(struct req *q)
{
    if (!q) return;
    free(q->url); free(q->headers); free(q->body); free(q->resp); free(q->rheaders); free(q);
}

bool mx_http_take(int id, int *status, char **body, size_t *blen, char **headers, char *err, size_t errlen)
{
    bool found = false;
#ifndef GLYPHEX_SIM
    kmutex_lock(&mx_lock);
#endif
    for (struct req **pp = &all; *pp; pp = &(*pp)->next) {
        struct req *q = *pp;
        if (q->id != id) continue;
        if (q->st != 2) break;
        *pp = q->next;
        *status = q->err[0] ? 0 : q->status;
        *body = q->resp; q->resp = NULL;
        *blen = q->rlen;
        *headers = q->rheaders; q->rheaders = NULL;
        snprintf(err, errlen, "%s", q->err);
        req_free(q);
        found = true;
        break;
    }
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
#endif
    return found;
}

void mx_http_cancel(int id)
{
#ifndef GLYPHEX_SIM
    kmutex_lock(&mx_lock);
#endif
    for (struct req **pp = &all; *pp; pp = &(*pp)->next) {
        struct req *q = *pp;
        if (q->id != id) continue;
        if (q->st == 1) q->cancelled = true;          /* the worker frees it when done */
        else { *pp = q->next; req_free(q); }
        break;
    }
#ifndef GLYPHEX_SIM
    kmutex_unlock(&mx_lock);
#endif
}
