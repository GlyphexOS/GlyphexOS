/*
 * GlyphexOS Browser: the Lua side of the web engine (docs/sdk/web.md).
 * This file and the engine are linked into lib/web.so; the package loads it
 * with require("web") (the kernel's native library loader, docs/sdk/native.md).
 *
 *   local web = require("web")
 *   local pg = web.open(url, { zoom = 2.5, width = 1072, height = 1200,
 *                                 reader = false, light = false, images = true,
 *                                 adblock = true, hide_fixed = true, font = 0,
 *                                 method = "POST", body = "...", content_type = "...",
 *                                 referer = "https://..." })
 * The page loads in the background; "web" events (ev.id = pg:id(),
 * ev.what = "progress" | "ready" | "images" | "layout" | "done" | "error" |
 * "download") say when to redraw; with scripts also "navigate" (a script
 * changed location: status().nav_url), "clicked" (after pg:click(): status().click_result
 * 1 = do the default action, 2 = the page handled it) and "title". 
 */
#include "web.h"
#include <glyphex/native.h>
#include <glyphex/runtime.h>

#include "lua.h"
#include "lauxlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_MT "gx.web.page"
#define SETF_S(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETF_I(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETF_B(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

struct lpage { struct web_page *p; int id; };

/* engine internals (web_internal.h) */
bool adblock_site_enabled(const char *host);
void adblock_set_site(const char *host, bool enabled);
void url_resolve(const char *base, const char *rel, char *out, size_t n);
void url_host(const char *url, char *out, size_t n);
int  cookies_count(void);

static struct web_page *pg(lua_State *L)
{
    struct lpage *lp = luaL_checkudata(L, 1, PAGE_MT);
    if (!lp->p) luaL_error(L, "page is closed");
    return lp->p;
}

static bool optb(lua_State *L, int t, const char *k, bool def)
{
    lua_getfield(L, t, k);
    bool v = lua_isnil(L, -1) ? def : lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}
static double optn(lua_State *L, int t, const char *k, double def)
{
    lua_getfield(L, t, k);
    double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : def;
    lua_pop(L, 1);
    return v;
}
static const char *opts(lua_State *L, int t, const char *k, size_t *len)
{
    lua_getfield(L, t, k);
    const char *v = lua_isstring(L, -1) ? lua_tolstring(L, -1, len) : NULL;
    lua_pop(L, 1);                 /* the string stays alive in the options table */
    return v;
}

static int w_open(lua_State *L)
{
    static int next_id = 1;
    const char *url = luaL_checkstring(L, 1);
    struct web_open_opts o = { .zoom = 2.5f, .images = true, .adblock = true, .hide_fixed = true };
    if (lua_istable(L, 2)) {
        o.zoom = (float)optn(L, 2, "zoom", 2.5);
        o.width = (int)optn(L, 2, "width", 0);
        o.height = (int)optn(L, 2, "height", 0);
        o.reader = optb(L, 2, "reader", false);
        o.light = optb(L, 2, "light", false);
        o.images = optb(L, 2, "images", true);
        o.adblock = optb(L, 2, "adblock", true);
        o.hide_fixed = optb(L, 2, "hide_fixed", true);
        o.font = (int)optn(L, 2, "font", 0);
        o.method = opts(L, 2, "method", NULL);
        o.body = opts(L, 2, "body", &o.body_len);
        o.content_type = opts(L, 2, "content_type", NULL);
        o.referer = opts(L, 2, "referer", NULL);
    }
    struct lpage *lp = lua_newuserdatauv(L, sizeof(*lp), 0);
    lp->id = next_id++;
    lp->p = NULL;
    luaL_setmetatable(L, PAGE_MT);
    runtime_keepalive();
    lp->p = web_open(url, &o, NULL, lp->id);
    if (!lp->p) return luaL_error(L, "out of memory");
    return 1;
}

static int p_id(lua_State *L) { struct lpage *lp = luaL_checkudata(L, 1, PAGE_MT); lua_pushinteger(L, lp->id); return 1; }

static int p_status(lua_State *L)
{
    struct web_page *p = pg(L);
    struct web_status *s = malloc(sizeof(*s));
    if (!s) return 0;
    web_status(p, s);
    static const char *const states[] = { "loading", "styling", "ready", "done", "download", "error" };
    lua_createtable(L, 0, 24);
    SETF_S("state", states[s->state]);
    SETF_S("url", s->url);
    SETF_S("title", s->title);
    if (s->error[0]) SETF_S("error", s->error);
    SETF_S("content_type", s->content_type);
    if (s->filename[0]) SETF_S("filename", s->filename);
    if (s->refresh[0]) SETF_S("refresh", s->refresh);
    SETF_I("bytes", s->bytes);
    SETF_I("size", s->size);
    SETF_I("height", s->height);
    SETF_I("images", s->images);
    SETF_I("images_loaded", s->images_loaded);
    SETF_I("blocked", s->blocked);
    SETF_I("scripts", s->scripts);
    SETF_I("forms", s->forms);
    SETF_B("https", s->https);
    SETF_B("cf_challenge", s->cf_challenge);
    SETF_B("reader_ok", s->reader_ok);
    SETF_B("needs_js", s->needs_js);
    SETF_B("fixed_hidden", s->fixed_hidden);
    SETF_B("cert_error", s->cert_error);
    SETF_I("load_ms", s->load_ms);
    if (s->nav_url[0]) { SETF_S("nav_url", s->nav_url); SETF_S("nav_method", s->nav_method); SETF_B("nav_replace", s->nav_replace); }
    SETF_B("js", s->js);
    SETF_I("click_result", s->click_result);
    free(s);
    return 1;
}

static int p_draw(lua_State *L)
{
    struct web_page *p = pg(L);
    web_paint(p, (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3), (int)luaL_checkinteger(L, 4),
              (int)luaL_checkinteger(L, 5), (int)luaL_checkinteger(L, 6));
    return 0;
}

static int p_hit(lua_State *L)
{
    struct web_page *p = pg(L);
    struct web_hit *h = malloc(sizeof(*h));
    if (!h) return 0;
    if (!web_hit(p, (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3), (int)luaL_optinteger(L, 4, 24), h)) { free(h); return 0; }
    static const char *const kinds[] = { "none", "link", "control", "image" };
    static const char *const ctypes[] = { "text", "password", "search", "textarea", "checkbox", "radio", "select", "button",
                                          "submit", "reset", "file", "hidden", "image" };
    lua_createtable(L, 0, 6);
    SETF_S("kind", kinds[h->kind]);
    if (h->url[0]) SETF_S("url", h->url);
    SETF_S("text", h->text);
    if (h->kind == WH_CONTROL) {
        SETF_I("ctl", h->ctl);
        SETF_S("type", h->ctl_type >= 0 && h->ctl_type < 13 ? ctypes[h->ctl_type] : "text");
        SETF_S("name", h->name);
    }
    free(h);
    return 1;
}

static int p_next(lua_State *L) { lua_pushinteger(L, web_next_page(pg(L), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3))); return 1; }
static int p_prev(lua_State *L) { lua_pushinteger(L, web_prev_page(pg(L), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3))); return 1; }
static int p_anchor(lua_State *L) { int y = web_anchor(pg(L), luaL_checkstring(L, 2)); if (y < 0) return 0; lua_pushinteger(L, y); return 1; }
static int p_find(lua_State *L)
{
    int y = web_find(pg(L), luaL_checkstring(L, 2), (int)luaL_optinteger(L, 3, -1), lua_toboolean(L, 4));
    if (y < 0) return 0;
    lua_pushinteger(L, y);
    return 1;
}

static int p_form_value(lua_State *L) { lua_pushstring(L, web_form_value(pg(L), (int)luaL_checkinteger(L, 2))); return 1; }
static int p_form_checked(lua_State *L) { lua_pushboolean(L, web_form_checked(pg(L), (int)luaL_checkinteger(L, 2))); return 1; }
static int p_form_placeholder(lua_State *L) { lua_pushstring(L, web_form_placeholder(pg(L), (int)luaL_checkinteger(L, 2))); return 1; }
static int p_form_set(lua_State *L) { web_form_set(pg(L), (int)luaL_checkinteger(L, 2), luaL_checkstring(L, 3)); return 0; }
static int p_form_toggle(lua_State *L) { web_form_toggle(pg(L), (int)luaL_checkinteger(L, 2)); return 0; }
static int p_form_select(lua_State *L) { web_form_select(pg(L), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3)); return 0; }
static int p_form_options(lua_State *L)
{
    const char *labels[64];
    int sel = 0;
    int n = web_form_options(pg(L), (int)luaL_checkinteger(L, 2), labels, 64, &sel);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) { lua_pushstring(L, labels[i]); lua_rawseti(L, -2, i + 1); }
    lua_pushinteger(L, sel);
    return 2;
}
static int p_submit(lua_State *L)
{
    char url[2048];
    const char *method = "GET";
    char *body = NULL;
    if (web_form_submit(pg(L), (int)luaL_checkinteger(L, 2), url, sizeof(url), &method, &body) < 0) return 0;
    lua_pushstring(L, url);
    lua_pushstring(L, method);
    if (body) { lua_pushstring(L, body); free(body); } else lua_pushnil(L);
    return 3;
}
static int p_save(lua_State *L)
{
    if (web_save(pg(L), luaL_checkstring(L, 2)) < 0) { lua_pushnil(L); lua_pushstring(L, "Could not write the file"); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}
static int p_relayout(lua_State *L)
{
    runtime_keepalive();
    web_relayout(pg(L), (float)luaL_optnumber(L, 2, 0), (int)luaL_optinteger(L, 3, 0), (int)luaL_optinteger(L, 4, 0));
    return 0;
}
static int p_click(lua_State *L)
{
    lua_pushboolean(L, web_click(pg(L), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3)));
    return 1;
}
static int p_form_changed(lua_State *L) { web_form_changed(pg(L), (int)luaL_checkinteger(L, 2)); return 0; }
static int p_submit_js(lua_State *L) { lua_pushboolean(L, web_form_submit_js(pg(L), (int)luaL_checkinteger(L, 2))); return 1; }
static int p_nav_body(lua_State *L)
{
    size_t n;
    char ct[96];
    char *b = web_nav_body(pg(L), &n, ct, sizeof(ct));
    if (!b) return 0;
    lua_pushlstring(L, b, n);
    lua_pushstring(L, ct);
    free(b);
    return 2;
}
static int p_stop(lua_State *L) { web_stop(pg(L)); return 0; }
static int p_close(lua_State *L)
{
    struct lpage *lp = luaL_checkudata(L, 1, PAGE_MT);
    if (lp->p) { web_close(lp->p); lp->p = NULL; }
    return 0;
}

/* ---- module functions */

static int w_prefs(lua_State *L)
{
    struct web_prefs p;
    web_get_prefs(&p);
    if (lua_istable(L, 1)) {
        size_t n;
        const char *ua = opts(L, 1, "user_agent", &n);
        if (ua) snprintf(p.user_agent, sizeof(p.user_agent), "%s", ua);
        p.do_not_track = optb(L, 1, "do_not_track", p.do_not_track);
        p.block_third_party_cookies = optb(L, 1, "block_third_party_cookies", p.block_third_party_cookies);
        p.https_upgrade = optb(L, 1, "https_upgrade", p.https_upgrade);
        p.private_mode = optb(L, 1, "private_mode", p.private_mode);
        p.cookies = optb(L, 1, "cookies", p.cookies);
        p.javascript = optb(L, 1, "javascript", p.javascript);
        web_set_prefs(&p);
    }
    lua_createtable(L, 0, 6);
    SETF_S("user_agent", p.user_agent);
    SETF_B("do_not_track", p.do_not_track);
    SETF_B("block_third_party_cookies", p.block_third_party_cookies);
    SETF_B("https_upgrade", p.https_upgrade);
    SETF_B("private_mode", p.private_mode);
    SETF_B("cookies", p.cookies);
    SETF_B("javascript", p.javascript);
    SETF_I("cookie_count", cookies_count());
    return 1;
}

static int w_clear_cookies(lua_State *L) { (void)L; web_clear_cookies(); return 0; }
static int w_adblock_site(lua_State *L)
{
    const char *host = luaL_checkstring(L, 1);
    if (!lua_isnoneornil(L, 2)) adblock_set_site(host, lua_toboolean(L, 2));
    lua_pushboolean(L, adblock_site_enabled(host));
    return 1;
}
static int w_adblock_reload(lua_State *L) { (void)L; web_adblock_reload(); return 0; }
static int w_allow_insecure(lua_State *L) { web_allow_insecure(luaL_checkstring(L, 1)); return 0; }
static int w_resolve(lua_State *L)
{
    char out[2048];
    url_resolve(luaL_checkstring(L, 1), luaL_checkstring(L, 2), out, sizeof(out));
    lua_pushstring(L, out);
    return 1;
}
static int w_host(lua_State *L)
{
    char out[256];
    url_host(luaL_checkstring(L, 1), out, sizeof(out));
    lua_pushstring(L, out);
    return 1;
}

GX_NATIVE_LIBRARY;                       /* ABI stamp the loader checks */

GX_EXPORT int luaopen_web(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "id", p_id }, { "status", p_status }, { "draw", p_draw }, { "hit", p_hit }, { "next_page", p_next },
        { "prev_page", p_prev }, { "anchor", p_anchor }, { "find", p_find }, { "form_value", p_form_value },
        { "form_checked", p_form_checked }, { "form_placeholder", p_form_placeholder }, { "form_set", p_form_set },
        { "form_toggle", p_form_toggle }, { "form_select", p_form_select }, { "form_options", p_form_options },
        { "submit", p_submit }, { "save", p_save }, { "relayout", p_relayout }, { "stop", p_stop }, { "close", p_close },
        { "click", p_click }, { "form_changed", p_form_changed }, { "submit_js", p_submit_js }, { "nav_body", p_nav_body },
        { NULL, NULL } };
    luaL_newmetatable(L, PAGE_MT);
    lua_newtable(L);
    luaL_setfuncs(L, methods, 0);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, p_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    static const luaL_Reg funcs[] = {
        { "open", w_open }, { "prefs", w_prefs }, { "clear_cookies", w_clear_cookies }, { "adblock_site", w_adblock_site },
        { "adblock_reload", w_adblock_reload }, { "allow_insecure", w_allow_insecure }, { "resolve", w_resolve },
        { "host", w_host }, { NULL, NULL } };
    web_init();
    luaL_newlib(L, funcs);
    return 1;
}
