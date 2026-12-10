/*
 * Downloads: a small, read-only DHT client (BEP 5 get_peers, BEP 43: every
 * query says "ro":1, so other nodes never add us to their tables or send us
 * queries - we only ask). Enough to find peers for magnet links without
 * trackers.
 *
 * A lookup walks towards the torrent's hash: it asks the closest nodes it
 * knows for peers; answers bring peers ("values") or closer nodes ("nodes").
 * It ends after 40 s or when the eight closest nodes have answered. Runs in
 * the torrent thread (dl_bt.c), which owns the socket.
 */
#include "dl.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GLYPHEX_SIM
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#else
#include "lwip/sockets.h"
#endif

#define MAX_NODES   300
#define MAX_LOOKUPS 4
#define LOOKUP_W    48

struct node { uint32_t ip; uint16_t port; uint8_t id[20]; bool has_id; uint32_t seen; uint8_t fails; };
struct cnode { uint32_t ip; uint16_t port; uint8_t id[20]; bool has_id; uint8_t st; uint32_t sent; };   /* st: 0 new, 1 asked, 2 answered, 3 failed */
struct lookup { bool on; uint8_t target[20]; uint32_t started; struct cnode c[LOOKUP_W]; int n; int peers; };

static int sock = -1;
static uint8_t my_id[20];
static struct node nodes[MAX_NODES];
static int nnodes;
static struct lookup lk[MAX_LOOKUPS];
static uint16_t tid_seq;

int dl_dht_socket(void) { return sock; }
int dl_dht_nodes(void) { return nnodes; }

static void open_socket(void)
{
    if (sock >= 0) return;
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return;
    dl_sock_nonblock(sock);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(DL_PORT);
    if (bind(sock, (struct sockaddr *)&a, sizeof(a)) < 0) {      /* the port is taken: any port will do */
        a.sin_port = 0;
        bind(sock, (struct sockaddr *)&a, sizeof(a));
    }
    dl_random(my_id, 20);
}

static void add_node(uint32_t ip, uint16_t port, const uint8_t *id)
{
    if (!ip || !port) return;
    for (int i = 0; i < nnodes; i++)
        if (nodes[i].ip == ip && nodes[i].port == port) {
            if (id) { memcpy(nodes[i].id, id, 20); nodes[i].has_id = true; nodes[i].seen = dl_now_ms(); nodes[i].fails = 0; }
            return;
        }
    int k = nnodes < MAX_NODES ? nnodes++ : -1;
    if (k < 0) {                     /* replace the worst */
        k = 0;
        for (int i = 1; i < MAX_NODES; i++) if (nodes[i].fails > nodes[k].fails || (nodes[i].fails == nodes[k].fails && nodes[i].seen < nodes[k].seen)) k = i;
    }
    nodes[k] = (struct node){ ip, port, { 0 }, id != NULL, id ? dl_now_ms() : 0, 0 };
    if (id) memcpy(nodes[k].id, id, 20);
}

void dl_dht_bootstrap_resolved(uint32_t ip, uint16_t port) { open_socket(); add_node(ip, port, NULL); }

static int cmp_dist(const uint8_t *t, const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < 20; i++) {
        uint8_t x = a[i] ^ t[i], y = b[i] ^ t[i];
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

static void cand_add(struct lookup *l, uint32_t ip, uint16_t port, const uint8_t *id)
{
    for (int i = 0; i < l->n; i++) if (l->c[i].ip == ip && l->c[i].port == port) return;
    struct cnode c = { ip, port, { 0 }, id != NULL, 0, 0 };
    if (id) memcpy(c.id, id, 20);
    /* keep the list sorted by distance (unknown ids last) */
    int pos = l->n;
    for (int i = 0; i < l->n; i++) {
        if (!c.has_id) break;
        if (!l->c[i].has_id || cmp_dist(l->target, c.id, l->c[i].id) < 0) { pos = i; break; }
    }
    if (pos >= LOOKUP_W) return;
    if (l->n == LOOKUP_W) l->n--;
    memmove(&l->c[pos + 1], &l->c[pos], (size_t)(l->n - pos) * sizeof(c));
    l->c[pos] = c;
    l->n++;
}

void dl_dht_lookup(const uint8_t hash[20])
{
    open_socket();
    if (sock < 0 || nnodes == 0) return;
    for (int i = 0; i < MAX_LOOKUPS; i++) if (lk[i].on && !memcmp(lk[i].target, hash, 20)) return;
    int k = -1;
    for (int i = 0; i < MAX_LOOKUPS; i++) if (!lk[i].on) { k = i; break; }
    if (k < 0) return;
    struct lookup *l = &lk[k];
    memset(l, 0, sizeof(*l));
    l->on = true;
    memcpy(l->target, hash, 20);
    l->started = dl_now_ms();
    for (int i = 0; i < nnodes; i++) if (nodes[i].fails < 3) cand_add(l, nodes[i].ip, nodes[i].port, nodes[i].has_id ? nodes[i].id : NULL);
}

static void send_query(int li, int ci)
{
    struct lookup *l = &lk[li];
    struct cnode *c = &l->c[ci];
    uint16_t tid = (uint16_t)((li << 12) | ((tid_seq++ & 0xf) << 8) | ci);
    struct dlbuf b = { 0 };
    dlb_str(&b, "d1:ad2:id20:");
    dlb_add(&b, my_id, 20);
    dlb_str(&b, "9:info_hash20:");
    dlb_add(&b, l->target, 20);
    dlb_str(&b, "e1:q9:get_peers2:roi1e1:t2:");
    uint8_t t2[2] = { (uint8_t)(tid >> 8), (uint8_t)tid };
    dlb_add(&b, t2, 2);
    dlb_str(&b, "1:y1:qe");
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(c->port);
    a.sin_addr.s_addr = c->ip;
    sendto(sock, b.p, b.len, 0, (struct sockaddr *)&a, sizeof(a));
    dlb_free(&b);
    c->st = 1;
    c->sent = dl_now_ms();
}

void dl_dht_tick(void)
{
    if (sock < 0) return;
    uint32_t now = dl_now_ms();
    for (int li = 0; li < MAX_LOOKUPS; li++) {
        struct lookup *l = &lk[li];
        if (!l->on) continue;
        int inflight = 0, answered_close = 0;
        for (int i = 0; i < l->n; i++) {
            if (l->c[i].st == 1 && now - l->c[i].sent > 4000) {
                l->c[i].st = 3;
                for (int k = 0; k < nnodes; k++) if (nodes[k].ip == l->c[i].ip && nodes[k].port == l->c[i].port && nodes[k].fails < 255) nodes[k].fails++;
            }
            if (l->c[i].st == 1) inflight++;
        }
        for (int i = 0; i < l->n && i < 8; i++) if (l->c[i].st == 2) answered_close++;
        if (now - l->started > 40000 || (answered_close >= 8 && inflight == 0)) {
            dl_log("DHT lookup ended: %d peers, %d nodes known", l->peers, nnodes);
            l->on = false;
            continue;
        }
        for (int i = 0; i < l->n && inflight < 6; i++)
            if (l->c[i].st == 0) { send_query(li, i); inflight++; }
    }
}

void dl_dht_input(void)
{
    uint8_t pkt[2048];
    for (int round = 0; round < 32; round++) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = (int)recvfrom(sock, pkt, sizeof(pkt) - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) return;
        struct be *m = be_parse(pkt, (size_t)n, NULL);
        if (!m) continue;
        size_t yl, tl;
        const char *y = be_str(m, "y", &yl);
        const char *t = be_str(m, "t", &tl);
        if (!y || yl != 1 || !t || tl != 2) { be_free(m); continue; }
        uint16_t tid = (uint16_t)((uint8_t)t[0] << 8 | (uint8_t)t[1]);
        int li = tid >> 12;
        if (li >= MAX_LOOKUPS || !lk[li].on) { be_free(m); continue; }
        struct lookup *l = &lk[li];
        /* the list may have moved since the query: find the node by its address */
        struct cnode *c = NULL;
        for (int i = 0; i < l->n; i++)
            if (l->c[i].ip == from.sin_addr.s_addr && l->c[i].port == ntohs(from.sin_port) && l->c[i].st == 1) { c = &l->c[i]; break; }
        if (!c) { be_free(m); continue; }
        if (y[0] != 'r') { c->st = 3; be_free(m); continue; }
        struct be *r = be_get(m, "r");
        size_t il;
        const char *id = be_str(r, "id", &il);
        c->st = 2;
        if (id && il == 20) add_node(c->ip, c->port, (const uint8_t *)id);
        struct be *vals = be_get(r, "values");
        if (vals && vals->t == BE_LIST) {
            struct dlbuf peers = { 0 };
            for (size_t i = 0; i < vals->n; i++)
                if (vals->kids[i].t == BE_STR && vals->kids[i].slen == 6) dlb_add(&peers, vals->kids[i].s, 6);
            if (peers.len) { dl_bt_found_peers(l->target, peers.p, peers.len); l->peers += (int)(peers.len / 6); }
            dlb_free(&peers);
        }
        size_t nl;
        const uint8_t *nn = (const uint8_t *)be_str(r, "nodes", &nl);
        for (size_t i = 0; nn && i + 26 <= nl; i += 26) {
            uint32_t ip;
            memcpy(&ip, nn + i + 20, 4);
            uint16_t port = (uint16_t)(nn[i + 24] << 8 | nn[i + 25]);
            add_node(ip, port, nn + i);
            cand_add(l, ip, port, nn + i);
        }
        be_free(m);
    }
}
