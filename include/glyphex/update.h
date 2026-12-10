/*
 * GlyphexOS - system updates (userspace/system/update.c, docs/updates.md).
 *
 * A release on GitHub (GlyphexOS/GlyphexOS) carries two assets:
 *   glyphexos-update.ini      version, notes, the update file, its size and SHA-256
 *   glyphexos-<ver>.gxu       a zip: update.ini, kernel.bin, manifest.txt, files/<path>
 * The device fetches the .ini through GitHub's "latest release" link, offers
 * the update with a notification, downloads and verifies it, and installs
 * it with the session stopped: system files (never anything in the user's
 * home, /etc/glyphex.conf or /var) are written next to their target, a
 * journal is committed, the files are renamed into place and the kernel is
 * written last and read back. A power cut at any point is finished on the
 * next boot from the journal.
 */
#ifndef GLYPHEX_UPDATE_H
#define GLYPHEX_UPDATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum update_state {
    UPD_IDLE, UPD_CHECKING, UPD_UP_TO_DATE, UPD_AVAILABLE, UPD_DOWNLOADING, UPD_READY, UPD_INSTALLING, UPD_FAILED,
};

struct update_info {
    enum update_state state;
    char current[24], latest[24], name[64];
    char notes[600];
    int64_t size, done;
    uint32_t last_check;        /* Unix seconds */
    char error[160];
};

void update_init(void);                  /* boot: finish an interrupted install, cleanups */
void update_boot_notice(void);           /* session start: "updated to X" notification */
void update_tick(void);                  /* session loop: the daily automatic check */
int  update_check(bool by_user);         /* starts a check in the background */
int  update_download(void);              /* starts downloading the available update */
int  update_request_install(char *err, size_t errlen);   /* asks the init task to install */
bool update_install_requested(void);
void update_install_now(void);           /* init task, session stopped: never returns on success */
void update_get(struct update_info *out);
const char *update_state_name(enum update_state s);
int  version_compare(const char *a, const char *b);      /* <0, 0, >0 ("0.6.10" > "0.6.9") */

#endif
