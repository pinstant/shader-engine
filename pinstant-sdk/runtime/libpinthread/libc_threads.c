/* SPDX-License-Identifier: MIT */
#include <pinstant/pin_thread_libc.h>
#include <pinstant/pin_abi.h>
#include <libc_thread_hooks.h>
#include <errno.h>
#include <stddef.h>

static const struct pin_threads_api *runtime;
static struct local_error { uint64_t generation; int used, value; }
    errors[PIN_THREAD_MAX_WORKERS+1];
static int *local_errno(void) {
    uint32_t index = runtime->context_index();
    if (index > PIN_THREAD_MAX_WORKERS) return NULL;
    uint64_t generation = runtime->current();
    struct local_error *e = &errors[index];
    // Only this live context accesses its cell. A reused slot receives a new
    // generation after the previous context has retired, and starts at errno=0.
    if (!e->used || e->generation != generation) {
        e->value = 0; e->generation = generation; e->used = 1;
    }
    return &e->value;
}
static int wait_word(volatile uint32_t *p, uint32_t value, uint64_t timeout) {
    return runtime->wait_word(p,value,timeout);
}
static int wake_word(volatile uint32_t *p, uint32_t count) {
    return runtime->wake_word(p,count);
}
static const struct libc_thread_hooks hooks = {local_errno,wait_word,wake_word};
int pin_thread_libc_init(const struct pin_threads_api *api) {
    if (!api || api->abi_major != PIN_THREADS_ABI || api->abi_minor < 2 ||
        api->size < offsetof(struct pin_threads_api,context_index)+sizeof(api->context_index) ||
        !api->context_index || !api->current || !api->query || !api->wait_word || !api->wake_word)
        return PIN_E_NOSYS;
    if (api->context_index() != 0) return PIN_E_ACCES;
    if (runtime) return runtime == api ? 0 : PIN_E_BUSY;
    struct pin_thread_caps caps = {.size=sizeof(caps)};
    int r = api->query(&caps);
    if (r) return r;
    if (caps.max_workers > PIN_THREAD_MAX_WORKERS || !(caps.flags & PIN_THREAD_CONTEXT_INDEX))
        return PIN_E_NOSYS;
    int saved_errno = errno;
    runtime = api;
    errors[0] = (struct local_error){0,1,saved_errno};
    if (libc_thread_hooks_install(&hooks)) { runtime = NULL; return PIN_E_BUSY; }
    return 0;
}
