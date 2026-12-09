/*
 * GlyphexOS web engine: drawing the display list, hit testing (links and
 * form controls, with a finger-sized slop), page breaks that never cut a
 * line of text, and find in page.
 */
#include "web_internal.h"
#include <glyphex/fb.h>
#include <glyphex/gfx.h>
#include <glyphex/ttf.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void set_clip(int x, int y, int w, int h, const struct clip *c, int dx, int dy)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    if (c) {
        int cx0 = c->x + dx, cy0 = c->y + dy, cx1 = cx0 + c->w, cy1 = cy0 + c->h;
        if (cx0 > x0) x0 = cx0;
        if (cy0 > y0) y0 = cy0;
        if (cx1 < x1) x1 = cx1;
        if (cy1 < y1) y1 = cy1;
    }
    fb_set_clip(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
}

static void draw_text(const struct ditem *d, int dx, int dy)
{
    struct tfont *f = d->u.text.font;
    if (!f || (d->deco & 0x80)) return;
    float x = d->u.text.x + (float)dx;
    int y = d->y + dy;
    const char *s = d->u.text.s;
    size_t n = d->u.text.n;
    if (d->u.text.spacing > 0.01f) {
        /* justified: draw word by word with the extra space */
        const char *p = s, *e = s + n;
        while (p < e) {
            const char *w = p;
            while (p < e && *p != ' ') p++;
            if (p > w) x += ttf_draw(f, x, y, w, (size_t)(p - w), d->gray);
            while (p < e && *p == ' ') { x += ttf_width(f, " ", 1) + d->u.text.spacing; p++; }
        }
    } else ttf_draw(f, x, y, s, n, d->gray);
    if (d->deco & 3) {
        int asc = d->u.text.ascent;
        int t = asc / 14 < 1 ? 1 : asc / 14;
        int x0 = (int)(d->u.text.x + (float)dx);
        if (d->deco & 1) fb_fill_rect(x0, y + asc + t + 1, d->w, t, d->gray);
        if (d->deco & 2) fb_fill_rect(x0, y + asc * 2 / 3, d->w, t, d->gray);
    }
}

static void draw_image(struct web_page *p, const struct ditem *d, int dx, int dy)
{
    struct web_image *im = d->u.image.im;
    int x = d->x + dx, y = d->y + dy;
    if (!im || !im->img) {
        uint8_t g = im && im->failed ? 0xEE : 0xDD;
        fb_fill_rect(x, y, d->w, d->h, g);
        fb_rect(x, y, d->w, d->h, 1, 0xAA);
        return;
    }
    if (!im->scaled || im->scaled_w != d->w || im->scaled_h != d->h) {
        if (im->scaled && im->scaled != im->img) gfx_image_free(im->scaled);
        im->scaled = (im->img->w == d->w && im->img->h == d->h) ? im->img : gfx_image_scale(im->img, d->w, d->h);
        im->scaled_w = d->w;
        im->scaled_h = d->h;
    }
    if (im->scaled) gfx_image_draw(im->scaled, x, y);
    (void)p;
}

static void draw_control(struct web_page *p, const struct ditem *d, int dx, int dy)
{
    int ci = d->u.control.ctl;
    if (ci < 0 || ci >= p->nforms) return;
    struct form_ctl *f = &p->forms[ci];
    int x = d->x + dx, y = d->y + dy, w = d->w, h = d->h;
    struct tfont *font = web_font(FF_SANS, (float)h * 0.55f < 24 ? 24 : (float)h * 0.55f, false, false);
    if (h > 120) font = web_font(FF_SANS, 28, false, false);
    int fa = font ? ttf_ascent(font) + ttf_descent(font) : 20;
    switch (f->type) {
    case CT_CHECKBOX:
        fb_fill_rect(x, y, w, h, 0xFF);
        fb_rect(x, y, w, h, 3, 0);
        if (f->checked) { gfx_line(x + w / 5, y + h / 2, x + w * 2 / 5, y + h * 3 / 4, 4, 0); gfx_line(x + w * 2 / 5, y + h * 3 / 4, x + w * 4 / 5, y + h / 4, 4, 0); }
        break;
    case CT_RADIO:
        fb_fill_circle(x + w / 2, y + h / 2, w / 2, 0);
        fb_fill_circle(x + w / 2, y + h / 2, w / 2 - 3, 0xFF);
        if (f->checked) fb_fill_circle(x + w / 2, y + h / 2, w / 4, 0);
        break;
    case CT_SUBMIT: case CT_BUTTON: case CT_RESET: case CT_IMAGE_SUBMIT: {
        bool iframe = node_is(f->node, "iframe");
        const char *label = f->value && *f->value ? f->value : f->type == CT_SUBMIT ? "Submit" : "";
        char lb[300];
        if (iframe) {
            char host[128];
            url_host(node_attr(f->node, "src") ? node_attr(f->node, "src") : "", host, sizeof(host));
            const char *t = node_attr(f->node, "title");
            snprintf(lb, sizeof(lb), "Embedded: %s (tap to open)", t && *t ? t : host);
            label = lb;
            fb_fill_rect(x, y, w, h, 0xEE);
            fb_rect(x, y, w, h, 2, 0x88);
        } else {
            fb_fill_rect(x, y, w, h, 0xEE);
            gfx_rrect(x, y, w, h, h / 4, 3, 0);
        }
        if (font) {
            int tw = (int)ttf_width(font, label, strlen(label));
            float tx = (float)(x + (w - tw) / 2);
            if (tw > w - 12) tx = (float)x + 6;
            fb_set_clip(x, y, w, h);
            ttf_draw(font, tx, y + (h - fa) / 2, label, strlen(label), 0);
        }
        break;
    }
    case CT_SELECT: {
        fb_fill_rect(x, y, w, h, 0xFF);
        gfx_rrect(x, y, w, h, 6, 2, 0);
        const char *t = select_option_text(f->node, f->selected, NULL);
        if (font && t) ttf_draw(font, (float)x + 10, y + (h - fa) / 2, t, strlen(t), 0);
        gfx_fill_triangle(x + w - 34, y + h / 2 - 6, x + w - 14, y + h / 2 - 6, x + w - 24, y + h / 2 + 6, 0);
        break;
    }
    case CT_HIDDEN: break;
    default: {
        fb_fill_rect(x, y, w, h, 0xFF);
        fb_rect(x, y, w, h, 2, 0x33);
        const char *v = f->value ? f->value : "";
        char dots[128];
        if (f->type == CT_PASSWORD) { size_t n = strlen(v); if (n > 40) n = 40; size_t k = 0; for (size_t i = 0; i < n; i++) { memcpy(dots + k, "\xE2\x80\xA2", 3); k += 3; } dots[k] = 0; v = dots; }
        uint8_t g = 0;
        if (!*v) { v = node_attr(f->node, "placeholder"); g = 0x88; if (!v) v = ""; }
        if (font) {
            ttf_draw(font, (float)x + 8, f->type == CT_TEXTAREA ? y + 6 : y + (h - fa) / 2, v, strlen(v), g);
        }
        break;
    }
    }
}

void web_paint(struct web_page *p, int x, int y, int w, int h, int scroll)
{
    web_lock();
    struct layout *Lt = p->lay;
    fb_fill_rect(x, y, w, h, 0xFF);
    if (!Lt) { web_unlock(); return; }
    int dx = x, dy = y - scroll;
    int top = scroll, bot = scroll + h;
    int last_clip = -1;
    for (int i = 0; i < Lt->nitems; i++) {
        const struct ditem *d = &Lt->items[i];
        if (d->y >= bot || d->y + d->h <= top) continue;
        if (d->clip != last_clip) {
            set_clip(x, y, w, h, d->clip ? &Lt->clips[d->clip - 1] : NULL, dx, dy);
            last_clip = d->clip;
        }
        switch (d->kind) {
        case DI_RECT: fb_fill_rect(d->x + dx, d->y + dy, d->w, d->h, d->gray); break;
        case DI_BORDER: fb_fill_rect(d->x + dx, d->y + dy, d->w, d->h, d->gray); break;
        case DI_TEXT:
            /* a line cut by the page edge is shown whole on the next / previous page */
            if ((d->y + d->h > bot || d->y < top) && d->h < h / 2) break;
            draw_text(d, dx, dy);
            break;
        case DI_IMAGE: draw_image(p, d, dx, dy); break;
        case DI_CONTROL: draw_control(p, d, dx, dy); last_clip = -1; break;
        default: break;
        }
    }
    fb_clear_clip();
    fb_damage(x, y, w, h);
    web_unlock();
}

/* ------------------------------------------------------------ hit testing */

bool web_hit(struct web_page *p, int x, int y, int slop, struct web_hit *h)
{
    memset(h, 0, sizeof(*h));
    h->ctl = -1;
    web_lock();
    struct layout *Lt = p->lay;
    if (!Lt) { web_unlock(); return false; }
    int best = -1;
    long long best_d = 1LL << 40;
    for (int pass = 0; pass < 2 && best < 0; pass++) {
        int s = pass ? slop : 0;
        for (int i = Lt->nitems - 1; i >= 0; i--) {
            const struct ditem *d = &Lt->items[i];
            if (!d->link) continue;
            if (d->clip) {
                const struct clip *c = &Lt->clips[d->clip - 1];
                if (x < c->x || y < c->y || x >= c->x + c->w || y >= c->y + c->h) continue;
            }
            if (x < d->x - s || x >= d->x + d->w + s || y < d->y - s || y >= d->y + d->h + s) continue;
            long long cx = d->x + d->w / 2 - x, cy = d->y + d->h / 2 - y;
            long long dd = (x >= d->x && x < d->x + d->w && y >= d->y && y < d->y + d->h) ? 0 : cx * cx + cy * cy;
            if (dd < best_d) { best_d = dd; best = i; }
            if (!pass && dd == 0) break;
        }
    }
    if (best < 0) {
        /* images (long press: save / open) */
        for (int i = Lt->nitems - 1; i >= 0; i--) {
            const struct ditem *d = &Lt->items[i];
            if (d->kind == DI_IMAGE && d->u.image.im && x >= d->x && x < d->x + d->w && y >= d->y && y < d->y + d->h) {
                h->kind = WH_IMAGE;
                snprintf(h->url, sizeof(h->url), "%s", d->u.image.im->url);
                web_unlock();
                return true;
            }
        }
        web_unlock();
        return false;
    }
    const struct ditem *d = &Lt->items[best];
    struct node *n = d->link;
    if (n->form >= 0 && n->form < p->nforms && !node_is(n, "a")) {
        struct form_ctl *f = &p->forms[n->form];
        h->kind = WH_CONTROL;
        h->ctl = n->form;
        h->ctl_type = f->type;
        if (f->name) snprintf(h->name, sizeof(h->name), "%s", f->name);
        const char *lab = node_attr(n, "aria-label");
        if (!lab) lab = node_attr(n, "placeholder");
        if (!lab) lab = node_attr(n, "title");
        if (!lab) lab = f->name;
        snprintf(h->text, sizeof(h->text), "%s", lab ? lab : "");
        if (node_is(n, "iframe")) {
            h->kind = WH_LINK;
            url_resolve(p->dom->base, node_attr(n, "src"), h->url, sizeof(h->url));
        }
    } else {
        h->kind = WH_LINK;
        const char *href = node_attr(n, "href");
        url_resolve(p->dom->base, href ? href : "", h->url, sizeof(h->url));
        struct buf b = { 0 };
        node_text(n, &b);
        if (b.p) {
            char *t = trim_inplace(b.p);
            /* collapse whitespace */
            char *o = h->text;
            bool sp = false;
            for (; *t && o < h->text + sizeof(h->text) - 4; t++) {
                if (isspace((unsigned char)*t)) { if (!sp) *o++ = ' '; sp = true; }
                else { *o++ = *t; sp = false; }
            }
            *o = 0;
        }
        buf_free(&b);
        if (!h->text[0]) { const char *t = node_attr(n, "aria-label"); if (!t) t = node_attr(n, "title"); if (t) snprintf(h->text, sizeof(h->text), "%s", t); }
    }
    web_unlock();
    return true;
}

/* ------------------------------------------------------------ paging */

int web_next_page(struct web_page *p, int y, int h)
{
    web_lock();
    struct layout *Lt = p->lay;
    if (!Lt) { web_unlock(); return y; }
    int end = y + h, next = end;
    /* the first line that does not fit completely starts the next page */
    for (int i = 0; i < Lt->nlines; i++) {
        int t = Lt->line_tops[i], b = Lt->line_bottoms[i];
        if (t > y && t < end && b > end) { if (t < next) next = t; }
    }
    if (next <= y + h / 4) next = end;          /* a huge line (image): just move a screen */
    if (next > Lt->height) next = Lt->height > h ? Lt->height - h / 3 : 0;
    if (next < y) next = y;
    web_unlock();
    return next;
}

int web_prev_page(struct web_page *p, int y, int h)
{
    web_lock();
    struct layout *Lt = p->lay;
    if (!Lt || y <= 0) { web_unlock(); return 0; }
    int start = y - h;
    if (start <= 0) { web_unlock(); return 0; }
    /* the line cut at the top of the new page starts it instead */
    for (int i = 0; i < Lt->nlines; i++) {
        int t = Lt->line_tops[i], b = Lt->line_bottoms[i];
        if (t < start && b > start) { start = b; break; }
    }
    if (start > y - h / 2) start = y - h;
    if (start < 0) start = 0;
    web_unlock();
    return start;
}

int web_anchor(struct web_page *p, const char *name)
{
    if (!p->dom || !name || !*name) return -1;
    char *dec = url_decode_dup(name, strlen(name));
    int y = -1;
    struct node *stack[256];
    int sp = 0;
    stack[sp++] = p->dom->doc;
    while (sp && y < 0) {
        struct node *n = stack[--sp];
        if (n->type == N_ELEM && n->y_anchor >= 0) {
            const char *id = n->id, *nm = node_attr(n, "name");
            if ((id && dec && !strcmp(id, dec)) || (nm && dec && !strcmp(nm, dec))) y = n->y_anchor;
        }
        for (struct node *c = n->last; c && sp < 256; c = c->prev) if (c->type == N_ELEM) stack[sp++] = c;
    }
    free(dec);
    return y;
}

int web_find(struct web_page *p, const char *text, int from_y, bool backwards)
{
    web_lock();
    struct layout *Lt = p->lay;
    int found = -1;
    if (Lt && text && *text) {
        for (int i = 0; i < Lt->nitems; i++) {
            const struct ditem *d = &Lt->items[i];
            if (d->kind != DI_TEXT) continue;
            if (backwards ? d->y >= from_y : d->y <= from_y) continue;
            char tmp[1024];
            snprintf(tmp, sizeof(tmp), "%.*s", (int)d->u.text.n, d->u.text.s);
            if (ci_str(tmp, text)) {
                if (backwards) { if (d->y > found) found = d->y; }
                else if (found < 0 || d->y < found) found = d->y;
            }
        }
    }
    web_unlock();
    return found;
}
