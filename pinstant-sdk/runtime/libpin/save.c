// save.c - libpin save-file helpers (atomic writes into the save folder).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>

#define A (__pin_abi)

int   __pin_root_write(uint32_t root, const char *path, const void *data, size_t len);
void *__pin_root_load(uint32_t root, const char *path, size_t *len);

static int mkparents(uint32_t root, const char *path)
{
    char d[512];
    size_t n = strlen(path);
    if (n >= sizeof d) return PIN_E_NAMETOOLONG;
    memcpy(d, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (d[i] != '/') continue;
        d[i] = 0;
        struct pin_stat st;
        if (A->fs_stat(root, d, &st) < 0) {
            int r = A->fs_mkdir(root, d);
            if (r < 0 && r != PIN_E_EXIST) return r;
        }
        d[i] = '/';
    }
    return 0;
}

int __pin_root_write(uint32_t root, const char *path, const void *data, size_t len)
{
    char tmp[520];
    size_t n = strlen(path);
    if (n + 9 >= sizeof tmp) return PIN_E_NAMETOOLONG;
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".pin-tmp", 9);
    int r = mkparents(root, path);
    if (r < 0) return r;
    int fd = A->fs_open(root, tmp, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
    if (fd < 0) return fd;
    const uint8_t *p = data;
    size_t done = 0;
    while (done < len) {
        int64_t w = A->fs_write(fd, p + done, len - done);
        if (w <= 0) { A->fs_close(fd); A->fs_remove(root, tmp); return w < 0 ? (int)w : PIN_E_IO; }
        done += (size_t)w;
    }
    r = A->fs_sync(fd);
    A->fs_close(fd);
    if (r < 0) { A->fs_remove(root, tmp); return r; }
    return A->fs_rename(root, tmp, path);
}

int pin_save_write(const char *path, const void *data, size_t len) { return __pin_root_write(PIN_ROOT_SAVE, path, data, len); }

static int64_t read_root(uint32_t root, const char *path, void *buf, size_t cap)
{
    int fd = A->fs_open(root, path, PIN_O_READ);
    if (fd < 0) return fd;
    int64_t size = A->fs_seek(fd, 0, PIN_SEEK_END);
    A->fs_seek(fd, 0, PIN_SEEK_SET);
    size_t want = size < 0 ? cap : ((uint64_t)size < cap ? (size_t)size : cap), got = 0;
    while (got < want) {
        int64_t k = A->fs_read(fd, (uint8_t *)buf + got, want - got);
        if (k < 0) { A->fs_close(fd); return k; }
        if (!k) break;
        got += (size_t)k;
    }
    A->fs_close(fd);
    return size < 0 ? (int64_t)got : size;
}

void *__pin_root_load(uint32_t root, const char *path, size_t *len)
{
    struct pin_stat st;
    if (A->fs_stat(root, path, &st) < 0 || st.type != PIN_FT_FILE) return 0;
    uint8_t *b = malloc((size_t)st.size + 1);
    if (!b) return 0;
    int64_t n = read_root(root, path, b, (size_t)st.size);
    if (n < 0) { free(b); return 0; }
    if ((uint64_t)n > st.size) n = (int64_t)st.size;
    b[n] = 0;
    if (len) *len = (size_t)n;
    return b;
}

int64_t pin_save_read(const char *path, void *buf, size_t cap) { return read_root(PIN_ROOT_SAVE, path, buf, cap); }
void   *pin_save_load(const char *path, size_t *len) { return __pin_root_load(PIN_ROOT_SAVE, path, len); }
void   *pin_game_load(const char *path, size_t *len) { return __pin_root_load(PIN_ROOT_GAME, path, len); }

int pin_save_exists(const char *path)
{
    struct pin_stat st;
    return A->fs_stat(PIN_ROOT_SAVE, path, &st) >= 0;
}

int pin_save_delete(const char *path) { return A->fs_remove(PIN_ROOT_SAVE, path); }

int pin_save_list(const char *dir, void (*fn)(const char *, uint64_t, int, void *), void *ctx)
{
    int fd = A->fs_open(PIN_ROOT_SAVE, dir ? dir : "", PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return fd;
    struct pin_dirent e;
    int n = 0, r;
    while ((r = A->fs_readdir(fd, &e)) == 1) {
        size_t l = strlen(e.name);
        if (l > 8 && !strcmp(e.name + l - 8, ".pin-tmp")) continue;   // half-written files
        if (fn) fn(e.name, e.size, e.type == PIN_FT_DIR, ctx);
        n++;
    }
    A->fs_close(fd);
    return r < 0 ? r : n;
}

int64_t pin_save_free_bytes(void)
{
    struct pin_fs_info fi;
    int r = A->fs_info(PIN_ROOT_SAVE, &fi);
    return r < 0 ? r : (int64_t)fi.free_bytes;
}
