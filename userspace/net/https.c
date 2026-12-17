/*
 * GlyphexOS - the system's HTTP(S) client (include/glyphex/https.h).
 *
 * One TLS configuration for the whole system (mbedTLS, the same settings the
 * Browser uses), blocking connections with timeouts over lwIP sockets, and a
 * small job list so Lua can download in the background (gx.net).
 */
#define URL_MAX 4096                      /* addresses, redirects included */
#define LOG_TAG "https"
#include <glyphex/https.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/soc.h>
#include <glyphex/vfs.h>
#include <glyphex/wifi.h>
#include <glyphex/runtime.h>

#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "FreeRTOS.h"
#include "task.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/sha256.h"
#include "mbedtls/net_sockets.h"
#include "psa/crypto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CA_PATH     "/etc/ssl/certs/ca-certificates.crt"
#define TIMEOUT_MS  20000
#define MAX_HOPS    8

/* ------------------------------------------------------------ TLS setup */

static kmutex_t tls_lock;
static bool lock_ready;
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_x509_crt cacert;
static mbedtls_ssl_config conf;
static bool tls_ready, tls_tried;

static void locks(void) { if (!lock_ready) { kmutex_init(&tls_lock); lock_ready = true; } }

/* Timing jitter mixed with the chip's unique id (no TRNG driver yet), as the
 * Browser, Matrix and Downloads do. */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    static uint32_t mix = 0x9e3779b9u;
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
mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)uptime_ms(); }

static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)ctx; (void)crt; (void)depth;
    /* clock not set yet (no RTC time): do not fail on validity dates */
    if (time(NULL) < 1735689600) *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

static int drbg_locked(void *ctx, unsigned char *out, size_t n)
{
    kmutex_lock(&tls_lock);
    int r = mbedtls_ctr_drbg_random(ctx, out, n);
    kmutex_unlock(&tls_lock);
    return r;
}

static void tls_init(void);
/* Random bytes for keys (vpn.c). */
void system_random(void *out, size_t n)
{
    locks();
    kmutex_lock(&tls_lock);
    tls_init();
    if (mbedtls_ctr_drbg_random(&drbg, out, n) != 0) memset(out, 0, n);
    kmutex_unlock(&tls_lock);
}

static void tls_init(void)      /* tls_lock held */
{
    if (tls_tried) return;
    tls_tried = true;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_ssl_config_init(&conf);
    psa_crypto_init();
    static const char pers[] = "glyphex-system";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)pers, sizeof(pers))) {
        LOGE("random generator: seeding failed");
        return;
    }
    struct stat st;
    int r = -1;
    if (vfs_stat(CA_PATH, &st) == 0 && st.st_size > 0 && st.st_size < (4 << 20)) {
        char *pem = malloc((size_t)st.st_size + 1);
        ssize_t n = pem ? vfs_read_file(CA_PATH, pem, (size_t)st.st_size) : -1;
        if (n > 0) { pem[n] = 0; r = mbedtls_x509_crt_parse(&cacert, (const unsigned char *)pem, (size_t)n + 1); }
        free(pem);
    }
    if (r < 0) LOGE("cannot load the certificate authorities from %s (%d)", CA_PATH, r);
    else LOGI("TLS ready (%d certificate authorities skipped)", r);
    mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &cacert, NULL);
    mbedtls_ssl_conf_rng(&conf, drbg_locked, &drbg);
    mbedtls_ssl_conf_verify(&conf, verify_cb, NULL);
    static const char *alpn[] = { "http/1.1", NULL };
    mbedtls_ssl_conf_alpn_protocols(&conf, alpn);
    tls_ready = true;
}

bool https_online(void)
{
    struct wifi_status st;
    wifi_status(&st);
    return st.ip != 0;
}

/* ------------------------------------------------------------ connections */

struct conn {
    int fd;
    bool tls, ssl_init;
    mbedtls_ssl_context ssl;
};

static int wait_fd(int fd, bool wr, uint32_t ms)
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
    if (wait_fd(c->fd, true, TIMEOUT_MS) <= 0) return MBEDTLS_ERR_NET_SEND_FAILED;
    int r = (int)send(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    return r;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    struct conn *c = ctx;
    int w = wait_fd(c->fd, false, TIMEOUT_MS);
    if (w == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    int r = (int)recv(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    if (r == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return r;
}

static void conn_close(struct conn *c)
{
    if (!c) return;
    if (c->ssl_init) { mbedtls_ssl_close_notify(&c->ssl); mbedtls_ssl_free(&c->ssl); }
    if (c->fd >= 0) lwip_close(c->fd);
    free(c);
}

static struct conn *conn_open(const char *host, int port, bool tls, char *err, size_t errlen)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        ksnprintf(err, errlen, "cannot find %s (is Wi-Fi connected?)", host);
        return NULL;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    freeaddrinfo(res);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { ksnprintf(err, errlen, "no socket"); return NULL; }
    u32_t on = 1;
    lwip_ioctl(fd, FIONBIO, &on);
    int r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    if (r < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN) {
        lwip_close(fd); ksnprintf(err, errlen, "cannot connect to %s", host); return NULL;
    }
    int e = 0;
    socklen_t el = sizeof(e);
    if (wait_fd(fd, true, TIMEOUT_MS) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0 || e) {
        lwip_close(fd); ksnprintf(err, errlen, "%s does not answer", host); return NULL;
    }
    struct conn *c = calloc(1, sizeof(*c));
    if (!c) { lwip_close(fd); ksnprintf(err, errlen, "out of memory"); return NULL; }
    c->fd = fd;
    c->tls = tls;
    if (!tls) return c;
    locks();
    kmutex_lock(&tls_lock);
    tls_init();
    kmutex_unlock(&tls_lock);
    if (!tls_ready) { ksnprintf(err, errlen, "secure connections are not available"); conn_close(c); return NULL; }
    mbedtls_ssl_init(&c->ssl);
    c->ssl_init = true;
    mbedtls_ssl_setup(&c->ssl, &conf);
    mbedtls_ssl_set_hostname(&c->ssl, host);
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        char m[96];
        mbedtls_strerror(r, m, sizeof(m));
        uint32_t fl = mbedtls_ssl_get_verify_result(&c->ssl);
        if (fl && fl != (uint32_t)-1) ksnprintf(err, errlen, "the certificate of %s is not valid (flags 0x%lx)", host, (unsigned long)fl);
        else ksnprintf(err, errlen, "secure connection to %s failed (%s)", host, m);
        conn_close(c);
        return NULL;
    }
    return c;
}

static int conn_write(struct conn *c, const void *b, size_t n)
{
    const unsigned char *p = b;
    while (n) {
        int r;
        if (c->tls) {
            r = mbedtls_ssl_write(&c->ssl, p, n);
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) continue;
        } else {
            if (wait_fd(c->fd, true, TIMEOUT_MS) <= 0) return -1;
            r = (int)send(c->fd, p, n, 0);
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        }
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

/* >0 bytes, 0 closed, <0 error */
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
    for (;;) {
        if (wait_fd(c->fd, false, TIMEOUT_MS) <= 0) return -1;
        int r = (int)recv(c->fd, b, n, 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return r;
    }
}

/* ------------------------------------------------------------ GET */

struct sink {
    struct https_req *rq;
    int fd;
    mbedtls_sha256_context sha;
    bool too_big, write_err;
};

static void sink_put(struct sink *s, const char *d, size_t n)
{
    struct https_req *rq = s->rq;
    if (!n) return;
    mbedtls_sha256_update(&s->sha, (const unsigned char *)d, n);
    if (s->fd >= 0) {
        if (vfs_write(s->fd, d, n) != (ssize_t)n) s->write_err = true;
    } else {
        size_t max = rq->max_body ? rq->max_body : (2u << 20);
        if (rq->body_len + n > max) { s->too_big = true; return; }
        char *nb = realloc(rq->body, rq->body_len + n + 1);
        if (!nb) { s->too_big = true; return; }
        rq->body = nb;
        memcpy(rq->body + rq->body_len, d, n);
        rq->body_len += n;
        rq->body[rq->body_len] = 0;
    }
    rq->done += (int64_t)n;
}

static int parse_url(const char *url, bool *tls, char *host, size_t hl, int *port, const char **path)
{
    const char *p;
    if (!strncasecmp(url, "https://", 8)) { *tls = true; *port = 443; p = url + 8; }
    else if (!strncasecmp(url, "http://", 7)) { *tls = false; *port = 80; p = url + 7; }
    else return -1;
    size_t n = strcspn(p, "/:?#");
    if (!n || n >= hl) return -1;
    memcpy(host, p, n);
    host[n] = 0;
    p += n;
    if (*p == ':') { *port = atoi(p + 1); p += 1 + strspn(p + 1, "0123456789"); }
    *path = *p == '/' ? p : "/";
    return 0;
}

/* Is a header among the caller's own lines? */
static bool has_header(const char *lines, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = lines; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL)
        if (!strncasecmp(p, name, n) && p[n] == ':') return true;
    return false;
}

/* One request; *location gets a redirect target. 0 ok (2xx, body stored),
 * 1 redirect, -1 error. */
static int one_request(struct https_req *rq, const char *url, char *location, size_t locn, struct sink *s)
{
    bool tls;
    char host[256];
    int port;
    const char *path;
    if (parse_url(url, &tls, host, sizeof(host), &port, &path) < 0) {
        ksnprintf(rq->err, sizeof(rq->err), "not a web address: %.100s", url);
        return -1;
    }
    struct conn *c = conn_open(host, port, tls, rq->err, sizeof(rq->err));
    if (!c) return -1;
    size_t hl = rq->headers ? strlen(rq->headers) : 0;
    char hostport[12] = "", accept[160];
    if (port != (tls ? 443 : 80)) ksnprintf(hostport, sizeof(hostport), ":%d", port);
    ksnprintf(accept, sizeof(accept), "%s\r\n", rq->accept ? rq->accept : "");
    char *req = malloc(URL_MAX + 1024 + hl);
    if (!req) { conn_close(c); ksnprintf(rq->err, sizeof(rq->err), "out of memory"); return -1; }
    int rl = ksnprintf(req, URL_MAX + 1024 + hl, "%s %s HTTP/1.1\r\nHost: %s%s\r\n%s%s%sAccept-Encoding: identity\r\nConnection: close\r\n%s",
                       rq->method ? rq->method : "GET", path, host, hostport,
                       has_header(rq->headers, "User-Agent") ? "" : "User-Agent: GlyphexOS/" GLYPHEX_VERSION " (Kobo Clara HD)\r\n",
                       has_header(rq->headers, "Accept") ? "" : rq->accept ? "Accept: " : "Accept: */*\r\n",
                       has_header(rq->headers, "Accept") || !rq->accept ? "" : accept,
                       rq->headers ? rq->headers : "");
    if (rq->req_body || (rq->method && strcmp(rq->method, "GET")))
        rl += ksnprintf(req + rl, URL_MAX + 1024 + hl - (size_t)rl, "Content-Type: %s\r\nContent-Length: %lu\r\n",
                        rq->content_type ? rq->content_type : "application/octet-stream", (unsigned long)rq->req_body_len);
    rl += ksnprintf(req + rl, URL_MAX + 1024 + hl - (size_t)rl, "\r\n");
    int ret = -1;
    if (conn_write(c, req, (size_t)rl) < 0) { ksnprintf(rq->err, sizeof(rq->err), "%s closed the connection", host); goto out; }
    if (rq->req_body_len && conn_write(c, rq->req_body, rq->req_body_len) < 0) {
        ksnprintf(rq->err, sizeof(rq->err), "%s closed the connection", host); goto out;
    }
    /* headers */
    size_t cap = 16384, have = 0;
    char *nb = realloc(req, cap + 1);
    if (!nb) goto out;
    char *buf = req = nb;
    char *body = NULL;
    while (!body) {
        if (rq->cancel) { ksnprintf(rq->err, sizeof(rq->err), "cancelled"); goto out; }
        if (have == cap) { ksnprintf(rq->err, sizeof(rq->err), "%s sent too many headers", host); goto out; }
        int r = conn_read(c, buf + have, cap - have);
        if (r <= 0) { ksnprintf(rq->err, sizeof(rq->err), "%s closed the connection", host); goto out; }
        have += (size_t)r;
        buf[have] = 0;
        char *e = strstr(buf, "\r\n\r\n");
        if (e) body = e + 4;
    }
    rq->status = 0;
    if (strncmp(buf, "HTTP/", 5) || !strchr(buf, ' ')) { ksnprintf(rq->err, sizeof(rq->err), "%s: not an HTTP answer", host); goto out; }
    rq->status = atoi(strchr(buf, ' ') + 1);
    {
        size_t n = (size_t)(body - buf);
        if (n >= sizeof(rq->answer)) n = sizeof(rq->answer) - 1;
        memcpy(rq->answer, buf, n);
        rq->answer[n] = 0;
    }
    int64_t clen = -1;
    bool chunked = false;
    location[0] = 0;
    for (char *h = strstr(buf, "\r\n"); h && h + 2 < body; h = strstr(h + 2, "\r\n")) {
        char *ln = h + 2;
        if (!strncasecmp(ln, "content-length:", 15)) clen = strtoll(ln + 15, NULL, 10);
        else if (!strncasecmp(ln, "transfer-encoding:", 18)) {
            char *eol = strstr(ln, "\r\n");
            for (char *q = ln + 18; q && eol && q < eol - 6; q++) if (!strncasecmp(q, "chunked", 7)) { chunked = true; break; }
        } else if (!strncasecmp(ln, "location:", 9)) {
            char *v = ln + 9;
            while (*v == ' ') v++;
            size_t n = strcspn(v, "\r\n");
            if (n >= locn) n = locn - 1;
            memcpy(location, v, n);
            location[n] = 0;
        }
    }
    bool get = !rq->method || !strcmp(rq->method, "GET");
    if (rq->status >= 300 && rq->status < 400 && location[0] && get) { ret = 1; goto out; }
    if ((rq->status < 200 || rq->status >= 300) && !rq->any_status) {
        ksnprintf(rq->err, sizeof(rq->err), "%s answered %d", host, rq->status);
        goto out;
    }
    rq->total = chunked ? -1 : clen;
    /* body */
    size_t pend = have - (size_t)(body - buf);
    memmove(buf, body, pend);
    if (!chunked) {
        sink_put(s, buf, pend);
        for (;;) {
            if (rq->cancel) { ksnprintf(rq->err, sizeof(rq->err), "cancelled"); goto out; }
            if (s->too_big || s->write_err) break;
            if (clen >= 0 && rq->done >= clen) break;
            int r = conn_read(c, buf, cap);
            if (r == 0) break;
            if (r < 0) { ksnprintf(rq->err, sizeof(rq->err), "the download from %s broke off", host); goto out; }
            sink_put(s, buf, (size_t)r);
        }
        if (clen >= 0 && rq->done < clen && !s->too_big && !s->write_err) {
            ksnprintf(rq->err, sizeof(rq->err), "the download from %s is incomplete", host);
            goto out;
        }
    } else {
        /* chunked: <hex>\r\n data \r\n ... 0\r\n\r\n */
        for (;;) {
            char *crlf;
            while (!(crlf = memchr(buf, '\n', pend))) {
                if (pend == cap) goto bad_chunk;
                int r = conn_read(c, buf + pend, cap - pend);
                if (r <= 0) goto bad_chunk;
                pend += (size_t)r;
            }
            unsigned long n = strtoul(buf, NULL, 16);
            size_t hdr = (size_t)(crlf - buf) + 1;
            memmove(buf, buf + hdr, pend - hdr);
            pend -= hdr;
            if (n == 0) break;
            while (n) {
                if (rq->cancel) { ksnprintf(rq->err, sizeof(rq->err), "cancelled"); goto out; }
                if (!pend) {
                    int r = conn_read(c, buf, cap);
                    if (r <= 0) goto bad_chunk;
                    pend = (size_t)r;
                }
                size_t take = pend < n ? pend : n;
                sink_put(s, buf, take);
                memmove(buf, buf + take, pend - take);
                pend -= take;
                n -= take;
            }
            while (pend < 2) {                      /* the chunk's CRLF */
                int r = conn_read(c, buf + pend, cap - pend);
                if (r <= 0) goto bad_chunk;
                pend += (size_t)r;
            }
            memmove(buf, buf + 2, pend - 2);
            pend -= 2;
        }
    }
    if (s->too_big) { ksnprintf(rq->err, sizeof(rq->err), "the answer from %s is too large", host); goto out; }
    if (s->write_err) { ksnprintf(rq->err, sizeof(rq->err), "cannot write the download (card full?)"); goto out; }
    ret = 0;
    goto out;
bad_chunk:
    ksnprintf(rq->err, sizeof(rq->err), "the download from %s broke off", host);
out:
    free(req);
    conn_close(c);
    return ret;
}

static void hex(const unsigned char *d, size_t n, char *out)
{
    static const char x[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = x[d[i] >> 4]; out[2 * i + 1] = x[d[i] & 15]; }
    out[2 * n] = 0;
}

int https_get(struct https_req *rq)
{
    rq->err[0] = 0;
    rq->done = 0;
    rq->total = -1;
    rq->status = 0;
    rq->body = NULL;
    rq->body_len = 0;
    /* signed download addresses (GitHub release assets) are ~920 bytes */
    char *url = malloc(URL_MAX), *loc = malloc(URL_MAX), *part = NULL;
    if (!url || !loc) { free(url); free(loc); ksnprintf(rq->err, sizeof(rq->err), "out of memory"); return -1; }
    ksnprintf(url, URL_MAX, "%s", rq->url);
    int ret = -1;
    for (int hop = 0; hop <= MAX_HOPS; hop++) {
        struct sink s = { .rq = rq, .fd = -1 };
        mbedtls_sha256_init(&s.sha);
        mbedtls_sha256_starts(&s.sha, 0);
        if (rq->to_file) {
            free(part);
            part = malloc(strlen(rq->to_file) + 8);
            if (!part) { ksnprintf(rq->err, sizeof(rq->err), "out of memory"); mbedtls_sha256_free(&s.sha); break; }
            ksnprintf(part, strlen(rq->to_file) + 8, "%s.part", rq->to_file);
            char dir[256];
            ksnprintf(dir, sizeof(dir), "%s", rq->to_file);
            char *sl = strrchr(dir, '/');
            if (sl && sl != dir) { *sl = 0; vfs_mkdir_p(dir, 0755); }
            s.fd = vfs_open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (s.fd < 0) { ksnprintf(rq->err, sizeof(rq->err), "cannot write %s", part); mbedtls_sha256_free(&s.sha); break; }
        }
        rq->done = 0;
        free(rq->body); rq->body = NULL; rq->body_len = 0;
        int r = one_request(rq, url, loc, URL_MAX, &s);
        unsigned char sum[32];
        mbedtls_sha256_finish(&s.sha, sum);
        mbedtls_sha256_free(&s.sha);
        if (s.fd >= 0) vfs_close(s.fd);
        if (r == 1) {                                    /* redirect */
            if (s.fd >= 0) vfs_unlink(part);
            if (!strncmp(loc, "http", 4)) ksnprintf(url, URL_MAX, "%s", loc);
            else if (loc[0] == '/') {                     /* same host */
                const char *p = strstr(url, "://");
                const char *slash = p ? strchr(p + 3, '/') : NULL;
                size_t keep = slash ? (size_t)(slash - url) : strlen(url);
                char *nu = malloc(URL_MAX);
                if (!nu) break;
                ksnprintf(nu, URL_MAX, "%.*s%s", (int)keep, url, loc);
                ksnprintf(url, URL_MAX, "%s", nu);
                free(nu);
            } else { ksnprintf(rq->err, sizeof(rq->err), "a redirect the system cannot follow"); break; }
            if (hop == MAX_HOPS) ksnprintf(rq->err, sizeof(rq->err), "too many redirects");
            continue;
        }
        if (r < 0) { if (s.fd >= 0) vfs_unlink(part); break; }
        ksnprintf(rq->final_url, sizeof(rq->final_url), "%s", url);
        if (rq->sha256 && rq->sha256[0]) {
            char got[65];
            hex(sum, 32, got);
            if (strcasecmp(got, rq->sha256)) {
                ksnprintf(rq->err, sizeof(rq->err), "the download is damaged (checksum does not match)");
                LOGE("%s: SHA-256 %s, expected %s", url, got, rq->sha256);
                if (s.fd >= 0) vfs_unlink(part);
                break;
            }
        }
        if (rq->to_file) {
            vfs_unlink(rq->to_file);
            if (vfs_rename(part, rq->to_file) < 0) {
                ksnprintf(rq->err, sizeof(rq->err), "cannot store %s", rq->to_file);
                vfs_unlink(part);
                break;
            }
        }
        ret = 0;
        break;
    }
    if (ret < 0) {
        free(rq->body); rq->body = NULL; rq->body_len = 0;
        LOGW("%s %.120s failed: %s", rq->method ? rq->method : "GET", rq->url, rq->err);
    } else {
        LOGI("%s %.120s: %d, %lld bytes%s", rq->method ? rq->method : "GET", rq->url, rq->status, (long long)rq->done,
             rq->to_file ? "" : " (in memory)");
    }
    free(part);
    free(url);
    free(loc);
    return ret;
}

int https_sha256_file(const char *path, char out[65])
{
    int fd = vfs_open(path, O_RDONLY, 0);
    if (fd < 0) return -1;
    unsigned char *b = malloc(32768), sum[32];
    if (!b) { vfs_close(fd); return -1; }
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    ssize_t r;
    while ((r = vfs_read(fd, b, 32768)) > 0) mbedtls_sha256_update(&c, b, (size_t)r);
    mbedtls_sha256_finish(&c, sum);
    mbedtls_sha256_free(&c);
    vfs_close(fd);
    free(b);
    if (r < 0) return -1;
    hex(sum, 32, out);
    return 0;
}

/* ------------------------------------------------------------ jobs (gx.net) */

struct job {
    int id;
    struct https_req rq;
    char url[512], file[256], sha[65];
    char *method, *headers, *rbody, *ctype;          /* API requests: owned copies */
    volatile int state;
    volatile bool forgotten;          /* nobody wants the result: free it when it ends */
    struct job *next;
};
static struct job *jobs;
static int next_id = 1;
static kmutex_t jobs_lock;
static bool jobs_ready;

static void jlock(void) { if (!jobs_ready) { kmutex_init(&jobs_lock); jobs_ready = true; } kmutex_lock(&jobs_lock); }
static void junlock(void) { kmutex_unlock(&jobs_lock); }

static void job_task(void *arg)
{
    struct job *j = arg;
    int r = https_get(&j->rq);
    jlock();
    j->state = r == 0 ? HJ_DONE : HJ_FAILED;
    if (j->forgotten) {
        for (struct job **pp = &jobs; *pp; pp = &(*pp)->next) if (*pp == j) { *pp = j->next; break; }
        free(j->rq.body);
        free(j->method); free(j->headers); free(j->rbody); free(j->ctype);
        free(j);
        junlock();
        vTaskDelete(NULL);
    }
    junlock();
    struct gx_event ev = { .type = GXE_ASYNC, .id = (uint32_t)j->id, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "net");
    session_broadcast(&ev);
    vTaskDelete(NULL);
}

int https_job_start(const char *url, const char *to_file, const char *sha256, size_t max_body, const char *headers)
{
    struct job *j = calloc(1, sizeof(*j));
    if (!j) return -1;
    ksnprintf(j->url, sizeof(j->url), "%s", url);
    j->rq.url = j->url;
    if (to_file && *to_file) { ksnprintf(j->file, sizeof(j->file), "%s", to_file); j->rq.to_file = j->file; }
    if (headers && *headers) { j->headers = strdup(headers); j->rq.headers = j->headers; }
    if (sha256 && *sha256) { ksnprintf(j->sha, sizeof(j->sha), "%s", sha256); j->rq.sha256 = j->sha; }
    j->rq.max_body = max_body;
    j->rq.total = -1;
    jlock();
    j->id = next_id++;
    j->next = jobs;
    jobs = j;
    junlock();
    if (xTaskCreate(job_task, "https", 6144, j, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        ksnprintf(j->rq.err, sizeof(j->rq.err), "cannot start a download task");
        j->state = HJ_FAILED;
    }
    return j->id;
}

int https_job_request(const char *url, const char *method, const char *headers, const char *body, size_t body_len,
                      const char *content_type, size_t max_body)
{
    struct job *j = calloc(1, sizeof(*j));
    if (!j) return -1;
    ksnprintf(j->url, sizeof(j->url), "%s", url);
    j->rq.url = j->url;
    j->rq.max_body = max_body;
    j->rq.total = -1;
    j->rq.any_status = true;
    if (method) { j->method = strdup(method); j->rq.method = j->method; }
    if (headers && *headers) { j->headers = strdup(headers); j->rq.headers = j->headers; }
    if (body && body_len) {
        j->rbody = malloc(body_len);
        if (j->rbody) { memcpy(j->rbody, body, body_len); j->rq.req_body = j->rbody; j->rq.req_body_len = body_len; }
    }
    if (content_type) { j->ctype = strdup(content_type); j->rq.content_type = j->ctype; }
    jlock();
    j->id = next_id++;
    j->next = jobs;
    jobs = j;
    junlock();
    if (xTaskCreate(job_task, "https", 6144, j, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        ksnprintf(j->rq.err, sizeof(j->rq.err), "cannot start a request task");
        j->state = HJ_FAILED;
    }
    return j->id;
}

static struct job *find(int id) { for (struct job *j = jobs; j; j = j->next) if (j->id == id) return j; return NULL; }

bool https_job_status(int id, int *state, int64_t *done, int64_t *total, int *status, char *err, size_t errlen,
                      char **body, size_t *body_len)
{
    jlock();
    struct job *j = find(id);
    if (!j) { junlock(); return false; }
    if (state) *state = j->state;
    if (done) *done = j->rq.done;
    if (total) *total = j->rq.total;
    if (status) *status = j->rq.status;
    if (err && errlen) ksnprintf(err, errlen, "%s", j->rq.err);
    if (body) {
        *body = NULL;
        if (body_len) *body_len = 0;
        if (j->state == HJ_DONE && j->rq.body) {
            *body = malloc(j->rq.body_len + 1);
            if (*body) { memcpy(*body, j->rq.body, j->rq.body_len + 1); if (body_len) *body_len = j->rq.body_len; }
        }
    }
    junlock();
    return true;
}

void https_job_headers(int id, char *buf, size_t n)
{
    jlock();
    struct job *j = find(id);
    ksnprintf(buf, n, "%s", j && j->state != HJ_RUNNING ? j->rq.answer : "");
    junlock();
}

void https_job_cancel(int id)
{
    jlock();
    struct job *j = find(id);
    if (j) j->rq.cancel = true;
    junlock();
}

void https_job_forget(int id)
{
    jlock();
    for (struct job **pp = &jobs; *pp; pp = &(*pp)->next)
        if ((*pp)->id == id) {
            struct job *j = *pp;
            if (j->state == HJ_RUNNING) { j->rq.cancel = true; j->forgotten = true; break; }   /* freed when it ends */
            *pp = j->next;
            free(j->rq.body);
            free(j->method); free(j->headers); free(j->rbody); free(j->ctype);
            free(j);
            break;
        }
    junlock();
}
