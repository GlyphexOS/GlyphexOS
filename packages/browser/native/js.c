/*
 * GlyphexOS web engine: JavaScript runtime per page (QuickJS).
 *
 * After the first layout the loader task creates a runtime for the page,
 * evaluates the prelude (js_prelude.js: the Web API surface), runs the
 * page's scripts in document order (classic, then deferred and module
 * scripts, then async ones), fires DOMContentLoaded and load, and then keeps
 * running the event loop - timers, promise jobs, network callbacks,
 * WebSocket messages, the user's taps - until the page is closed.
 *
 * DOM changes mark the page dirty; the loop restyles and lays the page out
 * again at most twice a second (E Ink) and tells the UI ("layout").
 *
 * Battery: the loop sleeps until the next timer, a network event or a tap.
 * When nobody touched the page for a minute, timers run at most every 2 s;
 * requestAnimationFrame runs at 4 frames per second.
 */
#define LOG_TAG "web"
#include "js_internal.h"
#include <glyphex/runtime.h>
#include <glyphex/paths.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "mbedtls/md.h"

#ifdef GLYPHEX_SIM
#include <sys/time.h>
#include <unistd.h>
#define LOGI(...) (fprintf(stderr, "[js] " __VA_ARGS__), fputc('\n', stderr))
#define LOGW LOGI
uint32_t js_now(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000); }
static void js_sleep(struct js_page *jp, uint32_t ms) { (void)jp; usleep(ms * 1000); }
#else
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include <glyphex/timezone.h>
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
uint32_t js_now(void) { return uptime_ms(); }
static void js_sleep(struct js_page *jp, uint32_t ms)
{
    if (jp->ui_sem) xSemaphoreTake((SemaphoreHandle_t)jp->ui_sem, pdMS_TO_TICKS(ms ? ms : 1));
    else vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1));
}
#endif

#define STORAGE_DIR GX_CONFIG_DIR "/org.glyphex.browser/storage"
#define MAX_LOG_LINES 120
#define JOB_LIMIT_MS 12000           /* one script turn may run this long */
#define IDLE_THROTTLE_MS 60000       /* no taps for a minute: slow timers down */

struct js_page *js_of(JSContext *ctx) { return JS_GetContextOpaque(ctx); }

/* ------------------------------------------------------------ errors, console */

static int log_lines;

void js_log_exception(struct js_page *jp, const char *where)
{
    JSContext *ctx = jp->ctx;
    JSValue e = JS_GetException(ctx);
    jp->errors++;
    if (log_lines < MAX_LOG_LINES) {
        log_lines++;
        const char *msg = JS_ToCString(ctx, e);
        JSValue st = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
        const char *stack = JS_IsString(st) ? JS_ToCString(ctx, st) : NULL;
        char first[160] = "";
        if (stack) {
            snprintf(first, sizeof(first), "%s", stack);
            char *nl = strchr(first, '\n');
            if (nl) *nl = 0;
            trim_inplace(first);
        }
        LOGW("script error in %s: %s%s%s", where, msg ? msg : "?", first[0] ? " at " : "", first);
        if (stack) JS_FreeCString(ctx, stack);
        if (msg) JS_FreeCString(ctx, msg);
        JS_FreeValue(ctx, st);
    }
    JS_FreeValue(ctx, e);
}

static JSValue n_console(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    (void)this_val;
    if (log_lines >= MAX_LOG_LINES) return JS_UNDEFINED;
    log_lines++;
    char line[400];
    size_t o = 0;
    for (int i = 0; i < argc && o < sizeof(line) - 2; i++) {
        const char *s = JS_ToCString(ctx, argv[i]);
        if (!s) { JS_FreeValue(ctx, JS_GetException(ctx)); continue; }
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%s", i ? " " : "", s);
        JS_FreeCString(ctx, s);
    }
    if (o >= sizeof(line)) o = sizeof(line) - 1;
    line[o] = 0;
    static const char *const lv[] = { "log", "warn", "error" };
    LOGI("console.%s: %s", lv[magic < 3 ? magic : 0], line);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ helpers */

void js_mark_dirty(struct js_page *jp, bool restyle)
{
    if (!jp->dirty) jp->dirty_ms = js_now();
    jp->dirty = true;
    jp->mutated = true;
    if (restyle) jp->restyle = true;
}

JSValue js_call_dispatch(struct js_page *jp, JSValue target, const char *type, JSValue init)
{
    JSContext *ctx = jp->ctx;
    JSValue args[3] = { target, JS_NewString(ctx, type), init };
    JSValue r = JS_Call(ctx, jp->dispatch, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, args[1]);
    if (JS_IsException(r)) { js_log_exception(jp, type); return JS_TRUE; }
    return r;
}

void js_set_navigation(struct js_page *jp, const char *url, const char *method, const char *body, size_t body_len,
                       const char *content_type, bool replace)
{
    struct web_page *p = jp->p;
    if (!url || !*url) return;
    if (!strncasecmp(url, "javascript:", 11)) return;
    web_lock();
    snprintf(p->nav_url, sizeof(p->nav_url), "%s", url);
    snprintf(p->nav_method, sizeof(p->nav_method), "%s", method ? method : "GET");
    snprintf(p->nav_ctype, sizeof(p->nav_ctype), "%s", content_type ? content_type : "");
    free(p->nav_body);
    p->nav_body = NULL;
    p->nav_body_len = 0;
    if (body) {
        p->nav_body = malloc(body_len + 1);
        if (p->nav_body) { memcpy(p->nav_body, body, body_len); p->nav_body[body_len] = 0; p->nav_body_len = body_len; }
    }
    p->nav_replace = replace;
    web_unlock();
    LOGI("script navigates to %s (%s)", url, p->nav_method);
    page_notify(p, "navigate");
}

/* ------------------------------------------------------------ timers */

static JSValue n_set_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1 || jp->ntimers >= JS_MAX_TIMERS) return JS_NewInt32(ctx, 0);
    double d = 0;
    if (argc > 1) JS_ToFloat64(ctx, &d, argv[1]);
    if (!(d >= 0)) d = 0;
    if (d > 2147483647.0) d = 2147483647.0;
    bool repeat = argc > 2 && JS_ToBool(ctx, argv[2]);
    bool raf = argc > 4 && JS_ToBool(ctx, argv[4]);
    struct js_timer *t = calloc(1, sizeof(*t));
    if (!t) return JS_NewInt32(ctx, 0);
    t->id = ++jp->next_timer;
    t->interval = (uint32_t)d;
    if (raf) t->interval = 250;                      /* E Ink: 4 frames per second is plenty */
    if (repeat && t->interval < 10) t->interval = 10;
    t->due = js_now() + t->interval;
    t->repeat = repeat;
    t->raf = raf;
    t->fn = JS_DupValue(ctx, argv[0]);
    t->args = argc > 3 ? JS_DupValue(ctx, argv[3]) : JS_UNDEFINED;
    t->next = jp->timers;
    jp->timers = t;
    jp->ntimers++;
    return JS_NewInt32(ctx, t->id);
}

static void timer_free(struct js_page *jp, struct js_timer *t)
{
    JS_FreeValue(jp->ctx, t->fn);
    JS_FreeValue(jp->ctx, t->args);
    free(t);
    jp->ntimers--;
}

static JSValue n_clear_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    int32_t id = 0;
    if (argc < 1 || JS_ToInt32(ctx, &id, argv[0])) return JS_UNDEFINED;
    for (struct js_timer **pp = &jp->timers; *pp; pp = &(*pp)->next) {
        if ((*pp)->id == id) {
            struct js_timer *t = *pp;
            *pp = t->next;
            timer_free(jp, t);
            break;
        }
    }
    return JS_UNDEFINED;
}

/* Run the timers that are due (one pass). Returns ms until the next one (or UINT32_MAX). */
static uint32_t run_timers(struct js_page *jp)
{
    uint32_t now = js_now();
    bool idle = now - jp->last_activity_ms > IDLE_THROTTLE_MS;
    for (int guard = 0; guard < 64; guard++) {
        struct js_timer *best = NULL, **bestp = NULL;
        for (struct js_timer **pp = &jp->timers; *pp; pp = &(*pp)->next)
            if ((int32_t)(now - (*pp)->due) >= 0 && (!best || (int32_t)((*pp)->due - best->due) < 0)) { best = *pp; bestp = pp; }
        if (!best || jp->p->cancel) break;
        *bestp = best->next;                         /* unlink while it runs (it may clear itself) */
        jp->ntimers--;
        JSValue args[2] = { best->fn, best->args };
        jp->job_start = js_now();
        web_lock();
        JSValue r = JS_Call(jp->ctx, jp->run_timer, JS_UNDEFINED, 2, args);
        web_unlock();
        jp->job_start = 0;
        if (JS_IsException(r)) js_log_exception(jp, best->raf ? "requestAnimationFrame" : "a timer");
        JS_FreeValue(jp->ctx, r);
        if (best->repeat) {
            uint32_t iv = best->interval;
            if (idle && iv < 2000) iv = 2000;
            best->due = js_now() + iv;
            best->next = jp->timers;
            jp->timers = best;
            jp->ntimers++;
        } else {
            jp->ntimers++;
            timer_free(jp, best);
        }
        now = js_now();
    }
    uint32_t next = UINT32_MAX;
    for (struct js_timer *t = jp->timers; t; t = t->next) {
        int32_t d = (int32_t)(t->due - now);
        uint32_t w = d > 0 ? (uint32_t)d : 0;
        if (w < next) next = w;
    }
    return next;
}

/* Promise jobs (microtasks) */
static void run_jobs(struct js_page *jp)
{
    JSContext *c;
    for (int i = 0; i < 100000; i++) {
        web_lock();
        int r = JS_ExecutePendingJob(jp->rt, &c);
        web_unlock();
        if (r == 0) break;
        if (r < 0) js_log_exception(jp, "a promise job");
    }
}

/* ------------------------------------------------------------ window natives */

static JSValue n_navigate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1) return JS_UNDEFINED;
    const char *u = JS_ToCString(ctx, argv[0]);
    if (!u) return JS_EXCEPTION;
    char abs[2048];
    url_resolve(jp->p->dom ? jp->p->dom->base : jp->p->url, u, abs, sizeof(abs));
    JS_FreeCString(ctx, u);
    bool replace = argc > 1 && JS_ToBool(ctx, argv[1]);
    /* only the fragment changed: no load (hashchange is fired by the prelude) */
    const char *h1 = strchr(abs, '#');
    size_t base_len = h1 ? (size_t)(h1 - abs) : strlen(abs);
    const char *h0 = strchr(jp->p->url, '#');
    size_t cur_len = h0 ? (size_t)(h0 - jp->p->url) : strlen(jp->p->url);
    if (h1 && base_len == cur_len && !strncmp(abs, jp->p->url, base_len)) {
        web_lock();
        snprintf(jp->p->url, sizeof(jp->p->url), "%s", abs);
        web_unlock();
        return JS_FALSE;
    }
    js_set_navigation(jp, abs, "GET", NULL, 0, NULL, replace);
    return JS_TRUE;
}

static JSValue n_history_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    /* history.pushState / replaceState: the address changes, nothing loads */
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0])) return JS_UNDEFINED;
    const char *u = JS_ToCString(ctx, argv[0]);
    if (!u) return JS_EXCEPTION;
    char abs[2048];
    url_resolve(jp->p->url, u, abs, sizeof(abs));
    JS_FreeCString(ctx, u);
    web_lock();
    snprintf(jp->p->url, sizeof(jp->p->url), "%s", abs);
    web_unlock();
    return JS_UNDEFINED;
}

static JSValue n_location(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_NewString(ctx, js_of(ctx)->p->url);
}

static JSValue n_referrer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    const char *r = js_of(ctx)->p->opt.referer;
    return JS_NewString(ctx, r ? r : "");
}

static JSValue n_resolve(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 2) return JS_UNDEFINED;
    const char *b = JS_ToCString(ctx, argv[0]);
    const char *r = JS_ToCString(ctx, argv[1]);
    JSValue out = JS_NULL;
    if (b && r) {
        char o[2048];
        struct url bu;
        if (url_parse(b, &bu) == 0 || !strncmp(b, "about:", 6) || !strncmp(b, "data:", 5) || !strncmp(b, "blob:", 5)) {
            url_resolve(b, r, o, sizeof(o));
            struct url ou;
            if (url_parse(o, &ou) == 0 || !strncmp(o, "data:", 5) || !strncmp(o, "blob:", 5) ||
                !strncmp(o, "about:", 6) || !strncmp(o, "mailto:", 7) || !strncmp(o, "javascript:", 11))
                out = JS_NewString(ctx, o);
        }
    }
    if (b) JS_FreeCString(ctx, b);
    if (r) JS_FreeCString(ctx, r);
    return out;
}

static JSValue n_ua(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_NewString(ctx, g_prefs.user_agent);
}

static JSValue n_screen(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    struct js_page *jp = js_of(ctx);
    JSValue o = JS_NewObject(ctx);
    float z = jp->p->zoom > 0 ? jp->p->zoom : 1;
    JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, (int)lroundf(1072 / z)));
    JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, (int)lroundf(1448 / z)));
    JS_SetPropertyStr(ctx, o, "innerWidth", JS_NewInt32(ctx, (int)lroundf(jp->p->width / z)));
    JS_SetPropertyStr(ctx, o, "innerHeight", JS_NewInt32(ctx, (int)lroundf(jp->p->height / z)));
    JS_SetPropertyStr(ctx, o, "dpr", JS_NewFloat64(ctx, z));
    return o;
}

static JSValue n_match_media(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1) return JS_FALSE;
    const char *q = JS_ToCString(ctx, argv[0]);
    if (!q) return JS_EXCEPTION;
    bool m;
    if (ci_str(q, "prefers-color-scheme")) m = ci_str(q, "light") != NULL;
    else if (ci_str(q, "prefers-reduced-motion")) m = ci_str(q, "reduce") != NULL;
    else if (ci_str(q, "hover: hover") || ci_str(q, "pointer: fine")) m = false;
    else if (ci_str(q, "pointer: coarse") || ci_str(q, "hover: none")) m = true;
    else m = css_media_matches(q, jp->p->css_vw, jp->p->css_vh);
    JS_FreeCString(ctx, q);
    return JS_NewBool(ctx, m);
}

static JSValue n_perf_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_NewFloat64(ctx, (double)(js_now() - js_of(ctx)->started_ms));
}

static JSValue n_random(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    int32_t n = 0;
    if (argc < 1 || JS_ToInt32(ctx, &n, argv[0]) || n < 0 || n > 65536) return JS_ThrowRangeError(ctx, "bad length");
    uint8_t *b = malloc((size_t)n + 1);
    if (!b) return JS_ThrowOutOfMemory(ctx);
    net_random(b, (size_t)n);
    JSValue ab = JS_NewArrayBufferCopy(ctx, b, (size_t)n);
    free(b);
    return ab;
}

/* bytes of an ArrayBuffer, a typed array / DataView, or a string (UTF-8) */
static uint8_t *bytes_of(JSContext *ctx, JSValueConst v, size_t *len, bool *must_free)
{
    *must_free = false;
    size_t sz;
    uint8_t *b = JS_GetArrayBuffer(ctx, &sz, v);
    if (b) { *len = sz; return b; }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t off = 0, blen = 0, per = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &per);
    if (!JS_IsException(ab)) {
        b = JS_GetArrayBuffer(ctx, &sz, ab);
        JS_FreeValue(ctx, ab);
        if (b) { *len = blen; return b + off; }
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    /* DataView */
    JSValue buf = JS_GetPropertyStr(ctx, v, "buffer");
    if (JS_IsObject(buf)) {
        b = JS_GetArrayBuffer(ctx, &sz, buf);
        if (b) {
            JSValue o = JS_GetPropertyStr(ctx, v, "byteOffset"), l = JS_GetPropertyStr(ctx, v, "byteLength");
            int32_t oi = 0, li = 0;
            JS_ToInt32(ctx, &oi, o);
            JS_ToInt32(ctx, &li, l);
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, l);
            JS_FreeValue(ctx, buf);
            if (oi >= 0 && li >= 0 && (size_t)oi + (size_t)li <= sz) { *len = (size_t)li; return b + oi; }
            return NULL;
        }
    }
    JS_FreeValue(ctx, buf);
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, v);
    if (!s) { JS_FreeValue(ctx, JS_GetException(ctx)); return NULL; }
    b = malloc(n + 1);
    if (b) memcpy(b, s, n);
    JS_FreeCString(ctx, s);
    *len = n;
    *must_free = true;
    return b;
}

uint8_t *js_bytes_of(JSContext *ctx, JSValueConst v, size_t *len, bool *must_free) { return bytes_of(ctx, v, len, must_free); }

static JSValue n_digest(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 2) return JS_UNDEFINED;
    const char *alg = JS_ToCString(ctx, argv[0]);
    if (!alg) return JS_EXCEPTION;
    mbedtls_md_type_t t = MBEDTLS_MD_NONE;
    if (ci_eq(alg, "SHA-1")) t = MBEDTLS_MD_SHA1;
    else if (ci_eq(alg, "SHA-256")) t = MBEDTLS_MD_SHA256;
    else if (ci_eq(alg, "SHA-384")) t = MBEDTLS_MD_SHA384;
    else if (ci_eq(alg, "SHA-512")) t = MBEDTLS_MD_SHA512;
    JS_FreeCString(ctx, alg);
    const mbedtls_md_info_t *mi = mbedtls_md_info_from_type(t);
    if (!mi) return JS_ThrowTypeError(ctx, "NotSupportedError: unknown digest");
    size_t n;
    bool mf;
    uint8_t *b = bytes_of(ctx, argv[1], &n, &mf);
    if (!b && n) return JS_ThrowTypeError(ctx, "data must be a buffer");
    uint8_t out[64];
    mbedtls_md(mi, b ? b : (const uint8_t *)"", n, out);
    if (mf) free(b);
    return JS_NewArrayBufferCopy(ctx, out, mbedtls_md_get_size(mi));
}

static JSValue n_hmac(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 3) return JS_UNDEFINED;
    const char *alg = JS_ToCString(ctx, argv[0]);
    if (!alg) return JS_EXCEPTION;
    mbedtls_md_type_t t = ci_eq(alg, "SHA-1") ? MBEDTLS_MD_SHA1 : ci_eq(alg, "SHA-384") ? MBEDTLS_MD_SHA384
                        : ci_eq(alg, "SHA-512") ? MBEDTLS_MD_SHA512 : MBEDTLS_MD_SHA256;
    JS_FreeCString(ctx, alg);
    const mbedtls_md_info_t *mi = mbedtls_md_info_from_type(t);
    size_t kn, dn;
    bool kf, df;
    uint8_t *k = bytes_of(ctx, argv[1], &kn, &kf), *d = bytes_of(ctx, argv[2], &dn, &df);
    uint8_t out[64];
    mbedtls_md_hmac(mi, k ? k : (const uint8_t *)"", kn, d ? d : (const uint8_t *)"", dn, out);
    if (kf) free(k);
    if (df) free(d);
    return JS_NewArrayBufferCopy(ctx, out, mbedtls_md_get_size(mi));
}

/* Text <-> UTF-8 bytes (TextEncoder / TextDecoder) */
static JSValue n_utf8_encode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    size_t n;
    const char *s = argc ? JS_ToCStringLen(ctx, &n, argv[0]) : NULL;
    if (!s) return JS_NewArrayBufferCopy(ctx, (const uint8_t *)"", 0);
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t *)s, n);
    JS_FreeCString(ctx, s);
    return ab;
}

static JSValue n_utf8_decode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_NewString(ctx, "");
    size_t n;
    bool mf;
    uint8_t *b = bytes_of(ctx, argv[0], &n, &mf);
    if (!b) return JS_NewString(ctx, "");
    /* replace invalid sequences with U+FFFD */
    struct buf o = { 0 };
    const char *s = (const char *)b, *e = s + n;
    while (s < e) {
        unsigned char c = (unsigned char)*s;
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        bool ok = len > 0 && s + len <= e;
        for (int i = 1; ok && i < len; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) ok = false;
        if (ok) { buf_add(&o, s, (size_t)len); s += len; }
        else { buf_add(&o, "\xEF\xBF\xBD", 3); s++; }
    }
    JSValue r = JS_NewStringLen(ctx, o.p ? o.p : "", o.len);
    buf_free(&o);
    if (mf) free(b);
    return r;
}

/* localStorage: one JSON file per site */
static void storage_path(struct js_page *jp, char *out, size_t n)
{
    char safe[160];
    size_t k = 0;
    for (const char *s = jp->origin; *s && k < sizeof(safe) - 1; s++)
        safe[k++] = isalnum((unsigned char)*s) || *s == '.' || *s == '-' ? *s : '_';
    safe[k] = 0;
    snprintf(out, n, "%s/%s.json", STORAGE_DIR, safe);
}

static JSValue n_storage_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    struct js_page *jp = js_of(ctx);
    if (g_prefs.private_mode || !g_prefs.cookies) return JS_NULL;
    char path[300];
    storage_path(jp, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return JS_NULL;
    struct buf b = { 0 };
    char tmp[4096];
    size_t r;
    while ((r = fread(tmp, 1, sizeof(tmp), f)) > 0 && b.len < (5u << 20)) buf_add(&b, tmp, r);
    fclose(f);
    JSValue s = JS_NewStringLen(ctx, b.p ? b.p : "", b.len);
    buf_free(&b);
    return s;
}

static JSValue n_storage_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc < 1 || g_prefs.private_mode || !g_prefs.cookies) return JS_UNDEFINED;
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s) return JS_EXCEPTION;
    if (n > (5u << 20)) { JS_FreeCString(ctx, s); return JS_ThrowTypeError(ctx, "QuotaExceededError"); }
    mkdir(GX_CONFIG_DIR, 0755);
    mkdir(GX_CONFIG_DIR "/org.glyphex.browser", 0755);
    mkdir(STORAGE_DIR, 0755);
    char path[300], tmp[310];
    storage_path(jp, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        fwrite(s, 1, n, f);
        fclose(f);
        rename(tmp, path);
    }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue n_title(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        const char *t = JS_ToCString(ctx, argv[0]);
        if (!t) return JS_EXCEPTION;
        web_lock();
        snprintf(jp->p->title, sizeof(jp->p->title), "%s", t);
        if (jp->p->dom) snprintf(jp->p->dom->title, sizeof(jp->p->dom->title), "%s", t);
        web_unlock();
        JS_FreeCString(ctx, t);
        page_notify(jp->p, "title");
    }
    return JS_NewString(ctx, jp->p->title);
}

static JSValue n_tz_offset(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    double ms = 0;
    if (argc > 0) JS_ToFloat64(ctx, &ms, argv[0]);
    return JS_NewInt32(ctx, gx_js_tz_offset_minutes((int64_t)(ms / 1000)));
}

int gx_js_tz_offset_minutes(int64_t t)
{
#ifdef GLYPHEX_SIM
    (void)t;
    return 0;
#else
    return -tz_offset_min(t);
#endif
}

static JSValue n_eval_script(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    /* new Function / setTimeout("code") strings go through the prelude; this
     * runs a script element's text (dynamically inserted inline scripts) */
    (void)this_val;
    if (argc < 2) return JS_UNDEFINED;
    size_t n;
    const char *code = JS_ToCStringLen(ctx, &n, argv[0]);
    const char *name = JS_ToCString(ctx, argv[1]);
    JSValue r = JS_UNDEFINED;
    if (code) {
        r = JS_Eval(ctx, code, n, name ? name : "inline", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(r)) { js_log_exception(js_of(ctx), name ? name : "a script"); r = JS_UNDEFINED; }
    }
    if (code) JS_FreeCString(ctx, code);
    if (name) JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

/* form.submit() / requestSubmit() after the submit event */
static JSValue n_form_submit(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    struct js_page *jp = js_of(ctx);
    struct node *form = argc > 0 ? js_node(jp, argv[0]) : NULL;
    struct node *sub = argc > 1 ? js_node(jp, argv[1]) : NULL;
    if (!form) return JS_UNDEFINED;
    int ctl = sub && sub->form >= 0 ? sub->form : -1;
    char url[2048];
    const char *method = "GET";
    char *body = NULL;
    if (page_form_request(jp->p, form, ctl, url, sizeof(url), &method, &body) == 0) {
        const char *ct = node_attr(form, "enctype");
        js_set_navigation(jp, url, method, body, body ? strlen(body) : 0,
                          ct && *ct ? ct : "application/x-www-form-urlencoded", false);
    }
    free(body);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------ scripts */

static bool is_js_type(const char *t)
{
    if (!t || !*t) return true;
    char b[64];
    snprintf(b, sizeof(b), "%s", t);
    char *s = trim_inplace(b);
    for (char *q = s; *q; q++) *q = (char)tolower((unsigned char)*q);
    return !strcmp(s, "text/javascript") || !strcmp(s, "application/javascript") || !strcmp(s, "module") ||
           !strcmp(s, "text/ecmascript") || !strcmp(s, "application/ecmascript") || !strcmp(s, "application/x-javascript") ||
           !strcmp(s, "text/jscript") || !strcmp(s, "text/x-javascript");
}

/* fetch a script synchronously (the loader task may block) */
static char *fetch_text(struct js_page *jp, const char *url, size_t *len, char *final_url, size_t fn)
{
    struct web_page *p = jp->p;
    char host[256];
    url_host(p->url, host, sizeof(host));
    if (p->opt.adblock && adblock_url_blocked(url, host)) { p->blocked++; return NULL; }
    struct http_req rq = { .url = url, .accept = "*/*", .referer = p->url, .top_host = host, .cancel = &p->cancel,
                           .max_bytes = 8u << 20 };
    struct http_resp rs;
    if (http_fetch(&rq, &rs) < 0 || rs.status >= 400) {
        LOGW("script %s: %s", url, rs.error[0] ? rs.error : "HTTP error");
        http_resp_free(&rs);
        return NULL;
    }
    p->bytes += rs.len;
    char *b = rs.body;
    rs.body = NULL;
    *len = rs.len;
    if (final_url) snprintf(final_url, fn, "%s", rs.url);
    http_resp_free(&rs);
    return b;
}

static char *module_normalize(JSContext *ctx, const char *base, const char *name, void *opaque)
{
    (void)opaque;
    char out[2048];
    url_resolve(base, name, out, sizeof(out));
    size_t n = strlen(out);
    char *r = js_malloc(ctx, n + 1);
    if (r) memcpy(r, out, n + 1);
    return r;
}

static JSModuleDef *module_loader(JSContext *ctx, const char *name, void *opaque)
{
    (void)opaque;
    struct js_page *jp = js_of(ctx);
    size_t n = 0;
    char *src = fetch_text(jp, name, &n, NULL, 0);
    if (!src) { JS_ThrowReferenceError(ctx, "could not load module %s", name); return NULL; }
    JSValue f = JS_Eval(ctx, src, n, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(src);
    if (JS_IsException(f)) return NULL;
    JSModuleDef *m = JS_VALUE_GET_PTR(f);
    JS_FreeValue(ctx, f);
    return m;
}

static void fire_simple(struct js_page *jp, struct node *n, const char *type)
{
    JSValue w = js_wrap(jp, n);
    JSValue r = js_call_dispatch(jp, w, type, JS_UNDEFINED);
    JS_FreeValue(jp->ctx, r);
    JS_FreeValue(jp->ctx, w);
}

/* Run one <script> element (src fetched now). */
void js_run_script_node(struct js_page *jp, struct node *n)
{
    JSContext *ctx = jp->ctx;
    if (n->flags & NF_SCRIPT_RAN) return;
    n->flags |= NF_SCRIPT_RAN;
    const char *type = node_attr(n, "type");
    if (!is_js_type(type)) return;
    if (node_attr(n, "nomodule")) return;                 /* we run modules */
    bool module = type && ci_str(type, "module");
    const char *src = node_attr(n, "src");
    char url[2048];
    char *code = NULL;
    size_t len = 0;
    bool owned = false;
    if (src && *src) {
        url_resolve(jp->p->dom->base, src, url, sizeof(url));
        web_unlock();
        code = fetch_text(jp, url, &len, url, sizeof(url));
        web_lock();
        owned = true;
        if (!code) { fire_simple(jp, n, "error"); return; }
    } else {
        code = n->text;
        len = n->tlen;
        snprintf(url, sizeof(url), "%s#inline", jp->p->url);
        if (!code || !len) return;
    }
    struct node *prev = jp->current_script;
    jp->current_script = module ? NULL : n;
    jp->job_start = js_now();
    JSValue r = JS_Eval(ctx, code, len, url, module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL);
    jp->job_start = 0;
    if (owned) free(code);
    if (JS_IsException(r)) js_log_exception(jp, url);
    JS_FreeValue(ctx, r);
    jp->current_script = prev;
    js_flush_doc_write(jp);
    if (src && *src) fire_simple(jp, n, "load");
}

static void collect_scripts(struct node *n, struct node **out, int *count, int max)
{
    for (struct node *c = n->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        if (node_is(c, "script")) { if (*count < max) out[(*count)++] = c; continue; }
        if (node_is(c, "template") || node_is(c, "noscript")) continue;
        collect_scripts(c, out, count, max);
    }
}

static void dispatch_on(struct js_page *jp, const char *global_name, const char *type)
{
    JSValue g = JS_GetGlobalObject(jp->ctx);
    JSValue t = JS_GetPropertyStr(jp->ctx, g, global_name);
    web_lock();
    JSValue r = js_call_dispatch(jp, t, type, JS_UNDEFINED);
    web_unlock();
    JS_FreeValue(jp->ctx, r);
    JS_FreeValue(jp->ctx, t);
    JS_FreeValue(jp->ctx, g);
}

static void set_ready_state(struct js_page *jp, const char *s)
{
    JSValue g = JS_GetGlobalObject(jp->ctx);
    JSValue f = JS_GetPropertyStr(jp->ctx, g, "__setReadyState");
    JSValue a = JS_NewString(jp->ctx, s);
    web_lock();
    JSValue r = JS_Call(jp->ctx, f, JS_UNDEFINED, 1, &a);
    web_unlock();
    if (JS_IsException(r)) js_log_exception(jp, "readystatechange");
    JS_FreeValue(jp->ctx, r);
    JS_FreeValue(jp->ctx, a);
    JS_FreeValue(jp->ctx, f);
    JS_FreeValue(jp->ctx, g);
}

static void rejection_cb(JSContext *ctx, JSValueConst promise, JSValueConst reason, JS_BOOL is_handled, void *opaque)
{
    (void)promise; (void)opaque;
    if (is_handled || log_lines >= MAX_LOG_LINES) return;
    log_lines++;
    const char *msg = JS_ToCString(ctx, reason);
    JSValue st = JS_IsObject(reason) ? JS_GetPropertyStr(ctx, reason, "stack") : JS_UNDEFINED;
    const char *stack = JS_IsString(st) ? JS_ToCString(ctx, st) : NULL;
    char first[160] = "";
    if (stack) { snprintf(first, sizeof(first), "%s", stack); char *nl = strchr(first, '\n'); if (nl) *nl = 0; }
    LOGW("unhandled promise rejection: %s %s", msg ? msg : "?", first);
    if (stack) JS_FreeCString(ctx, stack);
    if (msg) JS_FreeCString(ctx, msg);
    JS_FreeValue(ctx, st);
}

static int interrupt_cb(JSRuntime *rt, void *opaque)
{
    (void)rt;
    struct js_page *jp = opaque;
    if (jp->p->cancel) return 1;
    if (jp->job_start && js_now() - jp->job_start > JOB_LIMIT_MS) {
        if (!jp->interrupted) LOGW("a script ran for %d s: stopped", JOB_LIMIT_MS / 1000);
        jp->interrupted = true;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------ start */

#define NATIVE(name, fn, n) JS_SetPropertyStr(ctx, gx, name, JS_NewCFunction(ctx, fn, name, n))

void js_page_start(struct web_page *p)
{
    if (!p->dom || !p->js_on) return;
    struct js_page *jp = calloc(1, sizeof(*jp));
    if (!jp) return;
    uint32_t t0 = js_now();
    jp->p = p;
    jp->started_ms = jp->last_activity_ms = t0;
    log_lines = 0;
    struct url u;
    if (url_parse(p->url, &u) == 0) snprintf(jp->origin, sizeof(jp->origin), "%s_%s_%d", u.scheme, u.host, u.port);
    jp->rt = JS_NewRuntime();
    if (!jp->rt) { free(jp); return; }
    JS_SetMemoryLimit(jp->rt, 64u << 20);
    JS_SetMaxStackSize(jp->rt, 200u << 10);
    JS_SetGCThreshold(jp->rt, 4u << 20);
    JS_SetRuntimeOpaque(jp->rt, jp);
    JS_SetInterruptHandler(jp->rt, interrupt_cb, jp);
    JS_SetHostPromiseRejectionTracker(jp->rt, rejection_cb, jp);
    JS_SetModuleLoaderFunc(jp->rt, module_normalize, module_loader, NULL);
    jp->ctx = JS_NewContext(jp->rt);
    if (!jp->ctx) { JS_FreeRuntime(jp->rt); free(jp); return; }
    JSContext *ctx = jp->ctx;
    JS_SetContextOpaque(ctx, jp);
    jp->protos = jp->dispatch = jp->run_timer = JS_UNDEFINED;
#ifndef GLYPHEX_SIM
    jp->ui_sem = xSemaphoreCreateBinary();
#endif
    p->js = jp;

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue gx = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, global, "__gx", JS_DupValue(ctx, gx));
    JSValue con = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, con, "log", JS_NewCFunctionMagic(ctx, n_console, "log", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(ctx, con, "info", JS_NewCFunctionMagic(ctx, n_console, "info", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(ctx, con, "debug", JS_NewCFunctionMagic(ctx, n_console, "debug", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(ctx, con, "warn", JS_NewCFunctionMagic(ctx, n_console, "warn", 1, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(ctx, con, "error", JS_NewCFunctionMagic(ctx, n_console, "error", 1, JS_CFUNC_generic_magic, 2));
    JS_SetPropertyStr(ctx, gx, "console", con);
    NATIVE("setTimer", n_set_timer, 5);
    NATIVE("clearTimer", n_clear_timer, 1);
    NATIVE("navigate", n_navigate, 2);
    NATIVE("historyUrl", n_history_url, 1);
    NATIVE("location", n_location, 0);
    NATIVE("referrer", n_referrer, 0);
    NATIVE("resolve", n_resolve, 2);
    NATIVE("ua", n_ua, 0);
    NATIVE("screen", n_screen, 0);
    NATIVE("matchMedia", n_match_media, 1);
    NATIVE("perfNow", n_perf_now, 0);
    NATIVE("random", n_random, 1);
    NATIVE("digest", n_digest, 2);
    NATIVE("hmac", n_hmac, 3);
    NATIVE("utf8Encode", n_utf8_encode, 1);
    NATIVE("utf8Decode", n_utf8_decode, 1);
    NATIVE("storageRead", n_storage_read, 0);
    NATIVE("storageWrite", n_storage_write, 1);
    NATIVE("title", n_title, 1);
    NATIVE("tzOffset", n_tz_offset, 1);
    NATIVE("evalScript", n_eval_script, 2);
    NATIVE("formSubmit", n_form_submit, 2);
    JS_SetPropertyStr(ctx, gx, "zoom", JS_NewFloat64(ctx, p->zoom));
    web_lock();
    js_dom_init(jp, gx);
    web_unlock();
    js_net_init(jp, gx);
    js_canvas_init(jp, gx);
    JS_FreeValue(ctx, gx);

    JSValue r = JS_Eval(ctx, g_js_prelude, g_js_prelude_len, "glyphex:prelude", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        js_log_exception(jp, "the prelude");
        JS_FreeValue(ctx, global);
        js_page_free(p);
        return;
    }
    JS_FreeValue(ctx, r);
    if (!JS_IsObject(jp->protos)) jp->protos = JS_GetPropertyStr(ctx, global, "__protos");
    jp->dispatch = JS_GetPropertyStr(ctx, global, "__dispatch");
    jp->run_timer = JS_GetPropertyStr(ctx, global, "__runTimer");
    JS_FreeValue(ctx, global);
    uint32_t t1 = js_now();

    /* the page's scripts, in document order */
    struct node *list[512];
    int n = 0;
    web_lock();
    collect_scripts(p->dom->doc, list, &n, 512);
    int ran = 0;
    for (int pass = 0; pass < 3 && !p->cancel; pass++) {
        for (int i = 0; i < n && !p->cancel; i++) {
            struct node *s = list[i];
            if (s->flags & NF_SCRIPT_RAN) continue;
            const char *ty = node_attr(s, "type");
            bool module = ty && ci_str(ty, "module");
            bool async = node_attr(s, "async") != NULL && node_attr(s, "src");
            bool defer = (node_attr(s, "defer") != NULL && node_attr(s, "src")) || module;
            int want = async ? 2 : defer ? 1 : 0;
            if (want != pass) continue;
            js_run_script_node(jp, s);
            web_unlock();
            run_jobs(jp);
            web_lock();
            ran++;
            if (pass == 0 && i + 1 < n) {
                /* DOMContentLoaded comes after pass 1 */
            }
        }
        if (pass == 1) {
            web_unlock();
            set_ready_state(jp, "interactive");
            dispatch_on(jp, "document", "DOMContentLoaded");
            run_jobs(jp);
            web_lock();
        }
    }
    web_unlock();
    set_ready_state(jp, "complete");
    dispatch_on(jp, "window", "load");
    jp->loaded = true;
    run_jobs(jp);
    LOGI("scripts: %d run in %lu ms (prelude %lu ms), %d error(s)", ran, (unsigned long)(js_now() - t1),
         (unsigned long)(t1 - t0), jp->errors);
}

/* ------------------------------------------------------------ UI events */

bool js_post_ui(struct web_page *p, int type, int x, int y, int ctl, const char *value)
{
    struct js_page *jp = p->js;
    if (!jp) return false;
    web_lock();
    int next = (jp->uiq_tail + 1) % 16;
    bool ok = next != jp->uiq_head;
    if (ok) {
        struct js_ui_ev *e = &jp->uiq[jp->uiq_tail];
        memset(e, 0, sizeof(*e));
        e->type = type; e->x = x; e->y = y; e->ctl = ctl;
        if (value) snprintf(e->value, sizeof(e->value), "%s", value);
        jp->uiq_tail = next;
    }
    web_unlock();
#ifndef GLYPHEX_SIM
    if (ok && jp->ui_sem) xSemaphoreGive((SemaphoreHandle_t)jp->ui_sem);
#endif
    return ok;
}

static JSValue mouse_init(JSContext *ctx, struct js_page *jp, int x, int y)
{
    JSValue o = JS_NewObject(ctx);
    float z = jp->p->zoom > 0 ? jp->p->zoom : 1;
    JS_SetPropertyStr(ctx, o, "clientX", JS_NewFloat64(ctx, x / z));
    JS_SetPropertyStr(ctx, o, "clientY", JS_NewFloat64(ctx, y / z));
    JS_SetPropertyStr(ctx, o, "bubbles", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "cancelable", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "button", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, o, "detail", JS_NewInt32(ctx, 1));
    return o;
}

static void ui_event(struct js_page *jp, const struct js_ui_ev *e)
{
    JSContext *ctx = jp->ctx;
    struct web_page *p = jp->p;
    jp->last_activity_ms = js_now();
    if (e->type == JUI_CLICK) {
        web_lock();
        struct node *t = layout_node_at(p->lay, e->x, e->y);
        if (!t) t = p->dom->body;
        JSValue w = js_wrap(jp, t);
        bool ok = true;
        static const char *const seq[] = { "pointerdown", "mousedown", "pointerup", "mouseup", "click" };
        for (int i = 0; i < 5; i++) {
            JSValue init = mouse_init(ctx, jp, e->x, e->y);
            JSValue r = js_call_dispatch(jp, w, seq[i], init);
            JS_FreeValue(ctx, init);
            if (i == 4) ok = JS_ToBool(ctx, r);
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, w);
        /* default action of a <button type=submit> inside a form: submit through the page */
        bool handled_submit = false;
        if (ok && !p->nav_url[0]) {
            for (struct node *b = t; b && b->type == N_ELEM; b = b->parent) {
                bool sub = (node_is(b, "button") && (!node_attr(b, "type") || ci_eq(node_attr(b, "type"), "submit"))) ||
                           (node_is(b, "input") && (ci_eq(node_attr(b, "type"), "submit") || ci_eq(node_attr(b, "type"), "image")));
                if (!sub) continue;
                struct node *f = b;
                while (f && !node_is(f, "form")) f = f->parent;
                if (!f) break;
                JSValue fw = js_wrap(jp, f), sw = js_wrap(jp, b);
                JSValue g = JS_GetGlobalObject(ctx);
                JSValue fn = JS_GetPropertyStr(ctx, g, "__requestSubmit");
                JSValue args[2] = { fw, sw };
                JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
                if (JS_IsException(r)) js_log_exception(jp, "submit");
                JS_FreeValue(ctx, r);
                JS_FreeValue(ctx, fn);
                JS_FreeValue(ctx, g);
                JS_FreeValue(ctx, fw);
                JS_FreeValue(ctx, sw);
                handled_submit = true;
                break;
            }
        }
        web_unlock();
        run_jobs(jp);
        p->click_result = (ok && !handled_submit && !p->nav_url[0]) ? 1 : 2;
        page_notify(p, "clicked");
    } else if (e->type == JUI_CHANGE || e->type == JUI_INPUT) {
        web_lock();
        struct node *n = e->ctl >= 0 && e->ctl < p->nforms ? p->forms[e->ctl].node : NULL;
        if (n) {
            JSValue w = js_wrap(jp, n);
            JSValue init = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, init, "bubbles", JS_TRUE);
            /* js_call_dispatch borrows init (it does not take ownership): the
             * JS_DupValue here leaked one object per edited form field, and
             * QuickJS's leak check then stopped the system when the page
             * closed (0.6.1 kernel panic after typing on Anna's Archive) */
            JSValue r = js_call_dispatch(jp, w, "input", init);
            JS_FreeValue(ctx, r);
            r = js_call_dispatch(jp, w, "change", init);
            JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, init);
            JS_FreeValue(ctx, w);
        }
        web_unlock();
        run_jobs(jp);
    } else if (e->type == JUI_SUBMIT) {
        web_lock();
        struct form_ctl *f = e->ctl >= 0 && e->ctl < p->nforms ? &p->forms[e->ctl] : NULL;
        if (f && f->form) {
            JSValue fw = js_wrap(jp, f->form), sw = js_wrap(jp, f->node);
            JSValue g = JS_GetGlobalObject(ctx);
            JSValue fn = JS_GetPropertyStr(ctx, g, "__requestSubmit");
            JSValue args[2] = { fw, sw };
            JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
            if (JS_IsException(r)) js_log_exception(jp, "submit");
            JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, fn);
            JS_FreeValue(ctx, g);
            JS_FreeValue(ctx, fw);
            JS_FreeValue(ctx, sw);
        }
        web_unlock();
        run_jobs(jp);
    }
}

/* ------------------------------------------------------------ the loop */

void js_page_loop(struct web_page *p, uint32_t max_ms)
{
    struct js_page *jp = p->js;
    if (!jp) return;
    uint32_t t0 = js_now();
    uint32_t quiet_since = js_now();
    while (!p->cancel) {
        bool busy = false;
        /* the user's taps and edits */
        while (jp->uiq_head != jp->uiq_tail && !p->cancel) {
            struct js_ui_ev e = jp->uiq[jp->uiq_head];
            jp->uiq_head = (jp->uiq_head + 1) % 16;
            ui_event(jp, &e);
            busy = true;
        }
        uint32_t next = run_timers(jp);
        run_jobs(jp);
        js_net_pump(jp, &busy);
        run_jobs(jp);
        /* MutationObserver callbacks (records are coarse: "something changed") */
        if (jp->mutated && js_now() - jp->mutation_ms > 50) {
            jp->mutated = false;
            jp->mutation_ms = js_now();
            JSValue g = JS_GetGlobalObject(jp->ctx);
            JSValue f = JS_GetPropertyStr(jp->ctx, g, "__flushMutations");
            web_lock();
            JSValue r = JS_Call(jp->ctx, f, JS_UNDEFINED, 0, NULL);
            web_unlock();
            if (JS_IsException(r)) js_log_exception(jp, "a MutationObserver");
            JS_FreeValue(jp->ctx, r);
            JS_FreeValue(jp->ctx, f);
            JS_FreeValue(jp->ctx, g);
            run_jobs(jp);
        }
        /* DOM changed: restyle + relayout, at most twice a second */
        uint32_t now = js_now();
        if (jp->dirty && (now - jp->last_layout_ms > 500 || now - jp->dirty_ms > 1500)) {
            jp->dirty = false;
            jp->restyle = false;
            jp->last_layout_ms = now;
            page_restyle_layout(p);
        }
        if (busy) quiet_since = now;
        if (max_ms && now - t0 >= max_ms) break;
        if (max_ms && !busy && next == UINT32_MAX && !jp->dirty && !jp->ws && !jp->reqs) break;   /* idle */
        if (max_ms && !busy && now - quiet_since > 3000 && (next == UINT32_MAX || next > 2000) && !jp->ws && !jp->reqs &&
            !jp->dirty) break;
        uint32_t wait = next;
        if (jp->dirty) wait = wait < 300 ? wait : 300;
        if (jp->ws || jp->reqs) wait = wait < 30 ? wait : 30;
        if (busy) wait = 0;
        if (wait == UINT32_MAX) wait = max_ms ? 100 : 60000;
        if (max_ms) {                                    /* never sleep past the budget */
            uint32_t left = max_ms - (js_now() - t0);
            if ((int32_t)left <= 0) break;
            if (wait > left) wait = left;
        }
        if (wait > 0) js_sleep(jp, wait > 60000 ? 60000 : wait);
    }
}

void js_page_free(struct web_page *p)
{
    struct js_page *jp = p->js;
    if (!jp) return;
    JSContext *ctx = jp->ctx;
    while (jp->timers) { struct js_timer *t = jp->timers; jp->timers = t->next; timer_free(jp, t); }
    js_net_free(jp);
    js_canvas_free(jp);
    js_dom_free(jp);
    JS_FreeValue(ctx, jp->protos);
    JS_FreeValue(ctx, jp->dispatch);
    JS_FreeValue(ctx, jp->run_timer);
    buf_free(&jp->doc_write);
    JS_FreeContext(ctx);
    JS_FreeRuntime(jp->rt);
#ifndef GLYPHEX_SIM
    if (jp->ui_sem) vSemaphoreDelete((SemaphoreHandle_t)jp->ui_sem);
#endif
    free(jp);
    p->js = NULL;
}
