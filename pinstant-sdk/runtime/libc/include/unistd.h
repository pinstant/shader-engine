// SPDX-License-Identifier: MIT
// unistd.h - Pinstant SDK libc: the POSIX file calls ported code uses, over
// the stdio FILE layer (fcntl.h open). fd 0/1/2 are stdin/stdout/stderr
// (writes to 1 and 2 go to the kernel log).
#ifndef _UNISTD_H
#define _UNISTD_H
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

#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

int     unlink(const char *name);
int     access(const char *name, int mode);
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
off_t   lseek(int fd, off_t off, int whence);
int     close(int fd);
int     fsync(int fd);
int     rmdir(const char *name);
int     isatty(int fd);         /* always 0 */

#ifdef __cplusplus
}
#endif
#endif
