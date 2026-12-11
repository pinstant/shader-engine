// start.c - libpin: C entry, ABI table, heap, logging, time, exit.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <pinstant/pin.h>

const struct pin_abi *__pin_abi;
static const struct pin_boot *boot;
static uint64_t t_start;

extern void (*libc_console_hook)(const char *s);
extern void (*libc_exit_hook)(int code);
int __pin_start_c(const struct pin_boot *b);

// C/C++ constructors (static PIE: the linker script collects them)
typedef void (*initfn)(void);
extern initfn __init_array_start[] __attribute__((weak));
extern initfn __init_array_end[] __attribute__((weak));
/* Optional platform-library setup after heap/ABI hooks, before constructors. */
void __attribute__((weak,noinline)) __pin_platform_init(void) { }

const struct pin_boot *pin_boot_info(void) { return boot; }
const char *pin_game_id(void) { return boot && boot->game_id ? boot->game_id : ""; }

void pin_log_str(int level, const char *s)
{
    if (__pin_abi) __pin_abi->sys_log(level, s, strlen(s));
}

static void vlog(int level, const char *fmt, va_list ap)
{
    char b[512];
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    if (n == 0 || b[n - 1] != '\n') { b[n++] = '\n'; b[n] = 0; }
    pin_log_str(level, b);
}

void pin_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(PIN_LOG_INFO, fmt, ap); va_end(ap); }
void pin_logl(int level, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(level, fmt, ap); va_end(ap); }

// atexit / __cxa_atexit handlers, then .fini_array, run once at pin_exit
#define MAX_ATEXIT 64
static struct { void (*fn)(void *); void *arg; } atexit_fns[MAX_ATEXIT];
static int n_atexit, exiting;
extern initfn __fini_array_start[] __attribute__((weak));
extern initfn __fini_array_end[] __attribute__((weak));

int __pin_atexit(void (*fn)(void *), void *arg)
{
    if (n_atexit >= MAX_ATEXIT) return -1;
    atexit_fns[n_atexit].fn = fn;
    atexit_fns[n_atexit].arg = arg;
    n_atexit++;
    return 0;
}
static void call0(void *f) { ((void (*)(void))f)(); }
int atexit(void (*fn)(void)) { return __pin_atexit(call0, (void *)fn); }

void pin_exit(int code)
{
    if (!exiting) {
        exiting = 1;
        while (n_atexit > 0) { n_atexit--; atexit_fns[n_atexit].fn(atexit_fns[n_atexit].arg); }
        if (__fini_array_start)
            for (initfn *f = __fini_array_end; f > __fini_array_start;) (*--f)();
    }
    fflush(stdout);
    __pin_abi->sys_exit(code);
}

void pin_panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(PIN_LOG_ERROR, fmt, ap);
    va_end(ap);
    pin_exit(1);
}

uint64_t pin_time_us(void) { return __pin_abi->time_us(); }
double   pin_time(void) { return (double)(__pin_abi->time_us() - t_start) * 1e-6; }
void     pin_sleep_us(uint64_t us) { __pin_abi->time_sleep_us(us); }
int      pin_utc(int64_t *unix_us) { return __pin_abi->time_utc(unix_us); }
void     pin_yield(void) { __pin_abi->sys_yield(); }
void     pin_cache_clean(const void *a, size_t n) { __pin_abi->mem_cache_clean(a, n); }
void     pin_cache_invalidate(void *a, size_t n) { __pin_abi->mem_cache_invalidate(a, n); }

// libc hooks
time_t time(time_t *t)
{
    int64_t us = 0;
    if (__pin_abi) __pin_abi->time_utc(&us);
    time_t s = (time_t)(us / 1000000);
    if (t) *t = s;
    return s;
}
clock_t clock(void) { return (clock_t)(__pin_abi->time_us() - t_start); }

void __pin_heap_init(void)
{
    struct pin_mem_region r;
    if (!__pin_abi || __pin_abi->mem_region(PIN_MEM_HEAP, &r) < 0 || r.size < 4096) {
        pin_log_str(PIN_LOG_ERROR, "libpin: no heap region\n");
        if (__pin_abi) __pin_abi->sys_exit(3);
        for (;;) ;
    }
    libc_heap_init((void *)(uintptr_t)r.base, (size_t)r.size);
}

static void console_hook(const char *s) { pin_log_str(PIN_LOG_INFO, s); }
static void exit_hook(int code) { pin_exit(code); }

/* pin_note.c's ELF note: the table size this program asked the loader for */
struct pin_note {
    uint32_t namesz, descsz, type;
    char name[12];
    struct pin_elf_note_desc desc;
};
extern const struct pin_note __pin_note;

int __pin_start_c(const struct pin_boot *b)
{
    if (!b || b->magic != PIN_BOOT_MAGIC || !b->get_abi) return -100;
    boot = b;
    __pin_abi = b->get_abi(PIN_ABI_MAJOR, __pin_note.desc.abi_min_size);
    if (!__pin_abi) return -4;          // kernel does not serve our ABI major (games.h: -4)
    t_start = __pin_abi->time_us();
    __pin_heap_init();
    libc_console_hook = console_hook;
    libc_exit_hook = exit_hook;
    __pin_platform_init();
    if (__init_array_start)
        for (initfn *f = __init_array_start; f < __init_array_end; f++) (*f)();
    char *noargs[2] = { (char *)pin_game_id(), 0 };
    int argc = b->argc > 0 && b->argv ? b->argc : 1;
    char **argv = b->argc > 0 && b->argv ? b->argv : noargs;
    int code = pin_main(argc, argv);
    pin_exit(code);
}
