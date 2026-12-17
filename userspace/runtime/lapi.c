/*
 * GlyphexOS - Lua API: everything except graphics (docs/sdk/lua-api.md).
 */
#define LOG_TAG "lapi"
#include "runtime_internal.h"
#include <glyphex/i18n.h>
#include <glyphex/screens.h>
#include <glyphex/crash.h>
#include <glyphex/paths.h>
#include <glyphex/settings.h>
#include <glyphex/timezone.h>
#include <glyphex/packages.h>
#include <glyphex/books.h>
#include <glyphex/reading.h>
#include <glyphex/doc.h>
#include <glyphex/powermon.h>
#include <glyphex/hwstatus.h>
#include <glyphex/config.h>
#include <glyphex/vfs.h>
#include <glyphex/fb.h>
#include <glyphex/time.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/clipboard.h>
#include <errno.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

extern size_t heap_used(void);
extern size_t heap_total(void);
int lapi_push_image(lua_State *L, struct gfx_image *img);

#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

static int fail(lua_State *L, const char *msg)
{
    lua_pushnil(L);
    lua_pushstring(L, msg);
    return 2;
}

/* ------------------------------------------------------------ gx (base) */

static int g_log(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    klog(KLOG_INFO, p->pkg.id, "%s", luaL_checkstring(L, 1));
    return 0;
}
static int g_warn(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    klog(KLOG_WARN, p->pkg.id, "%s", luaL_checkstring(L, 1));
    return 0;
}
static int g_exit(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    ksnprintf(p->result, sizeof(p->result), "%s", luaL_optstring(L, 1, ""));
    lua_pushlightuserdata(L, &gx_exit_sentinel);
    return lua_error(L);
}
static int g_delay(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    lua_Integer ms = luaL_checkinteger(L, 1);
    p->waiting = true;
    vTaskDelay(pdMS_TO_TICKS(CLAMP(ms, 0, 10000)));
    p->waiting = false;
    p->busy_since = uptime_ms();
    return 0;
}
static int g_uptime(lua_State *L) { lua_pushinteger(L, uptime_ms()); return 1; }

/* ------------------------------------------------------------ gx.event / gx.timer */

static const char *const dirs[] = { "", "left", "right", "up", "down" };

static const char *const event_names[GXE_COUNT] = {
    "none", "tap", "long_press", "swipe", "down", "move", "up", "resume", "pause", "timer",
    "battery", "setting", "packages", "quit", "sleep", "wake", "wifi", "usb", "library", "web", "notify", "async",
    "clipboard",
};
const char *gx_event_name(int t) { return (t >= 0 && t < GXE_COUNT) ? event_names[t] : "none"; }

/* gx.screen mirrors everything for right-to-left languages: touches too */
#define EVX(v) (pr && pr->mirror ? fb_width() - 1 - (v) : (v))
static void push_event(lua_State *L, const struct gx_event *ev)
{
    struct gx_proc *pr = proc_of(L);
    int dy = pr ? pr->touch_dy : 0;                    /* gx.screen.set_viewport */
    lua_createtable(L, 0, 8);
    SETF_S("type", gx_event_name(ev->type));
    SETF_I("time", ev->time);
    switch (ev->type) {
    case GXE_TAP: case GXE_LONG_PRESS: case GXE_DOWN: case GXE_MOVE: case GXE_UP:
        SETF_I("x", EVX(ev->x));
        SETF_I("y", ev->y - dy);
        break;
    case GXE_SWIPE:
        SETF_I("x", EVX(ev->x)); SETF_I("y", ev->y - dy); SETF_I("x0", EVX(ev->x0)); SETF_I("y0", ev->y0 - dy);
        {
            int d = ev->dir < 5 ? ev->dir : 0;
            if (pr && pr->mirror && d) d = d == GXD_LEFT ? GXD_RIGHT : d == GXD_RIGHT ? GXD_LEFT : d;
            SETF_S("dir", dirs[d]);
        }
        break;
    case GXE_TIMER:
        SETF_I("id", ev->id);
        break;
    case GXE_SETTING:
        SETF_S("key", ev->key);
        break;
    case GXE_WIFI: case GXE_USB: case GXE_LIBRARY:
        SETF_S("what", ev->key);
        break;
    case GXE_WEB:
        SETF_I("id", ev->id);
        SETF_S("what", ev->key);
        break;
    case GXE_NOTIFY: case GXE_ASYNC: case GXE_CLIPBOARD:
        SETF_I("id", ev->id);
        SETF_S("key", ev->key);
        break;
    case GXE_RESUME:
        SETF_S("result", ev->key);
        SETF_B("failed", ev->id == 1);
        break;
    case GXE_PAUSE: case GXE_QUIT:
        SETF_S("reason", ev->key);
        break;
    default:
        break;
    }
}

static int e_wait(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    int timeout = lua_isnoneornil(L, 1) ? -1 : (int)luaL_checkinteger(L, 1);
    struct gx_event ev;
    if (!proc_wait_event(p, &ev, timeout)) return 0;
    /* gx.event.wait(timeout, true): a finger moving faster than the program
     * draws gives only its newest position (sliders follow the finger
     * instead of replaying every old point; pen strokes keep them all). */
    struct gx_event nx;
    while (lua_toboolean(L, 2) && ev.type == GXE_MOVE && xQueuePeek(p->q, &nx, 0) == pdTRUE &&
           nx.type == GXE_MOVE && nx.id == ev.id && xQueueReceive(p->q, &nx, 0) == pdTRUE)
        ev = nx;
    push_event(L, &ev);
    return 1;
}

static int e_flush(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    struct gx_event ev;
    int n = 0;
    while (xQueueReceive(p->q, &ev, 0) == pdTRUE) {
        if (ev.type == GXE_QUIT) { xQueueSendToFront(p->q, &ev, 0); break; }
        n++;
    }
    lua_pushinteger(L, n);
    return 1;
}

static int t_start(lua_State *L)
{
    int id = proc_timer_start(proc_of(L), (uint32_t)CLAMP(luaL_checkinteger(L, 1), 0, 86400000),
                              lua_toboolean(L, 2));
    if (id < 0) return fail(L, "too many timers");
    lua_pushinteger(L, id);
    return 1;
}
static int t_stop(lua_State *L) { proc_timer_stop(proc_of(L), (int)luaL_checkinteger(L, 1)); return 0; }

/* ------------------------------------------------------------ gx.package (own package) */

static int pk_read(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    size_t len;
    char *d = p->zip ? zip_read_name(p->zip, luaL_checkstring(L, 1), &len) : NULL;
    if (!d) return fail(L, "not in the package");
    lua_pushlstring(L, d, len);
    free(d);
    return 1;
}
static int pk_files(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    lua_newtable(L);
    for (int i = 0; p->zip && i < zip_count(p->zip); i++) {
        lua_pushstring(L, zip_name(p->zip, i));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static void push_package(lua_State *L, const struct package *p)
{
    lua_createtable(L, 0, 12);
    SETF_S("id", p->id); SETF_S("name", p->name); SETF_S("type", packages_type_name(p->type));
    SETF_B("topbar", p->topbar);
    SETF_B("system", p->system);
    SETF_B("background", p->autostart);
    SETF_S("version", p->version); SETF_S("author", p->author); SETF_S("description", p->description);
    SETF_S("path", p->path); SETF_S("permissions", p->permissions); SETF_I("api", p->api);
    SETF_I("size", p->size); SETF_B("valid", p->valid);
    if (p->opens[0]) SETF_S("opens", p->opens);
    if (!p->valid) SETF_S("error", p->error);
}

/* ------------------------------------------------------------ gx.fs */

/* Relative paths are relative to the package's data directory. */
static const char *fs_path(lua_State *L, int i, char *buf, size_t n)
{
    const char *path = luaL_checkstring(L, i);
    if (path[0] == '/') return path;
    ksnprintf(buf, n, "%s/.local/share/%s/%s", gx_home(), proc_of(L)->pkg.id, path);
    return buf;
}

static int fs_read(lua_State *L)
{
    char b[256];
    const char *path = fs_path(L, 1, b, sizeof(b));
    struct stat st;
    if (stat(path, &st) < 0) return fail(L, "no such file");
    if (st.st_size > 64 * 1024 * 1024) return fail(L, "file too large");
    char *d = malloc((size_t)st.st_size + 1);
    ssize_t n = d ? vfs_read_file(path, d, (size_t)st.st_size) : -1;
    if (n < 0) { free(d); return fail(L, "read error"); }
    lua_pushlstring(L, d, (size_t)n);
    free(d);
    return 1;
}
static int fs_write(lua_State *L)
{
    char b[256];
    const char *path = fs_path(L, 1, b, sizeof(b));
    size_t len;
    const char *data = luaL_checklstring(L, 2, &len);
    if (vfs_write_file(path, data, len, lua_toboolean(L, 3)) < 0) return fail(L, "write error");
    lua_pushboolean(L, 1);
    return 1;
}
static int fs_list(lua_State *L)
{
    char b[256];
    const char *path = fs_path(L, 1, b, sizeof(b));
    vfs_dir_t *d;
    if (vfs_opendir(path, &d) < 0) return fail(L, "cannot open directory");
    lua_newtable(L);
    struct vfs_dirent de;
    int i = 0;
    while (vfs_readdir(d, &de) > 0) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        lua_createtable(L, 0, 2);
        SETF_S("name", de.name);
        SETF_B("dir", de.type == 4);
        lua_rawseti(L, -2, ++i);
    }
    vfs_closedir(d);
    return 1;
}
static int fs_stat(lua_State *L)
{
    char b[256];
    struct stat st;
    if (stat(fs_path(L, 1, b, sizeof(b)), &st) < 0) return 0;
    lua_createtable(L, 0, 3);
    SETF_I("size", st.st_size);
    SETF_I("mtime", st.st_mtime);
    SETF_B("dir", S_ISDIR(st.st_mode));
    return 1;
}
static int fs_mkdir(lua_State *L)
{
    char b[256];
    lua_pushboolean(L, vfs_mkdir_p(fs_path(L, 1, b, sizeof(b)), 0755) == 0);
    return 1;
}
static int fs_remove(lua_State *L)
{
    char b[256];
    const char *path = fs_path(L, 1, b, sizeof(b));
    lua_pushboolean(L, vfs_unlink(path) == 0 || vfs_rmdir(path) == 0);
    return 1;
}

/* ------------------------------------------------------------ gx.power / gx.light */

static int pw_battery(lua_State *L)
{
    struct pm_status s;
    if (!powermon_status(&s)) return 0;
    lua_createtable(L, 0, 10);
    SETF_I("percent", s.percent); SETF_I("voltage_mv", s.voltage_mv); SETF_I("current_ma", s.current_ma);
    SETF_I("power_mw", s.power_mw); SETF_B("charging", s.charging); SETF_B("usb", s.usb);
    SETF_B("full", s.full); SETF_I("minutes_left", s.minutes_left); SETF_S("state", s.state);
    SETF_B("plugged", s.plugged); SETF_B("paused", s.paused); SETF_S("note", s.note ? s.note : "");
    SETF_S("reason", s.reason ? s.reason : "");
    SETF_B("done", s.reason && (!strcmp(s.reason, "limit") || !strcmp(s.reason, "full")));
    lua_pushnumber(L, s.temp_dc / 10.0); lua_setfield(L, -2, "temperature");
    SETF_I("charge_limit", settings_get_int("battery.charge_limit", 100));
    return 1;
}
static int pw_sleep(lua_State *L) { (void)L; session_sleep(); return 0; }
static int pw_action(lua_State *L, const char *key)
{
    char err[96];
    if (settings_action(key, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}
static int pw_poweroff(lua_State *L) { return pw_action(L, "system.power_off"); }
static int pw_restart(lua_State *L) { return pw_action(L, "system.restart"); }

static int li_get(lua_State *L)
{
    lua_createtable(L, 0, 3);
    SETF_B("on", settings_get_int("light.on", 0) != 0);
    SETF_I("brightness", settings_get_int("light.brightness", 30));
    SETF_I("warmth", settings_get_int("light.warmth", 30));
    return 1;
}
static int li_set(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    char err[96], v[16];
    static const char *const keys[][2] = { { "brightness", "light.brightness" }, { "warmth", "light.warmth" },
                                          { "on", "light.on" } };
    for (unsigned i = 0; i < ARRAY_SIZE(keys); i++) {
        int t = lua_getfield(L, 1, keys[i][0]);
        if (t != LUA_TNIL) {
            if (t == LUA_TBOOLEAN) ksnprintf(v, sizeof(v), "%d", lua_toboolean(L, -1));
            else ksnprintf(v, sizeof(v), "%d", (int)luaL_checkinteger(L, -1));
            if (settings_set(keys[i][1], v, err, sizeof(err)) < 0) return fail(L, err);
        }
        lua_pop(L, 1);
    }
    lua_pushboolean(L, 1);
    return 1;
}
/* Temporary level while a slider is dragged (not saved). */
static int li_preview(lua_State *L)
{
    light_set_percent((int)luaL_checkinteger(L, 1), (int)luaL_optinteger(L, 2, settings_get_int("light.warmth", 30)));
    return 0;
}

/* ------------------------------------------------------------ gx.settings */

static const char *const types[] = { "bool", "int", "enum", "action", "info", "text", "page" };

static void push_value(lua_State *L, const struct setting *s)
{
    char v[700];
    settings_get(s->key, v, sizeof(v));
    switch (s->type) {
    case SETTING_BOOL: lua_pushboolean(L, atoi(v) != 0); break;
    case SETTING_INT: lua_pushinteger(L, atoi(v)); break;
    case SETTING_ACTION: lua_pushnil(L); break;
    default: lua_pushstring(L, v); break;
    }
}

static void push_setting(lua_State *L, const struct setting *s)
{
    lua_createtable(L, 0, 16);
    SETF_S("key", s->key); SETF_S("category", s->category); SETF_S("label", T(s->label));
    SETF_S("help", s->help ? T(s->help) : ""); SETF_S("type", types[s->type]);
    if (s->type == SETTING_INT) {
        SETF_I("min", s->min); SETF_I("max", s->max); SETF_I("step", s->step ? s->step : 1);
    }
    SETF_S("unit", s->unit ? s->unit : "");
    if (s->def) SETF_S("default", s->def);
    SETF_B("restart", s->flags & SETTING_RESTART);
    SETF_B("advanced", s->flags & SETTING_ADVANCED);
    SETF_B("future", s->flags & SETTING_FUTURE);
    if (s->section) SETF_S("section", T(s->section));
    if (s->page) SETF_S("page", s->page);
    if (s->owner) SETF_S("owner", s->owner);
    if (s->type == SETTING_TEXT) { SETF_I("max", s->max > 0 ? s->max : 63); SETF_B("secret", s->flags & SETTING_SECRET); }
    if (s->type == SETTING_ENUM) {
        struct setting_option *opts = malloc(SETTINGS_MAX_OPTIONS * sizeof(*opts));
        int n = opts ? settings_options(s, opts, SETTINGS_MAX_OPTIONS) : 0;
        char cur[96];
        settings_get(s->key, cur, sizeof(cur));
        const char *cur_label = NULL, *cur_detail = NULL, *cur_group = NULL;
        bool grouped = false;
        lua_createtable(L, n, 0);
        for (int i = 0; i < n; i++) {
            lua_createtable(L, 0, 4);
            SETF_S("value", opts[i].value);
            SETF_S("label", T(opts[i].label));
            if (opts[i].group) { SETF_S("group", T(opts[i].group)); grouped = true; }
            if (opts[i].detail) SETF_S("detail", T(opts[i].detail));
            lua_rawseti(L, -2, i + 1);
            if (!strcmp(opts[i].value, cur)) {
                cur_label = opts[i].label; cur_detail = opts[i].detail; cur_group = opts[i].group;
            }
        }
        lua_setfield(L, -2, "options");
        SETF_B("grouped", grouped);
        if (cur_label) SETF_S("value_label", T(cur_label));
        if (cur_detail) SETF_S("value_detail", T(cur_detail));
        if (cur_group) SETF_S("value_group", T(cur_group));
        free(opts);
    }
    push_value(L, s);
    lua_setfield(L, -2, "value");
}

static int st_categories(lua_State *L)
{
    int n = settings_category_count();
    bool all = lua_toboolean(L, 1);          /* gx.settings.categories(true): also hidden pages */
    lua_createtable(L, n, 0);
    int k = 0;
    for (int i = 0; i < n; i++) {
        const struct setting_category *c = settings_category(i);
        if (c->hidden && !all) continue;
        lua_createtable(L, 0, 5);
        SETF_B("hidden", c->hidden);
        SETF_S("id", c->id); SETF_S("label", T(c->label)); SETF_S("icon", c->icon);
        SETF_S("description", T(c->description));
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}
static int st_list(lua_State *L)
{
    const char *cat = luaL_optstring(L, 1, NULL);
    struct setting *list = malloc(160 * sizeof(*list));
    if (!list) return fail(L, "out of memory");
    int n = settings_list(cat, list, 160);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        push_setting(L, &list[i]);
        lua_rawseti(L, -2, i + 1);
    }
    free(list);
    return 1;
}
static int st_describe(lua_State *L)
{
    const struct setting *s = settings_find(luaL_checkstring(L, 1));
    if (!s) return 0;
    push_setting(L, s);
    return 1;
}
static int st_get(lua_State *L)
{
    const struct setting *s = settings_find(luaL_checkstring(L, 1));
    if (!s) return 0;
    push_value(L, s);
    return 1;
}
static int st_set(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    char v[700], err[128];
    if (lua_isboolean(L, 2)) ksnprintf(v, sizeof(v), "%d", lua_toboolean(L, 2));
    else ksnprintf(v, sizeof(v), "%s", luaL_tolstring(L, 2, NULL));
    if (settings_set(key, v, err, sizeof(err)) < 0) {
        LOGW("settings.set(%s) refused: %s", key, err);
        return fail(L, err);
    }
    lua_pushboolean(L, 1);
    return 1;
}
static int st_action(lua_State *L)
{
    char err[128];
    if (settings_action(luaL_checkstring(L, 1), err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

/* ------------------------------------------------------------ gx.packages */

static int pg_list(lua_State *L)
{
    const char *type = luaL_optstring(L, 1, NULL);
    lua_newtable(L);
    int k = 0;
    for (int i = 0; i < packages_count(); i++) {
        const struct package *p = packages_at(i);
        /* file managers are apps too (launchers list them with "app") */
        if (type && strcmp(type, packages_type_name(p->type)) && !(p->type == PKG_FILES && !strcmp(type, "app"))) continue;
        push_package(L, p);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}
static int pg_get(lua_State *L)
{
    const struct package *p = packages_find(luaL_checkstring(L, 1));
    if (!p) return 0;
    push_package(L, p);
    return 1;
}
static int pg_launch(lua_State *L)
{
    char err[160];
    if (runtime_launch(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), err, sizeof(err)) < 0)
        return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}
static int pg_rescan(lua_State *L)
{
    int n = packages_scan();
    runtime_packages_changed();          /* an updated app in the background starts again */
    lua_pushinteger(L, n);
    struct gx_event ev = { .type = GXE_PACKAGES, .time = uptime_ms() };
    session_broadcast(&ev);
    return 1;
}

/* gx.packages.health(id) -> { failures = n, error = "...", time = unix }
 * failures: how many times in a row it stopped with an error, was stopped as
 * "not responding" or had to be removed (0 = fine). */
static int pg_health(lua_State *L)
{
    char err[160];
    uint32_t when;
    int n = crash_count(luaL_checkstring(L, 1), err, sizeof(err), &when);
    lua_createtable(L, 0, 3);
    SETF_I("failures", n);
    SETF_S("error", err);
    SETF_I("time", when);
    return 1;
}

/* gx.packages.reset(id) -> true, moved_to | nil, err : move its data aside
 * (kept as <id>.reset-<time>, never deleted) so it starts like new. */
static int pg_reset(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    char moved[288];
    /* It may still run in the background, with its files open and its old data in
     * memory (0.13: Matrix went on with an account whose folder was gone). */
    runtime_stop_background(id, "its data is being reset", 5000);
    int r = crash_reset_package(id, moved, sizeof(moved));
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "could not reset %s (error %d)", id, r); return 2; }
    lua_pushboolean(L, 1);
    lua_pushstring(L, moved);
    return 2;
}

/* ------------------------------------------------------------ gx.system / gx.time */

static int sy_info(lua_State *L)
{
    lua_createtable(L, 0, 12);
    SETF_S("name", GLYPHEX_NAME); SETF_S("version", GLYPHEX_VERSION); SETF_S("codename", "");
    SETF_S("build", g_build_info); SETF_I("api", GX_API_LEVEL); SETF_S("device", "Kobo Clara HD (N249)");
    SETF_I("uptime_ms", uptime_ms());
    SETF_I("memory_free", heap_total() - heap_used()); SETF_I("memory_total", heap_total());
    struct vfs_statfs sf;
    if (vfs_statfs("/", &sf) == 0) {
        SETF_I("storage_free", sf.blocks_free * sf.block_size);
        SETF_I("storage_total", sf.blocks * sf.block_size);
    }
    SETF_I("screen_width", fb_width()); SETF_I("screen_height", fb_height()); SETF_I("dpi", 300);
    struct gx_proc *p = proc_of(L);
    SETF_I("memory_used", p->mem); SETF_I("memory_limit", p->mem_limit);
    return 1;
}
static int sy_hardware(lua_State *L)
{
    lua_newtable(L);
    for (int i = 0; i < hwstatus_count(); i++) {
        const struct hw_item *it = hwstatus_get(i);
        lua_createtable(L, 0, 3);
        SETF_S("name", it->name); SETF_S("state", hwstatus_state_name(it->state)); SETF_S("detail", it->detail);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static int sy_boot_menu(lua_State *L) { (void)L; session_request_boot_menu(); return 0; }
static int sy_background(lua_State *L)
{
    if (runtime_background(proc_of(L)) < 0) return fail(L, "only an app in front can go to the background");
    lua_pushboolean(L, 1);
    return 1;
}
/* gx.system.set_user(name) -> true | nil, err : the first-start setup names
 * the user; the home folder becomes /home/<name> (renamed now). */
static int sy_set_user(lua_State *L)
{
    char err[120];
    if (user_set_name(luaL_checkstring(L, 1), err, sizeof(err)) < 0) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.system.screen(which) -> { picture = path | nil, text = "" } (0.11): the
 * user's own "sleep", "off", "restart" or "lock" screen.
 * gx.system.set_screen_picture(which, path | nil) -> true | nil, err: the
 * picture is copied (scaled, gray) to /etc/glyphex/screens; the system's own
 * packages only (Settings > Customize). Texts are settings screens.<which>.text. */
static int sy_screen(lua_State *L)
{
    const char *which = luaL_checkstring(L, 1);
    char path[96], text[160];
    lua_createtable(L, 0, 2);
    if (screens_image_path(which, path, sizeof(path)) == 0) SETF_S("picture", path);
    screens_text(which, text, sizeof(text));
    SETF_S("text", text);
    return 1;
}
static int sy_set_screen_picture(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    if (!p->pkg.system) return fail(L, "only the system's own packages may do this");
    char err[160] = "";
    if (screens_set_image(luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL), err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.packages.uninstall(id, [delete_data]) -> true | nil, err
 * Removes an app installed in the user's folders (never a built-in one).
 * delete_data also deletes its ~/.local/share, ~/.config and ~/.cache folders. */
static int pg_uninstall(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    bool data = lua_toboolean(L, 2);
    const struct package *p = packages_find(id);
    if (!p) { lua_pushnil(L); lua_pushfstring(L, "%s is not installed", id); return 2; }
    if (p->system) { lua_pushnil(L); lua_pushfstring(L, "%s is part of GlyphexOS", p->name); return 2; }
    runtime_stop_background(id, "it is being removed", 5000);
    if (proc_is_running(id)) { lua_pushnil(L); lua_pushfstring(L, "%s is open: close it first", p->name); return 2; }
    char path[192];
    ksnprintf(path, sizeof(path), "%s", p->path);
    if (vfs_unlink(path) < 0) { lua_pushnil(L); lua_pushfstring(L, "cannot remove %s", path); return 2; }
    if (data) {
        char d[200];
        ksnprintf(d, sizeof(d), "%s/.local/share/%s", gx_home(), id); vfs_remove_tree(d);
        ksnprintf(d, sizeof(d), "%s/.config/%s", gx_home(), id); vfs_remove_tree(d);
        ksnprintf(d, sizeof(d), "%s/.cache/%s", gx_home(), id); vfs_remove_tree(d);
    }
    LOGI("uninstalled %s (%s)%s", id, path, data ? " with its data" : "");
    packages_scan();
    struct gx_event ev = { .type = GXE_PACKAGES, .time = uptime_ms() };
    session_broadcast(&ev);
    lua_pushboolean(L, 1);
    return 1;
}

static int sy_home(lua_State *L)
{
    char v[96];
    settings_get("system.home", v, sizeof(v));
    lua_pushstring(L, v);
    return 1;
}
static int sy_set_home(lua_State *L)
{
    char err[128];
    if (settings_set("system.home", luaL_checkstring(L, 1), err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

static int tm_now(lua_State *L) { lua_pushinteger(L, (lua_Integer)time_wallclock()); return 1; }
static int tm_valid(lua_State *L) { lua_pushboolean(L, time_wallclock_valid()); return 1; }
/* gx.time.localtime([utc]) -> {year, month, day, hour, min, sec, wday, yday?} in the local time zone */
static int tm_local(lua_State *L)
{
    int64_t utc;
    if (lua_isnoneornil(L, 1)) {
        if (!time_wallclock_valid()) return 0;
        utc = (int64_t)time_wallclock();
    } else utc = (int64_t)luaL_checkinteger(L, 1);
    /* 0.9: a second argument names another time zone (world clocks) */
    int64_t loc = tz_local(utc);
    int off = tz_offset_min(utc);
    bool dst = false;
    if (lua_isstring(L, 2)) {
        const struct tz_city *c = tz_find(lua_tostring(L, 2));
        if (!c) return 0;
        off = tz_rule_offset_min(c->rule, utc, &dst);
        loc = utc + (int64_t)off * 60;
    }
    struct ktm t;
    unix_to_ktm((uint64_t)loc, &t);
    lua_createtable(L, 0, 9);
    SETF_I("year", t.year); SETF_I("month", t.mon); SETF_I("day", t.mday); SETF_I("hour", t.hour);
    SETF_I("min", t.min); SETF_I("sec", t.sec); SETF_I("wday", t.wday);
    SETF_I("offset", off); SETF_B("dst", dst);
    return 1;
}

/* gx.time.zones() -> { {id, region, city}, ... } every time zone the system knows (0.9) */
static int tm_zones(lua_State *L)
{
    int n = tz_count();
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        const struct tz_city *c = tz_at(i);
        lua_createtable(L, 0, 3);
        SETF_S("id", c->id); SETF_S("region", c->region); SETF_S("city", c->city);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static int tm_clock(lua_State *L)
{
    if (!time_wallclock_valid()) { lua_pushstring(L, "--:--"); return 1; }
    struct ktm t;
    unix_to_ktm((uint64_t)tz_local((int64_t)time_wallclock()), &t);
    char b[16];
    if (settings_get_int("time.24h", 1)) ksnprintf(b, sizeof(b), "%02d:%02d", t.hour, t.min);
    else ksnprintf(b, sizeof(b), "%d:%02d %s", t.hour % 12 ? t.hour % 12 : 12, t.min, t.hour < 12 ? "AM" : "PM");
    lua_pushstring(L, b);
    return 1;
}

/* ------------------------------------------------------------ gx.books */

static const char *status_name(int st) { return st == RS_FINISHED ? "finished" : st == RS_READING ? "reading" : "new"; }

static void push_state_fields(lua_State *L, const char *path)
{
    const struct reading_state *r = reading_state(path);
    lua_pushnumber(L, r ? r->progress / 10000.0 : 0.0); lua_setfield(L, -2, "progress");
    SETF_S("status", status_name(r ? r->status : RS_NEW));
    SETF_I("last_read", r ? r->last_read : 0);
    if (r && r->chapter[0]) SETF_S("chapter", r->chapter);
    if (r && r->reader[0]) SETF_S("reader", r->reader);
    if (r && r->prefer[0]) SETF_S("open_with", r->prefer);
    if (r && r->pages > 0) { SETF_I("page", r->page); SETF_I("pages", r->pages); }
    if (r) SETF_I("reading_seconds", r->seconds);
    if (r && r->words > 0) { SETF_I("words", r->words); SETF_I("words_left", r->words_left); }
}

static bool in_manga_folder(const char *path)
{
    for (const char *p = path; *p; p++)
        if (*p == '/' && !strncasecmp(p + 1, "manga/", 6)) return true;
    return false;
}

static void push_book(lua_State *L, const struct book *b)
{
    lua_createtable(L, 0, 24);
    SETF_S("path", b->path); SETF_S("title", b->title); SETF_S("author", b->author);
    SETF_S("format", b->format); SETF_S("kind", b->kind); SETF_I("size", b->size); SETF_I("mtime", b->mtime);
    SETF_B("has_cover", b->has_cover); SETF_S("language", b->language); SETF_S("folder", b->folder);
    if (b->year) SETF_I("year", b->year);
    /* Comics kept in a "Manga" folder are manga even when the file says
     * nothing (KCC files often have no ComicInfo Manga field): with the page
     * order on "Automatic" they read right to left. */
    bool manga = b->manga || (!strcmp(b->kind, "comic") && in_manga_folder(b->path));
    SETF_B("rtl", b->rtl); SETF_B("manga", manga);
    if (b->series[0]) {
        SETF_S("series", b->series);
        if (b->idx_major >= 0) {
            char label[32];
            books_number_label(b, label, sizeof(label));
            SETF_S("number", label);
            /* sortable value: 4.5 -> 4.005 keeps 4.10 after 4.9 */
            lua_pushnumber(L, b->idx_major + (b->idx_minor >= 0 ? (b->idx_minor + 1) / 100000.0 : 0));
            lua_setfield(L, -2, "index");
        }
    }
    push_state_fields(L, b->path);
}

static void need_scan(void) { if (books_count() == 0) books_scan(); }

/* gx.books.journal([since]) -> { {kind="session"|"finished", start, finish, seconds, pages,
 * from, to, path}, ... } oldest first: the reading journal (calendar, statistics) */
static void journal_push(const struct reading_journal_entry *e, void *ctx)
{
    lua_State *L = ctx;
    lua_createtable(L, 0, 8);
    SETF_S("kind", e->finished ? "finished" : "session");
    SETF_I("start", e->start); SETF_I("finish", e->end);
    if (!e->finished) {
        SETF_I("seconds", e->seconds); SETF_I("pages", e->pages);
        SETF_I("from", e->progress_from); SETF_I("to", e->progress_to);
        SETF_B("measured", e->measured);
        if (e->words) { SETF_I("words", e->words); SETF_I("word_seconds", e->word_seconds); }
    }
    SETF_S("path", e->path);
    lua_rawseti(L, -2, (int)lua_rawlen(L, -2) + 1);
}
static int bk_journal(lua_State *L)
{
    uint32_t since = (uint32_t)luaL_optinteger(L, 1, 0);
    lua_newtable(L);
    if (reading_journal(since, journal_push, L) < 0) return fail(L, "cannot read the reading log");
    return 1;
}

/* gx.books.list([kind]) */
static int bk_list(lua_State *L)
{
    need_scan();
    const char *kind = luaL_optstring(L, 1, NULL);
    lua_createtable(L, books_count(), 0);
    int n = 0;
    for (int i = 0; i < books_count(); i++) {
        if (kind && strcmp(books_at(i)->kind, kind)) continue;
        push_book(L, books_at(i));
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
static int bk_scan(lua_State *L) { lua_pushinteger(L, books_scan()); return 1; }
/* gx.books.changed(): files were added to ~/Books (the home manager rescans) */
static int bk_changed(lua_State *L) { (void)L; books_notify("files"); return 0; }

static int bk_get(lua_State *L)
{
    need_scan();
    const struct book *b = books_find(luaL_checkstring(L, 1));
    if (!b) return 0;
    push_book(L, b);
    return 1;
}

static void push_series(lua_State *L, const struct series *s)
{
    lua_createtable(L, 0, 12);
    SETF_S("name", s->name); SETF_S("kind", s->kind); SETF_I("count", s->count);
    int finished = 0, started = 0;
    uint32_t last = 0;
    double sum = 0;
    const char *resume = NULL;
    for (int k = 0; k < s->count; k++) {
        const struct book *b = books_at(s->books[k]);
        const struct reading_state *r = reading_state(b->path);
        if (r && r->status == RS_FINISHED) finished++;
        if (r && r->status != RS_NEW) started++;
        if (r) sum += r->progress / 10000.0;
        if (r && r->last_read > last && r->status == RS_READING) { last = r->last_read; resume = b->path; }
        if (r && r->last_read > last) last = r->last_read;
    }
    /* where to continue: the book being read, else the first unfinished one after the last finished */
    if (!resume) {
        int lastdone = -1;
        for (int k = 0; k < s->count; k++) {
            const struct reading_state *r = reading_state(books_at(s->books[k])->path);
            if (r && r->status == RS_FINISHED) lastdone = k;
        }
        int k = lastdone + 1 < s->count ? lastdone + 1 : 0;
        resume = books_at(s->books[k])->path;
    }
    SETF_I("finished", finished); SETF_I("started", started); SETF_I("unread", s->count - finished);
    lua_pushnumber(L, s->count ? sum / s->count : 0); lua_setfield(L, -2, "progress");
    SETF_I("last_read", last);
    SETF_S("continue", resume);
    SETF_S("cover", books_at(s->books[0])->path);
    const struct book *first = books_at(s->books[0]);
    SETF_S("author", first->author);
    lua_createtable(L, s->count, 0);
    for (int k = 0; k < s->count; k++) {
        push_book(L, books_at(s->books[k]));
        lua_rawseti(L, -2, k + 1);
    }
    lua_setfield(L, -2, "books");
}

/* gx.books.series([kind]) */
static int bk_series(lua_State *L)
{
    need_scan();
    const char *kind = luaL_optstring(L, 1, NULL);
    lua_createtable(L, books_series_count(), 0);
    int n = 0;
    for (int i = 0; i < books_series_count(); i++) {
        const struct series *s = books_series_at(i);
        if (kind && strcmp(s->kind, kind)) continue;
        push_series(L, s);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

static int bk_series_of(lua_State *L)
{
    need_scan();
    const struct series *s = books_series_of(luaL_checkstring(L, 1));
    if (!s) return 0;
    push_series(L, s);
    return 1;
}

static int bk_next(lua_State *L)
{
    need_scan();
    const struct book *b = books_series_next(luaL_checkstring(L, 1), (int)luaL_optinteger(L, 2, 1));
    if (!b) return 0;
    push_book(L, b);
    return 1;
}

/* gx.books.open(path, [reader_id]) */
static int bk_open(lua_State *L)
{
    char err[160];
    if (reading_open(luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL), err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.books.readers(path) -> reading managers that can open it */
static int bk_readers(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    const char *fmt = doc_format_of(path);
    char err[128];
    const char *def = reading_resolve(path, NULL, err, sizeof(err));
    const struct reading_state *r = reading_state(path);
    lua_newtable(L);
    int n = 0;
    for (int i = 0; fmt && i < packages_count(); i++) {
        const struct package *p = packages_at(i);
        if (!packages_reader_supports(p, fmt)) continue;
        lua_createtable(L, 0, 4);
        SETF_S("id", p->id); SETF_S("name", p->name); SETF_S("version", p->version);
        SETF_B("default", def && !strcmp(def, p->id));
        SETF_B("chosen", r && !strcmp(r->prefer, p->id));
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

static int bk_set_reader(lua_State *L)
{
    reading_set_preferred(luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL));
    return 0;
}

static int bk_mark(lua_State *L)
{
    static const char *const names[] = { "new", "reading", "finished", NULL };
    reading_set_status(luaL_checkstring(L, 1), (enum reading_status)luaL_checkoption(L, 2, NULL, names));
    return 0;
}

static int bk_forget(lua_State *L) { reading_forget(luaL_checkstring(L, 1)); return 0; }

static int bk_formats(lua_State *L)
{
    lua_newtable(L);
    for (int i = 0; doc_formats[i]; i++) {
        lua_createtable(L, 0, 4);
        SETF_S("id", doc_formats[i]);
        SETF_S("label", doc_format_label(doc_formats[i]));
        SETF_S("kind", doc_format_kind(doc_formats[i]));
        char fake[32], err[96];
        ksnprintf(fake, sizeof(fake), "x.%s", !strcmp(doc_formats[i], "kepub") ? "kepub.epub"
                                              : !strcmp(doc_formats[i], "image") ? "png" : doc_formats[i]);
        const char *id = reading_resolve(fake, NULL, err, sizeof(err));
        if (id) SETF_S("reader", id);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* ------------------------------------------------------------ gx.reader */

static const char *my_book(lua_State *L) { return proc_of(L)->arg; }

static int rd_book(lua_State *L)
{
    const char *path = my_book(L);
    if (!path[0]) return 0;
    need_scan();
    const struct book *b = books_find(path);
    if (b) { push_book(L, b); return 1; }
    /* not in the library (outside ~/Books): describe it from the file */
    lua_createtable(L, 0, 8);
    SETF_S("path", path);
    const char *fmt = doc_format_of(path);
    SETF_S("format", fmt ? fmt : "");
    SETF_S("kind", doc_format_kind(fmt));
    const char *base = strrchr(path, '/');
    SETF_S("title", base ? base + 1 : path);
    SETF_S("author", "");
    push_state_fields(L, path);
    return 1;
}

static int rd_state(lua_State *L)
{
    const struct reading_state *r = reading_state(my_book(L));
    if (!r) return 0;
    lua_createtable(L, 0, 8);
    SETF_S("position", r->position);
    lua_pushnumber(L, r->progress / 10000.0); lua_setfield(L, -2, "progress");
    SETF_S("chapter", r->chapter);
    SETF_I("page", r->page); SETF_I("pages", r->pages);
    SETF_S("status", status_name(r->status));
    SETF_I("last_read", r->last_read);
    return 1;
}

/* gx.reader.save{ position =, progress = 0..1, chapter =, page =, pages =, finished =,
 *                 read = { seconds, pages, words, word_seconds, words_total, words_left } }
 * read (0.13): what was really read since the last save, see reading.h. */
static int rd_save(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    struct gx_proc *p = proc_of(L);
    lua_getfield(L, 1, "position"); const char *pos = lua_tostring(L, -1);
    lua_getfield(L, 1, "chapter"); const char *ch = lua_tostring(L, -1);
    lua_getfield(L, 1, "progress"); int prog = lua_isnumber(L, -1) ? (int)(lua_tonumber(L, -1) * 10000 + 0.5) : -1;
    lua_getfield(L, 1, "page"); int page = (int)lua_tointeger(L, -1);
    lua_getfield(L, 1, "pages"); int pages = (int)lua_tointeger(L, -1);
    lua_getfield(L, 1, "finished"); bool fin = lua_toboolean(L, -1);
    if (lua_getfield(L, 1, "read") == LUA_TTABLE) {
        struct reading_measure m = { 0 };
        lua_getfield(L, -1, "seconds"); m.seconds = (uint32_t)lua_tonumber(L, -1);
        lua_getfield(L, -2, "pages"); m.pages = (int)lua_tonumber(L, -1);
        lua_getfield(L, -3, "words"); m.words = (int)lua_tonumber(L, -1);
        lua_getfield(L, -4, "word_seconds"); m.word_seconds = (uint32_t)lua_tonumber(L, -1);
        lua_getfield(L, -5, "words_total"); m.words_total = (int32_t)lua_tonumber(L, -1);
        lua_getfield(L, -6, "words_left"); m.words_left = (int32_t)lua_tonumber(L, -1);
        lua_pop(L, 6);
        reading_measured(p->arg, &m);
    }
    reading_update(p->arg, p->pkg.id, prog, pos, ch, page, pages, fin);
    lua_pop(L, 7);
    return 0;
}

static int rd_next(lua_State *L)
{
    need_scan();
    const struct book *b = books_series_next(my_book(L), (int)luaL_optinteger(L, 1, 1));
    if (!b) return 0;
    push_book(L, b);
    return 1;
}

/* gx.reader.open(path): close this reading manager and open another book
 * (the next chapter...). Does not return. */
static int rd_open(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    ksnprintf(p->chain, sizeof(p->chain), "%s", luaL_checkstring(L, 1));
    ksnprintf(p->result, sizeof(p->result), "open");
    lua_pushlightuserdata(L, &gx_exit_sentinel);
    return lua_error(L);
}

static const luaL_Reg reader_funcs[] = {
    { "book", rd_book }, { "state", rd_state }, { "save", rd_save }, { "next", rd_next }, { "open", rd_open },
    { NULL, NULL },
};

/* ------------------------------------------------------------ gx.clipboard (0.10, API 5) */

static void push_clip_info(lua_State *L, const struct clip_info *ci)
{
    lua_createtable(L, 0, 7);
    SETF_I("id", ci->id);
    SETF_I("time", (lua_Integer)(ci->time_ms / 1000u));      /* Unix seconds, 0 = clock was not set */
    SETF_I("size", ci->len);
    SETF_B("pinned", ci->pinned);
    SETF_S("source", ci->source);
    SETF_S("preview", ci->preview);
}

/* gx.clipboard.get() -> text, info | nil */
static int cb_get(lua_State *L)
{
    struct clip_info ci;
    size_t n;
    char *t = lua_isnoneornil(L, 1) ? clipboard_get(&n, &ci) : clipboard_get_entry((uint32_t)luaL_checkinteger(L, 1), &n, &ci);
    if (!t) return 0;
    lua_pushlstring(L, t, n);
    free(t);
    push_clip_info(L, &ci);
    return 2;
}
/* gx.clipboard.set(text, [source]) -> id: source defaults to the app's name */
static int cb_set(lua_State *L)
{
    size_t n;
    const char *t = luaL_checklstring(L, 1, &n);
    const char *src = luaL_optstring(L, 2, proc_of(L)->pkg.name);
    int id = clipboard_set(t, n, src);
    if (id < 0) return fail(L, id == -EINVAL ? "nothing to copy" : "out of memory");
    lua_pushinteger(L, id);
    return 1;
}
static int cb_history(lua_State *L)
{
    int max = (int)luaL_optinteger(L, 1, CLIP_MAX_ITEMS);
    if (max < 1) max = 1;
    if (max > CLIP_MAX_ITEMS) max = CLIP_MAX_ITEMS;
    struct clip_info *ci = malloc((size_t)max * sizeof(*ci));
    if (!ci) return fail(L, "out of memory");
    int n = clipboard_list(ci, max);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { push_clip_info(L, &ci[i]); lua_rawseti(L, -2, i + 1); }
    free(ci);
    return 1;
}
static int cb_result(lua_State *L, int r)
{
    if (r < 0) return fail(L, "no such clipboard entry");
    lua_pushboolean(L, 1);
    return 1;
}
static int cb_use(lua_State *L) { return cb_result(L, clipboard_use((uint32_t)luaL_checkinteger(L, 1))); }
static int cb_remove(lua_State *L) { return cb_result(L, clipboard_remove((uint32_t)luaL_checkinteger(L, 1))); }
static int cb_pin(lua_State *L)
{
    return cb_result(L, clipboard_pin((uint32_t)luaL_checkinteger(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)));
}
static int cb_clear(lua_State *L) { clipboard_clear(lua_isnone(L, 1) || lua_toboolean(L, 1)); return 0; }
static int cb_seq(lua_State *L) { lua_pushinteger(L, clipboard_seq()); return 1; }

/* ------------------------------------------------------------ registration */

static void lib(lua_State *L, const char *name, const luaL_Reg *fns)
{
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    lua_setfield(L, -2, name);
}

void lapi_open(lua_State *L, struct gx_proc *p)
{
    static const luaL_Reg base[] = {
        { "log", g_log }, { "warn", g_warn }, { "exit", g_exit }, { "delay", g_delay }, { "uptime", g_uptime },
        { NULL, NULL } };
    static const luaL_Reg event[] = { { "wait", e_wait }, { "flush", e_flush }, { NULL, NULL } };
    static const luaL_Reg timer[] = { { "start", t_start }, { "stop", t_stop }, { NULL, NULL } };
    static const luaL_Reg fs[] = {
        { "read", fs_read }, { "write", fs_write }, { "list", fs_list }, { "stat", fs_stat },
        { "mkdir", fs_mkdir }, { "remove", fs_remove }, { NULL, NULL } };
    static const luaL_Reg power[] = {
        { "battery", pw_battery }, { "sleep", pw_sleep }, { "poweroff", pw_poweroff },
        { "restart", pw_restart }, { NULL, NULL } };
    static const luaL_Reg light[] = { { "get", li_get }, { "set", li_set }, { "preview", li_preview },
                                      { NULL, NULL } };
    static const luaL_Reg settings[] = {
        { "categories", st_categories }, { "list", st_list }, { "describe", st_describe }, { "get", st_get },
        { "set", st_set }, { "action", st_action }, { NULL, NULL } };
    static const luaL_Reg packages[] = {
        { "list", pg_list }, { "get", pg_get }, { "launch", pg_launch }, { "rescan", pg_rescan },
          { "health", pg_health }, { "reset", pg_reset }, { "uninstall", pg_uninstall },
        { NULL, NULL } };
    static const luaL_Reg system[] = {
        { "info", sy_info }, { "hardware", sy_hardware }, { "boot_menu", sy_boot_menu },
        { "home", sy_home }, { "set_home", sy_set_home }, { "background", sy_background },
        { "set_user", sy_set_user }, { "screen", sy_screen }, { "set_screen_picture", sy_set_screen_picture }, { NULL, NULL } };
    static const luaL_Reg tm[] = { { "now", tm_now }, { "valid", tm_valid }, { "localtime", tm_local },
                                   { "clock", tm_clock }, { "zones", tm_zones }, { NULL, NULL } };
    static const luaL_Reg books[] = {
        { "list", bk_list }, { "scan", bk_scan }, { "changed", bk_changed }, { "get", bk_get }, { "open", bk_open }, { "series", bk_series },
        { "series_of", bk_series_of }, { "next", bk_next }, { "readers", bk_readers }, { "set_reader", bk_set_reader },
        { "mark", bk_mark }, { "forget", bk_forget }, { "formats", bk_formats }, { "journal", bk_journal }, { NULL, NULL } };
    static const luaL_Reg pkg[] = { { "read", pk_read }, { "files", pk_files }, { NULL, NULL } };
    static const luaL_Reg clip[] = {
        { "get", cb_get }, { "set", cb_set }, { "history", cb_history }, { "use", cb_use }, { "remove", cb_remove },
        { "pin", cb_pin }, { "clear", cb_clear }, { "seq", cb_seq }, { NULL, NULL } };

    luaL_newlib(L, base);
    SETF_S("version", GLYPHEX_VERSION);
    SETF_I("api", GX_API_LEVEL);
    lib(L, "event", event);
    lib(L, "timer", timer);
    lib(L, "fs", fs);
    lib(L, "power", power);
    lib(L, "light", light);
    lib(L, "settings", settings);
    lib(L, "packages", packages);
    lib(L, "system", system);
    lib(L, "time", tm);
    lib(L, "books", books);
    lib(L, "reader", reader_funcs);
    lib(L, "clipboard", clip);

    /* gx.package: this package's manifest, directories and archive access. */
    push_package(L, &p->pkg);
    luaL_setfuncs(L, pkg, 0);
    char dir[192];
    ksnprintf(dir, sizeof(dir), "%s/.local/share/%s", gx_home(), p->pkg.id); SETF_S("data_dir", dir);
    ksnprintf(dir, sizeof(dir), "%s/.config/%s", gx_home(), p->pkg.id); SETF_S("config_dir", dir);
    ksnprintf(dir, sizeof(dir), "%s/.cache/%s", gx_home(), p->pkg.id); SETF_S("cache_dir", dir);
    SETF_S("arg", p->arg);
    lua_setfield(L, -2, "package");

    /* Standard locations. */
    lua_createtable(L, 0, 6);
    {   /* the real home (/home/<user>), not the /home/reader default */
        char hp[96];
        const char *h = gx_home();
        SETF_S("home", h); SETF_S("user", gx_user()); SETF_S("books", gx_books_dir());
        ksnprintf(hp, sizeof(hp), "%s/Apps", h); SETF_S("apps", hp);
        ksnprintf(hp, sizeof(hp), "%s/Homes", h); SETF_S("homes", hp);
        ksnprintf(hp, sizeof(hp), "%s/Readers", h); SETF_S("readers", hp);
        ksnprintf(hp, sizeof(hp), "%s/Fonts", h); SETF_S("fonts", hp);
        ksnprintf(hp, sizeof(hp), "%s/Dictionaries", h); SETF_S("dictionaries", hp);
        SETF_S("lua", GX_LUA_LIB_DIR); SETF_S("share", GX_SHARE_DIR); SETF_S("system_fonts", GX_SYS_FONTS_DIR);
        SETF_S("system_packages", GX_SYS_PACKAGES_DIR);
    }
    lua_setfield(L, -2, "paths");

    lapi_gfx_open(L);
    lapi_doc_open(L);
    lapi_net_open(L);
    lapi_files_open(L);
    lapi_gray_open(L);
    lapi_i18n_open(L);
    lua_setglobal(L, "gx");
}
