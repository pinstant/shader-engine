// SPDX-License-Identifier: MIT
// fcntl.h - Pinstant SDK libc: POSIX open() over the stdio FILE layer
// (same path rules as fopen: the save folder over the game folder; see
// stdio.h). O_TRUNC / O_CREAT of a new file write it crash-safely: the data
// appears under its name at close().
#ifndef _FCNTL_H
#define _FCNTL_H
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

#define O_RDONLY    0x0000
#define O_WRONLY    0x0001
#define O_RDWR      0x0002
#define O_ACCMODE   0x0003
#define O_CREAT     0x0040
#define O_EXCL      0x0080
#define O_NOCTTY    0x0100
#define O_TRUNC     0x0200
#define O_APPEND    0x0400
#define O_NONBLOCK  0x0800
#define O_CLOEXEC   0x80000
#define O_BINARY    0           /* no text mode */
#define O_TEXT      0

int open(const char *path, int flags, ...);
int creat(const char *path, mode_t mode);

#ifdef __cplusplus
}
#endif
#endif
