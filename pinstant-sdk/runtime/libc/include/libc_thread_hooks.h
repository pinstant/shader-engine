/* SPDX-License-Identifier: MIT
 * Installed once before starting workers. The vtable must outlive the process.
 */
#ifndef LIBC_THREAD_HOOKS_H
#define LIBC_THREAD_HOOKS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct libc_thread_hooks {
    int *(*errno_location)(void);
    int (*wait_word)(volatile uint32_t *, uint32_t, uint64_t);
    int (*wake_word)(volatile uint32_t *, uint32_t);
};
int libc_thread_hooks_install(const struct libc_thread_hooks *);
/* Optional cooperative worker checkpoint, called only after releasing the
 * allocator metadata lock. Installed before workers; vtable above unchanged. */
int libc_thread_checkpoint_install(void (*checkpoint)(void));
#ifdef __cplusplus
}
#endif
#endif
