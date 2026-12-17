/*
 * GlyphexOS - Lua API: gx.doc (document engines) and gx.xml (HTML/XML
 * parser). See docs/sdk/lua-api.md and docs/sdk/reading-managers.md.
 */
#define LOG_TAG "lapi"
#include "runtime_internal.h"
#include "../doc/doc_internal.h"
#include <glyphex/doc.h>
#include <glyphex/gfx.h>
#include <glyphex/kernel.h>
#include <glyphex/kprintf.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define DOC_MT "gx.doc"

int lapi_push_image(lua_State *L, struct gfx_image *img);

struct ldoc { struct doc *d; };

static struct doc *check_doc(lua_State *L, int i)
{
    struct ldoc *ld = luaL_checkudata(L, i, DOC_MT);
    if (!ld->d) luaL_error(L, "document is closed");
    return ld->d;
}

#define SETS(k, v) do { lua_pushstring(L, (v)); lua_setfield(L, -2, (k)); } while (0)
#define SETI(k, v) do { lua_pushinteger(L, (lua_Integer)(v)); lua_setfield(L, -2, (k)); } while (0)
#define SETB(k, v) do { lua_pushboolean(L, (v)); lua_setfield(L, -2, (k)); } while (0)

static int d_open(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    char err[160];
    struct doc *d = doc_open(path, err, sizeof(err));
    if (!d) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    struct ldoc *ld = lua_newuserdatauv(L, sizeof(*ld), 0);
    ld->d = d;
    luaL_setmetatable(L, DOC_MT);
    return 1;
}

static int d_gc(lua_State *L)
{
    struct ldoc *ld = luaL_checkudata(L, 1, DOC_MT);
    doc_close(ld->d);
    ld->d = NULL;
    return 0;
}

static int d_info(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    const struct doc_meta *m = doc_meta(d);
    lua_createtable(L, 0, 18);
    SETS("format", doc_format(d));
    SETS("kind", doc_kind(d) == DOC_FIXED ? "fixed" : "reflow");
    SETS("title", m->title); SETS("author", m->author); SETS("language", m->language);
    SETS("publisher", m->publisher); SETS("date", m->date); SETS("identifier", m->identifier);
    SETS("series", m->series); SETS("series_index", m->series_index); SETS("description", m->description);
    SETB("rtl", m->rtl); SETB("manga", m->manga); SETB("fixed_layout", m->fixed_layout);
    if (doc_cover_href(d)) SETS("cover", doc_cover_href(d));
    if (doc_kind(d) == DOC_FIXED) SETI("pages", doc_page_count(d));
    SETS("path", d->path);
    return 1;
}

static int d_spine(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    int n = doc_spine_count(d);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 2);
        SETS("href", doc_spine_href(d, i));
        SETB("linear", doc_spine_linear(d, i));
        SETI("size", doc_item_size(d, doc_spine_href(d, i)));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int d_toc(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    int n = doc_toc_count(d);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        const struct doc_toc *t = doc_toc_at(d, i);
        lua_createtable(L, 0, 4);
        SETS("title", t->title);
        if (t->href[0]) SETS("href", t->href);
        if (t->page >= 0) SETI("page", t->page + 1);
        SETI("level", t->level);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int d_read(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    size_t len;
    char *data = doc_read(d, luaL_checkstring(L, 2), &len);
    if (!data) { lua_pushnil(L); lua_pushstring(L, "not found"); return 2; }
    lua_pushlstring(L, data, len);
    free(data);
    return 1;
}

/* doc:image(href, [max_w, max_h]) -> image scaled down to fit (never up) */
static int d_image(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    size_t len;
    char *data = doc_read(d, luaL_checkstring(L, 2), &len);
    if (!data) { lua_pushnil(L); lua_pushstring(L, "image not found"); return 2; }
    char err[96];
    struct gfx_image *img = gfx_image_decode(data, len, err, sizeof(err));
    free(data);
    if (!img) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    int mw = (int)luaL_optinteger(L, 3, 0), mh = (int)luaL_optinteger(L, 4, 0);
    if (mw > 0 && mh > 0 && (img->w > mw || img->h > mh)) {
        struct gfx_image *f = gfx_image_fit(img, mw, mh);
        gfx_image_free(img);
        img = f;
    }
    return lapi_push_image(L, img);
}

static int d_pages(lua_State *L) { lua_pushinteger(L, doc_page_count(check_doc(L, 1))); return 1; }

static int d_page_size(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    float w, h;
    if (!doc_page_size(d, (int)luaL_checkinteger(L, 2) - 1, &w, &h)) return 0;
    lua_pushnumber(L, w);
    lua_pushnumber(L, h);
    return 2;
}

static int d_render(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    char err[128] = "";
    struct gfx_image *img = doc_render(d, (int)luaL_checkinteger(L, 2) - 1, (float)luaL_checknumber(L, 3),
                                       err, sizeof(err));
    if (!img) { lua_pushnil(L); lua_pushstring(L, err[0] ? err : "cannot render"); return 2; }
    return lapi_push_image(L, img);
}

static int d_page_text(lua_State *L)
{
    char *t = doc_page_text(check_doc(L, 1), (int)luaL_checkinteger(L, 2) - 1);
    if (!t) return 0;
    lua_pushstring(L, t);
    free(t);
    return 1;
}

static int d_cover(lua_State *L)
{
    struct doc *d = check_doc(L, 1);
    return lapi_push_image(L, doc_cover(d, (int)luaL_optinteger(L, 2, 1072), (int)luaL_optinteger(L, 3, 1448)));
}

static int d_close(lua_State *L) { return d_gc(L); }

static int g_format(lua_State *L)
{
    const char *f = doc_format_of(luaL_checkstring(L, 1));
    if (!f) return 0;
    lua_pushstring(L, f);
    lua_pushstring(L, doc_format_kind(f));
    return 2;
}

static int g_formats(lua_State *L)
{
    lua_newtable(L);
    for (int i = 0; doc_formats[i]; i++) {
        lua_createtable(L, 0, 3);
        SETS("id", doc_formats[i]);
        SETS("label", doc_format_label(doc_formats[i]));
        SETS("kind", doc_format_kind(doc_formats[i]));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int g_natcmp(lua_State *L)
{
    lua_pushinteger(L, doc_natcmp(luaL_checkstring(L, 1), luaL_checkstring(L, 2)));
    return 1;
}

/* ------------------------------------------------------------ gx.xml */

static const char *const void_tags[] = {
    "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track",
    "wbr", "pagebreak", "image", NULL,
};
/* Opening one of these closes an open <p>. */
static const char *const block_tags[] = {
    "p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "dl", "table", "blockquote", "pre", "hr",
    "section", "article", "aside", "header", "footer", "figure", "nav", "address", "center", NULL,
};

static bool in_list(const char *s, const char *const *l)
{
    for (int i = 0; l[i]; i++) if (!strcmp(s, l[i])) return true;
    return false;
}

static void local_name(const struct xnode *n, char *out, size_t on)
{
    const char *nm = n->name;
    size_t l = n->nlen;
    const char *colon = memchr(nm, ':', l);
    if (colon) { l -= (size_t)(colon + 1 - nm); nm = colon + 1; }
    if (l >= on) l = on - 1;
    for (size_t i = 0; i < l; i++) out[i] = (char)tolower((unsigned char)nm[i]);
    out[l] = 0;
}

/* Push the attributes of n as a table. */
static void push_attrs(lua_State *L, const struct xnode *n)
{
    lua_newtable(L);
    const char *p = n->attrs, *end = n->attrs + n->alen;
    char key[48], val[3072];
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *ks = p;
        while (p < end && *p != '=' && !isspace((unsigned char)*p) && *p != '/') p++;
        size_t kl = (size_t)(p - ks);
        if (!kl) { p++; continue; }
        const char *kn = ks;
        const char *colon = memchr(ks, ':', kl);
        /* keep "epub:type" as "type"; but not xml:lang -> "lang" (same thing) */
        if (colon) { kl -= (size_t)(colon + 1 - ks); kn = colon + 1; }
        if (kl >= sizeof(key)) kl = sizeof(key) - 1;
        for (size_t i = 0; i < kl; i++) key[i] = (char)tolower((unsigned char)kn[i]);
        key[kl] = 0;
        while (p < end && isspace((unsigned char)*p)) p++;
        val[0] = 0;
        if (p < end && *p == '=') {
            p++;
            while (p < end && isspace((unsigned char)*p)) p++;
            const char *vs, *ve;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                vs = p;
                while (p < end && *p != q) p++;
                ve = p;
                if (p < end) p++;
            } else {
                vs = p;
                while (p < end && !isspace((unsigned char)*p)) p++;
                ve = p;
            }
            doc_xml_text(val, sizeof(val), vs, ve);
        }
        lua_pushstring(L, val);
        lua_setfield(L, -2, key);
    }
}

/* gx.xml.parse(text, [xml]) -> root { tag = "#root", [i] = element or string }
 * element = { tag = "p", attr = { ... }, [i] = children }. Tag and
 * attribute names are lower-case local names. Tolerates HTML: void elements,
 * unclosed <p>/<li>, stray close tags; <script> is dropped. With xml = true,
 * or when the first element is that of a feed (rss, feed, rdf, opml), HTML's
 * rules do not apply: <link>…</link> has text there. */
static int x_parse(lua_State *L)
{
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    struct xml x;
    struct xnode n;
    xml_init(&x, s, len);
    enum { MAXD = 200 };
    char tags[MAXD][24];
    int counts[MAXD];
    int depth = 0;
    lua_createtable(L, 4, 1);
    lua_pushstring(L, "#root");
    lua_setfield(L, -2, "tag");
    strcpy(tags[0], "#root");
    counts[0] = 0;
    char *tbuf = NULL;
    size_t tcap = 0;
    bool strict = lua_toboolean(L, 2), first = true;
    static const char *const xml_roots[] = { "rss", "feed", "rdf", "opml", NULL };
    luaL_checkstack(L, MAXD + 20, "document too deep");
    while (xml_next(&x, &n) != X_END) {
        if (n.type == X_TEXT) {
            if (tcap < n.tlen * 4 + 8) {
                tcap = n.tlen * 4 + 8;
                char *nb = realloc(tbuf, tcap);
                if (!nb) break;
                tbuf = nb;
            }
            size_t l = doc_xml_text(tbuf, tcap, n.text, n.text + n.tlen);
            if (!l) continue;
            lua_pushlstring(L, tbuf, l);
            lua_rawseti(L, -2, ++counts[depth]);
            continue;
        }
        char name[24];
        local_name(&n, name, sizeof(name));
        if (!name[0]) continue;
        if (n.type == X_CLOSE) {
            int k = depth;
            while (k > 0 && strcmp(tags[k], name)) k--;
            if (k == 0) continue;                             /* stray close tag */
            while (depth >= k) { lua_pop(L, 1); depth--; }
            continue;
        }
        if (first) { first = false; if (in_list(name, xml_roots)) strict = true; }
        if (!strict && !strcmp(name, "script")) {
            if (n.type == X_OPEN) xml_skip(&x, &n);
            continue;
        }
        /* implicit closes */
        if (!strict && (in_list(name, block_tags) || !strcmp(name, "li") || !strcmp(name, "dt") || !strcmp(name, "dd"))) {
            for (int k = depth; k > 0; k--) {
                bool close_p = !strcmp(tags[k], "p");
                bool close_li = !strcmp(name, "li") && !strcmp(tags[k], "li");
                bool close_dd = (!strcmp(name, "dt") || !strcmp(name, "dd")) && (!strcmp(tags[k], "dt") || !strcmp(tags[k], "dd"));
                if (close_p || close_li || close_dd) {
                    while (depth >= k) { lua_pop(L, 1); depth--; }
                    break;
                }
                if (!strcmp(tags[k], "ul") || !strcmp(tags[k], "ol") || !strcmp(tags[k], "dl") ||
                    !strcmp(tags[k], "table") || !strcmp(tags[k], "div") || !strcmp(tags[k], "blockquote") ||
                    !strcmp(tags[k], "td"))
                    break;
            }
        }
        lua_createtable(L, 2, 2);
        lua_pushstring(L, name);
        lua_setfield(L, -2, "tag");
        push_attrs(L, &n);
        lua_setfield(L, -2, "attr");
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, ++counts[depth]);
        bool is_void = n.type == X_SELF || (!strict && in_list(name, void_tags));
        if (is_void || depth + 1 >= MAXD) { lua_pop(L, 1); continue; }
        depth++;
        doc_set(tags[depth], sizeof(tags[depth]), name);
        counts[depth] = 0;
    }
    free(tbuf);
    while (depth > 0) { lua_pop(L, 1); depth--; }
    return 1;
}

/* gx.xml.text(s): decode entities of a string. */
static int x_text(lua_State *L)
{
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    char *out = malloc(len * 4 + 1);
    if (!out) return luaL_error(L, "out of memory");
    size_t l = doc_xml_text(out, len * 4 + 1, s, s + len);
    lua_pushlstring(L, out, l);
    free(out);
    return 1;
}

static const luaL_Reg doc_methods[] = {
    { "info", d_info }, { "spine", d_spine }, { "toc", d_toc }, { "read", d_read }, { "image", d_image },
    { "pages", d_pages }, { "page_size", d_page_size }, { "render", d_render }, { "page_text", d_page_text },
    { "cover", d_cover }, { "close", d_close }, { NULL, NULL },
};
static const luaL_Reg doc_funcs[] = {
    { "open", d_open }, { "format", g_format }, { "formats", g_formats }, { "natcmp", g_natcmp }, { NULL, NULL },
};
static const luaL_Reg xml_funcs[] = { { "parse", x_parse }, { "text", x_text }, { NULL, NULL } };

/* Expects the gx table on top of the stack. */
void lapi_doc_open(lua_State *L)
{
    luaL_newmetatable(L, DOC_MT);
    lua_newtable(L);
    luaL_setfuncs(L, doc_methods, 0);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, d_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    luaL_newlib(L, doc_funcs);
    lua_setfield(L, -2, "doc");
    luaL_newlib(L, xml_funcs);
    lua_setfield(L, -2, "xml");
}
