/*
 * GlyphexOS - the cryptography WPA2-Personal needs (userspace/net/crypto.c):
 * SHA-1, HMAC-SHA1, PBKDF2 (passphrase -> PMK), the 802.11 PRF (PTK),
 * AES-128 and AES key unwrap (RFC 3394, the group key). CCMP itself runs in
 * the Wi-Fi chip. Tested against RFC/IEEE vectors: make -C tools/tests wpa.
 */
#ifndef GLYPHEX_WPA_CRYPTO_H
#define GLYPHEX_WPA_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

void sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *data, size_t len, uint8_t out[20]);
/* passphrase + SSID -> 32-byte PMK (4096 iterations) */
void wpa_pbkdf2(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);
/* IEEE 802.11 PRF-n (SHA-1): label, data -> out (n/8 bytes) */
void wpa_prf(const uint8_t *key, size_t klen, const char *label, const uint8_t *data, size_t dlen,
             uint8_t *out, size_t outlen);
void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
/* RFC 3394 unwrap: in = n+1 64-bit blocks; out = n blocks. 0 ok, -1 integrity failure */
int  aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, size_t inlen, uint8_t *out);

#endif
