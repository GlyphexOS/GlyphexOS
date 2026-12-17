/* WireGuard (third_party/wireguard-lwip) against an independent peer written
 * from the protocol paper in wg_test.py: handshake with a pre-shared key,
 * then a packet each way. Lines of hex on stdin/stdout. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "lwip/opt.h"
#include "wireguard.h"
#include "wireguard-platform.h"
#include "crypto.h"

uint32_t wireguard_sys_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
void wireguard_random_bytes(void *b, size_t n) { FILE *f = fopen("/dev/urandom", "rb"); if (fread(b, 1, n, f) != n) abort(); fclose(f); }
bool wireguard_is_under_load(void) { return false; }
void wireguard_tai64n_now(uint8_t *o)
{
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    uint64_t s = 0x400000000000000aULL + (uint64_t)t.tv_sec; uint32_t n = (uint32_t)t.tv_nsec;
    for (int i = 0; i < 8; i++) o[i] = (uint8_t)(s >> (56 - 8 * i));
    for (int i = 0; i < 4; i++) o[8 + i] = (uint8_t)(n >> (24 - 8 * i));
}
/* lwIP is not linked: only the protocol is tested */
void *mem_calloc(mem_size_t a, mem_size_t b) { return calloc(a, b); }

static void hex(const void *d, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", ((const uint8_t *)d)[i]); printf("\n"); fflush(stdout); }
static size_t unhex(uint8_t *o, size_t max)
{
    static char l[8192];
    if (!fgets(l, sizeof(l), stdin)) return 0;
    size_t n = 0;
    for (char *p = l; p[0] > ' ' && p[1] > ' ' && n < max; p += 2) { char b[3] = { p[0], p[1], 0 }; o[n++] = (uint8_t)strtol(b, NULL, 16); }
    return n;
}

int main(void)
{
    uint8_t priv[32], pub[32], psk[32];
    if (unhex(priv, 32) != 32 || unhex(pub, 32) != 32 || unhex(psk, 32) != 32) return 2;
    static struct wireguard_device dev;
    wireguard_init();
    if (!wireguard_device_init(&dev, priv)) return 3;
    struct wireguard_peer *p = peer_alloc(&dev);
    if (!wireguard_peer_init(&dev, p, pub, psk)) return 4;
    struct message_handshake_initiation m;
    if (!wireguard_create_handshake_initiation(&dev, p, &m)) return 5;
    hex(&m, sizeof(m));
    struct message_handshake_response r;
    if (unhex((uint8_t *)&r, sizeof(r)) != sizeof(r)) return 6;
    if (!wireguard_process_handshake_response(&dev, p, &r)) { fprintf(stderr, "response refused\n"); return 7; }
    wireguard_start_session(p, true);
    struct wireguard_keypair *k = &p->curr_keypair;
    uint8_t plain[64] = "a packet from the reader", enc[200];
    size_t pl = 32;
    memset(enc, 0, sizeof(enc));
    struct message_transport_data *t = (struct message_transport_data *)enc;
    t->type = MESSAGE_TRANSPORT_DATA;
    t->receiver = k->remote_index;
    U64TO8_LITTLE(t->counter, k->sending_counter);
    wireguard_encrypt_packet(t->enc_packet, plain, pl, k);
    hex(enc, 16 + pl + 16);
    uint8_t in[300], out[300];
    size_t n = unhex(in, sizeof(in));
    struct message_transport_data *d = (struct message_transport_data *)in;
    if (n < 32 || !wireguard_decrypt_packet(out, d->enc_packet, n - 16, U8TO64_LITTLE(d->counter), k)) { fprintf(stderr, "cannot decrypt\n"); return 8; }
    hex(out, n - 32);
    return 0;
}
