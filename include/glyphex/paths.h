/*
 * GlyphexOS - standard file system locations (see docs/sdk/filesystem.md).
 */
#ifndef GLYPHEX_PATHS_H
#define GLYPHEX_PATHS_H

#include <stdbool.h>
#include <stddef.h>

/* The user's home is /home/<name>: gx_home() (userspace/system/user.c). The
 * GX_*_DIR macros below spell the default /home/reader; files opened through
 * them still reach the real home (the VFS maps /home/reader to it), but
 * anything shown to the user or used as a key (book paths) must come from
 * gx_home() / gx_books_dir(). */
#define GX_USER          "reader"
#define GX_HOME_DEFAULT  "/home/reader"
#define GX_HOME          GX_HOME_DEFAULT
const char *gx_user(void);
const char *gx_home(void);
const char *gx_books_dir(void);
bool        gx_valid_user_name(const char *name);
void        user_init(void);
int         user_set_name(const char *name, char *err, size_t errlen);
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
#define GX_SYS_PACKAGES_DIR "/usr/share/glyphex/packages"  /* built-in packages (home, reader, files, store): updated with the system */

#define GX_PACKAGE_EXT   ".gxa"
#define GX_API_LEVEL     9         /* 2: reading managers, gx.doc, gx.reader, TrueType fonts; 3 (0.8): ui.set_fullscreen, gx.update notices / whats_new; 4 (0.9): gx.alarm, background = auto, gx.time.zones, users and lock; 5 (0.10): gx.clipboard, the clipboard picker; 6 (0.11): users' pictures, gx.users.choose/lock_now, gx.system.screen, img:fade/cover, image_round, ui.emoji_picker, ui.pick_image, configurable top bar; 7 (0.12): gx.gray; 8 (0.13): gx.i18n, tr/trf/trn, right-to-left screens, set_mono, calendar; 9 (0.14): gx.power.usage, gx.system.processes/stop/set_background, gx.vpn.users, header actions drawn by the app */

#endif
