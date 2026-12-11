// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_cache.c - keeping a bridge's cache folder bounded.
//
//   <cache>/pkg/<pid>-<v>.tar.zst   built packages          size cap, least recently used goes first
//   <cache>/pkg/<pid>-<v>.json      {size, sha256, used}    "used" is a counter, not a clock: the
//                                                           console's clock may be unset
//   <cache>/manifests/<pid>-<v>.json  manifests of built packages (small; kept after the
//                                     package goes, for update checks), count cap
//   <cache>/kv/<hash>               cache.put values        count and size cap, oldest file first
//   <cache>/spool/*.part            downloads in progress   leftovers removed when the bridge opens
#include "bridge_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

// Read one sidecar. 0 = ok.
static int side_read(struct pin_bridge *b, const char *path, uint64_t *size, int64_t *used, char sha[65])
{
    size_t len = 0;
    json_tok_t t[16];
    int64_t v = 0, u = 0;
    char *js = br_read_all(b->env.root, path, 1024, &len);
    if (!js) return -1;
    int n = json_parse(js, len, t, 16), ok = n > 0 && !json_get_int(js, t, n, 0, "size", &v) && v >= 0;
    if (ok) {
        json_get_int(js, t, n, 0, "used", &u);
        if (sha) { char tmp[72] = ""; json_get_str(js, t, n, 0, "sha256", tmp, sizeof tmp); snprintf(sha, 65, "%s", tmp); }
        *size = (uint64_t)v;
        *used = u;
    }
    free(js);
    return ok ? 0 : -1;
}

// ---- the index of <cache>/pkg -----------------------------------------------
// Reading every sidecar at once is a few hundred file calls on a full cache:
// too long for one poll of a caller that draws frames. So the index is read
// one sidecar per step, then kept (and kept right) while the bridge is open.
enum { CX_NEW = 0, CX_LIST, CX_JUNK, CX_READY };
#define CX_JUNK_MAX 16

static const char *base_name(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

static struct br_centry *cx_find(struct pin_bridge *b, const char *name)
{
    for (int i = 0; i < b->cx_n; i++) if (!strcmp(b->cx[i].name, name)) return &b->cx[i];
    return 0;
}

static struct br_centry *cx_add(struct pin_bridge *b, const char *name)
{
    if (b->cx_n == b->cx_cap) {
        struct br_centry *q = realloc(b->cx, sizeof *q * (size_t)(b->cx_cap ? b->cx_cap * 2 : 32));
        if (!q) return 0;
        b->cx = q;
        b->cx_cap = b->cx_cap ? b->cx_cap * 2 : 32;
    }
    struct br_centry *e = &b->cx[b->cx_n++];
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%s", name);
    return e;
}

void br_cache_free(struct pin_bridge *b)
{
    if (b->cx_state == CX_LIST && b->cx_fd >= 0) BA->fs_close(b->cx_fd);
    if (b->man_state && b->man_fd >= 0) BA->fs_close(b->man_fd);
    free(b->cx); free(b->cx_junk); free(b->man_drop);
    b->cx = 0; b->cx_junk = 0; b->man_drop = 0;
    b->cx_n = b->cx_cap = b->cx_state = b->cx_junk_n = b->man_state = b->man_drop_n = 0;
    b->cx_total = 0;
}

int br_cache_index_step(struct pin_bridge *b)
{
    char dir[220], path[360];
    snprintf(dir, sizeof dir, "%s/pkg", b->cache_dir);
    if (b->cx_state == CX_READY) return 1;
    if (b->cx_state == CX_NEW) {
        b->cx_fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
        b->cx_state = b->cx_fd < 0 ? CX_READY : CX_LIST;      // no folder yet: nothing cached
        b->man_count = -1;
        return b->cx_state == CX_READY;
    }
    if (b->cx_state == CX_LIST) {
        struct pin_dirent d;
        for (;;) {                                             // names that are not sidecars cost no file call
            if (BA->fs_readdir(b->cx_fd, &d) != 1) { BA->fs_close(b->cx_fd); b->cx_fd = -1; b->cx_state = CX_JUNK; return 0; }
            if (ends_with(d.name, ".json") && strlen(d.name) < sizeof b->cx->name) break;
        }
        uint64_t size = 0;
        int64_t used = 0;
        snprintf(path, sizeof path, "%s/%s", dir, d.name);
        if (side_read(b, path, &size, &used, 0)) {             // unreadable: removed once the listing is closed
            if (!b->cx_junk) b->cx_junk = malloc(120 * CX_JUNK_MAX);
            if (b->cx_junk && b->cx_junk_n < CX_JUNK_MAX) snprintf(b->cx_junk[b->cx_junk_n++], 120, "%s", d.name);
            return 0;
        }
        d.name[strlen(d.name) - 5] = 0;                        // without ".json"
        struct br_centry *e = cx_find(b, d.name);
        if (!e) e = cx_add(b, d.name);
        if (!e) return 0;
        e->size = size;
        e->used = used;
        if (used > b->cache_seq) b->cache_seq = used;
        b->cx_total += size;
        return 0;
    }
    if (b->cx_junk_n > 0) {                                    // CX_JUNK: one a step
        snprintf(path, sizeof path, "%s/%s", dir, b->cx_junk[--b->cx_junk_n]);
        BA->fs_remove(b->env.root, path);
        return 0;
    }
    free(b->cx_junk);
    b->cx_junk = 0;
    b->cx_state = CX_READY;
    return 1;
}

// Write a package's sidecar as "just used". The index must be ready.
int br_cache_side_write(struct pin_bridge *b, const char *side, uint64_t size, const char *sha)
{
    char js[200], name[120];
    int n = snprintf(js, sizeof js, "{\"size\":%llu,\"sha256\":\"%s\",\"used\":%lld}", (unsigned long long)size, sha,
                     (long long)++b->cache_seq);
    int r = br_write_all(b->env.root, side, js, (size_t)n);
    if (r < 0) return r;
    snprintf(name, sizeof name, "%s", base_name(side));
    size_t nl = strlen(name);
    if (nl > 5) name[nl - 5] = 0;
    struct br_centry *e = cx_find(b, name);
    if (!e) e = cx_add(b, name);
    if (e) { b->cx_total += size - (e->size < b->cx_total ? e->size : b->cx_total); e->size = size; e->used = b->cache_seq; }
    return 0;
}

// After a package was built: bring <cache>/pkg back under the cap, the least
// recently used package first and one a step. `keep` (a name without
// extension, may be 0) is never removed. 1 = nothing left to drop.
int br_cache_trim_step(struct pin_bridge *b, const char *keep)
{
    uint64_t cap = b->env.cache_max_bytes ? b->env.cache_max_bytes : BR_CACHE_PKG_MAX;
    if (b->cx_total <= cap && b->cx_n <= BR_CACHE_PKG_COUNT) return 1;
    int old = -1;
    for (int i = 0; i < b->cx_n; i++)
        if ((!keep || strcmp(b->cx[i].name, keep)) && (old < 0 || b->cx[i].used < b->cx[old].used)) old = i;
    if (old < 0) return 1;                                     // only the one being kept is left
    char path[360];
    snprintf(path, sizeof path, "%s/pkg/%s.tar.zst", b->cache_dir, b->cx[old].name);
    BA->fs_remove(b->env.root, path);
    snprintf(path, sizeof path, "%s/pkg/%s.json", b->cache_dir, b->cx[old].name);
    BA->fs_remove(b->env.root, path);
    br_log(b, "cache: dropped %s (%llu bytes)", b->cx[old].name, (unsigned long long)b->cx[old].size);
    b->cx_total -= b->cx[old].size < b->cx_total ? b->cx[old].size : b->cx_total;
    b->cx[old] = b->cx[--b->cx_n];
    return 0;
}

// Manifests are small and kept past their package, for update checks; only
// their number is bounded. `added`: a manifest was just written. The folder is
// listed (64 names a step) only when the count is unknown or over the cap.
int br_cache_manifests_step(struct pin_bridge *b, int added)
{
    enum { M_IDLE = 0, M_COUNT, M_PICK, M_DROP };
    char dir[220], path[360];
    struct pin_dirent d;
    snprintf(dir, sizeof dir, "%s/manifests", b->cache_dir);
    if (b->man_state == M_IDLE) {
        if (added && b->man_count >= 0) b->man_count++;        // may count a rewrite twice: then it is counted again
        if (b->man_count >= 0 && b->man_count <= BR_CACHE_MANIFESTS) return 1;
        b->man_fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
        if (b->man_fd < 0) { b->man_count = 0; return 1; }
        b->man_count = 0;
        b->man_state = M_COUNT;
        return 0;
    }
    if (b->man_state == M_COUNT) {
        for (int k = 0; k < 64; k++) {
            if (BA->fs_readdir(b->man_fd, &d) != 1) {
                BA->fs_close(b->man_fd);
                b->man_fd = -1;
                b->man_state = M_IDLE;
                if (b->man_count <= BR_CACHE_MANIFESTS) return 1;
                b->man_fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
                if (b->man_fd < 0) return 1;
                if (!b->man_drop) b->man_drop = malloc(120 * 16);
                b->man_drop_n = 0;
                b->man_state = b->man_drop ? M_PICK : M_IDLE;
                if (!b->man_drop) { BA->fs_close(b->man_fd); b->man_fd = -1; return 1; }
                return 0;
            }
            if (ends_with(d.name, ".json")) b->man_count++;
        }
        return 0;
    }
    if (b->man_state == M_PICK) {                              // up to 16 that belong to no cached package
        for (int k = 0; k < 64; k++) {
            if (b->man_drop_n >= 16 || b->man_drop_n >= b->man_count - BR_CACHE_MANIFESTS || BA->fs_readdir(b->man_fd, &d) != 1) {
                BA->fs_close(b->man_fd);
                b->man_fd = -1;
                b->man_state = M_DROP;
                return 0;
            }
            size_t dl = strlen(d.name);
            if (!ends_with(d.name, ".json") || dl >= 120) continue;
            char name[120];
            snprintf(name, sizeof name, "%.*s", (int)(dl - 5), d.name);
            if (!cx_find(b, name)) snprintf(b->man_drop[b->man_drop_n++], 120, "%s", d.name);
        }
        return 0;
    }
    if (b->man_drop_n > 0) {                                   // M_DROP: one a step
        snprintf(path, sizeof path, "%s/%s", dir, b->man_drop[--b->man_drop_n]);
        if (BA->fs_remove(b->env.root, path) >= 0) b->man_count--;
        return 0;
    }
    b->man_state = M_IDLE;
    return 1;                                                  // the rest goes after the next build
}

// A prepared package is about to be served: mark it as just used. The index
// must be ready.
void br_cache_touch(struct pin_bridge *b, const char *side)
{
    uint64_t size;
    int64_t used;
    char sha[65];
    if (side_read(b, side, &size, &used, sha) == 0 && used != b->cache_seq) br_cache_side_write(b, side, size, sha);
}

// When the bridge opens: remove what an interrupted run left behind.
void br_cache_sweep(struct pin_bridge *b)
{
    char dir[220], path[360];
    snprintf(dir, sizeof dir, "%s/spool", b->cache_dir);
    for (;;) {                                                 // remove while listing: restart after each batch
        char names[32][64];
        int n = 0;
        int fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
        struct pin_dirent d;
        while (fd >= 0 && n < 32 && BA->fs_readdir(fd, &d) == 1)
            if (d.type != PIN_FT_DIR && strlen(d.name) < 64) snprintf(names[n++], 64, "%s", d.name);
        if (fd >= 0) BA->fs_close(fd);
        for (int i = 0; i < n; i++) { snprintf(path, sizeof path, "%s/%s", dir, names[i]); BA->fs_remove(b->env.root, path); }
        if (n < 32) break;
    }
    snprintf(dir, sizeof dir, "%s/pkg", b->cache_dir);         // package files that were never finished
    char names[32][120];
    int n = 0;
    int fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
    struct pin_dirent d;
    while (fd >= 0 && n < 32 && BA->fs_readdir(fd, &d) == 1)
        if (ends_with(d.name, ".pin-tmp") && strlen(d.name) < 120) snprintf(names[n++], 120, "%s", d.name);
    if (fd >= 0) BA->fs_close(fd);
    for (int i = 0; i < n; i++) { snprintf(path, sizeof path, "%s/%s", dir, names[i]); BA->fs_remove(b->env.root, path); }
}

// cache.put is about to add `add` bytes: make room in <cache>/kv (oldest
// file first; with no file times, any). 0 = there is room.
int br_cache_kv_room(struct pin_bridge *b, const char *writing, size_t add)
{
    char dir[220], path[360];
    snprintf(dir, sizeof dir, "%s/kv", b->cache_dir);
    for (int round = 0; round < BR_CACHE_ENTRIES + 8; round++) {
        uint64_t total = add;
        int count = 0, exists = 0;
        char oldest[64] = "";
        int64_t oldest_t = 0;
        int fd = BA->fs_open(b->env.root, dir, PIN_O_READ | PIN_O_DIRECTORY);
        struct pin_dirent d;
        while (fd >= 0 && BA->fs_readdir(fd, &d) == 1) {
            if (d.type == PIN_FT_DIR || strlen(d.name) >= sizeof oldest) continue;
            if (writing && !strcmp(d.name, writing)) { exists = 1; continue; }      // replaced, not added
            count++;
            total += d.size;
            if (!oldest[0] || d.mtime_us < oldest_t) { snprintf(oldest, sizeof oldest, "%s", d.name); oldest_t = d.mtime_us; }
        }
        if (fd >= 0) BA->fs_close(fd);
        (void)exists;
        if (count < BR_CACHE_ENTRIES && total <= BR_CACHE_KV_MAX) return 0;
        if (!oldest[0]) return -1;
        snprintf(path, sizeof path, "%s/%s", dir, oldest);
        if (BA->fs_remove(b->env.root, path) < 0) return -1;
    }
    return -1;
}
