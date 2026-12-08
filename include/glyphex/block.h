/*
 * GlyphexOS - block devices and partitions.
 */
#ifndef GLYPHEX_BLOCK_H
#define GLYPHEX_BLOCK_H

#include <stdint.h>
#include <stdbool.h>

#define BLOCK_SECTOR 512

struct blockdev {
    char      name[16];            /* "mmcblk0", "mmcblk0p1" */
    uint64_t  sectors;
    uint64_t  offset;              /* first sector on the parent device */
    struct blockdev *parent;       /* NULL for whole disks */
    int     (*read)(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf);
    int     (*write)(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf);
    void     *priv;
    uint8_t   part_type;           /* MBR type for partitions */
    bool      used;
};

struct blockdev *blockdev_register_disk(const char *name, uint64_t sectors,
        int (*rd)(struct blockdev *, uint64_t, uint32_t, void *),
        int (*wr)(struct blockdev *, uint64_t, uint32_t, const void *), void *priv);
struct blockdev *blockdev_find(const char *name);
int  block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf);
int  block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf);

/* Read the MBR and register partitions "<disk>p1".."<disk>p4"; returns the
 * number of partitions found or < 0. Also creates /dev nodes. */
int  block_scan_mbr(struct blockdev *disk);

/* Grow an MBR partition in place (same start); updates the MBR and bd. */
int  block_grow_partition(struct blockdev *part, uint64_t new_count);

/* Translate a partition-relative sector to an absolute disk sector. */
uint64_t block_abs_lba(struct blockdev *bd, uint64_t lba);
struct blockdev *block_disk(struct blockdev *bd);

#endif
