/*
 * GlyphexOS - <dirent.h> support (newlib's <dirent.h> includes this file).
 */
#ifndef _SYS_DIRENT_H
#define _SYS_DIRENT_H

#include <stdint.h>

#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12

struct dirent {
    uint32_t d_ino;
    uint8_t  d_type;
    char     d_name[256];
};

typedef struct {
    void          *handle;
    struct dirent  ent;
} DIR;

DIR           *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int            closedir(DIR *dir);

#endif
