/* SPDX-License-Identifier: MIT */
#ifndef PIN_THREAD_LIBC_H
#define PIN_THREAD_LIBC_H
#include <pinstant/pin_threads.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Main context, once before workers. Enables blocking heap contention and
 * generation-aware errno storage without changing the application's TLS.
 * This does not make stdio, file handles or ordinary ABI calls worker-safe. */
int pin_thread_libc_init(const struct pin_threads_api *);
#ifdef __cplusplus
}
#endif
#endif
