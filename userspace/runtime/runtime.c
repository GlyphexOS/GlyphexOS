/*
 * GlyphexOS - runtime: processes (Lua states in tasks), the process stack,
 * and the session layer (gestures, sleep, hang detection).
 * See include/glyphex/runtime.h and docs/sdk/architecture.md.
 */
#define LOG_TAG "runtime"
#include "runtime_internal.h"
#include <glyphex/vpn.h>
#include <glyphex/energy.h>
#include <glyphex/i18n.h>
#include <glyphex/native.h>
#include <glyphex/reading.h>
#include <glyphex/paths.h>
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/fb.h>
#include <glyphex/crash.h>
#include <glyphex/gfx.h>
#include <glyphex/screens.h>
#include <glyphex/epdc.h>
#include <glyphex/powermon.h>
#include <glyphex/frontlight.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include "lualib.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_STACK        4
#define HOME_MEM_LIMIT   (96u << 20)
#define APP_MEM_LIMIT    (48u << 20)
#define READER_MEM_LIMIT (112u << 20)
#define TASK_STACK_WORDS (32 * 1024)           /* 128 KB: Lua recursion uses the C stack */
#define HANG_FG_MS       20000
#define HANG_BG_MS       60000
#define TAP_SLOP         40
#define LONG_PRESS_MS    600
#define SWIPE_MIN        110

int gx_exit_sentinel;

static struct gx_proc *stack[MAX_STACK];
/* Apps that keep running behind the home manager (gx.system.background):
 * no screen, no input, but timers, network and events (chat apps). */
#define MAX_BG 8
static struct gx_proc *bg[MAX_BG];
static int nbg;
static int nstack;
static kmutex_t stack_lock;
static char home_error[640];
static bool home_failed, home_ran;
static volatile bool system_ui;
static volatile bool boot_menu_req;

/* ------------------------------------------------------------ helpers */


void runtime_set_system_ui(bool on) { system_ui = on; }
bool runtime_system_ui(void) { return system_ui; }

bool proc_is_foreground(const struct gx_proc *p)
{
    return !system_ui && nstack > 0 && stack[nstack - 1] == p && !session_sleeping();
}

static struct gx_proc *top(void) { return nstack ? stack[nstack - 1] : NULL; }

static void post(struct gx_proc *p, const struct gx_event *ev)
{
    if (p && p->q && xQueueSend(p->q, ev, 0) != pdTRUE)
        LOGD("%s: event queue full, dropped %s", p->pkg.id, gx_event_name(ev->type));
}

static void post_type(struct gx_proc *p, int type, const char *key)
{
    struct gx_event ev = { .type = (uint8_t)type, .time = uptime_ms() };
    if (key) ksnprintf(ev.key, sizeof(ev.key), "%s", key);
    post(p, &ev);
}

/* ------------------------------------------------------------ timers */

int proc_timer_start(struct gx_proc *p, uint32_t ms, bool repeat)
{
    for (int i = 0; i < PROC_TIMERS; i++)
        if (!p->timers[i].id) {
            p->timers[i].id = ++p->next_timer;
            p->timers[i].due = uptime_ms() + ms;
            p->timers[i].period = repeat ? (ms ? ms : 1) : 0;
            return p->timers[i].id;
        }
    return -1;
}

void proc_timer_stop(struct gx_proc *p, int id)
{
    for (int i = 0; i < PROC_TIMERS; i++)
        if (p->timers[i].id == id) p->timers[i].id = 0;
}

bool proc_wait_event(struct gx_proc *p, struct gx_event *ev, int timeout_ms)
{
    uint32_t start = uptime_ms();
    p->waiting = true;
    for (;;) {
        uint32_t now = uptime_ms();
        int next = -1;
        for (int i = 0; i < PROC_TIMERS; i++)
            if (p->timers[i].id && (next < 0 || (int32_t)(p->timers[i].due - p->timers[next].due) < 0))
                next = i;
        if (next >= 0 && (int32_t)(now - p->timers[next].due) >= 0) {
            *ev = (struct gx_event){ .type = GXE_TIMER, .id = p->timers[next].id, .time = now };
            if (p->timers[next].period) p->timers[next].due = now + p->timers[next].period;
            else p->timers[next].id = 0;
            break;
        }
        uint32_t wait = UINT32_MAX;
        if (timeout_ms >= 0) {
            uint32_t el = now - start;
            if (el >= (uint32_t)timeout_ms) { p->waiting = false; p->busy_since = uptime_ms(); return false; }
            wait = (uint32_t)timeout_ms - el;
        }
        if (next >= 0) {
            uint32_t t = p->timers[next].due - now;
            if (t < wait) wait = t;
        }
        if (p->kill) {
            *ev = (struct gx_event){ .type = GXE_QUIT, .time = now };
            break;
        }
        if (wait > 1000) wait = 1000;                  /* re-check kill once a second */
        if (xQueueReceive(p->q, ev, pdMS_TO_TICKS(wait ? wait : 1)) == pdTRUE)
            break;
    }
    p->waiting = false;
    p->busy_since = uptime_ms();
    p->events++;
    return true;
}

/* ------------------------------------------------------------ Lua state */

static void *l_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    struct gx_proc *p = ud;
    if (!ptr) osize = 0;
    if (nsize == 0) {
        free(ptr);
        p->mem -= osize;
        return NULL;
    }
    if (nsize > osize && p->mem + (nsize - osize) > p->mem_limit)
        return NULL;                                  /* Lua raises "not enough memory" */
    void *np = realloc(ptr, nsize);
    if (np) {
        p->mem = p->mem - osize + nsize;
        if (p->mem > p->mem_peak) p->mem_peak = p->mem;
    }
    return np;
}

#define SAVE_MS 2500

static void l_hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    struct gx_proc *p = proc_of(L);
    /* Told to stop in good order: it gets the quit event and time to save what it
     * has (until 0.13 the next few Lua instructions ended it, in the middle of
     * writing its files, and that counted as a crash of the app). */
    if (p->kill && (p->kill_hard || uptime_ms() - p->kill_ms > SAVE_MS))
        luaL_error(L, "stopped by the system: %s", p->kill_reason);
}

static int l_traceback(lua_State *L)
{
    if (lua_touserdata(L, 1) == &gx_exit_sentinel) return 1;
    const char *msg = lua_tostring(L, 1);
    if (!msg) msg = luaL_tolstring(L, 1, NULL);
    luaL_traceback(L, L, msg, 1);
    return 1;
}

/* package.searchers[2]: modules from the package archive, then the system
 * Lua library directory. "a.b" -> "a/b.lua". */
static int l_searcher(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    const char *name = luaL_checkstring(L, 1);
    char rel[128];
    ksnprintf(rel, sizeof(rel), "%s.lua", name);
    for (char *c = rel; *c && strcmp(c, ".lua"); c++)
        if (*c == '.') *c = '/';
    size_t len = 0;
    char *data = p->zip ? zip_read_name(p->zip, rel, &len) : NULL;
    char chunk[160];
    if (data) {
        ksnprintf(chunk, sizeof(chunk), "@%s/%s", p->pkg.id, rel);
    } else {
        char path[192];
        ksnprintf(path, sizeof(path), GX_LUA_LIB_DIR "/%s", rel);
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 0 && st.st_size < 4 * 1024 * 1024) {
            data = malloc((size_t)st.st_size + 1);
            ssize_t n = data ? vfs_read_file(path, data, (size_t)st.st_size) : -1;
            if (n != st.st_size) { free(data); data = NULL; }
            else { len = (size_t)n; data[len] = '\0'; }
        }
        ksnprintf(chunk, sizeof(chunk), "@%s", path);
    }
    if (!data) {
        lua_pushfstring(L, "no '%s' in package %s or in " GX_LUA_LIB_DIR, rel, p->pkg.id);
        return 1;
    }
    int r = luaL_loadbuffer(L, data, len, chunk);
    free(data);
    if (r != LUA_OK) return lua_error(L);
    lua_pushstring(L, chunk + 1);
    return 2;
}

/* package.searchers[3]: native libraries, lib/<name>.so in the package
 * archive (docs/sdk/native.md). Returns the library's luaopen_<name>. */
static int l_native_searcher(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    const char *name = luaL_checkstring(L, 1);
    char rel[128], fn[128];
    ksnprintf(rel, sizeof(rel), "lib/%s.so", name);
    size_t len = 0;
    char *data = p->zip ? zip_read_name(p->zip, rel, &len) : NULL;
    if (!data) { lua_pushfstring(L, "no '%s' in package %s", rel, p->pkg.id); return 1; }
    char err[160];
    runtime_keepalive();
    struct native_lib *lib = native_load(p->pkg.id, rel + 4, data, len, err, sizeof(err));
    free(data);
    if (!lib) return luaL_error(L, "cannot load %s: %s", rel, err);
    ksnprintf(fn, sizeof(fn), "luaopen_%s", name);
    for (char *c = fn; *c; c++) if (*c == '.') *c = '_';
    lua_CFunction open = (lua_CFunction)native_sym(lib, fn);
    if (!open) return luaL_error(L, "%s has no %s()", rel, fn);
    lua_pushcfunction(L, open);
    lua_pushstring(L, rel);
    return 2;
}

static int l_print(lua_State *L)
{
    struct gx_proc *p = proc_of(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    int n = lua_gettop(L);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, ' ');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    klog(KLOG_INFO, p->pkg.id, "%s", lua_tostring(L, -1));
    return 0;
}

static void setup_state(struct gx_proc *p)
{
    lua_State *L = p->L;
    luaL_openlibs(L);
    /* os.exit/os.execute would stop or hang the whole system: replaced by
     * gx.exit(); everything else of the standard library stays available. */
    lua_getglobal(L, "os");
    lua_pushnil(L); lua_setfield(L, -2, "exit");
    lua_pushnil(L); lua_setfield(L, -2, "execute");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_print);
    lua_setglobal(L, "print");
    /* Module search: preload, then package archive / system library. */
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "searchers");
    lua_pushcfunction(L, l_searcher);
    lua_rawseti(L, -2, 2);
    lua_pushcfunction(L, l_native_searcher);
    lua_rawseti(L, -2, 3);
    lua_pushnil(L); lua_rawseti(L, -2, 4);
    lua_pop(L, 1);
    lua_pushstring(L, "");
    lua_setfield(L, -2, "cpath");
    lua_pushstring(L, GX_LUA_LIB_DIR "/?.lua");
    lua_setfield(L, -2, "path");
    lua_pop(L, 1);
    lapi_open(L, p);
    lua_sethook(L, l_hook, LUA_MASKCOUNT, 20000);
}

static void proc_main(void *arg)
{
    struct gx_proc *p = arg;
    p->state = PS_RUNNING;
    p->busy_since = uptime_ms();
    char err[96];
    vpn_set_task_owner(p->pkg.id);
    vpn_app_started(p->pkg.id);
    p->zip = zip_open(p->pkg.path, err, sizeof(err));
    p->L = p->zip ? lua_newstate(l_alloc, p) : NULL;
    if (!p->zip) {
        ksnprintf(p->error, sizeof(p->error), "cannot open %s: %s", p->pkg.path, err);
    } else if (!p->L) {
        ksnprintf(p->error, sizeof(p->error), "cannot create a Lua state (out of memory)");
    } else {
        *(struct gx_proc **)lua_getextraspace(p->L) = p;
        setup_state(p);
        size_t len;
        char *code = zip_read_name(p->zip, p->pkg.entry, &len);
        char chunk[96];
        ksnprintf(chunk, sizeof(chunk), "@%s/%s", p->pkg.id, p->pkg.entry);
        lua_pushcfunction(p->L, l_traceback);
        int r = code ? luaL_loadbuffer(p->L, code, len, chunk) : LUA_ERRFILE;
        free(code);
        if (r == LUA_OK) {
            lua_pushstring(p->L, p->arg);
            r = lua_pcall(p->L, 1, 0, -3);
        }
        if (r != LUA_OK && !(lua_touserdata(p->L, -1) == &gx_exit_sentinel)) {
            const char *msg = lua_tostring(p->L, -1);
            ksnprintf(p->error, sizeof(p->error), "%s", msg ? msg : code ? "error object is not a string"
                                                                  : "entry file missing");
        }
    }
    if (p->L) lua_close(p->L);
    p->L = NULL;
    i18n_free(p->catalog);
    p->catalog = NULL;
    fb_set_viewport(0, 0, 0, 0);                      /* free this task's viewport slot */
    zip_close(p->zip);
    p->zip = NULL;
    if (p->error[0] && p->kill && !p->kill_hard) {
        /* stopped by us, not by a fault of its own */
        LOGW("%s was still working %lu ms after '%s': ended", p->pkg.id,
             (unsigned long)(uptime_ms() - p->kill_ms), p->kill_reason);
        p->error[0] = '\0';
        p->state = PS_EXITED;
    } else if (p->error[0]) {
        LOGE("%s stopped with an error (peak memory %lu KB): %s", p->pkg.id,
             (unsigned long)(p->mem_peak / 1024), p->error);
        crash_record(p->pkg.id, p->error);
        p->state = PS_FAILED;
    } else {
        crash_clear(p->pkg.id);                       /* a clean exit: it works again */
        LOGI("%s exited (ran %lu s, %lu events, peak memory %lu KB)", p->pkg.id,
             (unsigned long)((uptime_ms() - p->started_ms) / 1000), (unsigned long)p->events,
             (unsigned long)(p->mem_peak / 1024));
        p->state = PS_EXITED;
    }
    vpn_app_stopped(p->pkg.id);
    struct input_event wake = { .type = EV_NONE };
    input_post(&wake);                                /* let the session reap us */
    vTaskDelete(NULL);
}

static struct gx_proc *spawn(const struct package *pkg, const char *arg, char *err, size_t errlen)
{
    if (!pkg->valid) {
        ksnprintf(err, errlen, "%s cannot be started: %s", pkg->name, pkg->error);
        return NULL;
    }
    struct gx_proc *p = calloc(1, sizeof(*p));
    if (!p) { ksnprintf(err, errlen, "out of memory"); return NULL; }
    p->pkg = *pkg;
    p->mem_limit = pkg->type == PKG_HOME ? HOME_MEM_LIMIT : pkg->type == PKG_READER ? READER_MEM_LIMIT : APP_MEM_LIMIT;
    p->q = xQueueCreate(64, sizeof(struct gx_event));
    p->started_ms = uptime_ms();
    if (arg) ksnprintf(p->arg, sizeof(p->arg), "%s", arg);
    char dir[160];
    ksnprintf(dir, sizeof(dir), "%s/.local/share/%s", gx_home(), pkg->id);
    vfs_mkdir_p(dir, 0755);
    char tname[16];
    ksnprintf(tname, sizeof(tname), "%.15s", pkg->name);
    if (!p->q || xTaskCreate(proc_main, tname, TASK_STACK_WORDS, p, tskIDLE_PRIORITY + 3, &p->task) != pdPASS) {
        if (p->q) vQueueDelete(p->q);
        free(p);
        ksnprintf(err, errlen, "cannot create a task for %s", pkg->id);
        return NULL;
    }
    LOGI("started %s %s %s (%s)", packages_type_name(pkg->type), pkg->id, pkg->version, pkg->path);
    return p;
}

/* ------------------------------------------------------------ stack */

/* The package in front, for the battery usage (the screen counts for it). */
static void front_id(char *id, size_t n)
{
    id[0] = 0;
    if (!kmutex_trylock(&stack_lock)) return;
    struct gx_proc *p = top();
    if (p) ksnprintf(id, n, "%s", p->pkg.id);
    kmutex_unlock(&stack_lock);
}

void runtime_init(void)
{
    energy_set_front_fn(front_id);
    kmutex_init(&stack_lock);
}

int runtime_start_home(const struct package *pkg, char *err, size_t errlen)
{
    kmutex_lock(&stack_lock);
    if (nstack) {
        kmutex_unlock(&stack_lock);
        ksnprintf(err, errlen, "a home manager is already running");
        return -1;
    }
    struct gx_proc *p = spawn(pkg, "", err, errlen);
    if (p) {
        stack[nstack++] = p;
        home_failed = false;
        home_error[0] = '\0';
        home_ran = true;
        session_note_activity();
    }
    kmutex_unlock(&stack_lock);
    return p ? 0 : -1;
}

int runtime_launch(const char *id, const char *arg, char *err, size_t errlen)
{
    const struct package *pkg = packages_find(id);
    if (!pkg) { ksnprintf(err, errlen, "no package '%s'", id); return -1; }
    kmutex_lock(&stack_lock);
    /* running in the background: bring it back instead of starting it again */
    for (int i = 0; i < nbg; i++) {
        if (strcmp(bg[i]->pkg.id, id) || nstack >= MAX_STACK) continue;
        struct gx_proc *p = bg[i];
        memmove(&bg[i], &bg[i + 1], sizeof(bg[0]) * (size_t)(nbg - i - 1));
        nbg--;
        struct gx_proc *prev = top();
        stack[nstack++] = p;
        if (prev) post_type(prev, GXE_PAUSE, pkg->id);
        struct gx_event ev = { .type = GXE_RESUME, .time = uptime_ms() };
        ksnprintf(ev.key, sizeof(ev.key), "launch:%s", arg ? arg : "");
        post(p, &ev);
        kmutex_unlock(&stack_lock);
        LOGI("%s back from the background", id);
        return 0;
    }
    if (nstack >= MAX_STACK) {
        kmutex_unlock(&stack_lock);
        ksnprintf(err, errlen, "too many apps open");
        return -1;
    }
    struct gx_proc *prev = top();
    struct gx_proc *p = spawn(pkg, arg, err, errlen);
    if (p) {
        stack[nstack++] = p;
        if (prev) post_type(prev, GXE_PAUSE, pkg->id);
    }
    kmutex_unlock(&stack_lock);
    return p ? 0 : -1;
}

bool runtime_active(void) { return nstack > 0; }

/* Is a package running (in front, behind, or in the background)? */
bool proc_is_running(const char *id)
{
    bool r = false;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nstack && !r; i++) r = !strcmp(stack[i]->pkg.id, id);
    for (int i = 0; i < nbg && !r; i++) r = !strcmp(bg[i]->pkg.id, id);
    kmutex_unlock(&stack_lock);
    return r;
}

/* Apps with 'background = auto' in their manifest (a reading tracker that
 * syncs while you read) start with the session, without a screen, unless
 * the user switched that off (setting apps.background.<id> = 0). They get
 * the argument "background" and are brought to the front like any
 * background app when opened. */
void runtime_autostart(void)
{
    for (int i = 0; i < packages_count(); i++) {
        const struct package *pk = packages_at(i);
        if (!pk->valid || !pk->autostart || pk->type != PKG_APP) continue;
        char key[96];
        ksnprintf(key, sizeof(key), "apps.background.%s", pk->id);
        if (!config_get_bool(key, true)) { LOGI("%s: background start switched off", pk->id); continue; }
        if (proc_is_running(pk->id)) continue;
        char err[128];
        kmutex_lock(&stack_lock);
        struct gx_proc *p = nbg < MAX_BG ? spawn(pk, "background", err, sizeof(err)) : NULL;
        if (p) bg[nbg++] = p;
        kmutex_unlock(&stack_lock);
        if (p) LOGI("%s started in the background", pk->id);
        else LOGW("%s: cannot start in the background (%s)", pk->id, nbg >= MAX_BG ? "too many" : err);
    }
}

static void kill_proc(struct gx_proc *p, const char *why, bool hard);

/* Start one app in the background again (after its package was replaced). */
static bool start_background(const char *id)
{
    const struct package *pk = packages_find(id);
    char key[96], err[128] = "";
    ksnprintf(key, sizeof(key), "apps.background.%s", id);
    if (!pk || !pk->valid || !pk->autostart || pk->type != PKG_APP || !config_get_bool(key, true)) return false;
    kmutex_lock(&stack_lock);
    struct gx_proc *p = nbg < MAX_BG ? spawn(pk, "background", err, sizeof(err)) : NULL;
    if (p) bg[nbg++] = p;
    kmutex_unlock(&stack_lock);
    if (p) LOGI("%s started in the background", id);
    return p != NULL;
}

/* Stop an app that runs in the background, for example because its package was
 * replaced or its data is being reset: until 0.13 an updated app went on
 * running the old version until the reader was restarted. 1: it was stopped,
 * 0: it was not in the background, -1: it did not stop. Called from a package's
 * task; the session takes the finished process away. */
int runtime_stop_background(const char *id, const char *why, uint32_t timeout_ms)
{
    bool found = false;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nbg; i++)
        if (!strcmp(bg[i]->pkg.id, id)) { kill_proc(bg[i], why, false); found = true; }
    kmutex_unlock(&stack_lock);
    if (!found) return 0;
    LOGI("stopping %s in the background: %s", id, why);
    struct input_event wake = { .type = EV_NONE };
    uint32_t t0 = uptime_ms();
    while (uptime_ms() - t0 < timeout_ms) {
        bool running = false;
        kmutex_lock(&stack_lock);
        for (int i = 0; i < nbg; i++) running |= !strcmp(bg[i]->pkg.id, id);
        kmutex_unlock(&stack_lock);
        if (!running) return 1;
        input_post(&wake);                             /* the session reaps it */
        runtime_keepalive();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    LOGW("%s did not stop within %lu ms", id, (unsigned long)timeout_ms);
    return -1;
}

/* What runs now (Settings > Battery > Running now, System Monitor). */
int runtime_list(struct runtime_proc *out, int max)
{
    int n = 0;
    kmutex_lock(&stack_lock);
    for (int pass = 0; pass < 2; pass++) {
        int cnt = pass ? nbg : nstack;
        for (int i = 0; i < cnt && n < max; i++) {
            struct gx_proc *p = pass ? bg[i] : stack[cnt - 1 - i];
            struct runtime_proc *o = &out[n++];
            memset(o, 0, sizeof(*o));
            ksnprintf(o->id, sizeof(o->id), "%s", p->pkg.id);
            ksnprintf(o->name, sizeof(o->name), "%s", p->pkg.name);
            o->where = pass ? RP_BACKGROUND : i == 0 ? RP_FRONT : RP_BEHIND;
            o->home = p->pkg.type == PKG_HOME;
            o->system = p->pkg.system;
            o->autostart = p->pkg.autostart;
            o->mem = p->mem;
            o->mem_peak = p->mem_peak;
            o->started_ms = p->started_ms;
            o->events = p->events;
            if (p->task && p->state == PS_RUNNING) {
                TaskStatus_t t;
                vTaskGetInfo(p->task, &t, pdFALSE, eRunning);
                o->cpu_us = t.ulRunTimeCounter;
            }
        }
    }
    kmutex_unlock(&stack_lock);
    return n;
}

/* Stop a running package from Settings: background apps as for an update,
 * others like closing them (the home manager is never stopped here). */
int runtime_stop(const char *id, const char *why)
{
    int r = runtime_stop_background(id, why, 3000);
    if (r != 0) return r < 0 ? -1 : 0;
    bool found = false;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nstack; i++)
        if (!strcmp(stack[i]->pkg.id, id) && stack[i]->pkg.type != PKG_HOME) { kill_proc(stack[i], why, false); found = true; }
    kmutex_unlock(&stack_lock);
    if (found) {
        LOGI("stopping %s: %s", id, why);
        struct input_event wake = { .type = EV_NONE };
        input_post(&wake);
    }
    return found ? 0 : -1;
}

/* Start an app that has background = auto now (Settings: switched on again). */
bool runtime_start_background(const char *id) { return !proc_is_running(id) && start_background(id); }

/* Packages were installed or replaced: apps running in the background from an
 * older version start again with the new one. */
void runtime_packages_changed(void)
{
    char ids[MAX_BG][64];
    int n = 0;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nbg; i++) {
        const struct package *pk = packages_find(bg[i]->pkg.id);
        if (pk && !strcmp(pk->version, bg[i]->pkg.version)) continue;
        ksnprintf(ids[n++], sizeof(ids[0]), "%s", bg[i]->pkg.id);
    }
    kmutex_unlock(&stack_lock);
    for (int i = 0; i < n; i++)
        if (runtime_stop_background(ids[i], "a new version was installed", 5000) >= 0) start_background(ids[i]);
}

static void changed_task(void *arg)
{
    (void)arg;
    vpn_set_task_owner(NULL);
    runtime_packages_changed();
    vTaskDelete(NULL);
}
void runtime_packages_changed_later(void)
{
    if (xTaskCreate(changed_task, "appupdate", 4096, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS)
        LOGW("cannot restart updated background apps (no task)");
}

/* Is the app open (in front or under another one), not just in the background? */
bool proc_is_open(const char *id)
{
    bool r = false;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nstack && !r; i++) r = !strcmp(stack[i]->pkg.id, id);
    kmutex_unlock(&stack_lock);
    return r;
}

int runtime_background(struct gx_proc *p)
{
    kmutex_lock(&stack_lock);
    int r = -1;
    if (nstack > 1 && stack[nstack - 1] == p && nbg < MAX_BG && p->pkg.type == PKG_APP) {
        nstack--;
        bg[nbg++] = p;
        post_type(p, GXE_PAUSE, "background");
        struct gx_event ev = { .type = GXE_RESUME, .time = uptime_ms() };
        post(top(), &ev);
        r = 0;
        LOGI("%s keeps running in the background", p->pkg.id);
    }
    kmutex_unlock(&stack_lock);
    return r;
}

/* Long system work done on behalf of a process (indexing the library,
 * opening a large PDF) tells the hang detector that progress is being made. */
void runtime_keepalive(void)
{
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    for (int i = 0; i < nstack; i++)
        if (stack[i]->task == me) { stack[i]->busy_since = uptime_ms(); return; }
}
const char *runtime_home_error(void) { return home_error; }
bool runtime_home_failed(void) { return home_failed; }

/* hard: it hangs, end it at its next instruction and count it as a failure */
static void kill_proc(struct gx_proc *p, const char *why, bool hard)
{
    if (!p->kill) {
        p->kill_hard = hard;
        ksnprintf(p->kill_reason, sizeof(p->kill_reason), "%s", why);
        p->kill_ms = uptime_ms();
        p->kill = true;
        post_type(p, GXE_QUIT, why);
    }
}

/* ------------------------------------------------------------ stuck processes
 *
 * A process told to stop normally ends at its next Lua instruction. One that
 * is stuck inside native code (0.6.1: the Bible spent minutes in one C call)
 * never gets there, and the device stayed on its frozen screen until the
 * user held the power button. After STUCK_MS the system removes it: its task
 * is deleted (only when it holds no kernel mutex - newlib's malloc lock is a
 * scheduler suspension, so it can never be caught inside malloc), the app
 * below is resumed with "failed", and the crash is recorded (crash.c).
 * Its Lua memory is not freed: the state may be half-updated. */
#define STUCK_MS 6000

UBaseType_t uxTaskMutexesHeldGlyphex(TaskHandle_t xTask);

/* stack_lock held */
static bool remove_stuck(struct gx_proc *p, uint32_t now)
{
    if (p->state != PS_RUNNING || !p->kill || now - p->kill_ms < STUCK_MS || !p->task) return false;
    UBaseType_t held = uxTaskMutexesHeldGlyphex(p->task);
    if (held) {
        if (!p->stuck_logged) {
            LOGE("%s did not stop %lu s after '%s' and holds %lu kernel lock(s): lowering its priority until it lets go",
                 p->pkg.id, (unsigned long)((now - p->kill_ms) / 1000), p->kill_reason, (unsigned long)held);
            p->stuck_logged = true;
            vTaskPrioritySet(p->task, tskIDLE_PRIORITY);
        }
        return false;
    }
    LOGE("%s did not stop %lu s after '%s' (stuck in native code?): removing it; %lu KB of its memory stay allocated",
         p->pkg.id, (unsigned long)((now - p->kill_ms) / 1000), p->kill_reason, (unsigned long)(p->mem / 1024));
    TaskHandle_t t = p->task;
    p->task = NULL;
    vTaskDelete(t);
    fb_drop_viewport(t);
    if (!p->error[0])
        ksnprintf(p->error, sizeof(p->error), "%s stopped responding and was removed by the system (%s)", p->pkg.name,
                  p->kill_reason);
    crash_record(p->pkg.id, p->error);
    p->L = NULL;
    p->zip = NULL;                     /* leaked with the Lua state */
    p->state = PS_FAILED;
    return true;
}

/* A package's native library called abort(), exit() or failed an assert
 * (native.c maps those here). Stop that package - or, for a library's own
 * worker thread, just that thread - and keep the system running. */
void runtime_native_fault(const char *what)
{
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    LOGE("native code fault in task '%s': %s", pcTaskGetName(NULL), what);
    kmutex_lock(&stack_lock);
    struct gx_proc *owner = NULL;
    for (int i = 0; i < nstack; i++) if (stack[i]->task == me) owner = stack[i];
    for (int i = 0; i < nbg; i++) if (bg[i]->task == me) owner = bg[i];
    if (owner) {
        ksnprintf(owner->error, sizeof(owner->error), "a native library failed: %s", what);
        if (!owner->kill) { ksnprintf(owner->kill_reason, sizeof(owner->kill_reason), "native fault"); owner->kill = true; }
        owner->kill_hard = true;
        owner->kill_ms = uptime_ms() - STUCK_MS;          /* removed at the next session tick */
    }
    kmutex_unlock(&stack_lock);
    struct input_event wake = { .type = EV_NONE };
    input_post(&wake);
    if (!owner && uxTaskMutexesHeldGlyphex(NULL) == 0) {
        LOGE("the thread '%s' is stopped; the rest of the system keeps running", pcTaskGetName(NULL));
        fb_drop_viewport(me);
        vTaskDelete(NULL);
    }
    for (;;) vTaskSuspend(NULL);       /* a package task: the session removes it */
}

/* Remove finished processes; returns true if the stack changed. */
static bool reap(void)
{
    bool changed = false;
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nbg; i++) {                  /* background apps that ended */
        struct gx_proc *p = bg[i];
        if (p->state != PS_EXITED && p->state != PS_FAILED) continue;
        vQueueDelete(p->q);
        free(p);
        memmove(&bg[i], &bg[i + 1], sizeof(bg[0]) * (size_t)(nbg - i - 1));
        nbg--;
        i--;
        changed = true;
    }
    for (int i = 0; i < nstack; i++) {
        struct gx_proc *p = stack[i];
        if (p->state != PS_EXITED && p->state != PS_FAILED) continue;
        /* The task no longer touches *p once it set its final state (it
         * only posts a wake-up event and deletes itself). */
        bool was_top = i == nstack - 1;
        if (i == 0) {
            home_failed = p->state == PS_FAILED;
            ksnprintf(home_error, sizeof(home_error), "%s", p->error);
            for (int j = 1; j < nstack; j++) kill_proc(stack[j], "the home manager stopped", false);
            for (int j = 0; j < nbg; j++) kill_proc(bg[j], "the home manager stopped", false);
        }
        char result[48];
        ksnprintf(result, sizeof(result), "%s", p->state == PS_FAILED ? "error" : p->result);
        /* reading managers: account reading time; gx.reader.open chains to the next book */
        char chain[320] = "";
        if (p->pkg.type == PKG_READER) {
            reading_session_end(p->arg);
            if (p->state == PS_EXITED && !p->kill) ksnprintf(chain, sizeof(chain), "%s", p->chain);
        }
        bool failed = p->state == PS_FAILED;
        char failed_id[64];
        ksnprintf(failed_id, sizeof(failed_id), "%s", p->pkg.id);
        vQueueDelete(p->q);
        free(p);
        memmove(&stack[i], &stack[i + 1], sizeof(stack[0]) * (size_t)(nstack - i - 1));
        nstack--;
        i--;
        changed = true;
        if (was_top && nstack > 0 && chain[0]) {
            char err[160];
            if (reading_open(chain, NULL, err, sizeof(err)) == 0) continue;
            LOGW("could not open %s: %s", chain, err);
            failed = true;
            ksnprintf(failed_id, sizeof(failed_id), "%s", err);
        }
        if (was_top && nstack > 0) {
            struct gx_event ev = { .type = GXE_RESUME, .time = uptime_ms(), .id = failed ? 1 : 0 };
            ksnprintf(ev.key, sizeof(ev.key), "%s", failed ? failed_id : result);
            post(stack[nstack - 1], &ev);
        }
    }
    kmutex_unlock(&stack_lock);
    return changed;
}

void runtime_stop_all(uint32_t timeout_ms)
{
    kmutex_lock(&stack_lock);
    for (int i = nstack - 1; i >= 0; i--) kill_proc(stack[i], "the system is stopping it", false);
    for (int i = 0; i < nbg; i++) kill_proc(bg[i], "the system is stopping it", false);
    kmutex_unlock(&stack_lock);
    uint32_t t0 = uptime_ms();
    while ((nstack || nbg) && uptime_ms() - t0 < timeout_ms) {
        reap();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (nstack) {
        LOGE("%d processes did not stop in %lu ms; deleting them", nstack, (unsigned long)timeout_ms);
        kmutex_lock(&stack_lock);
        for (int i = 0; i < nstack; i++) {
            vTaskDelete(stack[i]->task);
            vQueueDelete(stack[i]->q);
            /* Lua state memory is leaked deliberately: the task was killed mid-way. */
            free(stack[i]);
        }
        nstack = 0;
        kmutex_unlock(&stack_lock);
    }
    if (nbg) {
        kmutex_lock(&stack_lock);
        for (int i = 0; i < nbg; i++) { vTaskDelete(bg[i]->task); vQueueDelete(bg[i]->q); free(bg[i]); }
        nbg = 0;
        kmutex_unlock(&stack_lock);
    }
    home_failed = false;
    home_error[0] = '\0';
}

/* ------------------------------------------------------------ session */

static struct {
    bool     down, long_sent;
    int16_t  x0, y0, x, y;
    int      max_d2;
    uint32_t t0;
} touch;
static volatile bool sleeping;
static uint32_t last_activity, sleep_since;
static uint32_t sleep_wall;                 /* wall clock at sleep: the uptime stops in deep sleep */
static void deliver(struct gx_event *ev);

static volatile bool lock_shown;
bool session_sleeping(void) { return sleeping && !lock_shown; }
void session_lock_shown(bool on) { lock_shown = on; }
bool session_boot_menu_requested(void) { bool r = boot_menu_req; return r; }
void session_request_boot_menu(void) { boot_menu_req = true; }
void session_clear_boot_menu_request(void) { boot_menu_req = false; }

void session_resume_top(void)
{
    struct gx_event ev = { .type = GXE_RESUME, .time = uptime_ms() };
    deliver(&ev);
}
void session_note_activity(void) { last_activity = uptime_ms(); }

void session_broadcast(const struct gx_event *ev)
{
    kmutex_lock(&stack_lock);
    for (int i = 0; i < nstack; i++) post(stack[i], ev);
    for (int i = 0; i < nbg; i++) post(bg[i], ev);
    kmutex_unlock(&stack_lock);
}

static void deliver(struct gx_event *ev)
{
    kmutex_lock(&stack_lock);
    struct gx_proc *p = top();
    if (p && !system_ui) post(p, ev);
    kmutex_unlock(&stack_lock);
}

void session_sleep_screen(void)
{
    char mode[16];
    settings_get("power.sleep_screen", mode, sizeof(mode));
    int w = fb_width(), h = fb_height();
    /* No battery level here: it was the level at the moment of falling
     * asleep and never changed (charging included). Updating it would mean
     * waking the SoC and powering the panel - deep sleep wakes only for the
     * power button, the cover and the watchdog guard - so it is left out. */
    if (strcmp(mode, "current") && screens_draw("sleep", "Sleeping")) {
        /* 0.11: the user's own sleep screen (Settings > Customize) */
    } else if (!strcmp(mode, "current")) {
        const struct pfont *f = gfx_font("sans", 28, true);
        int bh = 76;
        fb_fill_rect(0, h - bh, w, bh, GRAY_BLACK);
        gfx_text((w - gfx_text_width(f, "Sleeping")) / 2, h - bh + (bh - gfx_line_height(f)) / 2, f,
                 "Sleeping", GRAY_WHITE);
    } else {
        fb_clear(GRAY_WHITE);
        if (!strcmp(mode, "logo")) {
            const struct pfont *big = gfx_font("sans", 64, true), *mid = gfx_font("sans", 32, false);
            int y = h / 2 - 140;
            gfx_text((w - gfx_text_width(big, GLYPHEX_NAME)) / 2, y, big, GLYPHEX_NAME, GRAY_BLACK);
            gfx_text((w - gfx_text_width(mid, "Sleeping")) / 2, y + 110, mid, "Sleeping", GRAY_BLACK);
            gfx_text((w - gfx_text_width(mid, "Press the power button to wake")) / 2, y + 170, mid,
                     "Press the power button to wake", 0x55);
        }
    }
    fb_refresh_sync(FB_FULL);
}

void session_sleep(void)
{
    if (sleeping || !nstack) return;
    LOGI("going to sleep");
    struct gx_event ev = { .type = GXE_SLEEP, .time = uptime_ms() };
    deliver(&ev);
    vTaskDelay(pdMS_TO_TICKS(100));                  /* let the app save its state */
    reading_pause();                                 /* asleep is not reading (journal) */
    sleeping = true;
    int b, w;
    light_get_percent(&b, &w);
    light_set_percent(0, w);
    session_sleep_screen();
    epdc_power_off_idle();
    sleep_since = uptime_ms();
    sleep_wall = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
}

/* The lock screen (init): asked before the session wakes; false = stay asleep. */
static bool (*wake_guard)(uint32_t slept_s);
void runtime_set_wake_guard(bool (*fn)(uint32_t slept_s)) { wake_guard = fn; }

void session_wake(void)
{
    if (!sleeping) return;
    if (wake_guard) {
        static bool busy;
        if (busy) return;
        busy = true;
        uint32_t now = time_wallclock_valid() ? (uint32_t)time_wallclock() : 0;
        uint32_t slept = sleep_wall && now > sleep_wall ? now - sleep_wall : (uptime_ms() - sleep_since) / 1000;
        light_restore();                              /* the lock screen in the light the reader was in */
        /* apps in the background (chat, sync) go on at once, not after the PIN */
        struct gx_event bw = { .type = GXE_WAKE, .time = uptime_ms() };
        kmutex_lock(&stack_lock);
        for (int i = 0; i < nbg; i++) post(bg[i], &bw);
        kmutex_unlock(&stack_lock);
        bool go = wake_guard(slept);
        busy = false;
        if (!go) {
            int b, w;
            light_get_percent(&b, &w);
            light_set_percent(0, w);
            session_sleep_screen();
            epdc_power_off_idle();
            LOGI("stays asleep (lock screen)");
            return;
        }
    }
    sleeping = false;
    reading_resume();
    light_restore();
    LOGI("woke up after %lu s", (unsigned long)((uptime_ms() - sleep_since) / 1000));
    session_note_activity();
    struct gx_event ev = { .type = GXE_WAKE, .time = uptime_ms() };
    if (wake_guard) {                             /* background apps got it before the lock screen */
        kmutex_lock(&stack_lock);
        for (int i = 0; i < nstack; i++) post(stack[i], &ev);
        kmutex_unlock(&stack_lock);
    } else session_broadcast(&ev);
    ev.type = GXE_RESUME;
    deliver(&ev);
}

void session_input(const struct input_event *in)
{
    uint32_t now = uptime_ms();
    switch (in->type) {
    case EV_POWER_SHORT:
        if (sleeping) session_wake(); else session_sleep();
        return;
    case EV_COVER_CLOSED:
        /* the cover's state now, not the event's: an old one may still wait in the queue */
        if (settings_get_int("power.sleep_cover", 1) && cover_closed()) session_sleep();
        return;
    case EV_COVER_OPENED:
        if (settings_get_int("power.sleep_cover", 1) && !cover_closed()) session_wake();
        return;
    case EV_BATTERY: {
        struct gx_event ev = { .type = GXE_BATTERY, .time = now };
        session_broadcast(&ev);
        return;
    }
    default:
        break;
    }
    if (sleeping || in->type < EV_TOUCH_DOWN || in->type > EV_TOUCH_UP) return;
    session_note_activity();
    struct gx_event ev = { .x = (int16_t)in->x, .y = (int16_t)in->y, .time = now, .id = in->id };
    if (in->type == EV_TOUCH_DOWN) {
        touch.down = true;
        touch.long_sent = false;
        touch.x0 = touch.x = (int16_t)in->x;
        touch.y0 = touch.y = (int16_t)in->y;
        touch.max_d2 = 0;
        touch.t0 = now;
        ev.type = GXE_DOWN;
        deliver(&ev);
    } else if (in->type == EV_TOUCH_MOVE) {
        touch.x = (int16_t)in->x;
        touch.y = (int16_t)in->y;
        int dx = touch.x - touch.x0, dy = touch.y - touch.y0;
        if (dx * dx + dy * dy > touch.max_d2) touch.max_d2 = dx * dx + dy * dy;
        ev.type = GXE_MOVE;
        ev.x0 = touch.x0;
        ev.y0 = touch.y0;
        deliver(&ev);
    } else {                                          /* EV_TOUCH_UP */
        ev.type = GXE_UP;
        ev.x = touch.x;
        ev.y = touch.y;
        deliver(&ev);
        if (!touch.down) return;
        touch.down = false;
        uint32_t dt = now - touch.t0;
        int dx = touch.x - touch.x0, dy = touch.y - touch.y0;
        if (!touch.long_sent && touch.max_d2 <= TAP_SLOP * TAP_SLOP && dt < 1500) {
            ev.type = GXE_TAP;
            ev.x = touch.x0;
            ev.y = touch.y0;
            deliver(&ev);
        } else if (!touch.long_sent && dx * dx + dy * dy >= SWIPE_MIN * SWIPE_MIN && dt < 1500) {
            ev.type = GXE_SWIPE;
            ev.x0 = touch.x0;
            ev.y0 = touch.y0;
            if (abs(dx) > abs(dy)) ev.dir = dx < 0 ? GXD_LEFT : GXD_RIGHT;
            else ev.dir = dy < 0 ? GXD_UP : GXD_DOWN;
            deliver(&ev);
        }
    }
}

uint32_t session_tick(void)
{
    uint32_t now = uptime_ms(), next = 1000;
    if (reap() && !nstack) LOGI("no process left");
    if (touch.down && !touch.long_sent) {
        if (touch.max_d2 <= TAP_SLOP * TAP_SLOP && now - touch.t0 >= LONG_PRESS_MS) {
            touch.long_sent = true;
            struct gx_event ev = { .type = GXE_LONG_PRESS, .x = touch.x0, .y = touch.y0, .time = now };
            deliver(&ev);
        } else {
            next = 50;
        }
    }
    /* Hung processes: busy (not waiting for events) for too long. */
    kmutex_lock(&stack_lock);
    bool removed = false;
    for (int i = 0; i < nstack; i++) removed |= remove_stuck(stack[i], now);
    for (int i = 0; i < nbg; i++) removed |= remove_stuck(bg[i], now);
    for (int i = 0; i < nstack; i++) {
        struct gx_proc *p = stack[i];
        uint32_t limit = i == nstack - 1 ? HANG_FG_MS : HANG_BG_MS;
        if (p->state == PS_RUNNING && !p->waiting && !p->kill && now - p->busy_since > limit) {
            LOGE("%s is not responding (busy for %lu s); stopping it", p->pkg.id,
                 (unsigned long)((now - p->busy_since) / 1000));
            kill_proc(p, "not responding", true);
        }
    }
    kmutex_unlock(&stack_lock);
    if (removed) { reap(); next = 50; }
    /* Auto sleep / power off. */
    if (nstack && !sleeping) {
        int mins = settings_get_int("power.sleep_after", 10);
        if (mins > 0 && !touch.down && now - last_activity > (uint32_t)mins * 60000u) {
            LOGI("no activity for %d min", mins);
            session_sleep();
        }
    } else if (sleeping) {
        int hours = settings_get_int("power.off_after", 0);
        if (hours > 0 && now - sleep_since > (uint32_t)hours * 3600000u) {
            LOGI("asleep for %d h: powering off", hours);
            char err[64];
            settings_action("system.power_off", err, sizeof(err));
        }
    }
    return next;
}
