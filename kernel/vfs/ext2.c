/*
 * GlyphexOS - ext2 filesystem (read/write).
 *
 * Supports revision 0/1 ext2 with the "filetype" and "sparse_super" /
 * "large_file" features: regular files, directories, symlinks, direct and
 * indirect blocks. All metadata is written through to the card immediately,
 * so an unexpected power loss leaves at most the last operation incomplete.
 * Filesystems with unknown incompatible features are refused; unknown
 * read-only-compatible features force a read-only mount.
 *
 * The code is also compiled on the host by tools/tests (checked with e2fsck).
 */
#define LOG_TAG "ext2"
#include <glyphex/vfs.h>
#include <glyphex/block.h>
#include <glyphex/kernel.h>
#include <glyphex/klog.h>
#include <glyphex/time.h>
#include <glyphex/ext2.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>

/* ------------------------------------------------------------ on-disk */

#define EXT2_MAGIC          0xEF53
#define EXT2_ROOT_INO       2
#define EXT2_VALID_FS       1
#define EXT2_ERROR_FS       2

#define INCOMPAT_FILETYPE   0x0002
#define RO_COMPAT_SPARSE    0x0001
#define RO_COMPAT_LARGEFILE 0x0002
#define SUPPORTED_INCOMPAT  (INCOMPAT_FILETYPE)
#define SUPPORTED_RO_COMPAT (RO_COMPAT_SPARSE | RO_COMPAT_LARGEFILE)

#define EXT2_INDEX_FL       0x00001000

#define FT_UNKNOWN 0
#define FT_REG     1
#define FT_DIR     2
#define FT_CHR     3
#define FT_BLK     4
#define FT_FIFO    5
#define FT_SOCK    6
#define FT_LNK     7

struct ext2_sb {
    uint32_t s_inodes_count, s_blocks_count, s_r_blocks_count, s_free_blocks_count;
    uint32_t s_free_inodes_count, s_first_data_block, s_log_block_size, s_log_frag_size;
    uint32_t s_blocks_per_group, s_frags_per_group, s_inodes_per_group, s_mtime, s_wtime;
    uint16_t s_mnt_count;
    int16_t  s_max_mnt_count;
    uint16_t s_magic, s_state, s_errors, s_minor_rev_level;
    uint32_t s_lastcheck, s_checkinterval, s_creator_os, s_rev_level;
    uint16_t s_def_resuid, s_def_resgid;
    uint32_t s_first_ino;
    uint16_t s_inode_size, s_block_group_nr;
    uint32_t s_feature_compat, s_feature_incompat, s_feature_ro_compat;
    uint8_t  s_uuid[16];
    char     s_volume_name[16];
    char     s_last_mounted[64];
    uint8_t  rest[1024 - 200];
} __attribute__((packed));

struct ext2_gd {
    uint32_t bg_block_bitmap, bg_inode_bitmap, bg_inode_table;
    uint16_t bg_free_blocks_count, bg_free_inodes_count, bg_used_dirs_count, bg_pad;
    uint8_t  bg_reserved[12];
} __attribute__((packed));

struct ext2_inode {
    uint16_t i_mode, i_uid;
    uint32_t i_size, i_atime, i_ctime, i_mtime, i_dtime;
    uint16_t i_gid, i_links_count;
    uint32_t i_blocks, i_flags, i_osd1;
    uint32_t i_block[15];
    uint32_t i_generation, i_file_acl, i_size_high, i_faddr;
    uint8_t  i_osd2[12];
};                                  /* naturally aligned, no packing needed */

_Static_assert(sizeof(struct ext2_sb) == 1024, "superblock layout");
_Static_assert(sizeof(struct ext2_gd) == 32, "group descriptor layout");
_Static_assert(sizeof(struct ext2_inode) == 128, "inode layout");

struct ext2_dirent {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t  name_len, file_type;
    char     name[];
} __attribute__((packed));

/* ------------------------------------------------------------ in-memory */

#define CACHE_BLOCKS 64

struct cblock {
    uint32_t blk;
    uint32_t lru;
    bool     valid;
    uint8_t *data;
};

struct ext2_fs {
    struct blockdev *bd;
    struct ext2_sb   sb;
    struct ext2_gd  *gd;
    uint32_t         ngroups;
    uint32_t         bsize;          /* bytes */
    uint32_t         spb;            /* sectors per block */
    uint32_t         ptrs;           /* block pointers per block */
    uint32_t         isize;          /* inode size */
    uint32_t         gdt_block;
    bool             readonly;
    bool             filetype;
    kmutex_t         lock;
    struct cblock    cache[CACHE_BLOCKS];
    uint32_t         lru_clock;
    uint8_t         *scratch;        /* one block, for zeroing / temp */
    uint32_t         n_reads, n_writes, n_hits;
};

struct ext2_file {
    struct ext2_fs *fs;
    uint32_t        ino;
};

struct ext2_dir {
    struct ext2_fs *fs;
    uint32_t        ino;
    uint64_t        pos;
};

/* ------------------------------------------------------------ block I/O */

static int dev_read(struct ext2_fs *fs, uint32_t blk, void *buf)
{
    fs->n_reads++;
    return block_read(fs->bd, (uint64_t)blk * fs->spb, fs->spb, buf);
}

static int dev_write(struct ext2_fs *fs, uint32_t blk, const void *buf)
{
    if (fs->readonly) return -EROFS;
    fs->n_writes++;
    return block_write(fs->bd, (uint64_t)blk * fs->spb, fs->spb, buf);
}

static struct cblock *cache_get(struct ext2_fs *fs, uint32_t blk, bool read)
{
    struct cblock *victim = NULL;
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        struct cblock *c = &fs->cache[i];
        if (c->valid && c->blk == blk) {
            c->lru = ++fs->lru_clock;
            fs->n_hits++;
            return c;
        }
        if (!victim || !c->valid || (victim->valid && c->lru < victim->lru))
            victim = c;
    }
    if (!victim->data) {
        victim->data = malloc(fs->bsize);
        if (!victim->data) return NULL;
    }
    victim->valid = false;
    if (read && dev_read(fs, blk, victim->data) < 0)
        return NULL;
    victim->blk = blk;
    victim->valid = true;
    victim->lru = ++fs->lru_clock;
    return victim;
}

/* Read a block through the cache; returns a pointer valid until the next
 * cache operation. */
static uint8_t *bread(struct ext2_fs *fs, uint32_t blk)
{
    if (blk == 0 || blk >= fs->sb.s_blocks_count) {
        LOGE("bread: block %lu out of range", (unsigned long)blk);
        return NULL;
    }
    struct cblock *c = cache_get(fs, blk, true);
    return c ? c->data : NULL;
}

/* Write a full block (through the cache). */
static int bwrite(struct ext2_fs *fs, uint32_t blk, const void *data)
{
    if (blk == 0 || blk >= fs->sb.s_blocks_count) {
        LOGE("bwrite: block %lu out of range", (unsigned long)blk);
        return -EIO;
    }
    struct cblock *c = cache_get(fs, blk, false);
    if (!c) return -ENOMEM;
    if (c->data != data)
        memcpy(c->data, data, fs->bsize);
    int r = dev_write(fs, blk, c->data);
    if (r < 0) c->valid = false;
    return r;
}

/* ------------------------------------------------------------ metadata */

static uint32_t now(void)
{
    return (uint32_t)time_wallclock();
}

static int write_super(struct ext2_fs *fs)
{
    if (fs->readonly) return 0;
    fs->sb.s_wtime = now();
    /* The superblock lives at byte 1024 = sectors 2 and 3. */
    return block_write(fs->bd, 2, 2, &fs->sb);
}

static int write_gd(struct ext2_fs *fs, uint32_t g)
{
    if (fs->readonly) return 0;
    uint32_t byte = g * sizeof(struct ext2_gd);
    uint32_t sector_in_gdt = byte / BLOCK_SECTOR;
    uint64_t lba = (uint64_t)fs->gdt_block * fs->spb + sector_in_gdt;
    const uint8_t *src = (const uint8_t *)fs->gd + sector_in_gdt * BLOCK_SECTOR;
    /* The in-memory GDT is padded to whole sectors (see mount). */
    return block_write(fs->bd, lba, 1, src);
}

static int read_inode(struct ext2_fs *fs, uint32_t ino, struct ext2_inode *out)
{
    if (ino < 1 || ino > fs->sb.s_inodes_count) return -EINVAL;
    uint32_t g = (ino - 1) / fs->sb.s_inodes_per_group;
    uint32_t idx = (ino - 1) % fs->sb.s_inodes_per_group;
    uint32_t off = idx * fs->isize;
    uint8_t *b = bread(fs, fs->gd[g].bg_inode_table + off / fs->bsize);
    if (!b) return -EIO;
    memcpy(out, b + off % fs->bsize, sizeof(*out));
    return 0;
}

static int write_inode_ex(struct ext2_fs *fs, uint32_t ino, const struct ext2_inode *in, bool fresh)
{
    if (ino < 1 || ino > fs->sb.s_inodes_count) return -EINVAL;
    uint32_t g = (ino - 1) / fs->sb.s_inodes_per_group;
    uint32_t idx = (ino - 1) % fs->sb.s_inodes_per_group;
    uint32_t off = idx * fs->isize;
    uint32_t blk = fs->gd[g].bg_inode_table + off / fs->bsize;
    uint8_t *b = bread(fs, blk);
    if (!b) return -EIO;
    if (fresh)                                   /* new inode: clear the whole slot */
        memset(b + off % fs->bsize, 0, fs->isize);
    memcpy(b + off % fs->bsize, in, sizeof(*in));
    return bwrite(fs, blk, b);
}

static int write_inode(struct ext2_fs *fs, uint32_t ino, const struct ext2_inode *in)
{
    return write_inode_ex(fs, ino, in, false);
}

static uint64_t inode_size(const struct ext2_inode *in)
{
    uint64_t s = in->i_size;
    if ((in->i_mode & S_IFMT) == S_IFREG)
        s |= (uint64_t)in->i_size_high << 32;
    return s;
}

static void set_inode_size(struct ext2_fs *fs, struct ext2_inode *in, uint64_t s)
{
    in->i_size = (uint32_t)s;
    if ((in->i_mode & S_IFMT) == S_IFREG) {
        in->i_size_high = (uint32_t)(s >> 32);
        if (s > 0x7FFFFFFFu && !(fs->sb.s_feature_ro_compat & RO_COMPAT_LARGEFILE)) {
            fs->sb.s_feature_ro_compat |= RO_COMPAT_LARGEFILE;
            write_super(fs);
        }
    }
}

/* ------------------------------------------------------------ allocation */

static uint32_t group_first_block(struct ext2_fs *fs, uint32_t g)
{
    return fs->sb.s_first_data_block + g * fs->sb.s_blocks_per_group;
}

static uint32_t alloc_block(struct ext2_fs *fs, uint32_t goal_group)
{
    if (fs->sb.s_free_blocks_count == 0) return 0;
    for (uint32_t k = 0; k < fs->ngroups; k++) {
        uint32_t g = (goal_group + k) % fs->ngroups;
        if (fs->gd[g].bg_free_blocks_count == 0) continue;
        uint8_t *bm = bread(fs, fs->gd[g].bg_block_bitmap);
        if (!bm) return 0;
        uint32_t first = group_first_block(fs, g);
        uint32_t n = fs->sb.s_blocks_per_group;
        if (first + n > fs->sb.s_blocks_count) n = fs->sb.s_blocks_count - first;
        for (uint32_t i = 0; i < n; i++) {
            if (bm[i / 8] == 0xFF) { i |= 7; continue; }
            if (!(bm[i / 8] & (1u << (i % 8)))) {
                bm[i / 8] |= (uint8_t)(1u << (i % 8));
                if (bwrite(fs, fs->gd[g].bg_block_bitmap, bm) < 0) return 0;
                fs->gd[g].bg_free_blocks_count--;
                fs->sb.s_free_blocks_count--;
                write_gd(fs, g);
                write_super(fs);
                return first + i;
            }
        }
        LOGW("group %lu: free count %u but bitmap full", (unsigned long)g, fs->gd[g].bg_free_blocks_count);
    }
    return 0;
}

static void free_block(struct ext2_fs *fs, uint32_t blk)
{
    if (blk < fs->sb.s_first_data_block || blk >= fs->sb.s_blocks_count) {
        LOGE("free_block: bad block %lu", (unsigned long)blk);
        return;
    }
    uint32_t g = (blk - fs->sb.s_first_data_block) / fs->sb.s_blocks_per_group;
    uint32_t i = (blk - fs->sb.s_first_data_block) % fs->sb.s_blocks_per_group;
    uint8_t *bm = bread(fs, fs->gd[g].bg_block_bitmap);
    if (!bm) return;
    if (!(bm[i / 8] & (1u << (i % 8)))) {
        LOGE("free_block: block %lu already free", (unsigned long)blk);
        return;
    }
    bm[i / 8] &= (uint8_t)~(1u << (i % 8));
    bwrite(fs, fs->gd[g].bg_block_bitmap, bm);
    fs->gd[g].bg_free_blocks_count++;
    fs->sb.s_free_blocks_count++;
    write_gd(fs, g);
    write_super(fs);
    /* Drop it from the cache so stale contents are never returned. */
    for (int k = 0; k < CACHE_BLOCKS; k++)
        if (fs->cache[k].valid && fs->cache[k].blk == blk)
            fs->cache[k].valid = false;
}

static uint32_t alloc_inode(struct ext2_fs *fs, uint32_t goal_group, bool dir)
{
    if (fs->sb.s_free_inodes_count == 0) return 0;
    for (uint32_t k = 0; k < fs->ngroups; k++) {
        uint32_t g = (goal_group + k) % fs->ngroups;
        if (fs->gd[g].bg_free_inodes_count == 0) continue;
        uint8_t *bm = bread(fs, fs->gd[g].bg_inode_bitmap);
        if (!bm) return 0;
        for (uint32_t i = 0; i < fs->sb.s_inodes_per_group; i++) {
            uint32_t ino = g * fs->sb.s_inodes_per_group + i + 1;
            if (ino < fs->sb.s_first_ino) continue;
            if (!(bm[i / 8] & (1u << (i % 8)))) {
                bm[i / 8] |= (uint8_t)(1u << (i % 8));
                if (bwrite(fs, fs->gd[g].bg_inode_bitmap, bm) < 0) return 0;
                fs->gd[g].bg_free_inodes_count--;
                if (dir) fs->gd[g].bg_used_dirs_count++;
                fs->sb.s_free_inodes_count--;
                write_gd(fs, g);
                write_super(fs);
                return ino;
            }
        }
    }
    return 0;
}

static void free_inode(struct ext2_fs *fs, uint32_t ino, bool dir)
{
    uint32_t g = (ino - 1) / fs->sb.s_inodes_per_group;
    uint32_t i = (ino - 1) % fs->sb.s_inodes_per_group;
    uint8_t *bm = bread(fs, fs->gd[g].bg_inode_bitmap);
    if (!bm) return;
    bm[i / 8] &= (uint8_t)~(1u << (i % 8));
    bwrite(fs, fs->gd[g].bg_inode_bitmap, bm);
    fs->gd[g].bg_free_inodes_count++;
    if (dir && fs->gd[g].bg_used_dirs_count) fs->gd[g].bg_used_dirs_count--;
    fs->sb.s_free_inodes_count++;
    write_gd(fs, g);
    write_super(fs);
}

static uint32_t ino_group(struct ext2_fs *fs, uint32_t ino)
{
    return (ino - 1) / fs->sb.s_inodes_per_group;
}

/* Allocate a zero-filled block. */
static uint32_t alloc_zero_block(struct ext2_fs *fs, uint32_t goal_group, struct ext2_inode *in)
{
    uint32_t b = alloc_block(fs, goal_group);
    if (!b) return 0;
    memset(fs->scratch, 0, fs->bsize);
    if (bwrite(fs, b, fs->scratch) < 0) return 0;
    in->i_blocks += fs->spb;
    return b;
}

/* ------------------------------------------------------------ block map */

/* Map file block 'fb' of inode 'in' to a disk block. With alloc, missing
 * blocks (and indirect blocks) are allocated; the caller writes the inode. */
static int bmap(struct ext2_fs *fs, uint32_t ino, struct ext2_inode *in, uint64_t fb,
                bool alloc, uint32_t *out)
{
    uint32_t P = fs->ptrs;
    uint32_t goal = ino_group(fs, ino);
    *out = 0;
    if (fb < 12) {
        if (!in->i_block[fb] && alloc) {
            in->i_block[fb] = alloc_zero_block(fs, goal, in);
            if (!in->i_block[fb]) return -ENOSPC;
        }
        *out = in->i_block[fb];
        return 0;
    }
    fb -= 12;
    int depth;
    uint32_t *root;
    if (fb < P) { depth = 1; root = &in->i_block[12]; }
    else if ((fb -= P) < (uint64_t)P * P) { depth = 2; root = &in->i_block[13]; }
    else if ((fb -= (uint64_t)P * P) < (uint64_t)P * P * P) { depth = 3; root = &in->i_block[14]; }
    else return -EFBIG;

    if (!*root) {
        if (!alloc) return 0;
        *root = alloc_zero_block(fs, goal, in);
        if (!*root) return -ENOSPC;
    }
    uint32_t blk = *root;
    for (int d = depth; d >= 1; d--) {
        uint64_t span = 1;
        for (int k = 1; k < d; k++) span *= P;
        uint32_t idx = (uint32_t)(fb / span);
        fb %= span;
        uint8_t *b = bread(fs, blk);
        if (!b) return -EIO;
        uint32_t next;
        memcpy(&next, b + idx * 4, 4);
        if (!next) {
            if (!alloc) return 0;
            next = alloc_zero_block(fs, goal, in);
            if (!next) return -ENOSPC;
            b = bread(fs, blk);               /* cache may have moved */
            if (!b) return -EIO;
            memcpy(b + idx * 4, &next, 4);
            if (bwrite(fs, blk, b) < 0) return -EIO;
        }
        blk = next;
    }
    *out = blk;
    return 0;
}

/* Free entries >= start (in data-block units) below an indirect block.
 * Returns true when the indirect block ended up empty. */
static bool free_ind(struct ext2_fs *fs, struct ext2_inode *in, uint32_t blk, int depth, uint64_t start)
{
    uint32_t P = fs->ptrs;
    uint64_t span = 1;
    for (int k = 1; k < depth; k++) span *= P;
    uint32_t *ent = malloc(fs->bsize);
    if (!ent) return false;
    uint8_t *b = bread(fs, blk);
    if (!b) { free(ent); return false; }
    memcpy(ent, b, fs->bsize);
    bool changed = false, empty = true;
    for (uint32_t i = 0; i < P; i++) {
        if (!ent[i]) continue;
        uint64_t lo = i * span, hi = lo + span;
        if (hi <= start) { empty = false; continue; }
        if (depth == 1) {
            free_block(fs, ent[i]);
            in->i_blocks -= fs->spb;
            ent[i] = 0;
            changed = true;
        } else {
            uint64_t sub = start > lo ? start - lo : 0;
            if (free_ind(fs, in, ent[i], depth - 1, sub)) {
                free_block(fs, ent[i]);
                in->i_blocks -= fs->spb;
                ent[i] = 0;
                changed = true;
            } else {
                empty = false;
            }
        }
    }
    if (changed && !empty)
        bwrite(fs, blk, ent);
    free(ent);
    return empty;
}

/* Release all blocks at or beyond file block 'keep'. */
static void truncate_blocks(struct ext2_fs *fs, struct ext2_inode *in, uint64_t keep)
{
    uint32_t P = fs->ptrs;
    for (uint32_t i = 0; i < 12; i++)
        if (i >= keep && in->i_block[i]) {
            free_block(fs, in->i_block[i]);
            in->i_blocks -= fs->spb;
            in->i_block[i] = 0;
        }
    uint64_t base = 12;
    uint64_t spans[3] = { P, (uint64_t)P * P, (uint64_t)P * P * P };
    for (int d = 0; d < 3; d++) {
        uint32_t *root = &in->i_block[12 + d];
        if (*root && keep < base + spans[d]) {
            uint64_t start = keep > base ? keep - base : 0;
            if (free_ind(fs, in, *root, d + 1, start)) {
                free_block(fs, *root);
                in->i_blocks -= fs->spb;
                *root = 0;
            }
        }
        base += spans[d];
    }
}

/* ------------------------------------------------------------ file data */

static ssize_t file_read(struct ext2_fs *fs, uint32_t ino, void *buf, size_t len, uint64_t off)
{
    struct ext2_inode in;
    if (read_inode(fs, ino, &in) < 0) return -EIO;
    uint64_t size = inode_size(&in);
    if (off >= size) return 0;
    if (off + len > size) len = (size_t)(size - off);
    size_t done = 0;
    while (done < len) {
        uint64_t pos = off + done;
        uint64_t fb = pos / fs->bsize;
        uint32_t in_off = (uint32_t)(pos % fs->bsize);
        size_t n = fs->bsize - in_off;
        if (n > len - done) n = len - done;
        uint32_t blk;
        if (bmap(fs, ino, &in, fb, false, &blk) < 0) return done ? (ssize_t)done : -EIO;
        if (!blk) {
            memset((uint8_t *)buf + done, 0, n);       /* hole */
        } else {
            uint8_t *b = bread(fs, blk);
            if (!b) return done ? (ssize_t)done : -EIO;
            memcpy((uint8_t *)buf + done, b + in_off, n);
        }
        done += n;
    }
    return (ssize_t)done;
}

static ssize_t file_write(struct ext2_fs *fs, uint32_t ino, const void *buf, size_t len, uint64_t off)
{
    struct ext2_inode in;
    if (read_inode(fs, ino, &in) < 0) return -EIO;
    size_t done = 0;
    int err = 0;
    while (done < len) {
        uint64_t pos = off + done;
        uint64_t fb = pos / fs->bsize;
        uint32_t in_off = (uint32_t)(pos % fs->bsize);
        size_t n = fs->bsize - in_off;
        if (n > len - done) n = len - done;
        uint32_t blk;
        err = bmap(fs, ino, &in, fb, true, &blk);
        if (err < 0) break;
        uint8_t *b = bread(fs, blk);
        if (!b) { err = -EIO; break; }
        memcpy(b + in_off, (const uint8_t *)buf + done, n);
        if ((err = bwrite(fs, blk, b)) < 0) break;
        done += n;
    }
    if (off + done > inode_size(&in))
        set_inode_size(fs, &in, off + done);
    in.i_mtime = in.i_ctime = now();
    int r = write_inode(fs, ino, &in);
    if (done == 0 && err < 0) return err;
    if (r < 0) return r;
    return (ssize_t)done;
}

static int file_truncate(struct ext2_fs *fs, uint32_t ino, uint64_t len)
{
    struct ext2_inode in;
    if (read_inode(fs, ino, &in) < 0) return -EIO;
    uint64_t old = inode_size(&in);
    if (len < old) {
        truncate_blocks(fs, &in, (len + fs->bsize - 1) / fs->bsize);
        /* Zero the tail of the last partial block. */
        if (len % fs->bsize) {
            uint32_t blk;
            if (bmap(fs, ino, &in, len / fs->bsize, false, &blk) == 0 && blk) {
                uint8_t *b = bread(fs, blk);
                if (b) {
                    memset(b + len % fs->bsize, 0, fs->bsize - len % fs->bsize);
                    bwrite(fs, blk, b);
                }
            }
        }
    }
    set_inode_size(fs, &in, len);
    in.i_mtime = in.i_ctime = now();
    return write_inode(fs, ino, &in);
}

/* ------------------------------------------------------------ directories */

static uint8_t mode_to_ft(uint16_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return FT_REG;
    case S_IFDIR: return FT_DIR;
    case S_IFLNK: return FT_LNK;
    case S_IFCHR: return FT_CHR;
    case S_IFBLK: return FT_BLK;
    case S_IFIFO: return FT_FIFO;
    case S_IFSOCK: return FT_SOCK;
    default: return FT_UNKNOWN;
    }
}

static uint8_t ft_to_dt(uint8_t ft)
{
    static const uint8_t m[] = { DT_UNKNOWN, DT_REG, DT_DIR, DT_CHR, DT_BLK, DT_FIFO, DT_SOCK, DT_LNK };
    return ft < 8 ? m[ft] : DT_UNKNOWN;
}

static int dir_lookup(struct ext2_fs *fs, uint32_t dir, const char *name, size_t nlen, uint32_t *ino)
{
    struct ext2_inode in;
    if (read_inode(fs, dir, &in) < 0) return -EIO;
    if ((in.i_mode & S_IFMT) != S_IFDIR) return -ENOTDIR;
    uint32_t nblocks = in.i_size / fs->bsize;
    for (uint32_t fb = 0; fb < nblocks; fb++) {
        uint32_t blk;
        if (bmap(fs, dir, &in, fb, false, &blk) < 0 || !blk) continue;
        uint8_t *b = bread(fs, blk);
        if (!b) return -EIO;
        for (uint32_t off = 0; off + 8 <= fs->bsize; ) {
            struct ext2_dirent *de = (struct ext2_dirent *)(b + off);
            if (de->rec_len < 8 || off + de->rec_len > fs->bsize) {
                LOGE("corrupt directory %lu block %lu", (unsigned long)dir, (unsigned long)blk);
                return -EIO;
            }
            if (de->inode && de->name_len == nlen && !memcmp(de->name, name, nlen)) {
                *ino = de->inode;
                return 0;
            }
            off += de->rec_len;
        }
    }
    return -ENOENT;
}

static int dir_add(struct ext2_fs *fs, uint32_t dir, const char *name, size_t nlen,
                   uint32_t ino, uint8_t ft)
{
    if (nlen > 255) return -ENAMETOOLONG;
    struct ext2_inode in;
    if (read_inode(fs, dir, &in) < 0) return -EIO;
    uint32_t need = (8 + (uint32_t)nlen + 3) & ~3u;
    uint32_t nblocks = in.i_size / fs->bsize;
    for (uint32_t fb = 0; fb < nblocks; fb++) {
        uint32_t blk;
        if (bmap(fs, dir, &in, fb, false, &blk) < 0 || !blk) continue;
        uint8_t *b = bread(fs, blk);
        if (!b) return -EIO;
        for (uint32_t off = 0; off + 8 <= fs->bsize; ) {
            struct ext2_dirent *de = (struct ext2_dirent *)(b + off);
            if (de->rec_len < 8) return -EIO;
            uint32_t used = de->inode ? ((8 + de->name_len + 3) & ~3u) : 0;
            if (de->rec_len >= used + need) {
                struct ext2_dirent *ne = de;
                if (de->inode) {
                    ne = (struct ext2_dirent *)(b + off + used);
                    ne->rec_len = (uint16_t)(de->rec_len - used);
                    de->rec_len = (uint16_t)used;
                }
                ne->inode = ino;
                ne->name_len = (uint8_t)nlen;
                ne->file_type = fs->filetype ? ft : 0;
                memcpy(ne->name, name, nlen);
                int r = bwrite(fs, blk, b);
                if (r < 0) return r;
                in.i_mtime = in.i_ctime = now();
                in.i_flags &= ~EXT2_INDEX_FL;
                return write_inode(fs, dir, &in);
            }
            off += de->rec_len;
        }
    }
    /* No room: append a new directory block. */
    uint32_t blk;
    int r = bmap(fs, dir, &in, nblocks, true, &blk);
    if (r < 0) return r;
    uint8_t *b = bread(fs, blk);
    if (!b) return -EIO;
    memset(b, 0, fs->bsize);
    struct ext2_dirent *ne = (struct ext2_dirent *)b;
    ne->inode = ino;
    ne->rec_len = (uint16_t)fs->bsize;
    ne->name_len = (uint8_t)nlen;
    ne->file_type = fs->filetype ? ft : 0;
    memcpy(ne->name, name, nlen);
    if ((r = bwrite(fs, blk, b)) < 0) return r;
    in.i_size += fs->bsize;
    in.i_mtime = in.i_ctime = now();
    in.i_flags &= ~EXT2_INDEX_FL;
    return write_inode(fs, dir, &in);
}

static int dir_remove(struct ext2_fs *fs, uint32_t dir, const char *name, size_t nlen)
{
    struct ext2_inode in;
    if (read_inode(fs, dir, &in) < 0) return -EIO;
    uint32_t nblocks = in.i_size / fs->bsize;
    for (uint32_t fb = 0; fb < nblocks; fb++) {
        uint32_t blk;
        if (bmap(fs, dir, &in, fb, false, &blk) < 0 || !blk) continue;
        uint8_t *b = bread(fs, blk);
        if (!b) return -EIO;
        struct ext2_dirent *prev = NULL;
        for (uint32_t off = 0; off + 8 <= fs->bsize; ) {
            struct ext2_dirent *de = (struct ext2_dirent *)(b + off);
            if (de->rec_len < 8) return -EIO;
            if (de->inode && de->name_len == nlen && !memcmp(de->name, name, nlen)) {
                if (prev) prev->rec_len = (uint16_t)(prev->rec_len + de->rec_len);
                else de->inode = 0;
                int r = bwrite(fs, blk, b);
                if (r < 0) return r;
                in.i_mtime = in.i_ctime = now();
                in.i_flags &= ~EXT2_INDEX_FL;
                return write_inode(fs, dir, &in);
            }
            prev = de;
            off += de->rec_len;
        }
    }
    return -ENOENT;
}

static int dir_set_dotdot(struct ext2_fs *fs, uint32_t dir, uint32_t parent)
{
    struct ext2_inode in;
    if (read_inode(fs, dir, &in) < 0) return -EIO;
    uint8_t *b = bread(fs, in.i_block[0]);
    if (!b) return -EIO;
    struct ext2_dirent *dot = (struct ext2_dirent *)b;
    struct ext2_dirent *dotdot = (struct ext2_dirent *)(b + dot->rec_len);
    dotdot->inode = parent;
    return bwrite(fs, in.i_block[0], b);
}

static int dir_is_empty(struct ext2_fs *fs, uint32_t dir)
{
    struct ext2_inode in;
    if (read_inode(fs, dir, &in) < 0) return -EIO;
    uint32_t nblocks = in.i_size / fs->bsize;
    for (uint32_t fb = 0; fb < nblocks; fb++) {
        uint32_t blk;
        if (bmap(fs, dir, &in, fb, false, &blk) < 0 || !blk) continue;
        uint8_t *b = bread(fs, blk);
        if (!b) return -EIO;
        for (uint32_t off = 0; off + 8 <= fs->bsize; ) {
            struct ext2_dirent *de = (struct ext2_dirent *)(b + off);
            if (de->rec_len < 8) return -EIO;
            if (de->inode && !(de->name_len == 1 && de->name[0] == '.') &&
                !(de->name_len == 2 && de->name[0] == '.' && de->name[1] == '.'))
                return 0;
            off += de->rec_len;
        }
    }
    return 1;
}

/* ------------------------------------------------------------ paths */

static int read_symlink(struct ext2_fs *fs, uint32_t ino, char *buf, size_t len)
{
    struct ext2_inode in;
    if (read_inode(fs, ino, &in) < 0) return -EIO;
    size_t size = in.i_size;
    if (size >= len) size = len - 1;
    bool fast = in.i_blocks == 0 || (in.i_file_acl && in.i_blocks == fs->spb);
    if (fast) {
        memcpy(buf, in.i_block, size);           /* fast symlink: target in i_block */
    } else {
        ssize_t r = file_read(fs, ino, buf, size, 0);
        if (r < 0) return (int)r;
        size = (size_t)r;
    }
    buf[size] = '\0';
    return (int)size;
}

/* Resolve a path relative to the filesystem root. With parent_out, resolve
 * the parent directory instead and return the final component. */
static int namei_depth(struct ext2_fs *fs, uint32_t start, const char *path, bool follow_last,
                       uint32_t *ino_out, int depth)
{
    if (depth > 8) return -ELOOP;
    uint32_t cur = (*path == '/') ? EXT2_ROOT_INO : start;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t l = (size_t)(p - s);
        if (l > 255) return -ENAMETOOLONG;
        uint32_t next;
        int r = dir_lookup(fs, cur, s, l, &next);
        if (r < 0) return r;
        bool last = true;
        for (const char *q = p; *q; q++) if (*q != '/') { last = false; break; }
        struct ext2_inode in;
        if (read_inode(fs, next, &in) < 0) return -EIO;
        if ((in.i_mode & S_IFMT) == S_IFLNK && (!last || follow_last)) {
            char target[VFS_PATH_MAX];
            r = read_symlink(fs, next, target, sizeof(target));
            if (r < 0) return r;
            r = namei_depth(fs, cur, target, true, &next, depth + 1);
            if (r < 0) return r;
        }
        cur = next;
    }
    *ino_out = cur;
    return 0;
}

static int namei(struct ext2_fs *fs, const char *path, bool follow, uint32_t *ino)
{
    return namei_depth(fs, EXT2_ROOT_INO, path, follow, ino, 0);
}

/* Split "/a/b/c" into parent inode of c and name "c". */
static int namei_parent(struct ext2_fs *fs, const char *path, uint32_t *parent,
                        const char **name, size_t *nlen)
{
    const char *end = path + strlen(path);
    while (end > path && end[-1] == '/') end--;
    const char *s = end;
    while (s > path && s[-1] != '/') s--;
    if (s == end) return -EINVAL;               /* the root itself */
    *name = s;
    *nlen = (size_t)(end - s);
    if (*nlen > 255) return -ENAMETOOLONG;
    /* encrypted homes (cryptfs) reach ext2 with paths longer than VFS_PATH_MAX */
    char small[VFS_PATH_MAX], *dirpath = small;
    size_t dl = (size_t)(s - path);
    if (dl >= sizeof(small)) { dirpath = malloc(dl + 1); if (!dirpath) return -ENOMEM; }
    memcpy(dirpath, path, dl);
    dirpath[dl] = '\0';
    int r = namei(fs, dl ? dirpath : "/", true, parent);
    if (dirpath != small) free(dirpath);
    if (r < 0) return r;
    struct ext2_inode in;
    if (read_inode(fs, *parent, &in) < 0) return -EIO;
    if ((in.i_mode & S_IFMT) != S_IFDIR) return -ENOTDIR;
    return 0;
}

/* ------------------------------------------------------------ create/remove */

static int create_inode(struct ext2_fs *fs, uint32_t parent, const char *name, size_t nlen,
                        uint16_t mode, uint32_t *ino_out)
{
    bool dir = (mode & S_IFMT) == S_IFDIR;
    uint32_t ino = alloc_inode(fs, ino_group(fs, parent), dir);
    if (!ino) return -ENOSPC;
    struct ext2_inode in;
    memset(&in, 0, sizeof(in));
    in.i_mode = mode;
    in.i_atime = in.i_ctime = in.i_mtime = now();
    in.i_links_count = 1;
    int r;
    if (dir) {
        in.i_links_count = 2;
        uint32_t blk = alloc_zero_block(fs, ino_group(fs, ino), &in);
        if (!blk) { free_inode(fs, ino, true); return -ENOSPC; }
        uint8_t *b = fs->scratch;
        memset(b, 0, fs->bsize);
        struct ext2_dirent *d1 = (struct ext2_dirent *)b;
        d1->inode = ino; d1->rec_len = 12; d1->name_len = 1;
        d1->file_type = fs->filetype ? FT_DIR : 0; d1->name[0] = '.';
        struct ext2_dirent *d2 = (struct ext2_dirent *)(b + 12);
        d2->inode = parent; d2->rec_len = (uint16_t)(fs->bsize - 12); d2->name_len = 2;
        d2->file_type = fs->filetype ? FT_DIR : 0; d2->name[0] = '.'; d2->name[1] = '.';
        if ((r = bwrite(fs, blk, b)) < 0) return r;
        in.i_block[0] = blk;
        in.i_size = fs->bsize;
    }
    if ((r = write_inode_ex(fs, ino, &in, true)) < 0) return r;
    if ((r = dir_add(fs, parent, name, nlen, ino, mode_to_ft(mode))) < 0) {
        truncate_blocks(fs, &in, 0);
        free_inode(fs, ino, dir);
        return r;
    }
    if (dir) {
        struct ext2_inode p;
        if (read_inode(fs, parent, &p) == 0) {
            p.i_links_count++;
            write_inode(fs, parent, &p);
        }
    }
    *ino_out = ino;
    return 0;
}

static void drop_link(struct ext2_fs *fs, uint32_t ino)
{
    struct ext2_inode in;
    if (read_inode(fs, ino, &in) < 0) return;
    bool dir = (in.i_mode & S_IFMT) == S_IFDIR;
    if (dir) in.i_links_count = 0;
    else if (in.i_links_count) in.i_links_count--;
    if (in.i_links_count == 0) {
        bool fast_link = (in.i_mode & S_IFMT) == S_IFLNK && in.i_blocks == 0;
        if (!fast_link)
            truncate_blocks(fs, &in, 0);
        in.i_size = 0;
        in.i_size_high = 0;
        in.i_dtime = now() ? now() : 1;
        write_inode(fs, ino, &in);
        free_inode(fs, ino, dir);
    } else {
        in.i_ctime = now();
        write_inode(fs, ino, &in);
    }
}

/* ------------------------------------------------------------ VFS glue */

static void fill_stat(struct ext2_fs *fs, uint32_t ino, const struct ext2_inode *in, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_ino = ino;
    st->st_mode = in->i_mode;
    st->st_nlink = in->i_links_count;
    st->st_uid = in->i_uid;
    st->st_gid = in->i_gid;
    st->st_size = (off_t)inode_size(in);
    st->st_blksize = (blksize_t)fs->bsize;
    st->st_blocks = in->i_blocks;
    st->st_atime = in->i_atime;
    st->st_mtime = in->i_mtime;
    st->st_ctime = in->i_ctime;
}

static int e_open(struct mount *m, const char *path, int flags, mode_t mode, void **priv)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t ino;
    int r = namei(fs, path, true, &ino);
    if (r == -ENOENT && (flags & O_CREAT)) {
        if (fs->readonly) { r = -EROFS; goto out; }
        uint32_t parent;
        const char *name;
        size_t nlen;
        r = namei_parent(fs, path, &parent, &name, &nlen);
        if (r < 0) goto out;
        r = create_inode(fs, parent, name, nlen, (uint16_t)(S_IFREG | (mode & 07777)), &ino);
        if (r < 0) goto out;
    } else if (r < 0) {
        goto out;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        r = -EEXIST;
        goto out;
    }
    struct ext2_inode in;
    if ((r = read_inode(fs, ino, &in)) < 0) goto out;
    if ((in.i_mode & S_IFMT) == S_IFDIR && (flags & O_ACCMODE) != O_RDONLY) { r = -EISDIR; goto out; }
    if ((flags & O_TRUNC) && (flags & O_ACCMODE) != O_RDONLY && (in.i_mode & S_IFMT) == S_IFREG) {
        if ((r = file_truncate(fs, ino, 0)) < 0) goto out;
    }
    struct ext2_file *f = malloc(sizeof(*f));
    if (!f) { r = -ENOMEM; goto out; }
    f->fs = fs;
    f->ino = ino;
    *priv = f;
    r = 0;
out:
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_close(void *priv)
{
    free(priv);
    return 0;
}

static ssize_t e_read(void *priv, void *buf, size_t len, off_t off)
{
    struct ext2_file *f = priv;
    kmutex_lock(&f->fs->lock);
    ssize_t r = file_read(f->fs, f->ino, buf, len, (uint64_t)off);
    kmutex_unlock(&f->fs->lock);
    return r;
}

static ssize_t e_write(void *priv, const void *buf, size_t len, off_t off)
{
    struct ext2_file *f = priv;
    if (f->fs->readonly) return -EROFS;
    kmutex_lock(&f->fs->lock);
    ssize_t r = file_write(f->fs, f->ino, buf, len, (uint64_t)off);
    kmutex_unlock(&f->fs->lock);
    return r;
}

static int e_fstat(void *priv, struct stat *st)
{
    struct ext2_file *f = priv;
    struct ext2_inode in;
    kmutex_lock(&f->fs->lock);
    int r = read_inode(f->fs, f->ino, &in);
    if (r == 0) fill_stat(f->fs, f->ino, &in, st);
    kmutex_unlock(&f->fs->lock);
    return r;
}

static int e_ftruncate(void *priv, off_t len)
{
    struct ext2_file *f = priv;
    if (f->fs->readonly) return -EROFS;
    kmutex_lock(&f->fs->lock);
    int r = file_truncate(f->fs, f->ino, (uint64_t)len);
    kmutex_unlock(&f->fs->lock);
    return r;
}

static int e_stat(struct mount *m, const char *path, struct stat *st)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t ino;
    int r = namei(fs, path, true, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0) fill_stat(fs, ino, &in, st);
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_unlink(struct mount *m, const char *path)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t parent, ino;
    const char *name;
    size_t nlen;
    int r = namei_parent(fs, path, &parent, &name, &nlen);
    if (r == 0) r = dir_lookup(fs, parent, name, nlen, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0 && (in.i_mode & S_IFMT) == S_IFDIR) r = -EISDIR;
    }
    if (r == 0) r = dir_remove(fs, parent, name, nlen);
    if (r == 0) drop_link(fs, ino);
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_mkdir(struct mount *m, const char *path, mode_t mode)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t parent, ino;
    const char *name;
    size_t nlen;
    int r = namei_parent(fs, path, &parent, &name, &nlen);
    if (r == 0) {
        if (dir_lookup(fs, parent, name, nlen, &ino) == 0) r = -EEXIST;
        else r = create_inode(fs, parent, name, nlen, (uint16_t)(S_IFDIR | (mode & 07777)), &ino);
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_rmdir(struct mount *m, const char *path)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t parent, ino;
    const char *name;
    size_t nlen;
    int r = namei_parent(fs, path, &parent, &name, &nlen);
    if (r == 0) r = dir_lookup(fs, parent, name, nlen, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0 && (in.i_mode & S_IFMT) != S_IFDIR) r = -ENOTDIR;
    }
    if (r == 0) {
        int e = dir_is_empty(fs, ino);
        r = e < 0 ? e : (e ? 0 : -ENOTEMPTY);
    }
    if (r == 0) r = dir_remove(fs, parent, name, nlen);
    if (r == 0) {
        drop_link(fs, ino);
        struct ext2_inode p;
        if (read_inode(fs, parent, &p) == 0 && p.i_links_count > 2) {
            p.i_links_count--;
            write_inode(fs, parent, &p);
        }
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_rename(struct mount *m, const char *from, const char *to)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t sp, dp, ino, existing;
    const char *sn, *dn;
    size_t sl, dl;
    struct ext2_inode in;
    int r = namei_parent(fs, from, &sp, &sn, &sl);
    if (r == 0) r = namei_parent(fs, to, &dp, &dn, &dl);
    if (r == 0) r = dir_lookup(fs, sp, sn, sl, &ino);
    if (r == 0) r = read_inode(fs, ino, &in);
    bool isdir = r == 0 && (in.i_mode & S_IFMT) == S_IFDIR;
    if (r == 0 && dir_lookup(fs, dp, dn, dl, &existing) == 0) {
        if (existing == ino) goto out;            /* same file */
        struct ext2_inode ex;
        r = read_inode(fs, existing, &ex);
        if (r == 0 && (ex.i_mode & S_IFMT) == S_IFDIR) r = -EISDIR;
        if (r == 0) r = dir_remove(fs, dp, dn, dl);
        if (r == 0) drop_link(fs, existing);
    }
    if (r == 0) r = dir_add(fs, dp, dn, dl, ino, mode_to_ft(in.i_mode));
    if (r == 0) r = dir_remove(fs, sp, sn, sl);
    if (r == 0 && isdir && sp != dp) {
        dir_set_dotdot(fs, ino, dp);
        struct ext2_inode p;
        if (read_inode(fs, sp, &p) == 0) { p.i_links_count--; write_inode(fs, sp, &p); }
        if (read_inode(fs, dp, &p) == 0) { p.i_links_count++; write_inode(fs, dp, &p); }
    }
out:
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_symlink(struct mount *m, const char *target, const char *path)
{
    struct ext2_fs *fs = m->fs;
    size_t tl = strlen(target);
    if (tl >= VFS_PATH_MAX) return -ENAMETOOLONG;
    kmutex_lock(&fs->lock);
    uint32_t parent, ino;
    const char *name;
    size_t nlen;
    int r = namei_parent(fs, path, &parent, &name, &nlen);
    if (r == 0 && dir_lookup(fs, parent, name, nlen, &ino) == 0) r = -EEXIST;
    if (r == 0) r = create_inode(fs, parent, name, nlen, S_IFLNK | 0777, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0) {
            if (tl < 60) {
                memcpy(in.i_block, target, tl);
                in.i_size = (uint32_t)tl;
                r = write_inode(fs, ino, &in);
            } else {
                ssize_t w = file_write(fs, ino, target, tl, 0);
                r = w < 0 ? (int)w : 0;
            }
        }
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_readlink(struct mount *m, const char *path, char *buf, size_t len)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t ino;
    int r = namei(fs, path, false, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0 && (in.i_mode & S_IFMT) != S_IFLNK) r = -EINVAL;
        if (r == 0) {
            char tmp[VFS_PATH_MAX];
            r = read_symlink(fs, ino, tmp, sizeof(tmp));
            if (r >= 0) {
                size_t n = (size_t)r < len ? (size_t)r : len;
                memcpy(buf, tmp, n);
                r = (int)n;
            }
        }
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_opendir(struct mount *m, const char *path, void **dpriv)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    uint32_t ino;
    int r = namei(fs, path, true, &ino);
    if (r == 0) {
        struct ext2_inode in;
        r = read_inode(fs, ino, &in);
        if (r == 0 && (in.i_mode & S_IFMT) != S_IFDIR) r = -ENOTDIR;
    }
    if (r == 0) {
        struct ext2_dir *d = malloc(sizeof(*d));
        if (!d) r = -ENOMEM;
        else { d->fs = fs; d->ino = ino; d->pos = 0; *dpriv = d; }
    }
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_readdir(void *dpriv, struct vfs_dirent *out)
{
    struct ext2_dir *d = dpriv;
    struct ext2_fs *fs = d->fs;
    kmutex_lock(&fs->lock);
    struct ext2_inode in;
    int r = read_inode(fs, d->ino, &in);
    if (r < 0) goto out;
    r = 0;
    while (d->pos < in.i_size) {
        uint32_t fb = (uint32_t)(d->pos / fs->bsize), off = (uint32_t)(d->pos % fs->bsize);
        uint32_t blk;
        if (bmap(fs, d->ino, &in, fb, false, &blk) < 0 || !blk) {
            d->pos = (uint64_t)(fb + 1) * fs->bsize;
            continue;
        }
        uint8_t *b = bread(fs, blk);
        if (!b) { r = -EIO; break; }
        struct ext2_dirent *de = (struct ext2_dirent *)(b + off);
        if (de->rec_len < 8 || off + de->rec_len > fs->bsize) { r = -EIO; break; }
        d->pos += de->rec_len;
        if (!de->inode) continue;
        out->ino = de->inode;
        memcpy(out->name, de->name, de->name_len);
        out->name[de->name_len] = '\0';
        if (fs->filetype) {
            out->type = ft_to_dt(de->file_type);
        } else {
            struct ext2_inode ci;
            out->type = read_inode(fs, de->inode, &ci) == 0 ? ft_to_dt(mode_to_ft(ci.i_mode)) : DT_UNKNOWN;
        }
        r = 1;
        break;
    }
out:
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_closedir(void *dpriv)
{
    free(dpriv);
    return 0;
}

static int e_sync(struct mount *m)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    int r = write_super(fs);
    kmutex_unlock(&fs->lock);
    return r;
}

static int e_statfs(struct mount *m, struct vfs_statfs *st)
{
    struct ext2_fs *fs = m->fs;
    st->block_size = fs->bsize;
    st->blocks = fs->sb.s_blocks_count;
    st->blocks_free = fs->sb.s_free_blocks_count;
    st->files = fs->sb.s_inodes_count;
    st->files_free = fs->sb.s_free_inodes_count;
    return 0;
}

static int e_umount(struct mount *m)
{
    struct ext2_fs *fs = m->fs;
    kmutex_lock(&fs->lock);
    if (!fs->readonly) {
        fs->sb.s_state = EXT2_VALID_FS;
        write_super(fs);
    }
    kmutex_unlock(&fs->lock);
    LOGI("unmounted cleanly (%lu block reads, %lu writes, %lu cache hits)",
         (unsigned long)fs->n_reads, (unsigned long)fs->n_writes, (unsigned long)fs->n_hits);
    return 0;
}

const struct fs_ops ext2_ops = {
    .name = "ext2",
    .open = e_open, .close = e_close, .read = e_read, .write = e_write,
    .fstat = e_fstat, .ftruncate = e_ftruncate,
    .stat = e_stat, .unlink = e_unlink, .mkdir = e_mkdir, .rmdir = e_rmdir,
    .rename = e_rename, .symlink = e_symlink, .readlink = e_readlink,
    .opendir = e_opendir, .readdir = e_readdir, .closedir = e_closedir,
    .sync = e_sync, .statfs = e_statfs, .umount = e_umount,
};

/* ------------------------------------------------------------ mount */

int ext2_open_fs(struct blockdev *bd, bool want_rw, struct ext2_fs **out)
{
    struct ext2_fs *fs = calloc(1, sizeof(*fs));
    if (!fs) return -ENOMEM;
    fs->bd = bd;
    kmutex_init(&fs->lock);
    if (block_read(bd, 2, 2, &fs->sb) < 0) {
        LOGE("%s: cannot read superblock", bd->name);
        free(fs);
        return -EIO;
    }
    struct ext2_sb *sb = &fs->sb;
    if (sb->s_magic != EXT2_MAGIC) {
        LOGE("%s: not an ext2 filesystem (magic 0x%04x)", bd->name, sb->s_magic);
        free(fs);
        return -EINVAL;
    }
    if (sb->s_log_block_size > 2 || !sb->s_blocks_per_group || !sb->s_inodes_per_group) {
        LOGE("%s: unsupported block size / geometry", bd->name);
        free(fs);
        return -EINVAL;
    }
    fs->bsize = 1024u << sb->s_log_block_size;
    fs->spb = fs->bsize / BLOCK_SECTOR;
    fs->ptrs = fs->bsize / 4;
    fs->isize = sb->s_rev_level >= 1 ? sb->s_inode_size : 128;
    if (sb->s_rev_level < 1) sb->s_first_ino = 11;
    if (fs->isize < 128 || fs->isize > fs->bsize) {
        LOGE("%s: bad inode size %lu", bd->name, (unsigned long)fs->isize);
        free(fs);
        return -EINVAL;
    }
    if (sb->s_rev_level >= 1 && (sb->s_feature_incompat & ~SUPPORTED_INCOMPAT)) {
        LOGE("%s: unsupported incompatible features 0x%08lx", bd->name,
             (unsigned long)(sb->s_feature_incompat & ~SUPPORTED_INCOMPAT));
        free(fs);
        return -EINVAL;
    }
    fs->filetype = sb->s_rev_level >= 1 && (sb->s_feature_incompat & INCOMPAT_FILETYPE);
    fs->readonly = !want_rw;
    if (sb->s_rev_level >= 1 && (sb->s_feature_ro_compat & ~SUPPORTED_RO_COMPAT)) {
        LOGW("%s: unknown read-only features 0x%08lx, mounting read-only", bd->name,
             (unsigned long)(sb->s_feature_ro_compat & ~SUPPORTED_RO_COMPAT));
        fs->readonly = true;
    }
    if (bd->sectors < (uint64_t)sb->s_blocks_count * fs->spb) {
        LOGE("%s: filesystem larger than partition", bd->name);
        free(fs);
        return -EINVAL;
    }

    fs->ngroups = (sb->s_blocks_count - sb->s_first_data_block + sb->s_blocks_per_group - 1)
                  / sb->s_blocks_per_group;
    fs->gdt_block = sb->s_first_data_block + 1;
    uint32_t gdt_bytes = fs->ngroups * sizeof(struct ext2_gd);
    uint32_t gdt_sectors = (gdt_bytes + BLOCK_SECTOR - 1) / BLOCK_SECTOR;
    fs->gd = calloc(gdt_sectors, BLOCK_SECTOR);
    fs->scratch = malloc(fs->bsize);
    if (!fs->gd || !fs->scratch) {
        free(fs->gd); free(fs->scratch); free(fs);
        return -ENOMEM;
    }
    if (block_read(bd, (uint64_t)fs->gdt_block * fs->spb, gdt_sectors, fs->gd) < 0) {
        LOGE("%s: cannot read group descriptors", bd->name);
        free(fs->gd); free(fs->scratch); free(fs);
        return -EIO;
    }

    char label[17];
    memcpy(label, sb->s_volume_name, 16);
    label[16] = '\0';
    LOGI("%s: ext2 rev %lu, label \"%s\", %lu-byte blocks, %lu blocks (%lu free), "
         "%lu inodes (%lu free), %lu groups, features c=0x%lx i=0x%lx ro=0x%lx",
         bd->name, (unsigned long)sb->s_rev_level, label, (unsigned long)fs->bsize,
         (unsigned long)sb->s_blocks_count, (unsigned long)sb->s_free_blocks_count,
         (unsigned long)sb->s_inodes_count, (unsigned long)sb->s_free_inodes_count,
         (unsigned long)fs->ngroups, (unsigned long)sb->s_feature_compat,
         (unsigned long)sb->s_feature_incompat, (unsigned long)sb->s_feature_ro_compat);
    if (!(sb->s_state & EXT2_VALID_FS))
        LOGW("%s: filesystem was not cleanly unmounted (normal after a power cut)", bd->name);

    if (!fs->readonly) {
        sb->s_mnt_count++;
        sb->s_mtime = now();
        sb->s_state &= (uint16_t)~EXT2_VALID_FS;
        strncpy(sb->s_last_mounted, "/", sizeof(sb->s_last_mounted));
        if (write_super(fs) < 0) {
            LOGW("%s: superblock write failed, mounting read-only", bd->name);
            fs->readonly = true;
        }
    }
    *out = fs;
    return 0;
}

bool ext2_is_readonly(struct ext2_fs *fs)
{
    return fs->readonly;
}

/* Map a file to its disk sectors (absolute LBAs on the whole disk), for the
 * panic logger which writes without going through the filesystem. Returns
 * the number of runs filled. */
int ext2_map_file(struct ext2_fs *fs, const char *path, struct ext2_extent *runs, int max_runs,
                  uint64_t *size_out)
{
    kmutex_lock(&fs->lock);
    uint32_t ino;
    int n = 0;
    int r = namei(fs, path, true, &ino);
    if (r < 0) goto out;
    struct ext2_inode in;
    if ((r = read_inode(fs, ino, &in)) < 0) goto out;
    uint64_t size = inode_size(&in);
    *size_out = size;
    uint64_t nblocks = (size + fs->bsize - 1) / fs->bsize;
    for (uint64_t fb = 0; fb < nblocks; fb++) {
        uint32_t blk;
        if ((r = bmap(fs, ino, &in, fb, false, &blk)) < 0) goto out;
        if (!blk) { r = -EINVAL; goto out; }               /* holes not supported */
        uint64_t lba = block_abs_lba(fs->bd, (uint64_t)blk * fs->spb);
        if (n > 0 && runs[n - 1].lba + runs[n - 1].sectors == lba) {
            runs[n - 1].sectors += fs->spb;
        } else {
            if (n == max_runs) { r = -E2BIG; goto out; }
            runs[n].lba = lba;
            runs[n].sectors = fs->spb;
            n++;
        }
    }
    r = n;
out:
    kmutex_unlock(&fs->lock);
    return r;
}

/* ------------------------------------------------------------ online grow */

static bool group_has_super(const struct ext2_sb *sb, uint32_t g)
{
    if (!(sb->s_rev_level >= 1 && (sb->s_feature_ro_compat & RO_COMPAT_SPARSE)))
        return true;
    if (g <= 1) return true;
    static const uint32_t bases[] = { 3, 5, 7 };
    for (int i = 0; i < 3; i++) {
        uint64_t n = bases[i];
        while (n < g) n *= bases[i];
        if (n == g) return true;
    }
    return false;
}

static void bits_set(uint8_t *bm, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) bm[i / 8] |= (uint8_t)(1u << (i % 8));
}

static void bits_clear(uint8_t *bm, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) bm[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/*
 * Grow an unmounted ext2 filesystem to fill its block device (see ext2.h).
 * New block groups are written first (bitmaps, zeroed inode tables, backup
 * superblocks), then the group descriptor tables, and finally the primary
 * superblock: until that last write the filesystem is unchanged, so a power
 * cut at any point leaves a consistent filesystem.
 */
int ext2_grow(struct blockdev *bd, uint64_t *old_blocks_out, uint64_t *new_blocks_out)
{
    struct ext2_sb *sb = malloc(sizeof(*sb));
    if (!sb) return -ENOMEM;
    int r = -EIO;
    uint8_t *gdt = NULL, *buf = NULL, *zero = NULL;
    if (block_read(bd, 2, 2, sb) < 0) goto out;
    r = -EINVAL;
    if (sb->s_magic != EXT2_MAGIC || sb->s_log_block_size > 2 || !sb->s_blocks_per_group ||
        !sb->s_inodes_per_group) {
        LOGE("grow: %s has no usable ext2 superblock", bd->name);
        goto out;
    }
    if (sb->s_rev_level >= 1 && (sb->s_feature_compat & 0x0010)) {
        LOGW("grow: resize_inode feature present: not supported, filesystem left as is");
        r = -ENOTSUP;
        goto out;
    }
    uint32_t bs = 1024u << sb->s_log_block_size, spb = bs / BLOCK_SECTOR;
    uint32_t bpg = sb->s_blocks_per_group, ipg = sb->s_inodes_per_group, fdb = sb->s_first_data_block;
    uint32_t isz = sb->s_rev_level >= 1 ? sb->s_inode_size : 128;
    uint32_t old_blocks = sb->s_blocks_count;
    uint32_t old_groups = (old_blocks - fdb + bpg - 1) / bpg;
    uint32_t gdt_blocks = (old_groups * 32 + bs - 1) / bs;
    uint32_t max_groups = gdt_blocks * bs / 32;            /* the GDT cannot move: limit */
    uint32_t itb = (ipg * isz + bs - 1) / bs;
    uint64_t dev_blocks = bd->sectors / spb;
    if (dev_blocks > 0xFFFFFFF0u) dev_blocks = 0xFFFFFFF0u;
    if (bpg > bs * 8 || ipg > bs * 8) goto out;

    uint32_t new_blocks = (uint32_t)dev_blocks;
    uint32_t new_groups = (new_blocks - fdb + bpg - 1) / bpg;
    if (new_groups > max_groups) {
        LOGW("grow: the group descriptor table has room for %lu groups only: growing to %lu MB",
             (unsigned long)max_groups, (unsigned long)(((uint64_t)max_groups * bpg * bs) >> 20));
        new_groups = max_groups;
        new_blocks = fdb + new_groups * bpg;
    }
    /* A last group too small for its own metadata is dropped (like mke2fs). */
    uint32_t last = new_groups - 1;
    uint32_t last_start = fdb + last * bpg;
    uint32_t last_over = (group_has_super(sb, last) ? 1 + gdt_blocks : 0) + 2 + itb;
    if (last >= old_groups && new_blocks - last_start < last_over + 50) {
        new_groups--;
        new_blocks = last_start;
    }
    *old_blocks_out = old_blocks;
    *new_blocks_out = new_blocks;
    if (new_blocks <= old_blocks + bpg / 8) {               /* nothing worth doing */
        r = 0;
        goto out;
    }
    LOGI("grow: %s from %lu to %lu blocks (%lu -> %lu MB), %lu -> %lu groups, %lu inodes per group",
         bd->name, (unsigned long)old_blocks, (unsigned long)new_blocks,
         (unsigned long)(((uint64_t)old_blocks * bs) >> 20), (unsigned long)(((uint64_t)new_blocks * bs) >> 20),
         (unsigned long)old_groups, (unsigned long)new_groups, (unsigned long)ipg);

    r = -ENOMEM;
    gdt = calloc(gdt_blocks, bs);
    buf = malloc(bs);
    const uint32_t ZCHUNK = 64 * 1024;
    zero = calloc(1, ZCHUNK);
    if (!gdt || !buf || !zero) goto out;
    r = -EIO;
    if (block_read(bd, (uint64_t)(fdb + 1) * spb, gdt_blocks * spb, gdt) < 0) goto out;
    struct ext2_gd *gd = (struct ext2_gd *)gdt;

    uint64_t add_free_blocks = 0, add_inodes = 0;

    /* 1. New groups. */
    for (uint32_t g = old_groups; g < new_groups; g++) {
        uint32_t start = fdb + g * bpg;
        uint32_t size = new_blocks - start < bpg ? new_blocks - start : bpg;
        uint32_t meta = start;
        bool sup = group_has_super(sb, g);
        if (sup) {
            /* backup superblock + GDT copy are written in step 2 */
            meta += 1 + gdt_blocks;
        }
        uint32_t used = meta + 2 + itb - start;
        memset(buf, 0, bs);
        bits_set(buf, 0, used);
        bits_set(buf, size, bs * 8);
        if (block_write(bd, (uint64_t)meta * spb, spb, buf) < 0) goto out;
        memset(buf, 0, bs);
        bits_set(buf, ipg, bs * 8);
        if (block_write(bd, (uint64_t)(meta + 1) * spb, spb, buf) < 0) goto out;
        uint64_t lba = (uint64_t)(meta + 2) * spb, left = (uint64_t)itb * spb;
        while (left) {
            uint32_t n = left > ZCHUNK / BLOCK_SECTOR ? ZCHUNK / BLOCK_SECTOR : (uint32_t)left;
            if (block_write(bd, lba, n, zero) < 0) goto out;
            lba += n;
            left -= n;
        }
        memset(&gd[g], 0, sizeof(gd[g]));
        gd[g].bg_block_bitmap = meta;
        gd[g].bg_inode_bitmap = meta + 1;
        gd[g].bg_inode_table = meta + 2;
        gd[g].bg_free_blocks_count = (uint16_t)(size - used);
        gd[g].bg_free_inodes_count = (uint16_t)ipg;
        add_free_blocks += size - used;
        add_inodes += ipg;
        if ((g - old_groups) % 8 == 7)
            LOGI("grow: %lu of %lu new groups written", (unsigned long)(g - old_groups + 1),
                 (unsigned long)(new_groups - old_groups));
    }

    /* The old last group may have been partial: its padding becomes free. */
    uint32_t og = old_groups - 1, og_start = fdb + og * bpg;
    uint32_t og_old_size = old_blocks - og_start;
    uint32_t og_new_size = new_blocks - og_start < bpg ? new_blocks - og_start : bpg;
    uint8_t *ogbm = NULL;
    if (og_new_size > og_old_size) {
        ogbm = malloc(bs);
        if (!ogbm || block_read(bd, (uint64_t)gd[og].bg_block_bitmap * spb, spb, ogbm) < 0) {
            free(ogbm);
            goto out;
        }
        bits_clear(ogbm, og_old_size, og_new_size);
        gd[og].bg_free_blocks_count = (uint16_t)(gd[og].bg_free_blocks_count + og_new_size - og_old_size);
        add_free_blocks += og_new_size - og_old_size;
    }

    /* 2. New superblock values, backups and GDT copies. */
    struct ext2_sb nsb = *sb;
    nsb.s_blocks_count = new_blocks;
    nsb.s_free_blocks_count = (uint32_t)(sb->s_free_blocks_count + add_free_blocks);
    nsb.s_inodes_count = new_groups * ipg;
    nsb.s_free_inodes_count = (uint32_t)(sb->s_free_inodes_count + add_inodes);
    nsb.s_r_blocks_count = (uint32_t)((uint64_t)sb->s_r_blocks_count * new_blocks / old_blocks);
    for (uint32_t g = 1; g < new_groups; g++) {
        if (!group_has_super(sb, g)) continue;
        uint32_t start = fdb + g * bpg;
        memset(buf, 0, bs);
        struct ext2_sb *bsb = (struct ext2_sb *)buf;
        memcpy(bsb, &nsb, sizeof(nsb));
        bsb->s_block_group_nr = (uint16_t)g;
        if (block_write(bd, (uint64_t)start * spb, spb, buf) < 0) { free(ogbm); goto out; }
        if (block_write(bd, (uint64_t)(start + 1) * spb, gdt_blocks * spb, gdt) < 0) { free(ogbm); goto out; }
    }
    if (ogbm) {
        if (block_write(bd, (uint64_t)gd[og].bg_block_bitmap * spb, spb, ogbm) < 0) { free(ogbm); goto out; }
        free(ogbm);
    }
    if (block_write(bd, (uint64_t)(fdb + 1) * spb, gdt_blocks * spb, gdt) < 0) goto out;

    /* 3. Commit. */
    nsb.s_block_group_nr = 0;
    if (block_write(bd, 2, 2, &nsb) < 0) goto out;
    LOGI("grow: done, %lu MB free of %lu MB", (unsigned long)(((uint64_t)nsb.s_free_blocks_count * bs) >> 20),
         (unsigned long)(((uint64_t)new_blocks * bs) >> 20));
    r = 1;
out:
    free(sb);
    free(gdt);
    free(buf);
    free(zero);
    return r;
}
