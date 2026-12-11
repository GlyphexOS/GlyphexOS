/*
 * GlyphexOS - file managers and "open with" (docs/sdk/files.md).
 *
 * Like home managers and reading managers, the file manager is a package the
 * user chooses (setting system.file_manager; packages of type "files", the
 * bundled one is org.glyphex.files). Any package can declare the files it
 * opens in its manifest (opens = text, image, json, ...). Opening a file:
 *
 *   1. the app the user chose for this extension (/etc/glyphex/open-with.conf,
 *      written by "Always open with ..."),
 *   2. the app chosen for its group (settings files.open_text / files.open_image),
 *   3. pictures: the first installed app that opens images (0.8.2),
 *   4. books, comics and documents: the reading service (reading managers),
 *   5. the first installed app that opens it.
 *
 * Picking files for another app (attachments, uploads) starts the file
 * manager with the argument "pick" + options; it hands the chosen paths
 * back with gx.files.picked(), and the caller gets a resume event with the
 * key "files:picked" and reads them with gx.files.result().
 */
#define LOG_TAG "files"
#include <glyphex/packages.h>
#include <glyphex/reading.h>
#include <glyphex/runtime.h>
#include <glyphex/settings.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/doc.h>
#include <glyphex/handlers.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define OPEN_WITH_PATH "/etc/glyphex/open-with.conf"
#define MAX_RULES 64

static struct { char ext[16]; char app[64]; } rules[MAX_RULES];
static int nrules;
static bool loaded;
static char *pick_result;                 /* "\n"-separated paths, malloc'd */
static bool pick_done;

static void load_rules(void)
{
    if (loaded) return;
    loaded = true;
    char buf[4096];
    ssize_t n = vfs_read_file(OPEN_WITH_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *line = buf, *next; line && nrules < MAX_RULES; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (line[0] == '#' || !line[0]) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        while (isspace((unsigned char)*k)) k++;
        while (*v && isspace((unsigned char)*v)) v++;
        for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]);) *--e = 0;
        for (char *e = v + strlen(v); e > v && isspace((unsigned char)e[-1]);) *--e = 0;
        if (!*k || !*v) continue;
        ksnprintf(rules[nrules].ext, sizeof(rules[0].ext), "%s", k);
        ksnprintf(rules[nrules].app, sizeof(rules[0].app), "%s", v);
        nrules++;
    }
    LOGI("%d \"open with\" rule(s) from %s", nrules, OPEN_WITH_PATH);
}

static void save_rules(void)
{
    char buf[4096];
    size_t o = (size_t)ksnprintf(buf, sizeof(buf), "# GlyphexOS: the app that opens each kind of file (extension = package id).\n"
                                                   "# Written by \"Always open with\"; edit freely.\n");
    for (int i = 0; i < nrules && o < sizeof(buf) - 100; i++)
        o += (size_t)ksnprintf(buf + o, sizeof(buf) - o, "%s = %s\n", rules[i].ext, rules[i].app);
    vfs_mkdir_p("/etc/glyphex", 0755);
    vfs_write_file(OPEN_WITH_PATH, buf, o, false);
}

void handlers_ext(const char *path, char *ext, size_t n)
{
    ext[0] = 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base) {                   /* README, Makefile: the name is the type */
        ksnprintf(ext, n, "%s", base);
    } else ksnprintf(ext, n, "%s", dot + 1);
    for (char *p = ext; *p; p++) *p = (char)tolower((unsigned char)*p);
}

const char *handlers_file_manager(void)
{
    static char id[64];
    if (!settings_get("system.file_manager", id, sizeof(id)) || !id[0]) ksnprintf(id, sizeof(id), "org.glyphex.files");
    const struct package *p = packages_find(id);
    if (p && p->valid && p->type == PKG_FILES) return id;
    for (int i = 0; i < packages_count(); i++) {          /* the chosen one is gone: any file manager */
        p = packages_at(i);
        if (p->valid && p->type == PKG_FILES) { ksnprintf(id, sizeof(id), "%s", p->id); return id; }
    }
    return NULL;
}

const char *handlers_default(const char *ext)
{
    load_rules();
    for (int i = 0; i < nrules; i++)
        if (!strcasecmp(rules[i].ext, ext)) {
            const struct package *p = packages_find(rules[i].app);
            if (p && p->valid) return rules[i].app;
        }
    return NULL;
}

void handlers_set_default(const char *ext, const char *app)
{
    load_rules();
    for (int i = 0; i < nrules; i++)
        if (!strcasecmp(rules[i].ext, ext)) {
            if (!app || !*app) { rules[i] = rules[--nrules]; save_rules(); return; }
            ksnprintf(rules[i].app, sizeof(rules[0].app), "%s", app);
            save_rules();
            return;
        }
    if (!app || !*app || nrules >= MAX_RULES) return;
    ksnprintf(rules[nrules].ext, sizeof(rules[0].ext), "%s", ext);
    ksnprintf(rules[nrules].app, sizeof(rules[0].app), "%s", app);
    nrules++;
    save_rules();
}

int handlers_list(const char *path, struct handler *out, int max)
{
    char ext[16];
    handlers_ext(path, ext, sizeof(ext));
    const char *fmt = doc_format_of(path);
    const char *def = handlers_default(ext);
    int n = 0;
    for (int i = 0; i < packages_count() && n < max; i++) {
        const struct package *p = packages_at(i);
        if (!p->valid) continue;
        bool can = packages_opens(p, ext) || (fmt && p->type == PKG_READER && packages_reader_supports(p, fmt));
        if (!can) continue;
        out[n].pkg = p;
        out[n].is_default = def && !strcmp(def, p->id);
        out[n].reader = p->type == PKG_READER;
        n++;
    }
    return n;
}

/* the app that opens a file when the user just taps it (NULL: none) */
const char *handlers_resolve(const char *path, bool *via_reading)
{
    static char id[64];
    char ext[16];
    handlers_ext(path, ext, sizeof(ext));
    *via_reading = false;
    const char *d = handlers_default(ext);
    if (d) {
        const struct package *p = packages_find(d);
        if (p && p->type == PKG_READER) *via_reading = true;
        ksnprintf(id, sizeof(id), "%s", d);
        return id;
    }
    const char *grp = packages_ext_group(ext);
    if (grp) {
        char key[40], v[64] = "";
        ksnprintf(key, sizeof(key), "files.open_%s", grp);
        if (settings_get(key, v, sizeof(v)) && v[0] && strcmp(v, "auto")) {
            const struct package *p = packages_find(v);
            if (p && p->valid && packages_opens(p, ext)) { ksnprintf(id, sizeof(id), "%s", v); return id; }
        }
    }
    /* 0.8.2: a single picture opens in a picture app (Gallery) when one is
     * installed: the reading service shows it as a one-page comic, with the
     * reader's page menu around it. */
    if (grp && !strcmp(grp, "image")) {
        for (int i = 0; i < packages_count(); i++) {
            const struct package *p = packages_at(i);
            if (p->valid && p->type != PKG_READER && packages_opens(p, ext)) { ksnprintf(id, sizeof(id), "%s", p->id); return id; }
        }
    }
    if (doc_format_of(path)) { *via_reading = true; return "reading"; }
    for (int i = 0; i < packages_count(); i++) {
        const struct package *p = packages_at(i);
        if (p->valid && p->type != PKG_READER && packages_opens(p, ext)) { ksnprintf(id, sizeof(id), "%s", p->id); return id; }
    }
    return NULL;
}

int handlers_open(const char *path, const char *app, char *err, size_t errlen)
{
    if (!path || !*path) { ksnprintf(err, errlen, "no file"); return -1; }
    bool reading = false;
    if (!app || !*app) {
        app = handlers_resolve(path, &reading);
        if (!app) { ksnprintf(err, errlen, "No installed app opens this kind of file"); return -1; }
    } else {
        const struct package *p = packages_find(app);
        if (!p || !p->valid) { ksnprintf(err, errlen, "%s is not installed", app); return -1; }
        reading = p->type == PKG_READER;
    }
    LOGI("open %s with %s", path, reading && !strcmp(app, "reading") ? "its reading manager" : app);
    if (reading) return reading_open(path, strcmp(app, "reading") ? app : NULL, err, errlen);
    return runtime_launch(app, path, err, errlen);
}

int handlers_pick(const char *options, char *err, size_t errlen)
{
    const char *fm = handlers_file_manager();
    if (!fm) { ksnprintf(err, errlen, "No file manager is installed"); return -1; }
    free(pick_result);
    pick_result = NULL;
    pick_done = false;
    char arg[300];
    ksnprintf(arg, sizeof(arg), "pick%s%s", options && *options ? "\t" : "", options ? options : "");
    return runtime_launch(fm, arg, err, errlen);
}

void handlers_picked(const char *paths)
{
    free(pick_result);
    pick_result = paths && *paths ? strdup(paths) : NULL;
    pick_done = true;
    LOGI("file manager picked %s", pick_result ? pick_result : "nothing");
}

const char *handlers_pick_result(bool *done)
{
    if (done) *done = pick_done;
    return pick_result;
}
