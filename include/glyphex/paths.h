/*
 * GlyphexOS - standard file system locations (see docs/sdk/filesystem.md).
 */
#ifndef GLYPHEX_PATHS_H
#define GLYPHEX_PATHS_H

#define GX_USER          "reader"
#define GX_HOME          "/home/reader"
#define GX_BOOKS_DIR     GX_HOME "/Books"          /* ebooks (EPUB) */
#define GX_APPS_DIR      GX_HOME "/Apps"           /* installed apps (*.gxa) */
#define GX_HOMES_DIR     GX_HOME "/Homes"          /* installed home managers (*.gxa) */
#define GX_DATA_DIR      GX_HOME "/.local/share"   /* <package-id>/: private writable data */
#define GX_CONFIG_DIR    GX_HOME "/.config"        /* <package-id>/: preferences */
#define GX_CACHE_DIR     GX_HOME "/.cache"         /* <package-id>/: disposable cache */
#define GX_LUA_LIB_DIR   "/usr/lib/glyphex/lua"    /* system Lua modules (ui, ...) */
#define GX_SHARE_DIR     "/usr/share/glyphex"      /* system assets */
#define GX_STATE_DIR     "/var/lib/glyphex"        /* system state (boot count, last crash) */

#define GX_PACKAGE_EXT   ".gxa"
#define GX_API_LEVEL     1

#endif
