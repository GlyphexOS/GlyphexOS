/*
 * GlyphexOS web engine: JavaScript (QuickJS) - internal interfaces.
 *
 *   js.c         runtime per page, scripts, timers, the event loop, window
 *                natives (storage, crypto, navigation, console)
 *   js_dom.c     DOM nodes (Node / Element / Document natives)
 *   js_net.c     fetch / XMLHttpRequest / Image loading, WebSocket, cookies
 *   js_canvas.c  <canvas> 2D context (RGBA, anti-aliased paths, text, PNG)
 *   js_prelude.js  the Web API surface written in JavaScript on top of the
 *                natives (EventTarget, events, URL, TextEncoder, fetch,
 *                XMLHttpRequest, WebSocket, storage, navigator, ...)
 *
 * One QuickJS runtime per page, used only by the page's own task (the
 * loader task keeps running the event loop while the page is open). The UI
 * talks to it through a small queue (clicks, form changes, submits).
 * Everything the page's scripts do to the DOM happens under web_lock().
 */
#ifndef GLYPHEX_WEB_JS_INTERNAL_H
#define GLYPHEX_WEB_JS_INTERNAL_H

#include "web_internal.h"
#include "quickjs.h"

#define JS_MAX_TIMERS 512

struct js_timer {
    int id;
    uint32_t due, interval;     /* ms (uptime) */
    bool repeat, raf;
    JSValue fn;                 /* function or string */
    JSValue args;               /* array or undefined */
    struct js_timer *next;
};

struct js_req {
    int id;
    char *url, *method, *headers, *content_type;
    char *body;
    size_t body_len;
    bool image, sync, no_redirect, no_cookies;
    JSValue cb;                 /* cb(status, url, headers, body ArrayBuffer, error) */
    struct js_req *next;
};

struct js_ws {
    int id;
    struct conn *c;
    char url[1024];
    int state;                  /* 0 connecting, 1 open, 2 closing, 3 closed */
    struct buf rx;              /* unparsed bytes */
    struct buf frag;            /* fragmented message being assembled */
    int frag_op;
    JSValue cb;                 /* cb(kind, data, code, reason) */
    struct js_ws *next;
};

enum { JUI_CLICK = 1, JUI_CHANGE, JUI_SUBMIT, JUI_INPUT, JUI_KEY };
struct js_ui_ev { int type; int x, y, ctl; char value[256]; };

struct canvas;

struct js_page {
    JSRuntime *rt;
    JSContext *ctx;
    struct web_page *p;
    JSClassID node_class, ctx2d_class;
    JSValue *wrap;              /* node wrappers: node->jsidx - 1 */
    int nwrap, capwrap;
    JSValue protos;             /* prelude: tag -> prototype ("*" default, "#text", "#document", ...) */
    JSValue dispatch;           /* prelude: __dispatch(target, type, init) -> true if not prevented */
    JSValue run_timer;          /* prelude: __runTimer(fn, args) */
    struct js_timer *timers;
    int ntimers, next_timer;
    struct js_req *reqs;
    int next_req;
    struct js_ws *ws;
    int next_ws;
    struct canvas *canvases;
    struct node *current_script;
    struct buf doc_write;       /* document.write() while a script runs */
    bool dirty;                 /* DOM changed: restyle + relayout */
    bool restyle;
    bool mutated;               /* DOM changed since the last MutationObserver flush */
    uint32_t mutation_ms;
    uint32_t dirty_ms, last_layout_ms, last_activity_ms, started_ms;
    uint32_t job_start;         /* interrupt: run time of the current job */
    bool interrupted;
    int errors;
    /* UI events (the UI task posts, the page task runs) */
    struct js_ui_ev uiq[16];
    volatile int uiq_head, uiq_tail;
    void *ui_sem;               /* FreeRTOS semaphore the loop sleeps on */
    bool loaded;                /* "load" fired */
    char origin[300];
    struct node *pending[64];   /* scripts / style sheets / images inserted by scripts, run from the loop */
    int npending;
};

/* js.c */
uint32_t js_now(void);
void js_log_exception(struct js_page *jp, const char *where);
void js_mark_dirty(struct js_page *jp, bool restyle);
struct js_page *js_of(JSContext *ctx);
JSValue js_call_dispatch(struct js_page *jp, JSValue target, const char *type, JSValue init);
void js_set_navigation(struct js_page *jp, const char *url, const char *method, const char *body, size_t body_len,
                       const char *content_type, bool replace);

int  gx_js_tz_offset_minutes(int64_t unix_seconds);
uint8_t *js_bytes_of(JSContext *ctx, JSValueConst v, size_t *len, bool *must_free);
void js_run_script_node(struct js_page *jp, struct node *n);   /* web_lock held */

/* js_dom.c */
void js_dom_init(struct js_page *jp, JSValue global);
JSValue js_wrap(struct js_page *jp, struct node *n);          /* new reference; JS_NULL for NULL */
struct node *js_node(struct js_page *jp, JSValueConst v);      /* NULL if not a node */
void js_dom_free(struct js_page *jp);
void js_flush_doc_write(struct js_page *jp);
void js_run_pending(struct js_page *jp);                      /* inserted scripts etc. (loop) */

/* js_net.c */
void js_net_init(struct js_page *jp, JSValue global);
void js_net_pump(struct js_page *jp, bool *busy);              /* run queued requests, poll sockets */
void js_net_free(struct js_page *jp);
int  js_load_image(struct js_page *jp, struct node *img);

/* js_canvas.c */
void js_canvas_init(struct js_page *jp, JSValue global);
void js_canvas_free(struct js_page *jp);

/* random bytes (net.c's DRBG) */
int  net_random(void *buf, size_t n);

/* the prelude (generated from js_prelude.js) */
extern const char g_js_prelude[];
extern const unsigned g_js_prelude_len;

#endif
