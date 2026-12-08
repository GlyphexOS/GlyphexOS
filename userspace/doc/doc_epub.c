/*
 * GlyphexOS - EPUB 2/3 and Kobo KEPUB engine.
 *
 * META-INF/container.xml -> OPF package document: metadata (Dublin Core,
 * calibre series, EPUB 3 belongs-to-collection), manifest, spine and the
 * table of contents (EPUB 3 navigation document, else the EPUB 2 NCX).
 * KEPUB is EPUB with Kobo <span class="koboSpan"> markup, which a reader can
 * simply lay out as inline spans.
 */
#define LOG_TAG "epub"
#include "doc_internal.h"
#include <glyphex/zip.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct item { char id[64]; char href[192]; char type[48]; char props[64]; };

struct epub {
    struct zip *z;
    char opf[192];
    struct item *items;
    int nitems;
};

static void *zread(struct zip *z, const char *name, size_t *len)
{
    int i = zip_find(z, name);
    if (i < 0) {                                /* tolerate case differences */
        for (int k = 0; k < zip_count(z) && i < 0; k++)
            if (!strcasecmp(zip_name(z, k), name)) i = k;
    }
    if (i < 0) return NULL;
    return zip_read(z, i, len);
}

static bool ci_contains(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, l)) return true;
    return false;
}

static const struct item *item_by_id(struct epub *e, const char *id)
{
    for (int i = 0; i < e->nitems; i++) if (!strcmp(e->items[i].id, id)) return &e->items[i];
    return NULL;
}

static void parse_metadata(struct doc *d, const char *opf, size_t len)
{
    struct xml x;
    struct xnode n;
    char coll_id[64] = "", buf[512], attr[96];
    bool have_author = false;
    xml_init(&x, opf, len);
    while (xml_next(&x, &n) != X_END) {
        if (n.type == X_CLOSE && xml_is(&n, "metadata")) break;
        if (n.type != X_OPEN && n.type != X_SELF) continue;
        struct doc_meta *m = &d->meta;
        if (xml_is(&n, "title") && n.type == X_OPEN && !m->title[0]) {
            xml_inner_text(&x, &n, m->title, sizeof(m->title));
        } else if (xml_is(&n, "creator") && n.type == X_OPEN) {
            bool aut = !xml_attr(&n, "role", attr, sizeof(attr)) || !strcmp(attr, "aut");
            xml_inner_text(&x, &n, buf, sizeof(buf));
            if (buf[0] && (!have_author || (aut && !m->author[0]))) {
                if (!have_author) doc_set(m->author, sizeof(m->author), buf);
                have_author = true;
            }
        } else if (xml_is(&n, "language") && n.type == X_OPEN) {
            xml_inner_text(&x, &n, m->language, sizeof(m->language));
        } else if (xml_is(&n, "publisher") && n.type == X_OPEN) {
            xml_inner_text(&x, &n, m->publisher, sizeof(m->publisher));
        } else if (xml_is(&n, "date") && n.type == X_OPEN) {
            xml_inner_text(&x, &n, buf, sizeof(buf));
            if (!m->date[0]) doc_set(m->date, sizeof(m->date), buf);
        } else if (xml_is(&n, "identifier") && n.type == X_OPEN) {
            xml_inner_text(&x, &n, buf, sizeof(buf));
            if (!m->identifier[0] || strstr(buf, "978")) doc_set(m->identifier, sizeof(m->identifier), buf);
        } else if (xml_is(&n, "description") && n.type == X_OPEN) {
            xml_inner_text(&x, &n, m->description, sizeof(m->description));
        } else if (xml_is(&n, "meta")) {
            char name[64] = "", content[160] = "", prop[64] = "", refines[64] = "", id[64] = "";
            xml_attr(&n, "name", name, sizeof(name));
            xml_attr(&n, "content", content, sizeof(content));
            xml_attr(&n, "property", prop, sizeof(prop));
            xml_attr(&n, "refines", refines, sizeof(refines));
            xml_attr(&n, "id", id, sizeof(id));
            if (!strcmp(name, "calibre:series")) doc_set(m->series, sizeof(m->series), content);
            else if (!strcmp(name, "calibre:series_index")) doc_set(m->series_index, sizeof(m->series_index), content);
            else if (!strcmp(name, "cover") && content[0] && !d->cover[0]) doc_set(d->cover, sizeof(d->cover), content);
            else if (prop[0] && n.type == X_OPEN) {
                xml_inner_text(&x, &n, buf, sizeof(buf));
                if (!strcmp(prop, "belongs-to-collection") && !m->series[0]) {
                    doc_set(m->series, sizeof(m->series), buf);
                    snprintf(coll_id, sizeof(coll_id), "#%s", id);
                } else if (!strcmp(prop, "group-position") && coll_id[0] && !strcmp(refines, coll_id)) {
                    doc_set(m->series_index, sizeof(m->series_index), buf);
                } else if (!strcmp(prop, "rendition:layout") && !strcmp(buf, "pre-paginated")) {
                    m->fixed_layout = true;
                }
            }
        }
    }
}

static void parse_ncx(struct doc *d, struct epub *e, const char *href)
{
    size_t len;
    char *ncx = zread(e->z, href, &len);
    if (!ncx) return;
    struct xml x;
    struct xnode n;
    int depth = -1;
    char title[256] = "", src[256];
    xml_init(&x, ncx, len);
    while (xml_next(&x, &n) != X_END) {
        if (xml_is(&n, "navPoint")) {
            if (n.type == X_OPEN) { depth++; title[0] = 0; }
            else if (n.type == X_CLOSE) depth--;
        } else if (n.type == X_OPEN && xml_is(&n, "text") && depth >= 0) {
            xml_inner_text(&x, &n, title, sizeof(title));
        } else if ((n.type == X_SELF || n.type == X_OPEN) && xml_is(&n, "content") && depth >= 0 &&
                   xml_attr(&n, "src", src, sizeof(src))) {
            char full[256];
            doc_resolve(full, sizeof(full), href, src);
            doc_add_toc(d, title, full, -1, depth);
        } else if (n.type == X_OPEN && xml_is(&n, "pageList")) {
            xml_skip(&x, &n);
        }
    }
    free(ncx);
}

static void parse_nav(struct doc *d, struct epub *e, const char *href)
{
    size_t len;
    char *nav = zread(e->z, href, &len);
    if (!nav) return;
    struct xml x;
    struct xnode n;
    xml_init(&x, nav, len);
    bool in_toc = false;
    int depth = -1, nav_depth = 0;
    char type[64];
    while (xml_next(&x, &n) != X_END) {
        if (xml_is(&n, "nav")) {
            if (n.type == X_OPEN) {
                nav_depth++;
                if (xml_attr(&n, "type", type, sizeof(type)) && !strcmp(type, "toc")) in_toc = true;
                else if (!in_toc) xml_skip(&x, &n), nav_depth--;
            } else if (n.type == X_CLOSE) {
                nav_depth--;
                if (in_toc && nav_depth == 0) break;
            }
            continue;
        }
        if (!in_toc) continue;
        if (xml_is(&n, "ol")) {
            if (n.type == X_OPEN) depth++;
            else if (n.type == X_CLOSE) depth--;
        } else if (n.type == X_OPEN && xml_is(&n, "a")) {
            char src[256] = "", title[256], full[256];
            xml_attr(&n, "href", src, sizeof(src));
            xml_inner_text(&x, &n, title, sizeof(title));
            doc_resolve(full, sizeof(full), href, src);
            doc_add_toc(d, title, src[0] ? full : "", -1, depth < 0 ? 0 : depth);
        }
    }
    free(nav);
}

static int epub_open(struct doc *d, char *err, size_t errlen)
{
    struct epub *e = calloc(1, sizeof(*e));
    if (!e) return -1;
    d->priv = e;
    d->kind = DOC_REFLOW;
    e->z = zip_open(d->path, err, errlen);
    if (!e->z) return -1;
    size_t len;
    char *container = zread(e->z, "META-INF/container.xml", &len);
    if (container) {
        struct xml x;
        struct xnode n;
        xml_init(&x, container, len);
        while (xml_next(&x, &n) != X_END)
            if ((n.type == X_SELF || n.type == X_OPEN) && xml_is(&n, "rootfile") &&
                xml_attr(&n, "full-path", e->opf, sizeof(e->opf)))
                break;
        free(container);
    }
    if (!e->opf[0]) {                       /* no container: find any .opf */
        for (int i = 0; i < zip_count(e->z); i++) {
            const char *nm = zip_name(e->z, i);
            size_t l = strlen(nm);
            if (l > 4 && !strcasecmp(nm + l - 4, ".opf")) { doc_set(e->opf, sizeof(e->opf), nm); break; }
        }
    }
    char *opf = e->opf[0] ? zread(e->z, e->opf, &len) : NULL;
    if (!opf) { ksnprintf(err, errlen, "no OPF package document"); return -1; }

    parse_metadata(d, opf, len);

    /* manifest */
    struct xml x;
    struct xnode n;
    int cap = 0;
    char toc_id[64] = "", ppd[16] = "";
    xml_init(&x, opf, len);
    while (xml_next(&x, &n) != X_END) {
        if ((n.type == X_SELF || n.type == X_OPEN) && xml_is(&n, "item")) {
            if (e->nitems == cap) {
                cap = cap ? cap * 2 : 64;
                struct item *ni = realloc(e->items, (size_t)cap * sizeof(*ni));
                if (!ni) break;
                e->items = ni;
            }
            struct item *it = &e->items[e->nitems];
            memset(it, 0, sizeof(*it));
            char href[192] = "";
            xml_attr(&n, "id", it->id, sizeof(it->id));
            xml_attr(&n, "href", href, sizeof(href));
            xml_attr(&n, "media-type", it->type, sizeof(it->type));
            xml_attr(&n, "properties", it->props, sizeof(it->props));
            doc_resolve(it->href, sizeof(it->href), e->opf, href);
            e->nitems++;
        } else if (n.type == X_OPEN && xml_is(&n, "spine")) {
            xml_attr(&n, "toc", toc_id, sizeof(toc_id));
            xml_attr(&n, "page-progression-direction", ppd, sizeof(ppd));
        } else if ((n.type == X_SELF || n.type == X_OPEN) && xml_is(&n, "itemref")) {
            char idref[64] = "", lin[8] = "";
            xml_attr(&n, "idref", idref, sizeof(idref));
            bool linear = !xml_attr(&n, "linear", lin, sizeof(lin)) || strcmp(lin, "no");
            const struct item *it = item_by_id(e, idref);
            if (it) doc_add_spine(d, it->href, linear);
        } else if ((n.type == X_SELF || n.type == X_OPEN) && xml_is(&n, "reference") && !d->cover[0]) {
            /* EPUB 2 guide: <reference type="cover" href="cover.xhtml"> is a page, not an image */
        }
    }
    if (!strcmp(ppd, "rtl")) d->meta.rtl = true;

    /* cover image: properties="cover-image", <meta name="cover" content="id">, common ids */
    const struct item *cov = NULL;
    for (int i = 0; i < e->nitems && !cov; i++)
        if (strstr(e->items[i].props, "cover-image")) cov = &e->items[i];
    if (!cov && d->cover[0]) cov = item_by_id(e, d->cover);
    if (!cov) cov = item_by_id(e, "cover-image");
    if (!cov) { cov = item_by_id(e, "cover"); if (cov && strncmp(cov->type, "image/", 6)) cov = NULL; }
    d->cover[0] = 0;
    if (cov && !strncmp(cov->type, "image/", 6)) doc_set(d->cover, sizeof(d->cover), cov->href);
    if (!d->cover[0]) {                        /* last resort: an image named *cover* */
        for (int i = 0; i < e->nitems; i++)
            if (!strncmp(e->items[i].type, "image/", 6) && ci_contains(e->items[i].href, "cover")) {
                doc_set(d->cover, sizeof(d->cover), e->items[i].href);
                break;
            }
    }

    /* table of contents */
    for (int i = 0; i < e->nitems && !d->ntoc; i++)
        if (strstr(e->items[i].props, "nav")) parse_nav(d, e, e->items[i].href);
    if (!d->ntoc) {
        const struct item *ncx = toc_id[0] ? item_by_id(e, toc_id) : NULL;
        for (int i = 0; i < e->nitems && !ncx; i++)
            if (!strcmp(e->items[i].type, "application/x-dtbncx+xml")) ncx = &e->items[i];
        if (ncx) parse_ncx(d, e, ncx->href);
    }
    free(opf);
    if (!d->nspine) { ksnprintf(err, errlen, "the book has no content (empty spine)"); return -1; }
    return 0;
}

static void epub_close(struct doc *d)
{
    struct epub *e = d->priv;
    zip_close(e->z);
    free(e->items);
    free(e);
    d->priv = NULL;
}

static void *epub_read(struct doc *d, const char *href, size_t *len)
{
    struct epub *e = d->priv;
    char name[256];
    doc_set(name, sizeof(name), href);
    char *hash = strchr(name, '#');
    if (hash) *hash = 0;
    void *data = zread(e->z, name, len);
    if (!data) {                              /* maybe not URL-decoded yet */
        char dec[256];
        doc_resolve(dec, sizeof(dec), NULL, name);
        data = zread(e->z, dec, len);
    }
    return data;
}

static size_t epub_item_size(struct doc *d, const char *href)
{
    struct epub *e = d->priv;
    int i = zip_find(e->z, href);
    return i >= 0 ? zip_size(e->z, i) : 0;
}

const struct doc_ops doc_epub_ops = {
    .format = "epub", .open = epub_open, .close = epub_close, .read = epub_read, .item_size = epub_item_size,
};
