/*
 * GlyphexOS - virtual file system.
 *
 * One Unix-style tree: filesystems are mounted at directories, files are
 * accessed through file descriptors. All functions return >= 0 on success or
 * a negative errno value (-ENOENT, ...). Newlib's POSIX calls (open, read,
 * fopen, mkdir, ...) are routed here by kernel/core/syscalls.c.
 */
#ifndef GLYPHEX_VFS_H
#define GLYPHEX_VFS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>

#define VFS_PATH_MAX   256
#define VFS_NAME_MAX   255
#define VFS_MAX_FDS    64
#define VFS_MAX_MOUNTS 8

struct vfs_dirent {
    uint32_t ino;
    uint8_t  type;           /* DT_REG, DT_DIR, DT_LNK, DT_CHR, DT_BLK */
    char     name[VFS_NAME_MAX + 1];
};

struct vfs_statfs {
    uint64_t block_size;
    uint64_t blocks, blocks_free;
    uint64_t files, files_free;
};

struct mount;

struct fs_ops {
    const char *name;
    /* path arguments are relative to the mount point and start with '/' */
    int     (*open)(struct mount *m, const char *path, int flags, mode_t mode, void **priv);
    int     (*close)(void *priv);
    ssize_t (*read)(void *priv, void *buf, size_t len, off_t off);
    ssize_t (*write)(void *priv, const void *buf, size_t len, off_t off);
    int     (*fstat)(void *priv, struct stat *st);
    int     (*ftruncate)(void *priv, off_t len);
    int     (*fsync)(void *priv);
    int     (*ioctl)(void *priv, unsigned long req, void *arg);
    bool    (*is_stream)(void *priv);              /* char device: ignore offsets */

    int     (*stat)(struct mount *m, const char *path, struct stat *st);
    int     (*unlink)(struct mount *m, const char *path);
    int     (*mkdir)(struct mount *m, const char *path, mode_t mode);
    int     (*rmdir)(struct mount *m, const char *path);
    int     (*rename)(struct mount *m, const char *from, const char *to);
    int     (*symlink)(struct mount *m, const char *target, const char *path);
    int     (*readlink)(struct mount *m, const char *path, char *buf, size_t len);

    int     (*opendir)(struct mount *m, const char *path, void **dpriv);
    int     (*readdir)(void *dpriv, struct vfs_dirent *de);    /* 1 entry, 0 end, <0 error */
    int     (*closedir)(void *dpriv);

    int     (*sync)(struct mount *m);
    int     (*statfs)(struct mount *m, struct vfs_statfs *st);
    int     (*umount)(struct mount *m);
};

struct mount {
    bool                 used;
    char                 path[64];          /* mount point, e.g. "/" or "/dev" */
    char                 source[32];        /* e.g. "/dev/mmcblk0p1" */
    const struct fs_ops *ops;
    void                *fs;                /* filesystem private data */
    bool                 readonly;
};

void vfs_init(void);
int  vfs_mount(const char *path, const char *source, const struct fs_ops *ops, void *fs, bool ro);
int  vfs_umount(const char *path);
const struct mount *vfs_mount_at(int index);          /* for /proc/mounts */

int     vfs_open(const char *path, int flags, mode_t mode);
int     vfs_close(int fd);
ssize_t vfs_read(int fd, void *buf, size_t len);
ssize_t vfs_write(int fd, const void *buf, size_t len);
ssize_t vfs_pread(int fd, void *buf, size_t len, off_t off);
ssize_t vfs_pwrite(int fd, const void *buf, size_t len, off_t off);
off_t   vfs_lseek(int fd, off_t off, int whence);
int     vfs_fstat(int fd, struct stat *st);
int     vfs_ftruncate(int fd, off_t len);
int     vfs_fsync(int fd);
int     vfs_ioctl(int fd, unsigned long req, void *arg);
int     vfs_isatty(int fd);
int     vfs_dup2(int oldfd, int newfd);

int     vfs_stat(const char *path, struct stat *st);
int     vfs_unlink(const char *path);
int     vfs_mkdir(const char *path, mode_t mode);
int     vfs_mkdir_p(const char *path, mode_t mode);
int     vfs_rmdir(const char *path);
int     vfs_rename(const char *from, const char *to);
int     vfs_symlink(const char *target, const char *linkpath);
int     vfs_readlink(const char *path, char *buf, size_t len);
int     vfs_statfs(const char *path, struct vfs_statfs *st);
int     vfs_chdir(const char *path);
const char *vfs_getcwd(void);
int     vfs_sync_all(void);

/* Directory streams (used by opendir/readdir). */
typedef struct vfs_dir vfs_dir_t;
int  vfs_opendir(const char *path, vfs_dir_t **dir);
int  vfs_readdir(vfs_dir_t *dir, struct vfs_dirent *de);
int  vfs_closedir(vfs_dir_t *dir);

/* Convenience helpers. */
ssize_t vfs_read_file(const char *path, void *buf, size_t max);   /* whole small file */
int     vfs_write_file(const char *path, const void *buf, size_t len, bool append);
int     vfs_normalize(const char *in, char *out, size_t outlen);   /* absolute, no . or .. */
int     vfs_remove_tree(const char *path);                          /* rm -r */
void    vfs_set_home_alias(const char *real_home);   /* /home/reader/... -> real_home/... (user.c) */

#endif
