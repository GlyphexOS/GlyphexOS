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
    /* 0.8: what the release says about itself (glyphexos-update.ini) */
    char importance[16];        /* "normal" | "recommended" | "critical" */
    char notice[400];           /* shown with the update, e.g. "back up your notes first: ..." */
    bool backup;                /* the release asks to back up first */
    /* the last check of the App Store's sources */
    int  app_updates;
    char app_names[160];
    bool background;            /* the running check was started automatically */
    bool wifi_for_check;        /* Wi-Fi is on only for it (switched off again after) */
    /* 0.13: several versions behind. latest/size/... describe the next one to
     * install; newest is where it ends, steps how many installs that takes. */
    char newest[24];
    int  steps;
    int32_t next_check_s;       /* seconds until the next automatic check (-1: none planned) */
};

/* Notices from GlyphexOS (notices.ini next to the source, docs/updates.md):
 * news, warnings and emergencies for some or all versions. Each is posted
 * once as a notification; important and urgent ones also wait here until the
 * home manager has shown them and the user tapped OK. */
#define UPDATE_NOTICES_MAX 8
struct update_notice {
    char id[48];
    char level[12];             /* "info" | "important" | "urgent" */
    char title[96];
    char body[600];
    char action[160];           /* like a notification's: "app:<id> <arg>" or "" */
};

void update_init(void);                  /* boot: finish an interrupted install, cleanups */
void update_boot_notice(void);           /* session start: "updated to X" notification */
void update_tick(void);                  /* session loop: automatic checks (settings update.*) */
void update_on_wake(void);               /* the reader woke up: check if it is time */
void update_before_sleep(void);          /* going to sleep: stop a background check, Wi-Fi off */
int  update_check(bool by_user);         /* starts a check in the background */
int  update_request_check(void);         /* "Check now": at once if online, else Wi-Fi on for it; <0 impossible */
int  update_request_download(void);      /* "Download": the same, then downloads (Wi-Fi stays on until done) */
/* The address of the update file: the .ini's `url`, else next to the .ini at
 * the address asked for (never the redirected one). */
void update_resolve_url(const char *ini_url, const char *request_url, const char *file, char *out, size_t n);
/* The system's Software update screen (userspace/ui/updatescreen.c, init task). */
void update_screen_run(void);
int  update_download(void);              /* starts downloading the available update */
int  update_request_install(char *err, size_t errlen);   /* asks the init task to install */
bool update_install_requested(void);
/* "Update to the newest": every step is downloaded and installed by itself,
 * across the restarts, until newest is reached (or something fails, or the
 * user closes the update screen: update_stop_chain). */
void update_start_chain(void);
void update_stop_chain(void);
bool update_chain_running(void);
void update_install_now(void);           /* init task, session stopped: never returns on success */
void update_get(struct update_info *out);
const char *update_state_name(enum update_state s);
int  version_compare(const char *a, const char *b);      /* <0, 0, >0 ("0.6.10" > "0.6.9") */

/* Notices waiting for the home manager (important and urgent ones). */
int  update_notices(struct update_notice *out, int max);
void update_notice_ack(const char *id);
/* "What's new": after an update, until the home manager has shown it. */
bool update_whats_new(char *from, size_t fn, char *to, size_t tn);
void update_whats_new_done(void);
/* settings rows (userspace/system/settings.c) */
int  update_status_text(char *b, size_t n);

#endif
