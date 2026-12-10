/*
 * GlyphexOS Browser - the web engine. Built as lib/web.so inside the Browser
 * package (a native library loaded by the kernel's loader, see
 * docs/sdk/native.md) and used from Lua with require("web") (lapi_web.c,
 * docs/sdk/web.md).
 *
 * A page loads in its own task: the document, then its style sheets, then
 * layout, then images (visible ones first), sending "web" events to the
 * process that opened it as it goes. The engine reads HTML and CSS; it does
 * not run JavaScript (see docs/browser.md for what that means and why).
 */
#ifndef GLYPHEX_WEB_H
#define GLYPHEX_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum web_state {
    WEB_LOADING,      /* fetching the document */
    WEB_STYLING,      /* style sheets */
    WEB_READY,        /* laid out (images may still be loading) */
    WEB_DONE,         /* everything loaded */
    WEB_DOWNLOAD,     /* not a web page: a file (book, PDF, archive) waiting to be saved */
    WEB_ERROR,
};

struct web_open_opts {
    const char *method;          /* NULL = GET */
    const char *body;            /* POST body */
    size_t      body_len;
    const char *content_type;
    const char *referer;
    int   width, height;         /* viewport in device px */
    float zoom;                  /* device px per CSS px (2.5 is about a phone's text size) */
    bool  reader;                /* reader view: the article only, book typography */
    bool  light;                 /* light mode: no page styles, no web fonts */
    bool  images;                /* load images */
    bool  adblock;               /* block ads and trackers on this page */
    bool  hide_fixed;            /* hide fixed / sticky bars (cookie banners, headers) */
    int   font;                  /* 0 = the site's, 1 = sans, 2 = serif */
};

struct web_prefs {
    char  user_agent[256];
    bool  do_not_track;          /* DNT: 1 and Sec-GPC: 1 */
    bool  block_third_party_cookies;
    bool  https_upgrade;         /* try https:// first for typed http:// addresses */
    bool  private_mode;          /* no cookies or history written to the card */
    bool  cookies;               /* accept cookies at all */
    bool  javascript;            /* run the pages' scripts */
};

struct web_page;

void web_init(void);
struct web_page *web_open(const char *url, const struct web_open_opts *o, void *owner, int id);
void web_close(struct web_page *p);
void web_stop(struct web_page *p);
enum web_state web_state(const struct web_page *p);

/* ---- what the UI asks a page (page.c, paint.c); y values are document px */

struct web_status {
    enum web_state state;
    char url[2048];
    char title[256];
    char error[256];
    char content_type[96];
    char filename[160];
    size_t bytes, size;
    int  height;                 /* document height in device px */
    int  images, images_loaded, blocked, scripts, forms;
    bool https, cf_challenge, reader_ok, needs_js, fixed_hidden, cert_error;
    uint32_t load_ms;
    char refresh[2048];          /* <meta http-equiv=refresh> target (go there) */
    char nav_url[2048];          /* a script navigated: go there (nav_method, nav_body) */
    char nav_method[8];
    bool nav_replace;
    bool js;                     /* scripts are running on this page */
    int  click_result;           /* 0 pending, 1 do the default action, 2 the script handled it */
};
void web_status(struct web_page *p, struct web_status *st);

/* Draw the document area [scroll, scroll + h) at screen (x, y). */
void web_paint(struct web_page *p, int x, int y, int w, int h, int scroll);

enum { WH_NONE, WH_LINK, WH_CONTROL, WH_IMAGE };
struct web_hit {
    int  kind;
    char url[2048];              /* link target (absolute) or image URL */
    char text[200];              /* link text / control label */
    int  ctl;                    /* form control index */
    int  ctl_type;               /* CT_* (web_internal.h) as an int */
    char name[64];
};
/* What is at document point (x, y)? slop: extra px around targets (fingers). */
bool web_hit(struct web_page *p, int x, int y, int slop, struct web_hit *h);

/* Page turning that never cuts a line of text in half. */
int  web_next_page(struct web_page *p, int y, int h);
int  web_prev_page(struct web_page *p, int y, int h);
int  web_anchor(struct web_page *p, const char *name);          /* y or -1 */
/* Search text from document y (exclusive); returns y of the match or -1. */
int  web_find(struct web_page *p, const char *text, int from_y, bool backwards);

/* forms */
int  web_form_count(struct web_page *p);
const char *web_form_value(struct web_page *p, int ctl);
bool web_form_checked(struct web_page *p, int ctl);
int  web_form_type(struct web_page *p, int ctl);
void web_form_set(struct web_page *p, int ctl, const char *value);
void web_form_toggle(struct web_page *p, int ctl);
int  web_form_options(struct web_page *p, int ctl, const char **labels, int max, int *selected);
void web_form_select(struct web_page *p, int ctl, int index);
const char *web_form_placeholder(struct web_page *p, int ctl);
/* Build the request a submit button (or Enter in a field) makes:
 * url gets the target, *method "GET" or "POST", *body (malloc'd) for POST. */
int  web_form_submit(struct web_page *p, int ctl, char *url, size_t n, const char **method, char **body);

/* Scripts: a tap at document point (x, y). Returns false if no script runs
 * on the page (the UI does the default action at once); true: the page's
 * task dispatches the click and sends a "clicked" web event, after which
 * web_status().click_result says whether the default action should follow. */
bool web_click(struct web_page *p, int x, int y);
/* Scripts: the user changed a form control (input / change events). */
void web_form_changed(struct web_page *p, int ctl);
/* Scripts: submit a form through the page (submit event, then the request).
 * Returns false if no script runs (use web_form_submit as before). */
bool web_form_submit_js(struct web_page *p, int ctl);
/* The body of a script's POST navigation (malloc'd copy, may be NULL). */
char *web_nav_body(struct web_page *p, size_t *len, char *ctype, size_t ctn);

/* Save a downloaded file (WEB_DOWNLOAD) or the page's text. */
int  web_save(struct web_page *p, const char *path);
/* Relayout at a new zoom (text size) or viewport. */
void web_relayout(struct web_page *p, float zoom, int width, int height);
void web_allow_insecure(const char *host);

void web_set_prefs(const struct web_prefs *p);
void web_get_prefs(struct web_prefs *p);
void web_clear_cookies(void);
void web_adblock_reload(void);

#endif
