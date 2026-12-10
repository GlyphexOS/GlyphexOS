/*
 * GlyphexOS web engine: pages.
 *
 * web_open() starts a loader task that fetches the document, then its style
 * sheets, computes styles, lays out (state READY: the UI can draw text),
 * then fetches images - those nearest the top first - and lays out again
 * when images without a size in the markup arrived (state DONE). Each step
 * sends a "web" event (key: "progress", "ready", "images", "layout",
 * "done", "error", "download") to the packages.
 *
 * All access to a page's layout, images and form values from the UI goes
 * through web_lock(), as does the layout itself (the font caches are shared).
 * In gxsim pages load synchronously in the caller.
 */
#define LOG_TAG "web"
#include "web_internal.h"
#include "js_internal.h"
#include <glyphex/gfx.h>
#include <glyphex/paths.h>
#include <glyphex/runtime.h>
#include <glyphex/native.h>

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef GLYPHEX_SIM
#include <sys/time.h>
#define LOGI(...) (fprintf(stderr, "[web] " __VA_ARGS__), fputc('\n', stderr))
#define LOGW LOGI
static uint32_t now_ms(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000); }
void web_lock(void) {}
void web_unlock(void) {}
#else
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>
#include "FreeRTOS.h"
#include "task.h"
static uint32_t now_ms(void) { return uptime_ms(); }
static kmutex_t wlock;
static bool wlock_init;
void web_lock(void) { if (!wlock_init) { kmutex_init(&wlock); wlock_init = true; } kmutex_lock(&wlock); }
void web_unlock(void) { kmutex_unlock(&wlock); }
#endif

extern int g_html_scripts;

#define MAX_CSS_BYTES   (4u << 20)
#define MAX_SHEETS      40
#define MAX_IMAGES      80

void web_init(void)
{
#ifndef GLYPHEX_SIM
    web_lock(); web_unlock();
#endif
    adblock_init();
}

void page_notify(struct web_page *p, const char *what)
{
    struct gx_event ev = { .type = GXE_WEB, .id = p->id };
    snprintf(ev.key, sizeof(ev.key), "%s", what);
#ifndef GLYPHEX_SIM
    ev.time = uptime_ms();
#endif
    session_broadcast(&ev);
}

struct web_image *page_image(struct web_page *p, const char *url)
{
    for (struct web_image *i = p->images; i; i = i->next) if (!strcmp(i->url, url)) return i;
    if (p->nimages >= MAX_IMAGES * 2) return NULL;
    struct web_image *im = calloc(1, sizeof(*im));
    if (!im) return NULL;
    im->url = strdup(url);
    /* append (keeps document order) */
    struct web_image **pp = &p->images;
    while (*pp) pp = &(*pp)->next;
    *pp = im;
    p->nimages++;
    return im;
}

/* ------------------------------------------------------------ loading */

static void progress(void *ctx, size_t got, size_t total)
{
    struct web_page *p = ctx;
    static uint32_t last;
    p->bytes = got;
    (void)total;
    if (now_ms() - last > 700) { last = now_ms(); page_notify(p, "progress"); }
}

struct sheet_ctx { struct web_page *p; int depth; size_t bytes; char host[256]; };

static void add_sheet(struct web_page *p, struct sheet *s)
{
    if (!s || p->nsheets >= MAX_SHEETS + 4) return;
    struct sheet **ns = realloc(p->sheets, sizeof(*ns) * (size_t)(p->nsheets + 1));
    if (!ns) return;
    p->sheets = ns;
    p->sheets[p->nsheets++] = s;
}

static void fetch_css(struct sheet_ctx *sc, const char *url);

static void import_cb(void *ctx, const char *url)
{
    struct sheet_ctx *sc = ctx;
    if (sc->depth >= 2) return;
    sc->depth++;
    fetch_css(sc, url);
    sc->depth--;
}

static void fetch_css(struct sheet_ctx *sc, const char *url)
{
    struct web_page *p = sc->p;
    if (p->cancel || p->nsheets >= MAX_SHEETS || sc->bytes > MAX_CSS_BYTES) return;
    if (p->opt.adblock && adblock_url_blocked(url, sc->host)) { p->blocked++; return; }
    struct http_req rq = { .url = url, .accept = "text/css,*/*;q=0.1", .referer = p->url, .top_host = sc->host,
                           .cancel = &p->cancel, .max_bytes = 2u << 20 };
    struct http_resp rs;
    if (http_fetch(&rq, &rs) == 0 && rs.status == 200 && rs.body) {
        sc->bytes += rs.len;
        size_t cl;
        char *u8 = charset_to_utf8(rs.charset, rs.body, rs.len, &cl);
        struct sheet *s = css_parse(p->dom, u8 ? u8 : rs.body, u8 ? cl : rs.len, rs.url, ORIGIN_AUTHOR, p->css_vw, p->css_vh, import_cb, sc);
        free(u8);
        add_sheet(p, s);
    } else LOGW("style sheet %s: %s", url, rs.error[0] ? rs.error : "not loaded");
    http_resp_free(&rs);
}

__attribute__((noinline)) static void link_sheet(struct web_page *p, struct node *k, struct sheet_ctx *sc)
{
    const char *rel = node_attr(k, "rel"), *href = node_attr(k, "href");
    if (rel && href && ci_str(rel, "stylesheet") && !ci_str(rel, "alternate") &&
        css_media_matches(node_attr(k, "media"), p->css_vw, p->css_vh)) {
        char u[2048];
        url_resolve(p->dom->base, href, u, sizeof(u));
        fetch_css(sc, u);
    }
}

static void collect_styles(struct web_page *p, struct node *n, struct sheet_ctx *sc)
{
    for (struct node *k = n->first; k && !p->cancel; k = k->next) {
        if (k->type != N_ELEM) continue;
        if (node_is(k, "link")) { link_sheet(p, k, sc); continue; }
        if (node_is(k, "style")) {
            if (!css_media_matches(node_attr(k, "media"), p->css_vw, p->css_vh)) continue;
            struct buf b = { 0 };
            node_text(k, &b);
            if (b.len) add_sheet(p, css_parse(p->dom, b.p, b.len, p->dom->base, ORIGIN_AUTHOR, p->css_vw, p->css_vh, import_cb, sc));
            buf_free(&b);
            continue;
        }
        if (node_is(k, "template") || node_is(k, "svg")) continue;
        collect_styles(p, k, sc);
    }
}

/* ---- for scripts (js*.c) */

void page_add_style_text(struct web_page *p, const char *css, size_t n)
{
    if (!p->dom) return;
    struct sheet_ctx sc = { .p = p };
    url_host(p->url, sc.host, sizeof(sc.host));
    add_sheet(p, css_parse(p->dom, css, n, p->dom->base, ORIGIN_AUTHOR, p->css_vw, p->css_vh, import_cb, &sc));
}

void page_add_style_url(struct web_page *p, const char *url)
{
    if (!p->dom) return;
    struct sheet_ctx sc = { .p = p };
    url_host(p->url, sc.host, sizeof(sc.host));
    fetch_css(&sc, url);
}

static void load_images(struct web_page *p, const char *host);
static void do_layout(struct web_page *p);

void page_restyle_layout(struct web_page *p)
{
    if (!p->dom || p->cancel) return;
    uint32_t t0 = now_ms();
    web_lock();
    dom_index_siblings(p->dom->doc);
    css_compute(p->dom, p->sheets, p->nsheets, p->css_vw, p->css_vh, !p->opt.light && !p->opt.reader);
    snprintf(p->title, sizeof(p->title), "%s", p->dom->title);
    web_unlock();
    uint32_t t1 = now_ms();
    do_layout(p);
    if (now_ms() - t0 > 500)
        LOGI("restyle after script changes: styles %lu ms, layout %lu ms", (unsigned long)(t1 - t0), (unsigned long)(now_ms() - t1));
    page_notify(p, "layout");
    if (p->state >= WEB_READY && p->opt.images) {
        char host[256];
        url_host(p->url, host, sizeof(host));
        load_images(p, host);
    }
}

static bool is_html(const char *ct, const char *body, size_t len)
{
    if (!ct[0] || !strcmp(ct, "application/octet-stream")) {
        for (size_t i = 0; i < len && i < 512; i++) {
            if (isspace((unsigned char)body[i])) continue;
            return body[i] == '<';
        }
        return false;
    }
    return strstr(ct, "html") || strstr(ct, "xml") || !strcmp(ct, "text/plain");
}

static bool is_download(struct web_page *p)
{
    const char *ct = p->doc.content_type;
    if (p->doc.filename[0]) {
        const char *ext = strrchr(p->doc.filename, '.');
        if (ext && (ci_eq(ext, ".html") || ci_eq(ext, ".htm"))) return false;
        return true;
    }
    if (!ct[0]) return false;
    if (strstr(ct, "html") || !strncmp(ct, "text/", 5) || !strncmp(ct, "image/", 6)) return false;
    if (strstr(ct, "xml") && !strstr(ct, "epub")) return false;
    return true;
}

/* <meta charset> prescan for bodies served without a charset */
static void sniff_charset(const char *b, size_t n, char *out, size_t on)
{
    size_t lim = n < 4096 ? n : 4096;
    for (size_t i = 0; i + 8 < lim; i++) {
        if (!ci_eqn(b + i, "charset=", 8)) continue;
        const char *v = b + i + 8;
        if (*v == '"' || *v == '\'') v++;
        size_t k = 0;
        while (k + 1 < on && v + k < b + lim && (isalnum((unsigned char)v[k]) || v[k] == '-' || v[k] == '_')) { out[k] = v[k]; k++; }
        out[k] = 0;
        return;
    }
}

static void escape_html(struct buf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '<') buf_adds(b, "&lt;"); else if (c == '&') buf_adds(b, "&amp;"); else if (c == '>') buf_adds(b, "&gt;"); else buf_addc(b, c);
    }
}

#ifdef GLYPHEX_SIM
#include <stdlib.h>
static void dump_layout(const struct layout *l)
{
    if (!getenv("GXWEB_DUMP")) return;
    fprintf(stderr, "---- layout: %d items, height %d\n", l->nitems, l->height);
    for (int i = 0; i < l->nitems; i++) {
        const struct ditem *d = &l->items[i];
        static const char *k[] = { "rect", "border", "text", "image", "control", "marker", "rule" };
        fprintf(stderr, "%5d %-7s x=%4d y=%6d w=%5d h=%5d g=%3d clip=%d %.*s\n", i, k[d->kind], d->x, d->y, d->w, d->h, d->gray,
                d->clip, d->kind == DI_TEXT ? (int)(d->u.text.n > 60 ? 60 : d->u.text.n) : 0, d->kind == DI_TEXT ? d->u.text.s : "");
    }
}
#endif

static void do_layout(struct web_page *p)
{
    web_lock();
    struct layout *nl = layout_page(p);
#ifdef GLYPHEX_SIM
    if (nl) dump_layout(nl);
#endif
    struct layout *old = p->lay;
    p->lay = nl;
    p->layouts++;
    layout_free(old);
    web_unlock();
}

static void find_refresh(struct web_page *p)
{
    struct node *stack[256];
    int sp = 0;
    stack[sp++] = p->dom->doc;
    while (sp) {
        struct node *n = stack[--sp];
        if (node_is(n, "meta") && ci_eq(node_attr(n, "http-equiv"), "refresh")) {
            const char *c = node_attr(n, "content");
            if (c && atoi(c) <= 5) {
                const char *u = ci_str(c, "url=");
                if (u) {
                    u += 4;
                    while (*u == '\'' || *u == '"' || *u == ' ') u++;
                    char t[2048];
                    snprintf(t, sizeof(t), "%s", u);
                    t[strcspn(t, "'\"")] = 0;
                    url_resolve(p->dom->base, t, p->refresh, sizeof(p->refresh));
                    if (!strcmp(p->refresh, p->url)) p->refresh[0] = 0;
                }
            }
            return;
        }
        for (struct node *k = n->first; k && sp < 256; k = k->next) if (k->type == N_ELEM) stack[sp++] = k;
        if (node_is(n, "body")) continue;
    }
}

static int cmp_img_y(const void *a, const void *b)
{
    const struct ditem *x = *(const struct ditem *const *)a, *y = *(const struct ditem *const *)b;
    return x->y - y->y;
}

static void load_images(struct web_page *p, const char *host)
{
    if (!p->opt.images || p->cancel) return;
    /* order: by first position in the layout */
    web_lock();
    int n = 0;
    struct ditem **order = p->lay ? malloc(sizeof(*order) * (size_t)(p->lay->nitems + 1)) : NULL;
    if (order) for (int i = 0; i < p->lay->nitems; i++) if (p->lay->items[i].kind == DI_IMAGE) order[n++] = &p->lay->items[i];
    if (order && n) qsort(order, (size_t)n, sizeof(*order), cmp_img_y);
    struct web_image *list[MAX_IMAGES];
    int nl = 0;
    for (int i = 0; i < n && nl < MAX_IMAGES; i++) {
        struct web_image *im = order[i]->u.image.im;
        bool dup = false;
        for (int k = 0; k < nl; k++) if (list[k] == im) dup = true;
        if (!dup && !im->requested) list[nl++] = im;
    }
    /* images the layout skipped because their size was unknown (no box yet) */
    for (struct web_image *im = p->images; im && nl < MAX_IMAGES; im = im->next) {
        bool dup = false;
        for (int k = 0; k < nl; k++) if (list[k] == im) dup = true;
        if (!dup && !im->requested && im->unsized) list[nl++] = im;
    }
    free(order);
    web_unlock();
    int since_relayout = 0, since_notify = 0;
    bool need_relayout = false;
    uint32_t last = now_ms();
    for (int i = 0; i < nl && !p->cancel; i++) {
        struct web_image *im = list[i];
        im->requested = true;
        if (p->opt.adblock && adblock_url_blocked(im->url, host)) { im->failed = true; p->blocked++; continue; }
        const char *ext = strrchr(im->url, '.');
        if (ext && (ci_eqn(ext, ".svg", 4))) { im->failed = im->svg = true; continue; }
        struct http_req rq = { .url = im->url, .accept = "image/jpeg,image/png,image/gif,image/*;q=0.8,*/*;q=0.5",
                               .referer = p->url, .top_host = host, .cancel = &p->cancel, .max_bytes = 6u << 20 };
        struct http_resp rs;
        struct gfx_image *img = NULL;
        if (http_fetch(&rq, &rs) == 0 && rs.status == 200 && rs.len) {
            p->bytes += rs.len;
            char err[96];
            img = gfx_image_decode(rs.body, rs.len, err, sizeof(err));
        }
        http_resp_free(&rs);
        if (!img) { im->failed = true; p->images_failed++; continue; }
        int nat_w = img->w, nat_h = img->h;
        /* keep memory in check: nothing needs more than the screen width */
        int maxw = im->want_w > 0 ? im->want_w : p->width;
        if (maxw > p->width) maxw = p->width;
        if (img->w > maxw * 3 / 2 && maxw > 16) {
            struct gfx_image *s = gfx_image_fit(img, maxw, img->h * maxw / img->w + 1);
            if (s) { gfx_image_free(img); img = s; }
        }
        web_lock();
        im->img = img;
        im->nat_w = nat_w;
        im->nat_h = nat_h;
        if (im->unsized) need_relayout = true;
        web_unlock();
        p->images_loaded++;
        since_relayout++;
        since_notify++;
        if (need_relayout && (since_relayout >= 6 || now_ms() - last > 4000)) {
            do_layout(p);
            need_relayout = false;
            since_relayout = since_notify = 0;
            last = now_ms();
            page_notify(p, "layout");
        } else if (since_notify >= 4 || now_ms() - last > 2500) {
            since_notify = 0;
            last = now_ms();
            page_notify(p, "images");
        }
    }
    if (need_relayout && !p->cancel) { do_layout(p); page_notify(p, "layout"); }
    else if (since_notify) page_notify(p, "images");
}

static void load(struct web_page *p)
{
    uint32_t t0 = now_ms();
    p->started_ms = t0;
    net_init();
    adblock_init();
    p->state = WEB_LOADING;
    struct http_req rq = { .url = p->url, .method = p->opt.method, .body = p->opt.body, .body_len = p->opt.body_len,
                           .content_type = p->opt.content_type, .referer = p->opt.referer, .cancel = &p->cancel,
                           .progress = progress, .ctx = p, .max_bytes = 96u << 20 };
    char host[256];
    url_host(p->url, host, sizeof(host));
    rq.top_host = host;
    if (http_fetch(&rq, &p->doc) < 0) {
        const char *e = p->doc.error;
        if (!strncmp(e, "CERT:", 5)) { p->cert_error = true; e += 5; }
        snprintf(p->error, sizeof(p->error), "%s", e);
        p->state = WEB_ERROR;
        LOGW("%s: %s", p->url, p->error);
        page_notify(p, "error");
        return;
    }
    snprintf(p->url, sizeof(p->url), "%s", p->doc.url[0] && strcmp(p->doc.url, "data:") ? p->doc.url : p->url);
    url_host(p->url, host, sizeof(host));
    p->bytes = p->doc.len;
    if (p->cancel) { p->state = WEB_ERROR; snprintf(p->error, sizeof(p->error), "Stopped"); page_notify(p, "error"); return; }
    if (is_download(p) || (!is_html(p->doc.content_type, p->doc.body, p->doc.len) && strncmp(p->doc.content_type, "image/", 6))) {
        p->state = WEB_DOWNLOAD;
        if (!p->doc.filename[0]) {
            struct url u;
            if (url_parse(p->url, &u) == 0) {
                char *q = strchr(u.path, '?');
                if (q) *q = 0;
                const char *b = strrchr(u.path, '/');
                char *dec = url_decode_dup(b ? b + 1 : u.path, strlen(b ? b + 1 : u.path));
                snprintf(p->doc.filename, sizeof(p->doc.filename), "%s", dec && *dec ? dec : "download");
                free(dec);
            }
        }
        LOGI("%s: a file (%s, %lu bytes): download", p->url, p->doc.content_type, (unsigned long)p->doc.len);
        page_notify(p, "download");
        return;
    }
#ifdef GLYPHEX_SIM
    if (getenv("GXWEB_SAVE")) { FILE *f = fopen(getenv("GXWEB_SAVE"), "w"); if (f) { fwrite(p->doc.body, 1, p->doc.len, f); fclose(f); } }
#endif
    /* build the HTML */
    const char *html = p->doc.body;
    size_t hlen = p->doc.len;
    struct buf wrap = { 0 };
    char *conv = NULL;
    if (!strncmp(p->doc.content_type, "image/", 6)) {
        buf_printf(&wrap, "<html><body style=\"margin:0;text-align:center\"><img src=\"%s\" style=\"max-width:100%%\"></body></html>", p->url);
        html = wrap.p; hlen = wrap.len;
    } else {
        char cs[32];
        snprintf(cs, sizeof(cs), "%s", p->doc.charset);
        if (!cs[0]) sniff_charset(p->doc.body, p->doc.len, cs, sizeof(cs));
        size_t cl;
        conv = charset_to_utf8(cs, p->doc.body, p->doc.len, &cl);
        if (conv) { html = conv; hlen = cl; }
        if (!strcmp(p->doc.content_type, "text/plain")) {
            buf_adds(&wrap, "<html><body><pre style=\"white-space:pre-wrap\">");
            escape_html(&wrap, html, hlen);
            buf_adds(&wrap, "</pre></body></html>");
            html = wrap.p; hlen = wrap.len;
        }
    }
    p->state = WEB_STYLING;
    struct dom *d = html_parse(html, hlen, p->url);
    p->nscripts = g_html_scripts;
    free(conv);
    buf_free(&wrap);
    if (!d) { p->state = WEB_ERROR; snprintf(p->error, sizeof(p->error), "Out of memory"); page_notify(p, "error"); return; }
    p->dom = d;
    snprintf(p->title, sizeof(p->title), "%s", d->title);
    find_refresh(p);
    if (strncmp(p->doc.content_type, "image/", 6) == 0) {
        /* the image itself is already here */
        struct web_image *im = page_image(p, p->url);
        if (im) {
            char err[64];
            im->img = gfx_image_decode(p->doc.body, p->doc.len, err, sizeof(err));
            if (im->img) { im->nat_w = im->img->w; im->nat_h = im->img->h; im->requested = true; }
        }
    }
    p->needs_js = page_looks_js_only(d, p->nscripts);
    p->css_vw = (float)p->width / p->zoom;
    p->css_vh = (float)p->height / p->zoom;
    struct sheet_ctx sc = { .p = p };
    snprintf(sc.host, sizeof(sc.host), "%s", host);
    add_sheet(p, css_parse(d, g_ua_css, strlen(g_ua_css), p->url, ORIGIN_UA, p->css_vw, p->css_vh, NULL, NULL));
    bool adb = p->opt.adblock && adblock_site_enabled(host);
    p->opt.adblock = adb;
    if (adb) {
        p->blocked += adblock_hide_frames(d, host);
        char *css = adblock_css(host);
        if (css) { add_sheet(p, css_parse(d, css, strlen(css), p->url, ORIGIN_USER, p->css_vw, p->css_vh, NULL, NULL)); free(css); }
    }
    bool author = !p->opt.light && !p->opt.reader;
    if (p->opt.reader) {
        p->reader_ok = reader_extract(d) == 0;
        add_sheet(p, css_parse(d, g_reader_css, strlen(g_reader_css), p->url, ORIGIN_USER, p->css_vw, p->css_vh, NULL, NULL));
    } else {
        /* would the reader view find an article? (the UI offers it) */
        p->reader_ok = node_find(d->body, "article") != NULL || node_find(d->body, "p") != NULL;
    }
    if (author) collect_styles(p, d->doc, &sc);
    if (p->opt.light && !p->opt.reader) {
        static const char light_css[] = "body{max-width:100%;margin:8px}img{max-width:100%;height:auto}"
                                        "table{width:auto}pre{white-space:pre-wrap}";
        add_sheet(p, css_parse(d, light_css, strlen(light_css), p->url, ORIGIN_USER, p->css_vw, p->css_vh, NULL, NULL));
    }
    if (p->cancel) { p->state = WEB_ERROR; snprintf(p->error, sizeof(p->error), "Stopped"); page_notify(p, "error"); return; }
    uint32_t t1 = now_ms();
    web_lock();
    css_compute(d, p->sheets, p->nsheets, p->css_vw, p->css_vh, true);
    web_unlock();
    uint32_t t2 = now_ms();
    do_layout(p);
    /* scripts: run them before the page is shown (they may build it) */
    p->js_on = g_prefs.javascript && !p->opt.light && !p->opt.reader && strncmp(p->doc.content_type, "image/", 6) &&
               strcmp(p->doc.content_type, "text/plain");
    if (p->js_on && p->nscripts > 0 && !p->cancel) {
        js_page_start(p);
        if (p->js) {
            js_page_loop(p, 1500);
            if (p->js && p->js->dirty) { p->js->dirty = false; page_restyle_layout(p); }
        }
    }
    p->ready_ms = now_ms();
    p->state = WEB_READY;
    LOGI("%s: %lu bytes, %d elements, %d style sheets, %d scripts %s; styles %lu ms, layout %lu ms, ready after %lu ms",
         p->url, (unsigned long)p->doc.len, d->nelems, p->nsheets, p->nscripts, p->js ? "running" : "not run", (unsigned long)(t2 - t1),
         (unsigned long)(p->ready_ms - t2), (unsigned long)(p->ready_ms - t0));
    page_notify(p, "ready");
    load_images(p, host);
    p->state = WEB_DONE;
    page_notify(p, "done");
    cookies_save();
}

static void page_free(struct web_page *p)
{
    js_page_free(p);
    free(p->nav_body);
    layout_free(p->lay);
    for (int i = 0; i < p->nsheets; i++) css_sheet_free(p->sheets[i]);
    free(p->sheets);
    for (struct web_image *im = p->images; im;) {
        struct web_image *n = im->next;
        if (im->scaled && im->scaled != im->img) gfx_image_free(im->scaled);
        if (im->img) gfx_image_free(im->img);
        free(im->url);
        free(im);
        im = n;
    }
    for (int i = 0; i < p->nforms; i++) free(p->forms[i].value);
    free(p->forms);
    dom_free(p->dom);
    http_resp_free(&p->doc);
    free((void *)p->opt.body);
    free((void *)p->opt.content_type);
    free((void *)p->opt.referer);
    free((void *)p->opt.method);
    free(p);
}

#ifndef GLYPHEX_SIM
static void loader_task(void *arg)
{
    struct web_page *p = arg;
    load(p);
    if (p->js && !p->cancel) js_page_loop(p, 0);      /* scripts keep running until the page closes */
    js_page_free(p);
    web_lock();
    p->running = false;
    bool closing = p->closing;
    web_unlock();
    if (closing) page_free(p);
    vTaskDelete(NULL);
}
#endif

struct web_page *web_open(const char *url, const struct web_open_opts *o, void *owner, int id)
{
    struct web_page *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->id = id;
    p->owner = owner;
    p->opt = *o;
    p->opt.body = o->body ? memcpy(malloc(o->body_len + 1), o->body, o->body_len + 1) : NULL;
    p->opt.content_type = o->content_type ? strdup(o->content_type) : NULL;
    p->opt.referer = o->referer ? strdup(o->referer) : NULL;
    p->opt.method = o->method ? strdup(o->method) : NULL;
    p->width = o->width > 100 ? o->width : 1072;
    p->height = o->height > 100 ? o->height : 1200;
    p->zoom = o->zoom > 0.5f ? o->zoom : 2.5f;
    snprintf(p->url, sizeof(p->url), "%s", url);
    p->running = true;
#ifdef GLYPHEX_SIM
    load(p);
    if (p->js) js_page_loop(p, getenv("GXWEB_JS_MS") ? (uint32_t)atoi(getenv("GXWEB_JS_MS")) : 6000);
    p->running = false;
#else
    /* 256 KB: QuickJS recurses on the C stack (JS_SetMaxStackSize 200 KB) */
    if (xTaskCreate(loader_task, "web", 65536, p, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        snprintf(p->error, sizeof(p->error), "Cannot start loading (out of memory)");
        p->state = WEB_ERROR;
        p->running = false;
    }
#endif
    return p;
}

void web_stop(struct web_page *p) { if (p) p->cancel = true; }

void web_close(struct web_page *p)
{
    if (!p) return;
    web_lock();
    p->cancel = true;
    bool running = p->running;
    p->closing = true;
    web_unlock();
    if (!running) page_free(p);
}

enum web_state web_state(const struct web_page *p) { return (enum web_state)p->state; }

void web_status(struct web_page *p, struct web_status *st)
{
    memset(st, 0, sizeof(*st));
    web_lock();
    st->state = (enum web_state)p->state;
    snprintf(st->url, sizeof(st->url), "%s", p->url);
    snprintf(st->title, sizeof(st->title), "%s", p->title);
    snprintf(st->error, sizeof(st->error), "%s", p->error);
    snprintf(st->content_type, sizeof(st->content_type), "%s", p->doc.content_type);
    snprintf(st->filename, sizeof(st->filename), "%s", p->doc.filename);
    snprintf(st->refresh, sizeof(st->refresh), "%s", p->refresh);
    st->bytes = p->bytes;
    st->size = p->doc.len;
    st->height = p->lay ? p->lay->height : 0;
    st->images = p->nimages;
    st->images_loaded = p->images_loaded;
    st->blocked = p->blocked;
    st->scripts = p->nscripts;
    st->forms = p->nforms;
    st->https = p->doc.https;
    st->cf_challenge = p->doc.cf_challenge;
    st->reader_ok = p->reader_ok;
    st->needs_js = p->needs_js;
    st->fixed_hidden = p->fixed_hidden;
    st->cert_error = p->cert_error;
    st->load_ms = p->ready_ms ? p->ready_ms - p->started_ms : 0;
    snprintf(st->nav_url, sizeof(st->nav_url), "%s", p->nav_url);
    snprintf(st->nav_method, sizeof(st->nav_method), "%s", p->nav_method);
    st->nav_replace = p->nav_replace;
    st->js = p->js != NULL;
    st->click_result = p->click_result;
    web_unlock();
}

void web_relayout(struct web_page *p, float zoom, int width, int height)
{
    if (!p->dom || (p->running && p->state < WEB_READY)) return;
    if (zoom > 0.5f) p->zoom = zoom;
    if (width > 100) p->width = width;
    if (height > 100) p->height = height;
    do_layout(p);
}

/* ------------------------------------------------------------ forms */

int web_form_count(struct web_page *p) { return p->nforms; }
static struct form_ctl *ctl(struct web_page *p, int i) { return i >= 0 && i < p->nforms ? &p->forms[i] : NULL; }
const char *web_form_value(struct web_page *p, int i) { struct form_ctl *f = ctl(p, i); return f && f->value ? f->value : ""; }
bool web_form_checked(struct web_page *p, int i) { struct form_ctl *f = ctl(p, i); return f && f->checked; }
int web_form_type(struct web_page *p, int i) { struct form_ctl *f = ctl(p, i); return f ? f->type : -1; }
const char *web_form_placeholder(struct web_page *p, int i) { struct form_ctl *f = ctl(p, i); const char *v = f ? node_attr(f->node, "placeholder") : NULL; return v ? v : ""; }

void web_form_set(struct web_page *p, int i, const char *v)
{
    web_lock();
    struct form_ctl *f = ctl(p, i);
    if (f) { free(f->value); f->value = strdup(v ? v : ""); }
    web_unlock();
}

void web_form_toggle(struct web_page *p, int i)
{
    web_lock();
    struct form_ctl *f = ctl(p, i);
    if (f && f->type == CT_CHECKBOX) f->checked = !f->checked;
    else if (f && f->type == CT_RADIO) {
        for (int k = 0; k < p->nforms; k++)
            if (p->forms[k].type == CT_RADIO && p->forms[k].form == f->form && f->name && p->forms[k].name && !strcmp(p->forms[k].name, f->name))
                p->forms[k].checked = false;
        f->checked = true;
    }
    web_unlock();
}

int web_form_options(struct web_page *p, int i, const char **labels, int max, int *selected)
{
    struct form_ctl *f = ctl(p, i);
    if (!f || f->type != CT_SELECT) return 0;
    int n = select_option_count(f->node);
    static char store[64][120];
    int k;
    for (k = 0; k < n && k < max && k < 64; k++) {
        const char *t = select_option_text(f->node, k, NULL);
        snprintf(store[k], sizeof(store[k]), "%s", t ? t : "");
        labels[k] = store[k];
    }
    *selected = f->selected;
    return k;
}

void web_form_select(struct web_page *p, int i, int idx)
{
    web_lock();
    struct form_ctl *f = ctl(p, i);
    if (f && f->type == CT_SELECT) f->selected = idx;
    web_unlock();
}

int web_form_submit(struct web_page *p, int i, char *url, size_t n, const char **method, char **body)
{
    struct form_ctl *sub = ctl(p, i);
    if (!sub) return -1;
    return page_form_request(p, sub->form, i, url, n, method, body);
}

int page_form_request(struct web_page *p, struct node *form, int i, char *url, size_t n, const char **method, char **body)
{
    struct form_ctl *sub = ctl(p, i);
    const char *action = form ? node_attr(form, "action") : NULL;
    if (sub && sub->node && node_attr(sub->node, "formaction")) action = node_attr(sub->node, "formaction");
    const char *m = form ? node_attr(form, "method") : NULL;
    bool post = m && ci_eq(m, "post");
    struct buf q = { 0 };
    web_lock();
    for (int k = 0; k < p->nforms; k++) {
        struct form_ctl *f = &p->forms[k];
        if (f->form != form || !f->name || !*f->name) continue;
        if (node_attr(f->node, "disabled")) continue;
        const char *v = f->value ? f->value : "";
        if (f->type == CT_CHECKBOX || f->type == CT_RADIO) { if (!f->checked) continue; }
        else if (f->type == CT_SUBMIT || f->type == CT_BUTTON || f->type == CT_RESET || f->type == CT_IMAGE_SUBMIT) {
            if (k != i || f->type != CT_SUBMIT) continue;
            if (node_is(f->node, "button")) { const char *bv = node_attr(f->node, "value"); v = bv ? bv : ""; }
        } else if (f->type == CT_SELECT) {
            select_option_text(f->node, f->selected, &v);
        } else if (f->type == CT_FILE) continue;
        if (q.len) buf_addc(&q, '&');
        url_encode(&q, f->name, true);
        buf_addc(&q, '=');
        url_encode(&q, v, true);
    }
    web_unlock();
    char target[2048];
    url_resolve(p->dom ? p->dom->base : p->url, action && *action ? action : p->url, target, sizeof(target));
    if (post) {
        snprintf(url, n, "%s", target);
        *method = "POST";
        *body = buf_cstr(&q);
    } else {
        char *h = strchr(target, '#');
        if (h) *h = 0;
        char *qm = strchr(target, '?');
        if (qm) *qm = 0;
        snprintf(url, n, "%s?%s", target, q.p ? q.p : "");
        *method = "GET";
        *body = NULL;
        buf_free(&q);
    }
    return 0;
}

/* ---- scripts and the UI */

bool web_click(struct web_page *p, int x, int y)
{
    if (!p || !p->js) return false;
    p->click_result = 0;
    p->nav_url[0] = 0;
    if (!js_post_ui(p, JUI_CLICK, x, y, -1, NULL)) return false;
#ifdef GLYPHEX_SIM
    js_page_loop(p, 1500);
#endif
    return true;
}

void web_form_changed(struct web_page *p, int ctl_i)
{
    if (p && p->js) js_post_ui(p, JUI_CHANGE, 0, 0, ctl_i, NULL);
#ifdef GLYPHEX_SIM
    if (p && p->js) js_page_loop(p, 500);
#endif
}

bool web_form_submit_js(struct web_page *p, int ctl_i)
{
    if (!p || !p->js) return false;
    p->nav_url[0] = 0;
    bool ok = js_post_ui(p, JUI_SUBMIT, 0, 0, ctl_i, NULL);
#ifdef GLYPHEX_SIM
    if (ok) js_page_loop(p, 1500);
#endif
    return ok;
}

char *web_nav_body(struct web_page *p, size_t *len, char *ctype, size_t ctn)
{
    web_lock();
    char *b = NULL;
    *len = 0;
    if (p->nav_body) { b = malloc(p->nav_body_len + 1); if (b) { memcpy(b, p->nav_body, p->nav_body_len + 1); *len = p->nav_body_len; } }
    if (ctype) snprintf(ctype, ctn, "%s", p->nav_ctype);
    web_unlock();
    return b;
}

int web_save(struct web_page *p, const char *path)
{
    if (!p->doc.body) return -1;
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *s = strrchr(dir, '/');
    if (s) {
        *s = 0;
        for (char *q = dir + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(dir, 0755); *q = '/'; }
        mkdir(dir, 0755);
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < p->doc.len) {
        ssize_t w = write(fd, p->doc.body + off, p->doc.len - off);
        if (w <= 0) { close(fd); return -1; }
        off += (size_t)w;
    }
    close(fd);
    return 0;
}

/* ------------------------------------------------------------ prefs */

void web_set_prefs(const struct web_prefs *p)
{
    bool was_private = g_prefs.private_mode;
    g_prefs = *p;
    if (!was_private && p->private_mode) cookies_save();
}
void web_get_prefs(struct web_prefs *p) { *p = g_prefs; }
void web_clear_cookies(void) { cookies_clear(); }
