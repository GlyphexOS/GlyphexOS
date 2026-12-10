/*
 * Downloads: BitTorrent, download only.
 *
 *   - .torrent files and magnet links (the info dictionary then comes from
 *     peers with ut_metadata, BEP 9/10, and is checked against the hash)
 *   - trackers over HTTP(S) and UDP (BEP 3, 15, 23), peers from the DHT
 *     (dl_dht.c) and from peer exchange (ut_pex)
 *   - the peer wire protocol: rarest piece first, 16 KiB blocks, up to
 *     MAX_REQ requests in flight per peer, end game; every piece is checked
 *     with its SHA-1 (read back from the card) before it counts
 *   - it never uploads: nobody is unchoked, no "have" or bitfield is sent,
 *     metadata requests are rejected, trackers hear uploaded=0, and once a
 *     torrent is complete every connection is closed (no seeding)
 *
 * One thread ("dl-bt") runs every connection with select(); another
 * ("dl-trk") talks to the trackers so a slow tracker never stalls a download.
 * State per torrent in DL_STATE_DIR: <hash>.info (the info dictionary),
 * <hash>.trk (trackers) and <hash>.bf (the pieces we have, the files wanted).
 */
#include "dl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "lua.h"
#include "lauxlib.h"

#ifdef GLYPHEX_SIM
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#else
#include "lwip/sockets.h"
#include "lwip/inet.h"
#endif

#define BLOCK        16384u
#define MAX_REQ      12
#define MAX_ACTIVE   48
#define MAX_CANDS    500
#define MAX_TRACKERS 24
#define META_MAX     (8u << 20)

struct tracker {
    char     url[300];
    uint32_t next;            /* dl_now_ms() of the next announce */
    uint32_t interval;        /* s */
    int      fails, seeds, leechers, got;
    bool     busy, started;
    char     status[96];
};

struct tfile {
    char    path[512];
    char    rel[300];         /* inside the torrent, for the list */
    int64_t len, off;
    bool    wanted;
};

struct pdl {                   /* a piece being downloaded */
    uint32_t index;
    uint16_t nblocks, nrecv;
    uint8_t *st;               /* per block: 0 free, 1 requested, 2 written */
};

struct peer {
    struct peer *next;
    int      fd;
    uint32_t ip;
    uint16_t port;
    int      state;            /* 0 connecting, 1 handshake sent, 2 talking */
    uint32_t t_conn, last_rx, unchoked_at, interested_at;
    bool     choked, ext, dead, seed;
    uint8_t *bf;
    size_t   bflen;
    uint32_t nhave;
    uint8_t  ut_meta, ut_pex;
    int64_t  meta_size;
    int      meta_req;         /* metadata piece asked for (-1 none) */
    uint32_t meta_req_t;
    struct { uint32_t piece, begin, len, t; } rq[MAX_REQ];
    int      nrq;
    uint8_t *in;  size_t inlen, incap;
    uint8_t *out; size_t outlen, outcap;
    uint64_t got;
    uint32_t rate, rate_bytes, rate_t;
    int      bad;
    char     client[48];
};

struct cand { uint32_t ip; uint16_t port; uint32_t next_try; uint8_t fails; bool busy; };

struct torrent {
    struct dl_job *job;
    uint8_t  hash[20];
    char     hex[41];
    uint8_t  peer_id[20];
    /* metadata */
    bool     has_meta;
    uint8_t *meta;  size_t meta_len;
    uint8_t *meta_got;  int meta_pieces;
    struct be *info;
    /* content */
    char     name[200];
    char     root[512];
    int64_t  total;
    uint32_t plen, np;
    const uint8_t *hashes;
    struct tfile *files;
    int      nfiles;
    uint8_t *have, *want;
    uint16_t *avail;
    uint32_t nhave;
    int64_t  want_bytes, have_bytes;
    struct pdl act[MAX_ACTIVE];
    int      nact;
    /* swarm */
    struct tracker tr[MAX_TRACKERS];
    int      ntr;
    struct peer *peers;
    int      npeers;
    struct cand cands[MAX_CANDS];
    int      ncands;
    uint32_t last_dht, last_save, rate_bytes, rate_t;
    bool     dirty, checking, endgame, finished_once, private_;
    uint32_t check_i;
    int      fd_file[4], fd_fd[4], fd_next;
    struct torrent *next;
};

static struct torrent *torrents;
static uint32_t total_peers;

/* ------------------------------------------------------------ helpers */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static bool bit(const uint8_t *bf, uint32_t i) { return bf && (bf[i >> 3] >> (7 - (i & 7))) & 1; }
static void setbit(uint8_t *bf, uint32_t i) { bf[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); }
static void clrbit(uint8_t *bf, uint32_t i) { bf[i >> 3] &= (uint8_t)~(0x80 >> (i & 7)); }

static uint32_t piece_size(const struct torrent *t, uint32_t i)
{
    if (i + 1 < t->np) return t->plen;
    int64_t r = t->total - (int64_t)t->plen * (t->np - 1);
    return (uint32_t)r;
}

static void tohex(const uint8_t *h, char *out) { for (int i = 0; i < 20; i++) snprintf(out + 2 * i, 3, "%02x", h[i]); }

static void state_path(const struct torrent *t, const char *ext, char *out, size_t n)
{
    snprintf(out, n, "%s/%s.%s", DL_STATE_DIR, t->hex, ext);
}

static void add_cand(struct torrent *t, uint32_t ip, uint16_t port)
{
    if (!port || !ip || ip == 0xffffffffu) return;
    for (int i = 0; i < t->ncands; i++) if (t->cands[i].ip == ip && t->cands[i].port == port) return;
    if (t->ncands >= MAX_CANDS) {
        /* forget one that failed */
        int worst = -1;
        for (int i = 0; i < t->ncands; i++) if (!t->cands[i].busy && (worst < 0 || t->cands[i].fails > t->cands[worst].fails)) worst = i;
        if (worst < 0 || t->cands[worst].fails == 0) return;
        t->cands[worst] = t->cands[--t->ncands];
    }
    t->cands[t->ncands++] = (struct cand){ ip, port, 0, 0, false };
}

static void add_compact(struct torrent *t, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i + 6 <= n; i += 6) {
        uint32_t ip;
        memcpy(&ip, p + i, 4);
        add_cand(t, ip, (uint16_t)(p[i + 4] << 8 | p[i + 5]));
    }
}

/* ------------------------------------------------------------ files */

static int file_fd(struct torrent *t, int fi)
{
    for (int k = 0; k < 4; k++) if (t->fd_file[k] == fi && t->fd_fd[k] >= 0) return t->fd_fd[k];
    int k = t->fd_next++ & 3;
    if (t->fd_fd[k] >= 0) close(t->fd_fd[k]);
    t->fd_fd[k] = -1;
    const char *path = t->files[fi].path;
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; dl_mkdirs(dir); }
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) return -1;
    t->fd_file[k] = fi;
    t->fd_fd[k] = fd;
    return fd;
}

static void close_files(struct torrent *t)
{
    for (int k = 0; k < 4; k++) { if (t->fd_fd[k] >= 0) close(t->fd_fd[k]); t->fd_fd[k] = -1; t->fd_file[k] = -1; }
}

/* read or write bytes of the whole torrent at a global offset */
static int io(struct torrent *t, bool wr, uint8_t *b, size_t n, int64_t off)
{
    for (int i = 0; i < t->nfiles && n; i++) {
        struct tfile *f = &t->files[i];
        if (off >= f->off + f->len || off + (int64_t)n <= f->off) continue;
        int64_t s = off > f->off ? off : f->off;
        int64_t e = off + (int64_t)n < f->off + f->len ? off + (int64_t)n : f->off + f->len;
        if (e <= s) continue;
        int fd = file_fd(t, i);
        if (fd < 0) return -1;
        int r = wr ? dl_pwrite(fd, b + (s - off), (size_t)(e - s), s - f->off)
                   : dl_pread(fd, b + (s - off), (size_t)(e - s), s - f->off);
        if (r < 0) return -1;
    }
    return 0;
}

static bool check_piece(struct torrent *t, uint32_t i)
{
    uint32_t len = piece_size(t, i);
    uint8_t *buf = malloc(65536);
    if (!buf) return false;
    struct dl_sha1_ctx c;
    dl_sha1_start(&c);
    int64_t off = (int64_t)i * t->plen;
    bool ok = true;
    for (uint32_t done = 0; done < len; ) {
        uint32_t k = len - done > 65536 ? 65536 : len - done;
        if (io(t, false, buf, k, off + done) < 0) { ok = false; break; }
        dl_sha1_update(&c, buf, k);
        done += k;
    }
    uint8_t h[20];
    dl_sha1_finish(&c, h);
    free(buf);
    return ok && !memcmp(h, t->hashes + 20 * (size_t)i, 20);
}

/* ------------------------------------------------------------ saving */

static void save_state(struct torrent *t)
{
    if (!t->has_meta) return;
    struct dlbuf b = { 0 };
    dlb_add(&b, t->have, (t->np + 7) / 8);
    dlb_str(&b, "\n");
    for (int i = 0; i < t->nfiles; i++) dlb_str(&b, t->files[i].wanted ? "1" : "0");
    char p[300];
    state_path(t, "bf", p, sizeof(p));
    dl_write_file(p, b.p, b.len);
    dlb_free(&b);
    t->dirty = false;
}

static void save_trackers(struct torrent *t)
{
    struct dlbuf b = { 0 };
    for (int i = 0; i < t->ntr; i++) { dlb_str(&b, t->tr[i].url); dlb_str(&b, "\n"); }
    char p[300];
    state_path(t, "trk", p, sizeof(p));
    dl_write_file(p, b.p ? b.p : (uint8_t *)"", b.len);
    dlb_free(&b);
}

static void add_tracker(struct torrent *t, const char *url, size_t n)
{
    if (t->ntr >= MAX_TRACKERS || n == 0 || n >= sizeof(t->tr[0].url)) return;
    if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8) && strncasecmp(url, "udp://", 6)) return;
    for (int i = 0; i < t->ntr; i++) if (strlen(t->tr[i].url) == n && !strncmp(t->tr[i].url, url, n)) return;
    struct tracker *tr = &t->tr[t->ntr++];
    memset(tr, 0, sizeof(*tr));
    memcpy(tr->url, url, n);
    tr->url[n] = 0;
    tr->interval = 1800;
    snprintf(tr->status, sizeof(tr->status), "waiting");
}

/* ------------------------------------------------------------ the info dictionary */

static void clean_component(char *s)
{
    dl_sanitize_name(s);
    if (!strcmp(s, "..") || !strcmp(s, ".")) strcpy(s, "_");
}

/* sets up files, pieces and the bitfields from t->meta (the raw info dictionary) */
static int load_info(struct torrent *t, char *err, size_t errlen)
{
    t->info = be_parse(t->meta, t->meta_len, NULL);
    if (!t->info || t->info->t != BE_DICT) { snprintf(err, errlen, "the torrent's information is damaged"); return -1; }
    size_t nl, pl;
    const char *name = be_str(t->info, "name.utf-8", &nl);
    if (!name) name = be_str(t->info, "name", &nl);
    const char *pieces = be_str(t->info, "pieces", &pl);
    int64_t plen = be_int(t->info, "piece length", 0);
    if (!name || !pieces || pl % 20 || plen <= 0 || plen > (64 << 20)) { snprintf(err, errlen, "not a valid torrent"); return -1; }
    snprintf(t->name, sizeof(t->name), "%.*s", (int)(nl < 199 ? nl : 199), name);
    clean_component(t->name);
    t->plen = (uint32_t)plen;
    t->np = (uint32_t)(pl / 20);
    t->hashes = (const uint8_t *)pieces;
    struct be *files = be_get(t->info, "files");
    struct dl_job *j = t->job;
    snprintf(t->root, sizeof(t->root), "%s/%s", j->dir, t->name);
    if (files && files->t == BE_LIST) {
        t->nfiles = (int)files->n;
        t->files = calloc((size_t)t->nfiles, sizeof(struct tfile));
        if (!t->files) { snprintf(err, errlen, "out of memory"); return -1; }
        int64_t off = 0;
        for (size_t i = 0; i < files->n; i++) {
            struct be *f = &files->kids[i];
            int64_t len = be_int(f, "length", -1);
            struct be *path = be_get(f, "path.utf-8");
            if (!path) path = be_get(f, "path");
            if (len < 0 || !path || path->t != BE_LIST) { snprintf(err, errlen, "not a valid torrent (files)"); return -1; }
            struct tfile *tf = &t->files[i];
            snprintf(tf->path, sizeof(tf->path), "%s", t->root);
            tf->rel[0] = 0;
            for (size_t k = 0; k < path->n; k++) {
                if (path->kids[k].t != BE_STR) continue;
                char comp[200];
                snprintf(comp, sizeof(comp), "%.*s", (int)(path->kids[k].slen < 199 ? path->kids[k].slen : 199), path->kids[k].s);
                clean_component(comp);
                strncat(tf->path, "/", sizeof(tf->path) - strlen(tf->path) - 1);
                strncat(tf->path, comp, sizeof(tf->path) - strlen(tf->path) - 1);
                if (tf->rel[0]) strncat(tf->rel, "/", sizeof(tf->rel) - strlen(tf->rel) - 1);
                strncat(tf->rel, comp, sizeof(tf->rel) - strlen(tf->rel) - 1);
            }
            tf->len = len;
            tf->off = off;
            tf->wanted = true;
            off += len;
            if (len > 0x7fffffffLL) { snprintf(err, errlen, "a file is over 2 GB, which this Kobo cannot store"); return -1; }
        }
        t->total = off;
    } else {
        int64_t len = be_int(t->info, "length", -1);
        if (len < 0) { snprintf(err, errlen, "not a valid torrent (length)"); return -1; }
        if (len > 0x7fffffffLL) { snprintf(err, errlen, "the file is over 2 GB, which this Kobo cannot store"); return -1; }
        t->nfiles = 1;
        t->files = calloc(1, sizeof(struct tfile));
        if (!t->files) return -1;
        snprintf(t->files[0].path, sizeof(t->files[0].path), "%s", t->root);
        snprintf(t->files[0].rel, sizeof(t->files[0].rel), "%s", t->name);
        t->files[0].len = len;
        t->files[0].wanted = true;
        t->total = len;
    }
    if ((int64_t)t->plen * (t->np - 1) >= t->total || (int64_t)t->plen * t->np < t->total) {
        snprintf(err, errlen, "not a valid torrent (pieces)");
        return -1;
    }
    size_t bfl = (t->np + 7) / 8;
    t->have = calloc(1, bfl);
    t->want = calloc(1, bfl);
    t->avail = calloc(t->np, sizeof(uint16_t));
    if (!t->have || !t->want || !t->avail) { snprintf(err, errlen, "out of memory"); return -1; }
    t->has_meta = true;
    t->private_ = be_int(t->info, "private", 0) == 1;      /* BEP 27: trackers only, no DHT or PEX */
    return 0;
}

static void update_wanted(struct torrent *t)
{
    memset(t->want, 0, (t->np + 7) / 8);
    t->want_bytes = t->have_bytes = 0;
    for (int i = 0; i < t->nfiles; i++) {
        struct tfile *f = &t->files[i];
        if (!f->wanted || f->len == 0) continue;
        uint32_t a = (uint32_t)(f->off / t->plen), b = (uint32_t)((f->off + f->len - 1) / t->plen);
        for (uint32_t p = a; p <= b && p < t->np; p++) setbit(t->want, p);
    }
    for (uint32_t p = 0; p < t->np; p++) {
        if (!bit(t->want, p)) continue;
        t->want_bytes += piece_size(t, p);
        if (bit(t->have, p)) t->have_bytes += piece_size(t, p);
    }
    struct dl_job *j = t->job;
    j->size = t->want_bytes;
    j->done = t->have_bytes;
}

static void load_saved_bits(struct torrent *t)
{
    char p[300];
    state_path(t, "bf", p, sizeof(p));
    size_t n;
    char *d = dl_read_file(p, &n, 16 << 20);
    if (!d) { update_wanted(t); return; }
    size_t bfl = (t->np + 7) / 8;
    if (n >= bfl) {
        memcpy(t->have, d, bfl);
        t->nhave = 0;
        for (uint32_t i = 0; i < t->np; i++) if (bit(t->have, i)) t->nhave++;
        if (n > bfl + 1 && d[bfl] == '\n')
            for (int i = 0; i < t->nfiles && bfl + 1 + (size_t)i < n; i++) t->files[i].wanted = d[bfl + 1 + i] == '1';
    }
    free(d);
    update_wanted(t);
}

/* after the metadata arrived (magnet) or at start */
static int meta_ready(struct torrent *t, char *err, size_t errlen)
{
    if (load_info(t, err, errlen) < 0) return -1;
    struct dl_job *j = t->job;
    snprintf(j->name, sizeof(j->name), "%s", t->name);
    snprintf(j->path, sizeof(j->path), "%s", t->nfiles == 1 && !be_get(t->info, "files") ? t->files[0].path : t->root);
    char p[300];
    state_path(t, "info", p, sizeof(p));
    if (!dl_exists(p)) dl_write_file(p, t->meta, t->meta_len);
    load_saved_bits(t);
    j->state = DS_DOWNLOADING;
    dl_jobs_save();
    dl_log("%s: %lu pieces of %lu KB, %d files, %lld bytes", t->name, (unsigned long)t->np, (unsigned long)(t->plen / 1024), t->nfiles, (long long)t->total);
    return 0;
}

/* ------------------------------------------------------------ creating torrents */

static struct torrent *new_torrent(struct dl_job *j, const uint8_t hash[20])
{
    for (struct torrent *x = torrents; x; x = x->next)
        if (!memcmp(x->hash, hash, 20) && !x->job->removed) return NULL;
    struct torrent *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->job = j;
    memcpy(t->hash, hash, 20);
    tohex(hash, t->hex);
    memcpy(t->peer_id, "-GX0060-", 8);
    dl_random(t->peer_id + 8, 12);
    for (int k = 0; k < 4; k++) { t->fd_fd[k] = -1; t->fd_file[k] = -1; }
    j->t = t;
    memcpy(j->hash, hash, 20);
    j->have_hash = true;
    t->next = torrents;
    torrents = t;
    return t;
}

static void trackers_from(struct torrent *t, const struct be *root)
{
    struct be *al = be_get(root, "announce-list");
    if (al && al->t == BE_LIST)
        for (size_t i = 0; i < al->n; i++) {
            struct be *tier = &al->kids[i];
            if (tier->t == BE_LIST)
                for (size_t k = 0; k < tier->n; k++)
                    if (tier->kids[k].t == BE_STR) add_tracker(t, (const char *)tier->kids[k].s, tier->kids[k].slen);
        }
    size_t n;
    const char *a = be_str(root, "announce", &n);
    if (a) add_tracker(t, a, n);
}

static void make_magnet(struct torrent *t, char *out, size_t n)
{
    snprintf(out, n, "magnet:?xt=urn:btih:%s", t->hex);
    if (t->name[0]) {
        strncat(out, "&dn=", n - strlen(out) - 1);
        for (const char *p = t->name; *p && strlen(out) + 4 < n; p++) {
            char e[4];
            if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.~", *p)) { e[0] = *p; e[1] = 0; }
            else snprintf(e, sizeof(e), "%%%02X", (unsigned char)*p);
            strncat(out, e, n - strlen(out) - 1);
        }
    }
    for (int i = 0; i < t->ntr && i < 6; i++) {
        if (strlen(out) + strlen(t->tr[i].url) * 3 + 6 >= n) break;
        strncat(out, "&tr=", n - strlen(out) - 1);
        for (const char *p = t->tr[i].url; *p; p++) {
            char e[4];
            if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.~", *p)) { e[0] = *p; e[1] = 0; }
            else snprintf(e, sizeof(e), "%%%02X", (unsigned char)*p);
            strncat(out, e, n - strlen(out) - 1);
        }
    }
}

int dl_bt_add_torrent(struct dl_job *j, const uint8_t *data, size_t len, char *err, size_t errlen)
{
    struct be *root = be_parse(data, len, NULL);
    struct be *info = root ? be_get(root, "info") : NULL;
    if (!info || info->t != BE_DICT) { be_free(root); snprintf(err, errlen, "this is not a torrent file"); return -1; }
    uint8_t h[20];
    dl_sha1(info->raw, info->rawlen, h);
    struct torrent *t = new_torrent(j, h);
    if (!t) { be_free(root); snprintf(err, errlen, "this torrent is already in the list"); return -1; }
    t->meta = malloc(info->rawlen);
    if (!t->meta) { be_free(root); snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(t->meta, info->raw, info->rawlen);
    t->meta_len = info->rawlen;
    trackers_from(t, root);
    be_free(root);
    if (meta_ready(t, err, errlen) < 0) return -1;
    save_trackers(t);
    make_magnet(t, j->url, sizeof(j->url));
    dl_jobs_save();
    return 0;
}

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

static void url_unescape(const char *s, size_t n, char *out, size_t on)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < on; i++) {
        if (s[i] == '%' && i + 2 < n && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
            out[k++] = (char)(hexval(s[i + 1]) * 16 + hexval(s[i + 2]));
            i += 2;
        } else out[k++] = s[i] == '+' ? ' ' : s[i];
    }
    out[k] = 0;
}

static int base32_decode(const char *s, uint8_t *out)
{
    uint32_t buf = 0;
    int bits = 0, k = 0;
    for (int i = 0; i < 32; i++) {
        int c = s[i] | 32, v;
        if (c >= 'a' && c <= 'z') v = c - 'a';
        else if (s[i] >= '2' && s[i] <= '7') v = s[i] - '2' + 26;
        else return -1;
        buf = buf << 5 | (uint32_t)v;
        bits += 5;
        if (bits >= 8) { out[k++] = (uint8_t)(buf >> (bits - 8)); bits -= 8; }
    }
    return k == 20 ? 0 : -1;
}

int dl_bt_add_magnet(struct dl_job *j, const char *uri, char *err, size_t errlen)
{
    if (strncasecmp(uri, "magnet:?", 8)) { snprintf(err, errlen, "not a magnet link"); return -1; }
    uint8_t h[20];
    bool got = false;
    char name[200] = "";
    const char *p = uri + 8;
    const char *trs[MAX_TRACKERS];
    size_t trl[MAX_TRACKERS];
    int ntr = 0;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t n = amp ? (size_t)(amp - p) : strlen(p);
        if (n > 12 && !strncasecmp(p, "xt=urn:btih:", 12)) {
            const char *v = p + 12;
            size_t vl = n - 12;
            if (vl == 40) {
                got = true;
                for (int i = 0; i < 20; i++) {
                    int a = hexval(v[2 * i]), b = hexval(v[2 * i + 1]);
                    if (a < 0 || b < 0) { got = false; break; }
                    h[i] = (uint8_t)(a * 16 + b);
                }
            } else if (vl == 32) got = base32_decode(v, h) == 0;
        } else if (n > 3 && !strncasecmp(p, "dn=", 3)) {
            url_unescape(p + 3, n - 3, name, sizeof(name));
        } else if (n > 3 && !strncasecmp(p, "tr=", 3) && ntr < MAX_TRACKERS) {
            trs[ntr] = p + 3; trl[ntr] = n - 3; ntr++;
        }
        p += n;
        if (*p == '&') p++;
    }
    if (!got) { snprintf(err, errlen, "the magnet link has no BitTorrent hash (btih)"); return -1; }
    struct torrent *t = new_torrent(j, h);
    if (!t) { snprintf(err, errlen, "this torrent is already in the list"); return -1; }
    for (int i = 0; i < ntr; i++) {
        char u[300];
        url_unescape(trs[i], trl[i], u, sizeof(u));
        add_tracker(t, u, strlen(u));
    }
    if (name[0]) { snprintf(t->name, sizeof(t->name), "%s", name); clean_component(t->name); }
    snprintf(j->name, sizeof(j->name), "%s", name[0] ? t->name : t->hex);
    snprintf(j->url, sizeof(j->url), "%s", uri);
    /* already known (added before, removed without deleting)? */
    char ip[300];
    state_path(t, "info", ip, sizeof(ip));
    size_t ml;
    uint8_t *m = (uint8_t *)dl_read_file(ip, &ml, META_MAX);
    if (m) {
        uint8_t hh[20];
        dl_sha1(m, ml, hh);
        if (!memcmp(hh, h, 20)) {
            t->meta = m;
            t->meta_len = ml;
            if (meta_ready(t, err, errlen) < 0) return -1;
        } else free(m);
    }
    if (!t->has_meta) j->state = DS_METADATA;
    save_trackers(t);
    dl_jobs_save();
    return 0;
}

int dl_bt_resume_saved(struct dl_job *j)
{
    if (!j->have_hash) return -1;
    struct torrent *t = new_torrent(j, j->hash);
    if (!t) return -1;
    char p[300], err[160];
    state_path(t, "trk", p, sizeof(p));
    char *trk = dl_read_file(p, NULL, 65536);
    if (trk) {
        for (char *line = strtok(trk, "\n"); line; line = strtok(NULL, "\n")) add_tracker(t, line, strlen(line));
        free(trk);
    }
    state_path(t, "info", p, sizeof(p));
    size_t ml;
    uint8_t *m = (uint8_t *)dl_read_file(p, &ml, META_MAX);
    if (m) {
        t->meta = m;
        t->meta_len = ml;
        if (meta_ready(t, err, sizeof(err)) < 0) { dl_job_failed(j, err); return -1; }
    } else {
        if (j->name[0]) snprintf(t->name, sizeof(t->name), "%s", j->name);
        j->state = DS_METADATA;
    }
    if (j->paused) j->state = DS_PAUSED;
    if (t->has_meta && t->want_bytes > 0 && t->have_bytes >= t->want_bytes && j->state != DS_DONE) {
        j->state = DS_DONE;
        t->finished_once = true;
    }
    return 0;
}

/* ------------------------------------------------------------ peers: sending */

static void out_add(struct peer *p, const void *d, size_t n)
{
    if (p->outlen + n > p->outcap) {
        size_t nc = p->outcap ? p->outcap * 2 : 1024;
        while (nc < p->outlen + n) nc *= 2;
        if (nc > (1u << 20)) { p->dead = true; return; }
        uint8_t *np = realloc(p->out, nc);
        if (!np) { p->dead = true; return; }
        p->out = np;
        p->outcap = nc;
    }
    memcpy(p->out + p->outlen, d, n);
    p->outlen += n;
}

static void send_msg(struct peer *p, uint8_t id, const void *payload, size_t n)
{
    uint8_t h[5];
    put32(h, (uint32_t)n + 1);
    h[4] = id;
    out_add(p, h, 5);
    if (n) out_add(p, payload, n);
}

static void send_ext(struct peer *p, uint8_t ext_id, const void *d, size_t n)
{
    uint8_t h[6];
    put32(h, (uint32_t)n + 2);
    h[4] = 20;
    h[5] = ext_id;
    out_add(p, h, 6);
    out_add(p, d, n);
}

static void send_handshake(struct torrent *t, struct peer *p)
{
    uint8_t hs[68];
    hs[0] = 19;
    memcpy(hs + 1, "BitTorrent protocol", 19);
    memset(hs + 20, 0, 8);
    hs[25] = 0x10;                         /* extension protocol (BEP 10) */
    memcpy(hs + 28, t->hash, 20);
    memcpy(hs + 48, t->peer_id, 20);
    out_add(p, hs, 68);
}

static void send_ext_handshake(struct torrent *t, struct peer *p)
{
    struct dlbuf b = { 0 };
    dlb_str(&b, "d1:md11:ut_metadatai1e");
    if (dl_cfg.pex) dlb_str(&b, "6:ut_pexi2e");
    dlb_str(&b, "e");
    dlb_fmt(&b, "4:reqqi%de1:v12:GlyphexOS 06e", MAX_REQ);
    (void)t;
    send_ext(p, 0, b.p, b.len);
    dlb_free(&b);
}

/* ------------------------------------------------------------ requests */

static struct pdl *find_act(struct torrent *t, uint32_t idx)
{
    for (int i = 0; i < t->nact; i++) if (t->act[i].index == idx) return &t->act[i];
    return NULL;
}

static void release_requests(struct torrent *t, struct peer *p)
{
    for (int i = 0; i < p->nrq; i++) {
        struct pdl *a = find_act(t, p->rq[i].piece);
        if (!a) continue;
        uint32_t b = p->rq[i].begin / BLOCK;
        if (b < a->nblocks && a->st[b] == 1) {
            /* still requested by someone else (end game)? */
            bool other = false;
            for (struct peer *q = t->peers; q && !other; q = q->next)
                if (q != p) for (int k = 0; k < q->nrq; k++) if (q->rq[k].piece == p->rq[i].piece && q->rq[k].begin == p->rq[i].begin) { other = true; break; }
            if (!other) a->st[b] = 0;
        }
    }
    p->nrq = 0;
}

static int pick_new_piece(struct torrent *t, struct peer *p)
{
    if (t->nact >= MAX_ACTIVE) return -1;
    uint32_t best = UINT32_MAX;
    int best_i = -1;
    uint32_t start = 0;
    dl_random(&start, sizeof(start));
    start = t->np ? start % t->np : 0;
    for (uint32_t k = 0; k < t->np; k++) {
        uint32_t i = (start + k) % t->np;
        if (!bit(t->want, i) || bit(t->have, i) || !bit(p->bf, i)) continue;
        if (find_act(t, i)) continue;
        uint32_t a = t->avail[i];
        if (a < best) { best = a; best_i = (int)i; if (a <= 1) break; }
    }
    if (best_i < 0) return -1;
    struct pdl *a = &t->act[t->nact];
    a->index = (uint32_t)best_i;
    a->nblocks = (uint16_t)((piece_size(t, (uint32_t)best_i) + BLOCK - 1) / BLOCK);
    a->nrecv = 0;
    a->st = calloc(a->nblocks, 1);
    if (!a->st) return -1;
    t->nact++;
    return best_i;
}

static bool requested_by(struct peer *p, uint32_t piece, uint32_t begin)
{
    for (int k = 0; k < p->nrq; k++) if (p->rq[k].piece == piece && p->rq[k].begin == begin) return true;
    return false;
}

static void fill_requests(struct torrent *t, struct peer *p)
{
    if (!t->has_meta || p->choked || p->state != 2 || t->job->paused) return;
    while (p->nrq < MAX_REQ) {
        struct pdl *a = NULL;
        uint32_t b = 0;
        for (int i = 0; i < t->nact && !a; i++) {
            if (!bit(p->bf, t->act[i].index)) continue;
            for (uint32_t k = 0; k < t->act[i].nblocks; k++) if (t->act[i].st[k] == 0) { a = &t->act[i]; b = k; break; }
        }
        if (!a) {
            int n = pick_new_piece(t, p);
            if (n >= 0) { a = find_act(t, (uint32_t)n); b = 0; }
        }
        if (!a && t->endgame) {
            for (int i = 0; i < t->nact && !a; i++) {
                if (!bit(p->bf, t->act[i].index)) continue;
                for (uint32_t k = 0; k < t->act[i].nblocks; k++)
                    if (t->act[i].st[k] == 1 && !requested_by(p, t->act[i].index, k * BLOCK)) { a = &t->act[i]; b = k; break; }
            }
        }
        if (!a) break;
        uint32_t psz = piece_size(t, a->index);
        uint32_t begin = b * BLOCK;
        uint32_t len = psz - begin < BLOCK ? psz - begin : BLOCK;
        a->st[b] = 1;
        p->rq[p->nrq++] = (typeof(p->rq[0])){ a->index, begin, len, dl_now_ms() };
        uint8_t m[12];
        put32(m, a->index); put32(m + 4, begin); put32(m + 8, len);
        send_msg(p, 6, m, 12);
    }
}

static void update_interest(struct torrent *t, struct peer *p)
{
    if (!t->has_meta || p->interested_at) return;
    for (uint32_t i = 0; i < t->np; i++)
        if (bit(p->bf, i) && bit(t->want, i) && !bit(t->have, i)) {
            send_msg(p, 2, NULL, 0);
            p->interested_at = dl_now_ms();
            return;
        }
}

/* ------------------------------------------------------------ completion */

static void torrent_complete(struct torrent *t)
{
    struct dl_job *j = t->job;
    save_state(t);
    close_files(t);
    for (struct peer *p = t->peers; p; p = p->next) p->dead = true;      /* no seeding */
    /* a single book: into the library (we never seed, so it may move) */
    if (!t->finished_once && dl_cfg.books_to_library && t->nfiles == 1 && !be_get(t->info, "files") &&
        dl_is_book(t->files[0].path) && !strcmp(j->dir, dl_cfg.dir)) {
        char dst[512];
        snprintf(dst, sizeof(dst), "%s/%s", DL_BOOKS_DIR, t->name);
        dl_mkdirs(DL_BOOKS_DIR);
        dl_unique_path(dst, sizeof(dst));
        if (rename(t->files[0].path, dst) == 0) {
            snprintf(t->files[0].path, sizeof(t->files[0].path), "%s", dst);
            snprintf(j->path, sizeof(j->path), "%s", dst);
            j->to_books = true;
        }
    }
    if (!t->finished_once) {
        t->finished_once = true;
        dl_job_finished(j);
    } else j->state = DS_DONE;
}

static void piece_written(struct torrent *t, struct pdl *a)
{
    uint32_t i = a->index;
    if (check_piece(t, i)) {
        setbit(t->have, i);
        t->nhave++;
        if (bit(t->want, i)) t->have_bytes += piece_size(t, i);
        t->job->done = t->have_bytes;
        t->dirty = true;
        free(a->st);
        *a = t->act[--t->nact];
        if (t->have_bytes >= t->want_bytes) torrent_complete(t);
    } else {
        dl_log("%s: piece %lu failed its check", t->name, (unsigned long)i);
        memset(a->st, 0, a->nblocks);
        a->nrecv = 0;
    }
}

/* ------------------------------------------------------------ metadata (magnet) */

static void meta_request(struct torrent *t, struct peer *p)
{
    if (t->has_meta || !p->ut_meta || p->meta_size <= 0 || p->meta_req >= 0) return;
    if (!t->meta) {
        if (p->meta_size > META_MAX) return;
        t->meta_len = (size_t)p->meta_size;
        t->meta = malloc(t->meta_len);
        t->meta_pieces = (int)((t->meta_len + BLOCK - 1) / BLOCK);
        t->meta_got = calloc((size_t)t->meta_pieces, 1);
        if (!t->meta || !t->meta_got) { free(t->meta); free(t->meta_got); t->meta = NULL; t->meta_got = NULL; return; }
    }
    if ((size_t)p->meta_size != t->meta_len) return;
    /* a piece nobody is fetching right now */
    for (int i = 0; i < t->meta_pieces; i++) {
        if (t->meta_got[i]) continue;
        bool busy = false;
        for (struct peer *q = t->peers; q; q = q->next) if (q->meta_req == i) busy = true;
        if (busy) continue;
        struct dlbuf b = { 0 };
        dlb_fmt(&b, "d8:msg_typei0e5:piecei%dee", i);
        send_ext(p, p->ut_meta, b.p, b.len);
        dlb_free(&b);
        p->meta_req = i;
        p->meta_req_t = dl_now_ms();
        return;
    }
}

static void meta_data(struct torrent *t, struct peer *p, const uint8_t *d, size_t n)
{
    size_t used;
    struct be *h = be_parse(d, n, &used);
    if (!h) return;
    int64_t type = be_int(h, "msg_type", -1), piece = be_int(h, "piece", -1);
    be_free(h);
    if (type == 0) {                          /* they ask us: we do not share */
        struct dlbuf b = { 0 };
        dlb_fmt(&b, "d8:msg_typei2e5:piecei%lldee", (long long)piece);
        if (p->ut_meta) send_ext(p, p->ut_meta, b.p, b.len);
        dlb_free(&b);
        return;
    }
    if (type == 2) { if (p->meta_req == piece) p->meta_req = -1; p->ut_meta = 0; return; }
    if (type != 1 || t->has_meta || !t->meta || piece < 0 || piece >= t->meta_pieces) return;
    size_t len = n - used;
    size_t want = (size_t)piece == (size_t)t->meta_pieces - 1 ? t->meta_len - (size_t)piece * BLOCK : BLOCK;
    if (len != want) return;
    memcpy(t->meta + (size_t)piece * BLOCK, d + used, len);
    t->meta_got[piece] = 1;
    if (p->meta_req == piece) p->meta_req = -1;
    for (int i = 0; i < t->meta_pieces; i++) if (!t->meta_got[i]) { meta_request(t, p); return; }
    uint8_t hh[20];
    dl_sha1(t->meta, t->meta_len, hh);
    if (memcmp(hh, t->hash, 20)) {
        dl_log("%s: the metadata did not match its hash; asking again", t->hex);
        memset(t->meta_got, 0, (size_t)t->meta_pieces);
        return;
    }
    char err[160];
    if (meta_ready(t, err, sizeof(err)) < 0) { dl_job_failed(t->job, err); t->job->paused = true; return; }
    free(t->meta_got);
    t->meta_got = NULL;
    make_magnet(t, t->job->url, sizeof(t->job->url));
    dl_jobs_save();
    /* everyone we know: their bitfields count now */
    size_t bfl = (t->np + 7) / 8;
    for (struct peer *q = t->peers; q; q = q->next) {
        /* bitfields that arrived before the metadata were kept as they came */
        if (q->bf && q->bflen != bfl) { free(q->bf); q->bf = NULL; q->bflen = 0; }
        if (!q->bf && q->seed) {
            q->bf = calloc(1, bfl);
            if (q->bf) { q->bflen = bfl; for (uint32_t i = 0; i < t->np; i++) setbit(q->bf, i); }
        }
        q->nhave = 0;
        if (q->bf) for (uint32_t i = 0; i < t->np; i++) if (bit(q->bf, i)) { t->avail[i]++; q->nhave++; }
        update_interest(t, q);
    }
}

/* ------------------------------------------------------------ peers: receiving */

static void client_name(struct peer *p, const uint8_t *id)
{
    if (id[0] == '-' && id[7] == '-') {
        static const struct { const char *c, *n; } m[] = { { "qB", "qBittorrent" }, { "TR", "Transmission" }, { "UT", "µTorrent" },
            { "LT", "libtorrent" }, { "lt", "rTorrent" }, { "DE", "Deluge" }, { "BT", "BitTorrent" }, { "AZ", "Vuze" },
            { "BC", "BitComet" }, { "XL", "Xunlei" }, { "TB", "Torch" }, { "FD", "Free Download Manager" },
            { "GX", "GlyphexOS" }, { "WW", "WebTorrent" }, { "BI", "BiglyBT" }, { "TX", "Tixati" }, { NULL, NULL } };
        for (int i = 0; m[i].c; i++)
            if (id[1] == m[i].c[0] && id[2] == m[i].c[1]) {
                snprintf(p->client, sizeof(p->client), "%s %c.%c.%c", m[i].n, id[3], id[4], id[5]);
                return;
            }
        snprintf(p->client, sizeof(p->client), "%c%c %c.%c.%c", id[1], id[2], id[3], id[4], id[5]);
    } else snprintf(p->client, sizeof(p->client), "unknown");
}

static void got_bitfield(struct torrent *t, struct peer *p, const uint8_t *d, size_t n, bool all)
{
    size_t bfl = t->has_meta ? (t->np + 7) / 8 : n;
    if (t->has_meta && !all && n != bfl) { p->dead = true; return; }
    free(p->bf);
    p->bf = calloc(1, bfl ? bfl : 1);
    if (!p->bf) { p->dead = true; return; }
    p->bflen = bfl;
    if (all) {
        if (!t->has_meta) { free(p->bf); p->bf = NULL; p->seed = true; return; }
        for (uint32_t i = 0; i < t->np; i++) setbit(p->bf, i);
    } else memcpy(p->bf, d, bfl);
    p->nhave = 0;
    if (t->has_meta) {
        for (uint32_t i = 0; i < t->np; i++) if (bit(p->bf, i)) { p->nhave++; t->avail[i]++; }
        p->seed = p->nhave == t->np;
    }
    update_interest(t, p);
}

static void handle_msg(struct torrent *t, struct peer *p, const uint8_t *m, uint32_t len)
{
    if (len == 0) return;                     /* keep-alive */
    uint8_t id = m[0];
    const uint8_t *d = m + 1;
    uint32_t n = len - 1;
    switch (id) {
    case 0:                                   /* choke */
        p->choked = true;
        release_requests(t, p);
        break;
    case 1:                                   /* unchoke */
        p->choked = false;
        p->unchoked_at = dl_now_ms();
        fill_requests(t, p);
        break;
    case 2: case 3: break;                    /* (not) interested: we never unchoke anyone */
    case 4:                                   /* have */
        if (n >= 4 && t->has_meta) {
            uint32_t i = be32(d);
            if (i < t->np && !bit(p->bf, i)) {
                if (!p->bf) { p->bf = calloc(1, (t->np + 7) / 8); if (!p->bf) { p->dead = true; break; } p->bflen = (t->np + 7) / 8; }
                setbit(p->bf, i);
                p->nhave++;
                t->avail[i]++;
                p->seed = p->nhave == t->np;
                update_interest(t, p);
                fill_requests(t, p);
            }
        }
        break;
    case 5: got_bitfield(t, p, d, n, false); fill_requests(t, p); break;
    case 14: got_bitfield(t, p, d, 0, true); fill_requests(t, p); break;          /* have all */
    case 15: break;                                                               /* have none */
    case 6: case 8: case 17: break;           /* requests / cancels / allowed fast: we do not upload */
    case 16:                                  /* reject */
        if (n >= 12) {
            uint32_t pi = be32(d), b = be32(d + 4);
            for (int i = 0; i < p->nrq; i++)
                if (p->rq[i].piece == pi && p->rq[i].begin == b) {
                    struct pdl *a = find_act(t, pi);
                    if (a && b / BLOCK < a->nblocks && a->st[b / BLOCK] == 1) a->st[b / BLOCK] = 0;
                    p->rq[i] = p->rq[--p->nrq];
                    break;
                }
        }
        break;
    case 7: {                                 /* piece */
        if (n < 8 || !t->has_meta) break;
        uint32_t pi = be32(d), begin = be32(d + 4), blen = n - 8;
        bool asked = false;
        for (int i = 0; i < p->nrq; i++)
            if (p->rq[i].piece == pi && p->rq[i].begin == begin) { p->rq[i] = p->rq[--p->nrq]; asked = true; break; }
        if (!asked) break;
        struct pdl *a = find_act(t, pi);
        if (!a || begin % BLOCK || begin / BLOCK >= a->nblocks || a->st[begin / BLOCK] == 2) { fill_requests(t, p); break; }
        uint32_t want = piece_size(t, pi) - begin < BLOCK ? piece_size(t, pi) - begin : BLOCK;
        if (blen != want) { p->dead = true; break; }
        if (io(t, true, (uint8_t *)d + 8, blen, (int64_t)pi * t->plen + begin) < 0) {
            dl_job_failed(t->job, "cannot write to the card (full?)");
            t->job->paused = true;
            break;
        }
        a->st[begin / BLOCK] = 2;
        a->nrecv++;
        p->got += blen;
        p->rate_bytes += blen;
        t->rate_bytes += blen;
        /* end game: tell the others we have it */
        if (t->endgame)
            for (struct peer *q = t->peers; q; q = q->next) {
                if (q == p) continue;
                for (int k = 0; k < q->nrq; k++)
                    if (q->rq[k].piece == pi && q->rq[k].begin == begin) {
                        uint8_t c[12];
                        put32(c, pi); put32(c + 4, begin); put32(c + 8, q->rq[k].len);
                        send_msg(q, 8, c, 12);
                        q->rq[k] = q->rq[--q->nrq];
                        break;
                    }
            }
        if (a->nrecv == a->nblocks) piece_written(t, a);
        if (t->job->state == DS_DONE) break;
        fill_requests(t, p);
        break;
    }
    case 9: {                                 /* port: a DHT node */
        if (n >= 2 && dl_cfg.dht) dl_dht_bootstrap_resolved(p->ip, (uint16_t)(d[0] << 8 | d[1]));
        break;
    }
    case 20: {                                /* extended */
        if (n < 1) break;
        uint8_t eid = d[0];
        if (eid == 0) {
            struct be *h = be_parse(d + 1, n - 1, NULL);
            if (!h) break;
            struct be *mm = be_get(h, "m");
            p->ut_meta = (uint8_t)be_int(mm, "ut_metadata", 0);
            p->ut_pex = (uint8_t)be_int(mm, "ut_pex", 0);
            p->meta_size = be_int(h, "metadata_size", 0);
            size_t vl;
            const char *v = be_str(h, "v", &vl);
            if (v && vl) snprintf(p->client, sizeof(p->client), "%.*s", (int)(vl < 47 ? vl : 47), v);
            be_free(h);
            meta_request(t, p);
        } else if (eid == 1) {
            meta_data(t, p, d + 1, n - 1);
        } else if (eid == 2 && dl_cfg.pex && !t->private_) {
            struct be *h = be_parse(d + 1, n - 1, NULL);
            size_t al;
            const char *added = h ? be_str(h, "added", &al) : NULL;
            if (added) add_compact(t, (const uint8_t *)added, al);
            be_free(h);
        }
        break;
    }
    default: break;
    }
}

static void peer_input(struct torrent *t, struct peer *p)
{
    for (;;) {
        if (p->state == 1) {
            if (p->inlen < 68) return;
            if (p->in[0] != 19 || memcmp(p->in + 1, "BitTorrent protocol", 19) || memcmp(p->in + 28, t->hash, 20)) {
                p->dead = true;
                return;
            }
            p->ext = (p->in[25] & 0x10) != 0;
            client_name(p, p->in + 48);
            if (!memcmp(p->in + 48, t->peer_id, 20)) { p->dead = true; return; }      /* ourselves */
            memmove(p->in, p->in + 68, p->inlen - 68);
            p->inlen -= 68;
            p->state = 2;
            if (p->ext) send_ext_handshake(t, p);
            continue;
        }
        if (p->inlen < 4) return;
        uint32_t len = be32(p->in);
        if (len > BLOCK + 64 + (t->has_meta ? (t->np + 7) / 8 : 0) && len > (1u << 18)) { p->dead = true; return; }
        if (p->inlen < 4 + (size_t)len) return;
        handle_msg(t, p, p->in + 4, len);
        if (p->dead) return;
        memmove(p->in, p->in + 4 + len, p->inlen - 4 - len);
        p->inlen -= 4 + len;
    }
}

/* ------------------------------------------------------------ connections */

static void drop_peer(struct torrent *t, struct peer *p, bool failed)
{
    release_requests(t, p);
    if (t->has_meta && p->bf) for (uint32_t i = 0; i < t->np; i++) if (bit(p->bf, i) && t->avail[i]) t->avail[i]--;
    for (int i = 0; i < t->ncands; i++)
        if (t->cands[i].ip == p->ip && t->cands[i].port == p->port) {
            t->cands[i].busy = false;
            if (failed) t->cands[i].fails++;
            t->cands[i].next_try = dl_now_ms() + (failed ? 60000u * t->cands[i].fails : 30000u);
        }
    if (p->fd >= 0) dl_sock_close(p->fd);
    free(p->bf); free(p->in); free(p->out);
    for (struct peer **pp = &t->peers; *pp; pp = &(*pp)->next) if (*pp == p) { *pp = p->next; break; }
    free(p);
    t->npeers--;
    total_peers--;
}

static void connect_more(struct torrent *t)
{
    uint32_t now = dl_now_ms();
    int limit = dl_cfg.max_peers;
    int running = 0;
    for (struct torrent *x = torrents; x; x = x->next)
        if (!x->job->paused && !x->job->removed && x->job->state != DS_DONE && x->job->state != DS_ERROR) running++;
    if (running > 1) limit = limit / running + 1;
    int tries = 0;
    while (t->npeers < limit && (int)total_peers < dl_cfg.max_peers && tries < 3) {
        int best = -1;
        for (int i = 0; i < t->ncands; i++) {
            struct cand *c = &t->cands[i];
            if (c->busy || c->next_try > now || c->fails > 4) continue;
            if (best < 0 || c->fails < t->cands[best].fails) best = i;
        }
        if (best < 0) return;
        struct cand *c = &t->cands[best];
        tries++;
        c->busy = true;
        int fd = dl_tcp_connect_nb(c->ip, c->port);
        if (fd < 0) { c->busy = false; c->fails++; c->next_try = now + 60000; continue; }
        struct peer *p = calloc(1, sizeof(*p));
        if (!p) { dl_sock_close(fd); c->busy = false; return; }
        p->fd = fd;
        p->ip = c->ip;
        p->port = c->port;
        p->state = 0;
        p->choked = true;
        p->meta_req = -1;
        p->t_conn = p->last_rx = p->rate_t = now;
        snprintf(p->client, sizeof(p->client), "connecting");
        p->next = t->peers;
        t->peers = p;
        t->npeers++;
        total_peers++;
    }
}

static void free_torrent(struct torrent *t)
{
    while (t->peers) drop_peer(t, t->peers, false);
    close_files(t);
    for (int i = 0; i < t->nact; i++) free(t->act[i].st);
    be_free(t->info);
    free(t->meta); free(t->meta_got); free(t->files); free(t->have); free(t->want); free(t->avail);
    for (struct torrent **pp = &torrents; *pp; pp = &(*pp)->next) if (*pp == t) { *pp = t->next; break; }
    free(t);
}

static void remove_files(struct torrent *t)
{
    for (int i = 0; i < t->nfiles; i++) unlink(t->files[i].path);
    /* empty folders inside, then the root */
    if (t->nfiles > 1 || be_get(t->info, "files")) {
        for (int i = 0; i < t->nfiles; i++) {
            char d[512];
            snprintf(d, sizeof(d), "%s", t->files[i].path);
            char *s;
            while ((s = strrchr(d, '/')) && strlen(d) > strlen(t->root)) { *s = 0; rmdir(d); }
        }
        rmdir(t->root);
    }
    char p[300];
    state_path(t, "bf", p, sizeof(p)); unlink(p);
    state_path(t, "info", p, sizeof(p)); unlink(p);
    state_path(t, "trk", p, sizeof(p)); unlink(p);
}

/* ------------------------------------------------------------ the torrent thread */

static void housekeeping(void)
{
    uint32_t now = dl_now_ms();
    bool any_active = false;
    for (struct torrent *t = torrents, *next; t; t = next) {
        next = t->next;
        struct dl_job *j = t->job;
        if (j->removed) {
            if (t->has_meta) save_state(t);
            while (t->peers) drop_peer(t, t->peers, false);
            close_files(t);
            if (j->delete_files) remove_files(t);
            else if (!t->has_meta) { char p[300]; state_path(t, "trk", p, sizeof(p)); unlink(p); }
            free_torrent(t);
            dl_job_free(j);
            continue;
        }
        bool active = !j->paused && j->state != DS_DONE && j->state != DS_ERROR;
        if (!active) {
            if (t->peers) { if (t->dirty) save_state(t); while (t->peers) drop_peer(t, t->peers, false); close_files(t); }
            if (j->paused && j->state != DS_DONE && j->state != DS_ERROR) j->state = DS_PAUSED;
            j->rate = 0;
            continue;
        }
        any_active = true;
        if (j->state == DS_PAUSED || j->state == DS_QUEUED) j->state = t->has_meta ? DS_DOWNLOADING : DS_METADATA;
        /* checking the data on the card, a few pieces at a time */
        if (t->checking) {
            j->state = DS_CHECKING;
            for (int k = 0; k < 4 && t->check_i < t->np; k++, t->check_i++) {
                uint32_t i = t->check_i;
                if (check_piece(t, i)) setbit(t->have, i); else clrbit(t->have, i);
            }
            if (t->check_i >= t->np) {
                t->checking = false;
                t->nhave = 0;
                for (uint32_t i = 0; i < t->np; i++) if (bit(t->have, i)) t->nhave++;
                update_wanted(t);
                save_state(t);
                j->state = DS_DOWNLOADING;
                if (t->have_bytes >= t->want_bytes) { t->finished_once = true; j->state = DS_DONE; j->finished = dl_time(); dl_jobs_save(); }
            }
            continue;
        }
        if (t->has_meta && t->want_bytes > 0 && t->have_bytes >= t->want_bytes) { torrent_complete(t); continue; }
        /* end game when every missing piece is being fetched */
        if (t->has_meta) {
            uint32_t missing = 0;
            for (uint32_t i = 0; i < t->np && missing <= (uint32_t)t->nact; i++)
                if (bit(t->want, i) && !bit(t->have, i)) missing++;
            t->endgame = missing <= (uint32_t)t->nact && t->nact > 0;
        }
        /* timeouts */
        for (struct peer *p = t->peers, *pn; p; p = pn) {
            pn = p->next;
            bool drop = p->dead;
            if (p->state < 2 && now - p->t_conn > 15000) drop = true;
            if (p->state == 2 && now - p->last_rx > 120000) drop = true;
            for (int i = 0; i < p->nrq && !drop; i++) if (now - p->rq[i].t > 60000) { drop = true; p->bad++; }
            if (p->meta_req >= 0 && now - p->meta_req_t > 30000) { p->meta_req = -1; p->ut_meta = 0; }
            /* choked for long while others wait: make room */
            if (!drop && p->state == 2 && p->choked && p->interested_at && now - p->interested_at > 90000 && t->ncands > t->npeers)
                drop = true;
            if (p->bad > 3) drop = true;
            if (drop) drop_peer(t, p, p->state < 2 || p->bad > 3);
        }
        connect_more(t);
        for (struct peer *p = t->peers; p; p = p->next) if (p->state == 2) { meta_request(t, p); fill_requests(t, p); }
        /* speed */
        if (now - t->rate_t >= 1000) {
            uint32_t inst = (uint32_t)((uint64_t)t->rate_bytes * 1000 / (now - t->rate_t ? now - t->rate_t : 1));
            j->rate = j->rate ? (j->rate * 3 + inst) / 4 : inst;
            t->rate_bytes = 0;
            t->rate_t = now;
            for (struct peer *p = t->peers; p; p = p->next) {
                p->rate = (uint32_t)((uint64_t)p->rate_bytes * 1000 / (now - p->rate_t ? now - p->rate_t : 1));
                p->rate_bytes = 0;
                p->rate_t = now;
            }
        }
        if (t->dirty && now - t->last_save > 10000) { save_state(t); t->last_save = now; }
        /* the DHT when there are few peers */
        if (dl_cfg.dht && !t->private_ && (t->last_dht == 0 || now - t->last_dht > (t->npeers < 3 ? 120000u : 900000u))) {
            t->last_dht = now;
            dl_dht_lookup(t->hash);
        }
    }
    static uint32_t last_awake;
    if (any_active && dl_cfg.keep_awake && now - last_awake > 20000) { last_awake = now; dl_keep_awake(); }
}

static void bt_thread(void *arg)
{
    (void)arg;
    uint8_t *buf = malloc(32768);
    uint32_t last_hk = 0;
    for (;;) {
        dl_lock();
        uint32_t now = dl_now_ms();
        if (now - last_hk >= 500) { housekeeping(); last_hk = now; }
        if (dl_cfg.dht) dl_dht_tick();
        fd_set rs, ws;
        FD_ZERO(&rs); FD_ZERO(&ws);
        int maxfd = -1;
        bool throttled = dl_rate_over();
        for (struct torrent *t = torrents; t; t = t->next)
            for (struct peer *p = t->peers; p; p = p->next) {
                if (p->fd < 0) continue;
                if (!throttled) FD_SET(p->fd, &rs);
                if (p->state == 0 || p->outlen) FD_SET(p->fd, &ws);
                if (p->fd > maxfd) maxfd = p->fd;
            }
        int ds = dl_cfg.dht ? dl_dht_socket() : -1;
        if (ds >= 0) { FD_SET(ds, &rs); if (ds > maxfd) maxfd = ds; }
        dl_unlock();
        if (maxfd < 0) { dl_sleep_ms(250); continue; }
        struct timeval tv = { 0, 200000 };
        int r = select(maxfd + 1, &rs, &ws, NULL, &tv);
        if (r <= 0) continue;
        dl_lock();
        if (ds >= 0 && ds == dl_dht_socket() && FD_ISSET(ds, &rs)) dl_dht_input();
        now = dl_now_ms();
        for (struct torrent *t = torrents; t; t = t->next) {
            for (struct peer *p = t->peers; p; p = p->next) {
                if (p->fd < 0 || p->dead) continue;
                if (p->state == 0 && FD_ISSET(p->fd, &ws)) {
                    if (dl_sock_error(p->fd) != 0) { p->dead = true; continue; }
                    p->state = 1;
                    send_handshake(t, p);
                }
                if (FD_ISSET(p->fd, &rs)) {
                    int n = (int)recv(p->fd, buf, 32768, 0);
                    if (n <= 0) {
                        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                        p->dead = true;
                        continue;
                    }
                    p->last_rx = now;
                    dl_rate_account((size_t)n);
                    if (p->inlen + (size_t)n > p->incap) {
                        size_t nc = p->incap ? p->incap * 2 : 32768;
                        while (nc < p->inlen + (size_t)n) nc *= 2;
                        uint8_t *ni = realloc(p->in, nc);
                        if (!ni) { p->dead = true; continue; }
                        p->in = ni;
                        p->incap = nc;
                    }
                    memcpy(p->in + p->inlen, buf, (size_t)n);
                    p->inlen += (size_t)n;
                    peer_input(t, p);
                    if (t->job->state == DS_DONE) break;
                }
                if (p->outlen && FD_ISSET(p->fd, &ws)) {
                    int n = (int)send(p->fd, p->out, p->outlen, 0);
                    if (n > 0) { memmove(p->out, p->out + n, p->outlen - (size_t)n); p->outlen -= (size_t)n; }
                    else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) p->dead = true;
                }
            }
        }
        dl_unlock();
    }
}

/* ------------------------------------------------------------ trackers (their own thread) */

static int udp_announce(const char *url, const uint8_t hash[20], const uint8_t pid[20], int64_t down, int64_t left, int event,
                        uint8_t **peers, size_t *npeers, int *interval, int *seeds, int *leech, char *err, size_t errlen)
{
    char host[256];
    const char *p = url + 6;
    size_t hl = strcspn(p, ":/");
    if (hl == 0 || hl >= sizeof(host)) { snprintf(err, errlen, "bad tracker address"); return -1; }
    memcpy(host, p, hl);
    host[hl] = 0;
    int port = p[hl] == ':' ? atoi(p + hl + 1) : 80;
    uint32_t ip;
    if (dl_resolve(host, &ip) < 0) { snprintf(err, errlen, "cannot find %s", host); return -1; }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { snprintf(err, errlen, "no socket"); return -1; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = ip;
    uint8_t pkt[1500];
    uint8_t conn_id[8];
    uint32_t tid;
    int ok = -1;
    for (int attempt = 0; attempt < 2 && ok < 0; attempt++) {
        dl_random(&tid, 4);
        uint8_t req[16] = { 0x00, 0x00, 0x04, 0x17, 0x27, 0x10, 0x19, 0x80, 0, 0, 0, 0 };
        put32(req + 12, tid);
        sendto(fd, req, 16, 0, (struct sockaddr *)&a, sizeof(a));
        fd_set s; FD_ZERO(&s); FD_SET(fd, &s);
        struct timeval tv = { 5 + attempt * 5, 0 };
        if (select(fd + 1, &s, NULL, NULL, &tv) <= 0) continue;
        int n = (int)recvfrom(fd, pkt, sizeof(pkt), 0, NULL, NULL);
        if (n >= 16 && be32(pkt) == 0 && be32(pkt + 4) == tid) { memcpy(conn_id, pkt + 8, 8); ok = 0; }
    }
    if (ok < 0) { dl_sock_close(fd); snprintf(err, errlen, "no answer"); return -1; }
    ok = -1;
    for (int attempt = 0; attempt < 2 && ok < 0; attempt++) {
        dl_random(&tid, 4);
        uint8_t req[98];
        memset(req, 0, sizeof(req));
        memcpy(req, conn_id, 8);
        put32(req + 8, 1);
        put32(req + 12, tid);
        memcpy(req + 16, hash, 20);
        memcpy(req + 36, pid, 20);
        put32(req + 56, (uint32_t)(down >> 32)); put32(req + 60, (uint32_t)down);
        put32(req + 64, (uint32_t)(left >> 32)); put32(req + 68, (uint32_t)left);
        /* uploaded: 0 (we never upload) */
        put32(req + 80, (uint32_t)event);
        uint32_t key;
        dl_random(&key, 4);
        put32(req + 88, key);
        put32(req + 92, 80);                    /* num_want */
        req[96] = DL_PORT >> 8; req[97] = DL_PORT & 255;
        sendto(fd, req, sizeof(req), 0, (struct sockaddr *)&a, sizeof(a));
        fd_set s; FD_ZERO(&s); FD_SET(fd, &s);
        struct timeval tv = { 6 + attempt * 6, 0 };
        if (select(fd + 1, &s, NULL, NULL, &tv) <= 0) continue;
        int n = (int)recvfrom(fd, pkt, sizeof(pkt), 0, NULL, NULL);
        if (n >= 8 && be32(pkt) == 3 && be32(pkt + 4) == tid) {
            snprintf(err, errlen, "%.*s", n - 8 < 100 ? n - 8 : 100, pkt + 8);
            dl_sock_close(fd);
            return -1;
        }
        if (n >= 20 && be32(pkt) == 1 && be32(pkt + 4) == tid) {
            *interval = (int)be32(pkt + 8);
            *leech = (int)be32(pkt + 12);
            *seeds = (int)be32(pkt + 16);
            *npeers = (size_t)(n - 20);
            *peers = malloc(*npeers + 1);
            if (*peers) memcpy(*peers, pkt + 20, *npeers);
            ok = 0;
        }
    }
    dl_sock_close(fd);
    if (ok < 0) snprintf(err, errlen, "no answer");
    return ok;
}

static int http_announce(const char *url, const uint8_t hash[20], const uint8_t pid[20], int64_t down, int64_t left, int event,
                         uint8_t **peers, size_t *npeers, int *interval, int *seeds, int *leech, char *err, size_t errlen)
{
    char u[1024], h[64], id[64];
    int k = 0;
    for (int i = 0; i < 20; i++) k += snprintf(h + k, sizeof(h) - (size_t)k, "%%%02X", hash[i]);
    k = 0;
    for (int i = 0; i < 20; i++) k += snprintf(id + k, sizeof(id) - (size_t)k, "%%%02X", pid[i]);
    static const char *ev[] = { "", "completed", "started", "stopped" };
    snprintf(u, sizeof(u), "%s%cinfo_hash=%s&peer_id=%s&port=%d&uploaded=0&downloaded=%lld&left=%lld&compact=1&no_peer_id=1&numwant=80%s%s",
             url, strchr(url, '?') ? '&' : '?', h, id, DL_PORT, (long long)down, (long long)left,
             event ? "&event=" : "", ev[event]);
    char *body = NULL;
    size_t blen = 0;
    int st = dl_http_get(u, &body, &blen, 15000, err, errlen);
    if (st < 0) { free(body); return -1; }
    struct be *r = be_parse((uint8_t *)body, blen, NULL);
    if (!r || r->t != BE_DICT) { snprintf(err, errlen, st == 200 ? "bad answer" : "HTTP %d", st); be_free(r); free(body); return -1; }
    size_t fl;
    const char *fail = be_str(r, "failure reason", &fl);
    if (fail) { snprintf(err, errlen, "%.*s", (int)(fl < 100 ? fl : 100), fail); be_free(r); free(body); return -1; }
    *interval = (int)be_int(r, "interval", 1800);
    *seeds = (int)be_int(r, "complete", -1);
    *leech = (int)be_int(r, "incomplete", -1);
    struct be *pe = be_get(r, "peers");
    struct dlbuf out = { 0 };
    if (pe && pe->t == BE_STR) dlb_add(&out, pe->s, pe->slen - pe->slen % 6);
    else if (pe && pe->t == BE_LIST) {
        for (size_t i = 0; i < pe->n; i++) {
            size_t il;
            const char *ips = be_str(&pe->kids[i], "ip", &il);
            int64_t port = be_int(&pe->kids[i], "port", 0);
            if (!ips || il >= 40 || port <= 0) continue;
            char ipb[40];
            snprintf(ipb, sizeof(ipb), "%.*s", (int)il, ips);
            struct in_addr ia;
            if (!inet_aton(ipb, &ia)) continue;
            uint8_t c[6];
            memcpy(c, &ia.s_addr, 4);
            c[4] = (uint8_t)(port >> 8); c[5] = (uint8_t)port;
            dlb_add(&out, c, 6);
        }
    }
    be_free(r);
    free(body);
    *peers = out.p;
    *npeers = out.len;
    return 0;
}

static void tracker_thread(void *arg)
{
    (void)arg;
    bool dht_bootstrapped = false;
    for (;;) {
        dl_sleep_ms(1000);
        if (!dl_wifi_up()) continue;
        /* the DHT routers, once */
        if (dl_cfg.dht && !dht_bootstrapped) {
            static const struct { const char *h; uint16_t p; } boot[] = { { "router.bittorrent.com", 6881 },
                { "dht.transmissionbt.com", 6881 }, { "router.utorrent.com", 6881 }, { "dht.libtorrent.org", 25401 } };
            int n = 0;
            for (size_t i = 0; i < sizeof(boot) / sizeof(boot[0]); i++) {
                uint32_t ip;
                if (dl_resolve(boot[i].h, &ip) == 0) {
                    dl_lock();
                    dl_dht_bootstrap_resolved(ip, boot[i].p);
                    dl_unlock();
                    n++;
                }
            }
            dht_bootstrapped = n > 0;
        }
        /* one announce at a time */
        char url[300];
        uint8_t hash[20], pid[20];
        int64_t down = 0, left = 0;
        int event = 0, id = -1, ti = -1;
        dl_lock();
        uint32_t now = dl_now_ms();
        for (struct torrent *t = torrents; t && ti < 0; t = t->next) {
            struct dl_job *j = t->job;
            if (j->removed || j->paused || j->state == DS_DONE || j->state == DS_ERROR || t->checking) continue;
            /* enough peers known: the trackers can wait for their interval */
            for (int i = 0; i < t->ntr; i++) {
                struct tracker *tr = &t->tr[i];
                if (tr->busy || (int32_t)(tr->next - now) > 0) continue;
                ti = i;
                id = j->id;
                tr->busy = true;
                snprintf(tr->status, sizeof(tr->status), "asking");
                snprintf(url, sizeof(url), "%s", tr->url);
                memcpy(hash, t->hash, 20);
                memcpy(pid, t->peer_id, 20);
                down = t->have_bytes;
                left = t->has_meta ? t->want_bytes - t->have_bytes : 1;
                event = tr->started ? 0 : 2;
                break;
            }
        }
        dl_unlock();
        if (ti < 0) continue;
        uint8_t *peers = NULL;
        size_t np = 0;
        int interval = 1800, seeds = -1, leech = -1;
        char err[160] = "";
        int r = !strncasecmp(url, "udp://", 6)
            ? udp_announce(url, hash, pid, down, left, event, &peers, &np, &interval, &seeds, &leech, err, sizeof(err))
            : http_announce(url, hash, pid, down, left, event, &peers, &np, &interval, &seeds, &leech, err, sizeof(err));
        dl_lock();
        struct dl_job *j = dl_job_find(id);
        struct torrent *t = j ? j->t : NULL;
        if (t && ti < t->ntr && !strcmp(t->tr[ti].url, url)) {
            struct tracker *tr = &t->tr[ti];
            tr->busy = false;
            now = dl_now_ms();
            if (r == 0) {
                tr->started = true;
                tr->fails = 0;
                if (interval < 120) interval = 120;
                if (interval > 3600) interval = 3600;
                tr->interval = (uint32_t)interval;
                tr->next = now + (uint32_t)interval * 1000u;
                tr->seeds = seeds;
                tr->leechers = leech;
                tr->got = (int)(np / 6);
                add_compact(t, peers, np);
                snprintf(tr->status, sizeof(tr->status), "working");
            } else {
                tr->fails++;
                uint32_t back = 60u << (tr->fails < 6 ? tr->fails : 6);
                tr->next = now + back * 1000u;
                snprintf(tr->status, sizeof(tr->status), "%s", err[0] ? err : "failed");
            }
        }
        dl_unlock();
        free(peers);
    }
}

/* ------------------------------------------------------------ public */

void dl_bt_found_peers(const uint8_t hash[20], const uint8_t *compact, size_t n)
{
    for (struct torrent *t = torrents; t; t = t->next)
        if (!memcmp(t->hash, hash, 20)) add_compact(t, compact, n);
}

void dl_bt_start(void)
{
    dl_lock();
    for (struct dl_job *j = dl_jobs; j; j = j->next)
        if (j->kind == DLK_TORRENT && j->state != DS_DONE) dl_bt_resume_saved(j);
        else if (j->kind == DLK_TORRENT && j->state == DS_DONE && j->have_hash) { /* finished: nothing to run */ }
    dl_unlock();
    dl_thread(bt_thread, "dl-bt", 16384, NULL);
    dl_thread(tracker_thread, "dl-trk", 12288, NULL);
}

void dl_bt_remove(struct dl_job *j)
{
    j->removed = true;          /* the torrent thread frees it */
}

void dl_bt_set_paused(struct dl_job *j, bool paused)
{
    j->paused = paused;
    if (!paused && j->state == DS_ERROR) { j->state = DS_QUEUED; j->err[0] = 0; }
    if (!paused && !j->t && j->have_hash) dl_bt_resume_saved(j);
    if (j->t && !paused) for (int i = 0; i < j->t->ntr; i++) { j->t->tr[i].next = 0; j->t->tr[i].fails = 0; }
}

void dl_bt_verify(struct dl_job *j)
{
    struct torrent *t = j->t;
    if (!t || !t->has_meta) return;
    t->checking = true;
    t->check_i = 0;
    t->finished_once = false;
    if (j->state == DS_DONE) j->state = DS_CHECKING;
}

int dl_bt_peer_count(struct dl_job *j, int *seeds)
{
    *seeds = 0;
    if (!j->t) return 0;
    int n = 0;
    for (struct peer *p = j->t->peers; p; p = p->next) if (p->state == 2) { n++; if (p->seed) (*seeds)++; }
    return n;
}

int dl_bt_set_wanted(struct dl_job *j, int file, bool wanted)
{
    struct torrent *t = j->t;
    if (!t || !t->has_meta || file < 0 || file >= t->nfiles) return -1;
    t->files[file].wanted = wanted;
    update_wanted(t);
    save_state(t);
    if (j->state == DS_DONE && t->have_bytes < t->want_bytes) { j->state = DS_QUEUED; t->finished_once = false; }
    return 0;
}

void dl_bt_magnet_of(struct dl_job *j, char *out, size_t n)
{
    if (j->t) make_magnet(j->t, out, n);
    else snprintf(out, n, "%s", j->url);
}

#define SETS(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETI(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETB(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

void dl_bt_push_files(lua_State *L, struct dl_job *j)
{
    struct torrent *t = j->t;
    lua_newtable(L);
    if (!t || !t->has_meta) return;
    for (int i = 0; i < t->nfiles; i++) {
        struct tfile *f = &t->files[i];
        /* bytes of this file in verified pieces */
        int64_t done = 0;
        if (f->len > 0) {
            uint32_t a = (uint32_t)(f->off / t->plen), b = (uint32_t)((f->off + f->len - 1) / t->plen);
            for (uint32_t p = a; p <= b && p < t->np; p++) {
                if (!bit(t->have, p)) continue;
                int64_t ps = (int64_t)p * t->plen, pe = ps + piece_size(t, p);
                int64_t s = ps > f->off ? ps : f->off, e = pe < f->off + f->len ? pe : f->off + f->len;
                if (e > s) done += e - s;
            }
        }
        lua_createtable(L, 0, 5);
        SETS("name", f->rel);
        SETS("path", f->path);
        SETI("size", f->len);
        SETI("done", done);
        SETB("wanted", f->wanted);
        lua_rawseti(L, -2, i + 1);
    }
}

void dl_bt_push_peers(lua_State *L, struct dl_job *j)
{
    lua_newtable(L);
    if (!j->t) return;
    int i = 0;
    for (struct peer *p = j->t->peers; p; p = p->next) {
        if (p->state != 2) continue;
        lua_createtable(L, 0, 6);
        char ip[20];
        uint8_t *b = (uint8_t *)&p->ip;
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        SETS("ip", ip);
        SETS("client", p->client);
        SETI("rate", p->rate);
        SETI("got", p->got);
        SETB("choked", p->choked);
        SETB("seed", p->seed);
        lua_pushnumber(L, j->t->has_meta && j->t->np ? (double)p->nhave / j->t->np : 0);
        lua_setfield(L, -2, "progress");
        lua_rawseti(L, -2, ++i);
    }
}

void dl_bt_push_trackers(lua_State *L, struct dl_job *j)
{
    lua_newtable(L);
    if (!j->t) return;
    uint32_t now = dl_now_ms();
    for (int i = 0; i < j->t->ntr; i++) {
        struct tracker *tr = &j->t->tr[i];
        lua_createtable(L, 0, 6);
        SETS("url", tr->url);
        SETS("status", tr->status);
        SETI("seeds", tr->seeds);
        SETI("leechers", tr->leechers);
        SETI("peers", tr->got);
        SETI("next", tr->busy ? 0 : (int32_t)(tr->next - now) > 0 ? (tr->next - now) / 1000 : 0);
        lua_rawseti(L, -2, i + 1);
    }
}

void dl_bt_push_info(lua_State *L, struct dl_job *j)
{
    lua_newtable(L);
    struct torrent *t = j->t;
    char hex[41] = "";
    if (j->have_hash) tohex(j->hash, hex);
    SETS("hash", hex);
    if (!t) return;
    SETB("has_metadata", t->has_meta);
    SETI("known_peers", t->ncands);
    SETI("connections", t->npeers);
    SETI("dht_nodes", dl_dht_nodes());
    if (!t->has_meta) return;
    SETI("pieces", t->np);
    SETI("piece_size", t->plen);
    SETI("have_pieces", t->nhave);
    SETI("total", t->total);
    SETI("files", t->nfiles);
    SETB("checking", t->checking);
    if (t->checking) SETI("checked", t->check_i);
    size_t n;
    const char *c = be_str(t->info, "source", &n);
    if (c) { lua_pushlstring(L, c, n); lua_setfield(L, -2, "source"); }
    SETB("private", be_int(t->info, "private", 0) == 1);
}
