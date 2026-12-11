/*
 * GlyphexOS - package registry: scans ~/Apps and ~/Homes for .gxa archives
 * and reads their manifest.ini (see docs/sdk/packages.md).
 */
#define LOG_TAG "packages"
#include <glyphex/packages.h>
#include <glyphex/settings.h>
#include <glyphex/paths.h>
#include <glyphex/zip.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define MAX_PACKAGES 128

static struct package pkgs[MAX_PACKAGES];
static int npkgs;
static kmutex_t lock;

struct icon_cache { char id[64]; int size; struct gfx_image *img; };
static struct icon_cache icons[64];

const char *packages_type_name(enum pkg_type t)
{
    return t == PKG_HOME ? "home" : t == PKG_READER ? "reader" : t == PKG_FILES ? "files" : "app";
}

static const char *const text_exts[] = { "txt", "text", "md", "markdown", "json", "jsonl", "ndjson", "xml", "html", "htm",
    "xhtml", "css", "js", "mjs", "cjs", "ts", "tsx", "jsx", "lua", "py", "rb", "pl", "php", "c", "h", "cc", "cpp", "hpp",
    "cxx", "rs", "go", "java", "kt", "swift", "cs", "sh", "bash", "zsh", "fish", "ini", "conf", "cfg", "config", "toml",
    "yaml", "yml", "csv", "tsv", "log", "srt", "vtt", "ass", "tex", "bib", "rst", "org", "adoc", "properties", "env",
    "gitignore", "makefile", "mk", "cmake", "sql", "svg", "diff", "patch", "nfo", "opf", "ncx", "plist", "rtf", "bat",
    "ps1", "vim", "el", "lisp", "scm", "hs", "ml", "r", "m", "s", "asm", "gradle", "dockerfile", "license", "readme",
    "url", "desktop", "service", "rules", "manifest", NULL };
static const char *const image_exts[] = { "png", "jpg", "jpeg", "jpe", "jfif", "bmp", "dib", "tga", "psd", "pnm", "pgm",
    "ppm", "pbm", "pam", "hdr", "pic", "webp", "tif", "tiff", "qoi", "ico", NULL };

const char *packages_ext_group(const char *ext)
{
    if (!ext || !*ext) return NULL;
    for (int i = 0; text_exts[i]; i++) if (!strcasecmp(ext, text_exts[i])) return "text";
    for (int i = 0; image_exts[i]; i++) if (!strcasecmp(ext, image_exts[i])) return "image";
    return NULL;
}

bool packages_opens(const struct package *p, const char *ext)
{
    if (!p || !p->valid || !p->opens[0] || !ext) return false;
    const char *grp = packages_ext_group(ext);
    for (const char *s = p->opens; *s;) {
        while (*s == ' ' || *s == ',' || *s == '.') s++;
        const char *e = s;
        while (*e && *e != ',' && *e != ' ') e++;
        size_t l = (size_t)(e - s);
        if (l && ((l == 1 && *s == '*') || (l == strlen(ext) && !strncasecmp(s, ext, l)) ||
                  (grp && l == strlen(grp) && !strncasecmp(s, grp, l))))
            return true;
        s = e;
    }
    return false;
}

bool packages_reader_supports(const struct package *p, const char *format)
{
    if (!p || p->type != PKG_READER || !p->valid || !format || !*format) return false;
    size_t fl = strlen(format);
    for (const char *s = p->formats; *s;) {
        while (*s == ' ' || *s == ',' || *s == '.') s++;
        const char *e = s;
        while (*e && *e != ',' && *e != ' ') e++;
        if ((size_t)(e - s) == fl && !strncasecmp(s, format, fl)) return true;
        s = e;
    }
    return false;
}
int packages_count(void) { return npkgs; }
const struct package *packages_at(int i) { return (i >= 0 && i < npkgs) ? &pkgs[i] : NULL; }

const struct package *packages_find(const char *id)
{
    for (int i = 0; i < npkgs; i++)
        if (!strcmp(pkgs[i].id, id)) return &pkgs[i];
    return NULL;
}

int packages_count_type(enum pkg_type t)
{
    int n = 0;
    for (int i = 0; i < npkgs; i++)
        n += pkgs[i].type == t && pkgs[i].valid;
    return n;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static void setf(char *dst, size_t n, const char *v) { size_t l = strlen(v); if (l >= n) l = n - 1; memmove(dst, v, l); dst[l] = 0; }

static bool valid_id(const char *id)
{
    if (!*id || strlen(id) > 63) return false;
    for (const char *p = id; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return false;
    return strchr(id, '.') != NULL;
}

static void parse_manifest(struct package *p, char *text)
{
    bool topbar_set = false;
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        char *l = trim(line);
        if (!*l || *l == '#' || *l == ';' || *l == '[') continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(l), *v = trim(eq + 1);
        if (!strcmp(k, "id")) setf(p->id, sizeof(p->id), v);
        else if (!strcmp(k, "name")) setf(p->name, sizeof(p->name), v);
        else if (!strcmp(k, "version")) setf(p->version, sizeof(p->version), v);
        else if (!strcmp(k, "author")) setf(p->author, sizeof(p->author), v);
        else if (!strcmp(k, "description")) setf(p->description, sizeof(p->description), v);
        else if (!strcmp(k, "entry")) setf(p->entry, sizeof(p->entry), v);
        else if (!strcmp(k, "icon")) setf(p->icon, sizeof(p->icon), v);
        else if (!strcmp(k, "permissions")) setf(p->permissions, sizeof(p->permissions), v);
        else if (!strcmp(k, "formats")) setf(p->formats, sizeof(p->formats), v);
        else if (!strcmp(k, "opens")) setf(p->opens, sizeof(p->opens), v);
        else if (!strcmp(k, "api")) p->api = atoi(v);
        else if (!strcmp(k, "background")) p->autostart = !strcasecmp(v, "auto") || !strcasecmp(v, "yes");
        else if (!strcmp(k, "topbar")) { p->topbar = !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcmp(v, "1"); topbar_set = true; }
        else if (!strcmp(k, "type")) {
            if (!strcasecmp(v, "home")) p->type = PKG_HOME;
            else if (!strcasecmp(v, "app")) p->type = PKG_APP;
            else if (!strcasecmp(v, "reader")) p->type = PKG_READER;
            else if (!strcasecmp(v, "files")) p->type = PKG_FILES;
            else ksnprintf(p->error, sizeof(p->error), "unknown type '%s'", v);
        }
    }
    /* apps (and file managers) get the system top bar unless they say no */
    if (!topbar_set) p->topbar = p->type == PKG_APP || p->type == PKG_FILES;
}

/* settings.ini: the settings a package (reading manager) declares, in display
 * order. A section named after a system key ("reading.font") means the
 * package uses that system setting; any other name is its own setting
 * (stored as pkg.<id>.<name>). See docs/sdk/reading-managers.md. */
static void parse_settings(const struct package *p, char *text)
{
    struct pkg_setting_decl *d = calloc(48, sizeof(*d));
    if (!d) return;
    int n = -1;
    char uses[512] = "";
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        char *l = trim(line);
        if (!*l || *l == '#' || *l == ';') continue;
        if (*l == '[') {
            char *e = strchr(l, ']');
            if (!e || n + 1 >= 48) { n = 48; continue; }
            *e = 0;
            n++;
            memset(&d[n], 0, sizeof(d[n]));
            setf(d[n].key, sizeof(d[n].key), trim(l + 1));
            d[n].type = SETTING_BOOL;
            d[n].step = 1;
            if (!strncmp(d[n].key, "reading.", 8)) {
                size_t ul = strlen(uses);
                ksnprintf(uses + ul, sizeof(uses) - ul, "%s%s", ul ? "," : "", d[n].key);
            }
            continue;
        }
        if (n < 0 || n >= 48) continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(l), *v = trim(eq + 1);
        struct pkg_setting_decl *x = &d[n];
        if (!strcmp(k, "label")) setf(x->label, sizeof(x->label), v);
        else if (!strcmp(k, "help")) setf(x->help, sizeof(x->help), v);
        else if (!strcmp(k, "section")) setf(x->section, sizeof(x->section), v);
        else if (!strcmp(k, "unit")) setf(x->unit, sizeof(x->unit), v);
        else if (!strcmp(k, "default")) setf(x->def, sizeof(x->def), v);
        else if (!strcmp(k, "options")) setf(x->options, sizeof(x->options), v);
        else if (!strcmp(k, "min")) x->min = atoi(v);
        else if (!strcmp(k, "max")) x->max = atoi(v);
        else if (!strcmp(k, "step")) x->step = atoi(v);
        else if (!strcmp(k, "type")) {
            if (!strcasecmp(v, "bool")) x->type = SETTING_BOOL;
            else if (!strcasecmp(v, "int")) x->type = SETTING_INT;
            else if (!strcasecmp(v, "enum")) x->type = SETTING_ENUM;
            else if (!strcasecmp(v, "text")) x->type = SETTING_TEXT;
            else LOGW("%s: settings.ini: unknown type '%s' for %s", p->id, v, x->key);
        }
    }
    if (n >= 48) n = 47;
    settings_register_package(p->id, d, n + 1, uses);
    free(d);
}

#define PKG_FROM_MANIFEST ((enum pkg_type)-1)     /* system folder: the manifest says what it is */
int version_compare(const char *a, const char *b);   /* update.c */

static void load_one(const char *path, enum pkg_type expect)
{
    if (npkgs >= MAX_PACKAGES) return;
    struct package *p = &pkgs[npkgs];
    memset(p, 0, sizeof(*p));
    setf(p->path, sizeof(p->path), path);
    strcpy(p->entry, "main.lua");
    strcpy(p->icon, "icon.png");
    p->api = 1;
    p->system = expect == PKG_FROM_MANIFEST;
    p->type = p->system ? PKG_APP : expect;
    struct stat st;
    if (stat(path, &st) == 0) p->size = (uint32_t)st.st_size;
    /* Name from the file name until the manifest says otherwise. */
    const char *base = strrchr(path, '/');
    setf(p->name, sizeof(p->name), base ? base + 1 : path);

    char err[96];
    struct zip *z = zip_open(path, err, sizeof(err));
    if (!z) {
        ksnprintf(p->error, sizeof(p->error), "not a valid archive: %s", err);
    } else {
        char *m = zip_read_name(z, "manifest.ini", NULL);
        if (!m) {
            ksnprintf(p->error, sizeof(p->error), "no manifest.ini");
        } else {
            parse_manifest(p, m);
            free(m);
            if (!p->error[0] && !valid_id(p->id))
                ksnprintf(p->error, sizeof(p->error), "missing or invalid id '%s'", p->id);
            else if (!p->error[0] && p->api > GX_API_LEVEL)
                ksnprintf(p->error, sizeof(p->error), "needs API level %d (this system has %d)", p->api,
                          GX_API_LEVEL);
            else if (!p->error[0] && zip_find(z, p->entry) < 0)
                ksnprintf(p->error, sizeof(p->error), "entry '%s' not in the archive", p->entry);
            else if (!p->error[0] && p->type == PKG_READER && !p->formats[0])
                ksnprintf(p->error, sizeof(p->error), "reading manager without 'formats' in its manifest");
            else if (!p->error[0] && !p->system && p->type != expect && !(p->type == PKG_FILES && expect == PKG_APP))
                ksnprintf(p->error, sizeof(p->error), "is a %s but installed in the %s folder",
                          packages_type_name(p->type), packages_type_name(expect));
        }
        if (!p->error[0]) {
            settings_unregister_package(p->id);
            char *si = zip_read_name(z, "settings.ini", NULL);
            if (si) { parse_settings(p, si); free(si); }
        }
        zip_close(z);
    }
    for (int i = 0; i < npkgs && !p->error[0]; i++)
        if (!strcmp(pkgs[i].id, p->id)) {
            if (pkgs[i].system && !p->system) {
                /* a copy of a built-in package in the user's folders (cards from
                 * before 0.7, or a newer version the user installed): the newer wins */
                if (version_compare(p->version, pkgs[i].version) > 0) {
                    LOGI("%s %s in %s replaces the built-in %s", p->id, p->version, path, pkgs[i].version);
                    p->valid = true;
                    pkgs[i] = *p;
                } else {
                    LOGI("%s: the built-in %s %s is used (this copy is %s)", path, p->id, pkgs[i].version, p->version);
                }
                return;
            }
            /* Two copies in the user's folders: an app updated by the 0.7 App
             * Store (it saved <id>.gxa next to the copy a card image put there
             * as <name>.gxa), or one copied by hand. The newer version wins;
             * an older copy that the App Store's <id>.gxa replaced is deleted. */
            bool newer = version_compare(p->version, pkgs[i].version) > 0;
            struct package *win = newer ? p : &pkgs[i], *lose = newer ? &pkgs[i] : p;
            char store_name[96];
            ksnprintf(store_name, sizeof(store_name), "/%s.gxa", p->id);
            const char *wb = strrchr(win->path, '/');
            bool win_from_store = wb && !strcmp(wb, store_name);
            LOGI("%s: two copies, %s %s (%s) is used, not %s (%s)", p->id, win->version, win->path,
                 newer ? "newer" : "kept", lose->path, lose->version);
            if (win_from_store && version_compare(win->version, lose->version) > 0 && !lose->system) {
                if (vfs_unlink(lose->path) == 0) LOGI("removed the older copy %s", lose->path);
            }
            if (newer) {
                p->valid = true;
                pkgs[i] = *p;
            }
            return;
        }
    p->valid = !p->error[0];
    if (!p->id[0]) setf(p->id, sizeof(p->id), p->name);
    if (p->valid)
        LOGI("%s %s %s (%s) from %s", packages_type_name(p->type), p->id, p->version, p->name, path);
    else
        LOGW("%s: %s", path, p->error);
    npkgs++;
}

static void scan_dir(const char *dir, enum pkg_type type)
{
    vfs_dir_t *d;
    if (vfs_opendir(dir, &d) < 0) {
        vfs_mkdir_p(dir, 0755);
        return;
    }
    struct vfs_dirent de;
    while (vfs_readdir(d, &de) > 0) {
        size_t l = strlen(de.name);
        if (l > 4 && !strcasecmp(de.name + l - 4, GX_PACKAGE_EXT)) {
            char path[192];
            ksnprintf(path, sizeof(path), "%s/%s", dir, de.name);
            load_one(path, type);
        }
    }
    vfs_closedir(d);
}

static int by_name(const void *a, const void *b)
{
    const struct package *x = a, *y = b;
    if (x->type != y->type) return (int)x->type - (int)y->type;
    return strcasecmp(x->name, y->name);
}

int packages_scan(void)
{
    kmutex_lock(&lock);
    npkgs = 0;
    scan_dir(GX_SYS_PACKAGES_DIR, PKG_FROM_MANIFEST);   /* built in first: user copies are compared with them */
    char d[96];
    ksnprintf(d, sizeof(d), "%s/Homes", gx_home()); scan_dir(d, PKG_HOME);
    ksnprintf(d, sizeof(d), "%s/Apps", gx_home()); scan_dir(d, PKG_APP);
    ksnprintf(d, sizeof(d), "%s/Readers", gx_home()); scan_dir(d, PKG_READER);
    qsort(pkgs, (size_t)npkgs, sizeof(pkgs[0]), by_name);
    for (unsigned i = 0; i < ARRAY_SIZE(icons); i++) {
        gfx_image_free(icons[i].img);
        icons[i] = (struct icon_cache){ 0 };
    }
    kmutex_unlock(&lock);
    LOGI("%d packages: %d home managers, %d apps, %d reading managers", npkgs, packages_count_type(PKG_HOME),
         packages_count_type(PKG_APP), packages_count_type(PKG_READER));
    return npkgs;
}

const struct gfx_image *packages_icon(const char *id, int size)
{
    kmutex_lock(&lock);
    for (unsigned i = 0; i < ARRAY_SIZE(icons); i++)
        if (icons[i].img && icons[i].size == size && !strcmp(icons[i].id, id)) {
            kmutex_unlock(&lock);
            return icons[i].img;
        }
    const struct package *p = packages_find(id);
    struct gfx_image *img = NULL;
    if (p) {
        struct zip *z = zip_open(p->path, NULL, 0);
        size_t len;
        void *data = z ? zip_read_name(z, p->icon, &len) : NULL;
        if (data) {
            char err[64];
            struct gfx_image *full = gfx_image_decode(data, len, err, sizeof(err));
            if (full) {
                img = gfx_image_fit(full, size, size);
                gfx_image_free(full);
            } else {
                LOGW("%s: icon %s: %s", id, p->icon, err);
            }
            free(data);
        }
        zip_close(z);
    }
    if (img) {
        unsigned slot = 0;
        for (unsigned i = 0; i < ARRAY_SIZE(icons); i++)
            if (!icons[i].img) { slot = i; break; }
        gfx_image_free(icons[slot].img);
        icons[slot] = (struct icon_cache){ .size = size, .img = img };
        setf(icons[slot].id, sizeof(icons[slot].id), id);
    }
    kmutex_unlock(&lock);
    return img;
}
