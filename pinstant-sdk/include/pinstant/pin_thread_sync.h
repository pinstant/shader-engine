/* SPDX-License-Identifier: MIT
 * User-memory mutex/condition primitives over the PTH1 wait/wake contract.
 * No libc, global errno or ordinary ABI calls. Zero-initialize before use.
 * Mutexes are nonrecursive; only their owner may unlock them.
 */
#ifndef PIN_THREAD_SYNC_H
#define PIN_THREAD_SYNC_H
#include <pinstant/pin_abi.h>
#include <pinstant/pin_threads.h>
struct pin_thread_mutex { uint32_t state; };
struct pin_thread_cond { uint32_t sequence; };
static inline int pin_thread_sync_available(const struct pin_threads_api *a) {
    return a && a->abi_major == PIN_THREADS_ABI &&
        a->size >= offsetof(struct pin_threads_api, clock_us)+sizeof(a->clock_us) &&
        a->clock_us && a->wait_word && a->wake_word;
}
static inline int pin_thread_mutex_lock(const struct pin_threads_api *a,
                                        struct pin_thread_mutex *m, uint64_t timeout) {
    if (!m) return PIN_E_INVAL;
    if (!pin_thread_sync_available(a)) return PIN_E_NOSYS;
    uint64_t start = a->clock_us();
    for (;;) {
        uint32_t expected = 0;
        if (__atomic_compare_exchange_n(&m->state, &expected, 1, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
        uint64_t remaining = UINT64_MAX;
        if (timeout != UINT64_MAX) {
            uint64_t elapsed = a->clock_us()-start;
            if (elapsed >= timeout) return PIN_E_TIMEDOUT;
            remaining = timeout-elapsed;
        }
        int r = a->wait_word(&m->state, 1, remaining);
        if (r && r != PIN_E_AGAIN) return r;
    }
}
static inline int pin_thread_mutex_unlock(const struct pin_threads_api *a,
                                          struct pin_thread_mutex *m) {
    if (!m) return PIN_E_INVAL;
    if (!pin_thread_sync_available(a)) return PIN_E_NOSYS;
    if (!__atomic_exchange_n(&m->state, 0, __ATOMIC_RELEASE)) return PIN_E_INVAL;
    int r = a->wake_word(&m->state, 1);
    return r < 0 ? r : 0;
}
static inline int pin_thread_cond_wait(const struct pin_threads_api *a,
                                       struct pin_thread_cond *c,
                                       struct pin_thread_mutex *m, uint64_t timeout) {
    if (!c || !m) return PIN_E_INVAL;
    if (!pin_thread_sync_available(a)) return PIN_E_NOSYS;
    uint32_t seq = __atomic_load_n(&c->sequence, __ATOMIC_ACQUIRE);
    int r = pin_thread_mutex_unlock(a, m);
    if (r) return r;
    // Saturation avoids a 32-bit wrap making an old registration look new.
    // At saturation, return a permitted spurious wake rather than losing one.
    if (seq == UINT32_MAX) {
        if (a->yield) a->yield();
        r = timeout == 0 ? PIN_E_TIMEDOUT : 0;
    } else {
        r = a->wait_word(&c->sequence, seq, timeout);
    }
    int lock = pin_thread_mutex_lock(a, m, UINT64_MAX);
    if (lock) return lock;
    return r == PIN_E_AGAIN ? 0 : r;
}
static inline int pin_thread_cond_signal(const struct pin_threads_api *a,
                                         struct pin_thread_cond *c, uint32_t count) {
    if (!c) return PIN_E_INVAL;
    if (!pin_thread_sync_available(a)) return PIN_E_NOSYS;
    uint32_t value = __atomic_load_n(&c->sequence, __ATOMIC_RELAXED);
    while (value != UINT32_MAX && !__atomic_compare_exchange_n(&c->sequence,
           &value, value+1, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    int r = a->wake_word(&c->sequence, count);
    return r < 0 ? r : 0;
}
#endif
