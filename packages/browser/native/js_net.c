/*
 * GlyphexOS web engine: networking for scripts.
 *
 *   __gx.request(method, url, headers, body, opts, cb)   fetch() / XMLHttpRequest
 *   __gx.cookie() / __gx.setCookie(line)               document.cookie
 *   __gx.wsOpen(url, protocols, cb) / wsSend / wsClose  WebSocket (RFC 6455)
 *   images inserted by scripts (and new Image().src)
 *
 * Requests are queued and run one at a time by the page's event loop
 * (js_net_pump) without holding web_lock; their callbacks run under it.
 * Sockets are polled from the same loop.
 */
#define LOG_TAG "web"
#include "js_internal.h"
#include <glyphex/gfx.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef GLYPHEX_SIM
#define LOGI(...) (fprintf(stderr, "[js] " __VA_ARGS__), fputc('\n', stderr))
#define LOGW LOGI
#else
#include <glyphex/klog.h>
#endif

#define WS_MAX_MSG (16u << 20)

/* ------------------------------------------------------------ requests */

static void req_free(JSContext *ctx, struct js_req *r)
{
    free(r->url); free(r->method); free(r->headers); free(r->content_type); free(r->body);
    JS_FreeValue(ctx, r->cb);
    free(r);
}

static bool opt_bool(JSContext *ctx, JSValueConst o, const char *k)
{
    if (!JS_IsObject(o)) return false;
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    bool b = JS_ToBool(ctx, v) > 0;
    JS_FreeValue(ctx, v);
    return b;
}

static char *opt_str(JSContext *ctx, JSValueConst o, const char *k)
{
    if (!JS_IsObject(o)) return NULL;
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    char *r = NULL;
    if (JS_IsString(v)) { const char *s = JS_ToCString(ctx, v); if (s) { r = strdup(s); JS_FreeCString(ctx, s); } }
    JS_FreeValue(ctx, v);
    return r;
}

/* run a request now; fills status, final url, headers, body */
static void perform(struct js_page *jp, struct js_req *r, struct http_resp *rs, int *rc)
{
    struct web_page *p = jp->p;
    char host[256];
    url_host(p->url, host, sizeof(host));
    memset(rs, 0, sizeof(*rs));
    if (p->opt.adblock && adblock_url_blocked(r->url, host)) {
        p->blocked++;
        snprintf(rs->error, sizeof(rs->error), "blocked by the ad blocker");
        *rc = -1;
        return;
    }
    struct http_req rq = { .url = r->url, .method = r->method, .body = r->body, .body_len = r->body_len,
                           .content_type = r->content_type, .referer = p->url, .top_host = host, .cancel = &p->cancel,
                           .max_bytes = 32u << 20, .headers = r->headers, .script = !r->image,
                           .accept = r->image ? "image/avif,image/webp,image/png,image/jpeg,image/*;q=0.8,*/*;q=0.5" : "*/*",
                           .no_redirect = r->no_redirect, .no_cookies = r->no_cookies };
    if (r->headers && ci_str(r->headers, "accept:")) rq.accept = "*/*";
    uint32_t t0_ = js_now();
    *rc = http_fetch(&rq, rs);
    if (js_now() - t0_ > 5000) LOGI("slow request (%lu ms): %s %s -> %d", (unsigned long)(js_now() - t0_), r->method, r->url, *rc == 0 ? rs->status : -1);
    if (*rc == 0) p->bytes += rs->len;
}

static JSValue result_args(JSContext *ctx, struct http_resp *rs, int rc, JSValue *args)
{
    args[0] = JS_NewInt32(ctx, rc == 0 ? rs->status : 0);
    args[1] = JS_NewString(ctx, rs->url[0] ? rs->url : "");
    args[2] = JS_NewString(ctx, rs->headers ? rs->headers : "");
    args[3] = rc == 0 ? JS_NewArrayBufferCopy(ctx, (const uint8_t *)(rs->body ? rs->body : ""), rs->len) : JS_NULL;
    args[4] = rc == 0 ? JS_NULL : JS_NewString(ctx, rs->error[0] ? rs->error : "network error");
    return JS_UNDEFINED;
}

static JSValue n_request(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 6) return JS_ThrowTypeError(ctx, "request: arguments");
    struct js_req *r = calloc(1, sizeof(*r));
    if (!r) return JS_ThrowOutOfMemory(ctx);
    const char *m = JS_ToCString(ctx, argv[0]);
    const char *u = JS_ToCString(ctx, argv[1]);
    if (!m || !u) { if (m) JS_FreeCString(ctx, m); if (u) JS_FreeCString(ctx, u); free(r); return JS_EXCEPTION; }
    char abs[2048];
    url_resolve(jp->p->dom ? jp->p->dom->base : jp->p->url, u, abs, sizeof(abs));
    r->url = strdup(abs);
    r->method = strdup(m);
    for (char *q = r->method; *q; q++) *q = (char)toupper((unsigned char)*q);
    JS_FreeCString(ctx, m);
    JS_FreeCString(ctx, u);
    if (!JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        const char *h = JS_ToCString(ctx, argv[2]);
        if (h && *h) {
            /* "name: value\n" lines from the prelude -> CRLF, without forbidden headers */
            struct buf b = { 0 };
            const char *s = h;
            while (*s) {
                const char *e = strchr(s, '\n');
                size_t l = e ? (size_t)(e - s) : strlen(s);
                char line[1024];
                snprintf(line, sizeof(line), "%.*s", (int)(l < sizeof(line) - 1 ? l : sizeof(line) - 1), s);
                char *colon = strchr(line, ':');
                if (colon) {
                    *colon = 0;
                    const char *name = trim_inplace(line);
                    const char *val = trim_inplace(colon + 1);
                    static const char *const forbidden[] = { "host", "connection", "content-length", "cookie", "cookie2",
                        "referer", "user-agent", "accept-encoding", "origin", "keep-alive", "te", "trailer",
                        "transfer-encoding", "upgrade", "dnt", NULL };
                    bool bad = !strncasecmp(name, "sec-", 4) || !strncasecmp(name, "proxy-", 6);
                    for (int i = 0; forbidden[i] && !bad; i++) if (ci_eq(name, forbidden[i])) bad = true;
                    if (ci_eq(name, "content-type")) { free(r->content_type); r->content_type = strdup(val); bad = true; }
                    if (!bad && *name) buf_printf(&b, "%s: %s\r\n", name, val);
                }
                s = e ? e + 1 : s + l;
            }
            r->headers = b.p;
        }
        if (h) JS_FreeCString(ctx, h);
    }
    if (!JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        size_t n;
        bool mf;
        uint8_t *b = js_bytes_of(ctx, argv[3], &n, &mf);
        if (b) {
            r->body = malloc(n + 1);
            if (r->body) { memcpy(r->body, b, n); r->body[n] = 0; r->body_len = n; }
            if (mf) free(b);
        }
    }
    r->no_redirect = opt_bool(ctx, argv[4], "manual");
    r->no_cookies = opt_bool(ctx, argv[4], "omit");
    r->image = opt_bool(ctx, argv[4], "image");
    r->sync = opt_bool(ctx, argv[4], "sync");
    char *ct = opt_str(ctx, argv[4], "contentType");
    if (ct && !r->content_type) r->content_type = ct; else free(ct);
    if (r->sync) {                                       /* synchronous XHR: block this turn */
        struct http_resp rs;
        int rc;
        web_unlock();
        perform(jp, r, &rs, &rc);
        web_lock();
        JSValue args[5];
        result_args(ctx, &rs, rc, args);
        JSValue arr = JS_NewArray(ctx);
        for (int i = 0; i < 5; i++) JS_SetPropertyUint32(ctx, arr, (uint32_t)i, args[i]);
        http_resp_free(&rs);
        req_free(ctx, r);
        return arr;
    }
    r->cb = JS_DupValue(ctx, argv[5]);
    r->id = ++jp->next_req;
    struct js_req **pp = &jp->reqs;
    while (*pp) pp = &(*pp)->next;
    *pp = r;
    return JS_NewInt32(ctx, r->id);
}

static JSValue n_abort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    int32_t id = 0;
    if (argc < 1 || JS_ToInt32(ctx, &id, argv[0])) return JS_UNDEFINED;
    for (struct js_req **pp = &jp->reqs; *pp; pp = &(*pp)->next)
        if ((*pp)->id == id) { struct js_req *r = *pp; *pp = r->next; req_free(ctx, r); break; }
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ cookies */

static JSValue n_cookie(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    char *c = cookies_for_script(js_of(ctx)->p->url);
    JSValue r = JS_NewString(ctx, c ? c : "");
    free(c);
    return r;
}

static JSValue n_set_cookie(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_UNDEFINED;
    const char *s = JS_ToCString(ctx, argv[0]);
    if (!s) return JS_EXCEPTION;
    cookie_set_from_script(js_of(ctx)->p->url, s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ images */

int js_load_image(struct js_page *jp, struct node *img)
{
    JSContext *ctx = jp->ctx;
    const char *src = node_attr(img, "src");
    if (!src || !*src) return -1;
    char u[2048];
    url_resolve(jp->p->dom->base, src, u, sizeof(u));
    struct js_req *r = calloc(1, sizeof(*r));
    if (!r) return -1;
    r->url = strdup(u);
    r->method = strdup("GET");
    r->image = true;
    r->cb = js_wrap(jp, img);                        /* a node: an image load, not a JS callback */
    r->id = ++jp->next_req;
    struct js_req **pp = &jp->reqs;
    while (*pp) pp = &(*pp)->next;
    *pp = r;
    (void)ctx;
    return 0;
}

static void image_done(struct js_page *jp, struct js_req *r, struct http_resp *rs, int rc)
{
    struct node *n = js_node(jp, r->cb);
    struct gfx_image *img = NULL;
    if (rc == 0 && rs->status < 400 && rs->len) {
        char err[64];
        web_unlock();
        img = gfx_image_decode(rs->body, rs->len, err, sizeof(err));
        web_lock();
    }
    struct web_image *im = page_image(jp->p, r->url);
    if (im && !im->img) {
        if (img) {
            im->nat_w = img->w;
            im->nat_h = img->h;
            int maxw = jp->p->width;
            if (img->w > maxw * 3 / 2) {
                struct gfx_image *s = gfx_image_fit(img, maxw, img->h * maxw / img->w + 1);
                if (s) { gfx_image_free(img); img = s; }
            }
            im->img = img;
            img = NULL;
        } else im->failed = true;
        im->requested = true;
    }
    if (img) gfx_image_free(img);
    js_mark_dirty(jp, false);
    if (n) {
        JSValue res = js_call_dispatch(jp, r->cb, im && !im->failed ? "load" : "error", JS_UNDEFINED);
        JS_FreeValue(jp->ctx, res);
    }
}

/* ------------------------------------------------------------ WebSocket */

static const char b64c[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64(const uint8_t *in, size_t n, char *out)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = b64c[(v >> 18) & 63];
        out[o++] = b64c[(v >> 12) & 63];
        out[o++] = i + 1 < n ? b64c[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? b64c[v & 63] : '=';
    }
    out[o] = 0;
}

static void ws_event(struct js_page *jp, struct js_ws *w, const char *kind, JSValue data, int code, const char *reason)
{
    JSContext *ctx = jp->ctx;
    JSValue args[4] = { JS_NewString(ctx, kind), data, JS_NewInt32(ctx, code), JS_NewString(ctx, reason ? reason : "") };
    JSValue r = JS_Call(ctx, w->cb, JS_UNDEFINED, 4, args);
    if (JS_IsException(r)) js_log_exception(jp, "a WebSocket handler");
    JS_FreeValue(ctx, r);
    for (int i = 0; i < 4; i++) JS_FreeValue(ctx, args[i]);
}

static int ws_send_frame(struct js_ws *w, int op, const void *data, size_t n)
{
    if (!w->c) return -1;
    uint8_t h[14];
    size_t hl = 0;
    h[hl++] = (uint8_t)(0x80 | op);
    if (n < 126) h[hl++] = (uint8_t)(0x80 | n);
    else if (n < 65536) { h[hl++] = 0x80 | 126; h[hl++] = (uint8_t)(n >> 8); h[hl++] = (uint8_t)n; }
    else { h[hl++] = 0x80 | 127; for (int i = 7; i >= 0; i--) h[hl++] = (uint8_t)((uint64_t)n >> (8 * i)); }
    uint8_t mask[4];
    net_random(mask, 4);
    memcpy(h + hl, mask, 4);
    hl += 4;
    uint8_t *f = malloc(hl + n);
    if (!f) return -1;
    memcpy(f, h, hl);
    for (size_t i = 0; i < n; i++) f[hl + i] = ((const uint8_t *)data)[i] ^ mask[i & 3];
    int r = net_send(w->c, f, hl + n);
    free(f);
    return r;
}

static void ws_closed(struct js_page *jp, struct js_ws *w, int code, const char *reason)
{
    if (w->c) { net_close(w->c); w->c = NULL; }
    if (w->state == 3) return;
    w->state = 3;
    ws_event(jp, w, "close", JS_UNDEFINED, code, reason);
}

/* the handshake, run from the loop (blocking connect + TLS) */
static void ws_connect(struct js_page *jp, struct js_ws *w)
{
    char hu[1100];
    bool tls = !strncasecmp(w->url, "wss:", 4);
    snprintf(hu, sizeof(hu), "%s%s", tls ? "https" : "http", strchr(w->url, ':'));
    struct url u;
    char err[192] = "";
    if (url_parse(hu, &u) < 0) { ws_event(jp, w, "error", JS_UNDEFINED, 0, "bad URL"); ws_closed(jp, w, 1006, ""); return; }
    web_unlock();
    w->c = net_connect(u.host, u.port, tls, &jp->p->cancel, err, sizeof(err));
    if (!w->c) { web_lock(); LOGW("WebSocket %s: %s", w->url, err); ws_event(jp, w, "error", JS_UNDEFINED, 0, err); ws_closed(jp, w, 1006, ""); return; }
    uint8_t key[16];
    char k64[32];
    net_random(key, 16);
    b64(key, 16, k64);
    struct buf h = { 0 };
    buf_printf(&h, "GET %s HTTP/1.1\r\nHost: %s", u.path, u.host);
    if (u.port != (tls ? 443 : 80)) buf_printf(&h, ":%d", u.port);
    struct url pu;
    char origin[300] = "null";
    if (url_parse(jp->p->url, &pu) == 0) {
        if (pu.port != (strcmp(pu.scheme, "https") ? 80 : 443)) snprintf(origin, sizeof(origin), "%s://%s:%d", pu.scheme, pu.host, pu.port);
        else snprintf(origin, sizeof(origin), "%s://%s", pu.scheme, pu.host);
    }
    buf_printf(&h, "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n"
                   "Origin: %s\r\nUser-Agent: %s\r\nPragma: no-cache\r\nCache-Control: no-cache\r\n", k64, origin, g_prefs.user_agent);
    char *ck = cookies_for_request(hu);
    if (ck && *ck) buf_printf(&h, "Cookie: %s\r\n", ck);
    free(ck);
    if (w->frag.p && w->frag.len) buf_printf(&h, "Sec-WebSocket-Protocol: %.*s\r\n", (int)w->frag.len, w->frag.p);
    w->frag.len = 0;
    buf_adds(&h, "\r\n");
    int r = net_send(w->c, h.p, h.len);
    buf_free(&h);
    /* response headers */
    struct buf resp = { 0 };
    char tmp[2048];
    int status = 0;
    if (r == 0) {
        for (int tries = 0; tries < 300 && !jp->p->cancel; tries++) {
            int got = net_recv(w->c, tmp, sizeof(tmp), 100);
            if (got < 0) break;
            if (got > 0) buf_add(&resp, tmp, (size_t)got);
            char *end = resp.p ? memmem(resp.p, resp.len, "\r\n\r\n", 4) : NULL;
            if (end) {
                sscanf(resp.p, "HTTP/%*s %d", &status);
                size_t hl = (size_t)(end - resp.p) + 4;
                /* cookies set by the handshake */
                for (char *line = resp.p; line < end; ) {
                    char *nl = memchr(line, '\n', (size_t)(end - line));
                    if (!nl) break;
                    if (!strncasecmp(line, "set-cookie:", 11)) {
                        char c[1024];
                        snprintf(c, sizeof(c), "%.*s", (int)(nl - line - 11), line + 11);
                        c[strcspn(c, "\r")] = 0;
                        cookie_store_header(hu, trim_inplace(c));
                    }
                    line = nl + 1;
                }
                if (resp.len > hl) buf_add(&w->rx, resp.p + hl, resp.len - hl);
                break;
            }
            if (resp.len > 16384) break;
        }
    }
    buf_free(&resp);
    web_lock();
    if (status != 101) {
        LOGW("WebSocket %s: handshake failed (HTTP %d)", w->url, status);
        ws_event(jp, w, "error", JS_UNDEFINED, 0, "handshake failed");
        ws_closed(jp, w, 1006, "");
        return;
    }
    w->state = 1;
    LOGI("WebSocket %s: open", w->url);
    ws_event(jp, w, "open", JS_UNDEFINED, 0, NULL);
}

/* parse complete frames in w->rx */
static void ws_frames(struct js_page *jp, struct js_ws *w)
{
    JSContext *ctx = jp->ctx;
    for (;;) {
        uint8_t *b = (uint8_t *)w->rx.p;
        size_t n = w->rx.len;
        if (n < 2) return;
        bool fin = b[0] & 0x80;
        int op = b[0] & 15;
        bool masked = b[1] & 0x80;
        uint64_t len = b[1] & 127;
        size_t hl = 2;
        if (len == 126) { if (n < 4) return; len = (uint64_t)b[2] << 8 | b[3]; hl = 4; }
        else if (len == 127) { if (n < 10) return; len = 0; for (int i = 0; i < 8; i++) len = len << 8 | b[2 + i]; hl = 10; }
        if (masked) hl += 4;
        if (len > WS_MAX_MSG) { ws_closed(jp, w, 1009, "message too big"); return; }
        if (n < hl + len) return;
        uint8_t *pl = b + hl;
        if (masked) for (uint64_t i = 0; i < len; i++) pl[i] ^= b[hl - 4 + (i & 3)];
        if (op == 8) {
            int code = len >= 2 ? (pl[0] << 8 | pl[1]) : 1005;
            char reason[124] = "";
            if (len > 2) snprintf(reason, sizeof(reason), "%.*s", (int)(len - 2 < 123 ? len - 2 : 123), (char *)pl + 2);
            if (w->state == 1) ws_send_frame(w, 8, pl, len >= 2 ? 2 : 0);
            w->rx.len = 0;
            ws_closed(jp, w, code, reason);
            return;
        } else if (op == 9) {
            ws_send_frame(w, 10, pl, (size_t)len);
        } else if (op == 0 || op == 1 || op == 2) {
            if (op) { w->frag.len = 0; w->frag_op = op; }
            buf_add(&w->frag, pl, (size_t)len);
            if (fin) {
                JSValue data = w->frag_op == 1 ? JS_NewStringLen(ctx, w->frag.p ? w->frag.p : "", w->frag.len)
                                               : JS_NewArrayBufferCopy(ctx, (uint8_t *)(w->frag.p ? w->frag.p : ""), w->frag.len);
                w->frag.len = 0;
                ws_event(jp, w, "message", data, 0, NULL);
                if (w->state == 3) return;
            }
        }
        size_t used = hl + (size_t)len;
        memmove(w->rx.p, w->rx.p + used, w->rx.len - used);
        w->rx.len -= used;
    }
}

static JSValue n_ws_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 3) return JS_ThrowTypeError(ctx, "wsOpen: arguments");
    const char *u = JS_ToCString(ctx, argv[0]);
    if (!u) return JS_EXCEPTION;
    if (strncasecmp(u, "ws://", 5) && strncasecmp(u, "wss://", 6)) {
        JS_FreeCString(ctx, u);
        return JS_ThrowSyntaxError(ctx, "SyntaxError: WebSocket URL must be ws:// or wss://");
    }
    struct js_ws *w = calloc(1, sizeof(*w));
    if (!w) { JS_FreeCString(ctx, u); return JS_ThrowOutOfMemory(ctx); }
    snprintf(w->url, sizeof(w->url), "%s", u);
    JS_FreeCString(ctx, u);
    if (JS_IsString(argv[1])) {
        const char *pr = JS_ToCString(ctx, argv[1]);
        if (pr && *pr) buf_adds(&w->frag, pr);          /* protocols travel to the handshake in frag */
        if (pr) JS_FreeCString(ctx, pr);
    }
    w->cb = JS_DupValue(ctx, argv[2]);
    w->id = ++jp->next_ws;
    w->state = 0;
    w->next = jp->ws;
    jp->ws = w;
    return JS_NewInt32(ctx, w->id);
}

static struct js_ws *ws_by_id(struct js_page *jp, JSContext *ctx, JSValueConst v)
{
    int32_t id = 0;
    JS_ToInt32(ctx, &id, v);
    for (struct js_ws *w = jp->ws; w; w = w->next) if (w->id == id) return w;
    return NULL;
}

static JSValue n_ws_send(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 2) return JS_UNDEFINED;
    struct js_ws *w = ws_by_id(jp, ctx, argv[0]);
    if (!w || w->state != 1) return JS_FALSE;
    bool text = JS_IsString(argv[1]);
    size_t n;
    bool mf;
    uint8_t *b = js_bytes_of(ctx, argv[1], &n, &mf);
    int r = ws_send_frame(w, text ? 1 : 2, b ? b : (const uint8_t *)"", b ? n : 0);
    if (mf) free(b);
    if (r < 0) ws_closed(jp, w, 1006, "");
    return JS_NewBool(ctx, r == 0);
}

static JSValue n_ws_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1) return JS_UNDEFINED;
    struct js_ws *w = ws_by_id(jp, ctx, argv[0]);
    if (!w || w->state >= 2) return JS_UNDEFINED;
    int32_t code = 1000;
    if (argc > 1 && !JS_IsUndefined(argv[1])) JS_ToInt32(ctx, &code, argv[1]);
    if (w->state == 0) { w->state = 3; return JS_UNDEFINED; }
    uint8_t pl[2] = { (uint8_t)(code >> 8), (uint8_t)code };
    ws_send_frame(w, 8, pl, 2);
    w->state = 2;
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ the pump */

void js_net_pump(struct js_page *jp, bool *busy)
{
    JSContext *ctx = jp->ctx;
    web_lock();
    if (jp->npending) { js_run_pending(jp); *busy = true; }
    web_unlock();
    /* one request per turn, so timers and taps stay responsive */
    struct js_req *r = jp->reqs;
    if (r && !jp->p->cancel) {
        jp->reqs = r->next;
        struct http_resp rs;
        int rc;
        perform(jp, r, &rs, &rc);
        web_lock();
        if (r->image) image_done(jp, r, &rs, rc);
        else {
            JSValue args[5];
            result_args(ctx, &rs, rc, args);
            JSValue res = JS_Call(ctx, r->cb, JS_UNDEFINED, 5, args);
            if (JS_IsException(res)) js_log_exception(jp, "a network callback");
            JS_FreeValue(ctx, res);
            for (int i = 0; i < 5; i++) JS_FreeValue(ctx, args[i]);
        }
        web_unlock();
        http_resp_free(&rs);
        req_free(ctx, r);
        *busy = true;
    }
    /* sockets */
    web_lock();
    for (struct js_ws **pp = &jp->ws; *pp;) {
        struct js_ws *w = *pp;
        if (w->state == 0) { ws_connect(jp, w); *busy = true; }
        else if (w->state == 1 || w->state == 2) {
            char tmp[4096];
            for (int k = 0; k < 64 && w->c; k++) {
                web_unlock();
                int got = net_recv(w->c, tmp, sizeof(tmp), 0);
                web_lock();
                if (got == 0) break;
                if (got < 0) { ws_closed(jp, w, 1006, ""); break; }
                buf_add(&w->rx, tmp, (size_t)got);
                *busy = true;
                ws_frames(jp, w);
            }
        }
        if (w->state == 3) {
            *pp = w->next;
            if (w->c) net_close(w->c);
            buf_free(&w->rx);
            buf_free(&w->frag);
            JS_FreeValue(ctx, w->cb);
            free(w);
            continue;
        }
        pp = &w->next;
    }
    web_unlock();
}

void js_net_free(struct js_page *jp)
{
    while (jp->reqs) { struct js_req *r = jp->reqs; jp->reqs = r->next; req_free(jp->ctx, r); }
    while (jp->ws) {
        struct js_ws *w = jp->ws;
        jp->ws = w->next;
        if (w->c) net_close(w->c);
        buf_free(&w->rx);
        buf_free(&w->frag);
        JS_FreeValue(jp->ctx, w->cb);
        free(w);
    }
}

#define NATIVE(name, fn, n) JS_SetPropertyStr(ctx, gx, name, JS_NewCFunction(ctx, fn, name, n))

void js_net_init(struct js_page *jp, JSValue gx)
{
    JSContext *ctx = jp->ctx;
    NATIVE("request", n_request, 6);
    NATIVE("abort", n_abort, 1);
    NATIVE("cookie", n_cookie, 0);
    NATIVE("setCookie", n_set_cookie, 1);
    NATIVE("wsOpen", n_ws_open, 3);
    NATIVE("wsSend", n_ws_send, 2);
    NATIVE("wsClose", n_ws_close, 2);
}
