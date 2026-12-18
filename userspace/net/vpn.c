/*
 * GlyphexOS - VPN (include/glyphex/vpn.h, docs/vpn.md).
 *
 * WireGuard as an lwIP interface (third_party/wireguard-lwip). Which traffic
 * goes through it is decided when a connection is made:
 *
 *   all    the tunnel is the default route and the name server is the
 *          tunnel's; the local network (FTP server, KDE Connect) stays direct
 *   apps   the default route stays Wi-Fi. The sockets of the chosen apps are
 *          bound to the tunnel, and their names are looked up through it
 *
 * Every task carries the package it works for in a thread-local pointer that
 * its children inherit (traceTASK_CREATE in FreeRTOSConfig.h), so the worker
 * threads of an app's native library and its gx.net downloads count as the
 * app. socket() and getaddrinfo() are wrapped (ld --wrap), which covers the
 * system and the apps' libraries without changing any of them.
 */
#define LOG_TAG "vpn"
#include <glyphex/vpn.h>
#include <glyphex/energy.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/https.h>
#include <glyphex/wifi.h>
#include <glyphex/i18n.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/runtime.h>
#include "../runtime/runtime_internal.h"
#include <glyphex/time.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lwip/opt.h"
#include "lwip/tcpip.h"
#include "lwip/netif.h"
#include "lwip/ip.h"
#include "lwip/dns.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "wireguardif.h"
#include "wireguard-platform.h"
#include "crypto.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define TLS_OWNER   3             /* thread-local slot (FreeRTOSConfig.h: traceTASK_CREATE) */
#define UP_WAIT_MS  15000u        /* a connection waits this long for the tunnel */
#define IDLE_MS     180000u       /* mode apps, opened by itself: closed when no chosen app has used it for this long */
#define GONE_MS     8000u         /* ... and this long after the last chosen app closed (a restart keeps it) */

struct wg_conf {
    char private_key[48], public_key[48], psk[48], host[96];
    int  port, keepalive, mtu;
    ip4_addr_t addr, mask, dns;
    struct { ip4_addr_t ip, mask; } allowed[4];
    int nallowed;
};

static struct vpn_status st;
static struct netif wg;
static bool wg_added;
static u8_t peer = WIREGUARDIF_INVALID_INDEX;
static struct wg_conf active;
static ip_addr_t wifi_dns;
static volatile bool want, by_itself;
static volatile uint32_t last_use_ms;
static TaskHandle_t task;
static volatile bool restart;            /* the mode changed: the routes are made again */
static volatile uint32_t gone_ms;        /* uptime the last chosen app closed (0: one is running) */
static bool chosen_running(void);

/* Which apps went through the tunnel, and which went around it while it was
 * up (mode "apps": that must be every app that is not chosen). Shown in
 * Settings > VPN so the user can see that only the chosen apps use it. */
#define USERS 12
static struct vpn_user users[USERS];

/* ------------------------------------------------------------ platform */

void system_random(void *out, size_t n);                  /* https.c: the TLS generator */
void wireguard_random_bytes(void *bytes, size_t size) { system_random(bytes, size); }
uint32_t wireguard_sys_now(void) { return uptime_ms(); }
bool wireguard_is_under_load(void) { return false; }
void wireguard_tai64n_now(uint8_t *out)
{
    uint64_t s = time_wallclock_valid() ? (uint64_t)time_wallclock() : 0;
    uint32_t ns = (uint32_t)(uptime_us() % 1000000u) * 1000u;
    U64TO8_BIG(out, 0x400000000000000aULL + s);
    U32TO8_BIG(out + 8, ns);
}

/* ------------------------------------------------------------ who is asking */

static const char *intern(const char *id)
{
    static char *ids[64];
    static int n;
    taskENTER_CRITICAL();
    for (int i = 0; i < n; i++) if (!strcmp(ids[i], id)) { taskEXIT_CRITICAL(); return ids[i]; }
    taskEXIT_CRITICAL();
    char *c = strdup(id);
    if (!c || n >= 64) { free(c); return NULL; }
    taskENTER_CRITICAL();
    ids[n++] = c;
    taskEXIT_CRITICAL();
    return c;
}

void vpn_set_task_owner(const char *id) { vTaskSetThreadLocalStoragePointer(NULL, TLS_OWNER, (void *)(id ? intern(id) : NULL)); }
const char *vpn_task_owner(void) { return pvTaskGetThreadLocalStoragePointer(NULL, TLS_OWNER); }

static bool mode_is(const char *m) { return !strcmp(config_get("vpn.mode", "off"), m); }

static bool in_list(const char *id)
{
    const char *l = config_get("vpn.apps", "");
    size_t n = strlen(id);
    for (const char *p = l; (p = strstr(p, id)) != NULL; p += n)
        if ((p == l || p[-1] == ',') && (p[n] == ',' || !p[n])) return true;
    return false;
}

bool vpn_wanted_for(const char *id)
{
    if (!id || mode_is("off")) return false;
    return mode_is("all") || in_list(id);
}

/* ------------------------------------------------------------ wg-quick files */

static void conf_dir(char *b, size_t n) { ksnprintf(b, n, "%s/.config/glyphex/vpn", gx_home()); }

static bool parse_cidr(const char *s, ip4_addr_t *ip, ip4_addr_t *mask)
{
    char b[40];
    ksnprintf(b, sizeof(b), "%.*s", (int)strcspn(s, ", \t"), s);
    char *sl = strchr(b, '/');
    int bits = 32;
    if (sl) { *sl = 0; bits = atoi(sl + 1); }
    if (strchr(b, ':') || bits < 0 || bits > 32 || !ip4addr_aton(b, ip)) return false;
    mask->addr = lwip_htonl(bits ? 0xFFFFFFFFu << (32 - bits) : 0);
    return true;
}

static bool is_key(const char *k)
{
    unsigned char raw[40];
    size_t n = 0;
    bool ok = mbedtls_base64_decode(raw, sizeof(raw), &n, (const unsigned char *)k, strlen(k)) == 0 && n == 32;
    mbedtls_platform_zeroize(raw, sizeof(raw));
    return ok;
}

static int parse(const char *text, struct wg_conf *c, char *err, size_t errlen)
{
    memset(c, 0, sizeof(*c));
    c->port = 51820;
    char line[300];
    for (const char *l = text; *l; ) {
        size_t n = strcspn(l, "\r\n");
        ksnprintf(line, sizeof(line), "%.*s", (int)n, l);
        l += n;
        while (*l == '\r' || *l == '\n') l++;
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        char *v = eq + 1, *k = line;
        *eq = 0;
        while (*k == ' ' || *k == '\t') k++;
        for (char *e = eq - 1; e >= k && (*e == ' ' || *e == '\t'); e--) *e = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char *e = v + strlen(v) - 1; e >= v && (*e == ' ' || *e == '\t'); e--) *e = 0;
        if (!strcasecmp(k, "PrivateKey")) ksnprintf(c->private_key, sizeof(c->private_key), "%s", v);
        else if (!strcasecmp(k, "PublicKey")) ksnprintf(c->public_key, sizeof(c->public_key), "%s", v);
        else if (!strcasecmp(k, "PresharedKey")) ksnprintf(c->psk, sizeof(c->psk), "%s", v);
        else if (!strcasecmp(k, "PersistentKeepalive")) c->keepalive = atoi(v);
        else if (!strcasecmp(k, "MTU")) c->mtu = atoi(v);
        else if (!strcasecmp(k, "Address") || !strcasecmp(k, "AllowedIPs") || !strcasecmp(k, "DNS")) {
            for (char *p = v; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
                while (*p == ' ') p++;
                ip4_addr_t ip, m;
                if (!parse_cidr(p, &ip, &m)) continue;                 /* IPv6 parts are left out */
                if (!strcasecmp(k, "Address")) { if (!c->addr.addr) c->addr = ip; }
                else if (!strcasecmp(k, "DNS")) { if (!c->dns.addr) c->dns = ip; }
                else if (c->nallowed < (int)ARRAY_SIZE(c->allowed)) { c->allowed[c->nallowed].ip = ip; c->allowed[c->nallowed++].mask = m; }
            }
        } else if (!strcasecmp(k, "Endpoint")) {
            char *colon = strrchr(v, ':');
            if (colon && v[0] != '[') { *colon = 0; c->port = atoi(colon + 1); }
            ksnprintf(c->host, sizeof(c->host), "%s", v);
        }
    }
    if (!is_key(c->private_key)) { ksnprintf(err, errlen, "%s", T("This is not a WireGuard file: it has no PrivateKey.")); return -1; }
    if (!is_key(c->public_key)) { ksnprintf(err, errlen, "%s", T("The file has no server (PublicKey in [Peer]).")); return -1; }
    if (!c->addr.addr) { ksnprintf(err, errlen, "%s", T("The file has no IPv4 address. GlyphexOS does not use IPv6.")); return -1; }
    if (!c->host[0] || c->host[0] == '[' || c->port <= 0 || c->port > 65535) {
        ksnprintf(err, errlen, "%s", T("The file has no usable server address (Endpoint).")); return -1;
    }
    if (c->psk[0] && !is_key(c->psk)) { ksnprintf(err, errlen, "%s", T("The PresharedKey in the file is damaged.")); return -1; }
    if (!c->nallowed) c->nallowed = 1;                                 /* 0.0.0.0/0 */
    return 0;
}

static bool good_name(const char *n)
{
    if (!*n || *n == '.' || strlen(n) > 40) return false;
    for (; *n; n++) if (*n == '/' || *n == '\\' || (unsigned char)*n < 32) return false;
    return true;
}

static int load(const char *name, struct wg_conf *c, char *err, size_t errlen)
{
    char path[200], dir[128];
    conf_dir(dir, sizeof(dir));
    ksnprintf(path, sizeof(path), "%s/%s.conf", dir, name);
    char *b = malloc(8193);
    ssize_t n = b && good_name(name) ? vfs_read_file(path, b, 8192) : -1;
    if (n <= 0) { free(b); ksnprintf(err, errlen, "%s", T("Choose a VPN file first (Settings > Wi-Fi & FTP > VPN).")); return -1; }
    b[n] = 0;
    int r = parse(b, c, err, errlen);
    mbedtls_platform_zeroize(b, (size_t)n);
    free(b);
    return r;
}

static int by_name(const void *a, const void *b) { return strcasecmp(a, b); }
int vpn_list(char names[][48], int max)
{
    char dir[128];
    conf_dir(dir, sizeof(dir));
    vfs_dir_t *d;
    int n = 0;
    if (vfs_opendir(dir, &d) < 0) return 0;
    struct vfs_dirent e;
    while (n < max && vfs_readdir(d, &e) > 0) {
        size_t l = strlen(e.name);
        if (l > 5 && l < 46 && !strcasecmp(e.name + l - 5, ".conf")) ksnprintf(names[n++], 48, "%.*s", (int)(l - 5), e.name);
    }
    vfs_closedir(d);
    qsort(names, (size_t)n, 48, by_name);
    return n;
}

int vpn_import(const char *name, const char *text, size_t len, char *err, size_t errlen)
{
    struct wg_conf c;
    if (len > 8192) { ksnprintf(err, errlen, "%s", T("This file is too large for a VPN file.")); return -1; }
    char *b = malloc(len + 1);
    if (!b) return -1;
    memcpy(b, text, len);
    b[len] = 0;
    int r = parse(b, &c, err, errlen);
    mbedtls_platform_zeroize(&c, sizeof(c));
    if (r == 0 && !good_name(name)) { ksnprintf(err, errlen, "%s", T("Give it a short name without slashes.")); r = -1; }
    if (r == 0) {
        char dir[128], path[200];
        conf_dir(dir, sizeof(dir));
        vfs_mkdir_p(dir, 0700);
        ksnprintf(path, sizeof(path), "%s/%s.conf", dir, name);
        r = vfs_write_file(path, b, len, false) < 0 ? -1 : 0;
        if (r < 0) ksnprintf(err, errlen, "%s", T("Could not write the file."));
        else LOGI("tunnel \"%s\" added", name);
    }
    mbedtls_platform_zeroize(b, len);
    free(b);
    return r;
}

int vpn_remove(const char *name)
{
    char dir[128], path[200];
    if (!good_name(name)) return -1;
    if (!strcmp(config_get("vpn.config", ""), name)) vpn_disconnect();
    conf_dir(dir, sizeof(dir));
    ksnprintf(path, sizeof(path), "%s/%s.conf", dir, name);
    return vfs_unlink(path) < 0 ? -1 : 0;
}

/* ------------------------------------------------------------ the tunnel */

const char *vpn_state_name(enum vpn_state s)
{
    static const char *const n[] = { "off", "connecting", "connected", "failed" };
    return (unsigned)s < ARRAY_SIZE(n) ? n[s] : "off";
}

void vpn_get(struct vpn_status *out) { *out = st; }

static void set_state(enum vpn_state s, const char *err)
{
    if (st.state == s && !err) return;
    st.state = s;
    ksnprintf(st.error, sizeof(st.error), "%s", err ? err : "");
    if (s == VPN_UP) st.since_ms = uptime_ms();
    struct gx_event ev = { .type = GXE_WIFI, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "vpn");
    session_broadcast(&ev);
}

int __real_lwip_getaddrinfo(const char *node, const char *serv, const struct addrinfo *h, struct addrinfo **res);
int __real_lwip_socket(int domain, int type, int protocol);

static void tunnel_down(void)
{
    if (!wg_added) return;
    LOCK_TCPIP_CORE();
    struct netif *wifi = NULL;
    if (netif_default == &wg) {
        for (struct netif *n = netif_list; n; n = n->next) if (n != &wg) { wifi = n; break; }
        if (wifi) netif_set_default(wifi);
        if (!ip_addr_isany(&wifi_dns)) dns_setserver(0, &wifi_dns);
    }
    /* Remove the interface first: netif_remove() aborts the connections still
     * bound to it, and aborting sends a reset through the interface. With the
     * device already freed that reset read a NULL device (0.13.1: data abort
     * in peer_lookup_by_allowed_ip, task vpn, right after "closing the
     * tunnel"). The device goes after nothing can send through it any more. */
    netif_set_down(&wg);
    netif_remove(&wg);
    wireguardif_shutdown(&wg);
    UNLOCK_TCPIP_CORE();
    wg_added = false;
    peer = WIREGUARDIF_INVALID_INDEX;
    mbedtls_platform_zeroize(&active, sizeof(active));
    LOGI("tunnel closed");
}

static int tunnel_up(char *err, size_t errlen)
{
    const char *name = config_get("vpn.config", "");
    ksnprintf(st.config, sizeof(st.config), "%s", name);
    if (load(name, &active, err, errlen) < 0) return -1;
    if (!time_wallclock_valid()) { ksnprintf(err, errlen, "%s", T("The clock is not set yet; the VPN needs the right time.")); return -1; }
    ksnprintf(st.endpoint, sizeof(st.endpoint), "%s:%d", active.host, active.port);
    struct addrinfo hints = { .ai_family = AF_INET }, *res = NULL;
    if (__real_lwip_getaddrinfo(active.host, NULL, &hints, &res) != 0 || !res) {
        ksnprintf(err, errlen, T("The VPN server %s was not found."), active.host);
        return -1;
    }
    ip_addr_t ep;
    ip_2_ip4(&ep)->addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    lwip_freeaddrinfo(res);

    struct wireguardif_init_data init = { .private_key = active.private_key, .listen_port = 0 };
    struct wireguardif_peer p;
    wireguardif_peer_init(&p);
    unsigned char psk[40];
    size_t pl = 0;
    p.public_key = active.public_key;
    if (active.psk[0] && mbedtls_base64_decode(psk, sizeof(psk), &pl, (unsigned char *)active.psk, strlen(active.psk)) == 0) p.preshared_key = psk;
    ip_2_ip4(&p.allowed_ip)->addr = active.allowed[0].ip.addr;
    ip_2_ip4(&p.allowed_mask)->addr = active.allowed[0].mask.addr;
    p.endpoint_ip = ep;
    p.endport_port = (u16_t)active.port;
    p.keep_alive = (u16_t)(active.keepalive > 0 ? active.keepalive : 25);
    ip4_addr_t any = { 0 }, mask32;
    mask32.addr = 0xFFFFFFFFu;
    err_t e = ERR_OK;
    LOCK_TCPIP_CORE();
    init.bind_netif = netif_default;                     /* the encrypted packets go out over Wi-Fi */
    memset(&wg, 0, sizeof(wg));
    if (!netif_add(&wg, &active.addr, &mask32, &any, &init, wireguardif_init, ip_input)) e = ERR_IF;
    else {
        if (active.mtu >= 576 && active.mtu < 1420) wg.mtu = (u16_t)active.mtu;
        netif_set_up(&wg);
        e = wireguardif_add_peer(&wg, &p, &peer);
        if (e == ERR_OK) e = wireguardif_connect(&wg, peer);
    }
    UNLOCK_TCPIP_CORE();
    mbedtls_platform_zeroize(psk, sizeof(psk));
    wg_added = true;
    if (e != ERR_OK) { tunnel_down(); ksnprintf(err, errlen, "%s", T("The VPN could not be started.")); return -1; }
    LOGI("tunnel \"%s\": asking %s (%s)", name, st.endpoint, ip4addr_ntoa(ip_2_ip4(&ep)));
    return 0;
}

static bool peer_up(void)
{
    if (!wg_added || peer == WIREGUARDIF_INVALID_INDEX) return false;
    LOCK_TCPIP_CORE();
    bool up = wireguardif_peer_is_up(&wg, peer, NULL, NULL) == ERR_OK;
    UNLOCK_TCPIP_CORE();
    return up;
}

static void routes(void)                                  /* mode "all": everything that is not local */
{
    LOCK_TCPIP_CORE();
    if (mode_is("all") && netif_default != &wg) {
        wifi_dns = *dns_getserver(0);
        netif_set_default(&wg);
        if (active.dns.addr) { ip_addr_t d; ip_2_ip4(&d)->addr = active.dns.addr; dns_setserver(0, &d); }
    }
    UNLOCK_TCPIP_CORE();
}

/* Brings the tunnel up when wanted, keeps it, closes it. */
static void vpn_task(void *arg)
{
    (void)arg;
    uint32_t started = 0, retry = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(want ? (st.state == VPN_CONNECTING ? 200 : gone_ms ? 1000 : 2000) : 30000));
        bool online = https_online();
        uint32_t now = uptime_ms();
        /* "everything" and by itself: as soon as Wi-Fi is there */
        if (!want && online && mode_is("all") && settings_get_int("vpn.auto", 1) && st.state != VPN_FAILED && config_get("vpn.config", "")[0]) {
            want = by_itself = true;
        }
        /* mode "apps": the tunnel lives as long as a chosen app does. It was
         * left up for three minutes after the app closed (0.13); now it goes
         * a few seconds after the last one closed, and also when it was
         * connected by hand. */
        if (want && mode_is("apps") && wg_added) {
            bool gone = gone_ms && now - gone_ms > GONE_MS && !chosen_running();
            bool idle = by_itself && now - last_use_ms > IDLE_MS && !chosen_running();
            if (gone || idle) {
                LOGI("%s: closing the tunnel", gone ? "the last chosen app was closed" : "no chosen app used it for 3 minutes");
                want = false;
                gone_ms = 0;
            }
        }
        if (mode_is("off")) want = false;
        if (!want || !online) {
            if (wg_added) tunnel_down();
            if (!want) memset(users, 0, sizeof(users));
            if (st.state != VPN_OFF && !(st.state == VPN_FAILED && want)) set_state(VPN_OFF, NULL);
            continue;
        }
        if (wg_added && (restart || strcmp(st.config, config_get("vpn.config", "")))) tunnel_down();   /* another one was chosen */
        restart = false;
        if (!wg_added) {
            if (st.state == VPN_FAILED && (int32_t)(now - retry) < 0) continue;
            char err[128] = "";
            set_state(VPN_CONNECTING, NULL);
            if (tunnel_up(err, sizeof(err)) < 0) {
                LOGW("%s", err);
                set_state(VPN_FAILED, err);
                retry = uptime_ms() + 60000;
                continue;
            }
            started = uptime_ms();
            continue;
        }
        if (peer_up()) {
            if (st.state != VPN_UP) {
                st.ip = lwip_ntohl(active.addr.addr);
                routes();
                LOGI("tunnel up after %lu ms (%s)", (unsigned long)(uptime_ms() - started), mode_is("all") ? "everything" : "chosen apps");
                set_state(VPN_UP, NULL);
            }
        } else if (st.state == VPN_UP) {
            LOGW("the tunnel lost its server; trying again");
            tunnel_down();
            set_state(VPN_CONNECTING, NULL);
        } else if (uptime_ms() - started > UP_WAIT_MS) {
            tunnel_down();
            LOGW("no answer from %s", st.endpoint);
            set_state(VPN_FAILED, T("The VPN server does not answer. Check the file, or try another server."));
            retry = uptime_ms() + 30000;
        }
    }
}

static void kick(void) { if (task) xTaskNotifyGive(task); }

static void on_setting(const char *key, const char *value)
{
    (void)value;
    if (strncmp(key, "vpn.", 4)) return;
    if (!strcmp(key, "vpn.mode")) restart = true;
    if (st.state == VPN_FAILED) st.state = VPN_OFF;
    kick();
}

void vpn_init(void)
{
    xTaskCreate(vpn_task, "vpn", 4096, NULL, tskIDLE_PRIORITY + 2, &task);
    settings_listen(on_setting);
}

int vpn_connect(char *err, size_t errlen)
{
    struct wg_conf c;
    if (load(config_get("vpn.config", ""), &c, err, errlen) < 0) return -1;
    mbedtls_platform_zeroize(&c, sizeof(c));
    if (!https_online()) { ksnprintf(err, errlen, "%s", T("Connect to Wi-Fi first.")); return -1; }
    if (st.state == VPN_FAILED) st.state = VPN_OFF;
    want = true;
    by_itself = false;
    kick();
    return 0;
}

void vpn_disconnect(void) { want = false; by_itself = false; kick(); }

/* Is any chosen app still open (in front, behind or in the background)? */
static bool chosen_running(void)
{
    char l[512], *save = NULL;
    ksnprintf(l, sizeof(l), "%s", config_get("vpn.apps", ""));
    for (char *id = strtok_r(l, ",", &save); id; id = strtok_r(NULL, ",", &save))
        if (proc_is_running(id)) return true;
    return false;
}

void vpn_app_stopped(const char *id)
{
    if (!mode_is("apps") || !in_list(id)) return;
    gone_ms = uptime_ms() | 1;
    kick();
}

void vpn_app_started(const char *id)
{
    if (!mode_is("apps") || !in_list(id)) return;
    last_use_ms = uptime_ms();
    gone_ms = 0;
    if (want || !settings_get_int("vpn.auto", 1) || !config_get("vpn.config", "")[0]) return;
    LOGI("%s is open: bringing the tunnel up", id);
    if (st.state == VPN_FAILED) st.state = VPN_OFF;
    want = by_itself = true;
    kick();
}

/* ------------------------------------------------------------ sockets */

static void count(const char *owner, bool tunnel)
{
    const char *id = owner ? owner : "system";
    int slot = -1, oldest = 0;
    for (int i = 0; i < USERS; i++) {
        if (users[i].id[0] && !strcmp(users[i].id, id)) { slot = i; break; }
        if (users[i].last_ms < users[oldest].last_ms) oldest = i;
    }
    if (slot < 0) {
        slot = oldest;
        memset(&users[slot], 0, sizeof(users[slot]));
        ksnprintf(users[slot].id, sizeof(users[slot].id), "%s", id);
        if (tunnel) LOGI("%s: its connections go through the tunnel", id);
    }
    if (tunnel) users[slot].tunnel++; else users[slot].direct++;
    users[slot].last_ms = uptime_ms();
}

int vpn_users(struct vpn_user *out, int max)
{
    int n = 0;
    for (int i = 0; i < USERS && n < max; i++) if (users[i].id[0]) out[n++] = users[i];
    return n;
}

/* For a chosen app: wait until the tunnel is there. True: go through it. False
 * with *blocked: no connection; without: direct. */
static bool through(const char *owner, bool *blocked)
{
    *blocked = false;
    if (!owner || !vpn_wanted_for(owner)) return false;
    last_use_ms = uptime_ms();
    if (st.state != VPN_UP && settings_get_int("vpn.auto", 1) && config_get("vpn.config", "")[0] && https_online()) {
        if (!want) { want = by_itself = true; }
        kick();
        for (uint32_t t0 = uptime_ms(); st.state != VPN_UP && st.state != VPN_FAILED && uptime_ms() - t0 < UP_WAIT_MS; ) {
            runtime_keepalive();
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (st.state == VPN_UP) return true;
    *blocked = settings_get_int("vpn.block", 1) != 0;
    if (*blocked) LOGW("%s: no connection without the VPN (%s)", owner, vpn_state_name(st.state));
    return false;
}

int __wrap_lwip_socket(int domain, int type, int protocol)
{
    bool blocked;
    bool vpn = through(vpn_task_owner(), &blocked);
    if (blocked) { errno = ENETDOWN; return -1; }
    int fd = __real_lwip_socket(domain, type, protocol);
    if (fd >= 0) energy_note_net(vpn_task_owner());         /* Settings > Battery: who used Wi-Fi */
    if (fd >= 0 && st.state == VPN_UP && (vpn || mode_is("apps"))) count(vpn_task_owner(), vpn || mode_is("all"));
    if (fd >= 0 && vpn && !mode_is("all")) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        netif_index_to_name(netif_get_index(&wg), ifr.ifr_name);
        if (lwip_setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) < 0) {
            LOGE("cannot bind a connection to the tunnel (%d)", errno);
            lwip_close(fd);
            errno = ENETDOWN;
            return -1;
        }
    }
    return fd;
}

/* One A record through the tunnel: the system's resolver would ask over Wi-Fi. */
static bool resolve(const char *host, uint32_t *ip)
{
    uint8_t q[512];
    uint32_t id = 0;
    system_random(&id, sizeof(id));
    memset(q, 0, 12);
    q[0] = (uint8_t)(id >> 8); q[1] = (uint8_t)id; q[2] = 1; q[5] = 1;
    size_t n = 12;
    for (const char *p = host; *p; ) {
        size_t l = strcspn(p, ".");
        if (!l || l > 63 || n + l + 6 > sizeof(q)) return false;
        q[n++] = (uint8_t)l;
        memcpy(q + n, p, l);
        n += l;
        p += l;
        if (*p == '.') p++;
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;
    size_t qlen = n;
    int fd = __wrap_lwip_socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 3 };
    lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = lwip_htons(53) };
    to.sin_addr.s_addr = active.dns.addr ? active.dns.addr : PP_HTONL(0x01010101u);
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        if (lwip_sendto(fd, q, qlen, 0, (struct sockaddr *)&to, sizeof(to)) < 0) break;
        uint8_t a[512];
        int r = lwip_recv(fd, a, sizeof(a), 0);
        if (r < 12 || a[0] != q[0] || a[1] != q[1]) continue;
        int an = a[6] << 8 | a[7];
        size_t i = 12;
        while (i < (size_t)r && a[i]) i += a[i] >= 0xC0 ? (size_t)r : (size_t)a[i] + 1;      /* our own question */
        i += 5;
        for (; an > 0 && i + 12 <= (size_t)r; an--) {
            while (i < (size_t)r && a[i] && a[i] < 0xC0) i += (size_t)a[i] + 1;
            i += i < (size_t)r && a[i] >= 0xC0 ? 2 : 1;
            if (i + 10 > (size_t)r) break;
            int type = a[i] << 8 | a[i + 1], len = a[i + 8] << 8 | a[i + 9];
            i += 10;
            if (type == 1 && len == 4 && i + 4 <= (size_t)r) { memcpy(ip, a + i, 4); ok = true; break; }
            i += (size_t)len;
        }
        if (!an && !ok) break;
    }
    lwip_close(fd);
    return ok;
}

int __wrap_lwip_getaddrinfo(const char *node, const char *serv, const struct addrinfo *h, struct addrinfo **res)
{
    bool blocked;
    ip4_addr_t ip;
    if (!node || ip4addr_aton(node, &ip)) return __real_lwip_getaddrinfo(node, serv, h, res);
    bool vpn = through(vpn_task_owner(), &blocked);
    if (blocked) return EAI_FAIL;
    if (!vpn || mode_is("all")) return __real_lwip_getaddrinfo(node, serv, h, res);
    uint32_t a;
    if (!resolve(node, &a)) return EAI_FAIL;
    ip.addr = a;
    char b[20];
    ip4addr_ntoa_r(&ip, b, sizeof(b));
    return __real_lwip_getaddrinfo(b, serv, h, res);
}
