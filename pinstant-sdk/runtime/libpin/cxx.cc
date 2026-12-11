// cxx.cc - libpin C++ runtime support (freestanding, no exceptions/RTTI):
// operator new/delete over the SDK heap (incl. sized, aligned, nothrow),
// __cxa_pure_virtual, thread-safe-static guards (single-threaded), and
// __cxa_atexit / __dso_handle (destructors of statics run at pin_exit).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <new>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

extern "C" void pin_panic(const char *fmt, ...) __attribute__((noreturn));
extern "C" int atexit(void (*fn)(void));
extern "C" int __pin_atexit(void (*fn)(void *), void *arg);

namespace std { const nothrow_t nothrow{}; }

static void *alloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) pin_panic("C++: out of memory (operator new %lu bytes)", (unsigned long)n);
    return p;
}

// Aligned allocations: over-allocate, keep the original pointer just below.
static void *alloc_aligned(size_t n, size_t a, bool nothrow)
{
    if (a <= 16) { void *p = malloc(n ? n : 1); if (!p && !nothrow) alloc(n); return p; }
    uint8_t *raw = (uint8_t *)malloc(n + a + sizeof(void *));
    if (!raw) { if (nothrow) return nullptr; pin_panic("C++: out of memory (aligned new %lu bytes)", (unsigned long)n); }
    uintptr_t p = ((uintptr_t)raw + sizeof(void *) + a - 1) & ~(uintptr_t)(a - 1);
    ((void **)p)[-1] = raw;
    return (void *)p;
}
static void free_aligned(void *p, size_t a)
{
    if (!p) return;
    if (a <= 16) free(p);
    else free(((void **)p)[-1]);
}

void *operator new(size_t n) { return alloc(n); }
void *operator new[](size_t n) { return alloc(n); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
void *operator new(size_t n, std::align_val_t a) { return alloc_aligned(n, (size_t)a, false); }
void *operator new[](size_t n, std::align_val_t a) { return alloc_aligned(n, (size_t)a, false); }
void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }
void operator delete(void *p, std::align_val_t a) noexcept { free_aligned(p, (size_t)a); }
void operator delete[](void *p, std::align_val_t a) noexcept { free_aligned(p, (size_t)a); }
void operator delete(void *p, size_t, std::align_val_t a) noexcept { free_aligned(p, (size_t)a); }
void operator delete[](void *p, size_t, std::align_val_t a) noexcept { free_aligned(p, (size_t)a); }

extern "C" {
void *__dso_handle = &__dso_handle;
void __cxa_pure_virtual(void) { pin_panic("C++: pure virtual function called"); }
void __cxa_deleted_virtual(void) { pin_panic("C++: deleted virtual function called"); }
// One thread: a guard is "done" once its first byte is non-zero.
int  __cxa_guard_acquire(uint64_t *g) { return *(volatile uint8_t *)g == 0; }
void __cxa_guard_release(uint64_t *g) { *(volatile uint8_t *)g = 1; }
void __cxa_guard_abort(uint64_t *g) { (void)g; }
int  __cxa_atexit(void (*fn)(void *), void *arg, void *dso) { (void)dso; return __pin_atexit(fn, arg); }
}
