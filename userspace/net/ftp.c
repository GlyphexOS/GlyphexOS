/*
 * GlyphexOS - FTP server: the whole SD card over Wi-Fi (include/glyphex/ftp.h).
 *
 * RFC 959 with the extensions file managers use: PASV/EPSV and PORT, LIST,
 * NLST, MLSD/MLST, SIZE, MDTM, REST, APPE, RNFR/RNTO, MKD/RMD, DELE, UTF8,
 * and SITE GX for the GlyphexOS desktop program (settings, see site_gx).
 * Up to three computers at once, each in its own task. Any user name; the
 * password (setting ftp.password) is checked only if one is set. /dev and
 * /proc are hidden. Uploads into the library make the library rescan.
 *
 * The same file builds on a PC (GX_FTP_HOST, BSD sockets + pthreads, a
 * directory as the root) for tools/tests/ftp_test.sh.
 */
#define LOG_TAG "ftp"
#ifdef GX_FTP_HOST
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>
#define LOGI(...) (printf("ftp: " __VA_ARGS__), printf("\n"))
#define LOGW LOGI
#define LOGE LOGI
#define LOGD(...) ((void)0)
#define ksnprintf snprintf
static const char *host_root = ".";
static const char *cfg_password = "";
static int cfg_port = 2121;
#else
#include <glyphex/ftp.h>
#include <glyphex/wifi.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/books.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include <glyphex/runtime.h>
#include <glyphex/powermon.h>
#include <glyphex/kernel.h>
#include "lwip/sockets.h"
#include "FreeRTOS.h"
#include "task.h"
#endif

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS   3
#define CMD_MAX       1024
#define XFER_BUF      8192
#define IDLE_TIMEOUT_S 600

static volatile bool running, stop_req;
static volatile int nclients;
static int listen_fd = -1;
static unsigned long files_sent, files_received;
static uint32_t my_ip;                  /* host order, for PASV */

struct client {
    int  fd, data_fd, pasv_fd;
    struct sockaddr_in port_addr;       /* PORT target */
    bool logged_in, user_ok, binary;
    char cwd[512];
    char rnfr[512];
    long long rest;
    char user[64];
};

/* ------------------------------------------------------------ platform */

#ifdef GX_FTP_HOST
static void spawn(void (*fn)(void *), void *arg, const char *name)
{
    (void)name;
    pthread_t t;
    pthread_create(&t, NULL, (void *(*)(void *))fn, arg);
    pthread_detach(t);
}
static void real_path(const char *vpath, char *out, size_t n) { snprintf(out, n, "%s%s", host_root, vpath); }
static const char *password(void) { return cfg_password; }
static void library_changed(void) {}
static void upload_begin(void) {}
static void upload_end(void) {}
static void keep_awake(void) {}
#define closesocket close
#else
static void spawn(void (*fn)(void *), void *arg, const char *name)
{
    if (xTaskCreate(fn, name, 3072, arg, tskIDLE_PRIORITY + 2, NULL) != pdPASS)
        LOGE("cannot start %s", name);
}
static void real_path(const char *vpath, char *out, size_t n) { ksnprintf(out, n, "%s", vpath); }
static const char *password(void) { return config_get("ftp.password", ""); }
/* FTP use counts as using the reader: every command and every block of a
 * transfer resets the idle timer, so the reader never falls asleep (and
 * switches Wi-Fi off) in the middle of copying books. It sleeps the usual
 * time (power.sleep_after) after the computer's last command. Up to 0.9.2 a
 * long transfer was cut by the 10-minute auto sleep. */
static void keep_awake(void) { session_note_activity(); }
/* Files in ~/Books changed. The home manager is told (books_notify) once no
 * upload is running and nothing changed for LIB_QUIET_MS, so a batch of books
 * copied with FileZilla gives one rescan while the computer stays connected.
 * (Up to 0.4.7 the FTP task rescanned by itself only after the computer
 * disconnected, and nobody told the Library, which kept showing the old list.) */
#define LIB_QUIET_MS 2500
static volatile bool lib_dirty;
static volatile uint32_t lib_changed_at;
static volatile int uploads;
static void library_changed(void) { lib_changed_at = uptime_ms(); lib_dirty = true; }
static void upload_begin(void) { taskENTER_CRITICAL(); uploads++; taskEXIT_CRITICAL(); }
static void upload_end(void) { taskENTER_CRITICAL(); uploads--; taskEXIT_CRITICAL(); lib_changed_at = uptime_ms(); }
static void library_check(bool now)
{
    if (!lib_dirty || uploads > 0) return;
    if (!now && uptime_ms() - lib_changed_at < LIB_QUIET_MS) return;
    lib_dirty = false;
    books_notify("files");
}
#ifndef closesocket
#define closesocket lwip_close
#endif
#endif

/* ------------------------------------------------------------ helpers */

static void reply(struct client *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void reply(struct client *c, const char *fmt, ...)
{
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(b) - 3) n = (int)sizeof(b) - 3;
    b[n++] = '\r';
    b[n++] = '\n';
    send(c->fd, b, (size_t)n, 0);
}

static bool send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

/* Join cwd and arg into a normalised absolute virtual path. */
static void resolve(const struct client *c, const char *arg, char *out, size_t n)
{
    char tmp[1100];
    if (!arg || !*arg) snprintf(tmp, sizeof(tmp), "%s", c->cwd);
    else if (arg[0] == '/') snprintf(tmp, sizeof(tmp), "%s", arg);
    else snprintf(tmp, sizeof(tmp), "%s/%s", c->cwd, arg);
    /* normalise: split on '/', handle . and .. */
    char *parts[64];
    int np = 0;
    char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t && np < 64; t = strtok_r(NULL, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (np) np--; continue; }
        parts[np++] = t;
    }
    size_t l = 0;
    out[0] = 0;
    for (int i = 0; i < np && l + 2 < n; i++) l += (size_t)snprintf(out + l, n - l, "/%s", parts[i]);
    if (!np) snprintf(out, n, "/");
}

static bool hidden(const char *vpath)
{
    return !strncmp(vpath, "/dev", 4) && (vpath[4] == 0 || vpath[4] == '/') ? true :
           !strncmp(vpath, "/proc", 5) && (vpath[5] == 0 || vpath[5] == '/');
}

static bool in_library(const char *vpath)
{
#ifdef GX_FTP_HOST
    (void)vpath;
    return false;
#else
    char norm[VFS_PATH_MAX];      /* /home/reader/Books or the real /home/<user>/Books */
    if (vfs_normalize(vpath, norm, sizeof(norm)) < 0) return false;
    return !strncmp(norm, gx_books_dir(), strlen(gx_books_dir()));
#endif
}

/* ------------------------------------------------------------ data connections */

static void close_data(struct client *c)
{
    if (c->data_fd >= 0) { closesocket(c->data_fd); c->data_fd = -1; }
    if (c->pasv_fd >= 0) { closesocket(c->pasv_fd); c->pasv_fd = -1; }
}

static int open_pasv(struct client *c, int *port)
{
    close_data(c);
    c->port_addr.sin_port = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY), .sin_port = 0 };
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 1) < 0) { closesocket(fd); return -1; }
    socklen_t al = sizeof(a);
    getsockname(fd, (struct sockaddr *)&a, &al);
    *port = ntohs(a.sin_port);
    c->pasv_fd = fd;
    return 0;
}

static int data_connect(struct client *c)
{
    struct timeval tv = { .tv_sec = 20 };
    if (c->pasv_fd >= 0) {
        setsockopt(c->pasv_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        int fd = accept(c->pasv_fd, NULL, NULL);
        closesocket(c->pasv_fd);
        c->pasv_fd = -1;
        if (fd < 0) return -1;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        c->data_fd = fd;
        return 0;
    }
    if (c->port_addr.sin_port) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        if (connect(fd, (struct sockaddr *)&c->port_addr, sizeof(c->port_addr)) < 0) { closesocket(fd); return -1; }
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        c->data_fd = fd;
        return 0;
    }
    return -1;
}

/* ------------------------------------------------------------ listings */

static void fmt_time(time_t t, char *b, size_t n, bool mlsd)
{
    struct tm tm;
    gmtime_r(&t, &tm);
    if (mlsd) { strftime(b, n, "%Y%m%d%H%M%S", &tm); return; }
    static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    snprintf(b, n, "%s %2d %02d:%02d", mon[tm.tm_mon % 12], tm.tm_mday, tm.tm_hour, tm.tm_min);
    (void)mlsd;
}

static void do_list(struct client *c, const char *arg, int mode)   /* 0 LIST, 1 NLST, 2 MLSD */
{
    /* LIST options like "-la" are ignored */
    while (arg && *arg == '-') { while (*arg && *arg != ' ') arg++; while (*arg == ' ') arg++; }
    char vp[512], rp[600];
    resolve(c, arg, vp, sizeof(vp));
    real_path(vp, rp, sizeof(rp));
    struct stat st;
    if (hidden(vp) || stat(rp, &st) < 0) { reply(c, "550 No such directory"); close_data(c); return; }
    if (mode == 2 && !S_ISDIR(st.st_mode)) { reply(c, "501 Not a directory"); close_data(c); return; }
    reply(c, "150 Here comes the listing");
    if (data_connect(c) < 0) { reply(c, "425 Cannot open the data connection"); return; }
    char line[700], when[32];
    if (!S_ISDIR(st.st_mode)) {
        fmt_time(st.st_mtime, when, sizeof(when), mode == 2);
        const char *base = strrchr(vp, '/');
        int n = mode == 1 ? snprintf(line, sizeof(line), "%s\r\n", base + 1)
                          : snprintf(line, sizeof(line), "-rw-r--r-- 1 reader reader %lld %s %s\r\n",
                                     (long long)st.st_size, when, base + 1);
        send_all(c->data_fd, line, (size_t)n);
    } else {
        DIR *d = opendir(rp);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char cvp[800], crp[900];
            snprintf(cvp, sizeof(cvp), "%s%s%s", vp, strcmp(vp, "/") ? "/" : "", e->d_name);
            if (hidden(cvp)) continue;
            real_path(cvp, crp, sizeof(crp));
            struct stat cs;
            if (stat(crp, &cs) < 0) continue;
            bool dir = S_ISDIR(cs.st_mode);
            fmt_time(cs.st_mtime, when, sizeof(when), mode == 2);
            int n;
            if (mode == 1) n = snprintf(line, sizeof(line), "%s\r\n", e->d_name);
            else if (mode == 2)
                n = snprintf(line, sizeof(line), "type=%s;size=%lld;modify=%s;perm=%s; %s\r\n", dir ? "dir" : "file",
                             (long long)cs.st_size, when, dir ? "flcdmpe" : "adfrw", e->d_name);
            else
                n = snprintf(line, sizeof(line), "%s 1 reader reader %10lld %s %s\r\n", dir ? "drwxr-xr-x" : "-rw-r--r--",
                             (long long)cs.st_size, when, e->d_name);
            if (n > 0 && !send_all(c->data_fd, line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1))) break;
        }
        if (d) closedir(d);
    }
    close_data(c);
    reply(c, "226 Listing sent");
}

/* ------------------------------------------------------------ transfers */

static void do_retr(struct client *c, const char *arg)
{
    char vp[512], rp[600];
    resolve(c, arg, vp, sizeof(vp));
    real_path(vp, rp, sizeof(rp));
    struct stat st;
    int fd = hidden(vp) || stat(rp, &st) < 0 || S_ISDIR(st.st_mode) ? -1 : open(rp, O_RDONLY);
    if (fd < 0) { reply(c, "550 Cannot open %s", vp); close_data(c); return; }
    if (c->rest > 0 && lseek(fd, (off_t)c->rest, SEEK_SET) < 0) { close(fd); reply(c, "554 Bad restart position"); close_data(c); return; }
    c->rest = 0;
    reply(c, "150 Sending %s (%lld bytes)", vp, (long long)st.st_size);
    if (data_connect(c) < 0) { close(fd); reply(c, "425 Cannot open the data connection"); return; }
    char *buf = malloc(XFER_BUF);
    bool ok = buf != NULL;
    long long total = 0;
    while (ok) {
        ssize_t r = read(fd, buf, XFER_BUF);
        if (r < 0) { ok = false; break; }
        if (r == 0) break;
        if (!send_all(c->data_fd, buf, (size_t)r)) ok = false;
        total += r;
        keep_awake();
    }
    free(buf);
    close(fd);
    close_data(c);
    if (ok) { files_sent++; reply(c, "226 Done (%lld bytes)", total); LOGI("sent %s (%lld bytes)", vp, total); }
    else reply(c, "426 Transfer aborted");
}

static void do_stor(struct client *c, const char *arg, bool append)
{
    char vp[512], rp[600];
    resolve(c, arg, vp, sizeof(vp));
    real_path(vp, rp, sizeof(rp));
    if (hidden(vp)) { reply(c, "550 Not allowed"); close_data(c); return; }
    int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : (c->rest > 0 ? 0 : O_TRUNC));
    int fd = open(rp, flags, 0644);
    if (fd < 0) { reply(c, "550 Cannot create %s", vp); close_data(c); return; }
    if (c->rest > 0 && !append) lseek(fd, (off_t)c->rest, SEEK_SET);
    c->rest = 0;
    reply(c, "150 Ready for %s", vp);
    if (data_connect(c) < 0) { close(fd); reply(c, "425 Cannot open the data connection"); return; }
    bool lib = in_library(vp);
    if (lib) upload_begin();
    char *buf = malloc(XFER_BUF);
    bool ok = buf != NULL;
    long long total = 0;
    while (ok) {
        ssize_t r = recv(c->data_fd, buf, XFER_BUF, 0);
        if (r < 0) { ok = false; break; }
        if (r == 0) break;
        if (write(fd, buf, (size_t)r) != r) { ok = false; break; }
        total += r;
        keep_awake();
    }
    free(buf);
    if (close(fd) < 0) ok = false;
    close_data(c);
    if (lib) upload_end();
    if (ok) {
        files_received++;
        reply(c, "226 Stored (%lld bytes)", total);
        LOGI("received %s (%lld bytes)", vp, total);
        if (in_library(vp)) library_changed();
    } else {
        reply(c, "451 Transfer failed (disk full or connection lost)");
        LOGW("upload of %s failed after %lld bytes", vp, total);
    }
}

/* ------------------------------------------------------------ the session */

/* ------------------------------------------------------------ SITE GX (0.14)
 *
 * What the GlyphexOS desktop program asks over Wi-Fi besides files:
 *   SITE GX INFO              version, user, home folder, battery (key=value lines)
 *   SITE GX GET <key>         a setting's value
 *   SITE GX SET <key> <value> change a setting, applied at once like in Settings
 *                             (writing /etc/glyphex.conf over FTP is not: the
 *                             running system writes its own copy over it)
 *   SITE GX RESCAN            the library looks at its files again
 * Changing settings needs a password on the FTP server: without one anybody
 * in the network could switch the lock or the VPN. SET ftp.password works
 * without one, so the desktop program can set the first password. */
#ifdef GX_FTP_HOST
static void site_gx(struct client *c, const char *a) { (void)a; reply(c, "502 SITE GX is not here"); }
#else
static void site_gx(struct client *c, const char *a)
{
    if (!strncasecmp(a, "INFO", 4)) {
        char b[700];
        struct pm_status ps;
        int pct = powermon_status(&ps) ? ps.percent : -1;
        ksnprintf(b, sizeof(b), "200-GlyphexOS\r\n version=%s\r\n user=%s\r\n home=%s\r\n battery=%d\r\n password=%d\r\n200 End\r\n",
                  GLYPHEX_VERSION, config_get("system.user", "reader"), gx_home(), pct, password()[0] ? 1 : 0);
        send_all(c->fd, b, strlen(b));
    } else if (!strncasecmp(a, "GET ", 4)) {
        char v[640];
        if (settings_find(a + 4) && settings_get(a + 4, v, sizeof(v)) && !(settings_find(a + 4)->flags & SETTING_SECRET)) reply(c, "200 %s", v);
        else reply(c, "550 No such setting");
    } else if (!strncasecmp(a, "SET ", 4)) {
        char key[96], err[160] = "";
        const char *sp = strchr(a + 4, ' ');
        const char *val = sp ? sp + 1 : "";
        size_t kl = sp ? (size_t)(sp - (a + 4)) : strlen(a + 4);
        if (kl >= sizeof(key)) { reply(c, "501 Key too long"); return; }
        memcpy(key, a + 4, kl);
        key[kl] = 0;
        if (!password()[0] && strcmp(key, "ftp.password")) {
            reply(c, "530 Set a password for the FTP server first: changing settings over Wi-Fi needs one");
            return;
        }
        if (settings_set(key, val, err, sizeof(err)) < 0) reply(c, "550 %s", err);
        else { LOGI("%s changed %s over Wi-Fi", c->user, key); reply(c, "200 %s changed", key); }
    } else if (!strncasecmp(a, "RESCAN", 6)) {
        books_notify("files");
        reply(c, "200 The library looks again");
    } else reply(c, "501 SITE GX: INFO, GET, SET, RESCAN");
}
#endif

static void client_task(void *arg)
{
    struct client *c = arg;
    char *cmd = malloc(CMD_MAX);
    size_t have = 0;
    struct timeval tv = { .tv_sec = IDLE_TIMEOUT_S };
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    reply(c, "220 GlyphexOS FTP server ready");
    while (cmd && !stop_req) {
        ssize_t r = recv(c->fd, cmd + have, CMD_MAX - 1 - have, 0);
        if (r <= 0) break;
        keep_awake();
        have += (size_t)r;
        cmd[have] = 0;
        char *nl;
        while ((nl = strstr(cmd, "\n"))) {
            *nl = 0;
            if (nl > cmd && nl[-1] == '\r') nl[-1] = 0;
            char *line = cmd, *argp = strchr(line, ' ');
            if (argp) { *argp++ = 0; while (*argp == ' ') argp++; } else argp = "";
            for (char *p = line; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
            const char *v = line;
            char vp[512], rp[600];
            struct stat st;
            if (!strcmp(v, "USER")) {
                snprintf(c->user, sizeof(c->user), "%s", argp);
                c->user_ok = true;
                if (!password()[0]) { c->logged_in = true; reply(c, "230 Welcome (no password set)"); }
                else reply(c, "331 Password please");
            } else if (!strcmp(v, "PASS")) {
                if (!c->user_ok) reply(c, "503 USER first");
                else if (!password()[0] || !strcmp(argp, password())) { c->logged_in = true; reply(c, "230 Logged in"); LOGI("%s logged in", c->user); }
                else { reply(c, "530 Wrong password"); LOGW("wrong password for '%s'", c->user); }
            } else if (!strcmp(v, "QUIT")) { reply(c, "221 Bye"); break; }
            else if (!strcmp(v, "NOOP")) reply(c, "200 OK");
            else if (!strcmp(v, "SYST")) reply(c, "215 UNIX Type: L8");
            else if (!strcmp(v, "FEAT")) {
                const char *f = "211-Features:\r\n PASV\r\n EPSV\r\n SIZE\r\n MDTM\r\n REST STREAM\r\n MLST type*;size*;modify*;perm*;\r\n UTF8\r\n211 End\r\n";
                send_all(c->fd, f, strlen(f));
            } else if (!strcmp(v, "OPTS")) reply(c, "200 OK");
            else if (!c->logged_in) reply(c, "530 Please log in");
            else if (!strcmp(v, "PWD") || !strcmp(v, "XPWD")) reply(c, "257 \"%s\"", c->cwd);
            else if (!strcmp(v, "CWD") || !strcmp(v, "XCWD") || !strcmp(v, "CDUP")) {
                resolve(c, !strcmp(v, "CDUP") ? ".." : argp, vp, sizeof(vp));
                real_path(vp, rp, sizeof(rp));
                if (!hidden(vp) && stat(rp, &st) == 0 && S_ISDIR(st.st_mode)) {
                    snprintf(c->cwd, sizeof(c->cwd), "%s", vp);
                    reply(c, "250 Now in %s", vp);
                } else reply(c, "550 No such directory");
            } else if (!strcmp(v, "TYPE")) { c->binary = argp[0] != 'A' && argp[0] != 'a'; reply(c, "200 Type set"); }
            else if (!strcmp(v, "MODE") || !strcmp(v, "STRU")) reply(c, "200 OK");
            else if (!strcmp(v, "PASV")) {
                int port;
                if (open_pasv(c, &port) < 0) reply(c, "425 Cannot listen");
                else {
                    uint32_t ip = my_ip;
                    if (!ip) {                     /* the address the client reached us on */
                        struct sockaddr_in a; socklen_t al = sizeof(a);
                        getsockname(c->fd, (struct sockaddr *)&a, &al);
                        ip = ntohl(a.sin_addr.s_addr);
                    }
                    reply(c, "227 Entering Passive Mode (%u,%u,%u,%u,%d,%d)", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 255),
                          (unsigned)((ip >> 8) & 255), (unsigned)(ip & 255), port >> 8, port & 255);
                }
            } else if (!strcmp(v, "EPSV")) {
                int port;
                if (open_pasv(c, &port) < 0) reply(c, "425 Cannot listen");
                else reply(c, "229 Entering Extended Passive Mode (|||%d|)", port);
            } else if (!strcmp(v, "PORT")) {
                unsigned h1, h2, h3, h4, p1, p2;
                if (sscanf(argp, "%u,%u,%u,%u,%u,%u", &h1, &h2, &h3, &h4, &p1, &p2) == 6) {
                    close_data(c);
                    memset(&c->port_addr, 0, sizeof(c->port_addr));
                    c->port_addr.sin_family = AF_INET;
                    c->port_addr.sin_addr.s_addr = htonl(h1 << 24 | h2 << 16 | h3 << 8 | h4);
                    c->port_addr.sin_port = htons((uint16_t)(p1 << 8 | p2));
                    reply(c, "200 PORT OK");
                } else reply(c, "501 Bad PORT");
            } else if (!strcmp(v, "LIST")) do_list(c, argp, 0);
            else if (!strcmp(v, "NLST")) do_list(c, argp, 1);
            else if (!strcmp(v, "MLSD")) do_list(c, argp, 2);
            else if (!strcmp(v, "MLST")) {
                resolve(c, argp, vp, sizeof(vp));
                real_path(vp, rp, sizeof(rp));
                if (hidden(vp) || stat(rp, &st) < 0) reply(c, "550 Not found");
                else {
                    char when[32];
                    fmt_time(st.st_mtime, when, sizeof(when), true);
                    reply(c, "250-Listing\r\n type=%s;size=%lld;modify=%s; %s\r\n250 End", S_ISDIR(st.st_mode) ? "dir" : "file",
                          (long long)st.st_size, when, vp);
                }
            } else if (!strcmp(v, "SIZE") || !strcmp(v, "MDTM")) {
                resolve(c, argp, vp, sizeof(vp));
                real_path(vp, rp, sizeof(rp));
                if (hidden(vp) || stat(rp, &st) < 0 || S_ISDIR(st.st_mode)) reply(c, "550 Not a file");
                else if (v[0] == 'S') reply(c, "213 %lld", (long long)st.st_size);
                else { char when[32]; fmt_time(st.st_mtime, when, sizeof(when), true); reply(c, "213 %s", when); }
            } else if (!strcmp(v, "REST")) { c->rest = atoll(argp); reply(c, "350 Restarting at %lld", c->rest); }
            else if (!strcmp(v, "RETR")) do_retr(c, argp);
            else if (!strcmp(v, "STOR")) do_stor(c, argp, false);
            else if (!strcmp(v, "APPE")) do_stor(c, argp, true);
            else if (!strcmp(v, "DELE")) {
                resolve(c, argp, vp, sizeof(vp)); real_path(vp, rp, sizeof(rp));
                if (!hidden(vp) && unlink(rp) == 0) { reply(c, "250 Deleted"); if (in_library(vp)) library_changed(); }
                else reply(c, "550 Cannot delete");
            } else if (!strcmp(v, "MKD") || !strcmp(v, "XMKD")) {
                resolve(c, argp, vp, sizeof(vp)); real_path(vp, rp, sizeof(rp));
                if (!hidden(vp) && mkdir(rp, 0755) == 0) reply(c, "257 \"%s\" created", vp); else reply(c, "550 Cannot create");
            } else if (!strcmp(v, "RMD") || !strcmp(v, "XRMD")) {
                resolve(c, argp, vp, sizeof(vp)); real_path(vp, rp, sizeof(rp));
                if (!hidden(vp) && strcmp(vp, "/") && rmdir(rp) == 0) reply(c, "250 Removed"); else reply(c, "550 Cannot remove (not empty?)");
            } else if (!strcmp(v, "RNFR")) {
                resolve(c, argp, vp, sizeof(vp)); real_path(vp, rp, sizeof(rp));
                if (!hidden(vp) && stat(rp, &st) == 0) { snprintf(c->rnfr, sizeof(c->rnfr), "%s", vp); reply(c, "350 Ready"); }
                else reply(c, "550 Not found");
            } else if (!strcmp(v, "RNTO")) {
                char from[600];
                resolve(c, argp, vp, sizeof(vp)); real_path(vp, rp, sizeof(rp));
                real_path(c->rnfr, from, sizeof(from));
                if (c->rnfr[0] && !hidden(vp) && rename(from, rp) == 0) {
                    reply(c, "250 Renamed");
                    if (in_library(vp) || in_library(c->rnfr)) library_changed();
                } else reply(c, "550 Cannot rename");
                c->rnfr[0] = 0;
            } else if (!strcmp(v, "ABOR")) { close_data(c); reply(c, "226 Aborted"); }
            else if (!strcmp(v, "SITE") && !strncasecmp(argp, "GX ", 3)) site_gx(c, argp + 3);
            else if (!strcmp(v, "SITE") || !strcmp(v, "ALLO")) reply(c, "202 Not needed");
            else reply(c, "502 %s is not supported", v);
            size_t used = (size_t)(nl + 1 - cmd);
            memmove(cmd, nl + 1, have - used + 1);
            have -= used;
        }
        if (have >= CMD_MAX - 1) have = 0;     /* overlong line: drop it */
    }
    close_data(c);
    closesocket(c->fd);
    free(cmd);
    free(c);
    nclients--;
    LOGI("computer disconnected (%d still connected)", nclients);
#ifndef GX_FTP_HOST
    vTaskDelete(NULL);
#endif
}

static void server_task(void *arg)
{
    (void)arg;
    int port = 21;
#ifdef GX_FTP_HOST
    port = cfg_port;
#else
    port = config_get_int("ftp.port", 21);
#endif
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY), .sin_port = htons((uint16_t)port) };
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 2) < 0) {
        LOGE("cannot listen on port %d (errno %d)", port, errno);
        if (fd >= 0) closesocket(fd);
        running = false;
#ifndef GX_FTP_HOST
        vTaskDelete(NULL);
#endif
        return;
    }
    listen_fd = fd;
    LOGI("listening on port %d%s", port, password()[0] ? " (password set)" : " (no password)");
    struct timeval tv = { .tv_sec = 1 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (!stop_req) {
        struct sockaddr_in peer;
        socklen_t pl = sizeof(peer);
        int cfd = accept(fd, (struct sockaddr *)&peer, &pl);
#ifndef GX_FTP_HOST
        library_check(false);
#endif
        if (cfd < 0) continue;
        uint32_t pip = ntohl(peer.sin_addr.s_addr);
        if (nclients >= MAX_CLIENTS) {
            const char *m = "421 Too many connections\r\n";
            send(cfd, m, strlen(m), 0);
            closesocket(cfd);
            continue;
        }
        struct client *c = calloc(1, sizeof(*c));
        if (!c) { closesocket(cfd); continue; }
        c->fd = cfd; c->data_fd = -1; c->pasv_fd = -1; c->binary = true;
        strcpy(c->cwd, "/");
        nclients++;
        LOGI("computer %u.%u.%u.%u connected", (unsigned)(pip >> 24), (unsigned)((pip >> 16) & 255),
             (unsigned)((pip >> 8) & 255), (unsigned)(pip & 255));
        spawn(client_task, c, "ftp-client");
    }
    closesocket(fd);
    listen_fd = -1;
    running = false;
#ifndef GX_FTP_HOST
    library_check(true);
#endif
    LOGI("stopped");
#ifndef GX_FTP_HOST
    vTaskDelete(NULL);
#endif
}

static void ftp_start(uint32_t ip)
{
    if (running) return;
    my_ip = ip;
    stop_req = false;
    running = true;
    spawn(server_task, NULL, "ftpd");
}

static void ftp_stop(void)
{
    if (!running) return;
    stop_req = true;                          /* the server notices within a second */
}

bool ftp_running(void) { return running && !stop_req; }
int ftp_clients(void) { return nclients; }
unsigned long ftp_files_sent(void) { return files_sent; }
unsigned long ftp_files_received(void) { return files_received; }

#ifdef GX_FTP_HOST
int main(int argc, char **argv)
{
    if (argc > 1) host_root = argv[1];
    if (argc > 2) cfg_port = atoi(argv[2]);
    if (argc > 3) cfg_password = argv[3];
    ftp_start(0x7f000001);
    for (;;) pause();
}
#else
/* ------------------------------------------------------------ policy (settings + Wi-Fi) */

void ftp_init(void)
{
    LOGI("FTP server: mode %s, switch %s, %s", config_get("ftp.mode", "follow"),
         config_get_bool("ftp.enabled", true) ? "on" : "off", password()[0] ? "password set" : "no password");
}

void ftp_wifi_switched(bool on)
{
    const char *m = config_get("ftp.mode", "follow");
    bool cur = config_get_bool("ftp.enabled", true);
    bool want = cur;
    if (!strcmp(m, "follow")) want = on;
    else if (!strcmp(m, "stay_off") && !on) want = false;
    if (want != cur) {
        char err[64];
        settings_set("ftp.enabled", want ? "1" : "0", err, sizeof(err));   /* applies and tells the UI */
    } else {
        ftp_policy_update();
    }
}

void ftp_policy_update(void)
{
    const char *m = config_get("ftp.mode", "follow");
    bool want = strcmp(m, "never") && (config_get_bool("ftp.enabled", true) || !strcmp(m, "always"));
    struct wifi_status w;
    wifi_status(&w);
    if (want && w.state == WIFI_CONNECTED) {
        if (!running || stop_req) { while (running && stop_req) msleep(50); ftp_start(w.ip); }
        else my_ip = w.ip;
    } else if (running) {
        LOGI("stopping (%s)", !want ? "switched off" : "Wi-Fi not connected");
        ftp_stop();
    }
}
#endif
