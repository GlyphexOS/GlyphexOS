/*
 * GlyphexOS - ext2 filesystem driver.
 */
#ifndef GLYPHEX_EXT2_H
#define GLYPHEX_EXT2_H

#include <stdint.h>
#include <stdbool.h>
#include <glyphex/vfs.h>
#include <glyphex/block.h>

struct ext2_fs;

struct ext2_extent {
    uint64_t lba;          /* absolute sector on the disk */
    uint32_t sectors;
};

extern const struct fs_ops ext2_ops;

/* Open the filesystem on a block device; mount with
 * vfs_mount(path, bd->name, &ext2_ops, fs, ext2_is_readonly(fs)). */
int  ext2_open_fs(struct blockdev *bd, bool want_rw, struct ext2_fs **out);
bool ext2_is_readonly(struct ext2_fs *fs);
int  ext2_map_file(struct ext2_fs *fs, const char *path, struct ext2_extent *runs, int max_runs,
                   uint64_t *size_out);

#endif
