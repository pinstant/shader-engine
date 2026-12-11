// SPDX-License-Identifier: MIT
// stdlib.h - Pinstant SDK libc subset (MIT; relicensed from the Pi400ConsoleProject by its authors).
#ifndef _STDLIB_H
#define _STDLIB_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#define RAND_MAX 0x7fffffff
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
typedef struct { int quot, rem; } div_t;
typedef struct { long quot, rem; } ldiv_t;
typedef struct { long long quot, rem; } lldiv_t;
void  *malloc(size_t n);
void  *calloc(size_t n, size_t m);
void  *realloc(void *p, size_t n);
void   free(void *p);
void  *aligned_alloc(size_t alignment, size_t size);
int    posix_memalign(void **out, size_t alignment, size_t size);
int    atoi(const char *s);
long   atol(const char *s);
double atof(const char *s);
long   strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
double strtod(const char *s, char **end);
float  strtof(const char *s, char **end);
void   qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
int    rand(void);
void   srand(unsigned s);
int    abs(int x);
long   labs(long x);
long long llabs(long long x);
div_t  div(int a, int b);
ldiv_t ldiv(long a, long b);
lldiv_t lldiv(long long a, long long b);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
long long atoll(const char *s);
long double strtold(const char *s, char **end);
void  *bsearch(const void *key, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
char  *getenv(const char *name);
int    system(const char *cmd);   // always -1
void   exit(int code) __attribute__((noreturn));
void   abort(void) __attribute__((noreturn));
int    atexit(void (*fn)(void));          // runs at exit/pin_exit (libpin)
// heap (libc extension; libpin sets it up from the kernel heap region)
void   libc_heap_init(void *base, size_t size);
size_t libc_heap_used(void);
size_t libc_heap_size(void);
#ifdef __cplusplus
}
#endif
#endif
