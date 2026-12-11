// SPDX-License-Identifier: MIT
// alloca.h - Pinstant SDK libc: stack allocation (the compiler's builtin).
// Mind the stack size: a program's stack is a fixed region (pin_abi.h
// PIN_MEM_STACK), so keep alloca for small buffers.
#ifndef _ALLOCA_H
#define _ALLOCA_H
#include <stddef.h>
#undef alloca
#define alloca(n) __builtin_alloca(n)
#endif
