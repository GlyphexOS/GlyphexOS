/*
 * GlyphexOS web engine: the DOM for scripts.
 *
 * Every node a script sees is a wrapper object of the native "Node" class
 * pointing at the engine's own struct node (html.c). A node keeps its
 * wrapper for the life of the page (node->jsidx), so identity and expando
 * properties hold. The prototype of a wrapper comes from the prelude's
 * __protos table (HTMLDivElement.prototype, Text.prototype, ...); the native
 * getters and methods below live on Node.prototype and are shared by all.
 *
 * Callers hold web_lock() (scripts run under it), so the UI never sees a
 * half-changed tree. Changes mark the page dirty; js.c restyles and lays out.
 */
#define LOG_TAG "web"
#include "js_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define JP(ctx) js_of(ctx)

/* ------------------------------------------------------------ wrappers */

struct node *js_node(struct js_page *jp, JSValueConst v)
{
    if (!JS_IsObject(v)) return NULL;
    return JS_GetOpaque(v, jp->node_class);
}

static const char *proto_key(const struct node *n)
{
    if (n->type == N_DOC) return "#document";
    if (n->type == N_TEXT) return (n->flags & NF_COMMENT) ? "#comment" : "#text";
    if (n->flags & NF_FRAGMENT) return "#fragment";
    return n->tag;
}

JSValue js_wrap(struct js_page *jp, struct node *n)
{
    JSContext *ctx = jp->ctx;
    if (!n) return JS_NULL;
    if (n->jsidx && (int)n->jsidx <= jp->nwrap) return JS_DupValue(ctx, jp->wrap[n->jsidx - 1]);
    JSValue proto = JS_UNDEFINED;
    if (!JS_IsObject(jp->protos)) {                  /* set by the prelude, possibly while it still runs */
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue t = JS_GetPropertyStr(ctx, g, "__protos");
        JS_FreeValue(ctx, g);
        if (JS_IsObject(t)) jp->protos = t; else JS_FreeValue(ctx, t);
    }
    if (JS_IsObject(jp->protos)) {
        proto = JS_GetPropertyStr(ctx, jp->protos, proto_key(n));
        if (!JS_IsObject(proto)) {
            JS_FreeValue(ctx, proto);
            proto = JS_GetPropertyStr(ctx, jp->protos, n->type == N_ELEM ? "*" : "#text");
        }
    }
    JSValue o = JS_IsObject(proto) ? JS_NewObjectProtoClass(ctx, proto, jp->node_class) : JS_NewObjectClass(ctx, jp->node_class);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(o)) return o;
    JS_SetOpaque(o, n);
    if (jp->nwrap == jp->capwrap) {
        int nc = jp->capwrap ? jp->capwrap * 2 : 256;
        JSValue *nw = realloc(jp->wrap, sizeof(*nw) * (size_t)nc);
        if (!nw) return o;                           /* not cached: identity may differ, still works */
        jp->wrap = nw;
        jp->capwrap = nc;
    }
    jp->wrap[jp->nwrap++] = JS_DupValue(ctx, o);
    n->jsidx = (uint32_t)jp->nwrap;
    return o;
}

void js_dom_free(struct js_page *jp)
{
    for (int i = 0; i < jp->nwrap; i++) {
        struct node *n = JS_GetOpaque(jp->wrap[i], jp->node_class);
        if (n) n->jsidx = 0;
        JS_FreeValue(jp->ctx, jp->wrap[i]);
    }
    free(jp->wrap);
    jp->wrap = NULL;
    jp->nwrap = jp->capwrap = 0;
}

#define THIS_NODE()                                                              \
    struct js_page *jp = JP(ctx);                                                \
    struct node *n = js_node(jp, this_val);                                      \
    if (!n) return JS_ThrowTypeError(ctx, "Illegal invocation");                 \
    struct dom *d = jp->p->dom;                                                  \
    (void)d

static char *arg_str(JSContext *ctx, JSValueConst v, size_t *len)
{
    size_t n = 0;
    const char *s = JS_ToCStringLen(ctx, &n, v);
    if (!s) return NULL;
    char *r = malloc(n + 1);
    if (r) { memcpy(r, s, n); r[n] = 0; }
    JS_FreeCString(ctx, s);
    if (len) *len = n;
    return r;
}

/* ------------------------------------------------------------ tree helpers */

static void reindex(struct node *parent)
{
    if (!parent) return;
    int ci = 0;
    for (struct node *c = parent->first; c; c = c->next) if (c->type == N_ELEM) c->child_index = (uint16_t)++ci;
    for (struct node *c = parent->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        c->sib_count = (uint16_t)ci;
        int ti = 0, tc = 0;
        for (struct node *s = parent->first; s; s = s->next) {
            if (s->type != N_ELEM || s->tag != c->tag) continue;
            tc++;
            if (s == c) ti = tc;
        }
        c->type_index = (uint16_t)ti;
        c->type_count = (uint16_t)tc;
    }
}

static bool connected(const struct node *n)
{
    for (; n; n = n->parent) if (n->type == N_DOC) return true;
    return false;
}

static bool is_ancestor(const struct node *a, const struct node *n)
{
    for (; n; n = n->parent) if (n == a) return true;
    return false;
}

static void queue_pending(struct js_page *jp, struct node *n)
{
    for (int i = 0; i < jp->npending; i++) if (jp->pending[i] == n) return;
    if (jp->npending < 64) jp->pending[jp->npending++] = n;
}

/* A subtree was put into the document: run its scripts, apply its styles,
 * load its images. */
static void inserted(struct js_page *jp, struct node *n)
{
    if (n->type != N_ELEM) return;
    if (node_is(n, "script")) {
        if (n->flags & NF_SCRIPT_RAN) return;
        const char *src = node_attr(n, "src");
        if (src && *src) queue_pending(jp, n);
        else if (n->tlen || n->first) {
            if (!n->tlen && n->first) {                 /* text appended as child nodes */
                struct buf b = { 0 };
                node_text(n, &b);
                n->text = ar_strndup(&jp->p->dom->ar, b.p ? b.p : "", b.len);
                n->tlen = (uint32_t)b.len;
                buf_free(&b);
            }
            js_run_script_node(jp, n);
        }
        return;
    }
    if (node_is(n, "style")) {
        struct buf b = { 0 };
        node_text(n, &b);
        if (b.len) page_add_style_text(jp->p, b.p, b.len);
        buf_free(&b);
        js_mark_dirty(jp, true);
    } else if (node_is(n, "link")) {
        const char *rel = node_attr(n, "rel");
        if (rel && ci_str(rel, "stylesheet")) queue_pending(jp, n);
    } else if (node_is(n, "img") && node_attr(n, "src")) {
        queue_pending(jp, n);
    }
    for (struct node *c = n->first; c; c = c->next) inserted(jp, c);
}

void js_run_pending(struct js_page *jp)
{
    while (jp->npending > 0 && !jp->p->cancel) {
        struct node *n = jp->pending[0];
        memmove(jp->pending, jp->pending + 1, sizeof(jp->pending[0]) * (size_t)--jp->npending);
        if (node_is(n, "script")) js_run_script_node(jp, n);
        else if (node_is(n, "link")) {
            char u[2048];
            url_resolve(jp->p->dom->base, node_attr(n, "href"), u, sizeof(u));
            web_unlock();
            page_add_style_url(jp->p, u);
            web_lock();
            js_mark_dirty(jp, true);
        } else if (node_is(n, "img")) js_load_image(jp, n);
    }
}

/* scripts in markup set through innerHTML never run (as in browsers) */
static void mark_scripts_ran(struct node *n)
{
    if (n->type != N_ELEM) return;
    if (node_is(n, "script")) n->flags |= NF_SCRIPT_RAN;
    for (struct node *c = n->first; c; c = c->next) mark_scripts_ran(c);
}

static void detach(struct node *n)
{
    struct node *p = n->parent;
    if (!p) return;
    dom_remove(n);
    reindex(p);
}

/* insert n into parent before ref (NULL = at the end) */
static int insert_node(struct js_page *jp, struct node *parent, struct node *n, struct node *ref)
{
    if (!parent || !n || n == parent || is_ancestor(n, parent)) return -1;
    if (ref && ref->parent != parent) return -1;
    if (n->type == N_DOC) return -1;
    if (n->flags & NF_FRAGMENT) {
        struct node *c = n->first;
        while (c) { struct node *nx = c->next; insert_node(jp, parent, c, ref); c = nx; }
        return 0;
    }
    if (n == ref) return 0;
    detach(n);
    n->parent = parent;
    if (ref) {
        n->next = ref;
        n->prev = ref->prev;
        if (ref->prev) ref->prev->next = n; else parent->first = n;
        ref->prev = n;
    } else {
        n->prev = parent->last;
        n->next = NULL;
        if (parent->last) parent->last->next = n; else parent->first = n;
        parent->last = n;
    }
    reindex(parent);
    if (n->type == N_ELEM) dom_index_siblings(n);
    js_mark_dirty(jp, true);
    if (connected(parent)) inserted(jp, n);
    return 0;
}

static void remove_children(struct js_page *jp, struct node *n)
{
    while (n->first) dom_remove(n->first);
    js_mark_dirty(jp, true);
}

static struct node *new_text(struct dom *d, const char *s, size_t len)
{
    struct node *t = dom_new_text(d, "");
    t->text = ar_strndup(&d->ar, s, len);
    t->tlen = (uint32_t)len;
    return t;
}

/* ------------------------------------------------------------ serialisation */

static bool void_tag(const char *t)
{
    static const char *const v[] = { "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
                                     "source", "track", "wbr", NULL };
    for (int i = 0; v[i]; i++) if (!strcmp(t, v[i])) return true;
    return false;
}

static void esc(struct buf *b, const char *s, size_t n, bool attr)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '&') buf_adds(b, "&amp;");
        else if (c == '<' && !attr) buf_adds(b, "&lt;");
        else if (c == '>' && !attr) buf_adds(b, "&gt;");
        else if (c == '"' && attr) buf_adds(b, "&quot;");
        else buf_addc(b, c);
    }
}

static void serialize(struct buf *b, const struct node *n, bool self)
{
    if (n->type == N_TEXT) {
        if (n->flags & NF_COMMENT) { buf_adds(b, "<!--"); buf_adds(b, n->text ? n->text : ""); buf_adds(b, "-->"); return; }
        const struct node *p = n->parent;
        bool raw = p && (node_is(p, "script") || node_is(p, "style"));
        if (raw) buf_add(b, n->text, n->tlen); else esc(b, n->text, n->tlen, false);
        return;
    }
    if (n->type == N_ELEM && self && !(n->flags & NF_FRAGMENT)) {
        buf_printf(b, "<%s", n->tag);
        for (int i = 0; i < n->nattrs; i++) {
            buf_printf(b, " %s=\"", n->attrs[i].name);
            esc(b, n->attrs[i].value, strlen(n->attrs[i].value), true);
            buf_addc(b, '"');
        }
        buf_addc(b, '>');
        if (void_tag(n->tag)) return;
        if (node_is(n, "script") && n->tlen && !n->first) buf_add(b, n->text, n->tlen);
    }
    for (const struct node *c = n->first; c; c = c->next) serialize(b, c, true);
    if (n->type == N_ELEM && self && !(n->flags & NF_FRAGMENT)) buf_printf(b, "</%s>", n->tag);
}

static void text_of(const struct node *n, struct buf *b)
{
    if (n->type == N_TEXT) { if (!(n->flags & NF_COMMENT)) buf_add(b, n->text, n->tlen); return; }
    if (node_is(n, "script") && n->tlen && !n->first) { buf_add(b, n->text, n->tlen); return; }
    for (const struct node *c = n->first; c; c = c->next) text_of(c, b);
}

/* ------------------------------------------------------------ getters */

enum {
    G_NODETYPE, G_NODENAME, G_TAGNAME, G_LOCALNAME, G_PARENT, G_PARENTEL, G_FIRST, G_LAST, G_NEXT, G_PREV,
    G_CHILDNODES, G_CHILDREN, G_FIRSTEL, G_LASTEL, G_NEXTEL, G_PREVEL, G_CHILDCOUNT, G_CONNECTED, G_OWNERDOC,
    G_DOCEL, G_HEAD, G_BODY,
};

static JSValue g_node(JSContext *ctx, JSValueConst this_val, int magic)
{
    THIS_NODE();
    struct node *r = NULL;
    switch (magic) {
    case G_NODETYPE:
        return JS_NewInt32(ctx, n->type == N_DOC ? 9 : n->type == N_TEXT ? ((n->flags & NF_COMMENT) ? 8 : 3)
                                : (n->flags & NF_FRAGMENT) ? 11 : 1);
    case G_NODENAME: case G_TAGNAME: case G_LOCALNAME: {
        if (n->type == N_DOC) return magic == G_NODENAME ? JS_NewString(ctx, "#document") : JS_NULL;
        if (n->type == N_TEXT) return magic == G_NODENAME ? JS_NewString(ctx, (n->flags & NF_COMMENT) ? "#comment" : "#text") : JS_NULL;
        if (n->flags & NF_FRAGMENT) return magic == G_NODENAME ? JS_NewString(ctx, "#document-fragment") : JS_NULL;
        if (magic == G_LOCALNAME) return JS_NewString(ctx, n->tag);
        char t[64];
        size_t i = 0;
        for (; n->tag[i] && i < sizeof(t) - 1; i++) t[i] = (char)toupper((unsigned char)n->tag[i]);
        t[i] = 0;
        return JS_NewString(ctx, t);
    }
    case G_PARENT: r = n->parent; break;
    case G_PARENTEL: r = n->parent && n->parent->type == N_ELEM ? n->parent : NULL; break;
    case G_FIRST: r = n->first; break;
    case G_LAST: r = n->last; break;
    case G_NEXT: r = n->next; break;
    case G_PREV: r = n->prev; break;
    case G_CHILDNODES: case G_CHILDREN: {
        JSValue a = JS_NewArray(ctx);
        uint32_t i = 0;
        for (struct node *c = n->first; c; c = c->next)
            if (magic == G_CHILDNODES || c->type == N_ELEM) JS_SetPropertyUint32(ctx, a, i++, js_wrap(jp, c));
        return a;
    }
    case G_FIRSTEL: for (r = n->first; r && r->type != N_ELEM; r = r->next) {} break;
    case G_LASTEL: for (r = n->last; r && r->type != N_ELEM; r = r->prev) {} break;
    case G_NEXTEL: for (r = n->next; r && r->type != N_ELEM; r = r->next) {} break;
    case G_PREVEL: for (r = n->prev; r && r->type != N_ELEM; r = r->prev) {} break;
    case G_CHILDCOUNT: { int k = 0; for (struct node *c = n->first; c; c = c->next) if (c->type == N_ELEM) k++; return JS_NewInt32(ctx, k); }
    case G_CONNECTED: return JS_NewBool(ctx, connected(n));
    case G_OWNERDOC: r = n->type == N_DOC ? NULL : d->doc; break;
    case G_DOCEL: r = d->html; break;
    case G_HEAD: r = d->head; break;
    case G_BODY: r = d->body; break;
    }
    return js_wrap(jp, r);
}

/* textContent, nodeValue / data, innerHTML, outerHTML, id, className */
enum { S_TEXT, S_VALUE, S_INNERHTML, S_OUTERHTML, S_ID, S_CLASS };

static JSValue g_str(JSContext *ctx, JSValueConst this_val, int magic)
{
    THIS_NODE();
    struct buf b = { 0 };
    switch (magic) {
    case S_TEXT:
        if (n->type == N_DOC) return JS_NULL;
        if (n->type == N_TEXT) return JS_NewStringLen(ctx, (n->flags & NF_COMMENT) ? (n->text ? n->text : "") : n->text,
                                                       (n->flags & NF_COMMENT) ? strlen(n->text ? n->text : "") : n->tlen);
        text_of(n, &b);
        break;
    case S_VALUE:
        if (n->type != N_TEXT) return JS_NULL;
        if (n->flags & NF_COMMENT) return JS_NewString(ctx, n->text ? n->text : "");
        return JS_NewStringLen(ctx, n->text ? n->text : "", n->tlen);
    case S_INNERHTML: serialize(&b, n, false); break;
    case S_OUTERHTML: serialize(&b, n, true); break;
    case S_ID: { const char *v = node_attr(n, "id"); return JS_NewString(ctx, v ? v : ""); }
    case S_CLASS: { const char *v = node_attr(n, "class"); return JS_NewString(ctx, v ? v : ""); }
    }
    JSValue r = JS_NewStringLen(ctx, b.p ? b.p : "", b.len);
    buf_free(&b);
    return r;
}

static JSValue s_str(JSContext *ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    THIS_NODE();
    size_t len = 0;
    char *s = JS_IsNull(val) ? strdup("") : arg_str(ctx, val, &len);
    if (!s) return JS_EXCEPTION;
    switch (magic) {
    case S_TEXT: case S_VALUE:
        if (n->type == N_TEXT) {
            n->text = ar_strndup(&d->ar, s, len);
            n->tlen = (n->flags & NF_COMMENT) ? 0 : (uint32_t)len;
        } else if (n->type == N_ELEM && magic == S_TEXT) {
            remove_children(jp, n);
            if (node_is(n, "script") || node_is(n, "style")) { n->text = ar_strndup(&d->ar, s, len); n->tlen = (uint32_t)len; }
            if (len) dom_append(n, new_text(d, s, len));
            if (node_is(n, "style") && connected(n)) page_add_style_text(jp->p, s, len);
            if (n->form >= 0 && n->form < jp->p->nforms && node_is(n, "textarea")) {
                free(jp->p->forms[n->form].value);
                jp->p->forms[n->form].value = strdup(s);
            }
        }
        js_mark_dirty(jp, true);
        break;
    case S_INNERHTML:
        if (n->type == N_ELEM) {
            remove_children(jp, n);
            struct node *last = n->last;
            html_parse_fragment(d, n, s, len);
            for (struct node *c = last ? last->next : n->first; c; c = c->next) {
                mark_scripts_ran(c);
                if (connected(n)) inserted(jp, c);
            }
            js_mark_dirty(jp, true);
        }
        break;
    case S_OUTERHTML:
        if (n->type == N_ELEM && n->parent) {
            struct node *tmp = dom_new_elem(d, "div");
            html_parse_fragment(d, tmp, s, len);
            struct node *par = n->parent, *ref = n->next;
            detach(n);
            while (tmp->first) { struct node *c = tmp->first; mark_scripts_ran(c); insert_node(jp, par, c, ref); }
        }
        break;
    case S_ID: node_set_attr(d, n, "id", s); js_mark_dirty(jp, true); break;
    case S_CLASS: {
        node_set_attr(d, n, "class", s);
        /* refresh the class atoms the selector matcher uses */
        int cnt = 0;
        for (const char *q = s; *q;) { while (isspace((unsigned char)*q)) q++; if (!*q) break; cnt++; while (*q && !isspace((unsigned char)*q)) q++; }
        n->cls = cnt ? ar_alloc(&d->ar, sizeof(*n->cls) * (size_t)cnt) : NULL;
        n->ncls = 0;
        for (const char *q = s; *q;) {
            while (isspace((unsigned char)*q)) q++;
            if (!*q) break;
            const char *e = q;
            while (*e && !isspace((unsigned char)*e)) e++;
            n->cls[n->ncls++] = atom(&d->atoms, q, (size_t)(e - q));
            q = e;
        }
        js_mark_dirty(jp, true);
        break;
    }
    }
    free(s);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ attributes */

static JSValue m_get_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 1 || n->type != N_ELEM) return JS_NULL;
    char *name = arg_str(ctx, argv[0], NULL);
    if (!name) return JS_EXCEPTION;
    for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
    const char *v = node_attr(n, name);
    free(name);
    return v ? JS_NewString(ctx, v) : JS_NULL;
}

static void attr_changed(struct js_page *jp, struct node *n, const char *name, const char *v)
{
    struct dom *d = jp->p->dom;
    if (!strcmp(name, "class")) {
        JSValue w = js_wrap(jp, n);
        JSValue s = JS_NewString(jp->ctx, v ? v : "");
        s_str(jp->ctx, w, s, S_CLASS);
        JS_FreeValue(jp->ctx, s);
        JS_FreeValue(jp->ctx, w);
    } else if (!strcmp(name, "id")) {
        n->id = v ? atom(&d->atoms, v, strlen(v)) : NULL;
    } else if (!strcmp(name, "src") && node_is(n, "img") && v) {        /* loads even when not in the page */
        queue_pending(jp, n);
    } else if (!strcmp(name, "src") && node_is(n, "script") && v && connected(n) && !(n->flags & NF_SCRIPT_RAN)) {
        queue_pending(jp, n);
    } else if ((!strcmp(name, "value") || !strcmp(name, "checked")) && n->form >= 0 && n->form < jp->p->nforms) {
        struct form_ctl *f = &jp->p->forms[n->form];
        if (!strcmp(name, "checked")) f->checked = v != NULL;
    }
    js_mark_dirty(jp, true);
}

static JSValue m_set_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 2 || n->type != N_ELEM) return JS_UNDEFINED;
    char *name = arg_str(ctx, argv[0], NULL);
    char *val = arg_str(ctx, argv[1], NULL);
    if (!name || !val) { free(name); free(val); return JS_EXCEPTION; }
    for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
    if (!strcmp(name, "class") || !strcmp(name, "id")) {
        JSValue s = JS_NewString(ctx, val);
        s_str(ctx, this_val, s, !strcmp(name, "class") ? S_CLASS : S_ID);
        JS_FreeValue(ctx, s);
    } else {
        node_set_attr(d, n, name, val);
        attr_changed(jp, n, name, val);
    }
    free(name);
    free(val);
    return JS_UNDEFINED;
}

static JSValue m_remove_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 1 || n->type != N_ELEM) return JS_UNDEFINED;
    char *name = arg_str(ctx, argv[0], NULL);
    if (!name) return JS_EXCEPTION;
    for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
    for (int i = 0; i < n->nattrs; i++) {
        if (strcmp(n->attrs[i].name, name)) continue;
        memmove(&n->attrs[i], &n->attrs[i + 1], sizeof(n->attrs[0]) * (size_t)(n->nattrs - i - 1));
        n->nattrs--;
        if (!strcmp(name, "class")) { n->cls = NULL; n->ncls = 0; }
        if (!strcmp(name, "id")) n->id = NULL;
        attr_changed(jp, n, name, NULL);
        break;
    }
    free(name);
    return JS_UNDEFINED;
}

static JSValue m_has_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 1 || n->type != N_ELEM) return JS_FALSE;
    char *name = arg_str(ctx, argv[0], NULL);
    if (!name) return JS_EXCEPTION;
    for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
    bool r = node_attr(n, name) != NULL;
    free(name);
    return JS_NewBool(ctx, r);
}

static JSValue m_attr_names(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; n->type == N_ELEM && i < n->nattrs; i++) JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewString(ctx, n->attrs[i].name));
    return a;
}

/* ------------------------------------------------------------ tree methods */

static JSValue m_append(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *c = argc ? js_node(jp, argv[0]) : NULL;
    if (!c) return JS_ThrowTypeError(ctx, "appendChild: argument is not a Node");
    if (insert_node(jp, n, c, NULL) < 0) return JS_ThrowTypeError(ctx, "HierarchyRequestError");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue m_insert_before(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *c = argc ? js_node(jp, argv[0]) : NULL;
    struct node *ref = argc > 1 ? js_node(jp, argv[1]) : NULL;
    if (!c) return JS_ThrowTypeError(ctx, "insertBefore: argument is not a Node");
    if (ref && ref->parent != n) return JS_ThrowTypeError(ctx, "NotFoundError");
    if (insert_node(jp, n, c, ref) < 0) return JS_ThrowTypeError(ctx, "HierarchyRequestError");
    return JS_DupValue(ctx, argv[0]);
}

static JSValue m_remove_child(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *c = argc ? js_node(jp, argv[0]) : NULL;
    if (!c || c->parent != n) return JS_ThrowTypeError(ctx, "NotFoundError: not a child");
    detach(c);
    js_mark_dirty(jp, true);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue m_replace_child(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *nw = argc ? js_node(jp, argv[0]) : NULL;
    struct node *old = argc > 1 ? js_node(jp, argv[1]) : NULL;
    if (!nw || !old || old->parent != n) return JS_ThrowTypeError(ctx, "NotFoundError");
    struct node *ref = old->next;
    if (ref == nw) ref = nw->next;
    detach(old);
    insert_node(jp, n, nw, ref);
    return JS_DupValue(ctx, argv[1]);
}

static JSValue m_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    if (n->parent) { detach(n); js_mark_dirty(jp, true); }
    return JS_UNDEFINED;
}

static struct node *clone(struct dom *d, const struct node *n, bool deep)
{
    struct node *c;
    if (n->type == N_TEXT) {
        c = new_text(d, n->text ? n->text : "", n->tlen);
        c->flags = n->flags & NF_COMMENT;
        if (n->flags & NF_COMMENT) c->text = ar_strdup(&d->ar, n->text ? n->text : "");
        return c;
    }
    if (n->type == N_DOC) return NULL;
    c = dom_new_elem(d, n->tag);
    c->flags = n->flags & (NF_FRAGMENT | NF_SCRIPT_RAN);
    for (int i = 0; i < n->nattrs; i++) node_set_attr(d, c, n->attrs[i].name, n->attrs[i].value);
    if (n->ncls) { c->cls = n->cls; c->ncls = n->ncls; }
    if (n->text && node_is(n, "script")) { c->text = n->text; c->tlen = n->tlen; }
    if (deep) for (const struct node *k = n->first; k; k = k->next) { struct node *kc = clone(d, k, true); if (kc) dom_append(c, kc); }
    dom_index_siblings(c);
    return c;
}

static JSValue m_clone(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *c = clone(d, n, argc > 0 && JS_ToBool(ctx, argv[0]));
    return js_wrap(jp, c);
}

static JSValue m_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct node *c = argc ? js_node(jp, argv[0]) : NULL;
    return JS_NewBool(ctx, c && is_ancestor(n, c));
}

static JSValue m_has_children(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    return JS_NewBool(ctx, n->first != NULL);
}

/* ------------------------------------------------------------ queries */

static void walk_match(struct js_page *jp, struct node *root, struct css_selector_list *sl, const char *tag,
                       const char *const *cls, int ncls, JSValue arr, uint32_t *count, bool first_only)
{
    for (struct node *c = root->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        bool m;
        if (sl) m = css_selector_match(sl, c);
        else if (tag) m = !strcmp(tag, "*") || !strcmp(c->tag, tag);
        else {
            m = ncls > 0;
            for (int i = 0; i < ncls && m; i++) {
                bool f = false;
                for (int k = 0; k < c->ncls; k++) if (c->cls[k] == cls[i]) f = true;
                if (!f) m = false;
            }
        }
        if (m) {
            JS_SetPropertyUint32(jp->ctx, arr, (*count)++, js_wrap(jp, c));
            if (first_only) return;
        }
        walk_match(jp, c, sl, tag, cls, ncls, arr, count, first_only);
        if (first_only && *count) return;
    }
}

static JSValue m_query(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int all)
{
    THIS_NODE();
    if (argc < 1) return JS_ThrowTypeError(ctx, "selector required");
    char *sel = arg_str(ctx, argv[0], NULL);
    if (!sel) return JS_EXCEPTION;
    struct css_selector_list *sl = css_selector_parse(d, sel);
    if (!sl) {
        JSValue e = JS_ThrowSyntaxError(ctx, "'%s' is not a valid selector", sel);
        free(sel);
        return e;
    }
    free(sel);
    JSValue arr = JS_NewArray(ctx);
    uint32_t cnt = 0;
    walk_match(jp, n, sl, NULL, NULL, 0, arr, &cnt, !all);
    css_selector_free(sl);
    if (all) return arr;
    JSValue r = cnt ? JS_GetPropertyUint32(ctx, arr, 0) : JS_NULL;
    JS_FreeValue(ctx, arr);
    return r;
}

static JSValue m_by_tag(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    char *t = argc ? arg_str(ctx, argv[0], NULL) : NULL;
    if (!t) return JS_EXCEPTION;
    for (char *q = t; *q; q++) *q = (char)tolower((unsigned char)*q);
    JSValue arr = JS_NewArray(ctx);
    uint32_t cnt = 0;
    walk_match(jp, n, NULL, t, NULL, 0, arr, &cnt, false);
    free(t);
    return arr;
}

static JSValue m_by_class(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    char *t = argc ? arg_str(ctx, argv[0], NULL) : NULL;
    if (!t) return JS_EXCEPTION;
    const char *cls[16];
    int nc = 0;
    for (const char *q = t; *q && nc < 16;) {
        while (isspace((unsigned char)*q)) q++;
        if (!*q) break;
        const char *e = q;
        while (*e && !isspace((unsigned char)*e)) e++;
        cls[nc++] = atom(&d->atoms, q, (size_t)(e - q));
        q = e;
    }
    JSValue arr = JS_NewArray(ctx);
    uint32_t cnt = 0;
    if (nc) walk_match(jp, n, NULL, NULL, cls, nc, arr, &cnt, false);
    free(t);
    return arr;
}

static struct node *find_id(struct node *n, const char *id)
{
    for (struct node *c = n->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        if (c->id == id) return c;
        struct node *r = find_id(c, id);
        if (r) return r;
    }
    return NULL;
}

static JSValue m_by_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    char *t = argc ? arg_str(ctx, argv[0], NULL) : NULL;
    if (!t) return JS_EXCEPTION;
    const char *a = atom_find(&d->atoms, t, strlen(t));
    free(t);
    return a ? js_wrap(jp, find_id(n, a)) : JS_NULL;
}

static JSValue m_matches(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int closest)
{
    THIS_NODE();
    char *sel = argc ? arg_str(ctx, argv[0], NULL) : NULL;
    if (!sel) return JS_EXCEPTION;
    struct css_selector_list *sl = css_selector_parse(d, sel);
    free(sel);
    if (!sl) return JS_ThrowSyntaxError(ctx, "not a valid selector");
    JSValue r;
    if (closest) {
        struct node *m = n;
        while (m && !(m->type == N_ELEM && css_selector_match(sl, m))) m = m->parent;
        r = js_wrap(jp, m && m->type == N_ELEM ? m : NULL);
    } else r = JS_NewBool(ctx, css_selector_match(sl, n));
    css_selector_free(sl);
    return r;
}

static JSValue m_insert_adjacent_html(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 2 || n->type != N_ELEM) return JS_UNDEFINED;
    char *pos = arg_str(ctx, argv[0], NULL);
    size_t len;
    char *html = arg_str(ctx, argv[1], &len);
    if (!pos || !html) { free(pos); free(html); return JS_EXCEPTION; }
    struct node *tmp = dom_new_elem(d, "div");
    html_parse_fragment(d, tmp, html, len);
    struct node *parent = n, *ref = NULL;
    if (ci_eq(pos, "beforebegin")) { parent = n->parent; ref = n; }
    else if (ci_eq(pos, "afterbegin")) ref = n->first;
    else if (ci_eq(pos, "afterend")) { parent = n->parent; ref = n->next; }
    if (parent)
        while (tmp->first) { struct node *c = tmp->first; mark_scripts_ran(c); insert_node(jp, parent, c, ref); }
    free(pos);
    free(html);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ document */

static JSValue m_create_element(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    char *t = argc ? arg_str(ctx, argv[argc > 1 ? 1 : 0], NULL) : NULL;     /* createElementNS(ns, name) */
    if (!t) return JS_EXCEPTION;
    char *colon = strchr(t, ':');
    const char *name = colon ? colon + 1 : t;
    struct node *e = dom_new_elem(d, name);
    free(t);
    return js_wrap(jp, e);
}

static JSValue m_create_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int comment)
{
    THIS_NODE();
    size_t len = 0;
    char *t = argc ? arg_str(ctx, argv[0], &len) : strdup("");
    if (!t) return JS_EXCEPTION;
    struct node *e = new_text(d, t, len);
    if (comment) { e->flags |= NF_COMMENT; e->tlen = 0; }
    free(t);
    return js_wrap(jp, e);
}

static JSValue m_create_fragment(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    struct node *e = dom_new_elem(d, "#document-fragment");
    e->flags |= NF_FRAGMENT;
    return js_wrap(jp, e);
}

static JSValue m_doc_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    for (int i = 0; i < argc; i++) {
        size_t len;
        const char *s = JS_ToCStringLen(ctx, &len, argv[i]);
        if (!s) return JS_EXCEPTION;
        buf_add(&jp->doc_write, s, len);
        JS_FreeCString(ctx, s);
    }
    if (!jp->current_script) js_flush_doc_write(jp);    /* after loading: append (no document reset) */
    return JS_UNDEFINED;
}

void js_flush_doc_write(struct js_page *jp)
{
    if (!jp->doc_write.len) return;
    struct dom *d = jp->p->dom;
    struct node *tmp = dom_new_elem(d, "div");
    html_parse_fragment(d, tmp, jp->doc_write.p, jp->doc_write.len);
    jp->doc_write.len = 0;
    struct node *anchor = jp->current_script;
    struct node *parent = anchor && anchor->parent ? anchor->parent : d->body;
    struct node *ref = anchor && anchor->parent ? anchor->next : NULL;
    while (tmp->first) insert_node(jp, parent, tmp->first, ref);
}

static JSValue m_current_script(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv; (void)this_val;
    struct js_page *jp = JP(ctx);
    return js_wrap(jp, jp->current_script);
}

/* ------------------------------------------------------------ geometry, style, forms */

static JSValue m_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    int x, y, w, h;
    if (!jp->p->lay || !layout_node_rect(jp->p->lay, n, &x, &y, &w, &h)) return JS_NULL;
    float z = jp->p->zoom > 0 ? jp->p->zoom : 1;
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewFloat64(ctx, x / z));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewFloat64(ctx, y / z));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewFloat64(ctx, w / z));
    JS_SetPropertyUint32(ctx, a, 3, JS_NewFloat64(ctx, h / z));
    return a;
}

static const char *display_name(int v)
{
    static const char *const n[] = { "none", "inline", "block", "inline-block", "list-item", "table", "inline-table",
                                     "table-row-group", "table-row", "table-cell", "table-caption", "table-column",
                                     "flex", "inline-flex", "grid", "contents" };
    return v >= 0 && v < (int)(sizeof(n) / sizeof(n[0])) ? n[v] : "block";
}

static JSValue m_computed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    if (argc < 1 || n->type != N_ELEM) return JS_NewString(ctx, "");
    char *prop = arg_str(ctx, argv[0], NULL);
    if (!prop) return JS_EXCEPTION;
    const struct style *st = n->st;
    char out[96] = "";
    bool hidden_by_parent = false;
    for (const struct node *a = n; a; a = a->parent) if (a->st && a->st->display == D_NONE) hidden_by_parent = true;
    if (!st) {
        if (!strcmp(prop, "display")) snprintf(out, sizeof(out), "%s", node_attr(n, "hidden") ? "none" : "block");
    } else if (!strcmp(prop, "display")) snprintf(out, sizeof(out), "%s", display_name(st->display));
    else if (!strcmp(prop, "visibility")) snprintf(out, sizeof(out), "%s", st->visibility ? "hidden" : "visible");
    else if (!strcmp(prop, "position")) {
        static const char *const pn[] = { "static", "relative", "absolute", "fixed", "sticky" };
        snprintf(out, sizeof(out), "%s", pn[st->position < 5 ? st->position : 0]);
    } else if (!strcmp(prop, "color")) snprintf(out, sizeof(out), "rgb(%d, %d, %d)", st->color, st->color, st->color);
    else if (!strcmp(prop, "background-color")) {
        if (st->bg_alpha == 0) snprintf(out, sizeof(out), "rgba(0, 0, 0, 0)");
        else snprintf(out, sizeof(out), "rgb(%d, %d, %d)", st->bg, st->bg, st->bg);
    } else if (!strcmp(prop, "font-size")) snprintf(out, sizeof(out), "%gpx", (double)st->font_size);
    else if (!strcmp(prop, "font-weight")) snprintf(out, sizeof(out), "%d", st->weight);
    else if (!strcmp(prop, "font-style")) snprintf(out, sizeof(out), "%s", st->italic ? "italic" : "normal");
    else if (!strcmp(prop, "opacity")) snprintf(out, sizeof(out), "%g", (double)st->opacity);
    else if (!strcmp(prop, "font-family")) snprintf(out, sizeof(out), "%s", st->family == FF_SERIF ? "serif" : st->family == FF_MONO ? "monospace" : "sans-serif");
    else if (!strcmp(prop, "text-align")) {
        static const char *const an[] = { "left", "right", "center", "justify" };
        snprintf(out, sizeof(out), "%s", an[st->align < 4 ? st->align : 0]);
    } else if (!strcmp(prop, "overflow")) snprintf(out, sizeof(out), "%s", st->overflow_hidden ? "hidden" : "visible");
    else if (!strcmp(prop, "box-sizing")) snprintf(out, sizeof(out), "%s", st->border_box ? "border-box" : "content-box");
    else if (!strcmp(prop, "z-index")) snprintf(out, sizeof(out), "%d", st->z_index);
    else if (!strcmp(prop, "width") || !strcmp(prop, "height")) {
        int x, y, w, h;
        float z = jp->p->zoom > 0 ? jp->p->zoom : 1;
        if (!hidden_by_parent && jp->p->lay && layout_node_rect(jp->p->lay, n, &x, &y, &w, &h))
            snprintf(out, sizeof(out), "%gpx", (double)((prop[0] == 'w' ? w : h) / z));
        else snprintf(out, sizeof(out), "auto");
    } else if (!strncmp(prop, "margin-", 7) || !strncmp(prop, "padding-", 8)) {
        const struct len *l = prop[0] == 'm' ? st->margin : st->padding;
        const char *side = strchr(prop, '-') + 1;
        int i = !strcmp(side, "top") ? 0 : !strcmp(side, "right") ? 1 : !strcmp(side, "bottom") ? 2 : 3;
        snprintf(out, sizeof(out), "%gpx", (double)l[i].px);
    } else if (!strcmp(prop, "line-height")) {
        if (st->line_height < 0) snprintf(out, sizeof(out), "%gpx", (double)(-st->line_height * st->font_size));
        else snprintf(out, sizeof(out), "%gpx", (double)st->line_height);
    } else if (!strncmp(prop, "--", 2)) {
        for (const struct custom_prop *c = st->vars; c; c = c->next)
            if (!strcmp(c->name, prop)) { snprintf(out, sizeof(out), "%s", c->value); break; }
    }
    free(prop);
    return JS_NewString(ctx, out);
}

static struct form_ctl *ctl_of(struct js_page *jp, struct node *n)
{
    return n->form >= 0 && n->form < jp->p->nforms ? &jp->p->forms[n->form] : NULL;
}

/* value: inputs, textareas, selects */
static JSValue m_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct form_ctl *f = ctl_of(jp, n);
    if (argc > 0) {                                   /* set */
        size_t len;
        char *v = arg_str(ctx, argv[0], &len);
        if (!v) return JS_EXCEPTION;
        if (f && f->type != CT_SELECT) { free(f->value); f->value = strdup(v); }
        if (node_is(n, "textarea")) {
            remove_children(jp, n);
            if (len) dom_append(n, new_text(d, v, len));
        } else if (node_is(n, "select")) {
            int k = 0;
            for (struct node *o = n->first; o; o = o->next) {
                if (!node_is(o, "option")) continue;
                const char *ov = node_attr(o, "value");
                struct buf b = { 0 };
                if (!ov) { node_text(o, &b); ov = b.p ? b.p : ""; }
                bool m = !strcmp(ov, v);
                buf_free(&b);
                if (m) { if (f) f->selected = k; break; }
                k++;
            }
        } else if (!f) node_set_attr(d, n, "value", v);
        free(v);
        js_mark_dirty(jp, false);
        return JS_UNDEFINED;
    }
    if (f && f->type == CT_SELECT) {
        const char *v = NULL;
        const char *t = select_option_text(n, f->selected, &v);
        return JS_NewString(ctx, v ? v : t ? t : "");
    }
    if (node_is(n, "select")) {
        for (struct node *o = n->first; o; o = o->next)
            if (node_is(o, "option")) { const char *ov = node_attr(o, "value"); if (ov) return JS_NewString(ctx, ov); struct buf b = { 0 }; node_text(o, &b); JSValue r = JS_NewString(ctx, b.p ? b.p : ""); buf_free(&b); return r; }
        return JS_NewString(ctx, "");
    }
    if (f && f->value) return JS_NewString(ctx, f->value);
    if (node_is(n, "textarea")) { struct buf b = { 0 }; node_text(n, &b); JSValue r = JS_NewString(ctx, b.p ? b.p : ""); buf_free(&b); return r; }
    if (node_is(n, "option")) {
        const char *ov = node_attr(n, "value");
        if (ov) return JS_NewString(ctx, ov);
        struct buf b = { 0 }; node_text(n, &b); JSValue r = JS_NewString(ctx, b.p ? b.p : ""); buf_free(&b); return r;
    }
    const char *v = node_attr(n, "value");
    const char *ty = node_attr(n, "type");
    if (!v && ty && (ci_eq(ty, "checkbox") || ci_eq(ty, "radio"))) v = "on";
    return JS_NewString(ctx, v ? v : "");
}

static JSValue m_checked(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct form_ctl *f = ctl_of(jp, n);
    if (argc > 0) {
        bool on = JS_ToBool(ctx, argv[0]);
        if (f) f->checked = on;
        else if (on) node_set_attr(d, n, "checked", "");
        js_mark_dirty(jp, false);
        return JS_UNDEFINED;
    }
    return JS_NewBool(ctx, f ? f->checked : node_attr(n, "checked") != NULL);
}

static JSValue m_selected_index(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    struct form_ctl *f = ctl_of(jp, n);
    if (argc > 0) {
        int32_t i = 0;
        JS_ToInt32(ctx, &i, argv[0]);
        if (f) f->selected = i;
        js_mark_dirty(jp, false);
        return JS_UNDEFINED;
    }
    if (f) return JS_NewInt32(ctx, f->selected);
    int k = 0;
    for (struct node *o = n->first; o; o = o->next) if (node_is(o, "option")) { if (node_attr(o, "selected")) return JS_NewInt32(ctx, k); k++; }
    return JS_NewInt32(ctx, k ? 0 : -1);
}

/* the URL an <img>/<script>/<a>... attribute resolves to */
static JSValue m_resolved(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    THIS_NODE();
    char *a = argc ? arg_str(ctx, argv[0], NULL) : NULL;
    if (!a) return JS_EXCEPTION;
    const char *v = node_attr(n, a);
    free(a);
    if (!v) return JS_NewString(ctx, "");
    char out[2048];
    url_resolve(d->base, v, out, sizeof(out));
    return JS_NewString(ctx, out);
}

static JSValue m_natural(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    THIS_NODE();
    const char *src = node_attr(n, "src");
    if (!src) return JS_NULL;
    char u[2048];
    url_resolve(d->base, src, u, sizeof(u));
    for (struct web_image *im = jp->p->images; im; im = im->next) {
        if (strcmp(im->url, u)) continue;
        JSValue a = JS_NewArray(ctx);
        JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, im->nat_w));
        JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, im->nat_h));
        JS_SetPropertyUint32(ctx, a, 2, JS_NewBool(ctx, im->nat_w > 0 || im->failed));
        return a;
    }
    return JS_NULL;
}

/* ------------------------------------------------------------ the class */

static const JSCFunctionListEntry node_proto_funcs[] = {
    JS_CGETSET_MAGIC_DEF("nodeType", g_node, NULL, G_NODETYPE),
    JS_CGETSET_MAGIC_DEF("nodeName", g_node, NULL, G_NODENAME),
    JS_CGETSET_MAGIC_DEF("tagName", g_node, NULL, G_TAGNAME),
    JS_CGETSET_MAGIC_DEF("localName", g_node, NULL, G_LOCALNAME),
    JS_CGETSET_MAGIC_DEF("parentNode", g_node, NULL, G_PARENT),
    JS_CGETSET_MAGIC_DEF("parentElement", g_node, NULL, G_PARENTEL),
    JS_CGETSET_MAGIC_DEF("firstChild", g_node, NULL, G_FIRST),
    JS_CGETSET_MAGIC_DEF("lastChild", g_node, NULL, G_LAST),
    JS_CGETSET_MAGIC_DEF("nextSibling", g_node, NULL, G_NEXT),
    JS_CGETSET_MAGIC_DEF("previousSibling", g_node, NULL, G_PREV),
    JS_CGETSET_MAGIC_DEF("__childNodes", g_node, NULL, G_CHILDNODES),
    JS_CGETSET_MAGIC_DEF("__children", g_node, NULL, G_CHILDREN),
    JS_CGETSET_MAGIC_DEF("firstElementChild", g_node, NULL, G_FIRSTEL),
    JS_CGETSET_MAGIC_DEF("lastElementChild", g_node, NULL, G_LASTEL),
    JS_CGETSET_MAGIC_DEF("nextElementSibling", g_node, NULL, G_NEXTEL),
    JS_CGETSET_MAGIC_DEF("previousElementSibling", g_node, NULL, G_PREVEL),
    JS_CGETSET_MAGIC_DEF("childElementCount", g_node, NULL, G_CHILDCOUNT),
    JS_CGETSET_MAGIC_DEF("isConnected", g_node, NULL, G_CONNECTED),
    JS_CGETSET_MAGIC_DEF("ownerDocument", g_node, NULL, G_OWNERDOC),
    JS_CGETSET_MAGIC_DEF("__documentElement", g_node, NULL, G_DOCEL),
    JS_CGETSET_MAGIC_DEF("__head", g_node, NULL, G_HEAD),
    JS_CGETSET_MAGIC_DEF("__body", g_node, NULL, G_BODY),
    JS_CGETSET_MAGIC_DEF("textContent", g_str, s_str, S_TEXT),
    JS_CGETSET_MAGIC_DEF("nodeValue", g_str, s_str, S_VALUE),
    JS_CGETSET_MAGIC_DEF("data", g_str, s_str, S_VALUE),
    JS_CGETSET_MAGIC_DEF("innerHTML", g_str, s_str, S_INNERHTML),
    JS_CGETSET_MAGIC_DEF("outerHTML", g_str, s_str, S_OUTERHTML),
    JS_CGETSET_MAGIC_DEF("id", g_str, s_str, S_ID),
    JS_CGETSET_MAGIC_DEF("className", g_str, s_str, S_CLASS),
    JS_CFUNC_DEF("getAttribute", 1, m_get_attr),
    JS_CFUNC_DEF("setAttribute", 2, m_set_attr),
    JS_CFUNC_DEF("removeAttribute", 1, m_remove_attr),
    JS_CFUNC_DEF("hasAttribute", 1, m_has_attr),
    JS_CFUNC_DEF("getAttributeNames", 0, m_attr_names),
    JS_CFUNC_DEF("appendChild", 1, m_append),
    JS_CFUNC_DEF("insertBefore", 2, m_insert_before),
    JS_CFUNC_DEF("removeChild", 1, m_remove_child),
    JS_CFUNC_DEF("replaceChild", 2, m_replace_child),
    JS_CFUNC_DEF("remove", 0, m_remove),
    JS_CFUNC_DEF("cloneNode", 1, m_clone),
    JS_CFUNC_DEF("contains", 1, m_contains),
    JS_CFUNC_DEF("hasChildNodes", 0, m_has_children),
    JS_CFUNC_MAGIC_DEF("__querySelector", 1, m_query, 0),
    JS_CFUNC_MAGIC_DEF("__querySelectorAll", 1, m_query, 1),
    JS_CFUNC_DEF("__getElementsByTagName", 1, m_by_tag),
    JS_CFUNC_DEF("__getElementsByClassName", 1, m_by_class),
    JS_CFUNC_DEF("__getElementById", 1, m_by_id),
    JS_CFUNC_MAGIC_DEF("matches", 1, m_matches, 0),
    JS_CFUNC_MAGIC_DEF("closest", 1, m_matches, 1),
    JS_CFUNC_DEF("insertAdjacentHTML", 2, m_insert_adjacent_html),
    JS_CFUNC_DEF("__createElement", 2, m_create_element),
    JS_CFUNC_MAGIC_DEF("__createTextNode", 1, m_create_text, 0),
    JS_CFUNC_MAGIC_DEF("__createComment", 1, m_create_text, 1),
    JS_CFUNC_DEF("__createDocumentFragment", 0, m_create_fragment),
    JS_CFUNC_DEF("__write", 1, m_doc_write),
    JS_CFUNC_DEF("__currentScript", 0, m_current_script),
    JS_CFUNC_DEF("__rect", 0, m_rect),
    JS_CFUNC_DEF("__computed", 1, m_computed),
    JS_CFUNC_DEF("__value", 1, m_value),
    JS_CFUNC_DEF("__checked", 1, m_checked),
    JS_CFUNC_DEF("__selectedIndex", 1, m_selected_index),
    JS_CFUNC_DEF("__resolved", 1, m_resolved),
    JS_CFUNC_DEF("__natural", 0, m_natural),
};

static JSClassDef node_class_def = { "Node", .finalizer = NULL };

void js_dom_init(struct js_page *jp, JSValue gx)
{
    JSContext *ctx = jp->ctx;
    static JSClassID cid;                            /* class ids are process-wide */
    if (!cid) JS_NewClassID(&cid);
    jp->node_class = cid;
    JS_NewClass(jp->rt, jp->node_class, &node_class_def);
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, node_proto_funcs, (int)(sizeof(node_proto_funcs) / sizeof(node_proto_funcs[0])));
    JS_SetClassProto(ctx, jp->node_class, JS_DupValue(ctx, proto));
    JS_SetPropertyStr(ctx, gx, "NodeProto", proto);
    JS_SetPropertyStr(ctx, gx, "document", js_wrap(jp, jp->p->dom->doc));
}
