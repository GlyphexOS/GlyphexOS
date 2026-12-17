/*
 * GlyphexOS - languages (docs/sdk/translations.md).
 *
 * Texts are written in English in the code and looked up in catalogs, which
 * are gettext .po files: the system's in /usr/share/glyphex/locale/<lang>.po,
 * a package's in locale/<lang>.po inside it. A text without a translation
 * stays English. The language is the setting system.language.
 */
#ifndef GLYPHEX_I18N_H
#define GLYPHEX_I18N_H

#include <stdbool.h>
#include <stddef.h>

struct i18n_lang {
    const char *code;            /* "ar" */
    const char *name;            /* its own name: "العربية" */
    const char *english;         /* "Arabic" */
    bool rtl;                    /* written right to left: the UI is mirrored */
    int first_day;               /* first day of the week, 0 = Sunday */
};

struct i18n_catalog;

int  i18n_count(void);
const struct i18n_lang *i18n_at(int i);
const struct i18n_lang *i18n_current(void);          /* never NULL */
/* Read the setting and load the system's catalog (at the start, and when the
 * language changes). */
void i18n_load_system(void);

/* Translate. The result stays valid until the language changes. */
const char *i18n_tr(const char *text);
#define T(s) i18n_tr(s)
#define N_(s) s                  /* only marks a text for tools/i18n.py */

/* Catalogs of packages. data: a .po file (not kept). */
struct i18n_catalog *i18n_parse(const char *data, size_t len);
void i18n_free(struct i18n_catalog *c);
/* NULL when there is no translation. plural: which form (0 = singular). */
const char *i18n_find(const struct i18n_catalog *c, const char *id, int plural);
const struct i18n_catalog *i18n_system(void);
/* Which plural form of the current language a number takes. */
int  i18n_plural(long n);

#endif
