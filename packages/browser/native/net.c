/*
 * GlyphexOS web engine: HTTP/1.1 client.
 *
 * - plain sockets (lwIP on the device, BSD sockets in gxsim) with connect,
 *   read and overall timeouts, and cancellation from the UI;
 * - HTTPS with mbedTLS (mbedtls_config.h): SNI, ALPN,
 *   certificates checked against /etc/ssl/certs/ca-certificates.crt, session
 *   resumption per host;
 * - keep-alive connection pool (4 idle connections), chunked transfer,
 *   gzip / deflate, up to 10 redirects;
 * - a cookie jar with third-party blocking, saved in
 *   ~/.config/org.glyphex.browser/cookies.txt unless private browsing is on;
 * - request headers that look like the browser named in the user agent
 *   (order and Sec-Fetch-* headers), plus DNT / Sec-GPC when asked for.
 */
#define LOG_TAG "web"
#include "web_internal.h"
#include <glyphex/paths.h>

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
#include <sys/stat.h>

#ifdef GLYPHEX_SIM
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#define closesocket close
#define LOGI(...) (fprintf(stderr, "[web] " __VA_ARGS__), fputc('\n', stderr))
#define LOGW LOGI
#define LOGE LOGI
#define LOGD(...) ((void)0)
static pthread_mutex_t net_mx = PTHREAD_MUTEX_INITIALIZER;
#define NLOCK() pthread_mutex_lock(&net_mx)
#define NUNLOCK() pthread_mutex_unlock(&net_mx)
static uint32_t now_ms(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000); }
#else
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/soc.h>
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#ifndef closesocket
#define closesocket lwip_close
#endif
static kmutex_t net_mx;
#define NLOCK() kmutex_lock(&net_mx)
#define NUNLOCK() kmutex_unlock(&net_mx)
static uint32_t now_ms(void) { return uptime_ms(); }
#endif

struct web_prefs g_prefs = {
    .user_agent = "Mozilla/5.0 (Linux; Android 14; K) AppleWebKit/537.36 (KHTML, like Gecko) "
                  "Chrome/143.0.0.0 Mobile Safari/537.36",
    .do_not_track = true,
    .block_third_party_cookies = true,
    .https_upgrade = true,
    .cookies = true,
    .javascript = true,
};

#define CA_PATH      "/etc/ssl/certs/ca-certificates.crt"
#define COOKIE_DIR   GX_CONFIG_DIR "/org.glyphex.browser"
#define COOKIE_PATH  COOKIE_DIR "/cookies.txt"
#define CONNECT_MS   15000
#define IDLE_MS      25000          /* no data for this long: give up */

/* ------------------------------------------------------------ TLS setup */

static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_x509_crt cacert;
static mbedtls_ssl_config tls_conf;
static bool tls_ready, tls_tried;
static int ncas;

/* insecure exceptions the user granted this session (certificate errors) */
static char insecure_hosts[8][128];

/* Entropy. The i.MX6SLL has no documented TRNG in this OS yet, so we gather
 * timing jitter: the cycle-exact time of many short, cache- and
 * interrupt-sensitive loops, plus the unique chip ID and uptime. Mixed
 * through mbedTLS's SHA-512 entropy pool and CTR-DRBG. */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
#ifdef GLYPHEX_SIM
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t r = fd >= 0 ? read(fd, output, len) : -1;
    if (fd >= 0) close(fd);
    *olen = r > 0 ? (size_t)r : 0;
    return 0;
#else
    static uint32_t mix = 0x6a09e667u;
    const struct soc_info *si = soc_info();
    for (size_t i = 0; i < len; i++) {
        uint8_t b = 0;
        for (int bit = 0; bit < 8; bit++) {
            uint64_t t0 = uptime_us();
            volatile uint32_t x = mix;
            for (int k = 0; k < 40 + (int)(mix & 31); k++) x = x * 1103515245u + 12345u + (uint32_t)k;
            uint64_t t1 = uptime_us();
            uint32_t d = (uint32_t)(t1 - t0) ^ (uint32_t)time_runtime_counter();
            b = (uint8_t)((b << 1) | ((d ^ (d >> 1) ^ (d >> 3)) & 1));
            mix = (mix << 5 | mix >> 27) ^ d ^ x;
        }
        output[i] = b ^ (uint8_t)(si->uid[i & 1] >> ((i & 3) * 8)) ^ (uint8_t)mix;
    }
    *olen = len;
    return 0;
#endif
}

mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)now_ms(); }

static int rng(void *ctx, unsigned char *out, size_t n)
{
    NLOCK();
    int r = mbedtls_ctr_drbg_random(ctx, out, n);
    NUNLOCK();
    return r;
}

int net_random(void *buf, size_t n)
{
    net_init();
    if (!tls_ready) {                          /* no DRBG: timing jitter (never for keys) */
        unsigned char *b = buf;
        for (size_t i = 0; i < n; i++) b[i] = (unsigned char)(rand() ^ (int)now_ms());
        return -1;
    }
    NLOCK();
    int r = mbedtls_ctr_drbg_random(&drbg, buf, n);
    NUNLOCK();
    return r ? -1 : 0;
}

static bool clock_valid(void)
{
    time_t t = time(NULL);
    return t > 1735689600;             /* after 2025-01-01: the RTC was set */
}

static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)ctx; (void)crt; (void)depth;
    if (!clock_valid()) *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

static void load_cas(void)
{
    int fd = open(CA_PATH, O_RDONLY);
    if (fd < 0) { LOGE("no certificate authorities: %s missing, HTTPS sites cannot be checked", CA_PATH); return; }
    struct buf b = { 0 };
    char tmp[4096];
    ssize_t r;
    while ((r = read(fd, tmp, sizeof(tmp))) > 0) buf_add(&b, tmp, (size_t)r);
    close(fd);
    if (!b.p) return;
    int bad = mbedtls_x509_crt_parse(&cacert, (const unsigned char *)b.p, b.len + 1);
    for (mbedtls_x509_crt *c = &cacert; c && c->raw.p; c = c->next) ncas++;
    LOGI("%d certificate authorities loaded (%d skipped)", ncas, bad > 0 ? bad : 0);
    buf_free(&b);
}

void net_init(void)
{
    if (tls_tried) return;
    tls_tried = true;
#ifndef GLYPHEX_SIM
    kmutex_init(&net_mx);
#endif
#ifndef GLYPHEX_SIM
    uint64_t t0 = uptime_us();
#endif
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_ssl_config_init(&tls_conf);
    {
        psa_status_t ps = psa_crypto_init();            /* TLS 1.3 runs on PSA crypto */
        if (ps != PSA_SUCCESS) LOGW("PSA crypto init failed (%d): TLS 1.3 unavailable", (int)ps);
    }
    static const char pers[] = "glyphex-web";
    int r = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)pers, sizeof(pers));
    if (r) { LOGE("random generator: seed failed (-0x%04x)", -r); return; }
    load_cas();
    mbedtls_ssl_config_defaults(&tls_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&tls_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls_conf, &cacert, NULL);
    mbedtls_ssl_conf_rng(&tls_conf, rng, &drbg);
    mbedtls_ssl_conf_verify(&tls_conf, verify_cb, NULL);
    static const char *alpn[] = { "http/1.1", NULL };
    mbedtls_ssl_conf_alpn_protocols(&tls_conf, alpn);
    mbedtls_ssl_conf_session_tickets(&tls_conf, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
    tls_ready = true;
    cookies_load();
#ifndef GLYPHEX_SIM
    LOGI("HTTPS ready in %lu ms (clock %s)", (unsigned long)((uptime_us() - t0) / 1000),
         clock_valid() ? "set" : "NOT set: certificate dates are not checked");
#endif
}

void web_allow_insecure(const char *host)
{
    for (int i = 0; i < 8; i++)
        if (!insecure_hosts[i][0] || !strcmp(insecure_hosts[i], host)) {
            snprintf(insecure_hosts[i], sizeof(insecure_hosts[i]), "%s", host);
            return;
        }
    snprintf(insecure_hosts[0], sizeof(insecure_hosts[0]), "%s", host);
}

static bool host_insecure(const char *host)
{
    for (int i = 0; i < 8; i++) if (insecure_hosts[i][0] && !strcmp(insecure_hosts[i], host)) return true;
    return false;
}

/* ------------------------------------------------------------ connections */

struct conn {
    int fd;
    bool tls, used, ssl_init;
    char host[256];
    int port;
    uint32_t idle_since;
    mbedtls_ssl_context ssl;
    volatile bool *cancel;
};

static struct conn *pool[4];

/* TLS sessions for resumption (saves a round trip and the key exchange) */
static struct { char host[128]; mbedtls_ssl_session s; bool ok; } sessions[6];
static int next_session;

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
    uint32_t t0 = now_ms();
    for (;;) {
        if (c->cancel && *c->cancel) return MBEDTLS_ERR_NET_RECV_FAILED;
        int w = wait_fd(c->fd, false, 500);
        if (w > 0) break;
        if (w < 0 && errno != EINTR) return MBEDTLS_ERR_NET_RECV_FAILED;
        if (now_ms() - t0 > IDLE_MS) return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    int r = (int)recv(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    if (r == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return r;
}

/* lwIP sockets are not newlib file descriptors: ioctl, not fcntl */
static void set_nonblock(int fd, bool on)
{
#ifdef GLYPHEX_SIM
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
#else
    int v = on ? 1 : 0;
    lwip_ioctl(fd, FIONBIO, &v);
#endif
}

static int tcp_connect(const char *host, int port, volatile bool *cancel, char *err, size_t errlen)
{
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    int r = getaddrinfo(host, ps, &hints, &res);
    if (r != 0 || !res) { snprintf(err, errlen, "Cannot find the server “%s” (DNS)", host); return -1; }
    int fd = -1;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        set_nonblock(fd, true);
        r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r < 0 && errno != EINPROGRESS) { closesocket(fd); fd = -1; continue; }
        uint32_t t0 = now_ms();
        int ok = r == 0;
        while (!ok) {
            if (cancel && *cancel) break;
            int w = wait_fd(fd, true, 300);
            if (w > 0) {
                int e = 0;
                socklen_t el = sizeof(e);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
                ok = e == 0 ? 1 : -1;
                break;
            }
            if (now_ms() - t0 > CONNECT_MS) break;
        }
        if (ok != 1) { closesocket(fd); fd = -1; continue; }
        set_nonblock(fd, false);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    freeaddrinfo(res);
    if (fd < 0) snprintf(err, errlen, cancel && *cancel ? "Stopped" : "The server “%s” does not answer", host);
    return fd;
}

static struct conn *conn_open(const char *host, int port, bool tls, volatile bool *cancel, char *err, size_t errlen)
{
    /* reuse an idle connection */
    NLOCK();
    for (int i = 0; i < 4; i++) {
        struct conn *c = pool[i];
        if (c && c->tls == tls && c->port == port && !strcmp(c->host, host)) {
            pool[i] = NULL;
            NUNLOCK();
            if (now_ms() - c->idle_since < 20000) { c->used = true; c->cancel = cancel; return c; }
            conn_close(c);
            NLOCK();
        }
    }
    NUNLOCK();
    struct conn *c = calloc(1, sizeof(*c));
    if (!c) { snprintf(err, errlen, "Out of memory"); return NULL; }
    c->fd = tcp_connect(host, port, cancel, err, errlen);
    if (c->fd < 0) { free(c); return NULL; }
    snprintf(c->host, sizeof(c->host), "%s", host);
    c->port = port;
    c->tls = tls;
    c->cancel = cancel;
    if (!tls) return c;
    if (!tls_ready) { snprintf(err, errlen, "HTTPS is not available (no random generator)"); conn_close(c); return NULL; }
    mbedtls_ssl_init(&c->ssl);
    c->ssl_init = true;
    mbedtls_ssl_setup(&c->ssl, &tls_conf);
    mbedtls_ssl_set_hostname(&c->ssl, host);
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    bool insecure = host_insecure(host);
    if (insecure) mbedtls_ssl_set_hs_authmode(&c->ssl, MBEDTLS_SSL_VERIFY_OPTIONAL);
    NLOCK();
    for (int i = 0; i < 6; i++)
        if (sessions[i].ok && !strcmp(sessions[i].host, host)) { mbedtls_ssl_set_session(&c->ssl, &sessions[i].s); break; }
    NUNLOCK();
    uint32_t t0 = now_ms();
    int r;
    while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        uint32_t fl = mbedtls_ssl_get_verify_result(&c->ssl);
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || (fl && fl != (uint32_t)-1 && !insecure)) {
            char why[96] = "";
            if (fl & MBEDTLS_X509_BADCERT_EXPIRED) snprintf(why, sizeof(why), "it has expired");
            else if (fl & MBEDTLS_X509_BADCERT_FUTURE) snprintf(why, sizeof(why), "it is not valid yet (check the date and time)");
            else if (fl & MBEDTLS_X509_BADCERT_CN_MISMATCH) snprintf(why, sizeof(why), "it belongs to another site");
            else if (fl & MBEDTLS_X509_BADCERT_NOT_TRUSTED) snprintf(why, sizeof(why), "it is not signed by a trusted authority");
            else snprintf(why, sizeof(why), "it could not be verified (flags 0x%lx)", (unsigned long)fl);
            snprintf(err, errlen, "CERT:The security certificate of %s is not valid: %s.", host, why);
        } else if (cancel && *cancel) {
            snprintf(err, errlen, "Stopped");
        } else {
            char e[80];
            mbedtls_strerror(r, e, sizeof(e));
            snprintf(err, errlen, "Secure connection to %s failed (%s)", host, e);
        }
        LOGW("TLS %s: %s", host, err);
        conn_close(c);
        return NULL;
    }
    LOGD("TLS %s: %s %s in %lu ms", host, mbedtls_ssl_get_version(&c->ssl), mbedtls_ssl_get_ciphersuite(&c->ssl),
         (unsigned long)(now_ms() - t0));
    (void)t0;
    NLOCK();
    int slot = -1;
    for (int i = 0; i < 6; i++) if (sessions[i].ok && !strcmp(sessions[i].host, host)) slot = i;
    if (slot < 0) { slot = next_session; next_session = (next_session + 1) % 6; }
    if (sessions[slot].ok) mbedtls_ssl_session_free(&sessions[slot].s);
    mbedtls_ssl_session_init(&sessions[slot].s);
    sessions[slot].ok = mbedtls_ssl_get_session(&c->ssl, &sessions[slot].s) == 0;
    snprintf(sessions[slot].host, sizeof(sessions[slot].host), "%s", host);
    NUNLOCK();
    return c;
}

static void conn_release(struct conn *c, bool reusable)
{
    if (!c) return;
    if (!reusable) { conn_close(c); return; }
    c->idle_since = now_ms();
    c->cancel = NULL;
    NLOCK();
    for (int i = 0; i < 4; i++) if (!pool[i]) { pool[i] = c; NUNLOCK(); return; }
    struct conn *old = pool[0];
    memmove(pool, pool + 1, sizeof(pool[0]) * 3);
    pool[3] = c;
    NUNLOCK();
    conn_close(old);
}

static int conn_write(struct conn *c, const char *b, size_t n)
{
    while (n > 0) {
        int r;
        if (c->tls) {
            r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)b, n);
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) continue;
        } else r = (int)send(c->fd, b, n, 0);
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

static int conn_read(struct conn *c, char *b, size_t n)
{
    if (c->tls) {
        for (;;) {
            int r = mbedtls_ssl_read(&c->ssl, (unsigned char *)b, n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_NET_CONN_RESET) return 0;
            return r;
        }
    }
    uint32_t t0 = now_ms();
    for (;;) {
        if (c->cancel && *c->cancel) return -1;
        int w = wait_fd(c->fd, false, 500);
        if (w > 0) break;
        if (w < 0 && errno != EINTR) return -1;
        if (now_ms() - t0 > IDLE_MS) return -2;
    }
    return (int)recv(c->fd, b, n, 0);
}

/* buffered reader on a connection */
struct rd { struct conn *c; char b[8192]; int pos, len; bool eof; };

static int rd_fill(struct rd *r)
{
    if (r->pos < r->len) return r->len - r->pos;
    r->pos = r->len = 0;
    int n = conn_read(r->c, r->b, sizeof(r->b));
    if (n <= 0) { r->eof = true; return n; }
    r->len = n;
    return n;
}

static int rd_line(struct rd *r, char *out, size_t n)
{
    size_t k = 0;
    for (;;) {
        if (r->pos >= r->len && rd_fill(r) <= 0) return k ? (int)k : -1;
        char ch = r->b[r->pos++];
        if (ch == '\n') break;
        if (ch != '\r' && k + 1 < n) out[k++] = ch;
    }
    out[k] = 0;
    return (int)k;
}

static int rd_bytes(struct rd *r, struct buf *out, size_t n, const struct http_req *rq, size_t total)
{
    while (n > 0) {
        if (r->pos >= r->len) {
            int f = rd_fill(r);
            if (f <= 0) return f == 0 ? -1 : f;
        }
        size_t k = (size_t)(r->len - r->pos);
        if (k > n) k = n;
        buf_add(out, r->b + r->pos, k);
        r->pos += (int)k;
        n -= k;
        if (rq->progress) rq->progress(rq->ctx, out->len, total);
        if (rq->cancel && *rq->cancel) return -1;
        if (out->len > (rq->max_bytes ? rq->max_bytes : 64u << 20)) return -3;
    }
    return 0;
}

/* ------------------------------------------------------------ cookies */

struct cookie {
    char *name, *value, *domain, *path;
    long long expires;            /* 0 = session */
    bool secure, host_only, http_only;
};
static struct cookie *jar;
static int njar, jar_cap;
static bool jar_dirty;

static void cookie_free(struct cookie *c) { free(c->name); free(c->value); free(c->domain); free(c->path); }

static bool domain_match(const char *host, const char *dom, bool host_only)
{
    if (!strcasecmp(host, dom)) return true;
    if (host_only) return false;
    size_t hl = strlen(host), dl = strlen(dom);
    return hl > dl && !strcasecmp(host + hl - dl, dom) && host[hl - dl - 1] == '.';
}

static void cookie_store_ex(const char *host, const char *path, const char *hdr, bool third_party, bool from_script)
{
    if (!g_prefs.cookies) return;
    if (third_party && g_prefs.block_third_party_cookies) return;
    char name[128], *val;
    const char *eq = strchr(hdr, '=');
    const char *semi = strchr(hdr, ';');
    if (!eq || (semi && semi < eq)) return;
    size_t nl = (size_t)(eq - hdr);
    if (nl == 0 || nl >= sizeof(name)) return;
    memcpy(name, hdr, nl);
    name[nl] = 0;
    trim_inplace(name);
    size_t vl = semi ? (size_t)(semi - eq - 1) : strlen(eq + 1);
    val = strndup(eq + 1, vl);
    char domain[256], cpath[512];
    snprintf(domain, sizeof(domain), "%s", host);
    bool host_only = true, secure = false, http_only = false;
    long long expires = 0;
    bool del = false;
    /* default path: the directory of the request path */
    snprintf(cpath, sizeof(cpath), "%s", path);
    char *q = strchr(cpath, '?'); if (q) *q = 0;
    char *sl = strrchr(cpath, '/'); if (sl && sl != cpath) *sl = 0; else strcpy(cpath, "/");
    for (const char *a = semi; a && *a; ) {
        a++;
        const char *e = strchr(a, ';');
        size_t al = e ? (size_t)(e - a) : strlen(a);
        char attr[300];
        snprintf(attr, sizeof(attr), "%.*s", (int)al, a);
        char *at = trim_inplace(attr);
        char *v = strchr(at, '=');
        if (v) { *v++ = 0; v = trim_inplace(v); }
        if (ci_eq(at, "domain") && v && *v) {
            if (*v == '.') v++;
            if (domain_match(host, v, false)) {
                char s1[256], s2[256];
                /* refuse cookies for a public suffix ("co.uk") */
                if (strcmp(site_of(v, s1, sizeof(s1)), v) == 0 || strchr(v, '.')) {
                    (void)s2;
                    snprintf(domain, sizeof(domain), "%s", v);
                    host_only = false;
                }
            } else { free(val); return; }
        } else if (ci_eq(at, "path") && v && *v == '/') snprintf(cpath, sizeof(cpath), "%s", v);
        else if (ci_eq(at, "secure")) secure = true;
        else if (ci_eq(at, "httponly")) http_only = true;
        else if (ci_eq(at, "max-age") && v) {
            long long ma = atoll(v);
            if (ma <= 0) del = true; else expires = (long long)time(NULL) + ma;
        } else if (ci_eq(at, "expires") && v && !expires) {
            /* "Wed, 21 Oct 2026 07:28:00 GMT" */
            static const char *mon = "JanFebMarAprMayJunJulAugSepOctNovDec";
            int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
            char m[4] = "";
            const char *p = strchr(v, ',');
            if (sscanf(p ? p + 1 : v, "%d%*[ -]%3s%*[ -]%d %d:%d:%d", &d, m, &y, &hh, &mm, &ss) >= 3) {
                const char *mp = strstr(mon, m);
                int mo = mp ? (int)(mp - mon) / 3 : 0;
                if (y < 100) y += 2000;
                /* days from civil (Howard Hinnant) */
                int yy = y - (mo < 2);
                int era = (yy >= 0 ? yy : yy - 399) / 400;
                int yoe = yy - era * 400;
                int doy = (153 * (mo + (mo > 1 ? -2 : 10)) + 2) / 5 + d - 1;
                int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
                long long days = (long long)era * 146097 + doe - 719468;
                expires = days * 86400 + hh * 3600 + mm * 60 + ss;
                if (expires <= (long long)time(NULL) && clock_valid()) del = true;
            }
        }
        a = e;
    }
    NLOCK();
    for (int i = 0; i < njar; i++) {
        struct cookie *c = &jar[i];
        if (!strcmp(c->name, name) && !strcasecmp(c->domain, domain) && !strcmp(c->path, cpath)) {
            if (from_script && c->http_only) { NUNLOCK(); free(val); return; }   /* scripts cannot replace them */
            cookie_free(c);
            jar[i] = jar[--njar];
            break;
        }
    }
    if (!del) {
        if (njar == jar_cap) {
            int nc = jar_cap ? jar_cap * 2 : 64;
            if (nc > 1000) {                                 /* full: drop the oldest */
                cookie_free(&jar[0]);
                memmove(jar, jar + 1, sizeof(*jar) * (size_t)--njar);
            } else {
                struct cookie *nj = realloc(jar, sizeof(*nj) * (size_t)nc);
                if (nj) { jar = nj; jar_cap = nc; }
            }
        }
        if (njar < jar_cap) {
            jar[njar++] = (struct cookie){ strdup(name), val, strdup(domain), strdup(cpath), expires, secure, host_only,
                                           http_only && !from_script };
            val = NULL;
        }
    }
    if (expires || del) jar_dirty = true;
    NUNLOCK();
    free(val);
}

static void cookie_store(const char *host, const char *path, const char *hdr, bool third_party)
{
    cookie_store_ex(host, path, hdr, third_party, false);
}

static void cookie_header_ex(const char *host, const char *path, bool https, struct buf *out, bool script);
static void cookie_header(const char *host, const char *path, bool https, struct buf *out)
{
    cookie_header_ex(host, path, https, out, false);
}

char *cookies_for_script(const char *url)
{
    struct url u;
    if (url_parse(url, &u) < 0 || !g_prefs.cookies) return strdup("");
    struct buf b = { 0 };
    cookie_header_ex(u.host, u.path, !strcmp(u.scheme, "https"), &b, true);
    return b.p ? b.p : strdup("");
}

char *cookies_for_request(const char *url)
{
    struct url u;
    if (url_parse(url, &u) < 0 || !g_prefs.cookies) return strdup("");
    struct buf b = { 0 };
    cookie_header_ex(u.host, u.path, !strcmp(u.scheme, "https"), &b, false);
    return b.p ? b.p : strdup("");
}

void cookie_store_header(const char *url, const char *set_cookie)
{
    struct url u;
    if (url_parse(url, &u) < 0) return;
    cookie_store_ex(u.host, u.path, set_cookie, false, false);
}

void cookie_set_from_script(const char *url, const char *line)
{
    struct url u;
    if (url_parse(url, &u) < 0) return;
    cookie_store_ex(u.host, u.path, line, false, true);
}

static void cookie_header_ex(const char *host, const char *path, bool https, struct buf *out, bool script)
{
    long long now = (long long)time(NULL);
    NLOCK();
    for (int i = 0; i < njar; i++) {
        struct cookie *c = &jar[i];
        if (c->expires && c->expires < now && clock_valid()) continue;
        if (c->secure && !https) continue;
        if (script && c->http_only) continue;
        if (!domain_match(host, c->domain, c->host_only)) continue;
        size_t pl = strlen(c->path);
        if (strncmp(path, c->path, pl) || (path[pl] && path[pl] != '/' && path[pl] != '?' && c->path[pl - 1] != '/'))
            continue;
        if (out->len) buf_adds(out, "; ");
        buf_adds(out, c->name);
        buf_addc(out, '=');
        buf_adds(out, c->value);
    }
    NUNLOCK();
}

void cookies_load(void)
{
    if (g_prefs.private_mode) return;
    FILE *f = fopen(COOKIE_PATH, "r");
    if (!f) return;
    char line[4200];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        char *fld[7];
        char *p = line;
        int k = 0;
        for (; k < 7 && p; k++) { fld[k] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        if (k < 7) continue;
        fld[6][strcspn(fld[6], "\r\n")] = 0;
        long long ex = atoll(fld[3]);
        if (ex && ex < (long long)time(NULL) && clock_valid()) continue;
        if (njar == jar_cap) {
            int nc = jar_cap ? jar_cap * 2 : 64;
            struct cookie *nj = realloc(jar, sizeof(*nj) * (size_t)nc);
            if (!nj) break;
            jar = nj; jar_cap = nc;
        }
        int fl = atoi(fld[4]);                        /* bit 0 secure, bit 1 HttpOnly */
        jar[njar++] = (struct cookie){ strdup(fld[5]), strdup(fld[6]), strdup(fld[0]), strdup(fld[2]), ex,
                                       (fl & 1) != 0, fld[1][0] == '1', (fl & 2) != 0 };
        n++;
    }
    fclose(f);
    LOGI("%d cookies loaded", n);
}

void cookies_save(void)
{
    if (!jar_dirty || g_prefs.private_mode) return;
    mkdir(GX_CONFIG_DIR, 0755);
    mkdir(COOKIE_DIR, 0755);
    FILE *f = fopen(COOKIE_PATH ".tmp", "w");
    if (!f) return;
    NLOCK();
    for (int i = 0; i < njar; i++) {
        struct cookie *c = &jar[i];
        if (!c->expires) continue;                      /* session cookies stay in memory */
        fprintf(f, "%s\t%d\t%s\t%lld\t%d\t%s\t%s\n", c->domain, c->host_only, c->path, c->expires,
                (c->secure ? 1 : 0) | (c->http_only ? 2 : 0), c->name,
                c->value);
    }
    jar_dirty = false;
    NUNLOCK();
    fclose(f);
    rename(COOKIE_PATH ".tmp", COOKIE_PATH);
}

void cookies_clear(void)
{
    NLOCK();
    for (int i = 0; i < njar; i++) cookie_free(&jar[i]);
    njar = 0;
    jar_dirty = false;
    NUNLOCK();
    unlink(COOKIE_PATH);
    for (int i = 0; i < 6; i++) if (sessions[i].ok) { mbedtls_ssl_session_free(&sessions[i].s); sessions[i].ok = false; }
}

int cookies_count(void) { return njar; }

/* ------------------------------------------------------------ decompression */

char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen,
                                                   int parse_header);

static char *inflate_body(const char *enc, const char *b, size_t n, size_t *out)
{
    int ol = 0;
    char *o = NULL;
    if (ci_eq(enc, "gzip") || ci_eq(enc, "x-gzip")) {
        if (n < 18 || (unsigned char)b[0] != 0x1f || (unsigned char)b[1] != 0x8b) return NULL;
        size_t p = 10;
        int fl = (unsigned char)b[3];
        if (fl & 4) { if (p + 2 > n) return NULL; p += 2 + ((unsigned char)b[p] | (unsigned char)b[p + 1] << 8); }
        if (fl & 8) while (p < n && b[p++]) {}
        if (fl & 16) while (p < n && b[p++]) {}
        if (fl & 2) p += 2;
        if (p >= n) return NULL;
        o = stbi_zlib_decode_malloc_guesssize_headerflag(b + p, (int)(n - p), (int)(n * 4 + 1024), &ol, 0);
    } else if (ci_eq(enc, "deflate")) {
        o = stbi_zlib_decode_malloc_guesssize_headerflag(b, (int)n, (int)(n * 4 + 1024), &ol, 1);
        if (!o) o = stbi_zlib_decode_malloc_guesssize_headerflag(b, (int)n, (int)(n * 4 + 1024), &ol, 0);
    }
    if (!o) return NULL;
    char *r = realloc(o, (size_t)ol + 1);
    if (!r) { free(o); return NULL; }
    r[ol] = 0;
    *out = (size_t)ol;
    return r;
}

/* ------------------------------------------------------------ data: URLs */

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

int data_url_decode(const char *url, struct http_resp *rs)
{
    memset(rs, 0, sizeof(*rs));
    const char *comma = strchr(url, ',');
    if (strncasecmp(url, "data:", 5) || !comma) { snprintf(rs->error, sizeof(rs->error), "bad data: URL"); return -1; }
    const char *meta = url + 5;
    size_t ml = (size_t)(comma - meta);
    bool b64 = ml >= 7 && ci_eqn(comma - 7, ";base64", 7);
    snprintf(rs->content_type, sizeof(rs->content_type), "%.*s", (int)(b64 ? ml - 7 : ml), meta);
    char *semi = strchr(rs->content_type, ';');
    if (semi) *semi = 0;
    if (!rs->content_type[0]) strcpy(rs->content_type, "text/plain");
    const char *d = comma + 1;
    size_t dl = strlen(d);
    if (b64) {
        rs->body = malloc(dl * 3 / 4 + 4);
        if (!rs->body) return -1;
        unsigned v = 0;
        int bits = 0;
        size_t o = 0;
        for (size_t i = 0; i < dl; i++) {
            int x = b64v((unsigned char)d[i]);
            if (x < 0) {
                if (d[i] == '%' && i + 2 < dl) {           /* %2B etc. inside base64 */
                    char h[3] = { d[i + 1], d[i + 2], 0 };
                    x = b64v((int)strtol(h, NULL, 16));
                    i += 2;
                    if (x < 0) continue;
                } else continue;
            }
            v = v << 6 | (unsigned)x;
            bits += 6;
            if (bits >= 8) { bits -= 8; rs->body[o++] = (char)(v >> bits); }
        }
        rs->body[o] = 0;
        rs->len = o;
    } else {
        rs->body = url_decode_dup(d, dl);
        rs->len = rs->body ? strlen(rs->body) : 0;
    }
    rs->status = 200;
    snprintf(rs->url, sizeof(rs->url), "data:");
    return rs->body ? 0 : -1;
}

/* ------------------------------------------------------------ requests */

static bool is_chrome_ua(void) { return strstr(g_prefs.user_agent, "Chrome/") != NULL; }

static void add_header_block(struct buf *h, const struct http_req *rq, const struct url *u, bool https,
                             bool navigate, bool third)
{
    const char *ua = g_prefs.user_agent;
    bool chrome = is_chrome_ua();
    bool mobile = strstr(ua, "Mobile") != NULL;
    if (chrome) {
        const char *v = strstr(ua, "Chrome/");
        int major = v ? atoi(v + 7) : 131;
        buf_printf(h, "sec-ch-ua: \"Chromium\";v=\"%d\", \"Not_A Brand\";v=\"24\", \"Google Chrome\";v=\"%d\"\r\n", major,
                   major);
        buf_printf(h, "sec-ch-ua-mobile: ?%d\r\n", mobile ? 1 : 0);
        buf_printf(h, "sec-ch-ua-platform: \"%s\"\r\n", strstr(ua, "Android") ? "Android" : strstr(ua, "Windows")
                   ? "Windows" : strstr(ua, "Mac OS") ? "macOS" : "Linux");
    }
    if (navigate) buf_adds(h, "Upgrade-Insecure-Requests: 1\r\n");
    buf_printf(h, "User-Agent: %s\r\n", ua);
    if (!(rq->headers && ci_str(rq->headers, "\naccept:")) && !(rq->headers && !strncasecmp(rq->headers, "accept:", 7)))
        buf_printf(h, "Accept: %s\r\n", rq->accept ? rq->accept
                   : "text/html,application/xhtml+xml,application/xml;q=0.9,image/apng,*/*;q=0.8");
    if (chrome && https) {
        buf_printf(h, "Sec-Fetch-Site: %s\r\n", !rq->referer ? "none" : third ? "cross-site" : "same-origin");
        buf_printf(h, "Sec-Fetch-Mode: %s\r\n", navigate ? "navigate" : rq->script ? (third ? "cors" : "same-origin") : "no-cors");
        if (navigate) buf_adds(h, "Sec-Fetch-User: ?1\r\n");
        buf_printf(h, "Sec-Fetch-Dest: %s\r\n", navigate ? "document" : rq->accept && strstr(rq->accept, "image")
                   ? "image" : rq->accept && strstr(rq->accept, "css") ? "style" : "empty");
    }
    if (rq->headers) buf_adds(h, rq->headers);
    if (rq->referer) {
        struct url r;
        if (url_parse(rq->referer, &r) == 0 && (!strcmp(r.scheme, "https") || !https)) {
            /* strict-origin: the origin only, never the path (privacy) */
            if (r.port && r.port != (strcmp(r.scheme, "https") ? 80 : 443))
                buf_printf(h, "Referer: %s://%s:%d/\r\n", r.scheme, r.host, r.port);
            else buf_printf(h, "Referer: %s://%s/\r\n", r.scheme, r.host);
        }
    }
    buf_adds(h, "Accept-Encoding: gzip, deflate\r\n");
    buf_adds(h, "Accept-Language: en-US,en;q=0.9\r\n");
    if (g_prefs.do_not_track) buf_adds(h, "DNT: 1\r\nSec-GPC: 1\r\n");
    (void)u;
}

static int fetch_once(const struct http_req *rq, const char *url, const char *method, struct http_resp *rs,
                      char *location, size_t locn, bool *retry_fresh)
{
    struct url u;
    if (url_parse(url, &u) < 0 || (strcmp(u.scheme, "http") && strcmp(u.scheme, "https"))) {
        snprintf(rs->error, sizeof(rs->error), "Not a web address: %s", url);
        return -1;
    }
    bool https = !strcmp(u.scheme, "https");
    bool third = rq->top_host && rq->top_host[0] && !same_site(u.host, rq->top_host);
    struct conn *c = conn_open(u.host, u.port, https, rq->cancel, rs->error, sizeof(rs->error));
    if (!c) return -1;
    bool reused = c->used;
    struct buf h = { 0 };
    buf_printf(&h, "%s %s HTTP/1.1\r\n", method, u.path);
    if (u.port != (https ? 443 : 80)) buf_printf(&h, "Host: %s:%d\r\n", u.host, u.port);
    else buf_printf(&h, "Host: %s\r\n", u.host);
    buf_adds(&h, "Connection: keep-alive\r\n");
    bool navigate = rq->accept == NULL;
    add_header_block(&h, rq, &u, https, navigate, third);
    if (!rq->no_cookies && g_prefs.cookies && !(third && g_prefs.block_third_party_cookies)) {
        struct buf ck = { 0 };
        cookie_header(u.host, u.path, https, &ck);
        if (ck.len) buf_printf(&h, "Cookie: %s\r\n", ck.p);
        buf_free(&ck);
    }
    bool has_body = !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH") ||
                    (rq->body && rq->body_len && strcmp(method, "GET") && strcmp(method, "HEAD"));
    if (has_body) {
        if (rq->content_type || !rq->script)
            buf_printf(&h, "Content-Type: %s\r\n", rq->content_type ? rq->content_type : "application/x-www-form-urlencoded");
        buf_printf(&h, "Content-Length: %lu\r\n", (unsigned long)rq->body_len);
        struct url o;
        if (rq->referer && url_parse(rq->referer, &o) == 0) buf_printf(&h, "Origin: %s://%s\r\n", o.scheme, o.host);
    }
    buf_adds(&h, "\r\n");
    int r = conn_write(c, h.p, h.len);
    buf_free(&h);
    if (r == 0 && has_body && rq->body_len) r = conn_write(c, rq->body, rq->body_len);
    if (r < 0) {
        conn_release(c, false);
        if (reused) { *retry_fresh = true; return -1; }
        snprintf(rs->error, sizeof(rs->error), "Connection to %s lost while sending", u.host);
        return -1;
    }
    struct rd *rd = malloc(sizeof(*rd));
    if (!rd) { conn_release(c, false); return -1; }
    rd->c = c; rd->pos = rd->len = 0; rd->eof = false;
    char line[4096];
    int status = 0;
    int ll;
    do {                                                  /* skip 100 Continue */
        ll = rd_line(rd, line, sizeof(line));
        if (ll < 0) break;
        if (sscanf(line, "HTTP/%*s %d", &status) != 1) status = 0;
        if (status == 100) while ((ll = rd_line(rd, line, sizeof(line))) > 0) {}
    } while (status == 100 && ll >= 0);
    if (status == 0) {
        free(rd);
        conn_release(c, false);
        if (reused) { *retry_fresh = true; return -1; }
        snprintf(rs->error, sizeof(rs->error), rq->cancel && *rq->cancel ? "Stopped" : "%s did not answer", u.host);
        return -1;
    }
    long long clen = -1;
    bool chunked = false, close_after = false;
    bool http10 = !strncmp(line, "HTTP/1.0", 8), keep_alive = false;   /* HTTP/1.0: closes unless keep-alive */
    char enc[32] = "";
    location[0] = 0;
    rs->content_type[0] = rs->charset[0] = 0;
    bool cf = false;
    struct buf hdrs = { 0 };
    free(rs->headers);
    rs->headers = NULL;
    while ((ll = rd_line(rd, line, sizeof(line))) > 0) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *v = trim_inplace(colon + 1);
        if (rq->script) {
            for (char *k = line; *k; k++) *k = (char)tolower((unsigned char)*k);
            buf_printf(&hdrs, "%s: %s\n", trim_inplace(line), v);
        }
        if (ci_eq(line, "content-length")) clen = atoll(v);
        else if (ci_eq(line, "transfer-encoding") && ci_str(v, "chunked")) chunked = true;
        else if (ci_eq(line, "connection") && ci_str(v, "close")) close_after = true;
        else if (ci_eq(line, "connection") && ci_str(v, "keep-alive")) keep_alive = true;
        else if (ci_eq(line, "content-encoding")) snprintf(enc, sizeof(enc), "%s", v);
        else if (ci_eq(line, "location")) snprintf(location, locn, "%s", v);
        else if (ci_eq(line, "set-cookie")) cookie_store(u.host, u.path, v, third);
        else if (ci_eq(line, "cf-mitigated") && ci_str(v, "challenge")) cf = true;
        else if (ci_eq(line, "content-type")) {
            snprintf(rs->content_type, sizeof(rs->content_type), "%s", v);
            char *cs = (char *)ci_str(rs->content_type, "charset=");
            if (cs) {
                char *val = cs + 8;
                if (*val == '"') val++;
                snprintf(rs->charset, sizeof(rs->charset), "%s", val);
                rs->charset[strcspn(rs->charset, "\";, ")] = 0;
            }
            char *semi = strchr(rs->content_type, ';');
            if (semi) *semi = 0;
            trim_inplace(rs->content_type);
            for (char *p = rs->content_type; *p; p++) *p = (char)tolower((unsigned char)*p);
        } else if (ci_eq(line, "content-disposition")) {
            const char *fn = ci_str(v, "filename=");
            if (fn) {
                fn += 9;
                if (*fn == '"') fn++;
                snprintf(rs->filename, sizeof(rs->filename), "%s", fn);
                rs->filename[strcspn(rs->filename, "\";")] = 0;
            }
        }
    }
    if (http10 && !keep_alive) close_after = true;
    rs->status = status;
    rs->https = https;
    rs->headers = hdrs.p;
    bool head_only = !strcmp(method, "HEAD") || status == 204 || status == 304;
    struct buf body = { 0 };
    int err = 0;
    if (!head_only) {
        if (chunked) {
            for (;;) {
                if (rd_line(rd, line, sizeof(line)) < 0) { err = -1; break; }
                long n = strtol(line, NULL, 16);
                if (n <= 0) { while (rd_line(rd, line, sizeof(line)) > 0) {} break; }
                if ((err = rd_bytes(rd, &body, (size_t)n, rq, 0)) < 0) break;
                rd_line(rd, line, sizeof(line));
            }
        } else if (clen >= 0) {
            err = rd_bytes(rd, &body, (size_t)clen, rq, (size_t)clen);
        } else {
            close_after = true;
            for (;;) {
                if (rd->pos >= rd->len && rd_fill(rd) <= 0) break;
                size_t k = (size_t)(rd->len - rd->pos);
                buf_add(&body, rd->b + rd->pos, k);
                rd->pos = rd->len;
                if (rq->progress) rq->progress(rq->ctx, body.len, 0);
                if ((rq->cancel && *rq->cancel) || body.len > (rq->max_bytes ? rq->max_bytes : 64u << 20)) { err = -1; break; }
            }
        }
    }
    free(rd);
    conn_release(c, err == 0 && !close_after);
    if (err < 0) {
        buf_free(&body);
        snprintf(rs->error, sizeof(rs->error), rq->cancel && *rq->cancel ? "Stopped"
                 : err == -3 ? "The file is too big" : "The connection to %s was interrupted", u.host);
        return -1;
    }
    if (enc[0] && !ci_eq(enc, "identity") && body.len) {
        size_t ol;
        char *d = inflate_body(enc, body.p, body.len, &ol);
        if (d) { buf_free(&body); body.p = d; body.len = body.cap = ol; }
        else LOGW("%s: could not decompress (%s)", url, enc);
    }
    rs->body = body.p ? body.p : strdup("");
    rs->len = body.len;
    if (cf || ((status == 403 || status == 503) && rs->body &&
               (strstr(rs->body, "challenge-platform") || strstr(rs->body, "cf-browser-verification") ||
                strstr(rs->body, "<title>Just a moment...</title>"))))
        rs->cf_challenge = true;
    return 0;
}

int http_fetch(const struct http_req *rq, struct http_resp *rs)
{
    net_init();
    memset(rs, 0, sizeof(*rs));
    if (!strncasecmp(rq->url, "data:", 5)) return data_url_decode(rq->url, rs);
    char url[2048], loc[2048];
    snprintf(url, sizeof(url), "%s", rq->url);
    const char *method = rq->method ? rq->method : "GET";
    uint32_t t0 = now_ms();
    for (int hop = 0; hop < 10; hop++) {
        bool retry = false;
        int r = fetch_once(rq, url, method, rs, loc, sizeof(loc), &retry);
        if (r < 0 && retry) r = fetch_once(rq, url, method, rs, loc, sizeof(loc), &retry);   /* stale keep-alive */
        if (r < 0) {
            if (!rs->error[0]) snprintf(rs->error, sizeof(rs->error), "Could not load %s", url);
            return -1;
        }
        snprintf(rs->url, sizeof(rs->url), "%s", url);
        if (rs->status >= 300 && rs->status < 400 && rs->status != 304 && loc[0] && !rq->no_redirect) {
            char next[2048];
            url_resolve(url, loc, next, sizeof(next));
            free(rs->body);
            rs->body = NULL;
            rs->len = 0;
            snprintf(url, sizeof(url), "%s", next);
            rs->redirects++;
            if (rs->status == 303 || ((rs->status == 301 || rs->status == 302) && !strcmp(method, "POST"))) method = "GET";
            continue;
        }
        LOGD("%s %s -> %d, %lu bytes in %lu ms", method, url, rs->status, (unsigned long)rs->len,
             (unsigned long)(now_ms() - t0));
        (void)t0;
        if (jar_dirty) cookies_save();
        return 0;
    }
    snprintf(rs->error, sizeof(rs->error), "Too many redirects");
    return -1;
}

void http_resp_free(struct http_resp *rs)
{
    free(rs->body);
    rs->body = NULL;
    rs->len = 0;
    free(rs->headers);
    rs->headers = NULL;
}

/* ------------------------------------------------------------ raw connections (WebSocket) */

struct conn *net_connect(const char *host, int port, bool tls, volatile bool *cancel, char *err, size_t errlen)
{
    net_init();
    struct conn *c = conn_open(host, port, tls, cancel, err, errlen);
    if (c) c->used = true;
    return c;
}

int net_send(struct conn *c, const void *b, size_t n) { return conn_write(c, b, n) < 0 ? -1 : 0; }

int net_recv(struct conn *c, void *b, size_t n, int ms)
{
    if (c->tls && mbedtls_ssl_get_bytes_avail(&c->ssl) == 0) {
        int w = wait_fd(c->fd, false, ms);
        if (w == 0) return 0;
        if (w < 0) return -1;
    } else if (!c->tls) {
        int w = wait_fd(c->fd, false, ms);
        if (w == 0) return 0;
        if (w < 0) return -1;
    }
    int r = conn_read(c, b, n);
    return r > 0 ? r : -1;
}

void net_close(struct conn *c) { conn_close(c); }
