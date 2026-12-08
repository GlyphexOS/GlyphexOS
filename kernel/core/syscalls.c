/*
 * GlyphexOS - newlib system call layer.
 *
 * Maps the C library's POSIX calls onto the VFS so ordinary code can use
 * open/read/write/printf/fopen/mkdir/opendir like on any Unix.
 */
#include <glyphex/vfs.h>
#include <glyphex/kernel.h>
#include <glyphex/time.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <dirent.h>

#undef errno
extern int errno;

static inline int ret(int r)
{
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return r;
}

int _open(const char *path, int flags, ...)
{
    va_list ap;
    va_start(ap, flags);
    mode_t mode = (flags & O_CREAT) ? (mode_t)va_arg(ap, int) : 0;
    va_end(ap);
    return ret(vfs_open(path, flags, mode));
}

int _close(int fd)                          { return ret(vfs_close(fd)); }
int _read(int fd, void *buf, size_t n)      { return ret((int)vfs_read(fd, buf, n)); }
int _write(int fd, const void *buf, size_t n) { return ret((int)vfs_write(fd, buf, n)); }
off_t _lseek(int fd, off_t off, int whence) { return ret((int)vfs_lseek(fd, off, whence)); }
int _fstat(int fd, struct stat *st)         { return ret(vfs_fstat(fd, st)); }
int _stat(const char *path, struct stat *st) { return ret(vfs_stat(path, st)); }
int _isatty(int fd)                         { return vfs_isatty(fd); }
int _unlink(const char *path)               { return ret(vfs_unlink(path)); }
int _link(const char *a, const char *b)     { (void)a; (void)b; errno = EMLINK; return -1; }
int _fsync(int fd)                          { return ret(vfs_fsync(fd)); }

int fsync(int fd)                           { return ret(vfs_fsync(fd)); }
int ftruncate(int fd, off_t len)            { return ret(vfs_ftruncate(fd, len)); }
int mkdir(const char *path, mode_t mode)    { return ret(vfs_mkdir(path, mode)); }
int _mkdir(const char *path, mode_t mode)   { return ret(vfs_mkdir(path, mode)); }
int rmdir(const char *path)                 { return ret(vfs_rmdir(path)); }
int rename(const char *a, const char *b)    { return ret(vfs_rename(a, b)); }
int _rename(const char *a, const char *b)   { return ret(vfs_rename(a, b)); }
int symlink(const char *t, const char *p)   { return ret(vfs_symlink(t, p)); }
ssize_t readlink(const char *p, char *b, size_t n) { return ret(vfs_readlink(p, b, n)); }
int chdir(const char *path)                 { return ret(vfs_chdir(path)); }
int dup2(int a, int b)                      { return ret(vfs_dup2(a, b)); }
int lstat(const char *path, struct stat *st) { return ret(vfs_stat(path, st)); }

char *getcwd(char *buf, size_t size)
{
    const char *c = vfs_getcwd();
    if (!buf) return strdup(c);
    if (strlen(c) + 1 > size) { errno = ERANGE; return NULL; }
    strcpy(buf, c);
    return buf;
}

int _gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    uint64_t us = uptime_us();
    tv->tv_sec = (time_t)(time_wallclock_valid() ? time_wallclock() : us / 1000000u);
    tv->tv_usec = (suseconds_t)(us % 1000000u);
    return 0;
}

clock_t _times(struct tms *t)
{
    clock_t c = (clock_t)(uptime_us() / (1000000u / CLOCKS_PER_SEC));
    if (t) {
        t->tms_utime = c;
        t->tms_stime = 0;
        t->tms_cutime = 0;
        t->tms_cstime = 0;
    }
    return c;
}

int _getpid(void)                           { return 1; }
int _kill(int pid, int sig)                 { (void)pid; (void)sig; errno = EINVAL; return -1; }

void _exit(int status)
{
    panic("_exit(%d) called", status);
}

/* ---- heap ---- */

extern char _heap_start[], _heap_end[];
static char *heap_top = _heap_start;

void *_sbrk(ptrdiff_t incr)
{
    char *prev = heap_top;
    if (heap_top + incr > _heap_end || heap_top + incr < _heap_start) {
        errno = ENOMEM;
        return (void *)-1;
    }
    heap_top += incr;
    return prev;
}

size_t heap_used(void)  { return (size_t)(heap_top - _heap_start); }
size_t heap_total(void) { return (size_t)(_heap_end - _heap_start); }

/* ---- directories (see include/sys/dirent.h) ---- */

DIR *opendir(const char *path)
{
    vfs_dir_t *d;
    int r = vfs_opendir(path, &d);
    if (r < 0) { errno = -r; return NULL; }
    DIR *dir = calloc(1, sizeof(*dir));
    if (!dir) { vfs_closedir(d); errno = ENOMEM; return NULL; }
    dir->handle = d;
    return dir;
}

struct dirent *readdir(DIR *dir)
{
    struct vfs_dirent de;
    int r = vfs_readdir(dir->handle, &de);
    if (r <= 0) {
        if (r < 0) errno = -r;
        return NULL;
    }
    dir->ent.d_ino = de.ino;
    dir->ent.d_type = de.type;
    strncpy(dir->ent.d_name, de.name, sizeof(dir->ent.d_name) - 1);
    dir->ent.d_name[sizeof(dir->ent.d_name) - 1] = '\0';
    return &dir->ent;
}

int closedir(DIR *dir)
{
    int r = vfs_closedir(dir->handle);
    free(dir);
    return ret(r);
}

/* No C++ static constructors need _init/_fini, but __libc_init_array calls them. */
void _init(void) {}
void _fini(void) {}
