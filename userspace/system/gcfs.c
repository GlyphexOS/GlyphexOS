/*
 * GlyphexOS - the gocryptfs format: keys, names, blocks (include/glyphex/gcfs.h).
 *
 * Checked against gocryptfs's own example file system (tests: tools/tests/
 * cryptfs_test.c decrypts gocryptfs v1.3 data with the password "test") and
 * against tools/glyphex-crypt.py; scrypt against RFC 7914, EME against the
 * vectors of rfjakob/eme.
 */
#include <glyphex/gcfs.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/aes.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"
#include "mbedtls/platform_util.h"

#define INFO_CONTENT "AES-GCM file content encryption"
#define INFO_NAMES   "EME filename encryption"

struct gcfs_vol {
    mbedtls_gcm_context gcm;
    uint8_t eme_key[32];
};

/* ------------------------------------------------------------ base64 */

static const char B64S[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char B64U[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int gcfs_b64_encode(const uint8_t *in, size_t n, char *out, size_t out_len, bool url)
{
    const char *a = url ? B64U : B64S;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        size_t k = n - i >= 3 ? 4 : n - i + 1;
        for (size_t j = 0; j < 4; j++) {
            if (o + 1 >= out_len) return -ENAMETOOLONG;
            if (j < k) out[o++] = a[(v >> (18 - 6 * j)) & 63];
            else if (!url) out[o++] = '=';
        }
    }
    out[o] = 0;
    return (int)o;
}

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

int gcfs_b64_decode(const char *in, size_t n, uint8_t *out, size_t out_len)
{
    uint32_t v = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (in[i] == '=') break;
        int x = b64v((unsigned char)in[i]);
        if (x < 0) return -EINVAL;
        v = v << 6 | (uint32_t)x;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= out_len) return -ENAMETOOLONG;
            out[o++] = (uint8_t)(v >> bits);
        }
    }
    return (int)o;
}

/* ------------------------------------------------------------ scrypt (RFC 7914) */

static inline uint32_t rotl(uint32_t x, int k) { return x << k | x >> (32 - k); }

static void salsa20_8(uint32_t B[16])
{
    uint32_t x[16];
    memcpy(x, B, sizeof(x));
    for (int i = 0; i < 8; i += 2) {
        x[4] ^= rotl(x[0] + x[12], 7);  x[8] ^= rotl(x[4] + x[0], 9);
        x[12] ^= rotl(x[8] + x[4], 13); x[0] ^= rotl(x[12] + x[8], 18);
        x[9] ^= rotl(x[5] + x[1], 7);   x[13] ^= rotl(x[9] + x[5], 9);
        x[1] ^= rotl(x[13] + x[9], 13); x[5] ^= rotl(x[1] + x[13], 18);
        x[14] ^= rotl(x[10] + x[6], 7); x[2] ^= rotl(x[14] + x[10], 9);
        x[6] ^= rotl(x[2] + x[14], 13); x[10] ^= rotl(x[6] + x[2], 18);
        x[3] ^= rotl(x[15] + x[11], 7); x[7] ^= rotl(x[3] + x[15], 9);
        x[11] ^= rotl(x[7] + x[3], 13); x[15] ^= rotl(x[11] + x[7], 18);
        x[1] ^= rotl(x[0] + x[3], 7);   x[2] ^= rotl(x[1] + x[0], 9);
        x[3] ^= rotl(x[2] + x[1], 13);  x[0] ^= rotl(x[3] + x[2], 18);
        x[6] ^= rotl(x[5] + x[4], 7);   x[7] ^= rotl(x[6] + x[5], 9);
        x[4] ^= rotl(x[7] + x[6], 13);  x[5] ^= rotl(x[4] + x[7], 18);
        x[11] ^= rotl(x[10] + x[9], 7); x[8] ^= rotl(x[11] + x[10], 9);
        x[9] ^= rotl(x[8] + x[11], 13); x[10] ^= rotl(x[9] + x[8], 18);
        x[12] ^= rotl(x[15] + x[14], 7); x[13] ^= rotl(x[12] + x[15], 9);
        x[14] ^= rotl(x[13] + x[12], 13); x[15] ^= rotl(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; i++) B[i] += x[i];
}

/* B (2r blocks of 16 words) -> B, Y scratch */
static void blockmix(uint32_t *B, uint32_t *Y, uint32_t r)
{
    uint32_t X[16];
    memcpy(X, &B[(2 * r - 1) * 16], 64);
    for (uint32_t i = 0; i < 2 * r; i++) {
        for (int k = 0; k < 16; k++) X[k] ^= B[i * 16 + k];
        salsa20_8(X);
        memcpy(&Y[i * 16], X, 64);
    }
    for (uint32_t i = 0; i < r; i++) {
        memcpy(&B[i * 16], &Y[(2 * i) * 16], 64);
        memcpy(&B[(r + i) * 16], &Y[(2 * i + 1) * 16], 64);
    }
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

int gcfs_scrypt(const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                uint64_t N, uint32_t r, uint32_t p, uint8_t *out, size_t outlen)
{
    if (N < 2 || (N & (N - 1)) || !r || !p || N > (1u << 22)) return -EINVAL;
    size_t blen = (size_t)128 * r;
    uint8_t *B = malloc(blen * p);
    uint32_t *X = malloc(blen), *Y = malloc(blen), *V = malloc(blen * (size_t)N);
    int ret = -ENOMEM;
    if (!B || !X || !Y || !V) goto out;
    ret = -EIO;
    if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pw, pwlen, salt, saltlen, 1, (uint32_t)(blen * p), B)) goto out;
    size_t words = blen / 4;
    for (uint32_t k = 0; k < p; k++) {
        uint8_t *Bk = B + k * blen;
        for (size_t i = 0; i < words; i++) X[i] = le32(Bk + 4 * i);
        for (uint64_t i = 0; i < N; i++) {
            memcpy(&V[i * words], X, blen);
            blockmix(X, Y, r);
        }
        for (uint64_t i = 0; i < N; i++) {
            uint32_t j = X[(2 * r - 1) * 16] & (uint32_t)(N - 1);
            const uint32_t *Vj = &V[(size_t)j * words];
            for (size_t w = 0; w < words; w++) X[w] ^= Vj[w];
            blockmix(X, Y, r);
        }
        for (size_t i = 0; i < words; i++) put_le32(Bk + 4 * i, X[i]);
    }
    ret = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pw, pwlen, B, blen * p, 1, (uint32_t)outlen, out) ? -EIO : 0;
out:
    if (V) { mbedtls_platform_zeroize(V, blen * (size_t)N); free(V); }
    if (B) { mbedtls_platform_zeroize(B, blen * p); free(B); }
    if (X) { mbedtls_platform_zeroize(X, blen); free(X); }
    if (Y) { mbedtls_platform_zeroize(Y, blen); free(Y); }
    return ret;
}

/* ------------------------------------------------------------ EME */

static void mul2(uint8_t b[16])
{
    uint8_t t[16];
    t[0] = (uint8_t)(2 * b[0]);
    if (b[15] >= 128) t[0] ^= 135;
    for (int j = 1; j < 16; j++) t[j] = (uint8_t)(2 * b[j] + (b[j - 1] >= 128 ? 1 : 0));
    memcpy(b, t, 16);
}

static void xor16(uint8_t *o, const uint8_t *a, const uint8_t *b) { for (int i = 0; i < 16; i++) o[i] = a[i] ^ b[i]; }

int gcfs_eme(const uint8_t key[32], const uint8_t tweak[16], const uint8_t *in, uint8_t *out, size_t len, bool encrypt)
{
    size_t m = len / 16;
    if (len % 16 || m == 0 || m > 128) return -EINVAL;
    mbedtls_aes_context enc, tr;
    mbedtls_aes_init(&enc);
    mbedtls_aes_init(&tr);
    mbedtls_aes_setkey_enc(&enc, key, 256);
    if (encrypt) mbedtls_aes_setkey_enc(&tr, key, 256); else mbedtls_aes_setkey_dec(&tr, key, 256);
    int mode = encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT;
    uint8_t (*L)[16] = malloc(m * 16);
    uint8_t *C = malloc(len);
    if (!L || !C) { free(L); free(C); mbedtls_aes_free(&enc); mbedtls_aes_free(&tr); return -ENOMEM; }
    uint8_t li[16] = { 0 }, zero[16] = { 0 };
    mbedtls_aes_crypt_ecb(&enc, MBEDTLS_AES_ENCRYPT, zero, li);
    for (size_t i = 0; i < m; i++) { mul2(li); memcpy(L[i], li, 16); }
    uint8_t t[16];
    for (size_t j = 0; j < m; j++) {
        xor16(t, in + 16 * j, L[j]);
        mbedtls_aes_crypt_ecb(&tr, mode, t, C + 16 * j);
    }
    uint8_t MP[16], MC[16], M[16];
    xor16(MP, C, tweak);
    for (size_t j = 1; j < m; j++) xor16(MP, MP, C + 16 * j);
    mbedtls_aes_crypt_ecb(&tr, mode, MP, MC);
    xor16(M, MP, MC);
    for (size_t j = 1; j < m; j++) {
        mul2(M);
        xor16(C + 16 * j, C + 16 * j, M);
    }
    uint8_t CCC1[16];
    xor16(CCC1, MC, tweak);
    for (size_t j = 1; j < m; j++) xor16(CCC1, CCC1, C + 16 * j);
    memcpy(C, CCC1, 16);
    for (size_t j = 0; j < m; j++) {
        mbedtls_aes_crypt_ecb(&tr, mode, C + 16 * j, t);
        xor16(out + 16 * j, t, L[j]);
    }
    mbedtls_platform_zeroize(C, len);
    free(C);
    free(L);
    mbedtls_aes_free(&enc);
    mbedtls_aes_free(&tr);
    return 0;
}

/* ------------------------------------------------------------ keys */

static int hkdf32(const uint8_t key[32], const char *info, uint8_t out[32])
{
    return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), NULL, 0, key, 32,
                        (const uint8_t *)info, strlen(info), out, 32) ? -EIO : 0;
}

static int gcm_seal(const uint8_t key[32], const uint8_t *plain, size_t len, uint64_t blockno,
                    const uint8_t *fileid, uint8_t *out)
{
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    uint8_t ad[24];
    for (int i = 0; i < 8; i++) ad[i] = (uint8_t)(blockno >> (56 - 8 * i));
    if (fileid) memcpy(ad + 8, fileid, 16);
    gcfs_random(out, 16);
    if (!r) r = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, len, out, 16, ad, fileid ? 24 : 8, plain, out + 16, 16, out + 16 + len);
    mbedtls_gcm_free(&g);
    return r ? -EIO : 0;
}

static int gcm_open(const uint8_t key[32], const uint8_t *in, size_t clen, uint64_t blockno, const uint8_t *fileid, uint8_t *out)
{
    if (clen < 32) return -EINVAL;
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    uint8_t ad[24];
    for (int i = 0; i < 8; i++) ad[i] = (uint8_t)(blockno >> (56 - 8 * i));
    if (fileid) memcpy(ad + 8, fileid, 16);
    size_t len = clen - 32;
    if (!r) r = mbedtls_gcm_auth_decrypt(&g, len, in, 16, ad, fileid ? 24 : 8, in + 16 + len, 16, in + 16, out);
    mbedtls_gcm_free(&g);
    return r ? -EBADMSG : (int)len;
}

/* ------------------------------------------------------------ gocryptfs.conf */

static const char *find_key(const char *json, const char *key)
{
    char k[40];
    snprintf(k, sizeof(k), "\"%s\"", key);
    const char *p = strstr(json, k);
    if (!p) return NULL;
    p = strchr(p + strlen(k), ':');
    if (!p) return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static int json_str(const char *json, const char *key, char *out, size_t n)
{
    const char *p = find_key(json, key);
    if (!p || *p != '"') return -EINVAL;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < n) out[i++] = *p++;
    out[i] = 0;
    return *p == '"' ? 0 : -EINVAL;
}

static long long json_num(const char *json, const char *key)
{
    const char *p = find_key(json, key);
    return p ? strtoll(p, NULL, 10) : -1;
}

static int write_conf(const struct gcfs_io *io, const char *dir, const uint8_t master[32], const char *secret, int logn)
{
    uint8_t salt[32], kek[32], ckey[32], ek[16 + 32 + 16];
    gcfs_random(salt, sizeof(salt));
    int r = gcfs_scrypt((const uint8_t *)secret, strlen(secret), salt, 32, 1ull << logn, 8, 1, kek, 32);
    if (!r) r = hkdf32(kek, INFO_CONTENT, ckey);
    if (!r) r = gcm_seal(ckey, master, 32, 0, NULL, ek);
    mbedtls_platform_zeroize(kek, 32);
    mbedtls_platform_zeroize(ckey, 32);
    if (r) return r;
    char eks[96], salts[64];
    gcfs_b64_encode(ek, sizeof(ek), eks, sizeof(eks), false);
    gcfs_b64_encode(salt, sizeof(salt), salts, sizeof(salts), false);
    char conf[640];
    int n = snprintf(conf, sizeof(conf),
        "{\n\t\"Creator\": \"GlyphexOS (gocryptfs format)\",\n\t\"EncryptedKey\": \"%s\",\n\t\"ScryptObject\": {\n"
        "\t\t\"Salt\": \"%s\",\n\t\t\"N\": %llu,\n\t\t\"R\": 8,\n\t\t\"P\": 1,\n\t\t\"KeyLen\": 32\n\t},\n"
        "\t\"Version\": 2,\n\t\"FeatureFlags\": [\n\t\t\"HKDF\",\n\t\t\"GCMIV128\",\n\t\t\"DirIV\",\n\t\t\"EMENames\",\n"
        "\t\t\"LongNames\",\n\t\t\"Raw64\"\n\t]\n}\n", eks, salts, 1ull << logn);
    char path[512];
    snprintf(path, sizeof(path), "%s/gocryptfs.conf", dir);
    return io->write_file(path, conf, (size_t)n) < 0 ? -EIO : 0;
}

int gcfs_create(const struct gcfs_io *io, const char *dir, const char *secret, int logn, uint8_t master[32])
{
    gcfs_random(master, 32);
    int r = write_conf(io, dir, master, secret, logn);
    if (r) return r;
    uint8_t iv[16];
    gcfs_random(iv, 16);
    char path[512];
    snprintf(path, sizeof(path), "%s/gocryptfs.diriv", dir);
    return io->write_file(path, iv, 16) < 0 ? -EIO : 0;
}

int gcfs_rewrap(const struct gcfs_io *io, const char *dir, const uint8_t master[32], const char *new_secret, int logn)
{
    return write_conf(io, dir, master, new_secret, logn);
}

int gcfs_unlock(const struct gcfs_io *io, const char *dir, const char *secret, uint8_t master[32])
{
    char path[512], conf[2048];
    snprintf(path, sizeof(path), "%s/gocryptfs.conf", dir);
    ssize_t n = io->read_file(path, conf, sizeof(conf) - 1);
    if (n <= 0) return -ENOENT;
    conf[n] = 0;
    static const char *const need[] = { "\"HKDF\"", "\"GCMIV128\"", "\"DirIV\"", "\"EMENames\"", "\"Raw64\"", NULL };
    for (int i = 0; need[i]; i++) if (!strstr(conf, need[i])) return -ENOTSUP;
    if (json_num(conf, "Version") != 2) return -ENOTSUP;
    char eks[128], salts[96];
    if (json_str(conf, "EncryptedKey", eks, sizeof(eks)) || json_str(conf, "Salt", salts, sizeof(salts))) return -EINVAL;
    long long N = json_num(conf, "N"), R = json_num(conf, "R"), P = json_num(conf, "P"), KL = json_num(conf, "KeyLen");
    if (N < 1024 || R < 1 || P < 1 || KL != 32) return -EINVAL;
    uint8_t ek[96], salt[64], kek[32], ckey[32];
    int ekl = gcfs_b64_decode(eks, strlen(eks), ek, sizeof(ek));
    int sl = gcfs_b64_decode(salts, strlen(salts), salt, sizeof(salt));
    if (ekl != 16 + 32 + 16 || sl <= 0) return -EINVAL;
    int r = gcfs_scrypt((const uint8_t *)secret, strlen(secret), salt, (size_t)sl, (uint64_t)N, (uint32_t)R, (uint32_t)P, kek, 32);
    if (!r) r = hkdf32(kek, INFO_CONTENT, ckey);
    if (!r) r = gcm_open(ckey, ek, (size_t)ekl, 0, NULL, master) == 32 ? 0 : -EACCES;
    mbedtls_platform_zeroize(kek, 32);
    mbedtls_platform_zeroize(ckey, 32);
    return r;
}

/* ------------------------------------------------------------ the volume */

struct gcfs_vol *gcfs_open(const uint8_t master[32])
{
    struct gcfs_vol *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    uint8_t ck[32];
    if (hkdf32(master, INFO_CONTENT, ck) || hkdf32(master, INFO_NAMES, v->eme_key)) { free(v); return NULL; }
    mbedtls_gcm_init(&v->gcm);
    int r = mbedtls_gcm_setkey(&v->gcm, MBEDTLS_CIPHER_ID_AES, ck, 256);
    mbedtls_platform_zeroize(ck, 32);
    if (r) { gcfs_close(v); return NULL; }
    return v;
}

void gcfs_close(struct gcfs_vol *v)
{
    if (!v) return;
    mbedtls_gcm_free(&v->gcm);
    mbedtls_platform_zeroize(v, sizeof(*v));
    free(v);
}

int gcfs_encrypt_name(struct gcfs_vol *v, const uint8_t iv[16], const char *name, char *out, size_t out_len)
{
    size_t n = strlen(name);
    if (!n || n > 255) return -ENAMETOOLONG;
    size_t pad = 16 - n % 16, len = n + pad;
    uint8_t buf[272], enc[272];
    memcpy(buf, name, n);
    memset(buf + n, (int)pad, pad);
    int r = gcfs_eme(v->eme_key, iv, buf, enc, len, true);
    if (r) return r;
    return gcfs_b64_encode(enc, len, out, out_len, true);
}

int gcfs_decrypt_name(struct gcfs_vol *v, const uint8_t iv[16], const char *cname, char *out, size_t out_len)
{
    uint8_t enc[400], dec[400];
    int len = gcfs_b64_decode(cname, strlen(cname), enc, sizeof(enc));
    if (len <= 0 || len % 16) return -EINVAL;
    int r = gcfs_eme(v->eme_key, iv, enc, dec, (size_t)len, false);
    if (r) return r;
    int pad = dec[len - 1];
    if (pad < 1 || pad > 16 || pad > len) return -EINVAL;
    for (int i = len - pad; i < len; i++) if (dec[i] != pad) return -EINVAL;
    size_t n = (size_t)(len - pad);
    if (n + 1 > out_len) return -ENAMETOOLONG;
    for (size_t i = 0; i < n; i++) if (!dec[i] || dec[i] == '/') return -EINVAL;
    memcpy(out, dec, n);
    out[n] = 0;
    return (int)n;
}

void gcfs_longname(const char *cname, char out[64])
{
    uint8_t h[32];
    mbedtls_sha256((const uint8_t *)cname, strlen(cname), h, 0);
    char b[48];
    gcfs_b64_encode(h, 32, b, sizeof(b), true);
    snprintf(out, 64, "gocryptfs.longname.%.43s", b);
}

int gcfs_encrypt_block(struct gcfs_vol *v, const uint8_t *plain, size_t len, uint64_t blockno,
                       const uint8_t fileid[16], uint8_t *out)
{
    uint8_t ad[24];
    for (int i = 0; i < 8; i++) ad[i] = (uint8_t)(blockno >> (56 - 8 * i));
    memcpy(ad + 8, fileid, 16);
    gcfs_random(out, 16);
    return mbedtls_gcm_crypt_and_tag(&v->gcm, MBEDTLS_GCM_ENCRYPT, len, out, 16, ad, 24, plain, out + 16, 16,
                                     out + 16 + len) ? -EIO : 0;
}

int gcfs_decrypt_block(struct gcfs_vol *v, const uint8_t *in, size_t clen, uint64_t blockno,
                       const uint8_t fileid[16], uint8_t *out)
{
    if (clen <= 32) return clen == 0 ? 0 : -EBADMSG;
    size_t len = clen - 32;
    bool hole = true;                                  /* an all-zero block is a hole (gocryptfs) */
    for (size_t i = 0; i < clen && hole; i++) if (in[i]) hole = false;
    if (hole) { memset(out, 0, len); return (int)len; }
    uint8_t ad[24];
    for (int i = 0; i < 8; i++) ad[i] = (uint8_t)(blockno >> (56 - 8 * i));
    memcpy(ad + 8, fileid, 16);
    return mbedtls_gcm_auth_decrypt(&v->gcm, len, in, 16, ad, 24, in + 16 + len, 16, in + 16, out) ? -EBADMSG : (int)len;
}

int gcfs_encrypt_link(struct gcfs_vol *v, const char *target, char *out, size_t out_len)
{
    size_t n = strlen(target);
    uint8_t *buf = malloc(n + 32);
    if (!buf) return -ENOMEM;
    uint8_t ad[8] = { 0 };
    gcfs_random(buf, 16);
    int r = mbedtls_gcm_crypt_and_tag(&v->gcm, MBEDTLS_GCM_ENCRYPT, n, buf, 16, ad, 8, (const uint8_t *)target,
                                      buf + 16, 16, buf + 16 + n) ? -EIO : 0;
    if (!r) r = gcfs_b64_encode(buf, n + 32, out, out_len, true);
    free(buf);
    return r;
}

int gcfs_decrypt_link(struct gcfs_vol *v, const char *ct, char *out, size_t out_len)
{
    uint8_t buf[1100];
    int n = gcfs_b64_decode(ct, strlen(ct), buf, sizeof(buf));
    if (n < 32) return -EINVAL;
    size_t len = (size_t)n - 32;
    if (len + 1 > out_len) return -ENAMETOOLONG;
    uint8_t ad[8] = { 0 };
    if (mbedtls_gcm_auth_decrypt(&v->gcm, len, buf, 16, ad, 8, buf + 16 + len, 16, buf + 16, (uint8_t *)out)) return -EBADMSG;
    out[len] = 0;
    return (int)len;
}
