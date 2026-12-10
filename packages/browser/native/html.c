/*
 * GlyphexOS web engine: a tolerant HTML parser.
 *
 * Tokenizer after the HTML5 spec in spirit (tags, attributes in every quoting
 * style, comments, doctype, raw text in script/style, RCDATA in
 * title/textarea, named and numeric character references), and a simplified
 * tree builder: implied html/head/body, void elements, the usual implied end
 * tags (p, li, dt/dd, option, table parts), end tags that close up to the
 * matching open element. Scripts are counted and dropped (no JavaScript);
 * <noscript> content is parsed as normal markup, as in a browser with
 * scripting off; <template> content is dropped.
 */
#include "web_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------ entities */

static const struct { const char *n; uint32_t c; } ents[] = {
    { "AElig", 198 }, { "Aacute", 193 }, { "Acirc", 194 }, { "Agrave", 192 }, { "Aring", 197 }, { "Atilde", 195 },
    { "Auml", 196 }, { "Ccedil", 199 }, { "Eacute", 201 }, { "Ecirc", 202 }, { "Egrave", 200 }, { "Euml", 203 },
    { "Iacute", 205 }, { "Icirc", 206 }, { "Igrave", 204 }, { "Iuml", 207 }, { "Ntilde", 209 }, { "Oacute", 211 },
    { "Ocirc", 212 }, { "Ograve", 210 }, { "Oslash", 216 }, { "Otilde", 213 }, { "Ouml", 214 }, { "Uacute", 218 },
    { "Ucirc", 219 }, { "Ugrave", 217 }, { "Uuml", 220 }, { "Yacute", 221 }, { "aacute", 225 }, { "acirc", 226 },
    { "acute", 180 }, { "aelig", 230 }, { "agrave", 224 }, { "alpha", 945 }, { "amp", 38 }, { "apos", 39 },
    { "aring", 229 }, { "atilde", 227 }, { "auml", 228 }, { "bdquo", 8222 }, { "beta", 946 }, { "brvbar", 166 },
    { "bull", 8226 }, { "ccedil", 231 }, { "cedil", 184 }, { "cent", 162 }, { "check", 10003 }, { "copy", 169 },
    { "curren", 164 }, { "dagger", 8224 }, { "darr", 8595 }, { "deg", 176 }, { "delta", 948 }, { "divide", 247 },
    { "eacute", 233 }, { "ecirc", 234 }, { "egrave", 232 }, { "emsp", 8195 }, { "ensp", 8194 }, { "epsilon", 949 },
    { "euml", 235 }, { "euro", 8364 }, { "frac12", 189 }, { "frac14", 188 }, { "frac34", 190 }, { "gamma", 947 },
    { "ge", 8805 }, { "gt", 62 }, { "harr", 8596 }, { "hearts", 9829 }, { "hellip", 8230 }, { "iacute", 237 },
    { "icirc", 238 }, { "iexcl", 161 }, { "igrave", 236 }, { "infin", 8734 }, { "iquest", 191 }, { "iuml", 239 },
    { "lambda", 955 }, { "laquo", 171 }, { "larr", 8592 }, { "ldquo", 8220 }, { "le", 8804 }, { "lsaquo", 8249 },
    { "lsquo", 8216 }, { "lt", 60 }, { "macr", 175 }, { "mdash", 8212 }, { "micro", 181 }, { "middot", 183 },
    { "minus", 8722 }, { "mu", 956 }, { "nbsp", 160 }, { "ndash", 8211 }, { "ne", 8800 }, { "not", 172 },
    { "ntilde", 241 }, { "oacute", 243 }, { "ocirc", 244 }, { "oelig", 339 }, { "ograve", 242 }, { "omega", 969 },
    { "ordf", 170 }, { "ordm", 186 }, { "oslash", 248 }, { "otilde", 245 }, { "ouml", 246 }, { "para", 182 },
    { "permil", 8240 }, { "pi", 960 }, { "plusmn", 177 }, { "pound", 163 }, { "prime", 8242 }, { "quot", 34 },
    { "raquo", 187 }, { "rarr", 8594 }, { "rdquo", 8221 }, { "reg", 174 }, { "rsaquo", 8250 }, { "rsquo", 8217 },
    { "sbquo", 8218 }, { "sect", 167 }, { "shy", 173 }, { "sigma", 963 }, { "sup1", 185 }, { "sup2", 178 },
    { "sup3", 179 }, { "szlig", 223 }, { "theta", 952 }, { "thinsp", 8201 }, { "times", 215 }, { "trade", 8482 },
    { "uacute", 250 }, { "uarr", 8593 }, { "ucirc", 251 }, { "ugrave", 249 }, { "uml", 168 }, { "uuml", 252 },
    { "yacute", 253 }, { "yen", 165 }, { "yuml", 255 }, { "zwj", 8205 }, { "zwnj", 8204 },
};

/* Decode character references in s[0..n) into out (which may be s). */
static size_t decode_entities(const char *s, size_t n, char *out, bool attr)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        if (s[i] != '&') { out[o++] = s[i++]; continue; }
        size_t j = i + 1;
        uint32_t cp = 0;
        bool ok = false;
        if (j < n && s[j] == '#') {
            j++;
            bool hex = j < n && (s[j] == 'x' || s[j] == 'X');
            if (hex) j++;
            size_t d0 = j;
            while (j < n && (hex ? isxdigit((unsigned char)s[j]) : isdigit((unsigned char)s[j])) && j - d0 < 8) {
                cp = cp * (hex ? 16 : 10) + (uint32_t)(isdigit((unsigned char)s[j]) ? s[j] - '0'
                                                      : (tolower((unsigned char)s[j]) - 'a' + 10));
                j++;
            }
            ok = j > d0;
            if (ok && j < n && s[j] == ';') j++;
            if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
            if (cp >= 0x80 && cp < 0xA0) {
                static const uint16_t w[32] = { 0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6,
                    0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                    0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178 };
                cp = w[cp - 0x80];
            }
        } else {
            size_t k = j;
            while (k < n && isalnum((unsigned char)s[k]) && k - j < 10) k++;
            size_t l = k - j;
            for (unsigned e = 0; e < sizeof(ents) / sizeof(ents[0]) && l; e++) {
                if (strlen(ents[e].n) == l && !strncmp(ents[e].n, s + j, l)) {
                    bool semi = k < n && s[k] == ';';
                    /* in attributes "&copy=1" stays literal (URLs) */
                    if (!semi && attr && k < n && (s[k] == '=' || isalnum((unsigned char)s[k]))) break;
                    cp = ents[e].c;
                    ok = true;
                    j = k + (semi ? 1 : 0);
                    break;
                }
            }
        }
        if (!ok) { out[o++] = s[i++]; continue; }
        char tmp[4];
        int w = u8_put(tmp, cp);
        if ((size_t)w > j - i) { out[o++] = s[i++]; continue; }      /* never grows (in place) */
        memcpy(out + o, tmp, (size_t)w);
        o += (size_t)w;
        i = j;
    }
    return o;
}

/* ------------------------------------------------------------ element classes */

static const char *const void_tags[] = { "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
    "param", "source", "track", "wbr", "keygen", "frame", "basefont", "isindex", NULL };
static const char *const p_closers[] = { "address", "article", "aside", "blockquote", "center", "details", "dialog",
    "dir", "div", "dl", "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6",
    "header", "hgroup", "hr", "main", "menu", "nav", "ol", "p", "pre", "section", "summary", "table", "ul", "li",
    "dd", "dt", "listing", "plaintext", "xmp", NULL };
static const char *const head_tags[] = { "title", "meta", "link", "style", "script", "base", "noscript", NULL };
static const char *const scope_stop[] = { "table", "html", "td", "th", "caption", "marquee", "object", "template",
    "button", NULL };

static bool in_list(const char *t, const char *const *l)
{
    for (; *l; l++) if (!strcmp(t, *l)) return true;
    return false;
}

/* ------------------------------------------------------------ tree */

struct parser {
    struct dom *d;
    struct node *stack[256];
    int sp;
    bool in_body, in_template, after_head;
    int template_depth;
    int skip_depth;              /* inside <template>: drop everything */
};

static struct node *cur(struct parser *p) { return p->stack[p->sp - 1]; }

static void append(struct node *parent, struct node *n)
{
    n->parent = parent;
    n->prev = parent->last;
    if (parent->last) parent->last->next = n; else parent->first = n;
    parent->last = n;
}

void dom_remove(struct node *n)
{
    struct node *p = n->parent;
    if (!p) return;
    if (n->prev) n->prev->next = n->next; else p->first = n->next;
    if (n->next) n->next->prev = n->prev; else p->last = n->prev;
    n->parent = n->next = n->prev = NULL;
}

static struct node *new_elem(struct dom *d, const char *tag)
{
    struct node *n = ar_alloc(&d->ar, sizeof(*n));
    n->type = N_ELEM;
    n->tag = tag;
    n->form = -1;
    n->y_anchor = -1;
    d->nelems++;
    return n;
}

static void ensure_body(struct parser *p)
{
    if (p->in_body) return;
    struct dom *d = p->d;
    /* close head */
    while (p->sp > 1 && cur(p) != d->html) p->sp--;
    p->stack[p->sp++] = d->body;
    p->in_body = true;
}

static void pop_to(struct parser *p, int i) { if (i >= 1) p->sp = i; }

static int find_open(struct parser *p, const char *tag, const char *const *stop)
{
    for (int i = p->sp - 1; i >= 1; i--) {
        if (p->stack[i]->tag == tag) return i;
        if (stop && in_list(p->stack[i]->tag, stop)) return -1;
    }
    return -1;
}

static void close_if_open(struct parser *p, const char *tag, const char *const *stop)
{
    int i = find_open(p, tag, stop);
    if (i > 0) pop_to(p, i);
}

static void add_text(struct parser *p, const char *s, size_t n)
{
    if (!n || p->skip_depth) return;
    struct dom *d = p->d;
    if (!p->in_body) {
        bool ws = true;
        for (size_t i = 0; i < n; i++) if (!isspace((unsigned char)s[i])) { ws = false; break; }
        if (ws) return;
        struct node *c = cur(p);
        if (c == d->head || c == d->html) ensure_body(p);
    }
    struct node *parent = cur(p);
    /* text directly inside table structure goes before the table (foster parenting, simplified: dropped if blank) */
    if (parent->tag && (!strcmp(parent->tag, "table") || !strcmp(parent->tag, "tbody") || !strcmp(parent->tag, "tr") ||
                        !strcmp(parent->tag, "thead") || !strcmp(parent->tag, "tfoot"))) {
        bool ws = true;
        for (size_t i = 0; i < n; i++) if (!isspace((unsigned char)s[i])) { ws = false; break; }
        if (ws) return;
    }
    if (parent->last && parent->last->type == N_TEXT) {           /* merge */
        struct node *t = parent->last;
        char *nt = ar_alloc(&d->ar, t->tlen + n + 1);
        memcpy(nt, t->text, t->tlen);
        memcpy(nt + t->tlen, s, n);
        t->text = nt;
        t->tlen += (uint32_t)n;
        return;
    }
    struct node *t = ar_alloc(&d->ar, sizeof(*t));
    t->type = N_TEXT;
    t->form = -1;
    t->y_anchor = -1;
    t->text = ar_strndup(&d->ar, s, n);
    t->tlen = (uint32_t)n;
    append(parent, t);
}

static void open_tag(struct parser *p, struct node *n, bool self_closing)
{
    struct dom *d = p->d;
    const char *t = n->tag;
    if (p->skip_depth) { if (!strcmp(t, "template")) p->skip_depth++; return; }
    if (!strcmp(t, "template")) { p->skip_depth = 1; return; }
    if (!strcmp(t, "html")) {                       /* merge attributes */
        for (int i = 0; i < n->nattrs; i++) if (!node_attr(d->html, n->attrs[i].name))
            node_set_attr(d, d->html, n->attrs[i].name, n->attrs[i].value);
        return;
    }
    if (!strcmp(t, "head")) return;
    if (!strcmp(t, "body")) {
        for (int i = 0; i < n->nattrs; i++) node_set_attr(d, d->body, n->attrs[i].name, n->attrs[i].value);
        ensure_body(p);
        return;
    }
    if (!p->in_body && !in_list(t, head_tags)) ensure_body(p);
    if (p->in_body) {
        if (in_list(t, p_closers)) close_if_open(p, d->atoms.slot ? atom_find(&d->atoms, "p", 1) : NULL, scope_stop);
        if (!strcmp(t, "li")) close_if_open(p, atom_find(&d->atoms, "li", 2), (const char *const[]){ "ul", "ol", "menu", "table", NULL });
        if (!strcmp(t, "dt") || !strcmp(t, "dd")) {
            close_if_open(p, atom_find(&d->atoms, "dt", 2), (const char *const[]){ "dl", "table", NULL });
            close_if_open(p, atom_find(&d->atoms, "dd", 2), (const char *const[]){ "dl", "table", NULL });
        }
        if (!strcmp(t, "option") || !strcmp(t, "optgroup")) close_if_open(p, atom_find(&d->atoms, "option", 6), (const char *const[]){ "select", NULL });
        if (!strcmp(t, "tr")) {
            close_if_open(p, atom_find(&d->atoms, "td", 2), (const char *const[]){ "table", NULL });
            close_if_open(p, atom_find(&d->atoms, "th", 2), (const char *const[]){ "table", NULL });
            close_if_open(p, atom_find(&d->atoms, "tr", 2), (const char *const[]){ "table", NULL });
        }
        if (!strcmp(t, "td") || !strcmp(t, "th")) {
            close_if_open(p, atom_find(&d->atoms, "td", 2), (const char *const[]){ "table", "tr", NULL });
            close_if_open(p, atom_find(&d->atoms, "th", 2), (const char *const[]){ "table", "tr", NULL });
        }
        if (!strcmp(t, "thead") || !strcmp(t, "tbody") || !strcmp(t, "tfoot")) {
            const char *const stop[] = { "table", NULL };
            close_if_open(p, atom_find(&d->atoms, "tr", 2), stop);
            close_if_open(p, atom_find(&d->atoms, "thead", 5), stop);
            close_if_open(p, atom_find(&d->atoms, "tbody", 5), stop);
            close_if_open(p, atom_find(&d->atoms, "tfoot", 5), stop);
        }
        if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
            struct node *c = cur(p);
            if (c->tag && c->tag[0] == 'h' && c->tag[1] >= '1' && c->tag[1] <= '6' && !c->tag[2]) p->sp--;
        }
        if (!strcmp(t, "a")) close_if_open(p, n->tag, scope_stop);   /* no nested links */
        if (!strcmp(t, "button")) close_if_open(p, n->tag, NULL);
        if (!strcmp(t, "form") && find_open(p, n->tag, NULL) > 0) return;
    }
    append(cur(p), n);
    if (!self_closing && !in_list(t, void_tags) && p->sp < 255) p->stack[p->sp++] = n;
}

static void close_tag(struct parser *p, const char *t)
{
    struct dom *d = p->d;
    if (!strcmp(t, "template")) { if (p->skip_depth) p->skip_depth--; return; }
    if (p->skip_depth) return;
    if (!strcmp(t, "head")) return;
    if (!strcmp(t, "body") || !strcmp(t, "html")) return;     /* keep content after </body> in body */
    if (!strcmp(t, "p") && find_open(p, atom_find(&d->atoms, "p", 1), scope_stop) < 0) {
        ensure_body(p);
        struct node *n = new_elem(d, atom_lower(&d->atoms, "p", 1));
        append(cur(p), n);                                       /* </p> alone makes an empty p */
        return;
    }
    if (!strcmp(t, "br")) { ensure_body(p); append(cur(p), new_elem(d, atom_lower(&d->atoms, "br", 2))); return; }
    const char *a = atom_find(&d->atoms, t, strlen(t));
    if (!a) return;
    bool heading = t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2];
    for (int i = p->sp - 1; i >= 1; i--) {
        const char *s = p->stack[i]->tag;
        if (s == a || (heading && s[0] == 'h' && s[1] >= '1' && s[1] <= '6' && !s[2])) { pop_to(p, i); return; }
        /* do not close across these unless explicitly asked */
        if (!strcmp(s, "table") && strcmp(t, "table")) return;
        if ((!strcmp(s, "td") || !strcmp(s, "th")) && (!strcmp(t, "tr") || !strcmp(t, "tbody"))) continue;
    }
}

/* ------------------------------------------------------------ attributes */

const char *node_attr(const struct node *n, const char *name)
{
    if (!n) return NULL;
    for (int i = 0; i < n->nattrs; i++)
        if (n->attrs[i].name == name || !strcmp(n->attrs[i].name, name)) return n->attrs[i].value;
    return NULL;
}

void node_set_attr(struct dom *d, struct node *n, const char *name, const char *value)
{
    const char *a = atom_lower(&d->atoms, name, strlen(name));
    for (int i = 0; i < n->nattrs; i++)
        if (n->attrs[i].name == a) { n->attrs[i].value = ar_strdup(&d->ar, value); return; }
    struct attr *na = ar_alloc(&d->ar, sizeof(*na) * (size_t)(n->nattrs + 1));
    if (n->nattrs) memcpy(na, n->attrs, sizeof(*na) * n->nattrs);
    na[n->nattrs].name = a;
    na[n->nattrs].value = ar_strdup(&d->ar, value);
    n->attrs = na;
    n->nattrs++;
    if (a == d->a_id) n->id = atom(&d->atoms, value, strlen(value));
}

static void set_classes(struct dom *d, struct node *n, const char *v)
{
    int cnt = 0;
    for (const char *s = v; *s;) {
        while (isspace((unsigned char)*s)) s++;
        if (!*s) break;
        cnt++;
        while (*s && !isspace((unsigned char)*s)) s++;
    }
    if (!cnt) return;
    n->cls = ar_alloc(&d->ar, sizeof(*n->cls) * (size_t)cnt);
    n->ncls = 0;
    for (const char *s = v; *s;) {
        while (isspace((unsigned char)*s)) s++;
        if (!*s) break;
        const char *e = s;
        while (*e && !isspace((unsigned char)*e)) e++;
        n->cls[n->ncls++] = atom(&d->atoms, s, (size_t)(e - s));
        s = e;
    }
}

bool node_is(const struct node *n, const char *tag) { return n && n->type == N_ELEM && !strcmp(n->tag, tag); }

struct node *node_find(struct node *root, const char *tag)
{
    for (struct node *c = root ? root->first : NULL; c; c = c->next) {
        if (node_is(c, tag)) return c;
        struct node *r = node_find(c, tag);
        if (r) return r;
    }
    return NULL;
}

void node_text(const struct node *n, struct buf *out)
{
    if (n->type == N_TEXT) { buf_add(out, n->text, n->tlen); return; }
    for (struct node *c = n->first; c; c = c->next) node_text(c, out);
}

void dom_index_siblings(struct node *n)
{
    int ci = 0;
    for (struct node *c = n->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        c->child_index = (uint16_t)++ci;
        int ti = 0;
        for (struct node *s = n->first; s && s != c; s = s->next) if (s->type == N_ELEM && s->tag == c->tag) ti++;
        c->type_index = (uint16_t)(ti + 1);
    }
    for (struct node *c = n->first; c; c = c->next) {
        if (c->type != N_ELEM) continue;
        c->sib_count = (uint16_t)ci;
        int tc = 0;
        for (struct node *s = n->first; s; s = s->next) if (s->type == N_ELEM && s->tag == c->tag) tc++;
        c->type_count = (uint16_t)tc;
        dom_index_siblings(c);
    }
}

/* ------------------------------------------------------------ tokenizer */

static bool raw_text_tag(const char *t) { return !strcmp(t, "script") || !strcmp(t, "style") || !strcmp(t, "xmp") ||
                                                 !strcmp(t, "iframe") || !strcmp(t, "noembed") || !strcmp(t, "noframes"); }
static bool rcdata_tag(const char *t) { return !strcmp(t, "title") || !strcmp(t, "textarea"); }

int g_html_scripts;              /* scripts seen by the last parse (page.c reads it) */

static void parse_into(struct parser *P, const char *s, size_t n, const char *url)
{
    struct dom *d = P->d;
    const char *e = s + n;
    const char *text = s;
    const char *q = s;
    while (q < e) {
        if (*q != '<') { q++; continue; }
        const char *lt = q;
        /* comment / doctype / CDATA / processing instruction */
        if (q + 1 < e && (q[1] == '!' || q[1] == '?')) {
            if (text < lt) {
                char *t = ar_strndup(&d->ar, text, (size_t)(lt - text));
                add_text(P, t, decode_entities(t, (size_t)(lt - text), t, false));
            }
            const char *end;
            if (q + 3 < e && q[2] == '-' && q[3] == '-') {
                end = q + 4;
                while (end + 2 < e && !(end[0] == '-' && end[1] == '-' && end[2] == '>')) end++;
                end = end + 2 < e ? end + 3 : e;
            } else if (q + 8 < e && !strncmp(q, "<![CDATA[", 9)) {
                end = q + 9;
                while (end + 2 < e && strncmp(end, "]]>", 3)) end++;
                add_text(P, q + 9, (size_t)(end - q - 9));
                end = end + 2 < e ? end + 3 : e;
            } else {
                end = memchr(q, '>', (size_t)(e - q));
                end = end ? end + 1 : e;
            }
            q = text = end;
            continue;
        }
        bool closing = q + 1 < e && q[1] == '/';
        const char *t0 = q + (closing ? 2 : 1);
        if (t0 >= e || !isalpha((unsigned char)*t0)) { q++; continue; }     /* "a < b" */
        if (text < lt) {
            char *t = ar_strndup(&d->ar, text, (size_t)(lt - text));
            add_text(P, t, decode_entities(t, (size_t)(lt - text), t, false));
        }
        const char *t1 = t0;
        while (t1 < e && !isspace((unsigned char)*t1) && *t1 != '>' && *t1 != '/') t1++;
        const char *tag = atom_lower(&d->atoms, t0, (size_t)(t1 - t0));
        /* attributes */
        struct attr attrs[64];
        int na = 0;
        const char *a = t1;
        bool self = false;
        while (a < e && *a != '>') {
            while (a < e && (isspace((unsigned char)*a) || *a == '/')) { if (*a == '/' && a + 1 < e && a[1] == '>') self = true; a++; }
            if (a >= e || *a == '>') break;
            const char *an = a;
            while (a < e && !isspace((unsigned char)*a) && *a != '=' && *a != '>' && !(*a == '/' && a + 1 < e && a[1] == '>')) a++;
            const char *ane = a;
            while (a < e && isspace((unsigned char)*a)) a++;
            const char *v = NULL, *ve = NULL;
            if (a < e && *a == '=') {
                a++;
                while (a < e && isspace((unsigned char)*a)) a++;
                if (a < e && (*a == '"' || *a == '\'')) {
                    char qc = *a++;
                    v = a;
                    while (a < e && *a != qc) a++;
                    ve = a;
                    if (a < e) a++;
                } else {
                    v = a;
                    while (a < e && !isspace((unsigned char)*a) && *a != '>') a++;
                    ve = a;
                }
            }
            if (!closing && na < 64 && ane > an) {
                const char *nm = atom_lower(&d->atoms, an, (size_t)(ane - an));
                bool dup = false;
                for (int i = 0; i < na; i++) if (attrs[i].name == nm) dup = true;
                if (!dup) {
                    attrs[na].name = nm;
                    if (v) {
                        char *val = ar_strndup(&d->ar, v, (size_t)(ve - v));
                        val[decode_entities(val, (size_t)(ve - v), val, true)] = 0;
                        attrs[na].value = val;
                    } else attrs[na].value = ar_strdup(&d->ar, "");
                    na++;
                }
            }
        }
        q = a < e ? a + 1 : e;
        text = q;
        if (closing) { close_tag(P, tag); continue; }
        if (!strcmp(tag, "script")) g_html_scripts++;
        struct node *el = new_elem(d, tag);
        if (na) {
            el->attrs = ar_alloc(&d->ar, sizeof(struct attr) * (size_t)na);
            memcpy(el->attrs, attrs, sizeof(struct attr) * (size_t)na);
            el->nattrs = (uint16_t)na;
            for (int i = 0; i < na; i++) {
                if (attrs[i].name == d->a_id && attrs[i].value[0]) el->id = atom(&d->atoms, attrs[i].value, strlen(attrs[i].value));
                else if (attrs[i].name == d->a_class) set_classes(d, el, attrs[i].value);
            }
        }
        /* raw text elements: find the matching end tag */
        if (!self && (raw_text_tag(tag) || rcdata_tag(tag))) {
            size_t tl = strlen(tag);
            const char *c = q;
            while (c < e) {
                c = memchr(c, '<', (size_t)(e - c));
                if (!c) { c = e; break; }
                if (c + 2 + tl <= e && c[1] == '/' && !strncasecmp(c + 2, tag, tl) &&
                    (c + 2 + tl == e || !isalnum((unsigned char)c[2 + tl]))) break;
                c++;
            }
            const char *body = q;
            size_t bl = (size_t)(c - q);
            const char *gt = c < e ? memchr(c, '>', (size_t)(e - c)) : NULL;
            q = text = gt ? gt + 1 : e;
            if (!strcmp(tag, "script") || !strcmp(tag, "iframe") || !strcmp(tag, "noembed") || !strcmp(tag, "noframes")) {
                /* keep the element (for counting / iframes' src) without content */
                if (strcmp(tag, "script")) open_tag(P, el, true);
                else {
                    /* the source stays with the element: the script engine runs it (js.c) */
                    open_tag(P, el, true);
                    el->text = ar_strndup(&d->ar, body, bl);
                    el->tlen = (uint32_t)bl;
                }
                continue;
            }
            if (!strcmp(tag, "title")) {
                if (!d->title[0]) {
                    char *t = ar_strndup(&d->ar, body, bl);
                    t[decode_entities(t, bl, t, false)] = 0;
                    /* collapse whitespace */
                    char *w = d->title;
                    bool sp = true;
                    for (char *r = t; *r && w < d->title + sizeof(d->title) - 1; r++) {
                        if (isspace((unsigned char)*r)) { if (!sp) *w++ = ' '; sp = true; }
                        else { *w++ = *r; sp = false; }
                    }
                    while (w > d->title && w[-1] == ' ') w--;
                    *w = 0;
                }
                continue;
            }
            open_tag(P, el, true);
            char *t = ar_strndup(&d->ar, body, bl);
            size_t tlen = rcdata_tag(tag) ? decode_entities(t, bl, t, false) : bl;
            t[tlen] = 0;
            struct node *tn = ar_alloc(&d->ar, sizeof(*tn));
            tn->type = N_TEXT;
            tn->form = -1;
            tn->y_anchor = -1;
            tn->text = t;
            tn->tlen = (uint32_t)tlen;
            if (!strcmp(tag, "textarea") && tlen && t[0] == '\n') { tn->text++; tn->tlen--; }
            append(el, tn);
            continue;
        }
        if (!strcmp(tag, "base") && !d->base[0]) {}
        if (!strcmp(tag, "base")) {
            const char *h = node_attr(el, "href");
            if (h) { char b[2048]; url_resolve(url, h, b, sizeof(b)); snprintf(d->base, sizeof(d->base), "%s", b); }
        }
        if (!strcmp(tag, "meta")) {
            const char *cs = node_attr(el, "charset");
            const char *he = node_attr(el, "http-equiv");
            const char *ct = node_attr(el, "content");
            if (cs) snprintf(d->charset, sizeof(d->charset), "%s", cs);
            else if (he && ct && ci_eq(he, "content-type")) {
                const char *x = ci_str(ct, "charset=");
                if (x) { snprintf(d->charset, sizeof(d->charset), "%s", x + 8); d->charset[strcspn(d->charset, "; \"")] = 0; }
            }
        }
        open_tag(P, el, self);
        if (!strcmp(tag, "pre") || !strcmp(tag, "listing")) {     /* a newline right after <pre> is ignored */
            if (q < e && *q == '\n') q = text = q + 1;
            else if (q + 1 < e && q[0] == '\r' && q[1] == '\n') q = text = q + 2;
        }
    }
    if (text < e) {
        char *t = ar_strndup(&d->ar, text, (size_t)(e - text));
        add_text(P, t, decode_entities(t, (size_t)(e - text), t, false));
    }
}

struct dom *html_parse(const char *s, size_t n, const char *url)
{
    struct dom *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->atoms.ar = &d->ar;
    d->a_class = atom(&d->atoms, "class", 5);
    d->a_id = atom(&d->atoms, "id", 2);
    d->a_style = atom(&d->atoms, "style", 5);
    d->a_href = atom(&d->atoms, "href", 4);
    d->a_src = atom(&d->atoms, "src", 3);
    atom(&d->atoms, "p", 1); atom(&d->atoms, "li", 2); atom(&d->atoms, "dt", 2); atom(&d->atoms, "dd", 2);
    atom(&d->atoms, "td", 2); atom(&d->atoms, "th", 2); atom(&d->atoms, "tr", 2); atom(&d->atoms, "option", 6);
    atom(&d->atoms, "thead", 5); atom(&d->atoms, "tbody", 5); atom(&d->atoms, "tfoot", 5);
    snprintf(d->base, sizeof(d->base), "%s", url);
    d->doc = ar_alloc(&d->ar, sizeof(*d->doc));
    d->doc->type = N_DOC;
    d->doc->form = -1;
    d->html = new_elem(d, atom(&d->atoms, "html", 4));
    d->head = new_elem(d, atom(&d->atoms, "head", 4));
    d->body = new_elem(d, atom(&d->atoms, "body", 4));
    append(d->doc, d->html);
    append(d->html, d->head);
    append(d->html, d->body);
    struct parser p = { .d = d };
    p.stack[0] = d->html;
    p.stack[1] = d->head;
    p.sp = 2;
    g_html_scripts = 0;
    parse_into(&p, s, n, url);
    dom_index_siblings(d->doc);
    return d;
}

/* innerHTML / insertAdjacentHTML / document.write: parse into an existing
 * element of the same document (same atoms and arena). */
void html_parse_fragment(struct dom *d, struct node *parent, const char *s, size_t n)
{
    struct parser p = { .d = d, .in_body = true };
    p.stack[0] = parent;
    p.sp = 1;
    parse_into(&p, s, n, d->base);
    dom_index_siblings(parent);
}

struct node *dom_new_elem(struct dom *d, const char *tag)
{
    return new_elem(d, atom_lower(&d->atoms, tag, strlen(tag)));
}

struct node *dom_new_text(struct dom *d, const char *s)
{
    struct node *t = ar_alloc(&d->ar, sizeof(*t));
    t->type = N_TEXT;
    t->form = -1;
    t->y_anchor = -1;
    t->text = ar_strdup(&d->ar, s);
    t->tlen = (uint32_t)strlen(s);
    return t;
}

void dom_append(struct node *parent, struct node *n) { append(parent, n); }

void dom_free(struct dom *d)
{
    if (!d) return;
    free(d->atoms.slot);
    ar_free(&d->ar);
    free(d);
}
