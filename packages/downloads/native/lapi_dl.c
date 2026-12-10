/*
 * Downloads: require("dl") - the Lua side of the download engine.
 *
 *   dl.add(link [, {dir=, name=}])      http(s) URL or magnet link -> id | nil, err
 *   dl.add_torrent(path [, {dir=}])     a .torrent file -> id | nil, err
 *   dl.list()                           { {id, kind, state, name, size, done, rate, peers, seeds, path, err, ...} }
 *   dl.pause(id) / dl.resume(id) / dl.retry(id)
 *   dl.remove(id [, delete_files])
 *   dl.clear_finished()
 *   dl.files(id) / dl.set_wanted(id, i, bool)   torrent files (1-based)
 *   dl.peers(id) / dl.trackers(id) / dl.info(id) / dl.magnet(id) / dl.verify(id)
 *   dl.config() / dl.set_config{dir=, books_to_library=, max_http=, max_peers=, keep_awake=, dht=, pex=,
 *                               notify=, rate_limit_kb=}
 */
#include "dl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "lua.h"
#include "lauxlib.h"
#include <glyphex/native.h>

static const char *state_name(int s)
{
    static const char *n[] = { "queued", "connecting", "metadata", "checking", "downloading", "paused", "done", "error" };
    return s >= 0 && s <= DS_ERROR ? n[s] : "?";
}

#define SETS(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETI(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETB(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

static void push_job(lua_State *L, struct dl_job *j)
{
    lua_createtable(L, 0, 18);
    SETI("id", j->id);
    SETS("kind", j->kind == DLK_TORRENT ? "torrent" : "http");
    SETS("state", state_name(j->state));
    SETB("paused", j->paused);
    if (j->name[0]) SETS("name", j->name);
    else {
        /* before the server answers: the last part of the link */
        char nm[200] = "";
        const char *u = strstr(j->url, "://");
        u = u ? u + 3 : j->url;
        const char *end = u + strcspn(u, "?#");
        const char *last = end;
        while (last > u && last[-1] != '/') last--;
        if (end > last && strchr(u, '/') && strchr(u, '/') < last) snprintf(nm, sizeof(nm), "%.*s", (int)(end - last), last);
        else snprintf(nm, sizeof(nm), "%.*s", (int)strcspn(u, "/?#"), u);
        SETS("name", nm[0] ? nm : "download");
    }
    SETS("dir", j->dir);
    SETS("path", j->path);
    SETS("url", j->url);
    SETI("size", j->size);
    SETI("done", j->done);
    SETI("rate", j->rate);
    SETI("added", j->added);
    SETI("finished", j->finished);
    if (j->err[0]) SETS("err", j->err);
    SETB("to_books", j->to_books);
    if (j->kind == DLK_TORRENT) {
        int seeds;
        int peers = dl_bt_peer_count(j, &seeds);
        SETI("peers", peers);
        SETI("seeds", seeds);
    } else SETB("resumable", j->resumable);
}

static int l_list(lua_State *L)
{
    dl_lock();
    lua_newtable(L);
    int i = 0;
    for (struct dl_job *j = dl_jobs; j; j = j->next) {
        if (j->removed) continue;
        push_job(L, j);
        lua_rawseti(L, -2, ++i);
    }
    dl_unlock();
    return 1;
}

static int l_get(lua_State *L)
{
    dl_lock();
    struct dl_job *j = dl_job_find((int)luaL_checkinteger(L, 1));
    if (j) push_job(L, j); else lua_pushnil(L);
    dl_unlock();
    return 1;
}

static void opt_dir(lua_State *L, int idx, char *dir, size_t n)
{
    snprintf(dir, n, "%s", dl_cfg.dir);
    if (lua_istable(L, idx)) {
        lua_getfield(L, idx, "dir");
        if (lua_isstring(L, -1) && *lua_tostring(L, -1)) snprintf(dir, n, "%s", lua_tostring(L, -1));
        lua_pop(L, 1);
    }
}

static int l_add(lua_State *L)
{
    const char *link = luaL_checkstring(L, 1);
    while (*link == ' ') link++;
    char dir[256], name[200] = "", err[160] = "";
    opt_dir(L, 2, dir, sizeof(dir));
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "name");
        if (lua_isstring(L, -1)) { snprintf(name, sizeof(name), "%s", lua_tostring(L, -1)); dl_sanitize_name(name); }
        lua_pop(L, 1);
    }
    dl_mkdirs(dir);
    bool magnet = !strncasecmp(link, "magnet:", 7);
    if (!magnet && strncasecmp(link, "http://", 7) && strncasecmp(link, "https://", 8)) {
        lua_pushnil(L);
        lua_pushstring(L, "Only http://, https:// and magnet: links can be downloaded.");
        return 2;
    }
    if (strlen(link) >= sizeof(((struct dl_job *)0)->url)) { lua_pushnil(L); lua_pushstring(L, "The link is too long."); return 2; }
    dl_lock();
    struct dl_job *j = dl_job_new(magnet ? DLK_TORRENT : DLK_HTTP);
    if (!j) { dl_unlock(); lua_pushnil(L); lua_pushstring(L, "out of memory"); return 2; }
    snprintf(j->dir, sizeof(j->dir), "%s", dir);
    int r = 0;
    if (magnet) r = dl_bt_add_magnet(j, link, err, sizeof(err));
    else {
        snprintf(j->url, sizeof(j->url), "%s", link);
        if (name[0]) snprintf(j->name, sizeof(j->name), "%s", name);
    }
    if (r < 0) {
        if (j->t) { j->removed = true; j->delete_files = false; }      /* the torrent thread frees it */
        else dl_job_free(j);
        dl_unlock();
        lua_pushnil(L);
        lua_pushstring(L, err);
        return 2;
    }
    int id = j->id;
    dl_jobs_save();
    dl_unlock();
    lua_pushinteger(L, id);
    return 1;
}

static int l_add_torrent(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    char dir[256], err[160] = "";
    opt_dir(L, 2, dir, sizeof(dir));
    size_t n;
    char *d = dl_read_file(path, &n, 16 << 20);
    if (!d) { lua_pushnil(L); lua_pushstring(L, "cannot read the torrent file"); return 2; }
    dl_mkdirs(dir);
    dl_lock();
    struct dl_job *j = dl_job_new(DLK_TORRENT);
    if (!j) { dl_unlock(); free(d); lua_pushnil(L); lua_pushstring(L, "out of memory"); return 2; }
    snprintf(j->dir, sizeof(j->dir), "%s", dir);
    int r = dl_bt_add_torrent(j, (const uint8_t *)d, n, err, sizeof(err));
    free(d);
    if (r < 0) {
        if (j->t) j->removed = true; else dl_job_free(j);
        dl_unlock();
        lua_pushnil(L);
        lua_pushstring(L, err);
        return 2;
    }
    int id = j->id;
    dl_unlock();
    lua_pushinteger(L, id);
    return 1;
}

static struct dl_job *job_arg(lua_State *L)
{
    struct dl_job *j = dl_job_find((int)luaL_checkinteger(L, 1));
    return j;
}

static int l_pause(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j && j->state != DS_DONE) {
        if (j->kind == DLK_TORRENT) dl_bt_set_paused(j, true);
        else { j->paused = true; if (!j->running) j->state = DS_PAUSED; }
        dl_jobs_save();
    }
    dl_unlock();
    lua_pushboolean(L, j != NULL);
    return 1;
}

static int l_resume(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j && j->state != DS_DONE) {
        j->retries = 0;
        if (j->kind == DLK_TORRENT) dl_bt_set_paused(j, false);
        else {
            j->paused = false;
            if (!j->running) { j->state = DS_QUEUED; j->err[0] = 0; }
        }
        dl_jobs_save();
    }
    dl_unlock();
    lua_pushboolean(L, j != NULL);
    return 1;
}

static int l_retry(lua_State *L) { return l_resume(L); }

static int l_remove(lua_State *L)
{
    bool del = lua_toboolean(L, 2);
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j) {
        j->delete_files = del;
        if (j->kind == DLK_TORRENT && j->t) dl_bt_remove(j);           /* the torrent thread lets go of it */
        else if (j->kind == DLK_HTTP && j->running) { j->removed = true; }   /* the worker lets go of it */
        else {
            if (del) {
                char part[600];
                snprintf(part, sizeof(part), "%s.part", j->path);
                unlink(part);
                if (j->path[0] && j->kind == DLK_HTTP) unlink(j->path);
            }
            dl_job_free(j);
        }
        dl_jobs_save();
    }
    dl_unlock();
    lua_pushboolean(L, j != NULL);
    return 1;
}

static int l_clear_finished(lua_State *L)
{
    dl_lock();
    int n = 0;
    for (struct dl_job *j = dl_jobs, *next; j; j = next) {
        next = j->next;
        if (j->removed || j->state != DS_DONE) continue;
        if (j->kind == DLK_TORRENT && j->t) dl_bt_remove(j);
        else dl_job_free(j);
        n++;
    }
    dl_jobs_save();
    dl_unlock();
    lua_pushinteger(L, n);
    return 1;
}

static int l_files(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j) dl_bt_push_files(L, j); else lua_newtable(L);
    dl_unlock();
    return 1;
}

static int l_set_wanted(lua_State *L)
{
    int i = (int)luaL_checkinteger(L, 2) - 1;
    bool w = lua_toboolean(L, 3);
    dl_lock();
    struct dl_job *j = job_arg(L);
    int r = j ? dl_bt_set_wanted(j, i, w) : -1;
    if (r == 0) dl_jobs_save();
    dl_unlock();
    lua_pushboolean(L, r == 0);
    return 1;
}

static int l_peers(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j) dl_bt_push_peers(L, j); else lua_newtable(L);
    dl_unlock();
    return 1;
}

static int l_trackers(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j) dl_bt_push_trackers(L, j); else lua_newtable(L);
    dl_unlock();
    return 1;
}

static int l_info(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j && j->kind == DLK_TORRENT) dl_bt_push_info(L, j);
    else if (j) { lua_newtable(L); SETB("resumable", j->resumable); if (j->etag[0]) SETS("etag", j->etag); }
    else lua_pushnil(L);
    dl_unlock();
    return 1;
}

static int l_magnet(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    char m[1500] = "";
    if (j && j->kind == DLK_TORRENT) dl_bt_magnet_of(j, m, sizeof(m));
    dl_unlock();
    if (m[0]) lua_pushstring(L, m); else lua_pushnil(L);
    return 1;
}

static int l_verify(lua_State *L)
{
    dl_lock();
    struct dl_job *j = job_arg(L);
    if (j && j->kind == DLK_TORRENT) dl_bt_verify(j);
    dl_unlock();
    lua_pushboolean(L, j != NULL);
    return 1;
}

static int l_config(lua_State *L)
{
    dl_lock();
    lua_createtable(L, 0, 9);
    SETS("dir", dl_cfg.dir);
    SETB("books_to_library", dl_cfg.books_to_library);
    SETI("max_http", dl_cfg.max_http);
    SETI("max_peers", dl_cfg.max_peers);
    SETB("keep_awake", dl_cfg.keep_awake);
    SETB("dht", dl_cfg.dht);
    SETB("pex", dl_cfg.pex);
    SETB("notify", dl_cfg.notify);
    SETI("rate_limit_kb", dl_cfg.rate_limit_kb);
    dl_unlock();
    return 1;
}

static int l_set_config(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    dl_lock();
#define GETB(k) do { lua_getfield(L, 1, #k); if (!lua_isnil(L, -1)) dl_cfg.k = lua_toboolean(L, -1); lua_pop(L, 1); } while (0)
#define GETI(k, lo, hi) do { lua_getfield(L, 1, #k); if (lua_isnumber(L, -1)) { int v = (int)lua_tointeger(L, -1); \
        dl_cfg.k = v < (lo) ? (lo) : v > (hi) ? (hi) : v; } lua_pop(L, 1); } while (0)
    lua_getfield(L, 1, "dir");
    if (lua_isstring(L, -1) && *lua_tostring(L, -1) == '/') snprintf(dl_cfg.dir, sizeof(dl_cfg.dir), "%s", lua_tostring(L, -1));
    lua_pop(L, 1);
    GETB(books_to_library); GETB(keep_awake); GETB(dht); GETB(pex); GETB(notify);
    GETI(max_http, 1, 4); GETI(max_peers, 2, 12); GETI(rate_limit_kb, 0, 100000);
    dl_config_save();
    dl_unlock();
    return 0;
}

static int l_stats(lua_State *L)
{
    dl_lock();
    int active = 0, total = 0;
    uint32_t rate = 0;
    for (struct dl_job *j = dl_jobs; j; j = j->next) {
        if (j->removed) continue;
        total++;
        if (j->state != DS_DONE && j->state != DS_ERROR && !j->paused) active++;
        rate += j->rate;
    }
    lua_createtable(L, 0, 4);
    SETI("active", active);
    SETI("total", total);
    SETI("rate", rate);
    SETI("dht_nodes", dl_dht_nodes());
    dl_unlock();
    return 1;
}

#ifndef GLYPHEX_SIM
GX_NATIVE_LIBRARY;
#endif

GX_EXPORT int luaopen_dl(lua_State *L)
{
    dl_init();
    static const luaL_Reg f[] = {
        { "add", l_add }, { "add_torrent", l_add_torrent }, { "list", l_list }, { "get", l_get }, { "pause", l_pause },
        { "resume", l_resume }, { "retry", l_retry }, { "remove", l_remove }, { "clear_finished", l_clear_finished },
        { "files", l_files }, { "set_wanted", l_set_wanted }, { "peers", l_peers }, { "trackers", l_trackers },
        { "info", l_info }, { "magnet", l_magnet }, { "verify", l_verify }, { "config", l_config },
        { "set_config", l_set_config }, { "stats", l_stats }, { NULL, NULL } };
    luaL_newlib(L, f);
    return 1;
}
