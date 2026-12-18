/*
 * GlyphexOS Lua API: gx.wifi, gx.usb, battery learning, live system load
 * and package-declared settings (docs/sdk/lua-api.md).
 */
#define LOG_TAG "runtime"
#include <glyphex/https.h>
#include <glyphex/update.h>
#include "runtime_internal.h"
#include <glyphex/vpn.h>
#include <glyphex/energy.h>
#include <glyphex/config.h>
#include <glyphex/i18n.h>
#include <glyphex/runtime.h>
#include <glyphex/packages.h>
#include <glyphex/wifi.h>
#include <glyphex/ftp.h>
#include <glyphex/usbms.h>
#include <glyphex/powermon.h>
#include <glyphex/settings.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/dict.h>

#include "lauxlib.h"
#include <stdlib.h>
#include <string.h>

#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

static int fail(lua_State *L, const char *msg)
{
    lua_pushnil(L);
    lua_pushstring(L, msg);
    return 2;
}

/* ------------------------------------------------------------ gx.wifi */

static int wf_status(lua_State *L)
{
    struct wifi_status w;
    wifi_status(&w);
    char ip[20], b[24];
    lua_createtable(L, 0, 16);
    SETF_B("hardware", w.hardware);
    SETF_B("enabled", w.enabled);
    /* Switched off but the radio is still going down: say so. 0.5.0 kept
     * reporting "connected" here, and the status bar announced "Connected
     * to ..." right after the user had switched Wi-Fi off. */
    bool stopping = !w.enabled && w.state != WIFI_OFF && w.state != WIFI_UNAVAILABLE;
    SETF_S("state", stopping ? "stopping" : wifi_state_name(w.state));
    SETF_B("connected", !stopping && w.state == WIFI_CONNECTED);
    if (w.ssid[0]) SETF_S("ssid", w.ssid);
    SETF_I("signal", w.signal);
    SETF_I("rssi", w.rssi);
    SETF_I("channel", w.channel);
    ksnprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", w.mac[0], w.mac[1], w.mac[2], w.mac[3], w.mac[4], w.mac[5]);
    SETF_S("mac", b);
    if (w.ip) { wifi_format_ip(w.ip, ip, sizeof(ip)); SETF_S("ip", ip); }
    if (w.netmask) { wifi_format_ip(w.netmask, ip, sizeof(ip)); SETF_S("netmask", ip); }
    if (w.gateway) { wifi_format_ip(w.gateway, ip, sizeof(ip)); SETF_S("gateway", ip); }
    if (w.dns) { wifi_format_ip(w.dns, ip, sizeof(ip)); SETF_S("dns", ip); }
    if (w.error[0]) SETF_S("error", w.error);
    if (w.state == WIFI_CONNECTED) SETF_I("connected_s", (uptime_ms() - w.connected_ms) / 1000);
    SETF_I("rx_bytes", (lua_Integer)w.rx_bytes);
    SETF_I("tx_bytes", (lua_Integer)w.tx_bytes);
    if (w.step[0]) SETF_S("step", w.step);
    SETF_B("scanning", w.scanning);
    SETF_B("user_connect", w.user_connect);
    SETF_B("background", wifi_background());          /* on only for an update check */
    if (w.auto_retry) {
        int32_t left = (int32_t)(w.retry_ms - uptime_ms());
        SETF_I("retry_in", left > 0 ? (left + 999) / 1000 : 0);
    }
    SETF_B("ftp", ftp_running());
    SETF_I("ftp_clients", ftp_clients());
    return 1;
}

static int wf_set_enabled(lua_State *L)
{
    char err[128];
    if (settings_set("wifi.enabled", lua_toboolean(L, 1) ? "1" : "0", err, sizeof(err)) < 0) return fail(L, err);
    struct wifi_status w;
    wifi_status(&w);
    if (lua_toboolean(L, 1) && w.state == WIFI_UNAVAILABLE)
        return fail(L, w.error[0] ? w.error : "No Wi-Fi hardware");
    lua_pushboolean(L, 1);
    return 1;
}

static int wf_scan(lua_State *L)
{
    if (wifi_scan() < 0) return fail(L, "Wi-Fi is off");
    lua_pushboolean(L, 1);
    return 1;
}

static int wf_networks(lua_State *L)
{
    struct wifi_network *nw = malloc(64 * sizeof(*nw));
    if (!nw) return fail(L, "out of memory");
    int n = wifi_networks(nw, 64);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        char b[24];
        lua_createtable(L, 0, 9);
        SETF_S("ssid", nw[i].ssid);
        ksnprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", nw[i].bssid[0], nw[i].bssid[1], nw[i].bssid[2],
                  nw[i].bssid[3], nw[i].bssid[4], nw[i].bssid[5]);
        SETF_S("bssid", b);
        SETF_I("rssi", nw[i].rssi);
        SETF_I("signal", nw[i].signal);
        SETF_I("channel", nw[i].channel);
        SETF_S("security", wifi_security_name(nw[i].security));
        SETF_B("secure", nw[i].security != WSEC_OPEN);
        SETF_B("saved", nw[i].saved);
        SETF_B("connected", nw[i].connected);
        lua_rawseti(L, -2, i + 1);
    }
    free(nw);
    return 1;
}

static int wf_connect(lua_State *L)
{
    const char *ssid = luaL_checkstring(L, 1);
    const char *psk = luaL_optstring(L, 2, NULL);
    bool save = lua_isnoneornil(L, 3) ? true : lua_toboolean(L, 3);
    char err[128];
    if (wifi_connect(ssid, psk, save, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.wifi.join(ssid, [password], [save=true]) -> true | nil, err
 * Starts connecting and returns at once (after the ~1 s password hashing);
 * follow it with on_wifi "state" events and gx.wifi.status(). */
static int wf_join(lua_State *L)
{
    const char *ssid = luaL_checkstring(L, 1);
    const char *psk = luaL_optstring(L, 2, NULL);
    bool save = lua_isnoneornil(L, 3) ? true : lua_toboolean(L, 3);
    char err[128];
    if (wifi_join(ssid, psk, save, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

static int wf_disconnect(lua_State *L) { wifi_disconnect(); lua_pushboolean(L, 1); return 1; }
static int wf_forget(lua_State *L)
{
    if (wifi_forget(luaL_checkstring(L, 1)) < 0) return fail(L, "not a saved network");
    lua_pushboolean(L, 1);
    return 1;
}
static int wf_saved(lua_State *L)
{
    int n = wifi_saved_count();
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_pushstring(L, wifi_saved_ssid(i));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* ------------------------------------------------------------ gx.usb */

static int usb_status(lua_State *L)
{
    enum usb_conn c = usbms_state();
    lua_createtable(L, 0, 3);
    SETF_S("state", usbms_state_name(c));
    SETF_B("cable", c != USBC_NONE);
    SETF_B("computer", c == USBC_HOST || c == USBC_SHARED);
    SETF_B("shared", c == USBC_SHARED);
    return 1;
}
static int usb_share(lua_State *L)
{
    if (usbms_share() < 0) return fail(L, "no computer connected");
    lua_pushboolean(L, 1);
    return 1;
}
static int usb_decline(lua_State *L) { usbms_decline(); lua_pushboolean(L, 1); return 1; }

/* ------------------------------------------------------------ battery learning, load */

static int pw_stats(lua_State *L)
{
    struct battery_stats bs;
    powermon_stats(&bs);
    lua_createtable(L, 0, 14);
    SETF_I("design_mah", bs.design_mah);
    if (bs.capacity_mah > 0) SETF_I("capacity_mah", bs.capacity_mah);
    if (bs.health >= 0) SETF_I("health", bs.health);
    SETF_I("health_progress", bs.health_progress);
    if (bs.awake_mw > 0) SETF_I("awake_mw", bs.awake_mw);
    if (bs.asleep_mw > 0) SETF_I("asleep_mw", bs.asleep_mw);
    if (bs.minutes_left >= 0) SETF_I("minutes_left", bs.minutes_left);
    SETF_I("learn_progress", bs.learn_progress);
    if (bs.standby_days >= 0) SETF_I("standby_days", bs.standby_days);
    if (bs.charge_minutes >= 0) SETF_I("charge_minutes", bs.charge_minutes);
    lua_pushnumber(L, bs.cycles_x10 / 10.0); lua_setfield(L, -2, "cycles");
    if (bs.drain_pct_per_hour_x10 >= 0) { lua_pushnumber(L, bs.drain_pct_per_hour_x10 / 10.0); lua_setfield(L, -2, "drain_pct_per_hour"); }
    SETF_B("ready", bs.ready);
    return 1;
}

static int sy_load(lua_State *L)
{
    static struct pm_live l;
    powermon_live(&l);
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, l.cpu_busy_pm / 10.0); lua_setfield(L, -2, "cpu");
    SETF_I("irq_per_s", l.irq_per_s);
    lua_createtable(L, l.ntasks, 0);
    for (int i = 0; i < l.ntasks; i++) {
        lua_createtable(L, 0, 3);
        SETF_S("name", l.task[i].name);
        lua_pushnumber(L, l.task[i].pm / 10.0); lua_setfield(L, -2, "cpu");
        SETF_I("stack_free", l.task[i].stack_free);
        SETF_I("priority", l.task[i].prio);
        SETF_I("cpu_s", l.task[i].cpu_s);
        static const char *const states[] = { "running", "ready", "blocked", "suspended", "deleted", "invalid" };
        SETF_S("state", states[l.task[i].state >= 0 && l.task[i].state < 6 ? l.task[i].state : 5]);
        if (l.task[i].owner) SETF_S("app", l.task[i].owner);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "tasks");
    return 1;
}

/* ------------------------------------------------------------ battery usage, processes (0.14, API 9) */

static bool may_control(lua_State *L)
{
    const struct gx_proc *p = proc_of(L);
    return p->pkg.system || strstr(p->pkg.permissions, "system") != NULL;
}

static const char *who_name(const char *id)
{
    static const struct { const char *id, *name; } sys[] = {
        { "sys.kernel", N_("GlyphexOS (system)") }, { "sys.display", N_("Screen (drawing)") }, { "sys.network", N_("Network (system)") },
        { "sys.wifi_idle", N_("Wi-Fi (staying connected)") }, { "sys.light", N_("Front light") }, { "sys.sleep", N_("Sleep") },
        { "sys.base", N_("Standby base (memory, chips)") }, { "sys.touch", N_("Touch screen") }, { "sys.other", N_("Other") } };
    for (unsigned i = 0; i < sizeof(sys) / sizeof(sys[0]); i++) if (!strcmp(sys[i].id, id)) return T(sys[i].name);
    const struct package *pk = packages_find(id);
    return pk ? pk->name : id;
}

/* gx.power.usage() -> { since=, since_percent=, on_battery_s=, asleep_s=, total_mwh=,
 *   parts = { screen=mWh, light=, wifi=, cpu=, touch=, led=, sleep=, base= },
 *   who = { {id=, name=, system=bool, mwh=, cpu_mwh=, screen_mwh=, net_mwh=, cpu_s=, front_s=, conns=}, ... },
 *   hours = { {hour=unix hour, mwh=, parts={...}}, ... 24, oldest first } } */
static int pw_usage(lua_State *L)
{
    struct energy_report *r = malloc(sizeof(*r));
    if (!r) return 0;
    energy_report(r);
    lua_createtable(L, 0, 9);
    if (r->since) SETF_I("since", r->since);
    SETF_I("since_percent", r->since_percent);
    SETF_I("on_battery_s", r->on_battery_s);
    SETF_I("asleep_s", r->asleep_s);
    lua_pushnumber(L, (double)r->total_uwh / 1000.0); lua_setfield(L, -2, "total_mwh");
    lua_createtable(L, 0, EP_COUNT);
    for (int p = 0; p < EP_COUNT; p++) { lua_pushnumber(L, (double)r->part[p] / 1000.0); lua_setfield(L, -2, energy_part_name(p)); }
    lua_setfield(L, -2, "parts");
    lua_createtable(L, r->nwho, 0);
    for (int i = 0; i < r->nwho; i++) {
        const struct energy_who *w = &r->who[i];
        lua_createtable(L, 0, 10);
        SETF_S("id", w->id);
        SETF_S("name", who_name(w->id));
        SETF_B("system", !strncmp(w->id, "sys.", 4));
        lua_pushnumber(L, (double)w->uwh / 1000.0); lua_setfield(L, -2, "mwh");
        lua_pushnumber(L, (double)w->cpu_uwh / 1000.0); lua_setfield(L, -2, "cpu_mwh");
        lua_pushnumber(L, (double)w->screen_uwh / 1000.0); lua_setfield(L, -2, "screen_mwh");
        lua_pushnumber(L, (double)w->net_uwh / 1000.0); lua_setfield(L, -2, "net_mwh");
        SETF_I("cpu_s", w->cpu_ms / 1000);
        SETF_I("front_s", w->front_s);
        SETF_I("conns", w->conns);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "who");
    lua_createtable(L, r->nhours, 0);
    for (int i = 0; i < r->nhours; i++) {
        lua_createtable(L, 0, 3);
        SETF_I("hour", r->hours[i].hour);
        lua_pushnumber(L, (double)r->hours[i].uwh / 1000.0); lua_setfield(L, -2, "mwh");
        lua_createtable(L, 0, EP_COUNT);
        for (int p = 0; p < EP_COUNT; p++) { SETF_I(energy_part_name(p), r->hours[i].part_mwh[p]); }
        lua_setfield(L, -2, "parts");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "hours");
    free(r);
    return 1;
}
static int pw_usage_reset(lua_State *L)
{
    if (!may_control(L)) return fail(L, "not allowed");
    energy_reset();
    lua_pushboolean(L, 1);
    return 1;
}

/* gx.system.processes() -> { {id=, name=, where="front"|"behind"|"background", home=, system=,
 *   autostart=, memory=, memory_peak=, running_s=, cpu_ms=, events=}, ... } */
static int sy_processes(lua_State *L)
{
    struct runtime_proc *pr = malloc(sizeof(*pr) * 24);
    int n = pr ? runtime_list(pr, 24) : 0;
    static const char *const where[] = { "front", "behind", "background" };
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 11);
        SETF_S("id", pr[i].id); SETF_S("name", pr[i].name); SETF_S("where", where[pr[i].where]);
        SETF_B("home", pr[i].home); SETF_B("system", pr[i].system); SETF_B("autostart", pr[i].autostart);
        SETF_I("memory", (lua_Integer)pr[i].mem); SETF_I("memory_peak", (lua_Integer)pr[i].mem_peak);
        SETF_I("running_s", (uptime_ms() - pr[i].started_ms) / 1000);
        SETF_I("cpu_ms", (lua_Integer)(pr[i].cpu_us / 1000));
        SETF_I("events", pr[i].events);
        lua_rawseti(L, -2, i + 1);
    }
    free(pr);
    return 1;
}
static int sy_stop(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    if (!may_control(L)) return fail(L, "not allowed");
    if (!strcmp(id, proc_of(L)->pkg.id)) return fail(L, "use gx.exit");
    if (runtime_stop(id, "stopped in Settings") < 0) return fail(L, "it is not running");
    lua_pushboolean(L, 1);
    return 1;
}
static int sy_start_background(lua_State *L)
{
    if (!may_control(L)) return fail(L, "not allowed");
    lua_pushboolean(L, runtime_start_background(luaL_checkstring(L, 1)));
    return 1;
}

/* gx.system.set_background(id, on): an app with background = auto starts with
 * the reader (on) or only when opened (off); applied at once. */
static int sy_set_background(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    bool on = lua_toboolean(L, 2);
    if (!may_control(L)) return fail(L, "not allowed");
    const struct package *pk = packages_find(id);
    if (!pk || !pk->autostart) return fail(L, "this app does not run in the background");
    char key[96];
    ksnprintf(key, sizeof(key), "apps.background.%s", id);
    config_set(key, on ? "1" : "0");
    config_save(CONFIG_PATH);
    if (on) runtime_start_background(id);
    else runtime_stop_background(id, "background start switched off", 3000);
    lua_pushboolean(L, 1);
    return 1;
}

/* ------------------------------------------------------------ package settings */

static void own_key(lua_State *L, char *b, size_t n)
{
    struct gx_proc *p = proc_of(L);
    ksnprintf(b, n, "pkg.%s.%s", p->pkg.id, luaL_checkstring(L, 1));
}
static int pk_setting(lua_State *L)
{
    char k[128], v[160];
    own_key(L, k, sizeof(k));
    const struct setting *s = settings_find(k);
    if (!s) { lua_pushvalue(L, 2); return 1; }        /* undeclared: the caller's default */
    settings_get(k, v, sizeof(v));
    if (s->type == SETTING_BOOL) lua_pushboolean(L, atoi(v) != 0);
    else if (s->type == SETTING_INT) lua_pushinteger(L, atoi(v));
    else lua_pushstring(L, v);
    return 1;
}
static int pk_set_setting(lua_State *L)
{
    char k[128], v[160], err[128];
    own_key(L, k, sizeof(k));
    if (lua_isboolean(L, 2)) ksnprintf(v, sizeof(v), "%d", lua_toboolean(L, 2));
    else ksnprintf(v, sizeof(v), "%s", luaL_tolstring(L, 2, NULL));
    if (settings_set(k, v, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}

/* ------------------------------------------------------------ gx.dict */

static int dc_list(lua_State *L)
{
    int n = dict_count();
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        const struct dict_info *d = dict_at(i);
        lua_createtable(L, 0, 6);
        SETF_S("id", d->id); SETF_S("name", d->name); SETF_I("words", d->words);
        SETF_S("path", d->path); SETF_B("user", d->user); SETF_S("description", d->description);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static int dict_index(lua_State *L, int arg)
{
    if (lua_isnoneornil(L, arg)) return -1;
    const char *id = luaL_checkstring(L, arg);
    for (int i = 0; i < dict_count(); i++) if (!strcmp(dict_at(i)->id, id)) return i;
    return -2;
}
static int dc_lookup(lua_State *L)
{
    const char *w = luaL_checkstring(L, 1);
    int which = dict_index(L, 2);
    if (which == -2) return fail(L, "no such dictionary");
    struct dict_result r[8];
    int n = dict_lookup(w, which, r, 8);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 5);
        SETF_S("dict", dict_at(r[i].dict)->name);
        SETF_S("dict_id", dict_at(r[i].dict)->id);
        SETF_S("word", r[i].word);
        if (r[i].looked_up[0]) SETF_S("form_of", r[i].looked_up);
        SETF_S("text", r[i].text);
        free(r[i].text);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static int dc_prefix(lua_State *L)
{
    const char *p = luaL_checkstring(L, 1);
    int max = (int)luaL_optinteger(L, 2, 20);
    if (max < 1) max = 1;
    if (max > 50) max = 50;
    int which = dict_index(L, 3);
    char (*w)[64] = malloc((size_t)max * 64);
    if (!w) return fail(L, "out of memory");
    int n = which == -2 ? 0 : dict_prefix(which, p, w, max);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(L, w[i]); lua_rawseti(L, -2, i + 1); }
    free(w);
    return 1;
}
static int dc_rescan(lua_State *L) { lua_pushinteger(L, dict_scan()); return 1; }
/* gx.dict.browse(from, n [, dict_id]) -> { word, ... } alphabetically from `from` */
static int dc_browse(lua_State *L)
{
    const char *from = luaL_checkstring(L, 1);
    int max = (int)luaL_optinteger(L, 2, 20);
    if (max < 1) max = 1;
    if (max > 100) max = 100;
    int which = dict_index(L, 3);
    char (*w)[64] = malloc((size_t)max * 64);
    if (!w) return fail(L, "out of memory");
    int n = which == -2 ? 0 : dict_browse(which, from, w, max);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(L, w[i]); lua_rawseti(L, -2, i + 1); }
    free(w);
    return 1;
}
/* gx.dict.word(seed [, dict_id]) -> a headword picked by the number (day number: word of the day) */
static int dc_word(lua_State *L)
{
    uint32_t seed = (uint32_t)luaL_checkinteger(L, 1);
    int which = dict_index(L, 2);
    char w[64];
    if (which == -2 || dict_word_at_seed(which, seed, w) < 0) return fail(L, "no dictionary");
    lua_pushstring(L, w);
    return 1;
}

/* ------------------------------------------------------------ gx.net: the system's HTTP(S) client */

/* The table's headers = { name = value } as "name: value\r\n" lines, pushed on the
 * stack; no line breaks in them (a header cannot smuggle another request). */
static const char *header_lines(lua_State *L, int arg)
{
    lua_getfield(L, arg, "headers");
    lua_pushliteral(L, "");
    int t = lua_gettop(L) - 1, acc = t + 1;
    if (lua_istable(L, t)) {
        lua_pushnil(L);
        while (lua_next(L, t)) {
            const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL, *v = lua_tostring(L, -1);
            if (k && v && !strpbrk(k, "\r\n:") && !strpbrk(v, "\r\n")) {
                lua_pushfstring(L, "%s%s: %s\r\n", lua_tostring(L, acc), k, v);
                lua_replace(L, acc);
            }
            lua_pop(L, 1);
        }
    }
    lua_remove(L, t);
    return lua_tostring(L, -1);          /* stays on the stack until the caller returns */
}

/* gx.net.get(url, [{ to = path, sha256 = hex, max = bytes, headers = { name = value } }]) -> id
 * Downloads in the background; a GXE_ASYNC event (id, key "net") arrives
 * when it ends. Without 'to' the body is kept in memory (max 2 MiB). */
static int nt_get(lua_State *L)
{
    const char *url = luaL_checkstring(L, 1);
    const char *to = NULL, *sha = NULL;
    size_t max = 0;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "to"); to = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, 2, "sha256"); sha = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, 2, "max"); max = (size_t)lua_tointeger(L, -1); lua_pop(L, 1);
    }
    if (strncmp(url, "https://", 8) && strncmp(url, "http://", 7) && strncmp(url, "file://", 7))
        return luaL_error(L, "gx.net.get: only http(s) addresses");
    const char *hdrs = NULL;
    if (lua_istable(L, 2)) hdrs = header_lines(L, 2);
    int id = https_job_start(url, to, sha, max, hdrs);
    if (id < 0) { lua_pushnil(L); lua_pushstring(L, "out of memory"); return 2; }
    lua_pushinteger(L, id);
    return 1;
}

/* gx.net.request{ url, [method = "POST"], [headers = { name = value }], [body], [content_type], [max] } -> id
 * (0.9) An API call in the background: the answer's body is kept whatever its
 * status (gx.net.status(id).status tells it); a GXE_ASYNC event as for get. */
static int nt_request(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "url"); const char *url = luaL_checkstring(L, -1); lua_pop(L, 1);
    if (strncmp(url, "https://", 8) && strncmp(url, "http://", 7))
        return luaL_error(L, "gx.net.request: only http(s) addresses");
    lua_getfield(L, 1, "method"); const char *method = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "content_type"); const char *ct = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "max"); size_t max = (size_t)lua_tointeger(L, -1); lua_pop(L, 1);
    size_t blen = 0;
    lua_getfield(L, 1, "body"); const char *body = lua_tolstring(L, -1, &blen); lua_pop(L, 1);
    const char *hdrs = header_lines(L, 1);
    if (method && strpbrk(method, " \r\n")) return luaL_error(L, "gx.net.request: bad method");
    int id = https_job_request(url, method ? method : (body ? "POST" : "GET"), hdrs, body, blen,
                               ct ? ct : (body ? "application/json" : NULL), max);
    if (id < 0) { lua_pushnil(L); lua_pushstring(L, "out of memory"); return 2; }
    lua_pushinteger(L, id);
    return 1;
}

/* gx.net.status(id) -> { state = "running"|"done"|"failed", done, total, status, error, body } | nil */
static int nt_status(lua_State *L)
{
    int state, status;
    int64_t done, total;
    char err[160];
    char *body = NULL;
    size_t blen = 0;
    if (!https_job_status((int)luaL_checkinteger(L, 1), &state, &done, &total, &status, err, sizeof(err), &body, &blen))
        return 0;
    lua_createtable(L, 0, 6);
    SETF_S("state", state == HJ_RUNNING ? "running" : state == HJ_DONE ? "done" : "failed");
    SETF_I("done", done);
    SETF_I("total", total);
    SETF_I("status", status);
    SETF_S("error", err);
    if (body) { lua_pushlstring(L, body, blen); lua_setfield(L, -2, "body"); free(body); }
    if (state != HJ_RUNNING) {
        char *h = malloc(2048);
        if (h) { https_job_headers((int)lua_tointeger(L, 1), h, 2048); SETF_S("headers", h); free(h); }
    }
    return 1;
}

static int nt_cancel(lua_State *L) { https_job_cancel((int)luaL_checkinteger(L, 1)); return 0; }
static int nt_forget(lua_State *L) { https_job_forget((int)luaL_checkinteger(L, 1)); return 0; }
static int nt_online(lua_State *L) { lua_pushboolean(L, https_online()); return 1; }
static int nt_sha256(lua_State *L)
{
    char h[65];
    if (https_sha256_file(luaL_checkstring(L, 1), h) < 0) return 0;
    lua_pushstring(L, h);
    return 1;
}

/* ------------------------------------------------------------ gx.update: system updates */

static int up_status(lua_State *L)
{
    struct update_info u;
    update_get(&u);
    lua_createtable(L, 0, 10);
    SETF_S("state", update_state_name(u.state));
    SETF_S("current", u.current);
    SETF_S("latest", u.latest);
    SETF_S("name", u.name);
    SETF_S("notes", u.notes);
    SETF_I("size", u.size);
    SETF_I("done", u.done);
    SETF_I("last_check", u.last_check);
    SETF_S("error", u.error);
    SETF_S("importance", u.importance[0] ? u.importance : "normal");
    SETF_S("notice", u.notice);
    SETF_B("backup", u.backup);
    SETF_I("app_updates", u.app_updates);
    SETF_S("app_names", u.app_names);
    SETF_B("background", u.background);
    SETF_B("wifi_for_check", u.wifi_for_check);
    SETF_I("next_check", u.next_check_s);
    char t[400];
    update_status_text(t, sizeof(t));
    SETF_S("summary", t);
    return 1;
}
/* gx.update.whats_new() -> { from =, to = } | nil: GlyphexOS was updated and the
 * home manager has not shown what is new yet. gx.update.whats_new_done(). */
static int up_whats_new(lua_State *L)
{
    char from[24] = "", to[24] = "";
    if (!update_whats_new(from, sizeof(from), to, sizeof(to))) return 0;
    lua_createtable(L, 0, 2);
    SETF_S("from", from);
    SETF_S("to", to);
    return 1;
}
static int up_whats_new_done(lua_State *L) { (void)L; update_whats_new_done(); return 0; }
/* gx.update.notices() -> { {id, level, title, body, action}, ... } waiting for the user */
static int up_notices(lua_State *L)
{
    struct update_notice *n = malloc(sizeof(*n) * UPDATE_NOTICES_MAX);
    int k = n ? update_notices(n, UPDATE_NOTICES_MAX) : 0;
    lua_createtable(L, k, 0);
    for (int i = 0; i < k; i++) {
        lua_createtable(L, 0, 5);
        SETF_S("id", n[i].id); SETF_S("level", n[i].level); SETF_S("title", n[i].title);
        SETF_S("body", n[i].body); SETF_S("action", n[i].action);
        lua_rawseti(L, -2, i + 1);
    }
    free(n);
    return 1;
}
static int up_ack(lua_State *L) { update_notice_ack(luaL_checkstring(L, 1)); return 0; }
static int up_check(lua_State *L) { lua_pushboolean(L, update_check(true) == 0); return 1; }
static int up_download(lua_State *L) { lua_pushboolean(L, update_download() == 0); return 1; }
static int up_install(lua_State *L)
{
    char err[200];
    if (update_request_install(err, sizeof(err)) < 0) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}
static int up_compare(lua_State *L)
{
    lua_pushinteger(L, version_compare(luaL_checkstring(L, 1), luaL_checkstring(L, 2)));
    return 1;
}

/* ------------------------------------------------------------ gx.vpn (0.13) */

static int vp_status(lua_State *L)
{
    struct vpn_status v;
    vpn_get(&v);
    lua_createtable(L, 0, 6);
    SETF_S("state", vpn_state_name(v.state));
    SETF_S("config", v.config);
    SETF_S("endpoint", v.endpoint);
    if (v.error[0]) SETF_S("error", v.error);
    if (v.state == VPN_UP) {
        char ip[20];
        ksnprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)(v.ip >> 24), (unsigned)(v.ip >> 16 & 255), (unsigned)(v.ip >> 8 & 255), (unsigned)(v.ip & 255));
        SETF_S("ip", ip);
        SETF_I("connected_s", (uptime_ms() - v.since_ms) / 1000);
    }
    SETF_B("here", vpn_wanted_for(proc_of(L)->pkg.id));        /* does this app go through it? */
    return 1;
}
static bool vpn_allowed(lua_State *L) { return proc_of(L)->pkg.system; }
static int vp_list(lua_State *L)
{
    char (*names)[48] = malloc(VPN_MAX_CONFIGS * 48);
    int n = names ? vpn_list(names, VPN_MAX_CONFIGS) : 0;
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(L, names[i]); lua_rawseti(L, -2, i + 1); }
    free(names);
    return 1;
}
static int vp_import(lua_State *L)
{
    size_t n;
    const char *name = luaL_checkstring(L, 1), *text = luaL_checklstring(L, 2, &n);
    char err[160] = "";
    if (!vpn_allowed(L)) return fail(L, "only for built-in packages");
    if (vpn_import(name, text, n, err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}
static int vp_remove(lua_State *L)
{
    if (!vpn_allowed(L)) return fail(L, "only for built-in packages");
    lua_pushboolean(L, vpn_remove(luaL_checkstring(L, 1)) == 0);
    return 1;
}
static int vp_connect(lua_State *L)
{
    char err[160] = "";
    if (!vpn_allowed(L)) return fail(L, "only for built-in packages");
    if (vpn_connect(err, sizeof(err)) < 0) return fail(L, err);
    lua_pushboolean(L, 1);
    return 1;
}
static int vp_disconnect(lua_State *L) { if (vpn_allowed(L)) vpn_disconnect(); return 0; }
/* gx.vpn.users() -> { {id=, tunnel=n, direct=n, ago_s=}, ... }: who connected
 * while the tunnel was up, through it or around it (0.14). */
static int vp_users(lua_State *L)
{
    struct vpn_user u[12];
    int n = vpn_users(u, 12);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 4);
        SETF_S("id", u[i].id);
        SETF_I("tunnel", u[i].tunnel);
        SETF_I("direct", u[i].direct);
        SETF_I("ago_s", (uptime_ms() - u[i].last_ms) / 1000);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

void lapi_net_open(lua_State *L)
{
    static const luaL_Reg vpn[] = {
        { "status", vp_status }, { "list", vp_list }, { "import", vp_import }, { "remove", vp_remove },
        { "connect", vp_connect }, { "disconnect", vp_disconnect }, { "users", vp_users }, { NULL, NULL } };
    luaL_newlib(L, vpn);
    lua_setfield(L, -2, "vpn");
    static const luaL_Reg net[] = {
        { "get", nt_get }, { "request", nt_request }, { "status", nt_status }, { "cancel", nt_cancel }, { "forget", nt_forget },
        { "online", nt_online }, { "sha256", nt_sha256 }, { NULL, NULL } };
    luaL_newlib(L, net);
    lua_setfield(L, -2, "net");
    static const luaL_Reg upd[] = {
        { "status", up_status }, { "check", up_check }, { "download", up_download }, { "install", up_install },
        { "compare", up_compare }, { "whats_new", up_whats_new }, { "whats_new_done", up_whats_new_done },
        { "notices", up_notices }, { "ack", up_ack }, { NULL, NULL } };
    luaL_newlib(L, upd);
    lua_setfield(L, -2, "update");
    static const luaL_Reg dictf[] = {
        { "list", dc_list }, { "lookup", dc_lookup }, { "prefix", dc_prefix }, { "rescan", dc_rescan },
        { "browse", dc_browse }, { "word", dc_word },
        { NULL, NULL } };
    luaL_newlib(L, dictf);
    lua_setfield(L, -2, "dict");
    static const luaL_Reg wifi[] = {
        { "status", wf_status }, { "set_enabled", wf_set_enabled }, { "scan", wf_scan },
        { "networks", wf_networks }, { "connect", wf_connect }, { "join", wf_join }, { "disconnect", wf_disconnect },
        { "forget", wf_forget }, { "saved", wf_saved }, { NULL, NULL } };
    static const luaL_Reg usb[] = {
        { "status", usb_status }, { "share", usb_share }, { "decline", usb_decline }, { NULL, NULL } };
    luaL_newlib(L, wifi);
    lua_setfield(L, -2, "wifi");
    luaL_newlib(L, usb);
    lua_setfield(L, -2, "usb");
    lua_getfield(L, -1, "power");
    lua_pushcfunction(L, pw_stats); lua_setfield(L, -2, "battery_stats");
    lua_pushcfunction(L, pw_usage); lua_setfield(L, -2, "usage");
    lua_pushcfunction(L, pw_usage_reset); lua_setfield(L, -2, "usage_reset");
    lua_pop(L, 1);
    lua_getfield(L, -1, "system");
    lua_pushcfunction(L, sy_load); lua_setfield(L, -2, "load");
    lua_pushcfunction(L, sy_processes); lua_setfield(L, -2, "processes");
    lua_pushcfunction(L, sy_stop); lua_setfield(L, -2, "stop");
    lua_pushcfunction(L, sy_start_background); lua_setfield(L, -2, "start_background");
    lua_pushcfunction(L, sy_set_background); lua_setfield(L, -2, "set_background");
    lua_pop(L, 1);
    lua_getfield(L, -1, "package");
    lua_pushcfunction(L, pk_setting); lua_setfield(L, -2, "setting");
    lua_pushcfunction(L, pk_set_setting); lua_setfield(L, -2, "set_setting");
    lua_pop(L, 1);
}
