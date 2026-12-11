/*
 * GlyphexOS - users, locks and encrypted homes (include/glyphex/users.h).
 *
 * /etc/glyphex/users.conf, one section per user:
 *   [alice]
 *   display = Alice
 *   lock = none | pin | password
 *   salt = <hex>, verifier = <hex>     scrypt(secret, salt, N=2^14, r=8, p=1) for
 *                                      unencrypted homes (encrypted ones are
 *                                      checked by opening their volume)
 *   encrypted = 0 | 1
 *   admin = 0 | 1, created = <unix time>
 *
 * Wrong secrets: after 5 in a row the lock waits 30 s, doubling up to 15 min
 * (kept in /var/lib/glyphex/lock-fails, so restarting does not reset it).
 */
#define LOG_TAG "users"
#include <glyphex/users.h>
#include <glyphex/gcfs.h>
#include <glyphex/cryptfs.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/time.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/sha256.h"
#include "mbedtls/platform_util.h"

#define USERS_FILE  "/etc/glyphex/users.conf"
#define FAILS_FILE  GX_STATE_DIR "/lock-fails"
#define VERIFY_LOGN 14

struct urec {
    struct user_info i;
    char salt[65], verifier[65];
    uint32_t fails, fail_time;
    bool mounted;                       /* its encrypted home is open at /home/<name> */
};

static struct urec users[USERS_MAX];
static int nusers;
static kmutex_t lock;

void user_apply_name(const char *name);  /* user.c */

const char *users_lock_name(enum user_lock l) { return l == ULOCK_PIN ? "pin" : l == ULOCK_PASSWORD ? "password" : "none"; }

/* ------------------------------------------------------------ randomness */

/* Keys must be unpredictable: a CTR-DRBG (NIST SP 800-90A) seeded from the
 * entropy collector, whose source is the CPU timing jitter sampler shared with
 * TLS (mbedtls_hardware_poll), reseeded for every request. */
void gcfs_random(void *out, size_t n)
{
    static mbedtls_entropy_context ent;
    static mbedtls_ctr_drbg_context drbg;
    static bool ready;
    static kmutex_t rl;
    kmutex_lock(&rl);
    if (!ready) {
        mbedtls_entropy_init(&ent);
        mbedtls_ctr_drbg_init(&drbg);
        uint64_t t = uptime_us();
        if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const uint8_t *)&t, sizeof(t)) == 0) ready = true;
        else LOGE("random generator: seeding failed");
    }
    uint64_t extra[2] = { uptime_us(), time_wallclock_valid() ? (uint64_t)time_wallclock() : 0 };
    mbedtls_ctr_drbg_reseed(&drbg, (const uint8_t *)extra, sizeof(extra));
    uint8_t *o = out;
    while (n) {
        size_t k = n > 256 ? 256 : n;
        mbedtls_ctr_drbg_random(&drbg, o, k);
        o += k; n -= k;
    }
    kmutex_unlock(&rl);
}

/* ------------------------------------------------------------ file helpers */

static ssize_t io_read(const char *p, void *b, size_t m) { return vfs_read_file(p, b, m); }
static int io_write(const char *p, const void *b, size_t l)
{
    char t[600];
    ksnprintf(t, sizeof(t), "%s.new", p);
    if (vfs_write_file(t, b, l, false) < 0) return -EIO;
    int fd = vfs_open(t, O_RDONLY, 0);
    if (fd >= 0) { vfs_fsync(fd); vfs_close(fd); }
    return vfs_rename(t, p);
}
static const struct gcfs_io gio = { io_read, io_write };

static void hexs(const uint8_t *b, size_t n, char *o) { static const char x[] = "0123456789abcdef"; for (size_t i = 0; i < n; i++) { o[2 * i] = x[b[i] >> 4]; o[2 * i + 1] = x[b[i] & 15]; } o[2 * n] = 0; }
static int unhex(const char *s, uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (!isxdigit((unsigned char)s[2 * i]) || !isxdigit((unsigned char)s[2 * i + 1]) || sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        b[i] = (uint8_t)v;
    }
    return 0;
}

static void cipherdir(const char *name, char *out, size_t n) { ksnprintf(out, n, "/home/%s.crypt", name); }
static void homedir(const char *name, char *out, size_t n) { ksnprintf(out, n, "/home/%s", name); }
static void statefile(const char *name, char *out, size_t n) { ksnprintf(out, n, GX_STATE_DIR "/crypt-%s", name); }

static struct urec *find(const char *name)
{
    for (int i = 0; i < nusers; i++) if (!strcmp(users[i].i.name, name)) return &users[i];
    return NULL;
}

/* ------------------------------------------------------------ the registry */

static void save(void)
{
    static char buf[USERS_MAX * 512];
    size_t o = 0;
    o += (size_t)ksnprintf(buf + o, sizeof(buf) - o, "# GlyphexOS users (written by the system; see docs/users.md)\n");
    for (int i = 0; i < nusers; i++) {
        struct urec *u = &users[i];
        o += (size_t)ksnprintf(buf + o, sizeof(buf) - o,
            "\n[%s]\ndisplay = %s\nlock = %s\nsalt = %s\nverifier = %s\nencrypted = %d\nadmin = %d\ncreated = %lu\n",
            u->i.name, u->i.display, users_lock_name(u->i.lock), u->salt, u->verifier, u->i.encrypted, u->i.admin,
            (unsigned long)u->i.created);
    }
    vfs_mkdir_p("/etc/glyphex", 0755);
    if (io_write(USERS_FILE, buf, o) < 0) LOGE("cannot save %s", USERS_FILE);
}

static void save_fails(void)
{
    char buf[USERS_MAX * 64];
    size_t o = 0;
    for (int i = 0; i < nusers; i++)
        if (users[i].fails) o += (size_t)ksnprintf(buf + o, sizeof(buf) - o, "%s %lu %lu\n", users[i].i.name,
                                                   (unsigned long)users[i].fails, (unsigned long)users[i].fail_time);
    vfs_mkdir_p(GX_STATE_DIR, 0755);
    vfs_write_file(FAILS_FILE, buf, o, false);
}

static void load(void)
{
    nusers = 0;
    static char data[USERS_MAX * 512 + 1];
    ssize_t n = vfs_read_file(USERS_FILE, data, sizeof(data) - 1);
    data[n > 0 ? n : 0] = 0;
    struct urec *u = NULL;
    for (char *line = data, *next; *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0; else next = line + strlen(line);
        while (*line == ' ' || *line == '\t') line++;
        if (!*line || *line == '#') continue;
        if (*line == '[') {
            char *e = strchr(line, ']');
            if (!e || nusers >= USERS_MAX) { u = NULL; continue; }
            *e = 0;
            if (!gx_valid_user_name(line + 1)) { u = NULL; continue; }
            u = &users[nusers++];
            memset(u, 0, sizeof(*u));
            ksnprintf(u->i.name, sizeof(u->i.name), "%s", line + 1);
            ksnprintf(u->i.display, sizeof(u->i.display), "%s", line + 1);
            continue;
        }
        if (!u) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        char *k = line, *v = eq + 1;
        *eq = 0;
        for (char *t = eq - 1; t >= k && (*t == ' ' || *t == '\t'); t--) *t = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char *t = v + strlen(v); t > v && (t[-1] == ' ' || t[-1] == '\r'); t--) t[-1] = 0;
        if (!strcmp(k, "display")) ksnprintf(u->i.display, sizeof(u->i.display), "%s", v);
        else if (!strcmp(k, "lock")) u->i.lock = !strcmp(v, "pin") ? ULOCK_PIN : !strcmp(v, "password") ? ULOCK_PASSWORD : ULOCK_NONE;
        else if (!strcmp(k, "salt")) ksnprintf(u->salt, sizeof(u->salt), "%s", v);
        else if (!strcmp(k, "verifier")) ksnprintf(u->verifier, sizeof(u->verifier), "%s", v);
        else if (!strcmp(k, "encrypted")) u->i.encrypted = atoi(v) != 0;
        else if (!strcmp(k, "admin")) u->i.admin = atoi(v) != 0;
        else if (!strcmp(k, "created")) u->i.created = (uint32_t)strtoul(v, NULL, 10);
    }
    char fb[USERS_MAX * 64 + 1];
    n = vfs_read_file(FAILS_FILE, fb, sizeof(fb) - 1);
    fb[n > 0 ? n : 0] = 0;
    for (char *line = fb, *next; *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0; else next = line + strlen(line);
        char nm[40]; unsigned long f, t;
        if (sscanf(line, "%39s %lu %lu", nm, &f, &t) == 3) { struct urec *x = find(nm); if (x) { x->fails = (uint32_t)f; x->fail_time = (uint32_t)t; } }
    }
}

static bool converting(const char *name)
{
    char p[96];
    statefile(name, p, sizeof(p));
    struct stat st;
    return vfs_stat(p, &st) == 0;
}

void users_init(void)
{
    kmutex_lock(&lock);
    load();
    const char *cur = config_get("system.user", GX_USER);
    if (!find(cur) && nusers < USERS_MAX && gx_valid_user_name(cur)) {
        /* a card from before 0.9: its one user becomes the first (admin) user */
        struct urec *u = &users[nusers++];
        memset(u, 0, sizeof(*u));
        ksnprintf(u->i.name, sizeof(u->i.name), "%s", cur);
        ksnprintf(u->i.display, sizeof(u->i.display), "%s", !strcmp(cur, GX_USER) ? "Reader" : cur);
        u->i.admin = true;
        u->i.created = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
        save();
        LOGI("registered the existing user %s", cur);
    }
    for (int i = 0; i < nusers; i++) {
        users[i].i.current = !strcmp(users[i].i.name, cur);
        users[i].i.converting = converting(users[i].i.name);
        LOGI("user %s (%s): lock %s%s%s%s", users[i].i.name, users[i].i.display, users_lock_name(users[i].i.lock),
             users[i].i.encrypted ? ", encrypted home" : "", users[i].i.admin ? ", admin" : "",
             users[i].i.converting ? ", conversion unfinished" : "");
    }
    kmutex_unlock(&lock);
}

int users_list(struct user_info *out, int max)
{
    kmutex_lock(&lock);
    int k = 0;
    for (int i = 0; i < nusers && k < max; i++) {
        users[i].i.current = !strcmp(users[i].i.name, gx_user());
        users[i].i.converting = converting(users[i].i.name);
        out[k++] = users[i].i;
    }
    kmutex_unlock(&lock);
    return k;
}

int users_get(const char *name, struct user_info *out)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (u) { u->i.current = !strcmp(name, gx_user()); u->i.converting = converting(name); *out = u->i; }
    kmutex_unlock(&lock);
    return u ? 0 : -ENOENT;
}

const char *users_current(void) { return gx_user(); }
int users_count(void) { return nusers; }
bool users_is_unlocked(const char *name) { struct urec *u = find(name); return u && (u->i.unlocked || u->i.lock == ULOCK_NONE); }
int users_failures(const char *name) { struct urec *u = find(name); return u ? (int)u->fails : 0; }

bool users_secret_ok(enum user_lock l, const char *s, char *err, size_t n)
{
    size_t len = s ? strlen(s) : 0;
    if (l == ULOCK_PIN) {
        if (len < 4 || len > 12) { ksnprintf(err, n, "A PIN has 4 to 12 digits."); return false; }
        for (size_t i = 0; i < len; i++) if (!isdigit((unsigned char)s[i])) { ksnprintf(err, n, "A PIN has digits only."); return false; }
    } else if (l == ULOCK_PASSWORD) {
        if (len < 4) { ksnprintf(err, n, "Use at least 4 characters."); return false; }
        if (len > 128) { ksnprintf(err, n, "Use at most 128 characters."); return false; }
    }
    return true;
}

/* ------------------------------------------------------------ verifying */

uint32_t users_wait_seconds(const char *name)
{
    struct urec *u = find(name);
    if (!u || u->fails < 5 || !time_wallclock_valid()) return 0;
    uint32_t wait = 30u << (u->fails - 5 > 5 ? 5 : u->fails - 5);
    if (wait > 900) wait = 900;
    uint32_t now = (uint32_t)time_wallclock();
    return now < u->fail_time + wait ? u->fail_time + wait - now : 0;
}

static int make_verifier(struct urec *u, const char *secret)
{
    uint8_t salt[16], v[32];
    gcfs_random(salt, 16);
    int r = gcfs_scrypt((const uint8_t *)secret, strlen(secret), salt, 16, 1ull << VERIFY_LOGN, 8, 1, v, 32);
    if (r) return r;
    hexs(salt, 16, u->salt);
    hexs(v, 32, u->verifier);
    mbedtls_platform_zeroize(v, 32);
    return 0;
}

/* 0 if right; master gets the key of an encrypted home (when not NULL). */
static int check_secret(struct urec *u, const char *secret, uint8_t master[32])
{
    if (u->i.lock == ULOCK_NONE && !u->i.encrypted) return 0;
    char cd[96];
    cipherdir(u->i.name, cd, sizeof(cd));
    struct stat st;
    char conf[128];
    ksnprintf(conf, sizeof(conf), "%s/gocryptfs.conf", cd);
    if (vfs_stat(conf, &st) == 0) {                     /* an encrypted (or half-converted) home: its volume decides */
        uint8_t mk[32];
        int r = gcfs_unlock(&gio, cd, secret, mk);
        if (r == 0 && master) memcpy(master, mk, 32);
        mbedtls_platform_zeroize(mk, 32);
        return r == -EACCES ? -EACCES : r;
    }
    uint8_t salt[16], want[32], got[32];
    if (unhex(u->salt, salt, 16) || unhex(u->verifier, want, 32)) return -EIO;
    int r = gcfs_scrypt((const uint8_t *)secret, strlen(secret), salt, 16, 1ull << VERIFY_LOGN, 8, 1, got, 32);
    if (r) return r;
    uint8_t d = 0;
    for (int i = 0; i < 32; i++) d |= (uint8_t)(want[i] ^ got[i]);
    mbedtls_platform_zeroize(got, 32);
    return d ? -EACCES : 0;
}

static int verify_rec(struct urec *u, const char *secret, uint8_t master[32])
{
    if (users_wait_seconds(u->i.name)) return -EAGAIN;
    int r = check_secret(u, secret ? secret : "", master);
    if (r == -EACCES) {
        u->fails++;
        u->fail_time = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
        save_fails();
        LOGW("wrong %s for %s (%lu in a row)", users_lock_name(u->i.lock), u->i.name, (unsigned long)u->fails);
    } else if (r == 0 && u->fails) {
        u->fails = 0;
        save_fails();
    }
    return r;
}

int users_verify(const char *name, const char *secret)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    int r = u ? verify_rec(u, secret, NULL) : -ENOENT;
    kmutex_unlock(&lock);
    return r;
}

/* ------------------------------------------------------------ mounting */

static struct mount *root_mount(void)
{
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        const struct mount *m = vfs_mount_at(i);
        if (m && m->used && !strcmp(m->path, "/")) return (struct mount *)m;
    }
    return NULL;
}

static int mount_home(const char *name, const char *at, const uint8_t master[32])
{
    struct mount *root = root_mount();
    if (!root) return -ENODEV;
    char cd[96];
    cipherdir(name, cd, sizeof(cd));
    vfs_mkdir_p(at, 0700);
    void *fs = cryptfs_new(root, cd, master);
    if (!fs) return -ENOMEM;
    int r = vfs_mount(at, cd, &cryptfs_ops, fs, false);
    if (r < 0) { cryptfs_ops.umount(&(struct mount){ .fs = fs }); return r; }
    LOGI("encrypted home of %s opened at %s", name, at);
    return 0;
}

static int unmount_user(struct urec *u)
{
    if (!u->mounted) return 0;
    char h[64];
    homedir(u->i.name, h, sizeof(h));
    vfs_sync_all();
    int r = vfs_umount(h);
    if (r == 0) {
        u->mounted = false;
        u->i.unlocked = false;
        LOGI("encrypted home of %s closed", u->i.name);
    } else LOGW("encrypted home of %s stays open: %d (files still in use)", u->i.name, r);
    return r;
}

int users_unlock(const char *name, const char *secret, char *err, size_t errlen)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u) { kmutex_unlock(&lock); ksnprintf(err, errlen, "No such user."); return -ENOENT; }
    uint8_t mk[32];
    int r = verify_rec(u, secret, mk);
    if (r == -EACCES) ksnprintf(err, errlen, u->i.lock == ULOCK_PIN ? "Wrong PIN." : "Wrong password.");
    else if (r == -EAGAIN) ksnprintf(err, errlen, "Too many tries. Wait %lu s.", (unsigned long)users_wait_seconds(name));
    else if (r) ksnprintf(err, errlen, "Cannot check (%d).", r);
    if (!r && u->i.encrypted && !u->mounted) {
        char h[64];
        homedir(name, h, sizeof(h));
        r = mount_home(name, h, mk);
        if (r) ksnprintf(err, errlen, "Cannot open the encrypted home (%d).", r);
        else u->mounted = true;
    }
    mbedtls_platform_zeroize(mk, 32);
    if (!r) u->i.unlocked = true;
    kmutex_unlock(&lock);
    return r;
}

int users_activate(const char *name, char *err, size_t errlen)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u) { kmutex_unlock(&lock); ksnprintf(err, errlen, "No such user."); return -ENOENT; }
    if (u->i.encrypted && !u->mounted) {
        kmutex_unlock(&lock);
        ksnprintf(err, errlen, "Unlock %s first.", u->i.display);
        return -EACCES;
    }
    for (int i = 0; i < nusers; i++) if (&users[i] != u) unmount_user(&users[i]);   /* other homes close */
    kmutex_unlock(&lock);
    char e[96];
    if (settings_set("system.user", name, e, sizeof(e)) < 0) LOGW("cannot save system.user: %s", e);
    user_apply_name(name);
    for (int i = 0; i < nusers; i++) users[i].i.current = !strcmp(users[i].i.name, name);
    LOGI("current user: %s", name);
    return 0;
}

/* ------------------------------------------------------------ creating and changing */

static const char *const SKELETON[] = { "Books", "Notes", "Notes/Books", "Pictures", "Downloads", "Apps", "Homes",
                                        "Readers", "Fonts", "Dictionaries", ".local/share", ".config", ".cache", NULL };

static void make_skeleton(const char *home)
{
    char p[160];
    vfs_mkdir_p(home, 0755);
    for (int i = 0; SKELETON[i]; i++) { ksnprintf(p, sizeof(p), "%s/%s", home, SKELETON[i]); vfs_mkdir_p(p, 0755); }
}

int users_create(const char *name, const char *display, enum user_lock lk, const char *secret, char *err, size_t errlen)
{
    if (!gx_valid_user_name(name) || !strcmp(name, "lost+found")) {
        ksnprintf(err, errlen, "Use 1 to 32 small letters, digits, '.', '-' or '_' for the folder name.");
        return -EINVAL;
    }
    if (!users_secret_ok(lk, secret, err, errlen)) return -EINVAL;
    kmutex_lock(&lock);
    if (find(name)) { kmutex_unlock(&lock); ksnprintf(err, errlen, "There is already a user “%s”.", name); return -EEXIST; }
    if (nusers >= USERS_MAX) { kmutex_unlock(&lock); ksnprintf(err, errlen, "At most %d users.", USERS_MAX); return -ENOSPC; }
    char h[64];
    homedir(name, h, sizeof(h));
    struct stat st;
    if (vfs_stat(h, &st) == 0) LOGW("%s already exists: it becomes the home of the new user", h);
    struct urec *u = &users[nusers];
    memset(u, 0, sizeof(*u));
    ksnprintf(u->i.name, sizeof(u->i.name), "%s", name);
    ksnprintf(u->i.display, sizeof(u->i.display), "%s", display && *display ? display : name);
    u->i.lock = lk;
    u->i.created = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
    u->i.admin = nusers == 0;
    if (lk != ULOCK_NONE && make_verifier(u, secret) < 0) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Cannot set the lock."); return -EIO; }
    nusers++;
    make_skeleton(h);
    save();
    kmutex_unlock(&lock);
    LOGI("user %s created (lock %s)", name, users_lock_name(lk));
    return 0;
}

int users_setup_first(const char *name, const char *display, enum user_lock lk, const char *secret, char *err, size_t errlen)
{
    if (!users_secret_ok(lk, secret, err, errlen)) return -EINVAL;
    int r = user_set_name(name, err, errlen);       /* renames /home/reader */
    if (r < 0) return r;
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u) {
        /* the registry still has the old name of the same user */
        for (int i = 0; i < nusers && !u; i++) if (users[i].i.admin) u = &users[i];
        if (!u && nusers < USERS_MAX) { u = &users[nusers++]; memset(u, 0, sizeof(*u)); u->i.admin = true; }
    }
    if (!u) { kmutex_unlock(&lock); return -ENOSPC; }
    ksnprintf(u->i.name, sizeof(u->i.name), "%s", name);
    ksnprintf(u->i.display, sizeof(u->i.display), "%s", display && *display ? display : name);
    u->i.lock = lk;
    u->i.admin = true;
    u->i.unlocked = true;
    if (!u->i.created && time_wallclock_valid()) u->i.created = (uint32_t)time_wallclock();
    u->salt[0] = u->verifier[0] = 0;
    if (lk != ULOCK_NONE) make_verifier(u, secret);
    save();
    kmutex_unlock(&lock);
    LOGI("first user %s (lock %s)", name, users_lock_name(lk));
    return 0;
}

int users_set_display(const char *name, const char *display)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (u && display && *display) { ksnprintf(u->i.display, sizeof(u->i.display), "%s", display); save(); }
    kmutex_unlock(&lock);
    return u ? 0 : -ENOENT;
}

int users_set_lock(const char *name, const char *old_secret, enum user_lock lk, const char *new_secret, char *err, size_t errlen)
{
    if (!users_secret_ok(lk, new_secret, err, errlen)) return -EINVAL;
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u) { kmutex_unlock(&lock); return -ENOENT; }
    uint8_t mk[32];
    int r = verify_rec(u, old_secret, mk);
    if (r) {
        kmutex_unlock(&lock);
        ksnprintf(err, errlen, r == -EAGAIN ? "Too many tries: wait a little." : "The current PIN or password is not right.");
        return r;
    }
    if (u->i.encrypted && lk == ULOCK_NONE) {
        kmutex_unlock(&lock);
        ksnprintf(err, errlen, "An encrypted home needs a PIN or password. Turn encryption off first.");
        return -EINVAL;
    }
    if (u->i.encrypted || converting(name)) {
        char cd[96];
        cipherdir(name, cd, sizeof(cd));
        r = gcfs_rewrap(&gio, cd, mk, new_secret, GCFS_LOGN);
        if (r) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Could not change the key (%d).", r); return r; }
    }
    mbedtls_platform_zeroize(mk, 32);
    u->i.lock = lk;
    u->salt[0] = u->verifier[0] = 0;
    if (lk != ULOCK_NONE && !u->i.encrypted) make_verifier(u, new_secret);
    save();
    kmutex_unlock(&lock);
    LOGI("lock of %s is now %s", name, users_lock_name(lk));
    return 0;
}

int users_recovery_key(const char *name, const char *secret, char out[80], char *err, size_t errlen)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u || !u->i.encrypted) { kmutex_unlock(&lock); ksnprintf(err, errlen, "This home is not encrypted."); return -EINVAL; }
    uint8_t mk[32];
    int r = verify_rec(u, secret, mk);
    kmutex_unlock(&lock);
    if (r) { ksnprintf(err, errlen, "The PIN or password is not right."); return r; }
    char h[65];
    hexs(mk, 32, h);
    mbedtls_platform_zeroize(mk, 32);
    size_t o = 0;
    for (int g = 0; g < 8; g++) { memcpy(out + o, h + 8 * g, 8); o += 8; if (g < 7) out[o++] = '-'; }
    out[o] = 0;
    mbedtls_platform_zeroize(h, sizeof(h));
    return 0;
}

int users_remove(const char *name, const char *secret, char *err, size_t errlen)
{
    kmutex_lock(&lock);
    struct urec *u = find(name), *cur = find(gx_user());
    if (!u) { kmutex_unlock(&lock); return -ENOENT; }
    if (!strcmp(name, gx_user())) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Switch to another user first."); return -EBUSY; }
    if (!(cur && cur->i.admin) && verify_rec(u, secret, NULL)) {
        kmutex_unlock(&lock);
        ksnprintf(err, errlen, "Only the first user, or %s with their PIN or password, can remove this user.", u->i.display);
        return -EACCES;
    }
    if (unmount_user(u) < 0) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Their files are still in use."); return -EBUSY; }
    char p[96];
    homedir(name, p, sizeof(p));
    vfs_remove_tree(p);
    cipherdir(name, p, sizeof(p));
    vfs_remove_tree(p);
    statefile(name, p, sizeof(p));
    vfs_unlink(p);
    int idx = (int)(u - users);
    memmove(&users[idx], &users[idx + 1], sizeof(users[0]) * (size_t)(nusers - idx - 1));
    nusers--;
    save();
    kmutex_unlock(&lock);
    LOGI("user %s removed with their home folder", name);
    return 0;
}

/* ------------------------------------------------------------ encrypting a home in place */

struct conv {
    users_progress_fn fn;
    void *ctx;
    uint32_t done, total;
    uint8_t *buf;
    int errors;
    char err[128];
};

static void count_tree(const char *dir, uint32_t *n, int depth)
{
    if (depth > 32) return;
    vfs_dir_t *d;
    if (vfs_opendir(dir, &d) < 0) return;
    struct vfs_dirent de;
    char *p = malloc(VFS_PATH_MAX);
    while (p && vfs_readdir(d, &de) > 0) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        ksnprintf(p, VFS_PATH_MAX, "%s/%s", dir, de.name);
        struct stat st;
        if (vfs_stat(p, &st) == 0 && S_ISDIR(st.st_mode)) count_tree(p, n, depth + 1);
        else (*n)++;
    }
    free(p);
    vfs_closedir(d);
}

/* Copy one file, read the copy back, compare their SHA-256, delete the source. */
static int move_verified(struct conv *c, const char *src, const char *dst)
{
    int in = vfs_open(src, O_RDONLY, 0);
    if (in < 0) return in;
    int out = vfs_open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { vfs_close(in); return out; }
    mbedtls_sha256_context a;
    mbedtls_sha256_init(&a);
    mbedtls_sha256_starts(&a, 0);
    int r = 0;
    for (;;) {
        ssize_t n = vfs_read(in, c->buf, 65536);
        if (n < 0) { r = (int)n; break; }
        if (n == 0) break;
        mbedtls_sha256_update(&a, c->buf, (size_t)n);
        if (vfs_write(out, c->buf, (size_t)n) != n) { r = -ENOSPC; break; }
    }
    vfs_fsync(out);
    vfs_close(out);
    vfs_close(in);
    uint8_t h1[32], h2[32];
    mbedtls_sha256_finish(&a, h1);
    mbedtls_sha256_free(&a);
    if (r) { vfs_unlink(dst); return r; }
    int v = vfs_open(dst, O_RDONLY, 0);
    if (v < 0) return v;
    mbedtls_sha256_init(&a);
    mbedtls_sha256_starts(&a, 0);
    for (;;) {
        ssize_t n = vfs_read(v, c->buf, 65536);
        if (n < 0) { r = (int)n; break; }
        if (n == 0) break;
        mbedtls_sha256_update(&a, c->buf, (size_t)n);
    }
    vfs_close(v);
    mbedtls_sha256_finish(&a, h2);
    mbedtls_sha256_free(&a);
    if (r || memcmp(h1, h2, 32)) {
        LOGE("copy of %s does not match the original: original kept", src);
        vfs_unlink(dst);
        return r ? r : -EIO;
    }
    return vfs_unlink(src);
}

static int move_tree(struct conv *c, const char *from, const char *to, int depth)
{
    if (depth > 32) return 0;
    vfs_mkdir_p(to, 0755);
    vfs_dir_t *d;
    if (vfs_opendir(from, &d) < 0) return 0;
    /* names first: the tree changes while we move */
    int cap = 64, n = 0;
    char (*names)[VFS_NAME_MAX + 1] = malloc((size_t)cap * (VFS_NAME_MAX + 1));
    struct vfs_dirent de;
    while (names && vfs_readdir(d, &de) > 0) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        if (n == cap) {
            void *nn = realloc(names, (size_t)(cap *= 2) * (VFS_NAME_MAX + 1));
            if (!nn) break;
            names = nn;
        }
        ksnprintf(names[n++], VFS_NAME_MAX + 1, "%s", de.name);
    }
    vfs_closedir(d);
    char *s = malloc(VFS_PATH_MAX), *t = malloc(VFS_PATH_MAX);
    for (int i = 0; names && s && t && i < n; i++) {
        ksnprintf(s, VFS_PATH_MAX, "%s/%s", from, names[i]);
        ksnprintf(t, VFS_PATH_MAX, "%s/%s", to, names[i]);
        struct stat st;
        if (vfs_stat(s, &st) < 0) continue;
        if (S_ISDIR(st.st_mode)) { move_tree(c, s, t, depth + 1); vfs_rmdir(s); continue; }
        if (c->fn) c->fn(c->done, c->total, names[i], c->ctx);
        int r;
        char lt[VFS_PATH_MAX];
        int ll = vfs_readlink(s, lt, sizeof(lt) - 1);
        if (ll >= 0) {                                   /* a symbolic link: recreate it */
            lt[ll] = 0;
            vfs_unlink(t);
            r = vfs_symlink(lt, t);
            if (!r) r = vfs_unlink(s);
        } else r = move_verified(c, s, t);
        if (r) { c->errors++; ksnprintf(c->err, sizeof(c->err), "%s (%d)", names[i], r); LOGE("cannot move %s: %d", s, r); if (r == -ENOSPC) break; }
        c->done++;
    }
    free(s); free(t); free(names);
    return 0;
}

static int convert(const char *name, const char *secret, bool encrypt, users_progress_fn fn, void *ctx, char *err, size_t errlen)
{
    kmutex_lock(&lock);
    struct urec *u = find(name);
    if (!u) { kmutex_unlock(&lock); return -ENOENT; }
    if (u->i.lock == ULOCK_NONE) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Set a PIN or password first."); return -EINVAL; }
    char cd[96], home[64], tmp[96], sf[96];
    cipherdir(name, cd, sizeof(cd));
    homedir(name, home, sizeof(home));
    ksnprintf(tmp, sizeof(tmp), "/mnt/.crypt-%s", name);
    statefile(name, sf, sizeof(sf));
    uint8_t mk[32];
    struct stat st;
    char conf[128];
    ksnprintf(conf, sizeof(conf), "%s/gocryptfs.conf", cd);
    bool have_vol = vfs_stat(conf, &st) == 0;
    int r = verify_rec(u, secret, have_vol ? mk : NULL);
    if (r) { kmutex_unlock(&lock); ksnprintf(err, errlen, "The PIN or password is not right."); return r; }
    if (encrypt && !have_vol) {
        vfs_mkdir_p(cd, 0700);
        r = gcfs_create(&gio, cd, secret, GCFS_LOGN, mk);
        if (r) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Cannot create the encrypted folder (%d).", r); return r; }
        LOGI("encrypted volume created in %s", cd);
    }
    if (!encrypt && !have_vol) { kmutex_unlock(&lock); ksnprintf(err, errlen, "This home is not encrypted."); return -EINVAL; }
    vfs_write_file(sf, encrypt ? "encrypt\n" : "decrypt\n", 8, false);
    vfs_sync_all();
    if (unmount_user(u) < 0) { kmutex_unlock(&lock); ksnprintf(err, errlen, "The home is still in use."); return -EBUSY; }
    r = mount_home(name, tmp, mk);
    mbedtls_platform_zeroize(mk, 32);
    if (r) { kmutex_unlock(&lock); ksnprintf(err, errlen, "Cannot open the encrypted folder (%d).", r); return r; }
    struct conv c = { .fn = fn, .ctx = ctx };
    c.buf = malloc(65536);
    const char *from = encrypt ? home : tmp, *to = encrypt ? tmp : home;
    count_tree(from, &c.total, 0);
    LOGI("%s the home of %s: %lu files", encrypt ? "encrypting" : "decrypting", name, (unsigned long)c.total);
    /* enough room for the biggest file twice over? */
    struct vfs_statfs sfs;
    bool full = vfs_statfs("/", &sfs) == 0 && sfs.blocks_free * sfs.block_size < (16u << 20);
    if (full) ksnprintf(err, errlen, "The card is almost full: free some space first.");
    if (!c.buf) { full = true; ksnprintf(err, errlen, "Out of memory."); }
    if (!full) move_tree(&c, from, to, 0);
    free(c.buf);
    vfs_sync_all();
    vfs_umount(tmp);
    vfs_rmdir(tmp);
    if (full) { kmutex_unlock(&lock); return -ENOSPC; }
    if (c.errors) {
        kmutex_unlock(&lock);
        ksnprintf(err, errlen, "%d file(s) could not be moved, the last: %s. Nothing was lost; it continues at the next unlock.",
                  c.errors, c.err);
        return -EIO;
    }
    if (encrypt) {
        u->i.encrypted = true;
        u->salt[0] = u->verifier[0] = 0;       /* the volume checks the secret now */
    } else {
        vfs_remove_tree(cd);
        u->i.encrypted = false;
        make_verifier(u, secret);
    }
    vfs_unlink(sf);
    save();
    kmutex_unlock(&lock);
    LOGI("the home of %s is now %s", name, encrypt ? "encrypted" : "not encrypted");
    /* the current user's home is open again (unlock mounts it at /home/<name>) */
    if (encrypt && !strcmp(name, gx_user())) users_unlock(name, secret, err, errlen);
    return 0;
}

int users_encrypt_home(const char *name, const char *secret, users_progress_fn fn, void *ctx, char *err, size_t errlen)
{
    return convert(name, secret, true, fn, ctx, err, errlen);
}

int users_decrypt_home(const char *name, const char *secret, users_progress_fn fn, void *ctx, char *err, size_t errlen)
{
    return convert(name, secret, false, fn, ctx, err, errlen);
}
