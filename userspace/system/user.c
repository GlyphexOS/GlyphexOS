/*
 * GlyphexOS - the user: name and home folder (include/glyphex/paths.h).
 *
 * The home is /home/<name>, "reader" unless another name was chosen in the
 * first-start setup (setting system.user). Paths written for /home/reader
 * keep working: the VFS maps them to the real home (vfs_set_home_alias).
 */
#define LOG_TAG "user"
#include <glyphex/paths.h>
#include <glyphex/config.h>
#include <glyphex/settings.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

static char user[33] = GX_USER, home[64] = GX_HOME_DEFAULT, books[80] = GX_HOME_DEFAULT "/Books";

const char *gx_user(void) { return user; }
const char *gx_home(void) { return home; }
const char *gx_books_dir(void) { return books; }

bool gx_valid_user_name(const char *n)
{
    size_t l = n ? strlen(n) : 0;
    if (l < 1 || l > 32 || n[0] == '.' || n[0] == '-') return false;
    for (const char *p = n; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.')) return false;
    return strcmp(n, "..") != 0;
}

static void apply(const char *name)
{
    ksnprintf(user, sizeof(user), "%s", name);
    ksnprintf(home, sizeof(home), "/home/%s", name);
    ksnprintf(books, sizeof(books), "%s/Books", home);
    vfs_set_home_alias(home);
}

/* users.c: switching users */
void user_apply_name(const char *name) { apply(name); }

/* Boot (after the root file system and settings): the chosen name. */
void user_init(void)
{
    const char *n = config_get("system.user", GX_USER);
    if (!gx_valid_user_name(n)) { LOGW("invalid user name '%s' in the settings: using %s", n, GX_USER); n = GX_USER; }
    char h[64];
    ksnprintf(h, sizeof(h), "/home/%s", n);
    struct stat st;
    if (strcmp(n, GX_USER) && vfs_stat(h, &st) < 0) {
        /* the folder is missing (renamed back on a PC?): stay with what exists */
        LOGW("home folder %s is missing: using %s", h, GX_HOME_DEFAULT);
        n = GX_USER;
    }
    apply(n);
    LOGI("user %s, home %s", user, home);
}

/* First-start setup: rename the home folder and remember the name. */
int user_set_name(const char *name, char *err, size_t errlen)
{
    if (!gx_valid_user_name(name)) {
        ksnprintf(err, errlen, "Use 1 to 32 small letters, digits, '.', '-' or '_'.");
        return -EINVAL;
    }
    if (!strcmp(name, user)) return 0;
    char to[64];
    ksnprintf(to, sizeof(to), "/home/%s", name);
    struct stat st;
    if (vfs_stat(to, &st) == 0) { ksnprintf(err, errlen, "%s already exists.", to); return -EEXIST; }
    vfs_set_home_alias(NULL);                     /* rename the real folders, not through the map */
    int r = vfs_rename(home, to);
    if (r < 0) {
        vfs_set_home_alias(home);
        ksnprintf(err, errlen, "Could not rename %s (%d).", home, r);
        return r;
    }
    char e[96];
    if (settings_set("system.user", name, e, sizeof(e)) < 0) LOGW("cannot save system.user: %s", e);
    LOGI("user renamed: %s -> %s", home, to);
    apply(name);
    return 0;
}
