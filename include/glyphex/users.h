/*
 * GlyphexOS - users, their locks and encrypted homes (userspace/system/users.c,
 * docs/users.md, docs/encryption.md).
 *
 * Every user has a home folder /home/<name> (books, apps, notes, data), an
 * optional lock (a PIN of 4-12 digits or a password) asked when the reader
 * starts and, if wanted, when it wakes up, and optionally an encrypted home:
 * /home/<name>.crypt in the gocryptfs format, opened with the same PIN or
 * password and mounted at /home/<name> (cryptfs.c). Settings, Wi-Fi and the
 * system are shared. Registry: /etc/glyphex/users.conf.
 */
#ifndef GLYPHEX_USERS_H
#define GLYPHEX_USERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USERS_MAX 8

enum user_lock { ULOCK_NONE = 0, ULOCK_PIN = 1, ULOCK_PASSWORD = 2 };

struct user_info {
    char name[33];              /* folder name: /home/<name> */
    char display[48];           /* shown on the lock screen */
    enum user_lock lock;
    bool encrypted;
    bool admin;                 /* the first user: may add and remove users */
    bool current;
    bool unlocked;              /* passed its lock since the reader started */
    bool converting;            /* an interrupted encryption or decryption waits to be finished */
    uint32_t created;
};

void users_init(void);                               /* after settings_init, before the home is used */
int  users_list(struct user_info *out, int max);
int  users_get(const char *name, struct user_info *out);
const char *users_current(void);
int  users_count(void);

/* The lock. verify: 0 ok, -EACCES wrong, -EAGAIN too many tries (users_wait_seconds). */
int  users_verify(const char *name, const char *secret);
uint32_t users_wait_seconds(const char *name);
int  users_failures(const char *name);
/* Verify and open the encrypted home (mounted at /home/<name>). */
int  users_unlock(const char *name, const char *secret, char *err, size_t errlen);
/* Make the user the current one (home alias, setting system.user). The
 * caller stops packages before and rescans after. Other users' encrypted
 * homes are closed. */
int  users_activate(const char *name, char *err, size_t errlen);
bool users_is_unlocked(const char *name);

int  users_create(const char *name, const char *display, enum user_lock lock, const char *secret,
                  char *err, size_t errlen);
int  users_remove(const char *name, const char *secret, char *err, size_t errlen);
int  users_set_lock(const char *name, const char *old_secret, enum user_lock lock, const char *new_secret,
                    char *err, size_t errlen);
int  users_set_display(const char *name, const char *display);
/* The volume's master key as 8 groups of 8 hex digits (gocryptfs -masterkey). */
int  users_recovery_key(const char *name, const char *secret, char out[80], char *err, size_t errlen);

/* Encrypt / decrypt a home folder in place, file by file: each file is copied,
 * read back and compared (SHA-256) before the original is deleted, so a power
 * cut never loses a file; the work resumes at the next unlock. */
typedef void (*users_progress_fn)(uint32_t done, uint32_t total, const char *what, void *ctx);
int  users_encrypt_home(const char *name, const char *secret, users_progress_fn fn, void *ctx, char *err, size_t errlen);
int  users_decrypt_home(const char *name, const char *secret, users_progress_fn fn, void *ctx, char *err, size_t errlen);

/* First-start setup: the first user (renames the home of "reader"). */
int  users_setup_first(const char *name, const char *display, enum user_lock lock, const char *secret,
                       char *err, size_t errlen);

/* The secret is valid for this kind of lock (PIN: 4-12 digits; password 4+). */
bool users_secret_ok(enum user_lock lock, const char *secret, char *err, size_t errlen);
const char *users_lock_name(enum user_lock l);

/* Pictures (0.11, userspace/system/avatar.c): /etc/glyphex/avatars/<name>.png,
 * readable before the home is unlocked. src NULL removes it. */
struct gfx_image;
int  users_avatar_path(const char *name, char *out, size_t n);            /* 0 = there is one */
int  users_avatar_set(const char *name, const char *src, char *err, size_t errlen);
struct gfx_image *users_avatar_load(const char *name, int size);          /* size x size, or NULL */
void users_avatar_draw(const struct gfx_image *img, int cx, int cy, int r, int ring);

#endif
