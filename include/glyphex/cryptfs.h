/*
 * GlyphexOS - encrypted home folders (userspace/system/cryptfs.c).
 */
#ifndef GLYPHEX_CRYPTFS_H
#define GLYPHEX_CRYPTFS_H

#include <stdint.h>
#include <glyphex/vfs.h>

extern const struct fs_ops cryptfs_ops;
/* The private data for vfs_mount(..., &cryptfs_ops, fs, false): the volume in
 * cipherdir (a path inside the lower mount) with its master key. */
void *cryptfs_new(struct mount *lower, const char *cipherdir_in_lower, const uint8_t master[32]);

#endif
