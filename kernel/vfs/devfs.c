/*
 * GlyphexOS - devfs, mounted at /dev.
 */
#define LOG_TAG "devfs"
#include <glyphex/devfs.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>
#include <glyphex/uart.h>

#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>

#define DEVFS_MAX 48

struct devnode {
    char                  name[32];        /* path below /dev, e.g. "input/touch0" */
    int                   kind;
    const struct dev_ops *ops;
    void                 *dev;
    mode_t                perm;
    uint32_t              ino;
};

static struct devnode nodes[DEVFS_MAX];
static int            n_nodes;

int devfs_register(const char *name, int kind, const struct dev_ops *ops, void *dev, mode_t perm)
{
    if (n_nodes >= DEVFS_MAX)
        return -ENOMEM;
    struct devnode *n = &nodes[n_nodes];
    strncpy(n->name, name, sizeof(n->name) - 1);
    n->kind = kind;
    n->ops = ops;
    n->dev = dev;
    n->perm = perm;
    n->ino = (uint32_t)(n_nodes + 2);
    n_nodes++;
    LOGD("registered /dev/%s", name);
    return 0;
}

static struct devnode *find(const char *path)
{
    while (*path == '/') path++;
    for (int i = 0; i < n_nodes; i++)
        if (!strcmp(nodes[i].name, path))
            return &nodes[i];
    return NULL;
}

/* Is "dir" (no leading slash, "" = root) a directory prefix of some node? */
static bool is_dir(const char *dir)
{
    while (*dir == '/') dir++;
    if (!*dir) return true;
    size_t l = strlen(dir);
    for (int i = 0; i < n_nodes; i++)
        if (!strncmp(nodes[i].name, dir, l) && nodes[i].name[l] == '/')
            return true;
    return false;
}

static void fill_stat(struct devnode *n, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_ino = n->ino;
    st->st_mode = (n->kind == DEV_BLOCK ? S_IFBLK : S_IFCHR) | n->perm;
    st->st_nlink = 1;
    st->st_rdev = n->ino;
    if (n->ops->size)
        st->st_size = n->ops->size(n->dev);
    st->st_blksize = 512;
}

static int d_open(struct mount *m, const char *path, int flags, mode_t mode, void **priv)
{
    (void)m; (void)mode;
    struct devnode *n = find(path);
    if (!n)
        return is_dir(path) ? -EISDIR : -ENOENT;
    if (n->ops->open) {
        int r = n->ops->open(n->dev, flags);
        if (r < 0) return r;
    }
    *priv = n;
    return 0;
}

static int d_close(void *priv)
{
    struct devnode *n = priv;
    return n->ops->close ? n->ops->close(n->dev) : 0;
}

static ssize_t d_read(void *priv, void *buf, size_t len, off_t off)
{
    struct devnode *n = priv;
    return n->ops->read ? n->ops->read(n->dev, buf, len, off) : -EINVAL;
}

static ssize_t d_write(void *priv, const void *buf, size_t len, off_t off)
{
    struct devnode *n = priv;
    return n->ops->write ? n->ops->write(n->dev, buf, len, off) : -EINVAL;
}

static int d_fstat(void *priv, struct stat *st)
{
    fill_stat(priv, st);
    return 0;
}

static int d_ioctl(void *priv, unsigned long req, void *arg)
{
    struct devnode *n = priv;
    return n->ops->ioctl ? n->ops->ioctl(n->dev, req, arg) : -ENOTTY;
}

static bool d_is_stream(void *priv)
{
    return ((struct devnode *)priv)->kind == DEV_CHAR;
}

static int d_stat(struct mount *m, const char *path, struct stat *st)
{
    (void)m;
    struct devnode *n = find(path);
    if (n) {
        fill_stat(n, st);
        return 0;
    }
    if (is_dir(path)) {
        memset(st, 0, sizeof(*st));
        st->st_mode = S_IFDIR | 0755;
        st->st_nlink = 2;
        return 0;
    }
    return -ENOENT;
}

struct ddir {
    char prefix[32];
    int  idx;
    char seen[DEVFS_MAX][32];
    int  nseen;
};

static int d_opendir(struct mount *m, const char *path, void **dpriv)
{
    (void)m;
    while (*path == '/') path++;
    if (!is_dir(path)) return find(path) ? -ENOTDIR : -ENOENT;
    struct ddir *d = calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;
    if (*path) {
        strncpy(d->prefix, path, sizeof(d->prefix) - 2);
        strcat(d->prefix, "/");
    }
    *dpriv = d;
    return 0;
}

static int d_readdir(void *dpriv, struct vfs_dirent *de)
{
    struct ddir *d = dpriv;
    size_t pl = strlen(d->prefix);
    while (d->idx < n_nodes) {
        struct devnode *n = &nodes[d->idx++];
        if (strncmp(n->name, d->prefix, pl)) continue;
        const char *rest = n->name + pl;
        const char *slash = strchr(rest, '/');
        char name[32];
        size_t l = slash ? (size_t)(slash - rest) : strlen(rest);
        memcpy(name, rest, l);
        name[l] = '\0';
        bool dup = false;
        for (int i = 0; i < d->nseen; i++)
            if (!strcmp(d->seen[i], name)) dup = true;
        if (dup) continue;
        strcpy(d->seen[d->nseen++], name);
        strcpy(de->name, name);
        de->ino = n->ino;
        de->type = slash ? DT_DIR : (n->kind == DEV_BLOCK ? DT_BLK : DT_CHR);
        return 1;
    }
    return 0;
}

static int d_closedir(void *dpriv)
{
    free(dpriv);
    return 0;
}

const struct fs_ops devfs_ops = {
    .name = "devfs",
    .open = d_open, .close = d_close, .read = d_read, .write = d_write,
    .fstat = d_fstat, .ioctl = d_ioctl, .is_stream = d_is_stream,
    .stat = d_stat, .opendir = d_opendir, .readdir = d_readdir, .closedir = d_closedir,
};

/* ---------------------------------------------------------------- basic nodes */

static ssize_t null_read(void *d, void *b, size_t l, off_t o)  { (void)d; (void)b; (void)l; (void)o; return 0; }
static ssize_t null_write(void *d, const void *b, size_t l, off_t o) { (void)d; (void)b; (void)o; return (ssize_t)l; }
static ssize_t zero_read(void *d, void *b, size_t l, off_t o)  { (void)d; (void)o; memset(b, 0, l); return (ssize_t)l; }

/* /dev/console: writes go to the kernel log (and so to UART and the log
 * file); reads come from the UART. */
static ssize_t console_write(void *d, const void *b, size_t l, off_t o)
{
    (void)d; (void)o;
    static char linebuf[256];
    static size_t used;
    const char *s = b;
    for (size_t i = 0; i < l; i++) {
        if (s[i] == '\n' || used == sizeof(linebuf) - 1) {
            linebuf[used] = '\0';
            klog(KLOG_INFO, "console", "%s", linebuf);
            used = 0;
            if (s[i] == '\n') continue;
        }
        linebuf[used++] = s[i];
    }
    return (ssize_t)l;
}

static ssize_t console_read(void *d, void *b, size_t l, off_t o)
{
    (void)d; (void)o;
    size_t n = 0;
    char *p = b;
    while (n < l) {
        int c = uart_getc();
        if (c < 0) break;
        p[n++] = (char)c;
    }
    return (ssize_t)n;
}

struct kmsg_reader { uint64_t pos; };

static int kmsg_open(void *d, int flags) { (void)d; (void)flags; return 0; }

/* Reading /dev/kmsg returns the whole log ring from the start each time it
 * is read at offset 0 (offset-based, like a regular file snapshot). */
static ssize_t kmsg_read(void *d, void *b, size_t l, off_t o)
{
    (void)d;
    uint64_t total = klog_total_bytes();
    const char *ring; size_t size; uint64_t t;
    klog_ring(&ring, &size, &t);
    uint64_t start = total > size ? total - size : 0;
    uint64_t pos = start + (uint64_t)o;
    return (ssize_t)klog_read(&pos, b, l);
}

static const struct dev_ops null_ops    = { .read = null_read, .write = null_write };
static const struct dev_ops zero_ops    = { .read = zero_read, .write = null_write };
static const struct dev_ops console_ops = { .read = console_read, .write = console_write };
static const struct dev_ops kmsg_ops    = { .open = kmsg_open, .read = kmsg_read };

void devfs_init(void)
{
    devfs_register("console", DEV_CHAR, &console_ops, NULL, 0600);
    devfs_register("null", DEV_CHAR, &null_ops, NULL, 0666);
    devfs_register("zero", DEV_CHAR, &zero_ops, NULL, 0666);
    devfs_register("kmsg", DEV_BLOCK, &kmsg_ops, NULL, 0644);  /* offset-addressed */
}
