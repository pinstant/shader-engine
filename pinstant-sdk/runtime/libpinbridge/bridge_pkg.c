// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_pkg.c - builds the package for one bridged item: a manifest from a
// fixed template, then a ustar archive inside a zstd frame of raw
// (uncompressed) blocks, hashed as it is written (docs/packaging.md). The
// script chooses file names and where the bytes come from; it never writes
// the manifest and the bytes never pass through it.
#include "bridge_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_HASH = 0, ST_MANIFEST, ST_CREATE, ST_WRITE, ST_CLOSE, ST_RENAME, ST_DONE, ST_FAILED };
#define ZBLOCK (128u << 10)          // zstd Block_Maximum_Size for a 128 KiB window

static const char *const MEDIA_KIND[5] = { "icon", "hero", "logo", "card", "cover" };

static int fail(struct br_pkg *p, const char *msg)
{
    snprintf(p->err, sizeof p->err, "%s", msg);
    p->stage = ST_FAILED;
    return -1;
}

// content/<name> (one level of folders allowed) or media/<kind>.png|jpg.
int br_pkg_path_ok(const char *path)
{
    size_t n = strlen(path);
    if (n > 100 || !br_relpath_ok(path)) return 0;
    for (const unsigned char *q = (const unsigned char *)path; *q; q++)
        if (*q < 0x20 || *q >= 0x7f || *q == '"' || *q == '\\') return 0;
    if (!strncmp(path, "content/", 8)) return path[8] != 0 && path[n - 1] != '/';
    if (!strncmp(path, "media/", 6)) {
        for (int k = 0; k < 5; k++) {
            size_t kl = strlen(MEDIA_KIND[k]);
            if (!strncmp(path + 6, MEDIA_KIND[k], kl) && (!strcmp(path + 6 + kl, ".png") || !strcmp(path + 6 + kl, ".jpg")))
                return 1;
        }
    }
    return 0;
}

struct br_pkg *br_pkg_new(struct pin_bridge *b)
{
    struct br_pkg *p = calloc(1, sizeof *p);
    if (!p) return 0;
    p->b = b;
    p->fd_in = p->fd_out = -1;
    p->lua_open = 1;
    return p;
}

void br_pkg_free(struct br_pkg *p)
{
    if (!p) return;
    if (p->fd_in >= 0) BA->fs_close(p->fd_in);
    if (p->fd_out >= 0) { BA->fs_close(p->fd_out); BA->fs_remove(p->b->env.root, p->out_tmp); }
    for (int i = 0; i < p->n; i++)
        if (p->f[i].spooled) BA->fs_remove(p->b->env.root, p->f[i].src);
    sb_free(&p->manifest);
    free(p->blk);
    free(p);
}

// ---------------------------------------------------------------- manifest
// The only place a bridged item's manifest is written. It has no "entry",
// no "permissions", no "sdk_api"/"abi": a bridged item is data for an engine.
void br_manifest_build(struct sb *o, const struct pin_bridge_info *bi, const struct br_item *it,
                       const struct br_pkg_file *f, int n)
{
    char slug[64];
    int first;
    sb_str(o, "{\n  \"id\": ");
    { char id[80]; snprintf(id, sizeof id, "%s.%s", bi->id_prefix, it->id); sb_json(o, id); }
    sb_str(o, ",\n  \"title\": ");        sb_json(o, it->title);
    sb_fmt(o, ",\n  \"version\": %d", it->version);
    sb_str(o, ",\n  \"version_name\": "); sb_json(o, it->version_name[0] ? it->version_name : "1");
    br_slug(slug, sizeof slug, it->creator);
    sb_str(o, ",\n  \"creator\": {\"id\": "); sb_json(o, slug[0] ? slug : "unknown");
    sb_str(o, ", \"name\": ");            sb_json(o, it->creator[0] ? it->creator : "Unknown");
    sb_str(o, "},\n  \"category\": ");    sb_json(o, it->section[0] ? it->section : "Bridged");
    sb_str(o, ",\n  \"description\": ");  sb_json(o, it->description ? it->description : "");
    if (it->license[0]) { sb_str(o, ",\n  \"license\": "); sb_json(o, it->license); }
    sb_str(o, ",\n  \"type\": \"game\"");
    sb_str(o, ",\n  \"requires\": {\"format\": "); sb_json(o, it->format); sb_str(o, "}");
    sb_str(o, ",\n  \"content\": [");
    first = 1;
    for (int i = 0; i < n; i++)
        if (!strncmp(f[i].path, "content/", 8)) { if (!first) sb_str(o, ", "); first = 0; sb_json(o, f[i].path); }
    sb_str(o, "]");
    if (it->n_tags) {
        sb_str(o, ",\n  \"tags\": [");
        for (int i = 0; i < it->n_tags; i++) { if (i) sb_str(o, ", "); sb_json(o, it->tags[i]); }
        sb_str(o, "]");
    }
    first = 1;
    for (int i = 0; i < n; i++) {
        if (strncmp(f[i].path, "media/", 6)) continue;
        char kind[8];
        snprintf(kind, sizeof kind, "%.*s", (int)strcspn(f[i].path + 6, "."), f[i].path + 6);
        sb_str(o, first ? ",\n  \"media\": {" : ", ");
        first = 0;
        sb_json(o, kind); sb_str(o, ": "); sb_json(o, f[i].path);
    }
    if (!first) sb_str(o, "}");
    if (it->home[0]) { sb_str(o, ",\n  \"links\": [{\"type\": \"homepage\", \"url\": "); sb_json(o, it->home); sb_str(o, "}]"); }
    sb_str(o, ",\n  \"bridge\": {\"id\": "); sb_json(o, bi->id);
    sb_str(o, ", \"store_id\": ");        sb_json(o, bi->store_id);
    sb_str(o, ", \"source_id\": ");       sb_json(o, it->id);
    sb_str(o, "},\n  \"files\": [");
    for (int i = 0; i < n; i++) {
        sb_str(o, i ? ",\n    " : "\n    ");
        sb_str(o, "{\"path\": "); sb_json(o, f[i].path);
        sb_fmt(o, ", \"size\": %llu, \"sha256\": \"%s\"}", (unsigned long long)f[i].size, f[i].sha);
    }
    sb_str(o, "\n  ]\n}\n");
}

// --------------------------------------------------------------------- tar
static uint64_t pad512(uint64_t n) { return (n + 511) & ~511ull; }

static void tar_header(unsigned char h[512], const char *name, uint64_t size)
{
    memset(h, 0, 512);
    snprintf((char *)h, 100, "%s", name);
    memcpy(h + 100, "0000644", 7);
    memcpy(h + 108, "0000000", 7);
    memcpy(h + 116, "0000000", 7);
    snprintf((char *)h + 124, 12, "%011llo", (unsigned long long)size);
    memcpy(h + 136, "00000000000", 11);
    memset(h + 148, ' ', 8);
    h[156] = '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += h[i];
    snprintf((char *)h + 148, 7, "%06o", sum);
    h[155] = ' ';
}

static int cmp_path(const void *a, const void *b)
{
    return strcmp(((const struct br_pkg_file *)a)->path, ((const struct br_pkg_file *)b)->path);
}

// Produce the next bytes of the archive. The archive is: manifest entry,
// the files (sorted by path), two zero blocks. p->cur: -1 manifest, 0..n-1
// files, n = trailer; p->off: position inside the current entry (header
// included).
static long tar_fill(struct br_pkg *p, unsigned char *out, size_t cap)
{
    size_t k = 0;
    while (k < cap && p->tar_done + k < p->tar_size) {
        if (p->cur == p->n) {                              // trailer
            size_t m = cap - k;
            uint64_t left = p->tar_size - p->tar_done - k;
            if (m > left) m = (size_t)left;
            memset(out + k, 0, m);
            k += m;
            continue;
        }
        const char *name = p->cur < 0 ? "manifest.json" : p->f[p->cur].path;
        uint64_t size = p->cur < 0 ? p->manifest.n : p->f[p->cur].size;
        uint64_t entry = 512 + pad512(size);
        if (p->off == 0) {
            if (cap - k < 512) break;
            tar_header(out + k, name, size);
            k += 512;
            p->off = 512;
            if (p->cur >= 0 && size) {
                p->fd_in = BA->fs_open(p->b->env.root, p->f[p->cur].src, PIN_O_READ);
                if (p->fd_in < 0) return -1;
                p->slow = 1;
                break;                                     // an open is a step's worth: the block ends here
            }
            continue;
        }
        uint64_t doff = p->off - 512;
        if (doff < size) {
            size_t m = cap - k;
            if (m > size - doff) m = (size_t)(size - doff);
            if (p->cur < 0) memcpy(out + k, p->manifest.p + doff, m);
            else {
                int64_t r = BA->fs_read(p->fd_in, out + k, m);
                if (r <= 0) return -1;
                m = (size_t)r;
            }
            k += m;
            p->off += m;
            continue;
        }
        if (p->fd_in >= 0) { BA->fs_close(p->fd_in); p->fd_in = -1; p->slow = 1; if (k) break; }
        if (p->off < entry) {
            size_t m = cap - k;
            if (m > entry - p->off) m = (size_t)(entry - p->off);
            memset(out + k, 0, m);
            k += m;
            p->off += m;
            continue;
        }
        p->cur++;
        p->off = 0;
    }
    return (long)k;
}

static int out_write(struct br_pkg *p, const void *d, size_t n)
{
    size_t off = 0;
    while (off < n) {
        int64_t w = BA->fs_write(p->fd_out, (const char *)d + off, n - off);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    sha256_update(&p->sha_out, d, n);
    p->out_size += n;
    return 0;
}

int br_pkg_begin(struct br_pkg *p, const struct br_item *it, const char *out_path)
{
    int content = 0;
    p->lua_open = 0;
    for (int i = 0; i < p->n; i++) content += !strncmp(p->f[i].path, "content/", 8);
    if (!content) return fail(p, "fetch() added no content file");
    snprintf(p->out_tmp, sizeof p->out_tmp, "%s.pin-tmp", out_path);
    p->stage = ST_HASH;
    p->cur = 0;
    p->off = 0;
    p->blk = malloc(ZBLOCK);
    if (!p->blk) return fail(p, "out of memory");
    p->item = it;
    return 0;
}

const char *br_pkg_stage_name(const struct br_pkg *p)
{
    switch (p->stage) {
    case ST_HASH: return p->fd_in < 0 ? "build:hash-open" : "build:hash";
    case ST_MANIFEST: return "build:manifest";
    case ST_CREATE: return "build:create";
    case ST_WRITE: return "build:write";
    case ST_CLOSE: return "build:close";
    case ST_RENAME: return "build:rename";
    default: return "build:end";
    }
}

int br_pkg_step_was_slow(const struct br_pkg *p) { return p->slow; }

// One small piece of work: at most 16 KiB read, hashed or written, or ONE
// call that opens, creates, closes or renames a file (p->slow says so: on a
// card those are the long ones, so the caller gives each its own poll).
int br_pkg_step(struct br_pkg *p, char sha_hex[65])
{
    struct pin_bridge *b = p->b;
    p->slow = 0;
    if (p->stage == ST_FAILED) return -1;
    if (p->stage == ST_HASH) {
        if (p->cur >= p->n) { p->stage = ST_MANIFEST; return 0; }
        struct br_pkg_file *f = &p->f[p->cur];
        if (f->sha[0]) { p->cur++; return 0; }            // hashed while it was downloaded
        if (p->fd_in < 0) {
            p->fd_in = BA->fs_open(b->env.root, f->src, PIN_O_READ);
            if (p->fd_in < 0) return fail(p, "a source file cannot be opened");
            sha256_init(&p->sha_file);
            f->size = 0;
            p->slow = 1;
            return 0;
        }
        int64_t r = BA->fs_read(p->fd_in, p->blk, BR_IO_CHUNK);
        if (r < 0) return fail(p, "a source file cannot be read");
        if (r > 0) {
            sha256_update(&p->sha_file, p->blk, (size_t)r);
            f->size += (uint64_t)r;
            p->total += (uint64_t)r;
            if (p->total > b->info.max_item_bytes) return fail(p, "the item is larger than the bridge's limit");
            return 0;
        }
        uint8_t d[32];
        sha256_final(&p->sha_file, d);
        sha256_hex(d, f->sha);
        BA->fs_close(p->fd_in);
        p->fd_in = -1;
        p->cur++;
        p->slow = 1;
        return 0;
    }
    if (p->stage == ST_MANIFEST) {
        br_manifest_build(&p->manifest, &b->info, p->item, p->f, p->n);    // content keeps the script's order
        if (!p->manifest.n || p->manifest.fail) return fail(p, "out of memory");
        qsort(p->f, (size_t)p->n, sizeof p->f[0], cmp_path);
        p->tar_size = 512 + pad512(p->manifest.n) + 1024;
        for (int i = 0; i < p->n; i++) p->tar_size += 512 + pad512(p->f[i].size);
        p->stage = ST_CREATE;
        return 0;
    }
    if (p->stage == ST_CREATE) {
        p->slow = 1;
        p->fd_out = BA->fs_open(b->env.root, p->out_tmp, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
        if (p->fd_out < 0) return fail(p, "the package file cannot be created");
        sha256_init(&p->sha_out);
        // zstd frame header: magic, descriptor (8-byte content size, no
        // checksum, no dictionary), window descriptor (128 KiB), content size.
        unsigned char h[14] = { 0x28, 0xb5, 0x2f, 0xfd, 0xc0, 0x38 };
        for (int i = 0; i < 8; i++) h[6 + i] = (unsigned char)(p->tar_size >> (8 * i));
        if (out_write(p, h, sizeof h)) return fail(p, "write error (card full?)");
        p->cur = -1;
        p->off = 0;
        p->tar_done = 0;
        p->stage = ST_WRITE;
        return 0;
    }
    if (p->stage == ST_WRITE) {
        long n = tar_fill(p, p->blk, BR_IO_CHUNK);              // one raw block per step (<= ZBLOCK)
        if (n <= 0) return fail(p, "a source file changed or cannot be read");
        p->tar_done += (uint64_t)n;
        int last = p->tar_done >= p->tar_size;
        uint32_t bh = (uint32_t)last | ((uint32_t)n << 3);         // Raw_Block
        unsigned char h3[3] = { (unsigned char)bh, (unsigned char)(bh >> 8), (unsigned char)(bh >> 16) };
        if (out_write(p, h3, 3) || out_write(p, p->blk, (size_t)n)) return fail(p, "write error (card full?)");
        if (last) p->stage = ST_CLOSE;
        return 0;
    }
    if (p->stage == ST_CLOSE) {
        p->slow = 1;
        BA->fs_close(p->fd_out);
        p->fd_out = -1;
        p->stage = ST_RENAME;
        return 0;
    }
    if (p->stage == ST_RENAME) {
        p->slow = 1;
        char final[200];
        snprintf(final, sizeof final, "%.*s", (int)(strlen(p->out_tmp) - 8), p->out_tmp);
        if (BA->fs_rename(b->env.root, p->out_tmp, final) < 0) return fail(p, "the package file cannot be renamed");
        uint8_t d[32];
        sha256_final(&p->sha_out, d);
        sha256_hex(d, sha_hex);
        p->stage = ST_DONE;
        return 1;
    }
    return p->stage == ST_DONE ? 1 : -1;
}
