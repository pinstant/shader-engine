/* sys/types.h - Pinstant SDK libc: the POSIX type names ported code expects.
 * There is no POSIX underneath (docs/porting-guide.md). SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors */
#ifndef _PIN_SYS_TYPES_H
#define _PIN_SYS_TYPES_H
#include <stddef.h>
#include <stdint.h>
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
typedef long time_t;      /* same as <time.h> */
#endif
