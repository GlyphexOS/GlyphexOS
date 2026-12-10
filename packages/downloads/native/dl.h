/*
 * Downloads for GlyphexOS - the native part (lib/dl.so, require("dl")).
 *
 * One download engine for the whole system, alive from the first require()
 * until restart (native libraries stay loaded), so downloads go on after the
 * app is closed:
 *   dl_sys.c     threads, locks, time, TLS connections, files
 *   dl_http.c    HTTP(S) downloads (resume, redirects, chunked) and tracker requests
 *   dl_bt.c      BitTorrent, download only: .torrent and magnet links, HTTP and
 *                UDP trackers, peer wire protocol, ut_metadata, ut_pex, piece
 *                verification. It never uploads: peers are never unchoked and
 *                no pieces are announced.
 *   dl_dht.c     a read-only DHT client (BEP 5 get_peers, BEP 43 "ro")
 *   dl_bencode.c bencoding
 *   dl_jobs.c    the job list, saving and loading it, notifications
 *   lapi_dl.c    the Lua functions
 */
#ifndef DL_H
#define DL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DL_APP_ID     "org.glyphex.downloads"
#define DL_STATE_DIR  "/home/reader/.local/share/org.glyphex.downloads"
#define DL_DEFAULT_DIR "/home/reader/Downloads"
#define DL_BOOKS_DIR  "/home/reader/Books/Downloads"
#define DL_PORT       6881
#define DL_UA         "GlyphexOS-Downloads/1.0"

/* ------------------------------------------------------------ platform (dl_sys.c) */

void     dl_lock(void);
void     dl_unlock(void);
uint32_t dl_now_ms(void);
uint32_t dl_time(void);                 /* Unix seconds (0 if the clock is not set) */
void     dl_sleep_ms(uint32_t ms);
int      dl_thread(void (*fn)(void *), const char *name, uint32_t stack_bytes, void *arg);
void     dl_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int      dl_random(void *buf, size_t n);
void     dl_sha1(const void *d, size_t n, uint8_t out[20]);
struct dl_sha1_ctx { uint8_t opaque[128]; };
void     dl_sha1_start(struct dl_sha1_ctx *c);
void     dl_sha1_update(struct dl_sha1_ctx *c, const void *d, size_t n);
void     dl_sha1_finish(struct dl_sha1_ctx *c, uint8_t out[20]);
int      dl_mkdirs(const char *dir);    /* mkdir -p */
bool     dl_exists(const char *path);
int64_t  dl_file_size(const char *path);  /* -1 if missing */
int      dl_pwrite(int fd, const void *b, size_t n, int64_t off);
int      dl_pread(int fd, void *b, size_t n, int64_t off);
char    *dl_read_file(const char *path, size_t *len, size_t max);
int      dl_write_file(const char *path, const void *b, size_t n);    /* via a .tmp + rename */
void     dl_keep_awake(void);           /* the device should not fall asleep now */
void     dl_notify(const char *title, const char *body, const char *action);
void     dl_library_changed(void);       /* files appeared in ~/Books */
bool     dl_wifi_up(void);

/* sockets */
int      dl_sock_close(int fd);
int      dl_sock_nonblock(int fd);
int      dl_resolve(const char *host, uint32_t *ip);   /* IPv4, network order; 0 ok */
int      dl_tcp_connect_nb(uint32_t ip, uint16_t port); /* non-blocking connect started; fd or -1 */
int      dl_sock_error(int fd);

/* blocking connections (plain or TLS) with timeouts, for HTTP */
struct dl_conn;
struct dl_conn *dl_conn_open(const char *host, int port, bool tls, uint32_t timeout_ms, char *err, size_t errlen);
int      dl_conn_write(struct dl_conn *c, const void *b, size_t n);
int      dl_conn_read(struct dl_conn *c, void *b, size_t n);           /* >0, 0 closed, <0 error/timeout */
void     dl_conn_close(struct dl_conn *c);

/* ------------------------------------------------------------ bencoding (dl_bencode.c) */

enum be_type { BE_INT, BE_STR, BE_LIST, BE_DICT };
struct be {
    enum be_type t;
    int64_t i;
    const uint8_t *s; size_t slen;           /* strings point into the input */
    struct be *kids; char **keys; size_t n;  /* lists and dictionaries (keys not NUL-terminated copies) */
    size_t *klen;
    const uint8_t *raw; size_t rawlen;       /* the encoded bytes of this value (info dict hash) */
};
struct be *be_parse(const uint8_t *d, size_t n, size_t *used);
void       be_free(struct be *v);
struct be *be_get(const struct be *d, const char *key);
const char *be_str(const struct be *d, const char *key, size_t *len);   /* not terminated */
int64_t    be_int(const struct be *d, const char *key, int64_t def);

/* a growing buffer for encoding */
struct dlbuf { uint8_t *p; size_t len, cap; };
void dlb_add(struct dlbuf *b, const void *d, size_t n);
void dlb_str(struct dlbuf *b, const char *s);
void dlb_fmt(struct dlbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void dlb_free(struct dlbuf *b);

/* ------------------------------------------------------------ jobs (dl_jobs.c) */

enum dl_kind  { DLK_HTTP = 0, DLK_TORRENT = 1 };
enum dl_state { DS_QUEUED, DS_CONNECTING, DS_METADATA, DS_CHECKING, DS_DOWNLOADING, DS_PAUSED, DS_DONE, DS_ERROR };

struct torrent;

struct dl_job {
    int      id;
    int      kind;
    int      state;
    bool     paused;                 /* by the user */
    bool     removed;                /* being removed (threads let go) */
    bool     delete_files;
    bool     to_books;               /* a book: saved in ~/Books/Downloads */
    char     name[200];
    char     dir[256];
    char     url[1500];              /* http(s) URL or magnet link */
    char     path[512];              /* the file (http) or the folder / single file (torrent) */
    char     err[160];
    int64_t  size, done;             /* bytes */
    uint32_t rate;                   /* bytes/s (smoothed) */
    uint32_t added, finished;        /* Unix seconds */
    int      retries;
    /* http */
    bool     running;                /* a worker has it */
    bool     resumable;
    char     etag[96];
    /* torrent */
    struct torrent *t;
    uint8_t  hash[20];
    bool     have_hash;
    struct dl_job *next;
};

struct dl_config {
    char dir[256];
    bool books_to_library;
    int  max_http;                   /* downloads at the same time */
    int  max_peers;                  /* connections for all torrents */
    bool keep_awake;
    bool dht, pex;
    bool notify;
    int  rate_limit_kb;              /* 0 = none */
};

extern struct dl_job *dl_jobs;
extern struct dl_config dl_cfg;

void dl_init(void);                       /* load the jobs, start the threads (once) */
struct dl_job *dl_job_find(int id);
struct dl_job *dl_job_new(int kind);      /* locked by the caller */
void dl_job_free(struct dl_job *j);      /* locked: out of the list, freed */
void dl_jobs_save(void);                  /* locked by the caller */
void dl_job_finished(struct dl_job *j);   /* done: notification, library */
void dl_job_failed(struct dl_job *j, const char *why);
void dl_config_save(void);
bool dl_is_book(const char *name);
void dl_unique_path(char *path, size_t n);   /* "name (1).ext" if it exists */
void dl_sanitize_name(char *s);
void dl_rate_take(size_t bytes);          /* the speed limit: wait if over it */
void dl_rate_account(size_t bytes);       /* torrent thread: count, never wait */
bool dl_rate_over(void);

/* http (dl_http.c) */
void dl_http_start(void);
void dl_http_kick(void);
/* a small GET for trackers: body in *out (malloc), returns HTTP status or -1 */
int  dl_http_get(const char *url, char **out, size_t *outlen, uint32_t timeout_ms, char *err, size_t errlen);
int  dl_url_parse(const char *url, char *host, size_t hl, int *port, bool *tls, const char **path);

/* torrent (dl_bt.c) */
void dl_bt_start(void);
int  dl_bt_add_torrent(struct dl_job *j, const uint8_t *data, size_t len, char *err, size_t errlen);   /* locked */
int  dl_bt_add_magnet(struct dl_job *j, const char *uri, char *err, size_t errlen);                     /* locked */
void dl_bt_remove(struct dl_job *j);      /* locked: frees the torrent */
void dl_bt_set_paused(struct dl_job *j, bool paused);
int  dl_bt_resume_saved(struct dl_job *j);   /* at start: reload <hash>.torrent and .bf */
void dl_bt_verify(struct dl_job *j);
int  dl_bt_peer_count(struct dl_job *j, int *seeds);
/* for the Lua side (locked) */
struct lua_State;
void dl_bt_push_files(struct lua_State *L, struct dl_job *j);
void dl_bt_push_peers(struct lua_State *L, struct dl_job *j);
void dl_bt_push_trackers(struct lua_State *L, struct dl_job *j);
void dl_bt_push_info(struct lua_State *L, struct dl_job *j);
int  dl_bt_set_wanted(struct dl_job *j, int file, bool wanted);
void dl_bt_magnet_of(struct dl_job *j, char *out, size_t n);

/* dht (dl_dht.c), used by the torrent thread */
int  dl_dht_socket(void);                 /* the UDP socket (or -1) */
void dl_dht_tick(void);
void dl_dht_input(void);                  /* the socket is readable */
void dl_dht_lookup(const uint8_t hash[20]);
void dl_dht_bootstrap_resolved(uint32_t ip, uint16_t port);
int  dl_dht_nodes(void);
/* peers found by the DHT go to the torrent thread */
void dl_bt_found_peers(const uint8_t hash[20], const uint8_t *compact, size_t n);

#endif
