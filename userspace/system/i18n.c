/*
 * GlyphexOS - languages and message catalogs (include/glyphex/i18n.h).
 */
#define LOG_TAG "i18n"
#include <glyphex/i18n.h>
#include <glyphex/paths.h>
#include <glyphex/settings.h>
#include <glyphex/config.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LOCALE_DIR "/usr/share/glyphex/locale"

/* Names are shown in the language itself, so anybody finds theirs. */
static const struct i18n_lang langs[] = {
    { "en", "English", "English", false, 0 },
    { "ar", "العربية", "Arabic", true, 6 },
    { "cs", "Čeština", "Czech", false, 1 },
    { "de", "Deutsch", "German", false, 1 },
    { "el", "Ελληνικά", "Greek", false, 1 },
    { "es", "Español", "Spanish", false, 1 },
    { "fa", "فارسی", "Persian", true, 6 },
    { "fr", "Français", "French", false, 1 },
    { "he", "עברית", "Hebrew", true, 0 },
    { "hi", "हिन्दी", "Hindi", false, 0 },
    { "id", "Bahasa Indonesia", "Indonesian", false, 1 },
    { "it", "Italiano", "Italian", false, 1 },
    { "ja", "日本語", "Japanese", false, 0 },
    { "ko", "한국어", "Korean", false, 0 },
    { "nl", "Nederlands", "Dutch", false, 1 },
    { "pl", "Polski", "Polish", false, 1 },
    { "pt", "Português", "Portuguese", false, 0 },
    { "ru", "Русский", "Russian", false, 1 },
    { "sv", "Svenska", "Swedish", false, 1 },
    { "th", "ไทย", "Thai", false, 0 },
    { "tr", "Türkçe", "Turkish", false, 1 },
    { "uk", "Українська", "Ukrainian", false, 1 },
    { "vi", "Tiếng Việt", "Vietnamese", false, 1 },
    { "zh", "中文", "Chinese", false, 1 },
};

static const struct i18n_lang *cur = &langs[0];
static struct i18n_catalog *sys_cat;

int i18n_count(void) { return (int)ARRAY_SIZE(langs); }
const struct i18n_lang *i18n_at(int i) { return i >= 0 && i < (int)ARRAY_SIZE(langs) ? &langs[i] : NULL; }
const struct i18n_lang *i18n_current(void) { return cur; }
const struct i18n_catalog *i18n_system(void) { return sys_cat; }

/* CLDR cardinal rules for whole numbers, in the order .po files use. */
int i18n_plural(long n)
{
    if (n < 0) n = -n;
    const char *l = cur->code;
    long d = n % 10, h = n % 100;
    if (!strcmp(l, "ja") || !strcmp(l, "ko") || !strcmp(l, "zh") || !strcmp(l, "vi") || !strcmp(l, "th") || !strcmp(l, "id")) return 0;
    if (!strcmp(l, "fr") || !strcmp(l, "pt") || !strcmp(l, "hi") || !strcmp(l, "fa")) return n > 1;
    if (!strcmp(l, "ru") || !strcmp(l, "uk"))
        return d == 1 && h != 11 ? 0 : d >= 2 && d <= 4 && (h < 12 || h > 14) ? 1 : 2;
    if (!strcmp(l, "pl")) return n == 1 ? 0 : d >= 2 && d <= 4 && (h < 12 || h > 14) ? 1 : 2;
    if (!strcmp(l, "cs")) return n == 1 ? 0 : n >= 2 && n <= 4 ? 1 : 2;
    if (!strcmp(l, "ar")) return n == 0 ? 0 : n == 1 ? 1 : n == 2 ? 2 : h >= 3 && h <= 10 ? 3 : h >= 11 ? 4 : 5;
    return n != 1;
}

/* ------------------------------------------------------------ catalogs */

struct msg { uint32_t hash; const char *id, *str; uint32_t next; int plural; };
struct i18n_catalog {
    char *text;                  /* every string, unescaped, one after the other */
    struct msg *m;
    uint32_t n, cap;
    uint32_t *bucket, nbucket;   /* index + 1 */
};

static uint32_t hash_str(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static bool add(struct i18n_catalog *c, const char *id, const char *str, int plural)
{
    if (!*str || !*id) return true;                  /* untranslated, or the header */
    if (c->n == c->cap) {
        uint32_t nc = c->cap ? c->cap * 2 : 512;
        struct msg *m = realloc(c->m, nc * sizeof(*m));
        if (!m) return false;
        c->m = m;
        c->cap = nc;
    }
    c->m[c->n++] = (struct msg){ .hash = hash_str(id), .id = id, .str = str, .plural = plural };
    return true;
}

/* Append the "..." on this line, unescaped. */
static char *take_quoted(const char *p, const char *end, char *o)
{
    while (p < end && *p != '"') p++;
    for (p++; p < end && *p != '"'; p++) {
        if (*p == '\\' && p + 1 < end) {
            p++;
            *o++ = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
        } else *o++ = *p;
    }
    return o;
}

struct i18n_catalog *i18n_parse(const char *data, size_t len)
{
    struct i18n_catalog *c = calloc(1, sizeof(*c));
    if (!c || !(c->text = malloc(len + 1))) { free(c); return NULL; }
    char *o = c->text;
    const char *id = NULL, *str[6] = { 0 };
    char *cur_start = NULL;
    int nstr = 0, field = 0;                         /* 1 msgid, 2 msgid_plural, 3 msgstr */
    bool fuzzy = false, next_fuzzy = false, ok = true;
    const char *p = data, *end = data + len;
    #define END_FIELD() do { if (cur_start) { *o++ = 0; \
            if (field == 1) id = cur_start; else if (field == 3 && nstr < 6) str[nstr++] = cur_start; cur_start = NULL; } } while (0)
    #define END_ENTRY() do { END_FIELD(); \
            if (id && !fuzzy) for (int i = 0; i < nstr && ok; i++) ok = add(c, id, str[i], i); \
            id = NULL; nstr = 0; field = 0; } while (0)
    while (p <= end && ok) {
        const char *nl = p < end ? memchr(p, '\n', (size_t)(end - p)) : NULL;
        const char *le = nl ? nl : end;
        while (p < le && (*p == ' ' || *p == '\t')) p++;
        if (p < le && *p == '#') {
            if (p + 1 < le && p[1] == ',' && memmem(p, (size_t)(le - p), "fuzzy", 5)) next_fuzzy = true;
        } else if (le - p > 12 && !strncmp(p, "msgid_plural", 12)) {
            END_FIELD(); field = 2; cur_start = o; o = take_quoted(p, le, o);
        } else if (le - p > 5 && !strncmp(p, "msgid", 5)) {
            END_ENTRY(); fuzzy = next_fuzzy; next_fuzzy = false; field = 1; cur_start = o; o = take_quoted(p, le, o);
        } else if (le - p > 6 && !strncmp(p, "msgstr", 6)) {
            END_FIELD(); field = 3; cur_start = o; o = take_quoted(p, le, o);
        } else if (p < le && *p == '"' && cur_start) {
            o = take_quoted(p, le, o);
        }
        if (!nl) break;
        p = nl + 1;
    }
    END_ENTRY();
    #undef END_FIELD
    #undef END_ENTRY
    if (ok && c->n) {
        for (c->nbucket = 64; c->nbucket < c->n; c->nbucket *= 2) {}
        c->bucket = calloc(c->nbucket, sizeof(uint32_t));
        ok = c->bucket != NULL;
        for (uint32_t i = 0; ok && i < c->n; i++) {
            uint32_t *b = &c->bucket[c->m[i].hash & (c->nbucket - 1)];
            c->m[i].next = *b;
            *b = i + 1;
        }
    }
    if (!ok) { i18n_free(c); return NULL; }
    return c;
}

void i18n_free(struct i18n_catalog *c)
{
    if (!c) return;
    free(c->text); free(c->m); free(c->bucket); free(c);
}

const char *i18n_find(const struct i18n_catalog *c, const char *id, int plural)
{
    if (!c || !c->nbucket || !id) return NULL;
    uint32_t h = hash_str(id);
    const char *first = NULL;
    for (uint32_t i = c->bucket[h & (c->nbucket - 1)]; i; i = c->m[i - 1].next) {
        const struct msg *m = &c->m[i - 1];
        if (m->hash != h || strcmp(m->id, id)) continue;
        if (m->plural == plural) return m->str;
        first = m->str;
    }
    return first;                                    /* a translation with fewer forms */
}

const char *i18n_tr(const char *text)
{
    if (!text || !sys_cat) return text;
    const char *t = i18n_find(sys_cat, text, 0);
    return t ? t : text;
}

void i18n_load_system(void)
{
    char code[16] = "en";
    settings_get("system.language", code, sizeof(code));
    const struct i18n_lang *l = &langs[0];
    for (unsigned i = 0; i < ARRAY_SIZE(langs); i++) if (!strcasecmp(langs[i].code, code)) l = &langs[i];
    struct i18n_catalog *c = NULL;
    if (l != &langs[0]) {
        char path[64];
        ksnprintf(path, sizeof(path), LOCALE_DIR "/%s.po", l->code);
        size_t max = 2u << 20;
        char *b = malloc(max);
        ssize_t n = b ? vfs_read_file(path, b, max) : -1;
        if (n > 0) {
            /* the reader's own corrections come after: the last translation of a text wins */
            char own[128];
            ksnprintf(own, sizeof(own), "%s/.config/glyphex/locale/%s.po", gx_home(), l->code);
            if ((size_t)n + 2 < max) {
                b[n] = '\n';
                ssize_t k = vfs_read_file(own, b + n + 1, max - (size_t)n - 1);
                if (k > 0) { LOGI("%s: corrections from %s", l->english, own); n += k + 1; }
            }
            c = i18n_parse(b, (size_t)n);
        }
        free(b);
        if (c) LOGI("%s: %lu texts", l->english, (unsigned long)c->n);
        else LOGW("%s: no texts in %s (%ld)", l->english, path, (long)n);
    }
    /* The old catalog stays allocated: a task may hold one of its strings.
     * Changing the language is rare and costs about 200 KB until a restart. */
    sys_cat = c;
    cur = l;
}
