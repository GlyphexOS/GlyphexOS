/*
 * GlyphexOS Lua API: gx.files - the file manager, "open with", picking files
 * (docs/sdk/files.md), and the file operations a file manager needs on top
 * of gx.fs (rename, copy with progress, directory listing with details).
 *
 *   gx.files.manager()                   -> id of the chosen file manager (or nil)
 *   gx.files.handlers(path)              -> { {id, name, default, reader}, ... }
 *   gx.files.open(path [, app_id])       -> true | nil, error
 *   gx.files.default(ext [, app_id|false]) -> id | nil   (get / set "always open with")
 *   gx.files.group(ext)                  -> "text" | "image" | nil
 *   gx.files.pick{ title=, types=, multiple=, dir= } -> true | nil, error
 *       the file manager starts; when it returns, the caller gets a resume
 *       event with key "files:picked": then gx.files.result() -> { paths } or nil
 *   gx.files.picked(paths | nil)         (file managers: hand back the choice, then gx.exit("files:picked"))
 *   gx.files.list(dir)                   -> { {name, dir, size, mtime, link}, ... }
 *   gx.files.rename(from, to), gx.files.copy(from, to [, fn(done, total)])
 *   gx.files.space()                     -> { total, free } bytes of the card
 */
#include "runtime_internal.h"
#include <glyphex/storage.h>
#include <glyphex/alarms.h>
#include <glyphex/users.h>
#include <glyphex/paths.h>
#include "mbedtls/platform_util.h"
#include <errno.h>
#include <glyphex/time.h>
#include <glyphex/handlers.h>
#include <glyphex/notify.h>
#include <glyphex/runtime.h>
#include <glyphex/kernel.h>
#include <glyphex/packages.h>
#include <glyphex/vfs.h>
#include <glyphex/kprintf.h>

#include "lua.h"
#include "lauxlib.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

static int fail(lua_State *L, const char *msg) { lua_pushnil(L); lua_pushstring(L, msg); return 2; }

static int f_manager(lua_State *L)
{
    const char *id = handlers_file_manager();
    if (!id) return 0;
    lua_pushstring(L, id);
    return 1;
}

static int f_handlers(lua_State *L)
{
    struct handler h[24];
    int n = handlers_list(luaL_checkstring(L, 1), h, 24);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 4);
        SETF_S("id", h[i].pkg->id);
        SETF_S("name", h[i].pkg->name);
        SETF_B("default", h[i].is_default);
        SETF_B("reader", h[i].reader);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int f_open(lua_State *L)
{
    char err[160];
    if (handlers_open(luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL), err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

static int f_default(lua_State *L)
{
    const char *ext = luaL_checkstring(L, 1);
    if (lua_gettop(L) >= 2) handlers_set_default(ext, lua_toboolean(L, 2) ? luaL_checkstring(L, 2) : NULL);
    const char *d = handlers_default(ext);
    if (!d) return 0;
    lua_pushstring(L, d);
    return 1;
}

static int f_group(lua_State *L)
{
    const char *g = packages_ext_group(luaL_checkstring(L, 1));
    if (!g) return 0;
    lua_pushstring(L, g);
    return 1;
}

static const char *optfield(lua_State *L, const char *k)
{
    lua_getfield(L, 1, k);
    const char *v = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
    lua_pop(L, 1);
    return v;
}

static int f_pick(lua_State *L)
{
    char opts[256] = "";
    if (lua_istable(L, 1)) {
        const char *t = optfield(L, "title"), *ty = optfield(L, "types"), *d = optfield(L, "dir");
        lua_getfield(L, 1, "multiple");
        bool multi = lua_toboolean(L, -1);
        lua_pop(L, 1);
        ksnprintf(opts, sizeof(opts), "%s\t%s\t%s\t%s", t ? t : "", ty ? ty : "", multi ? "multiple" : "", d ? d : "");
    }
    char err[160];
    if (handlers_pick(opts, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

static int f_picked(lua_State *L)
{
    if (lua_istable(L, 1)) {
        luaL_Buffer b;
        luaL_buffinit(L, &b);
        int n = (int)lua_rawlen(L, 1);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, 1, i);
            if (i > 1) luaL_addchar(&b, '\n');
            luaL_addvalue(&b);
        }
        luaL_pushresult(&b);
        handlers_picked(lua_tostring(L, -1));
    } else handlers_picked(lua_isstring(L, 1) ? lua_tostring(L, 1) : NULL);
    return 0;
}

static int f_result(lua_State *L)
{
    bool done;
    const char *r = handlers_pick_result(&done);
    if (!r) return 0;
    lua_newtable(L);
    int k = 0;
    for (const char *s = r; *s;) {
        const char *e = strchr(s, '\n');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        lua_pushlstring(L, s, l);
        lua_rawseti(L, -2, ++k);
        s = e ? e + 1 : s + l;
    }
    return 1;
}

static int f_list(lua_State *L)
{
    const char *dir = luaL_checkstring(L, 1);
    vfs_dir_t *d;
    if (vfs_opendir(dir, &d) < 0) return fail(L, "cannot open the folder");
    lua_newtable(L);
    int k = 0;
    struct vfs_dirent de;
    char path[512];
    while (vfs_readdir(d, &de) > 0) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        ksnprintf(path, sizeof(path), "%s/%s", strcmp(dir, "/") ? dir : "", de.name);
        struct stat st;
        bool ok = stat(path, &st) == 0;
        lua_createtable(L, 0, 5);
        SETF_S("name", de.name);
        SETF_B("dir", ok ? S_ISDIR(st.st_mode) : de.type == 4);
        SETF_I("size", ok ? st.st_size : 0);
        SETF_I("mtime", ok ? st.st_mtime : 0);
        lua_rawseti(L, -2, ++k);
    }
    vfs_closedir(d);
    return 1;
}

static int f_rename(lua_State *L)
{
    if (rename(luaL_checkstring(L, 1), luaL_checkstring(L, 2)) < 0) return fail(L, "could not rename");
    lua_pushboolean(L, 1);
    return 1;
}

static int f_copy(lua_State *L)
{
    const char *from = luaL_checkstring(L, 1), *to = luaL_checkstring(L, 2);
    bool cb = lua_isfunction(L, 3);
    int in = open(from, O_RDONLY);
    if (in < 0) return fail(L, "cannot read the file");
    struct stat st;
    fstat(in, &st);
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { close(in); return fail(L, "cannot write there"); }
    size_t chunk = 64 * 1024;
    char *buf = malloc(chunk);
    long long done = 0;
    int r = 0;
    while (buf) {
        ssize_t n = read(in, buf, chunk);
        if (n < 0) { r = -1; break; }
        if (n == 0) break;
        if (write(out, buf, (size_t)n) != n) { r = -2; break; }
        done += n;
        runtime_keepalive();
        if (cb && (done % (1 << 20) < (long long)chunk || done == st.st_size)) {
            lua_pushvalue(L, 3);
            lua_pushinteger(L, (lua_Integer)done);
            lua_pushinteger(L, (lua_Integer)st.st_size);
            lua_call(L, 2, 0);
        }
    }
    free(buf);
    close(in);
    fsync(out);
    close(out);
    if (!buf || r < 0) { unlink(to); return fail(L, r == -2 ? "the card is full" : "read error"); }
    lua_pushboolean(L, 1);
    return 1;
}

static int f_space(lua_State *L)
{
    struct vfs_statfs sf;
    if (vfs_statfs("/", &sf) < 0) return 0;
    lua_createtable(L, 0, 2);
    SETF_I("total", (long long)(sf.blocks * sf.block_size));
    SETF_I("free", (long long)(sf.blocks_free * sf.block_size));
    return 1;
}

/* ------------------------------------------------------------ gx.storage (Settings > Storage) */

/* gx.storage.usage() -> { total, free, scanned, ms, categories = { {id, label, bytes, files}, ... } } */
static int st_usage(lua_State *L)
{
    static struct storage_usage u;
    storage_measure(&u);
    lua_createtable(L, 0, 6);
    SETF_I("total", (long long)u.total);
    SETF_I("free", (long long)u.free);
    SETF_I("scanned", (long long)u.scanned);
    SETF_I("ms", (long long)u.ms);
    lua_createtable(L, SC_COUNT, 0);
    for (int i = 0; i < SC_COUNT; i++) {
        lua_createtable(L, 0, 4);
        lua_pushstring(L, storage_cat_id(i)); lua_setfield(L, -2, "id");
        lua_pushstring(L, storage_cat_label(i)); lua_setfield(L, -2, "label");
        lua_pushinteger(L, (lua_Integer)u.bytes[i]); lua_setfield(L, -2, "bytes");
        lua_pushinteger(L, (lua_Integer)u.files[i]); lua_setfield(L, -2, "files");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "categories");
    return 1;
}

/* gx.storage.apps() -> { {id, name, package, data, cache, system}, ... } */
static int st_apps(lua_State *L)
{
    static struct storage_app a[64];
    int n = storage_apps(a, 64);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 6);
        lua_pushstring(L, a[i].id); lua_setfield(L, -2, "id");
        lua_pushstring(L, a[i].name); lua_setfield(L, -2, "name");
        lua_pushinteger(L, (lua_Integer)a[i].package); lua_setfield(L, -2, "package");
        lua_pushinteger(L, (lua_Integer)a[i].data); lua_setfield(L, -2, "data");
        lua_pushinteger(L, (lua_Integer)a[i].cache); lua_setfield(L, -2, "cache");
        lua_pushboolean(L, a[i].system); lua_setfield(L, -2, "system");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* gx.storage.largest(category_id, [n=20]) -> { {path, bytes}, ... } biggest first */
static int st_largest(lua_State *L)
{
    int c = storage_cat_from_id(luaL_checkstring(L, 1));
    int max = (int)luaL_optinteger(L, 2, 20);
    if (max < 1) max = 1;
    if (max > 50) max = 50;
    static struct storage_item it[50];
    int n = c < 0 ? 0 : storage_largest(c, it, max);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, it[i].path); lua_setfield(L, -2, "path");
        lua_pushinteger(L, (lua_Integer)it[i].bytes); lua_setfield(L, -2, "bytes");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* gx.storage.clean(what) -> bytes_freed, message | nil, err
 * what: "cache", "logs", "updates", "stats", "app_cache:<id>", "app_data:<id>" */
static int st_clean(lua_State *L)
{
    const char *what = luaL_checkstring(L, 1);
    struct gx_proc *p = proc_of(L);
    /* deleting other apps' data or the system's logs: only system packages */
    if (p && !p->pkg.system && (strncmp(what, "app_", 4) || !strstr(what, p->pkg.id))) {
        lua_pushnil(L); lua_pushstring(L, "not allowed for this app"); return 2;
    }
    char msg[128] = "";
    long long r = storage_clean(what, msg, sizeof(msg));
    if (r < 0) { lua_pushnil(L); lua_pushstring(L, "unknown"); return 2; }
    lua_pushinteger(L, (lua_Integer)r);
    lua_pushstring(L, msg);
    return 2;
}

static int st_retention(lua_State *L) { (void)L; storage_retention(true); return 0; }

/* ------------------------------------------------------------ gx.alarm (0.9) */

static void push_alarm(lua_State *L, const struct alarm *a)
{
    lua_createtable(L, 0, 12);
    lua_pushinteger(L, a->id); lua_setfield(L, -2, "id");
    lua_pushinteger(L, a->when); lua_setfield(L, -2, "time");
    lua_pushboolean(L, a->enabled); lua_setfield(L, -2, "enabled");
    lua_pushboolean(L, a->light); lua_setfield(L, -2, "light");
    lua_pushinteger(L, a->snooze_min ? a->snooze_min : 10); lua_setfield(L, -2, "snooze");
    lua_pushstring(L, a->title); lua_setfield(L, -2, "title");
    lua_pushstring(L, a->body); lua_setfield(L, -2, "body");
    lua_pushstring(L, a->action); lua_setfield(L, -2, "action");
    if (a->days) {
        lua_pushinteger(L, a->local_min / 60); lua_setfield(L, -2, "hour");
        lua_pushinteger(L, a->local_min % 60); lua_setfield(L, -2, "min");
        lua_createtable(L, 7, 0);
        int k = 0;
        for (int d = 0; d < 7; d++) if (a->days & (1u << d)) { lua_pushinteger(L, d); lua_rawseti(L, -2, ++k); }
        lua_setfield(L, -2, "days");
    }
}

/* gx.alarm.set{ [id], time = utc | hour =, min =, [days = {0..6}], title, [body], [action],
 *               [snooze = 10], [light = true], [enabled = true] } -> id | nil, err */
static int al_set(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    struct gx_proc *p = proc_of(L);
    struct alarm a;
    memset(&a, 0, sizeof(a));
    snprintf(a.owner, sizeof(a.owner), "%s", p ? p->pkg.id : "system");
    lua_getfield(L, 1, "id"); a.id = (uint32_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, 1, "time"); a.when = (uint32_t)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, 1, "hour"); int hour = (int)luaL_optinteger(L, -1, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "min"); int min = (int)luaL_optinteger(L, -1, 0); lua_pop(L, 1);
    lua_getfield(L, 1, "days");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1; i <= 7; i++) {
            lua_rawgeti(L, -1, i);
            if (lua_isinteger(L, -1)) { int d = (int)lua_tointeger(L, -1); if (d >= 0 && d < 7) a.days |= (uint8_t)(1u << d); }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "snooze"); a.snooze_min = (uint8_t)luaL_optinteger(L, -1, 10); lua_pop(L, 1);
    lua_getfield(L, 1, "light"); a.light = lua_isnil(L, -1) ? true : lua_toboolean(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "enabled"); a.enabled = lua_isnil(L, -1) ? true : lua_toboolean(L, -1); lua_pop(L, 1);
    const char *t = optfield(L, "title"), *b = optfield(L, "body"), *ac = optfield(L, "action");
    snprintf(a.title, sizeof(a.title), "%s", t ? t : "Alarm");
    snprintf(a.body, sizeof(a.body), "%s", b ? b : "");
    snprintf(a.action, sizeof(a.action), "%s", ac ? ac : "");
    if (hour >= 0) {
        if (hour > 23 || min < 0 || min > 59) { lua_pushnil(L); lua_pushstring(L, "bad time"); return 2; }
        a.local_min = (uint16_t)(hour * 60 + min);
        if (!a.days) a.when = alarm_next_time(time_wallclock_valid() ? (uint32_t)time_wallclock() : 0, a.local_min, 0x7F);
    }
    if (!time_wallclock_valid()) { lua_pushnil(L); lua_pushstring(L, "the clock is not set yet"); return 2; }
    if (!a.days && !a.when) { lua_pushnil(L); lua_pushstring(L, "no time given"); return 2; }
    uint32_t id = alarm_set(&a);
    if (!id) { lua_pushnil(L); lua_pushstring(L, "too many alarms"); return 2; }
    lua_pushinteger(L, id);
    return 1;
}

static int al_cancel(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    lua_pushboolean(L, alarm_cancel(p ? p->pkg.id : NULL, (uint32_t)luaL_checkinteger(L, 1)) == 0);
    return 1;
}

/* gx.alarm.list() -> this app's alarms */
static int al_list(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    static struct alarm a[ALARM_MAX];
    int k = alarm_list(p ? p->pkg.id : NULL, a, ALARM_MAX);
    lua_createtable(L, k, 0);
    for (int i = 0; i < k; i++) { push_alarm(L, &a[i]); lua_rawseti(L, -2, i + 1); }
    return 1;
}

/* gx.alarm.next() -> UTC time of the next alarm of any app, or nil */
static int al_next(lua_State *L)
{
    uint32_t t = alarms_next();
    if (!t) return 0;
    lua_pushinteger(L, t);
    return 1;
}

/* ------------------------------------------------------------ gx.users (0.9) */

void system_users_switch(const char *name);
void system_users_lock(void);
void system_users_choose(void);
void system_users_crypt(const char *name, const char *secret, bool on);

static bool privileged(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    return !p || p->pkg.system;
}
#define NEED_SYSTEM() do { if (!privileged(L)) { lua_pushnil(L); lua_pushstring(L, "only the system's own packages may do this"); return 2; } } while (0)

static enum user_lock lock_of(const char *s)
{
    return s && !strcmp(s, "pin") ? ULOCK_PIN : s && !strcmp(s, "password") ? ULOCK_PASSWORD : ULOCK_NONE;
}

static void push_user(lua_State *L, const struct user_info *u)
{
    lua_createtable(L, 0, 9);
    SETF_S("name", u->name); SETF_S("display", u->display); SETF_S("lock", users_lock_name(u->lock));
    SETF_B("encrypted", u->encrypted); SETF_B("admin", u->admin); SETF_B("current", u->current);
    SETF_B("unlocked", u->unlocked); SETF_B("converting", u->converting); SETF_I("created", u->created);
    char ap[96];
    if (users_avatar_path(u->name, ap, sizeof(ap)) == 0) SETF_S("avatar", ap);     /* 0.11: the picture's file */
}

static int us_list(lua_State *L)
{
    struct user_info u[USERS_MAX];
    int n = users_list(u, USERS_MAX);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { push_user(L, &u[i]); lua_rawseti(L, -2, i + 1); }
    return 1;
}
static int us_current(lua_State *L)
{
    struct user_info u;
    if (users_get(gx_user(), &u) < 0) { lua_pushstring(L, gx_user()); return 1; }
    push_user(L, &u);
    return 1;
}
static int ok_or_err(lua_State *L, int r, const char *err)
{
    if (r < 0) { lua_pushnil(L); lua_pushstring(L, err[0] ? err : "failed"); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}
/* gx.users.create{ name, display, lock = "none"|"pin"|"password", secret } */
static int us_create(lua_State *L)
{
    NEED_SYSTEM();
    luaL_checktype(L, 1, LUA_TTABLE);
    char err[160] = "";
    const char *name = optfield(L, "name"), *display = optfield(L, "display"), *lk = optfield(L, "lock"), *sec = optfield(L, "secret");
    return ok_or_err(L, users_create(name ? name : "", display, lock_of(lk), sec ? sec : "", err, sizeof(err)), err);
}
static int us_remove(lua_State *L)
{
    NEED_SYSTEM();
    char err[160] = "";
    const char *name = luaL_checkstring(L, 1);
    int r = users_remove(name, luaL_optstring(L, 2, ""), err, sizeof(err));
    if (r == 0) { char e2[8]; users_avatar_set(name, NULL, e2, sizeof(e2)); }
    return ok_or_err(L, r, err);
}
/* gx.users.set_avatar(name, picture_path | nil) -> true | nil, err (0.11).
 * The system's packages for anyone; other packages only for the user who is
 * signed in (a profile picture in an app's settings). */
static int us_set_avatar(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    if (!privileged(L) && strcmp(name, gx_user())) {
        lua_pushnil(L); lua_pushstring(L, "only for the user who is signed in"); return 2;
    }
    char err[160] = "";
    int r = users_avatar_set(name, luaL_optstring(L, 2, NULL), err, sizeof(err));
    if (r == 0) {
        struct gx_event ev = { .type = GXE_SETTING, .time = uptime_ms() };
        ksnprintf(ev.key, sizeof(ev.key), "users.avatar");               /* top bars redraw the picture */
        session_broadcast(&ev);
    }
    return ok_or_err(L, r, err);
}
/* gx.users.set_lock(name, old_secret, "pin"|"password"|"none", new_secret) */
static int us_set_lock(lua_State *L)
{
    NEED_SYSTEM();
    char err[160] = "";
    return ok_or_err(L, users_set_lock(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), lock_of(luaL_checkstring(L, 3)),
                                       luaL_optstring(L, 4, ""), err, sizeof(err)), err);
}
static int us_set_display(lua_State *L)
{
    NEED_SYSTEM();
    lua_pushboolean(L, users_set_display(luaL_checkstring(L, 1), luaL_checkstring(L, 2)) == 0);
    return 1;
}
static int us_verify(lua_State *L)
{
    NEED_SYSTEM();
    int r = users_verify(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""));
    lua_pushboolean(L, r == 0);
    if (r == -EAGAIN) { lua_pushinteger(L, users_wait_seconds(luaL_checkstring(L, 1))); return 2; }
    return 1;
}
static int us_recovery(lua_State *L)
{
    NEED_SYSTEM();
    char key[80], err[160] = "";
    int r = users_recovery_key(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), key, err, sizeof(err));
    if (r < 0) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    lua_pushstring(L, key);
    mbedtls_platform_zeroize(key, sizeof(key));
    return 1;
}
static int us_switch(lua_State *L) { NEED_SYSTEM(); system_users_switch(luaL_checkstring(L, 1)); lua_pushboolean(L, 1); return 1; }
static int us_lock(lua_State *L) { NEED_SYSTEM(); system_users_lock(); lua_pushboolean(L, 1); return 1; }
/* gx.users.choose(): the system's "who is reading?" screen (0.11, top bar). Not
 * privileged: switching still needs the other user's PIN or password. */
static int us_choose(lua_State *L) { system_users_choose(); lua_pushboolean(L, 1); return 1; }
/* gx.users.lock_now(): lock the reader (the lock screen of the user signed in), from any app's top bar */
static int us_lock_now(lua_State *L) { system_users_lock(); lua_pushboolean(L, 1); return 1; }
/* gx.users.encrypt(name, secret, on): the system encrypts or decrypts the home (its own screen) */
static int us_encrypt(lua_State *L)
{
    NEED_SYSTEM();
    const char *name = luaL_checkstring(L, 1), *sec = luaL_checkstring(L, 2);
    bool on = lua_toboolean(L, 3);
    if (users_verify(name, sec) != 0) { lua_pushnil(L); lua_pushstring(L, "The PIN or password is not right."); return 2; }
    system_users_crypt(name, sec, on);
    lua_pushboolean(L, 1);
    return 1;
}
/* gx.users.setup{ name, display, lock, secret, encrypt } : the first-start setup */
static int us_setup(lua_State *L)
{
    NEED_SYSTEM();
    luaL_checktype(L, 1, LUA_TTABLE);
    char err[160] = "";
    const char *name = optfield(L, "name"), *display = optfield(L, "display"), *lk = optfield(L, "lock"), *sec = optfield(L, "secret");
    lua_getfield(L, 1, "encrypt");
    bool enc = lua_toboolean(L, -1);
    lua_pop(L, 1);
    int r = users_setup_first(name ? name : "", display, lock_of(lk), sec ? sec : "", err, sizeof(err));
    if (r == 0 && enc && lock_of(lk) != ULOCK_NONE) system_users_crypt(name, sec, true);
    return ok_or_err(L, r, err);
}
static int us_secret_ok(lua_State *L)
{
    char err[96] = "";
    bool ok = users_secret_ok(lock_of(luaL_checkstring(L, 1)), luaL_checkstring(L, 2), err, sizeof(err));
    lua_pushboolean(L, ok);
    if (!ok) { lua_pushstring(L, err); return 2; }
    return 1;
}

/* ------------------------------------------------------------ gx.notify */

static int n_send(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    struct gx_proc *p = proc_of(L);
    const char *title = optfield(L, "title"), *body = optfield(L, "body"), *action = optfield(L, "action");
    uint32_t id = notify_post(p ? p->pkg.id : "system", p ? p->pkg.name : "System", title, body, action);
    if (!id) { lua_pushnil(L); lua_pushstring(L, notify_enabled() ? "nothing to show" : "notifications are turned off"); return 2; }
    lua_pushinteger(L, id);
    return 1;
}

static void push_notification(lua_State *L, const struct notification *x)
{
    lua_createtable(L, 0, 8);
    SETF_I("id", x->id); SETF_I("time", x->time); SETF_B("read", x->read);
    SETF_S("app", x->app); SETF_S("app_name", x->app_name); SETF_S("title", x->title); SETF_S("body", x->body);
    if (x->action[0]) SETF_S("action", x->action);
}

static int n_list(lua_State *L)
{
    static struct notification buf[NOTIFY_MAX];
    int n = notify_list(buf, NOTIFY_MAX);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { push_notification(L, &buf[i]); lua_rawseti(L, -2, i + 1); }
    return 1;
}

static int n_get(lua_State *L)
{
    struct notification x;
    if (!notify_get((uint32_t)luaL_checkinteger(L, 1), &x)) return 0;
    push_notification(L, &x);
    return 1;
}

static int n_unread(lua_State *L) { lua_pushinteger(L, notify_unread()); return 1; }
static int n_enabled(lua_State *L) { lua_pushboolean(L, notify_enabled()); return 1; }

static int n_read(lua_State *L)
{
    if (lua_istable(L, 1)) {
        uint32_t ids[NOTIFY_MAX];
        int n = 0;
        for (int i = 1; i <= (int)lua_rawlen(L, 1) && n < NOTIFY_MAX; i++) {
            lua_rawgeti(L, 1, i);
            ids[n++] = (uint32_t)lua_tointeger(L, -1);
            lua_pop(L, 1);
        }
        notify_mark_read(ids, n);
    } else notify_mark_read(NULL, -1);
    notify_flush(false);
    return 0;
}

static int n_clear(lua_State *L)
{
    notify_clear(lua_isnumber(L, 1) ? (uint32_t)lua_tointeger(L, 1) : 0);
    notify_flush(false);
    return 0;
}

void lapi_files_open(lua_State *L)
{
    static const luaL_Reg nf[] = {
        { "send", n_send }, { "list", n_list }, { "get", n_get }, { "unread", n_unread }, { "enabled", n_enabled },
        { "read", n_read }, { "clear", n_clear }, { NULL, NULL } };
    luaL_newlib(L, nf);
    lua_setfield(L, -2, "notify");

    static const luaL_Reg f[] = {
        { "manager", f_manager }, { "handlers", f_handlers }, { "open", f_open }, { "default", f_default },
        { "group", f_group }, { "pick", f_pick }, { "picked", f_picked }, { "result", f_result }, { "list", f_list },
        { "rename", f_rename }, { "copy", f_copy }, { "space", f_space }, { NULL, NULL } };
    luaL_newlib(L, f);
    lua_setfield(L, -2, "files");

    static const luaL_Reg st[] = {
        { "usage", st_usage }, { "apps", st_apps }, { "largest", st_largest }, { "clean", st_clean },
        { "apply_limits", st_retention }, { NULL, NULL } };
    luaL_newlib(L, st);
    lua_setfield(L, -2, "storage");

    static const luaL_Reg al[] = {
        { "set", al_set }, { "cancel", al_cancel }, { "list", al_list }, { "next", al_next }, { NULL, NULL } };
    luaL_newlib(L, al);
    lua_setfield(L, -2, "alarm");

    static const luaL_Reg us[] = {
        { "list", us_list }, { "current", us_current }, { "create", us_create }, { "remove", us_remove },
        { "set_lock", us_set_lock }, { "set_display", us_set_display }, { "verify", us_verify },
        { "recovery_key", us_recovery }, { "switch", us_switch }, { "lock", us_lock }, { "encrypt", us_encrypt },
        { "setup", us_setup }, { "secret_ok", us_secret_ok }, { "set_avatar", us_set_avatar }, { "choose", us_choose }, { "lock_now", us_lock_now }, { NULL, NULL } };
    luaL_newlib(L, us);
    lua_setfield(L, -2, "users");
}
