// SPDX-License-Identifier: MIT
// sys/stat.h - Pinstant SDK libc: stat()/fstat() (same path rules as
// fopen: the save folder over the game folder) and mkdir (save folder).
// Times are the file's modification time for all three; there are no
// owners, links or permissions (st_mode is 0644 files / 0755 folders).
#ifndef _SYS_STAT_H
#define _SYS_STAT_H
#ifdef __cplusplus
extern "C" {
#endif
/* own typedefs, not <sys/types.h>: ports bring stand-ins of that */
#include <stddef.h>
#ifndef _PIN_SSIZE_T
#define _PIN_SSIZE_T
typedef long ssize_t;
#endif
#ifndef _PIN_OFF_T
#define _PIN_OFF_T
typedef long off_t;
#endif
#ifndef _PIN_MODE_T
#define _PIN_MODE_T
typedef unsigned int mode_t;
#endif
typedef long time_t;

#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_IFCHR  0020000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_IRUSR 0400
#define S_IWUSR 0200
#define S_IXUSR 0100
#define S_IRWXU 0700

struct stat {
    unsigned long st_dev, st_ino;
    mode_t   st_mode;
    unsigned st_nlink, st_uid, st_gid;
    off_t    st_size;
    long     st_blksize, st_blocks;
    time_t   st_atime, st_mtime, st_ctime;
};

int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *name, int mode);

#ifdef __cplusplus
}
#endif
#endif
