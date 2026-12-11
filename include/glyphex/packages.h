/*
 * GlyphexOS - installed packages (apps and home managers).
 *
 * A package is a ZIP archive with the extension .gxa containing a manifest
 * (manifest.ini), an icon and Lua code. Apps live in ~/Apps, home managers in
 * ~/Homes, reading managers in ~/Readers. See docs/sdk/packages.md and
 * docs/sdk/reading-managers.md.
 */
#ifndef GLYPHEX_PACKAGES_H
#define GLYPHEX_PACKAGES_H

#include <stdbool.h>
#include <stdint.h>
#include <glyphex/gfx.h>

enum pkg_type { PKG_APP = 0, PKG_HOME = 1, PKG_READER = 2, PKG_FILES = 3 };   /* files: a file manager (in ~/Apps) */

struct package {
    char id[64];             /* reverse-DNS, unique: org.glyphex.atrium */
    char name[48];
    char version[24];
    char author[64];
    char description[192];
    char entry[64];          /* Lua file to run, default main.lua */
    char icon[64];           /* image inside the archive, default icon.png */
    char permissions[128];   /* declared, comma separated (informational in API 1) */
    char formats[160];       /* reading managers: file formats they open, "epub, pdf, cbz" */
    char opens[256];         /* any app: file types it opens ("text, image, json"), see docs/sdk/files.md */
    char path[192];          /* archive on disk */
    enum pkg_type type;
    int  api;                /* minimum API level */
    bool valid;
    char error[128];         /* why it cannot be used, if !valid */
    uint32_t size;           /* archive size in bytes */
    bool topbar;             /* show the system top bar above the app (manifest 'topbar', default yes for apps) */
    bool system;             /* built in (GX_SYS_PACKAGES_DIR): updated with GlyphexOS, cannot be removed */
    bool autostart;          /* manifest 'background = auto': started in the background with the session (0.9) */
};

int  packages_scan(void);                          /* (re)read ~/Apps and ~/Homes; returns count */
int  packages_count(void);
const struct package *packages_at(int index);
const struct package *packages_find(const char *id);
int  packages_count_type(enum pkg_type type);
/* Package icon scaled to size x size (cached; do not free). NULL if none. */
const struct gfx_image *packages_icon(const char *id, int size);
const char *packages_type_name(enum pkg_type type);
/* Whether a reading manager declares a format ("epub"); case-insensitive. */
bool packages_reader_supports(const struct package *p, const char *format);
/* Does the package open files with this extension (lowercase, no dot)? Via its
 * 'opens' list: extensions and the groups "text", "image", "*". */
bool packages_opens(const struct package *p, const char *ext);
/* "text", "image" or NULL: the group an extension belongs to. */
const char *packages_ext_group(const char *ext);

#endif
