/* Host test of userspace/net/crypto.c against published vectors. */
#include <glyphex/wpa_crypto.h>
#include <stdio.h>
#include <string.h>

static int fails;
static void hex(const char *name, const uint8_t *got, const char *want_hex, size_t n)
{
    char g[200] = "";
    for (size_t i = 0; i < n; i++) sprintf(g + 2 * i, "%02x", got[i]);
    int ok = !strcmp(g, want_hex);
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) { printf("     got  %s\n     want %s\n", g, want_hex); fails++; }
}

int main(void)
{
    uint8_t o[64];
    sha1((const uint8_t *)"abc", 3, o);
    hex("SHA-1 abc", o, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);
    hmac_sha1((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, o);
    hex("HMAC-SHA1 RFC2202 #2", o, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", 20);
    /* IEEE 802.11i Annex H.4 */
    wpa_pbkdf2("password", (const uint8_t *)"IEEE", 4, o);
    hex("PBKDF2 password/IEEE", o, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", 32);
    wpa_pbkdf2("ThisIsAPassword", (const uint8_t *)"ThisIsASSID", 11, o);
    hex("PBKDF2 ThisIsAPassword", o, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af", 32);
    /* PRF-512, 802.11i H.3 test 1 */
    uint8_t key[20]; memset(key, 0x0b, 20);
    wpa_prf(key, 20, "prefix", (const uint8_t *)"Hi There", 8, o, 64);
    hex("PRF-512", o, "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a", 64);
    /* FIPS-197 C.1 */
    uint8_t k[16], p[16];
    for (int i = 0; i < 16; i++) { k[i] = (uint8_t)i; p[i] = (uint8_t)(i * 0x11); }
    aes128_encrypt_block(k, p, o);
    hex("AES-128 FIPS-197", o, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);
    /* RFC 3394 4.1 */
    const uint8_t kek[16] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 };
    const uint8_t wrapped[24] = { 0x1F,0xA6,0x8B,0x0A,0x81,0x12,0xB4,0x47,0xAE,0xF3,0x4B,0xD8,0xFB,0x5A,0x7B,0x82,
                                  0x9D,0x3E,0x86,0x23,0x71,0xD2,0xCF,0xE5 };
    int r = aes_key_unwrap(kek, wrapped, 24, o);
    hex("AES key unwrap RFC3394", o, "00112233445566778899aabbccddeeff", 16);
    if (r) { printf("FAIL unwrap integrity\n"); fails++; }
    printf("%s\n", fails ? "SOME TESTS FAILED" : "all WPA crypto tests passed");
    return fails != 0;
}
