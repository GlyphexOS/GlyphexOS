/*
 * GlyphexOS - standard file system locations (see docs/sdk/filesystem.md).
 */
#ifndef GLYPHEX_PATHS_H
#define GLYPHEX_PATHS_H

#define GX_USER          "reader"
#define GX_HOME          "/home/reader"
#define GX_BOOKS_DIR     GX_HOME "/Books"          /* books, comics, documents (any supported format) */
#define GX_APPS_DIR      GX_HOME "/Apps"           /* installed apps (*.gxa) */
#define GX_HOMES_DIR     GX_HOME "/Homes"          /* installed home managers (*.gxa) */
#define GX_READERS_DIR   GX_HOME "/Readers"        /* installed reading managers (*.gxa) */
#define GX_FONTS_DIR     GX_HOME "/Fonts"          /* the user's own fonts (TTF/OTF) */
#define GX_SYS_FONTS_DIR "/usr/share/fonts"        /* bundled fonts */
#define GX_DICT_DIR      GX_HOME "/Dictionaries"   /* the user's StarDict dictionaries */
#define GX_SYS_DICT_DIR  "/usr/share/dict"         /* bundled dictionaries (WordNet) */
#define GX_NOTES_DIR     GX_HOME "/Notes"          /* notes; Books/ holds book annotations */
#define GX_SKETCH_DIR    GX_HOME "/Sketches"       /* drawings from Sketchpad */
#define GX_DATA_DIR      GX_HOME "/.local/share"   /* <package-id>/: private writable data */
#define GX_CONFIG_DIR    GX_HOME "/.config"        /* <package-id>/: preferences */
#define GX_CACHE_DIR     GX_HOME "/.cache"         /* <package-id>/: disposable cache */
#define GX_LUA_LIB_DIR   "/usr/lib/glyphex/lua"    /* system Lua modules (ui, ...) */
#define GX_SHARE_DIR     "/usr/share/glyphex"      /* system assets */
#define GX_STATE_DIR     "/var/lib/glyphex"        /* system state (boot count, last crash) */

#define GX_PACKAGE_EXT   ".gxa"
#define GX_API_LEVEL     2         /* 2: reading managers, gx.doc, gx.reader, TrueType fonts */

#endif
