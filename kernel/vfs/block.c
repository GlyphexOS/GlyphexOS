/*
 * GlyphexOS - block device registry, MBR partitions and /dev/mmcblk* nodes.
 */
#define LOG_TAG "block"
#include <glyphex/block.h>
#include <glyphex/devfs.h>
#include <glyphex/klog.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define MAX_BLOCKDEVS 8

static struct blockdev devs[MAX_BLOCKDEVS];

static struct blockdev *alloc_dev(void)
{
    for (int i = 0; i < MAX_BLOCKDEVS; i++)
        if (!devs[i].used) {
            memset(&devs[i], 0, sizeof(devs[i]));
            devs[i].used = true;
            return &devs[i];
        }
    return NULL;
}

struct blockdev *blockdev_find(const char *name)
{
    for (int i = 0; i < MAX_BLOCKDEVS; i++)
        if (devs[i].used && !strcmp(devs[i].name, name))
            return &devs[i];
    return NULL;
}

struct blockdev *block_disk(struct blockdev *bd)
{
    while (bd->parent) bd = bd->parent;
    return bd;
}

uint64_t block_abs_lba(struct blockdev *bd, uint64_t lba)
{
    while (bd->parent) {
        lba += bd->offset;
        bd = bd->parent;
    }
    return lba;
}

int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf)
{
    if (lba + count > bd->sectors) {
        LOGE("%s: read past end (lba %llu count %lu, size %llu)", bd->name,
             (unsigned long long)lba, (unsigned long)count, (unsigned long long)bd->sectors);
        return -EIO;
    }
    struct blockdev *disk = block_disk(bd);
    return disk->read(disk, block_abs_lba(bd, lba), count, buf) < 0 ? -EIO : 0;
}

int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf)
{
    if (lba + count > bd->sectors) {
        LOGE("%s: write past end (lba %llu count %lu, size %llu)", bd->name,
             (unsigned long long)lba, (unsigned long)count, (unsigned long long)bd->sectors);
        return -EIO;
    }
    struct blockdev *disk = block_disk(bd);
    if (!disk->write) return -EROFS;
    return disk->write(disk, block_abs_lba(bd, lba), count, buf) < 0 ? -EIO : 0;
}

/* ---- /dev nodes: byte-addressed access with read-modify-write ---- */

static ssize_t bdev_read(void *dev, void *buf, size_t len, off_t off)
{
    struct blockdev *bd = dev;
    uint64_t size = bd->sectors * BLOCK_SECTOR;
    if ((uint64_t)off >= size) return 0;
    if (off + len > size) len = (size_t)(size - off);
    uint8_t *tmp = malloc(BLOCK_SECTOR);
    if (!tmp) return -ENOMEM;
    size_t done = 0;
    while (done < len) {
        uint64_t pos = (uint64_t)off + done;
        uint64_t lba = pos / BLOCK_SECTOR;
        size_t in = (size_t)(pos % BLOCK_SECTOR);
        size_t n = BLOCK_SECTOR - in;
        if (n > len - done) n = len - done;
        if (block_read(bd, lba, 1, tmp) < 0) { free(tmp); return done ? (ssize_t)done : -EIO; }
        memcpy((uint8_t *)buf + done, tmp + in, n);
        done += n;
    }
    free(tmp);
    return (ssize_t)done;
}

static ssize_t bdev_write(void *dev, const void *buf, size_t len, off_t off)
{
    struct blockdev *bd = dev;
    uint64_t size = bd->sectors * BLOCK_SECTOR;
    if ((uint64_t)off >= size) return -ENOSPC;
    if (off + len > size) len = (size_t)(size - off);
    uint8_t *tmp = malloc(BLOCK_SECTOR);
    if (!tmp) return -ENOMEM;
    size_t done = 0;
    while (done < len) {
        uint64_t pos = (uint64_t)off + done;
        uint64_t lba = pos / BLOCK_SECTOR;
        size_t in = (size_t)(pos % BLOCK_SECTOR);
        size_t n = BLOCK_SECTOR - in;
        if (n > len - done) n = len - done;
        if (n != BLOCK_SECTOR && block_read(bd, lba, 1, tmp) < 0) { free(tmp); return -EIO; }
        memcpy(tmp + in, (const uint8_t *)buf + done, n);
        if (block_write(bd, lba, 1, tmp) < 0) { free(tmp); return done ? (ssize_t)done : -EIO; }
        done += n;
    }
    free(tmp);
    return (ssize_t)done;
}

static off_t bdev_size(void *dev)
{
    return (off_t)(((struct blockdev *)dev)->sectors * BLOCK_SECTOR);
}

static const struct dev_ops bdev_ops = { .read = bdev_read, .write = bdev_write, .size = bdev_size };

struct blockdev *blockdev_register_disk(const char *name, uint64_t sectors,
        int (*rd)(struct blockdev *, uint64_t, uint32_t, void *),
        int (*wr)(struct blockdev *, uint64_t, uint32_t, const void *), void *priv)
{
    struct blockdev *bd = alloc_dev();
    if (!bd) return NULL;
    strncpy(bd->name, name, sizeof(bd->name) - 1);
    bd->sectors = sectors;
    bd->read = rd;
    bd->write = wr;
    bd->priv = priv;
    devfs_register(bd->name, DEV_BLOCK, &bdev_ops, bd, 0600);
    LOGI("%s: %llu sectors (%llu MB)", name, (unsigned long long)sectors,
         (unsigned long long)(sectors / 2048));
    return bd;
}

int block_scan_mbr(struct blockdev *disk)
{
    uint8_t *mbr = malloc(BLOCK_SECTOR);
    if (!mbr) return -ENOMEM;
    if (block_read(disk, 0, 1, mbr) < 0) {
        free(mbr);
        LOGE("%s: cannot read MBR", disk->name);
        return -EIO;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        LOGE("%s: no MBR signature (0x%02x%02x)", disk->name, mbr[510], mbr[511]);
        free(mbr);
        return -EINVAL;
    }
    int found = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = mbr + 446 + 16 * i;
        uint8_t type = e[4];
        uint32_t start = (uint32_t)e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;
        uint32_t count = (uint32_t)e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
        if (!type || !count) continue;
        if ((uint64_t)start + count > disk->sectors) {
            LOGW("%s: partition %d extends past the end of the disk, ignored", disk->name, i + 1);
            continue;
        }
        struct blockdev *p = alloc_dev();
        if (!p) break;
        snprintf(p->name, sizeof(p->name), "%.11sp%d", disk->name, (i + 1) & 7);
        p->sectors = count;
        p->offset = start;
        p->parent = disk;
        p->part_type = type;
        devfs_register(p->name, DEV_BLOCK, &bdev_ops, p, 0600);
        LOGI("%s: type 0x%02x, start %lu, %lu sectors (%lu MB)", p->name, type,
             (unsigned long)start, (unsigned long)count, (unsigned long)(count / 2048));
        found++;
    }
    free(mbr);
    return found;
}

/* Grow an MBR partition in place (same start, new length). Refuses if the
 * new end would overlap another partition or pass the end of the disk. */
int block_grow_partition(struct blockdev *part, uint64_t new_count)
{
    struct blockdev *disk = part->parent;
    if (!disk || new_count <= part->sectors || new_count > 0xFFFFFFFFu) return -EINVAL;
    if (part->offset + new_count > disk->sectors) return -ENOSPC;
    uint8_t *mbr = malloc(BLOCK_SECTOR);
    if (!mbr) return -ENOMEM;
    int r = -EIO;
    if (block_read(disk, 0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA) goto out;
    int idx = -1;
    for (int i = 0; i < 4; i++) {
        uint8_t *e = mbr + 446 + 16 * i;
        uint32_t start = (uint32_t)e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;
        uint32_t count = (uint32_t)e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
        if (!e[4] || !count) continue;
        if (start == part->offset && count == part->sectors) { idx = i; continue; }
        if (start < part->offset + new_count && start + count > part->offset) {
            LOGW("%s: cannot grow over partition %d (start %lu)", part->name, i + 1, (unsigned long)start);
            r = -EEXIST;
            goto out;
        }
    }
    if (idx < 0) { r = -ENOENT; goto out; }
    uint8_t *e = mbr + 446 + 16 * idx;
    uint32_t n = (uint32_t)new_count;
    e[12] = (uint8_t)n; e[13] = (uint8_t)(n >> 8); e[14] = (uint8_t)(n >> 16); e[15] = (uint8_t)(n >> 24);
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;                  /* CHS end: "use LBA" */
    if (block_write(disk, 0, 1, mbr) < 0) goto out;
    LOGI("%s: partition grown from %llu to %llu sectors (%llu MB)", part->name,
         (unsigned long long)part->sectors, (unsigned long long)new_count,
         (unsigned long long)(new_count / 2048));
    part->sectors = new_count;
    r = 0;
out:
    free(mbr);
    return r;
}
