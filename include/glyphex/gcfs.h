/*
 * GlyphexOS - encrypted home folders in the gocryptfs format
 * (userspace/system/gcfs.c, cryptfs.c, docs/encryption.md).
 *
 * The on-disk format is gocryptfs v2 with the feature flags GCMIV128, DirIV,
 * EMENames, LongNames, Raw64 and HKDF, so a home folder can be opened on a
 * computer with gocryptfs (Linux, macOS), cppcryptfs (Windows) or
 * tools/glyphex-crypt.py, with the same PIN or password:
 *
 *   gocryptfs.conf     JSON: the 256-bit master key encrypted with a key made
 *                      from the PIN/password by scrypt (AES-256-GCM)
 *   gocryptfs.diriv    16 random bytes per directory (file name tweak)
 *   names              EME-wide-block AES-256 of the PKCS#7-padded name,
 *                      base64url without padding; longer than 255 characters:
 *                      gocryptfs.longname.<sha256> + a .name file
 *   contents           18-byte header (version 2, 16-byte file id), then
 *                      4096-byte blocks as 16-byte IV + AES-256-GCM + 16-byte
 *                      tag, authenticated with the block number and file id
 *   symlinks           the target encrypted as block 0 without file id
 *
 * Keys: content key = HKDF-SHA256(master, "AES-GCM file content encryption"),
 * name key = HKDF-SHA256(master, "EME filename encryption").
 */
#ifndef GLYPHEX_GCFS_H
#define GLYPHEX_GCFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define GCFS_BLOCK      4096
#define GCFS_HEADER     18
#define GCFS_OVERHEAD   32                 /* IV + tag per block */
#define GCFS_CBLOCK     (GCFS_BLOCK + GCFS_OVERHEAD)
#define GCFS_KEY        32
#define GCFS_LOGN       16                 /* scrypt N = 65536, as gocryptfs */

struct gcfs_vol;

/* Random bytes for keys, IVs and file ids. */
void gcfs_random(void *out, size_t n);

/* scrypt (RFC 7914), HMAC-SHA256-based PBKDF2 inside. 0 or <0. */
int  gcfs_scrypt(const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                 uint64_t N, uint32_t r, uint32_t p, uint8_t *out, size_t outlen);
/* EME (Halevi-Rogaway) with AES-256 as rfjakob/eme: len multiple of 16, 16..2048. */
int  gcfs_eme(const uint8_t key[32], const uint8_t tweak[16], const uint8_t *in, uint8_t *out, size_t len, bool encrypt);

/* A volume's configuration (gocryptfs.conf) in a directory of the lower
 * file system, through the callbacks below (the VFS on the device, POSIX in
 * the host tests). */
struct gcfs_io {
    ssize_t (*read_file)(const char *path, void *buf, size_t max);
    int     (*write_file)(const char *path, const void *buf, size_t len);    /* replace atomically */
};

/* Create gocryptfs.conf + gocryptfs.diriv in cipherdir (which must exist and
 * be empty). The new master key is returned in master (keep it secret). */
int  gcfs_create(const struct gcfs_io *io, const char *cipherdir, const char *secret, int logn, uint8_t master[32]);
/* Unlock: the master key from the PIN/password. -EACCES if wrong. */
int  gcfs_unlock(const struct gcfs_io *io, const char *cipherdir, const char *secret, uint8_t master[32]);
/* New PIN/password (the master key, and so every file, stays the same). */
int  gcfs_rewrap(const struct gcfs_io *io, const char *cipherdir, const uint8_t master[32], const char *new_secret, int logn);

struct gcfs_vol *gcfs_open(const uint8_t master[32]);
void gcfs_close(struct gcfs_vol *v);            /* wipes the keys */

/* Names: out_len >= 4 * (len + 16) / 3 + 4. Returns the encrypted length, or
 * <0. *longname is set when the result is longer than 255 (the caller then
 * stores gocryptfs.longname.<hash> with a .name file: gcfs_longname()). */
int  gcfs_encrypt_name(struct gcfs_vol *v, const uint8_t iv[16], const char *name, char *out, size_t out_len);
int  gcfs_decrypt_name(struct gcfs_vol *v, const uint8_t iv[16], const char *cname, char *out, size_t out_len);
void gcfs_longname(const char *cname, char out[64]);   /* "gocryptfs.longname." + base64url(sha256) */

/* Contents: one block. */
int  gcfs_encrypt_block(struct gcfs_vol *v, const uint8_t *plain, size_t len, uint64_t blockno,
                        const uint8_t fileid[16], uint8_t *out);           /* out: len + 32 */
int  gcfs_decrypt_block(struct gcfs_vol *v, const uint8_t *cipher, size_t clen, uint64_t blockno,
                        const uint8_t fileid[16], uint8_t *out);           /* returns plain length, <0 bad */
/* Symlink targets: base64url text. */
int  gcfs_encrypt_link(struct gcfs_vol *v, const char *target, char *out, size_t out_len);
int  gcfs_decrypt_link(struct gcfs_vol *v, const char *ctarget, char *out, size_t out_len);

/* Sizes */
static inline uint64_t gcfs_plain_size(uint64_t csize)
{
    if (csize <= GCFS_HEADER) return 0;
    uint64_t body = csize - GCFS_HEADER;
    uint64_t full = body / GCFS_CBLOCK, rest = body % GCFS_CBLOCK;
    return full * GCFS_BLOCK + (rest > GCFS_OVERHEAD ? rest - GCFS_OVERHEAD : 0);
}
static inline uint64_t gcfs_cipher_size(uint64_t psize)
{
    if (!psize) return 0;
    uint64_t full = psize / GCFS_BLOCK, rest = psize % GCFS_BLOCK;
    return GCFS_HEADER + full * GCFS_CBLOCK + (rest ? rest + GCFS_OVERHEAD : 0);
}

/* base64 helpers (std with padding for the config, url without for names) */
int  gcfs_b64_encode(const uint8_t *in, size_t n, char *out, size_t out_len, bool url);
int  gcfs_b64_decode(const char *in, size_t n, uint8_t *out, size_t out_len);   /* either alphabet */

#endif
