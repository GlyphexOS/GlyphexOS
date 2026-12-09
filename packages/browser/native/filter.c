/*
 * GlyphexOS web engine: content blocking and the reader view.
 *
 * Blocking (on by default, can be switched off per site):
 *   - requests to ~200 well-known ad / tracking / analytics hosts (built in),
 *     plus "||host^" and "||host/path" rules and "@@" exceptions from
 *     /etc/glyphex/adblock.txt and ~/.config/org.glyphex.browser/adblock.txt
 *     (an EasyList-style subset: drop in a list from the web);
 *   - element hiding: built-in generic rules for ad slots, cookie / consent
 *     banners, newsletter and app popups, plus "##selector" and
 *     "site.com##selector" rules from the same files, turned into a
 *     display:none style sheet.
 * Sites with blocking switched off are listed (one host per line) in
 * ~/.config/org.glyphex.browser/adblock-off.txt.
 *
 * Reader view: a small Readability-style extractor - scores paragraphs and
 * their containers, keeps the best container (or <article>), cleans it, and
 * puts the title and site above it.
 */
#define LOG_TAG "web"
#include "web_internal.h"
#include <glyphex/paths.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define CONF_DIR  GX_CONFIG_DIR "/org.glyphex.browser"
#define SYS_RULES "/etc/glyphex/adblock.txt"
#define USER_RULES CONF_DIR "/adblock.txt"
#define OFF_LIST  CONF_DIR "/adblock-off.txt"

static const char *const builtin_hosts[] = {
    "doubleclick.net", "googlesyndication.com", "googleadservices.com", "google-analytics.com", "googletagmanager.com",
    "googletagservices.com", "adservice.google.com", "pagead2.googlesyndication.com", "imasdk.googleapis.com",
    "adnxs.com", "adsrvr.org", "advertising.com", "amazon-adsystem.com", "aax.amazon-adsystem.com", "adform.net",
    "adroll.com", "taboola.com", "outbrain.com", "criteo.com", "criteo.net", "pubmatic.com", "rubiconproject.com",
    "openx.net", "casalemedia.com", "indexww.com", "smartadserver.com", "teads.tv", "yieldmo.com", "sharethrough.com",
    "triplelift.com", "33across.com", "media.net", "bidswitch.net", "contextweb.com", "lijit.com", "sovrn.com",
    "spotxchange.com", "springserve.com", "zemanta.com", "revcontent.com", "mgid.com", "adblade.com", "content.ad",
    "scorecardresearch.com", "quantserve.com", "quantcount.com", "chartbeat.com", "chartbeat.net", "hotjar.com",
    "mouseflow.com", "crazyegg.com", "fullstory.com", "mixpanel.com", "segment.io", "segment.com", "amplitude.com",
    "newrelic.com", "nr-data.net", "bugsnag.com", "sentry.io", "branch.io", "app.link", "adjust.com",
    "appsflyer.com", "kochava.com", "facebook.net", "connect.facebook.net", "pixel.facebook.com", "ads-twitter.com",
    "static.ads-twitter.com", "analytics.twitter.com", "ads.linkedin.com", "px.ads.linkedin.com", "snap.licdn.com",
    "bat.bing.com", "clarity.ms", "ads.yahoo.com", "analytics.yahoo.com", "yieldmanager.com", "moatads.com",
    "moatpixel.com", "doubleverify.com", "adsafeprotected.com", "iasds01.com", "serving-sys.com", "flashtalking.com",
    "innovid.com", "tremorhub.com", "adcolony.com", "applovin.com", "unityads.unity3d.com", "inmobi.com",
    "mopub.com", "smaato.net", "tapjoy.com", "vungle.com", "chartboost.com", "admob.com", "onetrust.com",
    "cookielaw.org", "cookiebot.com", "consensu.org", "quantcast.com", "trustarc.com", "evidon.com",
    "privacy-mgmt.com", "sp-prod.net", "usercentrics.eu", "didomi.io", "cookiepro.com", "iubenda.com",
    "optimizely.com", "demdex.net", "omtrdc.net", "everesttech.net", "krxd.net", "bluekai.com", "exelator.com",
    "rlcdn.com", "liveramp.com", "tapad.com", "agkn.com", "adsymptotic.com", "mathtag.com", "turn.com",
    "eyeota.net", "crwdcntrl.net", "lotame.com", "addthis.com", "addtoany.com", "sharethis.com", "disqusads.com",
    "zergnet.com", "nativo.com", "ampproject.net", "adpushup.com", "ezoic.net", "ezodn.com", "mediavine.com",
    "adthrive.com", "raptive.com", "carbonads.com", "buysellads.com", "propellerads.com", "popads.net",
    "popcash.net", "adcash.com", "exoclick.com", "juicyads.com", "trafficjunky.net", "hilltopads.net",
    "onclickads.net", "admaven.com", "pushwoosh.com", "onesignal.com", "pushcrew.com", "subscribers.com",
    "intercom.io", "intercomcdn.com", "drift.com", "zopim.com", "livechatinc.com", "tawk.to", "hs-analytics.net",
    "hs-banner.com", "hsadspixel.net", "hubspot.net", "marketo.net", "pardot.com", "statcounter.com",
    "matomo.cloud", "plausible.io", "heapanalytics.com", "kissmetrics.com", "woopra.com", "yandex.ru/metrika",
    "mc.yandex.ru", "top-fwz1.mail.ru", "tns-counter.ru", "gemius.pl", "adocean.pl", "adition.com", "ligatus.com",
    "plista.com", "yieldlab.net", "stroeerdigitalmedia.de", "adtech.de", "netletix.com", "permutive.com",
    "permutive.app", "id5-sync.com", "prebid.org", "pbstck.com", "confiant-integrations.net", "cdn.confiant.com",
    NULL,
};

/* generic element hiding (ad slots, consent banners, popups) */
static const char builtin_css[] =
    ".adsbygoogle,ins.adsbygoogle,[id^=\"div-gpt-ad\"],[id^=\"google_ads_\"],[id^=\"ad-slot\"],[class^=\"ad-slot\"],"
    ".ad-slot,.ad-container,.ad-wrapper,.ad-unit,.ad-banner,.adbanner,.adbox,.ad-box,.advert,.advertisement,"
    ".advertising,.ads-container,.ad_container,.adContainer,.adWrapper,.dfp-ad,.gpt-ad,.sponsored-content,"
    "[data-ad-slot],[data-google-query-id],[data-ad],[data-ad-unit],[data-adunit],aside[aria-label=\"advertisement\"],"
    "[aria-label=\"Advertisement\"],[aria-label=\"advertisement\"],.OUTBRAIN,.ob-widget,[id^=\"taboola\"],.trc_related_container,"
    "#onetrust-consent-sdk,#onetrust-banner-sdk,.onetrust-pc-dark-filter,#CybotCookiebotDialog,.cc-window,.cc-banner,"
    "#cookie-notice,#cookie-banner,.cookie-banner,.cookie-consent,.cookie-notice,#cookieConsent,.cookieConsent,"
    "#gdpr-banner,.gdpr-banner,.fc-consent-root,#sp_message_container,[id^=\"sp_message_container\"],.qc-cmp2-container,"
    "#usercentrics-root,#didomi-host,.truste_box_overlay,#truste-consent-track,.osano-cm-window,"
    ".newsletter-popup,.newsletter-modal,.modal-backdrop,.popup-overlay,#app-banner,.smartbanner,.app-banner,"
    ".push-notification-prompt,#credential_picker_container,.tp-modal,.tp-backdrop,"
    ".result--ad,.results--ads,.badge--ad,[data-testid=\"ad\"],.sponsored,.promoted-link"
    "{display:none!important}";

static char **hosts;          /* blocked hosts */
static int nhosts;
static char **paths;          /* "host/path" prefixes */
static int npaths;
static char **allow;          /* @@ exceptions (hosts) */
static int nallow;
static struct buf generic_css;      /* ##selector */
static struct { char *site; char *sel; } *site_sel;
static int nsite_sel;
static char **off_sites;
static int noff;
static bool loaded;

static void push(char ***arr, int *n, const char *s)
{
    char **na = realloc(*arr, sizeof(char *) * (size_t)(*n + 1));
    if (!na) return;
    *arr = na;
    na[(*n)++] = strdup(s);
}

static void load_rules(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    int rules = 0;
    while (fgets(line, sizeof(line), f)) {
        char *s = trim_inplace(line);
        if (!*s || *s == '!' || *s == '[' || (*s == '#' && s[1] != '#')) continue;
        char *cos = strstr(s, "##");
        if (cos) {
            if (strstr(s, "#@#") || strstr(s, "#?#") || strstr(s, "#$#") || strstr(cos + 2, ":-abp") || strstr(cos + 2, ":has(")) continue;
            if (cos == s) {
                if (generic_css.len) buf_addc(&generic_css, ',');
                buf_adds(&generic_css, cos + 2);
            } else {
                *cos = 0;
                void *na = realloc(site_sel, sizeof(*site_sel) * (size_t)(nsite_sel + 1));
                if (!na) continue;
                site_sel = na;
                site_sel[nsite_sel].site = strdup(s);
                site_sel[nsite_sel].sel = strdup(cos + 2);
                nsite_sel++;
            }
            rules++;
            continue;
        }
        bool exc = !strncmp(s, "@@", 2);
        if (exc) s += 2;
        if (strncmp(s, "||", 2)) continue;              /* only host anchored network rules */
        s += 2;
        char *dollar = strchr(s, '$');
        if (dollar) {
            /* skip rules limited to some request types / sites we cannot honour exactly */
            if (strstr(dollar, "domain=") || strstr(dollar, "~") || strstr(dollar, "popup")) continue;
            *dollar = 0;
        }
        char *caret = strchr(s, '^');
        size_t l = strcspn(s, "^/*");
        if (caret && (size_t)(caret - s) == l && (caret[1] == 0 || caret[1] == '|')) {
            s[l] = 0;
            if (exc) push(&allow, &nallow, s); else push(&hosts, &nhosts, s);
        } else if (!exc && s[l] == '/' && !strchr(s, '*')) {
            push(&paths, &npaths, s);
        }
        rules++;
    }
    fclose(f);
    (void)rules;
}

static void load_off(void)
{
    FILE *f = fopen(OFF_LIST, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *s = trim_inplace(line);
        if (*s) push(&off_sites, &noff, s);
    }
    fclose(f);
}

void adblock_init(void)
{
    if (loaded) return;
    loaded = true;
    for (int i = 0; builtin_hosts[i]; i++) {
        if (strchr(builtin_hosts[i], '/')) push(&paths, &npaths, builtin_hosts[i]);
        else push(&hosts, &nhosts, builtin_hosts[i]);
    }
    load_rules(SYS_RULES);
    load_rules(USER_RULES);
    load_off();
}

void web_adblock_reload(void)
{
    for (int i = 0; i < nhosts; i++) free(hosts[i]);
    for (int i = 0; i < npaths; i++) free(paths[i]);
    for (int i = 0; i < nallow; i++) free(allow[i]);
    for (int i = 0; i < nsite_sel; i++) { free(site_sel[i].site); free(site_sel[i].sel); }
    for (int i = 0; i < noff; i++) free(off_sites[i]);
    free(hosts); free(paths); free(allow); free(site_sel); free(off_sites);
    hosts = paths = allow = off_sites = NULL;
    site_sel = NULL;
    nhosts = npaths = nallow = nsite_sel = noff = 0;
    buf_free(&generic_css);
    loaded = false;
    adblock_init();
}

static bool host_matches(const char *host, const char *dom)
{
    size_t hl = strlen(host), dl = strlen(dom);
    if (hl < dl) return false;
    if (strcasecmp(host + hl - dl, dom)) return false;
    return hl == dl || host[hl - dl - 1] == '.';
}

bool adblock_site_enabled(const char *host)
{
    adblock_init();
    for (int i = 0; i < noff; i++) if (host_matches(host, off_sites[i])) return false;
    return true;
}

void adblock_set_site(const char *host, bool enabled)
{
    adblock_init();
    char site[256];
    site_of(host, site, sizeof(site));
    for (int i = 0; i < noff; i++)
        if (!strcasecmp(off_sites[i], site)) {
            if (enabled) { free(off_sites[i]); off_sites[i] = off_sites[--noff]; }
            goto save;
        }
    if (!enabled) push(&off_sites, &noff, site);
save:
    mkdir(GX_CONFIG_DIR, 0755);
    mkdir(CONF_DIR, 0755);
    FILE *f = fopen(OFF_LIST, "w");
    if (!f) return;
    for (int i = 0; i < noff; i++) fprintf(f, "%s\n", off_sites[i]);
    fclose(f);
}

bool adblock_url_blocked(const char *url, const char *page_host)
{
    adblock_init();
    struct url u;
    if (url_parse(url, &u) < 0 || !u.host[0]) return false;
    if (page_host && same_site(u.host, page_host) && !host_matches(u.host, "doubleclick.net")) return false;   /* first party */
    for (int i = 0; i < nallow; i++) if (host_matches(u.host, allow[i])) return false;
    for (int i = 0; i < nhosts; i++) if (host_matches(u.host, hosts[i])) return true;
    if (npaths) {
        char hp[2400];
        snprintf(hp, sizeof(hp), "%s%s", u.host, u.path);
        for (int i = 0; i < npaths; i++) {
            const char *slash = strchr(paths[i], '/');
            size_t hl = slash ? (size_t)(slash - paths[i]) : strlen(paths[i]);
            char h[256];
            snprintf(h, sizeof(h), "%.*s", (int)hl, paths[i]);
            if (host_matches(u.host, h) && slash && !strncmp(u.path, slash, strlen(slash))) return true;
        }
    }
    return false;
}

char *adblock_css(const char *page_host)
{
    adblock_init();
    struct buf b = { 0 };
    buf_adds(&b, builtin_css);
    if (generic_css.len) { buf_add(&b, generic_css.p, generic_css.len); buf_adds(&b, "{display:none!important}"); }
    for (int i = 0; i < nsite_sel; i++) {
        /* "a.com,b.org##sel" */
        char sites[512];
        snprintf(sites, sizeof(sites), "%s", site_sel[i].site);
        char *save;
        for (char *s = strtok_r(sites, ",", &save); s; s = strtok_r(NULL, ",", &save))
            if (*s != '~' && page_host && host_matches(page_host, s)) {
                buf_adds(&b, site_sel[i].sel);
                buf_adds(&b, "{display:none!important}");
                break;
            }
    }
    return buf_cstr(&b);
}

int adblock_hide_frames(struct dom *d, const char *page_host)
{
    int n = 0;
    struct node *stack[512];
    int sp = 0;
    stack[sp++] = d->doc;
    while (sp) {
        struct node *x = stack[--sp];
        if (x->type == N_ELEM && (node_is(x, "iframe") || node_is(x, "img") || node_is(x, "embed") || node_is(x, "object"))) {
            const char *src = node_attr(x, "src");
            if (!src) src = node_attr(x, "data");
            if (src && *src && strncmp(src, "data:", 5)) {
                char u[2048];
                url_resolve(d->base, src, u, sizeof(u));
                if (adblock_url_blocked(u, page_host)) { x->flags |= NF_HIDDEN; n++; continue; }
            }
            /* tracking pixels */
            const char *w = node_attr(x, "width"), *h = node_attr(x, "height");
            if (node_is(x, "img") && w && h && atoi(w) <= 1 && atoi(h) <= 1) { x->flags |= NF_HIDDEN; continue; }
        }
        for (struct node *c = x->first; c && sp < 512; c = c->next) if (c->type == N_ELEM || c->type == N_DOC) stack[sp++] = c;
    }
    return n;
}

/* ------------------------------------------------------------ reader view */

static bool matches_any(const char *s, const char *const *words)
{
    if (!s) return false;
    for (int i = 0; words[i]; i++) if (ci_str(s, words[i])) return true;
    return false;
}

static const char *const negative[] = { "comment", "footer", "footnote", "sidebar", "side-bar", "nav", "menu", "share",
    "social", "related", "recommend", "promo", "sponsor", "widget", "banner", "cookie", "subscribe", "newsletter",
    "popup", "modal", "masthead", "breadcrumb", "pagination", "tags", "author-bio", "outbrain", "taboola", "advert",
    "-ad-", "ad-slot", "hidden", "skip", "toolbar", "byline-share", "most-popular", "trending", NULL };
static const char *const positive[] = { "article", "body", "content", "entry", "main", "page", "post", "text", "story",
    "blog", "prose", "chapter", NULL };

static int text_len(const struct node *n, int *link_len)
{
    if (n->type == N_TEXT) {
        int k = 0;
        for (uint32_t i = 0; i < n->tlen; i++) if (!isspace((unsigned char)n->text[i])) k++;
        return k;
    }
    if (n->type != N_ELEM) return 0;
    if (node_is(n, "script") || node_is(n, "style")) return 0;
    int t = 0;
    for (struct node *c = n->first; c; c = c->next) {
        int lt = 0;
        int x = text_len(c, &lt);
        t += x;
        if (link_len) *link_len += node_is(c, "a") ? x : lt;
    }
    return t;
}

static int class_weight(const struct node *n)
{
    int w = 0;
    const char *cls = node_attr(n, "class"), *id = n->id;
    if (matches_any(cls, negative)) w -= 25;
    if (matches_any(cls, positive)) w += 25;
    if (id && matches_any(id, negative)) w -= 25;
    if (id && matches_any(id, positive)) w += 25;
    return w;
}

struct cand { struct node *n; float score; };

static void score_paragraphs(struct node *n, struct cand *c, int *nc, int max)
{
    for (struct node *k = n->first; k; k = k->next) {
        if (k->type != N_ELEM) continue;
        if (node_is(k, "script") || node_is(k, "style") || node_is(k, "nav") || node_is(k, "footer") || node_is(k, "aside")) continue;
        if (node_is(k, "p") || node_is(k, "pre") || node_is(k, "td") || node_is(k, "blockquote") ||
            (node_is(k, "div") && !node_find(k, "p") && !node_find(k, "div"))) {
            int len = text_len(k, NULL);
            if (len >= 25) {
                struct buf b = { 0 };
                node_text(k, &b);
                int commas = 0;
                for (size_t i = 0; i < b.len; i++) if (b.p[i] == ',') commas++;
                buf_free(&b);
                float s = 1.0f + (float)commas + (float)(len / 100 > 3 ? 3 : len / 100);
                struct node *targets[2] = { k->parent, k->parent ? k->parent->parent : NULL };
                for (int t = 0; t < 2; t++) {
                    struct node *p = targets[t];
                    if (!p || p->type != N_ELEM) continue;
                    int i;
                    for (i = 0; i < *nc; i++) if (c[i].n == p) break;
                    if (i == *nc) {
                        if (*nc >= max) continue;
                        c[i].n = p;
                        c[i].score = (float)class_weight(p) + (node_is(p, "article") ? 25.f : node_is(p, "div") ? 5.f : node_is(p, "section") ? 3.f : 0.f);
                        (*nc)++;
                    }
                    c[i].score += t == 0 ? s : s / 2;
                }
            }
        }
        score_paragraphs(k, c, nc, max);
    }
}

static void clean(struct node *n)
{
    for (struct node *k = n->first; k;) {
        struct node *next = k->next;
        if (k->type == N_ELEM) {
            bool drop = node_is(k, "script") || node_is(k, "style") || node_is(k, "nav") || node_is(k, "aside") ||
                        node_is(k, "footer") || node_is(k, "form") || node_is(k, "button") || node_is(k, "iframe") ||
                        node_is(k, "input") || node_is(k, "select") || node_is(k, "svg");
            if (!drop && (class_weight(k) < 0)) {
                int ll = 0, t = text_len(k, &ll);
                if (t < 400 || (t && ll * 2 > t)) drop = true;
            }
            if (!drop && (node_is(k, "ul") || node_is(k, "div"))) {
                int ll = 0, t = text_len(k, &ll);
                if (t > 0 && ll * 10 > t * 7 && t < 600) drop = true;          /* link farms */
            }
            if (drop) { dom_remove(k); k = next; continue; }
            /* page styles are gone in reader view; drop their presentational leftovers */
            clean(k);
        }
        k = next;
    }
}

int reader_extract(struct dom *d)
{
    if (!d->body) return -1;
    struct cand c[512];
    int nc = 0;
    score_paragraphs(d->body, c, &nc, 512);
    struct node *best = NULL;
    float bs = 0;
    for (int i = 0; i < nc; i++) {
        int ll = 0, t = text_len(c[i].n, &ll);
        float s = c[i].score * (1.0f - (t ? (float)ll / (float)t : 0));
        if (s > bs) { bs = s; best = c[i].n; }
    }
    /* a single <article> with most of the text wins */
    struct node *art = node_find(d->body, "article");
    if (art) {
        int at = text_len(art, NULL);
        if (at > 500 && (!best || at >= text_len(best, NULL))) best = art;
    }
    if (!best) {
        struct node *m = node_find(d->body, "main");
        if (m && text_len(m, NULL) > 200) best = m;
    }
    if (!best || text_len(best, NULL) < 200) return -1;
    /* widen to the parent when the best node holds only part of the article */
    if (best->parent && best->parent->type == N_ELEM && best->parent != d->body) {
        int bt = text_len(best, NULL), pt = text_len(best->parent, NULL);
        if (pt < bt * 13 / 10) best = best->parent;
    }
    /* title: an <h1> inside the article, else <title> */
    struct node *h1 = node_find(best, "h1");
    struct buf byline = { 0 };
    for (struct node *m = d->head ? d->head->first : NULL; m; m = m->next)
        if (node_is(m, "meta") && ci_eq(node_attr(m, "name"), "author") && node_attr(m, "content")) { buf_adds(&byline, node_attr(m, "content")); break; }
    dom_remove(best);
    for (struct node *k = d->body->first; k;) { struct node *nx = k->next; dom_remove(k); k = nx; }
    clean(best);
    if (!h1 && d->title[0]) {
        struct node *h = dom_new_elem(d, "h1");
        dom_append(h, dom_new_text(d, d->title));
        dom_append(d->body, h);
    } else if (h1) {
        dom_remove(h1);
        dom_append(d->body, h1);
    }
    char host[256];
    url_host(d->base, host, sizeof(host));
    struct node *by = dom_new_elem(d, "div");
    node_set_attr(d, by, "class", "gx-byline");
    by->cls = ar_alloc(&d->ar, sizeof(char *));
    by->cls[0] = atom(&d->atoms, "gx-byline", 9);
    by->ncls = 1;
    char line[400];
    snprintf(line, sizeof(line), "%s%s%s", host, byline.len ? " · " : "", byline.len ? byline.p : "");
    dom_append(by, dom_new_text(d, line));
    dom_append(d->body, by);
    dom_append(d->body, best);
    buf_free(&byline);
    dom_index_siblings(d->doc);
    return 0;
}

bool page_looks_js_only(struct dom *d, int nscripts)
{
    if (!d->body) return false;
    int t = text_len(d->body, NULL);
    if (t < 250 && nscripts >= 2) return true;
    struct buf b = { 0 };
    node_text(d->body, &b);
    bool msg = b.p && t < 1500 && (ci_str(b.p, "enable javascript") || ci_str(b.p, "javascript is required") ||
                                   ci_str(b.p, "javascript is disabled") || ci_str(b.p, "turn on javascript") ||
                                   ci_str(b.p, "you need to enable javascript"));
    buf_free(&b);
    return msg;
}
