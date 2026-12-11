/*
 * GlyphexOS - the clipboard (docs/clipboard.md).
 *
 * One clipboard for the whole system with a history: copying puts text on
 * top, older entries stay below it (up to clipboard.history_size, pinned
 * entries are never dropped). It belongs to the current user and is kept in
 * their home (~/.local/share/glyphex/clipboard), so an encrypted home keeps
 * it encrypted. Every change sends a "clipboard" event to every process.
 *
 * Unix side: /dev/clipboard reads the current text and a write replaces it
 * (when the file is closed); /proc/clipboard lists the history.
 * Lua: gx.clipboard (docs/sdk/lua-api.md). Native libraries (KDE Connect)
 * call the functions below; they are in the kernel's export table.
 */
#ifndef GLYPHEX_CLIPBOARD_H
#define GLYPHEX_CLIPBOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLIP_MAX_TEXT   (256 * 1024)    /* longer texts are cut (at a character boundary) */
#define CLIP_MAX_TOTAL  (4 * 1024 * 1024)
#define CLIP_MAX_ITEMS  200
#define CLIP_PREVIEW    160             /* bytes of text in clip_info.preview */

struct clip_info {
    uint32_t id;
    uint64_t time_ms;          /* wall clock (Unix ms) when copied; 0 if the clock was not set */
    uint32_t len;              /* bytes */
    bool     pinned;
    char     source[48];       /* who put it there: an app name, "KDE Connect: <computer>" */
    char     preview[CLIP_PREVIEW + 4];   /* the start of the text, on one line */
};

/* Put text on the clipboard (on top of the history). Returns its id (> 0) or
 * a negative errno. Copying the same text again moves it back to the top. */
int      clipboard_set(const char *text, size_t len, const char *source);
/* The current text (malloc'd, NUL-terminated; free() it) or NULL if empty.
 * info may be NULL. */
char    *clipboard_get(size_t *len, struct clip_info *info);
/* One entry of the history by id (same rules as clipboard_get). */
char    *clipboard_get_entry(uint32_t id, size_t *len, struct clip_info *info);
/* The history, newest first. Returns the number of entries written. */
int      clipboard_list(struct clip_info *out, int max);
/* Make an older entry the current one again. */
int      clipboard_use(uint32_t id);
int      clipboard_remove(uint32_t id);
int      clipboard_pin(uint32_t id, bool pinned);
/* Forget the history; keep_pinned keeps the pinned entries. */
void     clipboard_clear(bool keep_pinned);
/* Changes so far (any change: set, use, remove, pin, clear). */
uint32_t clipboard_seq(void);
/* clipboard.history or clipboard.history_size changed: trim and save. */
void     clipboard_settings_changed(void);

void     clipboard_init(void);          /* /dev/clipboard */
int      clipboard_proc(char *buf, size_t n);   /* /proc/clipboard */

#endif
