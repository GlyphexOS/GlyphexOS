/*
 * Downloads: platform glue - threads, locks, time, TLS connections, files.
 * On the Kobo: FreeRTOS tasks and lwIP sockets; in gxsim: pthreads and the
 * host's sockets.
 */
#include "dl.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha1.h"
#include "mbedtls/platform_time.h"
#include "psa/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef GLYPHEX_SIM
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER, rng_mtx = PTHREAD_MUTEX_INITIALIZER;
void dl_lock(void) { pthread_mutex_lock(&mtx); }
void dl_unlock(void) { pthread_mutex_unlock(&mtx); }
static void rng_lock(void) { pthread_mutex_lock(&rng_mtx); }
static void rng_unlock(void) { pthread_mutex_unlock(&rng_mtx); }
uint32_t dl_now_ms(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000ull + tv.tv_usec / 1000); }
uint32_t dl_time(void) { return (uint32_t)time(NULL); }
void dl_sleep_ms(uint32_t ms) { usleep(ms * 1000); }
struct thr { void (*fn)(void *); void *arg; };
static void *thr_main(void *p) { struct thr t = *(struct thr *)p; free(p); t.fn(t.arg); return NULL; }
int dl_thread(void (*fn)(void *), const char *name, uint32_t stack, void *arg)
{
    (void)name; (void)stack;
    struct thr *t = malloc(sizeof(*t));
    if (!t) return -1;
    t->fn = fn; t->arg = arg;
    pthread_t th;
    if (pthread_create(&th, NULL, thr_main, t)) { free(t); return -1; }
    pthread_detach(th);
    return 0;
}
void dl_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[downloads] ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
int dl_mkdirs(const char *dir)
{
    char b[512];
    snprintf(b, sizeof(b), "%s", dir);
    for (char *p = b + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(b, 0755); *p = '/'; }
    mkdir(b, 0755);
    return 0;
}
void dl_keep_awake(void) {}
#include <glyphex/notify.h>
#include <glyphex/books.h>
void dl_notify(const char *title, const char *body, const char *action)
{
    notify_post(DL_APP_ID, "Downloads", title, body, action);
}
void dl_library_changed(void) {}
bool dl_wifi_up(void) { return true; }
int dl_sock_close(int fd) { return close(fd); }
int dl_sock_nonblock(int fd) { return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }
#else
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/soc.h>
#include <glyphex/vfs.h>
#include <glyphex/notify.h>
#include <glyphex/books.h>
#include <glyphex/runtime.h>
#include <glyphex/wifi.h>
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "FreeRTOS.h"
#include "task.h"
static kmutex_t mtx, rng_mtx;
static bool mtx_ready;
static void init_locks(void) { if (!mtx_ready) { kmutex_init(&mtx); kmutex_init(&rng_mtx); mtx_ready = true; } }
void dl_lock(void) { init_locks(); kmutex_lock(&mtx); }
void dl_unlock(void) { kmutex_unlock(&mtx); }
static void rng_lock(void) { init_locks(); kmutex_lock(&rng_mtx); }
static void rng_unlock(void) { kmutex_unlock(&rng_mtx); }
uint32_t dl_now_ms(void) { return uptime_ms(); }
uint32_t dl_time(void) { return time_wallclock() > 1700000000ull ? (uint32_t)time_wallclock() : 0; }
void dl_sleep_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
struct thr { void (*fn)(void *); void *arg; };
static void thr_main(void *p) { struct thr t = *(struct thr *)p; free(p); t.fn(t.arg); vTaskDelete(NULL); }
int dl_thread(void (*fn)(void *), const char *name, uint32_t stack, void *arg)
{
    struct thr *t = malloc(sizeof(*t));
    if (!t) return -1;
    t->fn = fn; t->arg = arg;
    if (xTaskCreate(thr_main, name, stack / 4, t, tskIDLE_PRIORITY + 2, NULL) != pdPASS) { free(t); return -1; }
    return 0;
}
void dl_log(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    klog(KLOG_INFO, "downloads", "%s", b);
}
int dl_mkdirs(const char *dir) { return vfs_mkdir_p(dir, 0755); }
void dl_keep_awake(void) { session_note_activity(); }
void dl_notify(const char *title, const char *body, const char *action)
{
    notify_post(DL_APP_ID, "Downloads", title, body, action);
}
void dl_library_changed(void) { books_notify("files"); }
bool dl_wifi_up(void) { struct wifi_status st; wifi_status(&st); return st.ip != 0; }
int dl_sock_close(int fd) { return lwip_close(fd); }
int dl_sock_nonblock(int fd) { u32_t on = 1; return lwip_ioctl(fd, FIONBIO, &on); }

/* timing jitter, as in the Browser and Matrix (no TRNG driver yet) */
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
#endif

/* ------------------------------------------------------------ files */

bool dl_exists(const char *path) { struct stat st; return stat(path, &st) == 0; }

int64_t dl_file_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    return (int64_t)st.st_size;
}

int dl_pwrite(int fd, const void *b, size_t n, int64_t off)
{
    if (off > 0x7fffffffLL) return -1;
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) return -1;
    const uint8_t *p = b;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) return -1;
        p += w; n -= (size_t)w;
    }
    return 0;
}

int dl_pread(int fd, void *b, size_t n, int64_t off)
{
    if (off > 0x7fffffffLL) return -1;
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) return -1;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (uint8_t *)b + got, n - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    if (got < n) memset((uint8_t *)b + got, 0, n - got);      /* past the end: never written */
    return (int)got;
}

char *dl_read_file(const char *path, size_t *len, size_t max)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap + 1);
    ssize_t r;
    while (b && (r = read(fd, b + n, cap - n)) > 0) {
        n += (size_t)r;
        if (n > max) { free(b); b = NULL; break; }
        if (n == cap) { char *nb = realloc(b, cap * 2 + 1); if (!nb) { free(b); b = NULL; break; } b = nb; cap *= 2; }
    }
    close(fd);
    if (!b) return NULL;
    b[n] = 0;
    if (len) *len = n;
    return b;
}

int dl_write_file(const char *path, const void *d, size_t n)
{
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    const uint8_t *p = d;
    size_t left = n;
    while (left) {
        ssize_t w = write(fd, p, left);
        if (w <= 0) { close(fd); unlink(tmp); return -1; }
        p += w; left -= (size_t)w;
    }
    close(fd);
    unlink(path);
    return rename(tmp, path);
}

/* ------------------------------------------------------------ hashing, randomness */

void dl_sha1(const void *d, size_t n, uint8_t out[20]) { mbedtls_sha1((const unsigned char *)d, n, out); }
void dl_sha1_start(struct dl_sha1_ctx *c)
{
    _Static_assert(sizeof(mbedtls_sha1_context) <= sizeof(c->opaque), "sha1 context");
    mbedtls_sha1_init((mbedtls_sha1_context *)c->opaque);
    mbedtls_sha1_starts((mbedtls_sha1_context *)c->opaque);
}
void dl_sha1_update(struct dl_sha1_ctx *c, const void *d, size_t n)
{ mbedtls_sha1_update((mbedtls_sha1_context *)c->opaque, (const unsigned char *)d, n); }
void dl_sha1_finish(struct dl_sha1_ctx *c, uint8_t out[20])
{ mbedtls_sha1_finish((mbedtls_sha1_context *)c->opaque, out); mbedtls_sha1_free((mbedtls_sha1_context *)c->opaque); }

#define CA_PATH "/etc/ssl/certs/ca-certificates.crt"
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_x509_crt cacert;
static mbedtls_ssl_config conf;
static bool tls_ready, tls_tried;

static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)ctx; (void)crt; (void)depth;
    if (time(NULL) < 1735689600) *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

/* the DRBG is shared by every thread (TLS handshakes, peer ids, the DHT): its own lock,
 * never dl_lock(), so it can be used by code that holds dl_lock() */
static int drbg_locked(void *ctx, unsigned char *out, size_t n)
{
    rng_lock();
    int r = mbedtls_ctr_drbg_random(ctx, out, n);
    rng_unlock();
    return r;
}

static void tls_init(void)       /* under rng_lock() */
{
    if (tls_tried) return;
    tls_tried = true;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_ssl_config_init(&conf);
    psa_crypto_init();
    static const char pers[] = "glyphex-downloads";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)pers, sizeof(pers))) {
        dl_log("random generator: seed failed");
        return;
    }
    size_t n;
    char *pem = dl_read_file(CA_PATH, &n, 2 << 20);
    if (pem) { mbedtls_x509_crt_parse(&cacert, (const unsigned char *)pem, n + 1); free(pem); }
    else dl_log("no certificate authorities (%s)", CA_PATH);
    mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &cacert, NULL);
    mbedtls_ssl_conf_rng(&conf, drbg_locked, &drbg);
    mbedtls_ssl_conf_verify(&conf, verify_cb, NULL);
    static const char *alpn[] = { "http/1.1", NULL };
    mbedtls_ssl_conf_alpn_protocols(&conf, alpn);
    tls_ready = true;
}

int dl_random(void *buf, size_t n)
{
    rng_lock();
    tls_init();
    int r = tls_ready ? 0 : -1;
    for (size_t off = 0; r == 0 && off < n; off += 1024)
        r = mbedtls_ctr_drbg_random(&drbg, (unsigned char *)buf + off, n - off > 1024 ? 1024 : n - off);
    rng_unlock();
    return r ? -1 : 0;
}

/* ------------------------------------------------------------ sockets */

int dl_resolve(const char *host, uint32_t *ip)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return -1;
    *ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return 0;
}

int dl_tcp_connect_nb(uint32_t ip, uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    dl_sock_nonblock(fd);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = ip;
    int r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    if (r < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN) { dl_sock_close(fd); return -1; }
    return fd;
}

int dl_sock_error(int fd)
{
    int e = 0;
    socklen_t l = sizeof(e);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) < 0) return -1;
    return e;
}

struct dl_conn {
    int fd;
    bool tls, ssl_init;
    uint32_t timeout_ms;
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
    struct dl_conn *c = ctx;
    if (wait_fd(c->fd, true, c->timeout_ms) <= 0) return MBEDTLS_ERR_NET_SEND_FAILED;
    int r = (int)send(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    return r;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    struct dl_conn *c = ctx;
    int w = wait_fd(c->fd, false, c->timeout_ms);
    if (w == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    int r = (int)recv(c->fd, b, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    if (r == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    return r;
}

struct dl_conn *dl_conn_open(const char *host, int port, bool tls, uint32_t timeout_ms, char *err, size_t errlen)
{
    uint32_t ip;
    if (dl_resolve(host, &ip) < 0) { snprintf(err, errlen, "cannot find %s (DNS)", host); return NULL; }
    int fd = dl_tcp_connect_nb(ip, (uint16_t)port);
    if (fd < 0) { snprintf(err, errlen, "cannot connect to %s", host); return NULL; }
    if (wait_fd(fd, true, timeout_ms) <= 0 || dl_sock_error(fd) != 0) {
        dl_sock_close(fd);
        snprintf(err, errlen, "%s does not answer", host);
        return NULL;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct dl_conn *c = calloc(1, sizeof(*c));
    if (!c) { dl_sock_close(fd); snprintf(err, errlen, "out of memory"); return NULL; }
    c->fd = fd;
    c->tls = tls;
    c->timeout_ms = timeout_ms;
    if (!tls) return c;
    rng_lock();
    tls_init();
    rng_unlock();
    if (!tls_ready) { snprintf(err, errlen, "no secure connections (random generator)"); dl_conn_close(c); return NULL; }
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
        dl_conn_close(c);
        return NULL;
    }
    return c;
}

int dl_conn_write(struct dl_conn *c, const void *b, size_t n)
{
    const unsigned char *p = b;
    while (n) {
        int r;
        if (c->tls) r = mbedtls_ssl_write(&c->ssl, p, n);
        else {
            if (wait_fd(c->fd, true, c->timeout_ms) <= 0) return -1;
            r = (int)send(c->fd, p, n, 0);
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        }
        if (c->tls && (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ)) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

int dl_conn_read(struct dl_conn *c, void *b, size_t n)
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
        int w = wait_fd(c->fd, false, c->timeout_ms);
        if (w <= 0) return -1;
        int r = (int)recv(c->fd, b, n, 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return r;
    }
}

void dl_conn_close(struct dl_conn *c)
{
    if (!c) return;
    if (c->ssl_init) { mbedtls_ssl_close_notify(&c->ssl); mbedtls_ssl_free(&c->ssl); }
    if (c->fd >= 0) dl_sock_close(c->fd);
    free(c);
}
