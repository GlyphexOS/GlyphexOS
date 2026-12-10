/*
 * GlyphexOS - virtual file system core: mounts, path resolution, descriptors.
 */
#define LOG_TAG "vfs"
#include <glyphex/vfs.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

struct vfs_file {
    bool          used;
    struct mount *mnt;
    void         *priv;
    off_t         off;
    int           flags;
    bool          stream;
};

struct vfs_dir {
    struct mount *mnt;
    void         *priv;
};

static struct mount    mounts[VFS_MAX_MOUNTS];
static struct vfs_file files[VFS_MAX_FDS];
static char            cwd[VFS_PATH_MAX] = "/";
static kmutex_t        vfs_lock;

void vfs_init(void)
{
    kmutex_init(&vfs_lock);
    memset(mounts, 0, sizeof(mounts));
    memset(files, 0, sizeof(files));
}

/* ------------------------------------------------------------ paths */

static char home_alias[96];       /* "" or the real home when it is not /home/reader */

int vfs_normalize(const char *in, char *out, size_t outlen)
{
    char tmp[VFS_PATH_MAX * 2];
    if (!in || !*in)
        return -ENOENT;
    if (in[0] == '/') {
        if (strlen(in) >= sizeof(tmp)) return -ENAMETOOLONG;
        strcpy(tmp, in);
    } else {
        if (strlen(cwd) + 1 + strlen(in) >= sizeof(tmp)) return -ENAMETOOLONG;
        strcpy(tmp, cwd);
        strcat(tmp, "/");
        strcat(tmp, in);
    }

    /* Split into components, resolving "." and "..". */
    const char *comp[64];
    size_t clen[64];
    int n = 0;
    const char *p = tmp;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t l = (size_t)(p - s);
        if (l == 1 && s[0] == '.')
            continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (n > 0) n--;
            continue;
        }
        if (l > VFS_NAME_MAX) return -ENAMETOOLONG;
        if (n == 64) return -ENAMETOOLONG;
        comp[n] = s;
        clen[n] = l;
        n++;
    }
    size_t pos = 0;
    if (n == 0) {
        if (outlen < 2) return -ENAMETOOLONG;
        strcpy(out, "/");
        return 0;
    }
    for (int i = 0; i < n; i++) {
        if (pos + 1 + clen[i] + 1 > outlen) return -ENAMETOOLONG;
        out[pos++] = '/';
        memcpy(out + pos, comp[i], clen[i]);
        pos += clen[i];
    }
    out[pos] = '\0';
    /* The user's home is /home/<name> (chosen at the first start). Paths
     * written for the default /home/reader (third-party packages, older
     * data) are mapped to it, so nothing breaks when the name is not "reader". */
    if (home_alias[0] && !strncmp(out, "/home/reader", 12) && (out[12] == '/' || !out[12])) {
        size_t al = strlen(home_alias), rest = strlen(out + 12);
        if (al + rest + 1 > outlen) return -ENAMETOOLONG;
        memmove(out + al, out + 12, rest + 1);
        memcpy(out, home_alias, al);
    }
    return 0;
}

void vfs_set_home_alias(const char *home)
{
    if (!home || !strcmp(home, "/home/reader")) home_alias[0] = 0;
    else ksnprintf(home_alias, sizeof(home_alias), "%s", home);
}

/* Find the mount for an absolute normalized path; *rel gets the path inside it. */
static struct mount *resolve(const char *abs, const char **rel)
{
    struct mount *best = NULL;
    size_t best_len = 0;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct mount *m = &mounts[i];
        if (!m->used) continue;
        size_t l = strlen(m->path);
        if (l == 1) {                           /* "/" matches everything */
            if (!best) { best = m; best_len = 0; }
            continue;
        }
        if (!strncmp(abs, m->path, l) && (abs[l] == '/' || abs[l] == '\0') && l > best_len) {
            best = m;
            best_len = l;
        }
    }
    if (best)
        *rel = abs[best_len] ? abs + best_len : "/";
    return best;
}

#define RESOLVE_OR_FAIL(path, absbuf, m, rel)                    \
    char absbuf[VFS_PATH_MAX];                                   \
    int __r = vfs_normalize(path, absbuf, sizeof(absbuf));       \
    if (__r < 0) return __r;                                     \
    const char *rel;                                             \
    struct mount *m = resolve(absbuf, &rel);                     \
    if (!m) return -ENOENT;

/* ------------------------------------------------------------ mounts */

int vfs_mount(const char *path, const char *source, const struct fs_ops *ops, void *fs, bool ro)
{
    char abs[VFS_PATH_MAX];
    int r = vfs_normalize(path, abs, sizeof(abs));
    if (r < 0) return r;
    kmutex_lock(&vfs_lock);
    for (int i = 0; i < VFS_MAX_MOUNTS; i++)
        if (mounts[i].used && !strcmp(mounts[i].path, abs)) {
            kmutex_unlock(&vfs_lock);
            return -EBUSY;
        }
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!mounts[i].used) {
            struct mount *m = &mounts[i];
            if (strlen(abs) >= sizeof(m->path)) { kmutex_unlock(&vfs_lock); return -ENAMETOOLONG; }
            memcpy(m->path, abs, strlen(abs) + 1);
            strncpy(m->source, source ? source : "none", sizeof(m->source) - 1);
            m->ops = ops;
            m->fs = fs;
            m->readonly = ro;
            m->used = true;
            kmutex_unlock(&vfs_lock);
            LOGI("mounted %s on %s type %s (%s)", m->source, m->path, ops->name, ro ? "ro" : "rw");
            return 0;
        }
    }
    kmutex_unlock(&vfs_lock);
    return -ENOMEM;
}

int vfs_umount(const char *path)
{
    char abs[VFS_PATH_MAX];
    int r = vfs_normalize(path, abs, sizeof(abs));
    if (r < 0) return r;
    kmutex_lock(&vfs_lock);
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct mount *m = &mounts[i];
        if (!m->used || strcmp(m->path, abs)) continue;
        for (int f = 0; f < VFS_MAX_FDS; f++)
            if (files[f].used && files[f].mnt == m) {
                kmutex_unlock(&vfs_lock);
                return -EBUSY;
            }
        if (m->ops->umount) m->ops->umount(m);
        m->used = false;
        kmutex_unlock(&vfs_lock);
        LOGI("unmounted %s", abs);
        return 0;
    }
    kmutex_unlock(&vfs_lock);
    return -EINVAL;
}

const struct mount *vfs_mount_at(int index)
{
    int k = 0;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++)
        if (mounts[i].used && k++ == index)
            return &mounts[i];
    return NULL;
}

int vfs_sync_all(void)
{
    int err = 0;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++)
        if (mounts[i].used && mounts[i].ops->sync) {
            int r = mounts[i].ops->sync(&mounts[i]);
            if (r < 0) err = r;
        }
    return err;
}

/* ------------------------------------------------------------ descriptors */

static struct vfs_file *getf(int fd)
{
    if (fd < 0 || fd >= VFS_MAX_FDS || !files[fd].used)
        return NULL;
    return &files[fd];
}

int vfs_open(const char *path, int flags, mode_t mode)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (!m->ops->open) return -ENOSYS;
    if (m->readonly && ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC))))
        return -EROFS;

    kmutex_lock(&vfs_lock);
    int fd = -1;
    for (int i = 0; i < VFS_MAX_FDS; i++)
        if (!files[i].used) { fd = i; break; }
    if (fd < 0) {
        kmutex_unlock(&vfs_lock);
        return -EMFILE;
    }
    files[fd].used = true;          /* reserve */
    kmutex_unlock(&vfs_lock);

    void *priv = NULL;
    int r = m->ops->open(m, rel, flags, mode, &priv);
    if (r < 0) {
        files[fd].used = false;
        return r;
    }
    files[fd].mnt = m;
    files[fd].priv = priv;
    files[fd].off = 0;
    files[fd].flags = flags;
    files[fd].stream = m->ops->is_stream ? m->ops->is_stream(priv) : false;
    if (flags & O_APPEND) {
        struct stat st;
        if (m->ops->fstat && m->ops->fstat(priv, &st) == 0)
            files[fd].off = st.st_size;
    }
    return fd;
}

int vfs_close(int fd)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    int r = f->mnt->ops->close ? f->mnt->ops->close(f->priv) : 0;
    f->used = false;
    return r;
}

ssize_t vfs_pread(int fd, void *buf, size_t len, off_t off)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    if (!f->mnt->ops->read) return -EINVAL;
    return f->mnt->ops->read(f->priv, buf, len, off);
}

ssize_t vfs_pwrite(int fd, const void *buf, size_t len, off_t off)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (!f->mnt->ops->write) return -EINVAL;
    return f->mnt->ops->write(f->priv, buf, len, off);
}

ssize_t vfs_read(int fd, void *buf, size_t len)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    ssize_t r = vfs_pread(fd, buf, len, f->stream ? 0 : f->off);
    if (r > 0 && !f->stream) f->off += r;
    return r;
}

ssize_t vfs_write(int fd, const void *buf, size_t len)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_APPEND) && !f->stream) {
        struct stat st;
        if (f->mnt->ops->fstat && f->mnt->ops->fstat(f->priv, &st) == 0)
            f->off = st.st_size;
    }
    ssize_t r = vfs_pwrite(fd, buf, len, f->stream ? 0 : f->off);
    if (r > 0 && !f->stream) f->off += r;
    return r;
}

off_t vfs_lseek(int fd, off_t off, int whence)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if (f->stream) return -ESPIPE;
    off_t base = 0;
    if (whence == SEEK_CUR) base = f->off;
    else if (whence == SEEK_END) {
        struct stat st;
        int r = vfs_fstat(fd, &st);
        if (r < 0) return r;
        base = st.st_size;
    } else if (whence != SEEK_SET) return -EINVAL;
    if (base + off < 0) return -EINVAL;
    f->off = base + off;
    return f->off;
}

int vfs_fstat(int fd, struct stat *st)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if (!f->mnt->ops->fstat) return -ENOSYS;
    memset(st, 0, sizeof(*st));
    return f->mnt->ops->fstat(f->priv, st);
}

int vfs_ftruncate(int fd, off_t len)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    if (!f->mnt->ops->ftruncate) return -EINVAL;
    return f->mnt->ops->ftruncate(f->priv, len);
}

int vfs_fsync(int fd)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    return f->mnt->ops->fsync ? f->mnt->ops->fsync(f->priv) : 0;
}

int vfs_ioctl(int fd, unsigned long req, void *arg)
{
    struct vfs_file *f = getf(fd);
    if (!f) return -EBADF;
    return f->mnt->ops->ioctl ? f->mnt->ops->ioctl(f->priv, req, arg) : -ENOTTY;
}

int vfs_isatty(int fd)
{
    struct vfs_file *f = getf(fd);
    if (!f) return 0;
    struct stat st;
    return (f->mnt->ops->fstat && f->mnt->ops->fstat(f->priv, &st) == 0 && S_ISCHR(st.st_mode)) ? 1 : 0;
}

int vfs_dup2(int oldfd, int newfd)
{
    struct vfs_file *f = getf(oldfd);
    if (!f || newfd < 0 || newfd >= VFS_MAX_FDS) return -EBADF;
    if (oldfd == newfd) return newfd;
    if (files[newfd].used) vfs_close(newfd);
    /* Re-open the same object: descriptors do not share state in this simple
     * implementation, which is fine for the console/log streams it is used for. */
    files[newfd] = *f;
    return newfd;
}

/* ------------------------------------------------------------ namespace ops */

int vfs_stat(const char *path, struct stat *st)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (!m->ops->stat) return -ENOSYS;
    memset(st, 0, sizeof(*st));
    return m->ops->stat(m, rel, st);
}

int vfs_unlink(const char *path)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (m->readonly) return -EROFS;
    return m->ops->unlink ? m->ops->unlink(m, rel) : -EPERM;
}

int vfs_mkdir(const char *path, mode_t mode)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (m->readonly) return -EROFS;
    return m->ops->mkdir ? m->ops->mkdir(m, rel, mode) : -EPERM;
}

int vfs_mkdir_p(const char *path, mode_t mode)
{
    char abs[VFS_PATH_MAX];
    int r = vfs_normalize(path, abs, sizeof(abs));
    if (r < 0) return r;
    for (char *p = abs + 1; ; p++) {
        if (*p == '/' || *p == '\0') {
            char c = *p;
            *p = '\0';
            struct stat st;
            if (vfs_stat(abs, &st) < 0) {
                r = vfs_mkdir(abs, mode);
                if (r < 0 && r != -EEXIST) return r;
            } else if (!S_ISDIR(st.st_mode)) {
                return -ENOTDIR;
            }
            *p = c;
            if (!c) break;
        }
    }
    return 0;
}

int vfs_rmdir(const char *path)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (m->readonly) return -EROFS;
    return m->ops->rmdir ? m->ops->rmdir(m, rel) : -EPERM;
}

int vfs_rename(const char *from, const char *to)
{
    char a1[VFS_PATH_MAX], a2[VFS_PATH_MAX];
    int r = vfs_normalize(from, a1, sizeof(a1));
    if (r < 0) return r;
    r = vfs_normalize(to, a2, sizeof(a2));
    if (r < 0) return r;
    const char *r1, *r2;
    struct mount *m1 = resolve(a1, &r1), *m2 = resolve(a2, &r2);
    if (!m1 || !m2) return -ENOENT;
    if (m1 != m2) return -EXDEV;
    if (m1->readonly) return -EROFS;
    return m1->ops->rename ? m1->ops->rename(m1, r1, r2) : -EPERM;
}

int vfs_symlink(const char *target, const char *linkpath)
{
    RESOLVE_OR_FAIL(linkpath, abs, m, rel);
    if (m->readonly) return -EROFS;
    return m->ops->symlink ? m->ops->symlink(m, target, rel) : -EPERM;
}

int vfs_readlink(const char *path, char *buf, size_t len)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    return m->ops->readlink ? m->ops->readlink(m, rel, buf, len) : -EINVAL;
}

int vfs_statfs(const char *path, struct vfs_statfs *st)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    (void)rel;
    memset(st, 0, sizeof(*st));
    return m->ops->statfs ? m->ops->statfs(m, st) : -ENOSYS;
}

int vfs_chdir(const char *path)
{
    char abs[VFS_PATH_MAX];
    int r = vfs_normalize(path, abs, sizeof(abs));
    if (r < 0) return r;
    struct stat st;
    r = vfs_stat(abs, &st);
    if (r < 0) return r;
    if (!S_ISDIR(st.st_mode)) return -ENOTDIR;
    strcpy(cwd, abs);
    return 0;
}

const char *vfs_getcwd(void)
{
    return cwd;
}

/* ------------------------------------------------------------ directories */

int vfs_opendir(const char *path, vfs_dir_t **out)
{
    RESOLVE_OR_FAIL(path, abs, m, rel);
    if (!m->ops->opendir) return -ENOTDIR;
    vfs_dir_t *d = malloc(sizeof(*d));
    if (!d) return -ENOMEM;
    d->mnt = m;
    int r = m->ops->opendir(m, rel, &d->priv);
    if (r < 0) {
        free(d);
        return r;
    }
    *out = d;
    return 0;
}

int vfs_readdir(vfs_dir_t *d, struct vfs_dirent *de)
{
    return d->mnt->ops->readdir(d->priv, de);
}

int vfs_closedir(vfs_dir_t *d)
{
    int r = d->mnt->ops->closedir ? d->mnt->ops->closedir(d->priv) : 0;
    free(d);
    return r;
}

/* ------------------------------------------------------------ helpers */

ssize_t vfs_read_file(const char *path, void *buf, size_t max)
{
    int fd = vfs_open(path, O_RDONLY, 0);
    if (fd < 0) return fd;
    size_t total = 0;
    while (total < max) {
        ssize_t r = vfs_read(fd, (char *)buf + total, max - total);
        if (r < 0) { vfs_close(fd); return r; }
        if (r == 0) break;
        total += (size_t)r;
    }
    vfs_close(fd);
    return (ssize_t)total;
}

int vfs_write_file(const char *path, const void *buf, size_t len, bool append)
{
    int fd = vfs_open(path, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) return fd;
    ssize_t w = vfs_write(fd, buf, len);
    vfs_close(fd);
    if (w < 0) return (int)w;
    return w == (ssize_t)len ? 0 : -EIO;
}

/* rm -r: a file, or a directory with everything in it. 0, or the first error. */
int vfs_remove_tree(const char *path)
{
    struct stat st;
    if (vfs_stat(path, &st) < 0) return 0;               /* nothing there */
    if (!S_ISDIR(st.st_mode)) return vfs_unlink(path);
    vfs_dir_t *d;
    int r = vfs_opendir(path, &d);
    if (r < 0) return r;
    struct vfs_dirent de;
    char *child = malloc(VFS_PATH_MAX);
    if (!child) { vfs_closedir(d); return -ENOMEM; }
    int first_err = 0;
    while (vfs_readdir(d, &de) > 0) {
        if (!strcmp(de.name, ".") || !strcmp(de.name, "..")) continue;
        ksnprintf(child, VFS_PATH_MAX, "%s/%s", path, de.name);
        int e = vfs_remove_tree(child);
        if (e < 0 && !first_err) first_err = e;
    }
    vfs_closedir(d);
    free(child);
    int e = vfs_rmdir(path);
    return first_err ? first_err : e;
}

