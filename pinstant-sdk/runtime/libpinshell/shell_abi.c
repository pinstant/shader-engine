// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_abi.c - the only libpinshell file that includes pin_abi.h (see
// pinshell_int.h): thin wrappers over the privileged kernel calls.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pinstant/pin.h>
#include "pinshell_int.h"
#include "pinsys_int.h"                 // pinsys_write_file (atomic)

#define A (__pin_abi)

_Static_assert(PSA_E_INVAL == PIN_E_INVAL && PSA_E_NOSYS == PIN_E_NOSYS && PSA_E_NOENT == PIN_E_NOENT &&
               PSA_E_ACCES == PIN_E_ACCES && PSA_E_BUSY == PIN_E_BUSY, "PSA_E_* must match PIN_E_*");

int psa_card_info(psa_card_t *o)
{
    struct pin_card_info ci;
    memset(&ci, 0, sizeof ci);
    ci.size = sizeof ci;
    memset(o, 0, sizeof *o);
    int r = A->card_info(&ci);
    if (r < 0) return r;
    o->state = (int)ci.state;
    o->fs = (int)ci.fs;
    o->read_only = (int)ci.read_only;
    o->format = ci.format;
    o->progress = ci.progress;
    o->generation = ci.generation;
    o->size_bytes = ci.size_bytes;
    o->free_bytes = ci.free_bytes;
    memcpy(o->label, ci.label, sizeof o->label);
    memcpy(o->volume_id, ci.volume_id, sizeof o->volume_id);
    memcpy(o->error, ci.error, sizeof o->error);
    memcpy(o->busy_text, ci.busy_text, sizeof o->busy_text);
    o->label[sizeof o->label - 1] = o->volume_id[sizeof o->volume_id - 1] = 0;
    o->error[sizeof o->error - 1] = o->busy_text[sizeof o->busy_text - 1] = 0;
    return 0;
}

int psa_card_format(void) { return A->card_format(0); }
int psa_card_adopt(void) { return A->card_adopt(0); }

int psa_app_scan(psa_app_t *out, int max, int first)
{
    struct pin_app_entry e[16];
    int n = 0;
    while (n < max) {
        int want = max - n < 16 ? max - n : 16;
        int k = A->app_scan(e, (uint32_t)want, (uint32_t)(first + n));
        if (k <= 0) return n ? n : k;
        for (int i = 0; i < k; i++) {
            psa_app_t *a = &out[n + i];
            memset(a, 0, sizeof *a);
            memcpy(a->id, e[i].id, sizeof a->id);
            a->id[64] = 0;
            a->shell = e[i].type == PIN_APP_SHELL;
            a->playable = e[i].playable;
            a->version = (int)e[i].version;
            a->sdk_api = (int)e[i].sdk_api;
        }
        n += k;
        if (k < want) break;
    }
    return n;
}

int psa_app_launch(const char *id) { return A->app_launch(id, "", PIN_LAUNCH_F_NONE); }
int psa_app_suspended(char id[65]) { return A->app_suspended(id); }
int psa_app_resume(void) { return A->app_resume(); }
int psa_app_quit_suspended(uint32_t grace_ms) { return A->app_quit_suspended(grace_ms); }

int psa_net(char ip[16])
{
    struct pin_net_info ni;
    memset(&ni, 0, sizeof ni);
    ni.size = sizeof ni;
    ip[0] = 0;
    if (A->net_info(&ni) < 0) return -1;
    snprintf(ip, 16, "%u.%u.%u.%u", ni.ipv4[0], ni.ipv4[1], ni.ipv4[2], ni.ipv4[3]);
    return (ni.flags & PIN_NET_LINK ? 1 : 0) | (ni.flags & PIN_NET_CONFIGURED ? 2 : 0);
}

uint64_t psa_now_ms(void) { return A->time_us() / 1000; }
void psa_yield(void) { A->sys_yield(); }           // a pause point: the kernel moves packets only there
int64_t psa_utc_s(void) { int64_t us = 0; A->time_utc(&us); return us / 1000000; }

int psa_setting_get(const char *key, char *val, int cap)
{
    if (cap > 0) val[0] = 0;
    int r = A->sys_setting_get(key, val, (uint32_t)cap);
    if (r < 0 && cap > 0) val[0] = 0;
    return r;
}

const char *psa_self_id(void) { return pin_game_id(); }

int psa_last_run(char *id, int idsz, int *status)
{
    const struct pin_boot *b = pin_boot_info();
    if (!b || !b->last_app_id || !b->last_app_id[0]) return -1;
    if (b->launch_reason != PIN_LAUNCH_APP_EXITED && b->launch_reason != PIN_LAUNCH_APP_CRASHED) return -1;
    if (id && idsz > 0) snprintf(id, (size_t)idsz, "%s", b->last_app_id);
    if (status) *status = b->last_exit_code;
    return 0;
}

static uint32_t root_of(int r)
{
    return r == PSA_ROOT_APPS ? PIN_ROOT_APPS : r == PSA_ROOT_SYSTEM ? PIN_ROOT_SYSTEM : r == PSA_ROOT_GAME ? PIN_ROOT_GAME : PIN_ROOT_CARD;
}

void *psa_read(int root, const char *path, size_t *len)
{
    struct pin_stat st;
    uint32_t rt = root_of(root);
    if (A->fs_stat(rt, path, &st) < 0 || st.type != PIN_FT_FILE || st.size > (256u << 20)) return 0;
    uint8_t *b = malloc((size_t)st.size + 1);
    if (!b) return 0;
    int fd = A->fs_open(rt, path, PIN_O_READ);
    if (fd < 0) { free(b); return 0; }
    size_t got = 0;
    while (got < st.size) {
        int64_t k = A->fs_read(fd, b + got, st.size - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    A->fs_close(fd);
    if (got != st.size) { free(b); return 0; }
    b[got] = 0;
    if (len) *len = got;
    return b;
}

int psa_list(int root, const char *dir, void (*fn)(const char *, int, uint64_t, void *), void *ctx)
{
    int fd = A->fs_open(root_of(root), dir, PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return fd;
    struct pin_dirent e;
    int n = 0;
    while (A->fs_readdir(fd, &e) == 1) {
        e.name[sizeof e.name - 1] = 0;
        if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
        fn(e.name, e.type == PIN_FT_DIR, e.size, ctx);
        n++;
    }
    A->fs_close(fd);
    return n;
}

int psa_exists(int root, const char *path)
{
    struct pin_stat st;
    return A->fs_stat(root_of(root), path, &st) >= 0;
}

int psa_write(int root, const char *path, const void *data, size_t len)
{
    return pinsys_write_file(root_of(root), path, data, len);
}

int psa_rmtree(int root, const char *path) { return pinsys_rmtree(root_of(root), path); }

void psa_exit(int code) { pin_exit(code); }

// ---- remote tools (rc5). Guarded: a shell built with abi_min_minor may run
// on a kernel whose table ends before them.
int psa_remote_status(psa_remote_t *o)
{
    memset(o, 0, sizeof *o);
    if (!PIN_ABI_HAS(A, remote_status)) return PSA_E_NOSYS;
    struct pin_remote_status rs;
    memset(&rs, 0, sizeof rs);
    rs.size = sizeof rs;
    int r = A->remote_status(&rs);
    if (r < 0) return r;
    o->enabled = !!(rs.flags & PIN_REMOTE_ENABLED);
    o->listening = !!(rs.flags & PIN_REMOTE_LISTENING);
    o->forced = !!(rs.flags & PIN_REMOTE_FORCED);
    o->port = rs.port;
    o->n_paired = rs.n_paired;
    o->code_expires_s = rs.code_expires_s;
    memcpy(o->pairing_code, rs.pairing_code, sizeof o->pairing_code);
    o->pairing_code[sizeof o->pairing_code - 1] = 0;
    if (rs.ipv4[0] | rs.ipv4[1] | rs.ipv4[2] | rs.ipv4[3])
        snprintf(o->ip, sizeof o->ip, "%u.%u.%u.%u", rs.ipv4[0], rs.ipv4[1], rs.ipv4[2], rs.ipv4[3]);
    return 0;
}

int psa_remote_set_enabled(int on)
{
    return PIN_ABI_HAS(A, remote_set_enabled) ? A->remote_set_enabled(on ? 1u : 0u) : PSA_E_NOSYS;
}

int psa_remote_client(int i, char id[24], char name[64], int64_t *paired, int64_t *last_seen)
{
    if (i < 0) return PSA_E_INVAL;
    if (!PIN_ABI_HAS(A, remote_client)) return PSA_E_NOSYS;
    struct pin_remote_client c;
    memset(&c, 0, sizeof c);
    int r = A->remote_client((uint32_t)i, &c);
    if (r < 0) return r;
    memcpy(id, c.id, 24);
    id[23] = 0;
    memcpy(name, c.name, 64);
    name[63] = 0;
    *paired = c.paired_unix_s;
    *last_seen = c.last_seen_unix_s;
    return 0;
}

int psa_remote_revoke(const char *id)
{
    return PIN_ABI_HAS(A, remote_revoke) ? A->remote_revoke(id) : PSA_E_NOSYS;
}

void psa_log(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    pin_logl(PIN_LOG_INFO, "pinshell: %s", b);
}

static void (*ev_fn)(int, int);
static void (*ev_prev)(const struct pin_event *);
static void ev_hook(const struct pin_event *e)
{
    if (ev_fn) {
        if (e->type == PIN_EV_CARD_CHANGED) ev_fn(PSA_EV_CARD, e->value);
        else if (e->type == PIN_EV_NET_CHANGED) ev_fn(PSA_EV_NET, e->value);
        else if (e->type == PIN_EV_JOB_DONE) ev_fn(PSA_EV_JOB, e->value);
    }
    if (ev_prev) ev_prev(e);
}

void psa_hook_events(void (*fn)(int type, int value))
{
    ev_fn = fn;
    if (pin_input_event_hook != ev_hook) {
        ev_prev = pin_input_event_hook;
        pin_input_event_hook = ev_hook;
    }
}

// ------------------------------------------------------------------ audio (shell_sound.c)
int psa_audio_open(uint32_t rate, uint32_t channels, uint32_t buffer_frames)
{
    if (!PIN_ABI_HAS(A, audio_open) || !A->audio_open) return PSA_E_NOSYS;
    struct pin_audio_config c = { rate, channels, PIN_AUDIO_S16, buffer_frames };
    return A->audio_open(&c) == 0 && c.rate == rate && c.channels == channels ? 0 : PSA_E_NOSYS;
}
int psa_audio_write(const int16_t *frames, uint32_t count)
{
    int n = A->audio_write ? A->audio_write(frames, count) : 0;
    return n > 0 ? n : 0;
}
int psa_audio_queued(void) { return A->audio_queued ? A->audio_queued() : 0; }

// rc13: all tail accesses are guarded for older kernels.
#include <pinstant/pin_storage.h>
int pin_shell_migration_plan(uint32_t options, struct pin_storage_migration *out)
{ return pin_storage_migration_plan(options, out); }
int pin_shell_migration_start(uint64_t token, uint32_t selected_flags)
{ return pin_storage_migration_start(token, selected_flags); }
int pin_shell_migration_status(struct pin_storage_migration *out)
{ return pin_storage_migration_status(out); }
