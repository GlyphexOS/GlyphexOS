/*
 * GlyphexOS - /dev: device files.
 */
#ifndef GLYPHEX_DEVFS_H
#define GLYPHEX_DEVFS_H

#include <glyphex/vfs.h>

struct dev_ops {
    int     (*open)(void *dev, int flags);
    int     (*close)(void *dev);
    ssize_t (*read)(void *dev, void *buf, size_t len, off_t off);
    ssize_t (*write)(void *dev, const void *buf, size_t len, off_t off);
    int     (*ioctl)(void *dev, unsigned long req, void *arg);
    off_t   (*size)(void *dev);                 /* block devices: size in bytes */
};

#define DEV_CHAR   1
#define DEV_BLOCK  2

/* Register a device node, e.g. devfs_register("input/touch0", DEV_CHAR, ...). */
int devfs_register(const char *name, int kind, const struct dev_ops *ops, void *dev, mode_t perm);

extern const struct fs_ops devfs_ops;
void devfs_init(void);          /* registers console, null, zero, kmsg */

#endif
