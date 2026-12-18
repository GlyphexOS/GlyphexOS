/*
 * GlyphexOS - an encrypted home folder as a file system (gocryptfs format,
 * include/glyphex/gcfs.h, docs/encryption.md).
 *
 * Mounted at /home/<user> over the ciphertext in /home/<user>.crypt. Every
 * call is translated: names through each directory's gocryptfs.diriv,
 * contents block by block (read-modify-write for partial blocks), symlink
 * targets. The lower file system (the card's ext2) is called directly
 * through its fs_ops, so encrypted paths may be longer than VFS_PATH_MAX.
 *
 * One lock per volume serialises the calls (the master key's GCM context and
 * the directory-IV cache are shared).
 */
#define LOG_TAG "crypt"
#include <glyphex/cryptfs.h>
#include <glyphex/gcfs.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>

#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CPATH 4096
#define IVC   48

struct cfs {
    struct gcfs_vol *vol;
    struct mount    *lower;
    char             base[256];         /* cipher directory, a path inside the lower mount */
    kmutex_t         lock;
    struct { char *path; uint8_t iv[16]; uint32_t used; } ivc[IVC];
    uint32_t         tick;
};

struct cfile {
    struct cfs *c;
    void       *lp;                     /* lower file */
    uint8_t     id[16];
    bool        has_id;
    bool        append;
};

struct cdir {
    struct cfs *c;
    void       *lp;
    char       *cpath;                  /* cipher directory */
    uint8_t     iv[16];
    bool        root;
};

static const struct fs_ops *L(struct cfs *c) { return c->lower->ops; }

/* ------------------------------------------------------------ helpers */

static int lower_read_all(struct cfs *c, const char *path, void *buf, size_t max)
{
    void *p;
    int r = L(c)->open(c->lower, path, O_RDONLY, 0, &p);
    if (r < 0) return r;
    ssize_t n = L(c)->read(p, buf, max, 0);
    L(c)->close(p);
    return (int)n;
}

static int lower_write_new(struct cfs *c, const char *path, const void *buf, size_t len)
{
    void *p;
    int r = L(c)->open(c->lower, path, O_WRONLY | O_CREAT | O_TRUNC, 0600, &p);
    if (r < 0) return r;
    ssize_t n = L(c)->write(p, buf, len, 0);
    if (L(c)->fsync) L(c)->fsync(p);
    L(c)->close(p);
    return n == (ssize_t)len ? 0 : -EIO;
}

/* The directory IV of a cipher directory (cached). */
static int dir_iv(struct cfs *c, const char *cdir, uint8_t iv[16])
{
    for (int i = 0; i < IVC; i++)
        if (c->ivc[i].path && !strcmp(c->ivc[i].path, cdir)) { memcpy(iv, c->ivc[i].iv, 16); c->ivc[i].used = ++c->tick; return 0; }
    char *p = malloc(CPATH);
    if (!p) return -ENOMEM;
    snprintf(p, CPATH, "%s/gocryptfs.diriv", cdir);
    int r = lower_read_all(c, p, iv, 16);
    free(p);
    if (r != 16) {
        /* -ENOENT: the directory itself does not exist (an app asking whether
         * a file is there). That is an answer, not a fault: 0.13.1 logged it
         * 343 times in a row as the Quran started, ~17 ms each on the card. */
        if (r != -ENOENT) LOGW("no directory IV in %s (%d)", cdir, r);
        return r < 0 ? r : -EIO;
    }
    int slot = 0;
    for (int i = 1; i < IVC; i++) if (c->ivc[i].used < c->ivc[slot].used) slot = i;
    free(c->ivc[slot].path);
    c->ivc[slot].path = strdup(cdir);
    memcpy(c->ivc[slot].iv, iv, 16);
    c->ivc[slot].used = ++c->tick;
    return 0;
}

static void iv_forget(struct cfs *c, const char *cdir_prefix)
{
    size_t n = strlen(cdir_prefix);
    for (int i = 0; i < IVC; i++)
        if (c->ivc[i].path && !strncmp(c->ivc[i].path, cdir_prefix, n) && (!c->ivc[i].path[n] || c->ivc[i].path[n] == '/')) {
            free(c->ivc[i].path); c->ivc[i].path = NULL; c->ivc[i].used = 0;
        }
}

/* Encrypt one name in a cipher directory: the on-disk component (possibly a
 * long-name hash) and, for long names, the full encrypted name. */
static int enc_component(struct cfs *c, const char *cdir, const char *name, char *comp, size_t compn, char *full, size_t fulln, bool *lng)
{
    uint8_t iv[16];
    int r = dir_iv(c, cdir, iv);
    if (r < 0) return r;
    char *cn = malloc(512);
    if (!cn) return -ENOMEM;
    r = gcfs_encrypt_name(c->vol, iv, name, cn, 512);
    if (r < 0) { free(cn); return r; }
    *lng = r > 255;
    if (*lng) {
        char h[64];
        gcfs_longname(cn, h);
        snprintf(comp, compn, "%s", h);
        if (full) snprintf(full, fulln, "%s", cn);
    } else {
        snprintf(comp, compn, "%s", cn);
        if (full) full[0] = 0;
    }
    free(cn);
    return 0;
}

/* Plain path (inside the mount, "/a/b") -> cipher path. With parent: the
 * cipher directory of the last component, its component and full name. */
struct res { char *path; char *parent; char comp[300]; char *full; bool lng; };

static void res_free(struct res *x) { free(x->path); free(x->parent); free(x->full); }

static int resolve(struct cfs *c, const char *plain, struct res *x)
{
    memset(x, 0, sizeof(*x));
    x->path = malloc(CPATH); x->parent = malloc(CPATH); x->full = malloc(512);
    if (!x->path || !x->parent || !x->full) { res_free(x); return -ENOMEM; }
    snprintf(x->path, CPATH, "%s", c->base);
    snprintf(x->parent, CPATH, "%s", c->base);
    x->full[0] = 0;
    const char *p = plain;
    char name[256];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t l = (size_t)(p - s);
        if (l > 255) { res_free(x); return -ENAMETOOLONG; }
        memcpy(name, s, l);
        name[l] = 0;
        if (!strcmp(name, ".") || !strcmp(name, "..")) { res_free(x); return -EINVAL; }
        snprintf(x->parent, CPATH, "%s", x->path);
        int r = enc_component(c, x->parent, name, x->comp, sizeof(x->comp), x->full, 512, &x->lng);
        if (r < 0) { res_free(x); return r; }
        size_t pl = strlen(x->path);
        if (pl + 1 + strlen(x->comp) + 1 > CPATH) { res_free(x); return -ENAMETOOLONG; }
        snprintf(x->path + pl, CPATH - pl, "/%s", x->comp);
    }
    return 0;
}

static int write_longname(struct cfs *c, struct res *x)
{
    if (!x->lng) return 0;
    char *p = malloc(CPATH);
    if (!p) return -ENOMEM;
    snprintf(p, CPATH, "%s.name", x->path);
    int r = lower_write_new(c, p, x->full, strlen(x->full));
    free(p);
    return r;
}

static void remove_longname(struct cfs *c, struct res *x)
{
    if (!x->lng) return;
    char *p = malloc(CPATH);
    if (!p) return;
    snprintf(p, CPATH, "%s.name", x->path);
    L(c)->unlink(c->lower, p);
    free(p);
}

/* ------------------------------------------------------------ files */

static int64_t lower_size(struct cfile *f)
{
    struct stat st;
    if (L(f->c)->fstat(f->lp, &st) < 0) return -EIO;
    return st.st_size;
}

static int load_id(struct cfile *f)
{
    if (f->has_id) return 0;
    uint8_t h[GCFS_HEADER];
    ssize_t n = L(f->c)->read(f->lp, h, GCFS_HEADER, 0);
    if (n == 0) return 1;                              /* empty file: no header yet */
    if (n != GCFS_HEADER || h[0] != 0 || h[1] != 2) return -EIO;
    memcpy(f->id, h + 2, 16);
    f->has_id = true;
    return 0;
}

static int c_open(struct mount *m, const char *path, int flags, mode_t mode, void **priv)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (r < 0) { kmutex_unlock(&c->lock); return r; }
    bool existed = true;
    struct stat st;
    if (L(c)->stat(c->lower, x.path, &st) < 0) existed = false;
    if (existed && S_ISDIR(st.st_mode) && (flags & O_ACCMODE) != O_RDONLY) { r = -EISDIR; goto out; }
    struct cfile *f = calloc(1, sizeof(*f));
    if (!f) { r = -ENOMEM; goto out; }
    f->c = c;
    f->append = (flags & O_APPEND) != 0;
    int lf = flags & ~(O_APPEND);
    if ((lf & O_ACCMODE) == O_WRONLY) lf = (lf & ~O_ACCMODE) | O_RDWR;    /* partial blocks are read back */
    r = L(c)->open(c->lower, x.path, lf, mode, &f->lp);
    if (r < 0) { free(f); goto out; }
    if (!existed && (flags & O_CREAT)) write_longname(c, &x);
    if (lower_size(f) > 0) {
        int h = load_id(f);
        if (h < 0) { LOGE("%s: damaged file header", path); L(c)->close(f->lp); free(f); r = -EIO; goto out; }
    }
    *priv = f;
    r = 0;
out:
    res_free(&x);
    kmutex_unlock(&c->lock);
    return r;
}

static int c_close(void *priv)
{
    struct cfile *f = priv;
    int r = L(f->c)->close(f->lp);
    free(f);
    return r;
}

static ssize_t read_locked(struct cfile *f, void *buf, size_t len, off_t off)
{
    int64_t cs = lower_size(f);
    if (cs < 0) return -EIO;
    uint64_t ps = gcfs_plain_size((uint64_t)cs);
    if ((uint64_t)off >= ps || !len) return 0;
    if ((uint64_t)off + len > ps) len = (size_t)(ps - (uint64_t)off);
    if (load_id(f) != 0) return -EIO;
    uint8_t *cb = malloc(GCFS_CBLOCK), *pb = malloc(GCFS_BLOCK);
    if (!cb || !pb) { free(cb); free(pb); return -ENOMEM; }
    size_t done = 0;
    while (done < len) {
        uint64_t pos = (uint64_t)off + done;
        uint64_t b = pos / GCFS_BLOCK;
        size_t in = (size_t)(pos % GCFS_BLOCK);
        uint64_t coff = GCFS_HEADER + b * GCFS_CBLOCK;
        size_t want = (size_t)((uint64_t)cs - coff < GCFS_CBLOCK ? (uint64_t)cs - coff : GCFS_CBLOCK);
        ssize_t n = L(f->c)->read(f->lp, cb, want, (off_t)coff);
        if (n != (ssize_t)want) { done = done ? done : (size_t)-1; break; }
        int pl = gcfs_decrypt_block(f->c->vol, cb, want, b, f->id, pb);
        if (pl < 0) { LOGE("block %llu does not authenticate (damaged or tampered)", (unsigned long long)b); free(cb); free(pb); return -EIO; }
        size_t take = (size_t)pl > in ? (size_t)pl - in : 0;
        if (take > len - done) take = len - done;
        if (!take) break;
        memcpy((uint8_t *)buf + done, pb + in, take);
        done += take;
    }
    free(cb); free(pb);
    return done == (size_t)-1 ? -EIO : (ssize_t)done;
}

static ssize_t c_read(void *priv, void *buf, size_t len, off_t off)
{
    struct cfile *f = priv;
    kmutex_lock(&f->c->lock);
    ssize_t r = read_locked(f, buf, len, off);
    kmutex_unlock(&f->c->lock);
    return r;
}

/* write plaintext [off, off+len) (buf NULL: zeros) */
static ssize_t write_locked(struct cfile *f, const void *buf, size_t len, off_t off)
{
    int64_t cs = lower_size(f);
    if (cs < 0) return -EIO;
    if (!f->has_id) {
        if (cs > 0 && load_id(f) != 0) return -EIO;
        if (!f->has_id) {
            uint8_t h[GCFS_HEADER] = { 0, 2 };
            gcfs_random(h + 2, 16);
            if (L(f->c)->write(f->lp, h, GCFS_HEADER, 0) != GCFS_HEADER) return -EIO;
            memcpy(f->id, h + 2, 16);
            f->has_id = true;
            cs = GCFS_HEADER;
        }
    }
    uint64_t ps = gcfs_plain_size((uint64_t)cs);
    if (f->append) off = (off_t)ps;
    if ((uint64_t)off > ps) {                          /* a gap: zeros first */
        ssize_t g = write_locked(f, NULL, (size_t)((uint64_t)off - ps), (off_t)ps);
        if (g < 0) return g;
        ps = (uint64_t)off;
    }
    uint8_t *cb = malloc(GCFS_CBLOCK), *pb = malloc(GCFS_BLOCK);
    if (!cb || !pb) { free(cb); free(pb); return -ENOMEM; }
    size_t done = 0;
    ssize_t ret = 0;
    while (done < len) {
        uint64_t pos = (uint64_t)off + done;
        uint64_t b = pos / GCFS_BLOCK;
        size_t in = (size_t)(pos % GCFS_BLOCK);
        uint64_t bstart = b * GCFS_BLOCK;
        size_t have = ps > bstart ? (size_t)(ps - bstart < GCFS_BLOCK ? ps - bstart : GCFS_BLOCK) : 0;
        size_t take = GCFS_BLOCK - in;
        if (take > len - done) take = len - done;
        uint64_t coff = GCFS_HEADER + b * GCFS_CBLOCK;
        if (have && (in > 0 || in + take < have)) {     /* keep the rest of the block */
            size_t cl = have + GCFS_OVERHEAD;
            if (L(f->c)->read(f->lp, cb, cl, (off_t)coff) != (ssize_t)cl ||
                gcfs_decrypt_block(f->c->vol, cb, cl, b, f->id, pb) != (int)have) { ret = -EIO; break; }
        }
        if (in > have) memset(pb + have, 0, in - have);
        if (buf) memcpy(pb + in, (const uint8_t *)buf + done, take); else memset(pb + in, 0, take);
        size_t nl = in + take > have ? in + take : have;
        if (gcfs_encrypt_block(f->c->vol, pb, nl, b, f->id, cb) < 0) { ret = -EIO; break; }
        if (L(f->c)->write(f->lp, cb, nl + GCFS_OVERHEAD, (off_t)coff) != (ssize_t)(nl + GCFS_OVERHEAD)) { ret = -EIO; break; }
        if (bstart + nl > ps) ps = bstart + nl;
        done += take;
    }
    free(cb); free(pb);
    return ret < 0 ? ret : (ssize_t)done;
}

static ssize_t c_write(void *priv, const void *buf, size_t len, off_t off)
{
    struct cfile *f = priv;
    kmutex_lock(&f->c->lock);
    ssize_t r = write_locked(f, buf, len, off);
    kmutex_unlock(&f->c->lock);
    return r;
}

static int c_fstat(void *priv, struct stat *st)
{
    struct cfile *f = priv;
    int r = L(f->c)->fstat(f->lp, st);
    if (r == 0 && S_ISREG(st->st_mode)) st->st_size = (off_t)gcfs_plain_size((uint64_t)st->st_size);
    return r;
}

static int c_ftruncate(void *priv, off_t len)
{
    struct cfile *f = priv;
    kmutex_lock(&f->c->lock);
    int r = 0;
    int64_t cs = lower_size(f);
    uint64_t ps = cs < 0 ? 0 : gcfs_plain_size((uint64_t)cs);
    if (cs < 0) r = -EIO;
    else if (len == 0) { r = L(f->c)->ftruncate(f->lp, 0); f->has_id = false; }
    else if ((uint64_t)len > ps) r = write_locked(f, NULL, (size_t)((uint64_t)len - ps), (off_t)ps) < 0 ? -EIO : 0;
    else if ((uint64_t)len < ps) {
        uint64_t b = (uint64_t)len / GCFS_BLOCK;
        size_t keep = (size_t)((uint64_t)len % GCFS_BLOCK);
        if (keep) {                                     /* re-encrypt the new last block */
            uint8_t *cb = malloc(GCFS_CBLOCK), *pb = malloc(GCFS_BLOCK);
            uint64_t coff = GCFS_HEADER + b * GCFS_CBLOCK;
            size_t have = (size_t)(ps - b * GCFS_BLOCK < GCFS_BLOCK ? ps - b * GCFS_BLOCK : GCFS_BLOCK);
            if (!cb || !pb || load_id(f) != 0 ||
                L(f->c)->read(f->lp, cb, have + GCFS_OVERHEAD, (off_t)coff) != (ssize_t)(have + GCFS_OVERHEAD) ||
                gcfs_decrypt_block(f->c->vol, cb, have + GCFS_OVERHEAD, b, f->id, pb) != (int)have ||
                gcfs_encrypt_block(f->c->vol, pb, keep, b, f->id, cb) < 0 ||
                L(f->c)->write(f->lp, cb, keep + GCFS_OVERHEAD, (off_t)coff) != (ssize_t)(keep + GCFS_OVERHEAD)) r = -EIO;
            free(cb); free(pb);
        }
        if (!r) r = L(f->c)->ftruncate(f->lp, (off_t)gcfs_cipher_size((uint64_t)len));
    }
    kmutex_unlock(&f->c->lock);
    return r;
}

static int c_fsync(void *priv)
{
    struct cfile *f = priv;
    return L(f->c)->fsync ? L(f->c)->fsync(f->lp) : 0;
}

/* ------------------------------------------------------------ names */

static int c_stat(struct mount *m, const char *path, struct stat *st)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (!r) {
        r = L(c)->stat(c->lower, x.path, st);
        if (!r && S_ISREG(st->st_mode)) st->st_size = (off_t)gcfs_plain_size((uint64_t)st->st_size);
        res_free(&x);
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_unlink(struct mount *m, const char *path)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (!r) {
        r = L(c)->unlink(c->lower, x.path);
        if (!r) remove_longname(c, &x);
        res_free(&x);
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_mkdir(struct mount *m, const char *path, mode_t mode)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (!r) {
        r = L(c)->mkdir(c->lower, x.path, mode);
        if (!r) {
            char *p = malloc(CPATH);
            uint8_t iv[16];
            gcfs_random(iv, 16);
            if (p) { snprintf(p, CPATH, "%s/gocryptfs.diriv", x.path); r = lower_write_new(c, p, iv, 16); free(p); }
            else r = -ENOMEM;
            if (r) L(c)->rmdir(c->lower, x.path);
            else write_longname(c, &x);
        }
        res_free(&x);
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_rmdir(struct mount *m, const char *path)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (r) { kmutex_unlock(&c->lock); return r; }
    /* only the diriv may be left */
    void *d;
    r = L(c)->opendir(c->lower, x.path, &d);
    if (!r) {
        struct vfs_dirent de;
        while (L(c)->readdir(d, &de) > 0)
            if (strcmp(de.name, ".") && strcmp(de.name, "..") && strcmp(de.name, "gocryptfs.diriv")) { r = -ENOTEMPTY; break; }
        L(c)->closedir(d);
    }
    if (!r) {
        char *p = malloc(CPATH);
        uint8_t iv[16];
        bool had_iv = false;
        if (p) {
            snprintf(p, CPATH, "%s/gocryptfs.diriv", x.path);
            had_iv = lower_read_all(c, p, iv, 16) == 16;
            L(c)->unlink(c->lower, p);
        }
        r = L(c)->rmdir(c->lower, x.path);
        if (r && had_iv && p) lower_write_new(c, p, iv, 16);         /* put the IV back */
        if (!r) { remove_longname(c, &x); iv_forget(c, x.path); }
        free(p);
    }
    res_free(&x);
    kmutex_unlock(&c->lock);
    return r;
}

static int c_rename(struct mount *m, const char *from, const char *to)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res a, b;
    int r = resolve(c, from, &a);
    if (!r) {
        r = resolve(c, to, &b);
        if (!r) {
            if (b.lng) write_longname(c, &b);
            r = L(c)->rename(c->lower, a.path, b.path);
            if (!r) { remove_longname(c, &a); iv_forget(c, a.path); }
            else if (b.lng) remove_longname(c, &b);
            res_free(&b);
        }
        res_free(&a);
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_symlink(struct mount *m, const char *target, const char *path)
{
    struct cfs *c = m->fs;
    if (!L(c)->symlink) return -ENOSYS;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (!r) {
        char *ct = malloc(1500);
        r = ct ? gcfs_encrypt_link(c->vol, target, ct, 1500) : -ENOMEM;
        if (r >= 0) { r = L(c)->symlink(c->lower, ct, x.path); if (!r) write_longname(c, &x); }
        free(ct);
        res_free(&x);
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_readlink(struct mount *m, const char *path, char *buf, size_t len)
{
    struct cfs *c = m->fs;
    if (!L(c)->readlink) return -ENOSYS;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (!r) {
        char *ct = malloc(1500);
        r = ct ? L(c)->readlink(c->lower, x.path, ct, 1499) : -ENOMEM;
        if (r >= 0) { ct[r] = 0; r = gcfs_decrypt_link(c->vol, ct, buf, len); }
        free(ct);
        res_free(&x);
    }
    kmutex_unlock(&c->lock);
    return r;
}

/* ------------------------------------------------------------ directories */

static int c_opendir(struct mount *m, const char *path, void **dpriv)
{
    struct cfs *c = m->fs;
    kmutex_lock(&c->lock);
    struct res x;
    int r = resolve(c, path, &x);
    if (r) { kmutex_unlock(&c->lock); return r; }
    struct cdir *d = calloc(1, sizeof(*d));
    if (!d) { res_free(&x); kmutex_unlock(&c->lock); return -ENOMEM; }
    d->c = c;
    d->cpath = strdup(x.path);
    d->root = !strcmp(x.path, c->base);
    res_free(&x);
    r = d->cpath ? dir_iv(c, d->cpath, d->iv) : -ENOMEM;
    if (!r) r = L(c)->opendir(c->lower, d->cpath, &d->lp);
    if (r) { free(d->cpath); free(d); }
    else *dpriv = d;
    kmutex_unlock(&c->lock);
    return r;
}

static int c_readdir(void *dpriv, struct vfs_dirent *de)
{
    struct cdir *d = dpriv;
    struct cfs *c = d->c;
    kmutex_lock(&c->lock);
    int r;
    for (;;) {
        r = L(c)->readdir(d->lp, de);
        if (r <= 0) break;
        const char *n = de->name;
        if (!strcmp(n, ".") || !strcmp(n, "..")) break;               /* passed through */
        if (!strcmp(n, "gocryptfs.diriv") || (d->root && !strcmp(n, "gocryptfs.conf"))) continue;
        size_t nl = strlen(n);
        bool lng = !strncmp(n, "gocryptfs.longname.", 19);
        if (lng && nl > 5 && !strcmp(n + nl - 5, ".name")) continue;
        char *full = malloc(600);
        if (!full) { r = -ENOMEM; break; }
        if (lng) {
            char *p = malloc(CPATH);
            int k = p ? (snprintf(p, CPATH, "%s/%s.name", d->cpath, n), lower_read_all(c, p, full, 599)) : -ENOMEM;
            free(p);
            if (k <= 0) { free(full); continue; }
            full[k] = 0;
            while (k > 0 && (full[k - 1] == '\n' || full[k - 1] == '\r')) full[--k] = 0;
        } else snprintf(full, 600, "%s", n);
        char plain[VFS_NAME_MAX + 1];
        int k = gcfs_decrypt_name(c->vol, d->iv, full, plain, sizeof(plain));
        free(full);
        if (k < 0) { LOGW("cannot decrypt the name %.40s in %s", n, d->cpath); continue; }
        snprintf(de->name, sizeof(de->name), "%s", plain);
        break;
    }
    kmutex_unlock(&c->lock);
    return r;
}

static int c_closedir(void *dpriv)
{
    struct cdir *d = dpriv;
    int r = L(d->c)->closedir(d->lp);
    free(d->cpath);
    free(d);
    return r;
}

static int c_sync(struct mount *m)
{
    struct cfs *c = m->fs;
    return L(c)->sync ? L(c)->sync(c->lower) : 0;
}

static int c_statfs(struct mount *m, struct vfs_statfs *st)
{
    struct cfs *c = m->fs;
    return L(c)->statfs ? L(c)->statfs(c->lower, st) : -ENOSYS;
}

static int c_umount(struct mount *m)
{
    struct cfs *c = m->fs;
    gcfs_close(c->vol);
    for (int i = 0; i < IVC; i++) free(c->ivc[i].path);
    free(c);
    return 0;
}

const struct fs_ops cryptfs_ops = {
    .name = "gocryptfs",
    .open = c_open, .close = c_close, .read = c_read, .write = c_write, .fstat = c_fstat,
    .ftruncate = c_ftruncate, .fsync = c_fsync,
    .stat = c_stat, .unlink = c_unlink, .mkdir = c_mkdir, .rmdir = c_rmdir, .rename = c_rename,
    .symlink = c_symlink, .readlink = c_readlink,
    .opendir = c_opendir, .readdir = c_readdir, .closedir = c_closedir,
    .sync = c_sync, .statfs = c_statfs, .umount = c_umount,
};

void *cryptfs_new(struct mount *lower, const char *cipherdir_in_lower, const uint8_t master[32])
{
    struct cfs *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->vol = gcfs_open(master);
    if (!c->vol) { free(c); return NULL; }
    c->lower = lower;
    snprintf(c->base, sizeof(c->base), "%s", cipherdir_in_lower);
    kmutex_init(&c->lock);
    return c;
}
