/*
 * pin.h - libpin, the Pinstant SDK runtime a game links statically.
 *
 * You write:   int pin_main(int argc, char **argv);
 * libpin's crt0 (the ELF entry _pin_start) gets the kernel ABI table, sets
 * up the heap (malloc), stdout -> log, the stack, then calls pin_main. When
 * pin_main returns, the game exits back to the dashboard with that code.
 *
 * Everything here is SDK code compiled into your game: it can change
 * between SDK releases without breaking games already built. Only
 * pin_abi.h is the kernel contract.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_H
#define PINSTANT_PIN_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin_abi.h>
#include <pinstant/pin_version.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- entry (you implement this) ---- */
int pin_main(int argc, char **argv);

/* ---- the raw kernel table (valid from before pin_main until exit) ---- */
extern const struct pin_abi *__pin_abi;
static inline const struct pin_abi *pin_abi(void) { return __pin_abi; }
const struct pin_boot *pin_boot_info(void);
const char *pin_game_id(void);                  /* "com.example.game" */

/* ---- logging (kernel log: serial/on-screen debug overlay on dev kernels) ---- */
void pin_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void pin_logl(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void pin_log_str(int level, const char *s);

/* ---- lifetime ---- */
void pin_exit(int code) __attribute__((noreturn));   /* back to the dashboard */
/* Fatal error: logs, shows nothing else, exits with code 1. */
void pin_panic(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

/* ---- time ---- */
uint64_t pin_time_us(void);                    /* monotonic, since boot */
double   pin_time(void);                       /* seconds since the game started */
void     pin_sleep_us(uint64_t us);
int      pin_utc(int64_t *unix_us);            /* -> PIN_TIME_* quality */

/* ---- per-frame housekeeping: call once per frame (pin_input_update does) ---- */
void pin_yield(void);

/* ---- memory helpers ---- */
void pin_cache_clean(const void *addr, size_t len);       /* CPU writes -> visible to GPU/HVS */
void pin_cache_invalidate(void *addr, size_t len);        /* GPU writes -> visible to CPU */

#ifdef __cplusplus
}
#endif

#include <pinstant/pin_input.h>
#include <pinstant/pin_save.h>
#include <pinstant/pin_gfx.h>
#include <pinstant/pin_lifecycle.h>

#endif
