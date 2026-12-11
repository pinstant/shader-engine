/*
 * pin_save.h - save-file helpers (libpin). Paths are relative to the game's
 * save folder (/pinstant/saves/<game id>/ on the card), which the console
 * syncs with the cloud (newest copy wins, per file). Rules that make sync
 * work well (docs/files-and-saves.md):
 *   - write whole files atomically (these helpers do: tmp + sync + rename)
 *   - keep files small (KBs, not MBs) and few; one file per slot
 *   - don't rewrite unchanged files (each write is a new cloud revision)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_SAVE_H
#define PINSTANT_PIN_SAVE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Write `len` bytes atomically (creates parent folders). 0 or PIN_E_*. */
int     pin_save_write(const char *path, const void *data, size_t len);
/* Read up to `cap` bytes. Returns the file size (may be > cap) or PIN_E_*. */
int64_t pin_save_read(const char *path, void *buf, size_t cap);
/* Read the whole file into malloc'd memory (+1 NUL byte). NULL if missing. */
void   *pin_save_load(const char *path, size_t *len);
int     pin_save_exists(const char *path);
int     pin_save_delete(const char *path);
/* Call fn for each entry of folder `dir` ("" = top). Returns entries seen or PIN_E_*. */
int     pin_save_list(const char *dir, void (*fn)(const char *name, uint64_t size, int is_dir, void *ctx), void *ctx);
/* Free bytes the game may still write to its save folder. */
int64_t pin_save_free_bytes(void);

/* Read a file from the game's own (read-only) install folder. */
void   *pin_game_load(const char *path, size_t *len);

#ifdef __cplusplus
}
#endif
#endif
