/*
 * GlyphexOS - system settings registry.
 *
 * Every system setting is described by data: key, category, label, help
 * text, type, range or options, default. Home managers and apps enumerate
 * the registry and render it generically (gx.settings in Lua), so any home
 * manager gets every setting - including ones added in later OS versions -
 * without code changes. Values are stored in /etc/glyphex.conf and applied
 * immediately (front light, refresh policy, ...). See docs/sdk/settings.md.
 */
#ifndef GLYPHEX_SETTINGS_H
#define GLYPHEX_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

enum setting_type {
    SETTING_BOOL,     /* "0" / "1" */
    SETTING_INT,      /* integer in [min, max], step */
    SETTING_ENUM,     /* one of options[] (value strings) */
    SETTING_ACTION,   /* a command (button), no value */
    SETTING_INFO,     /* read-only text computed on request */
    SETTING_TEXT,     /* free text up to max characters (names, passwords) */
    SETTING_PAGE,     /* a row that opens another page: category 'page' (hidden
                         categories), or "@name" for a page the home manager draws
                         itself (e.g. "@wifi": the network list) */
};

#define SETTING_RESTART   0x01   /* takes effect after a restart */
#define SETTING_ADVANCED  0x02   /* hide in simple UIs */
#define SETTING_FUTURE    0x04   /* stored now, used by a later feature (e.g. the reader) */
#define SETTING_VOLATILE  0x08   /* not stored: read via info(), written via apply() (e.g. the clock) */
#define SETTING_SECRET    0x10   /* SETTING_TEXT: a password, shown as dots */
#define SETTING_DYNAMIC   0x20   /* declared by a package (settings.ini), owner = package id */

struct setting_option {
    const char *value;
    const char *label;
    const char *group;      /* optional: options with groups are picked in two steps
                               (group, then option), e.g. region -> city */
    const char *detail;     /* optional second line, e.g. "UTC−05:00 · now 10:42" */
};

#define SETTINGS_MAX_OPTIONS 320

struct setting {
    const char *key;            /* "light.brightness" */
    const char *category;       /* category id */
    const char *label;          /* "Brightness" */
    const char *help;           /* one sentence */
    enum setting_type type;
    int         min, max, step; /* SETTING_INT */
    const char *unit;           /* "%", "min", ... (display only) */
    const struct setting_option *options;   /* SETTING_ENUM, NULL-terminated */
    /* SETTING_ENUM with options computed at run time (e.g. installed home
     * managers): fills up to max options, returns the count. */
    int       (*options_fn)(struct setting_option *out, int max);
    const char *def;            /* default value */
    unsigned    flags;
    void      (*apply)(const char *value);  /* called at boot and on change */
    int       (*info)(char *buf, size_t n); /* SETTING_INFO; also optional live value */
    int       (*action)(void);              /* SETTING_ACTION; <0 = failed */
    const char *section;        /* optional heading the setting is shown under */
    const char *page;           /* SETTING_PAGE: target category id or "@name" */
    const char *owner;          /* SETTING_DYNAMIC: the package that declared it */
    /* optional: hide the row when it does not apply (e.g. FTP password while FTP is off) */
    bool      (*visible)(void);
};

struct setting_category {
    const char *id;             /* "display" */
    const char *label;          /* "Display & light" */
    const char *icon;           /* symbolic icon name, see docs/sdk/settings.md */
    const char *description;
    bool        hidden;         /* only reachable through a SETTING_PAGE row */
};

void settings_init(void);       /* load + apply all values (after the root fs) */

int  settings_category_count(void);
const struct setting_category *settings_category(int index);
int  settings_count(void);
const struct setting *settings_at(int index);
const struct setting *settings_find(const char *key);
/* The settings of one category in display order (the "reading" category is
 * composed: reading manager, then the settings the chosen manager uses). */
int  settings_list(const char *category, struct setting *out, int max);   /* copies */
const struct setting_category *settings_find_category(const char *id);

/* Settings declared by packages (settings.ini). Replaces all settings of
 * 'owner'. 'uses' lists system keys the package honours (reading managers). */
struct pkg_setting_decl {
    char key[64], label[64], help[192], section[48], unit[12], def[64];
    enum setting_type type;
    int  min, max, step;
    char options[512];          /* "value=Label|value=Label" */
};
void settings_register_package(const char *owner, const struct pkg_setting_decl *decl, int n,
                               const char *uses);
void settings_unregister_package(const char *owner);
/* Comma-separated system keys a package uses ("" if it declared none). */
const char *settings_package_uses(const char *owner);

/* Current value as text (INFO: computed). Returns false for unknown keys. */
bool settings_get(const char *key, char *buf, size_t n);
int  settings_get_int(const char *key, int def);
/* Validate, store, apply and announce. 0 ok, <0 error with message. */
int  settings_set(const char *key, const char *value, char *err, size_t errlen);
/* Run a SETTING_ACTION. */
int  settings_action(const char *key, char *err, size_t errlen);
/* Options of an ENUM (static or computed); returns the count. */
int  settings_options(const struct setting *s, struct setting_option *out, int max);

/* Listeners are told about every change (key, new value). */
void settings_listen(void (*fn)(const char *key, const char *value));

/* Front light helpers used by the settings and by gx.light. */
int  light_set_percent(int brightness, int warmth);   /* 0..100 each */
void light_get_percent(int *brightness, int *warmth);
void light_restore(void);       /* re-apply the saved light settings (after sleep) */

/* Hooks the session layer installs for system actions. */
struct settings_hooks {
    void (*boot_menu)(void);       /* return to the boot menu */
    void (*touch_test)(void);      /* run the touch calibration */
    void (*power_off)(void);
    void (*restart)(void);
    void (*update_screen)(void);   /* the system's Software update screen (0.8.1) */
};
void settings_set_hooks(const struct settings_hooks *h);

#endif
