/*
 * GlyphexOS web engine - internal interfaces (engine API: web.h; built into the Browser's lib/web.so).
 *
 *   net.c      HTTP/1.1 over lwIP sockets, HTTPS (mbedTLS), cookies, gzip
 *   url.c      URLs, small buffers, arena allocator, atoms, UTF-8, charsets
 *   html.c     tolerant HTML parser -> DOM
 *   css.c      CSS parser, selector matching, cascade -> computed styles
 *   layout.c   block / inline / table / flex layout -> display list
 *   paint.c    drawing the display list, hit testing, page breaks, find
 *   filter.c   ad and tracker blocking, reader view extraction
 *   page.c     page objects, the loader task, the public API
 *
 * Everything a page allocates (DOM, styles, display list) lives in its arena
 * and goes away with the page. Images are malloc'd and listed in the page.
 */
#ifndef GLYPHEX_WEB_INTERNAL_H
#define GLYPHEX_WEB_INTERNAL_H

#include "web.h"

/* URLs and host names are cut to fit fixed buffers on purpose */
#pragma GCC diagnostic ignored "-Wformat-truncation"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct tfont;
struct gfx_image;

/* ------------------------------------------------------------ memory */

struct arena_chunk;
struct arena {
    struct arena_chunk *head;
    size_t total;
};
void *ar_alloc(struct arena *a, size_t n);                   /* zeroed, 8-aligned */
char *ar_strndup(struct arena *a, const char *s, size_t n);
char *ar_strdup(struct arena *a, const char *s);
void  ar_free(struct arena *a);

struct buf { char *p; size_t len, cap; };
void buf_add(struct buf *b, const void *s, size_t n);
void buf_adds(struct buf *b, const char *s);
void buf_addc(struct buf *b, char c);
void buf_printf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_free(struct buf *b);
char *buf_cstr(struct buf *b);                               /* NUL-terminated (keeps len) */

/* atoms: interned strings, compared by pointer */
struct atoms {
    const char **slot;
    unsigned cap, n;
    struct arena *ar;
};
const char *atom(struct atoms *t, const char *s, size_t n);          /* exact */
const char *atom_lower(struct atoms *t, const char *s, size_t n);    /* ASCII lowercased */
const char *atom_find(const struct atoms *t, const char *s, size_t n);

/* ------------------------------------------------------------ text */

uint32_t u8_next(const char **s, const char *end);
int  u8_put(char *out, uint32_t cp);
/* Convert a body in a legacy charset to UTF-8 (windows-1252, iso-8859-1/15,
 * utf-16 with BOM). Returns malloc'd text or NULL if already UTF-8. */
char *charset_to_utf8(const char *charset, const char *s, size_t n, size_t *out_len);
bool  ci_eq(const char *a, const char *b);
bool  ci_eqn(const char *a, const char *b, size_t n);
const char *ci_str(const char *hay, const char *needle);
char *trim_inplace(char *s);

/* ------------------------------------------------------------ URLs */

struct url {
    char scheme[12];
    char host[256];
    int  port;
    char path[2048];           /* path + query, starts with '/' */
    char frag[256];
};
int  url_parse(const char *s, struct url *u);
void url_format(const struct url *u, bool with_frag, char *out, size_t n);
/* Resolve 'rel' against 'base' (RFC 3986). */
void url_resolve(const char *base, const char *rel, char *out, size_t n);
void url_host(const char *url, char *out, size_t n);
/* "news.bbc.co.uk" -> "bbc.co.uk" (approximate public-suffix rules). */
const char *site_of(const char *host, char *out, size_t n);
bool same_site(const char *host_a, const char *host_b);
void url_encode(struct buf *b, const char *s, bool form);
char *url_decode_dup(const char *s, size_t n);

/* ------------------------------------------------------------ network (net.c) */

struct http_req {
    const char *url;
    const char *method;          /* "GET" (default) / "POST" */
    const char *body;
    size_t      body_len;
    const char *content_type;    /* of the body */
    const char *referer;         /* sent as its origin only */
    const char *accept;
    const char *top_host;        /* host of the page (third-party cookie decisions) */
    bool        no_cookies;
    volatile bool *cancel;
    size_t      max_bytes;       /* 0 = 64 MB */
    const char *headers;         /* extra request headers ("Name: value\r\n"...), scripts' fetch/XHR */
    bool        script;          /* made by a page script (fetch/XHR): CORS-mode Sec-Fetch headers */
    bool        no_redirect;     /* fetch(..., {redirect: "manual"}) */
    void (*progress)(void *ctx, size_t got, size_t total);
    void *ctx;
};

struct http_resp {
    int    status;
    char   url[2048];            /* after redirects */
    char   content_type[96];
    char   charset[32];
    char   filename[160];        /* Content-Disposition */
    char  *body;                 /* malloc'd, NUL-terminated */
    size_t len;
    bool   https, cf_challenge;  /* Cloudflare "Just a moment..." page */
    int    redirects;
    char   error[192];
    char  *headers;              /* malloc'd "name: value\n" lines, names lowercased (scripts) */
};

void net_init(void);
int  http_fetch(const struct http_req *rq, struct http_resp *rs);
void http_resp_free(struct http_resp *rs);
/* data: URLs */
int  data_url_decode(const char *url, struct http_resp *rs);

extern struct web_prefs g_prefs;

/* document.cookie: the cookies a script on 'url' may see (no HttpOnly), malloc'd */
char *cookies_for_script(const char *url);
/* every cookie for a request to 'url' (WebSocket handshakes), malloc'd */
char *cookies_for_request(const char *url);
void cookie_store_header(const char *url, const char *set_cookie);
/* document.cookie = "..." on 'url' */
void cookie_set_from_script(const char *url, const char *line);

/* Raw connections (WebSocket): TLS or not, blocking writes, polled reads. */
struct conn;
struct conn *net_connect(const char *host, int port, bool tls, volatile bool *cancel, char *err, size_t errlen);
int  net_send(struct conn *c, const void *b, size_t n);                 /* 0 or -1 */
/* Up to n bytes within ms (0 = only what is already there): >0 bytes, 0 nothing yet, -1 closed/error */
int  net_recv(struct conn *c, void *b, size_t n, int ms);
void net_close(struct conn *c);

void cookies_load(void);
void cookies_save(void);
void cookies_clear(void);
int  cookies_count(void);

/* ------------------------------------------------------------ DOM */

enum { N_DOC, N_ELEM, N_TEXT };

struct attr { const char *name; char *value; };

/* node flags */
#define NF_HIDDEN      0x01      /* removed by a cosmetic filter or the reader view */
#define NF_ARTICLE     0x02      /* reader view: kept */
#define NF_CHECKED     0x04      /* checkbox / radio state */
#define NF_FIXED_HIDE  0x08
#define NF_COMMENT     0x10      /* a comment made by a script (text kept, never shown) */
#define NF_SCRIPT_RAN  0x20      /* <script> already executed (or never to be) */
#define NF_FRAGMENT    0x40      /* DocumentFragment (an element that is never shown) */

struct style;

struct node {
    uint8_t  type, flags;
    uint16_t nattrs;
    const char *tag;             /* atom, lowercase; NULL for text */
    struct attr *attrs;
    const char *id;              /* atom */
    const char **cls;            /* atoms */
    uint16_t ncls;
    uint16_t child_index;        /* 1-based among element siblings */
    uint16_t type_index;         /* 1-based among siblings of the same tag */
    uint16_t sib_count, type_count;
    char    *text;               /* text nodes; current value of form controls */
    uint32_t tlen;
    struct node *parent, *first, *last, *next, *prev;
    struct style *st;
    const char *before, *after;  /* ::before / ::after content */
    int      form;               /* index of the form control, -1 = none */
    int      y_anchor;           /* top of its first box after layout (-1 = none) */
    uint32_t jsidx;              /* script wrapper (js_page.wrap[jsidx - 1]), 0 = none */
};

struct dom {
    struct arena ar;
    struct atoms atoms;
    struct node *doc, *html, *head, *body;
    char title[256];
    char base[2048];
    char charset[32];
    int  nelems;
    /* a few atoms used everywhere */
    const char *a_class, *a_id, *a_style, *a_href, *a_src;
};

struct dom *html_parse(const char *s, size_t n, const char *url);
void html_parse_fragment(struct dom *d, struct node *parent, const char *s, size_t n);
void dom_free(struct dom *d);
const char *node_attr(const struct node *n, const char *name);   /* name: atom or plain lowercase */
void node_set_attr(struct dom *d, struct node *n, const char *name, const char *value);
bool node_is(const struct node *n, const char *tag);             /* plain string compare */
struct node *node_find(struct node *root, const char *tag);      /* first descendant element */
void node_text(const struct node *n, struct buf *out);           /* all text below */
void dom_index_siblings(struct node *n);                          /* child_index / type_index */
void dom_remove(struct node *n);
struct node *dom_new_elem(struct dom *d, const char *tag);
struct node *dom_new_text(struct dom *d, const char *s);
void dom_append(struct node *parent, struct node *n);

/* ------------------------------------------------------------ styles */

enum { D_NONE, D_INLINE, D_BLOCK, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_INLINE_TABLE, D_ROW_GROUP, D_ROW,
       D_CELL, D_CAPTION, D_COLUMN, D_FLEX, D_INLINE_FLEX, D_GRID, D_CONTENTS };
enum { P_STATIC, P_RELATIVE, P_ABSOLUTE, P_FIXED, P_STICKY };
enum { FL_NONE, FL_LEFT, FL_RIGHT };
enum { WS_NORMAL, WS_PRE, WS_NOWRAP, WS_PRE_WRAP, WS_PRE_LINE };
enum { TA_LEFT, TA_RIGHT, TA_CENTER, TA_JUSTIFY };
enum { FF_SANS, FF_SERIF, FF_MONO };
enum { LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_LOWER_ALPHA, LS_UPPER_ALPHA, LS_LOWER_ROMAN, LS_UPPER_ROMAN,
       LS_NONE };
enum { TT_NONE, TT_UPPER, TT_LOWER, TT_CAPITALIZE };
enum { VA_BASELINE, VA_SUB, VA_SUPER, VA_MIDDLE, VA_TOP, VA_BOTTOM };
enum { U_AUTO, U_LEN, U_NONE_LEN };     /* U_LEN: px + pct% of the reference (calc() keeps both) */

struct len { float px, pct; uint8_t u; };
static inline float len_of(struct len l, float ref) { return l.px + l.pct * ref / 100.0f; }

/* every length is in CSS px; the layout multiplies by the zoom */
struct style {
    uint8_t display, position, fl, clear, visibility, ws, align, family, italic, list, tt, valign;
    uint8_t underline, strike, overflow_hidden, border_box, nowrap_flex, flex_col, flex_wrap, justify, align_items;
    uint8_t border_style[4];
    uint16_t weight;
    uint8_t color, bg, bg_alpha, border_color[4];
    float   font_size;           /* px */
    float   line_height;         /* < 0: factor (-1.2 = 1.2 em); > 0: px */
    float   indent, letter_spacing, word_spacing, opacity, flex_grow, flex_shrink;
    struct len margin[4], padding[4];
    float   border[4];
    struct len width, height, min_width, max_width, min_height, max_height, inset[4], flex_basis;
    int     z_index, list_start, grid_cols;
    float   gap_row, gap_col;
    int8_t  grid_span;           /* grid-column: 0/1 = one track, n = span n, -1 = the whole row */
    uint8_t masked;              /* mask-image: the background is an icon shape, not a box */
    bool    has_bg_image;
    struct custom_prop *vars;    /* custom properties (inherited) */
};

struct custom_prop { const char *name; const char *value; struct custom_prop *next; };

struct sheet;
struct sheet *css_parse(struct dom *d, const char *text, size_t n, const char *base_url, int origin,
                        float vw, float vh, void (*import_cb)(void *ctx, const char *url), void *ctx);
void css_sheet_free(struct sheet *s);
/* Cascade over the whole DOM. author: use the page's styles (false = light mode). */
void css_compute(struct dom *d, struct sheet **sheets, int nsheets, float vw, float vh, bool author);
bool css_media_matches(const char *media, float vw, float vh);
/* Selectors for scripts (querySelector / matches / closest). NULL = syntax error. */
struct css_selector_list;
struct css_selector_list *css_selector_parse(struct dom *d, const char *text);
bool css_selector_match(const struct css_selector_list *l, const struct node *n);
void css_selector_free(struct css_selector_list *l);

uint8_t css_color_gray(const char *s, uint8_t *alpha);
enum { ORIGIN_UA, ORIGIN_USER, ORIGIN_AUTHOR };
extern const char g_ua_css[];
extern const char g_reader_css[];

/* ------------------------------------------------------------ images */

struct web_image {
    char *url;
    struct gfx_image *img;       /* decoded, gray */
    int   nat_w, nat_h;          /* natural size (CSS px), 0 = not loaded */
    bool  failed, requested, svg;
    int   want_w;                /* device px the layout gave it (for srcset / downscaling) */
    bool  unsized;               /* laid out before its size was known: relayout once loaded */
    struct gfx_image *scaled;    /* cached at scaled_w x scaled_h */
    int   scaled_w, scaled_h;
    struct web_image *next;
};

/* ------------------------------------------------------------ display list */

enum { DI_RECT, DI_BORDER, DI_TEXT, DI_IMAGE, DI_CONTROL, DI_MARKER, DI_RULE };
enum { CT_TEXT, CT_PASSWORD, CT_SEARCH, CT_TEXTAREA, CT_CHECKBOX, CT_RADIO, CT_SELECT, CT_BUTTON, CT_SUBMIT,
       CT_RESET, CT_FILE, CT_HIDDEN, CT_IMAGE_SUBMIT };

struct ditem {
    uint8_t kind, gray, deco, clip;
    int16_t x, y_lo;             /* y is 32-bit below; y_lo unused */
    int     y, w, h;
    union {
        struct { const char *s; uint16_t n; struct tfont *font; float x; int16_t ascent; float spacing; } text;
        struct { struct web_image *im; } image;
        struct { int ctl; } control;
        struct { int t; uint8_t style; } border;
    } u;
    struct node *link;           /* <a> (or form control) this item belongs to */
    struct node *src;            /* element (or text node) that produced it: scripts' hit tests, geometry */
};

struct lbox { struct node *n; int x, y, w, h; };   /* a laid-out block box (getBoundingClientRect, clicks) */

struct clip { int x, y, w, h; };

struct form_ctl {
    uint8_t type;
    struct node *node, *form;
    const char *name;
    char *value;                 /* current (malloc'd) */
    bool checked;
    int  x, y, w, h;
    int  selected;               /* <select> */
};

struct layout {
    struct arena ar;
    struct ditem *items;
    int nitems, cap;
    int *line_tops;              /* sorted y of text lines (page breaks never cut them) */
    int *line_bottoms;
    int nlines, lcap;
    struct clip clips[64];
    int nclips;
    int width, height;           /* device px */
    float zoom;                  /* device px per CSS px */
    struct lbox *boxes;
    int nboxes, bcap;
};

struct layout *layout_page(struct web_page *p);
/* Geometry of a node after layout (device px, document coordinates); false if it has no box. */
bool layout_node_rect(struct layout *l, const struct node *n, int *x, int *y, int *w, int *h);
/* Innermost node at document point (x, y), or NULL. */
struct node *layout_node_at(struct layout *l, int x, int y);
const char *select_option_text(struct node *sel, int idx, const char **value);
int select_option_count(struct node *sel);
void layout_free(struct layout *l);

/* ------------------------------------------------------------ the page */

struct web_page {
    int id;
    char url[2048];
    char title[256];
    struct web_open_opts opt;
    volatile int state;          /* enum web_state */
    volatile bool cancel;
    char error[256];
    struct http_resp doc;        /* the HTML / downloaded file */
    struct dom *dom;
    struct sheet **sheets;
    int nsheets;
    struct layout *lay;
    struct web_image *images;
    int nimages, images_loaded, images_failed;
    int blocked;                 /* requests and elements removed by the ad blocker */
    int nscripts;                /* <script> elements (we do not run them) */
    size_t bytes;
    struct form_ctl *forms;
    int nforms;
    int width, height;           /* viewport, device px */
    float zoom;
    bool fixed_hidden;
    bool reader_ok;              /* an article was found */
    bool needs_js;               /* little text, many scripts: probably needs JavaScript */
    void *task;
    void *owner;                 /* process to notify */
    uint32_t started_ms, ready_ms;
    int layouts;
    char refresh[2048];
    bool cert_error, running, closing;
    float css_vw, css_vh;
    /* scripts (js*.c) */
    struct js_page *js;
    bool js_on;                  /* scripts allowed on this page */
    struct sheet_ctx *sc;
    /* navigation requested by a script (location, form.submit()): the UI follows it */
    char nav_url[2048];
    char nav_method[8];
    char nav_ctype[96];
    char *nav_body;
    size_t nav_body_len;
    bool nav_replace;
    int  click_result;           /* last queued click: 0 pending, 1 default action, 2 prevented */
};

struct js_page;
/* page.c helpers for scripts */
void page_restyle_layout(struct web_page *p);                 /* after DOM changes */
void page_add_style_text(struct web_page *p, const char *css, size_t n);
void page_add_style_url(struct web_page *p, const char *url);
int  page_form_request(struct web_page *p, struct node *form, int submit_ctl, char *url, size_t n,
                       const char **method, char **body);
/* js.c */
void js_page_start(struct web_page *p);                       /* run the page's scripts (loader task) */
void js_page_loop(struct web_page *p, uint32_t max_ms);       /* event loop until idle / closed / max_ms */
void js_page_free(struct web_page *p);
bool js_post_ui(struct web_page *p, int type, int x, int y, int ctl, const char *value);

void page_notify(struct web_page *p, const char *what);
struct web_image *page_image(struct web_page *p, const char *url);

/* ------------------------------------------------------------ fonts */

struct tfont *web_font(int family, float px, bool bold, bool italic);
void web_lock(void);
void web_unlock(void);

/* ------------------------------------------------------------ filters (filter.c) */

void adblock_init(void);
bool adblock_url_blocked(const char *url, const char *page_host);
/* CSS (display:none rules) hiding ad slots, cookie banners and popups on this site; malloc'd */
char *adblock_css(const char *page_host);
int  adblock_hide_frames(struct dom *d, const char *page_host);  /* iframes / images from ad servers */
void adblock_set_site(const char *host, bool enabled);
bool adblock_site_enabled(const char *host);
int  reader_extract(struct dom *d);                              /* 0 = article found */
bool page_looks_js_only(struct dom *d, int nscripts);

#endif
