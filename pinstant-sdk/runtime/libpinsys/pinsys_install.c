#include "version_parse.h"
// pinsys_install.c - libpinsys: install full packages and apply chained
// deltas (PLATFORM_PLAN.md sections 3, 5 and 5.1), swap atomically.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

#define A (__pin_abi)

int pinsys_path_ok(const char *p)
{
    if (!*p || *p == '/' || strlen(p) > 240) return 0;
    for (const char *s = p; *s; s++)
        if (*s == '\\' || *s == ':' || (unsigned char)*s < 32) return 0;
    const char *c = p;
    while (*c) {
        const char *e = strchr(c, '/');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return 0;
        c += n + (e ? 1 : 0);
    }
    return 1;
}

static int get_sha(const char *js, const json_tok_t *t, int n, int obj, const char *key, char *out, size_t cap)
{
    if (json_get_str(js, t, n, obj, key, out, cap) < 0) return -1;
    return (int)strlen(out);
}

static int id_ok(const char *id)
{
    size_t n = strlen(id);
    if (!n || n > 64) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return 0;
    }
    return strchr(id, '.') != 0;
}

// ------------------------------------------------------------ manifests
struct mfile { char *path; uint64_t size; char sha[65]; int seen; };
struct manifest {
    char *raw; size_t raw_len;
    char id[65];
    int version;
    struct mfile *files;
    int nfiles;
};

static void manifest_free(struct manifest *m)
{
    for (int i = 0; i < m->nfiles; i++) free(m->files[i].path);
    free(m->files);
    free(m->raw);
    memset(m, 0, sizeof *m);
}

// Parse id, version, files[]. Takes ownership of raw.
static int manifest_parse(struct manifest *m, char *raw, size_t len)
{
    memset(m, 0, sizeof *m);
    m->raw = raw; m->raw_len = len;
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return PIN_E_NOMEM;
    int n = json_parse(raw, len, t, max), r = PINSYS_E_FORMAT;
    int64_t v = 0;
    if (n <= 0 || json_get_str(raw, t, n, 0, "id", m->id, sizeof m->id) < 0 || !id_ok(m->id) ||
        json_get_int(raw, t, n, 0, "version", &v) < 0 || v < 1 || v > INT32_MAX)
        goto out;
    m->version = (int)v;
    int fa = json_obj_get(raw, t, n, 0, "files");
    if (fa < 0) goto out;
    int cnt = t[fa].size;
    m->files = calloc((size_t)(cnt ? cnt : 1), sizeof *m->files);
    if (!m->files) { r = PIN_E_NOMEM; goto out; }
    for (int i = 0; i < cnt; i++) {
        int o = json_arr_get(t, n, fa, i);
        char path[256];
        int64_t size;
        struct mfile *f = &m->files[m->nfiles];
        if (o < 0 || json_get_str(raw, t, n, o, "path", path, sizeof path) < 0 || !pinsys_path_ok(path) ||
            json_get_int(raw, t, n, o, "size", &size) < 0 || size < 0 ||
            get_sha(raw, t, n, o, "sha256", f->sha, sizeof f->sha) != 64 || !strcmp(path, "manifest.json"))
            goto out;
        f->path = strdup(path);
        if (!f->path) { r = PIN_E_NOMEM; goto out; }
        f->size = (uint64_t)size;
        m->nfiles++;
    }
    r = 0;
out:
    free(t);
    return r;
}

static struct mfile *manifest_find(struct manifest *m, const char *path)
{
    for (int i = 0; i < m->nfiles; i++)
        if (!strcmp(m->files[i].path, path)) return &m->files[i];
    return 0;
}

static int manifest_load(const char *dir, struct manifest *m)
{
    char p[160];
    snprintf(p, sizeof p, "%s/manifest.json", dir);
    size_t len;
    char *raw = pinsys_read_file(PIN_ROOT_CARD, p, &len);
    if (!raw) return PIN_E_NOENT;
    int r = manifest_parse(m, raw, len);
    if (r) manifest_free(m);
    return r;
}

int pinsys_installed_version(const char *id)
{
    char d[100];
    struct manifest m;
    snprintf(d, sizeof d, PINSYS_GAMES "/%s", id);
    if (manifest_load(d, &m)) return 0;
    int v = m.version;
    manifest_free(&m);
    return v;
}

// ------------------------------------------------------------ zstd -> tar stream
struct unpack {
    tar_reader tar;
    int err;
    volatile int *progress;
    uint64_t in_total, in_done;
};

static int unpack_file(const char *pkg, struct unpack *u)
{
    struct pin_stat st;
    if (A->fs_stat(PIN_ROOT_CARD, pkg, &st) < 0) return pinsys_fail(PIN_E_NOENT, "%s not found", pkg);
    u->in_total = st.size;
    int fd = A->fs_open(PIN_ROOT_CARD, pkg, PIN_O_READ);
    if (fd < 0) return pinsys_fail(fd, "cannot open %s", pkg);
    ZSTD_DStream *z = ZSTD_createDStream();
    if (!z) { A->fs_close(fd); return PIN_E_NOMEM; }
    ZSTD_DCtx_setParameter(z, ZSTD_d_windowLogMax, 31);
    size_t inc = ZSTD_DStreamInSize(), outc = ZSTD_DStreamOutSize();
    uint8_t *in = malloc(inc), *out = malloc(outc);
    int r = 0, tr = TAR_OK;
    if (!in || !out) { r = PIN_E_NOMEM; goto done; }
    tar_init(&u->tar);
    for (;;) {
        int64_t k = A->fs_read(fd, in, inc);
        if (k < 0) { r = pinsys_fail((int)k, "read error in %s", pkg); goto done; }
        if (k == 0) break;
        u->in_done += (uint64_t)k;
        if (u->progress && u->in_total) *u->progress = (int)(u->in_done * 1000 / u->in_total);
        ZSTD_inBuffer ib = { in, (size_t)k, 0 };
        while (ib.pos < ib.size) {
            ZSTD_outBuffer ob = { out, outc, 0 };
            size_t zr = ZSTD_decompressStream(z, &ob, &ib);
            if (ZSTD_isError(zr)) { r = pinsys_fail(PINSYS_E_FORMAT, "%s: zstd: %s", pkg, ZSTD_getErrorName(zr)); goto done; }
            if (ob.pos && tr == TAR_OK) {
                tr = tar_feed(&u->tar, out, ob.pos);
                if (tr < 0) { r = u->err ? u->err : pinsys_fail(PINSYS_E_FORMAT, "%s: bad tar (%d)", pkg, tr); goto done; }
            }
            pinsys_busy();
        }
    }
    if (tr != TAR_END && tar_finish(&u->tar) != TAR_OK) r = pinsys_fail(PINSYS_E_FORMAT, "%s: truncated", pkg);
done:
    free(in); free(out);
    ZSTD_freeDStream(z);
    A->fs_close(fd);
    return r;
}

// ------------------------------------------------------------ file writer with sha
struct wfile { int fd; sha256_ctx sha; uint64_t n; };

static int wopen(struct wfile *w, const char *path)
{
    pinsys_card_mkdirs(path);
    w->fd = A->fs_open(PIN_ROOT_CARD, path, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
    sha256_init(&w->sha);
    w->n = 0;
    return w->fd < 0 ? w->fd : 0;
}
static int wwrite(struct wfile *w, const void *p, size_t n)
{
    sha256_update(&w->sha, p, n);
    w->n += n;
    size_t done = 0;
    while (done < n) {
        int64_t k = A->fs_write(w->fd, (const uint8_t *)p + done, n - done);
        if (k <= 0) return k < 0 ? (int)k : PIN_E_IO;
        done += (size_t)k;
    }
    return 0;
}
static int wclose(struct wfile *w, char hex[65])
{
    uint8_t d[32];
    sha256_final(&w->sha, d);
    sha256_hex(d, hex);
    int r=0;
    if (w->fd >= 0) { r=A->fs_sync(w->fd); int closed=A->fs_close(w->fd); if(!r)r=closed; }
    w->fd = -1;
    return r;
}

// Swap stage -> games/<id> (old version removed afterwards).
static int swap_in(const char *id, const char *stage)
{
    char cur[100], old[100];
    snprintf(cur, sizeof cur, PINSYS_GAMES "/%s", id);
    snprintf(old, sizeof old, PINSYS_GAMES "/%s.old", id);
    pinsys_rmtree(PIN_ROOT_CARD, old);
    struct pin_stat st;
    int had = A->fs_stat(PIN_ROOT_CARD, cur, &st) >= 0;
    if (had) {
        int r = A->fs_rename(PIN_ROOT_CARD, cur, old);
        if (r < 0) return pinsys_fail(r, "cannot move %s aside", cur);
    }
    int r = A->fs_rename(PIN_ROOT_CARD, stage, cur);
    if (r < 0) {
        if (had) A->fs_rename(PIN_ROOT_CARD, old, cur);
        return pinsys_fail(r, "cannot swap in %s", stage);
    }
    pinsys_rmtree(PIN_ROOT_CARD, old);
    pinsys_apps_changed++;                   // engines/formats registry rescans
    return 0;
}

// ------------------------------------------------------------ full packages
struct full {
    struct unpack u;
    struct manifest m;
    int have_manifest;
    char *mbuf; size_t mlen;
    char stage[100];
    struct mfile *cur;
    struct wfile w;
    uint32_t flags;
    char expected_id[65];
    int expected_from,expected_to;
    int is_bridge;                // the package is a store bridge ("type": "bridge")
    char bridge_title[64];
};
static int sideload_policy(struct full *f);
static int sideload_entry_ok(struct full *f);

static int full_entry(void *ctx, const char *path, uint64_t size, int type)
{
    struct full *f = ctx;
    if (type == TAR_DIR) { f->cur = 0; return 0; }
    if (type != TAR_FILE) { f->u.err = pinsys_fail(PINSYS_E_FORMAT, "package: unsupported entry %s", path); return -1; }
    if (!f->have_manifest) {
        if (strcmp(path, "manifest.json") || size > (4u << 20)) {
            f->u.err = pinsys_fail(PINSYS_E_FORMAT, "package: manifest.json must come first");
            return -1;
        }
        f->mbuf = malloc((size_t)size + 1);
        f->mlen = 0;
        return f->mbuf ? 0 : -1;
    }
    f->cur = manifest_find(&f->m, path);
    if (!f->cur || f->cur->seen || f->cur->size != size) {
        f->u.err = pinsys_fail(PINSYS_E_FORMAT, "package: %s is not in the manifest (or size differs)", path);
        return -1;
    }
    char p[400];
    snprintf(p, sizeof p, "%s/%s", f->stage, path);
    if (wopen(&f->w, p) < 0) { f->u.err = pinsys_fail(f->w.fd, "cannot write %s", p); return -1; }
    return 0;
}

static int full_data(void *ctx, const void *d, size_t n)
{
    struct full *f = ctx;
    if (!f->have_manifest) { memcpy(f->mbuf + f->mlen, d, n); f->mlen += n; return 0; }
    if (!f->cur) return 0;
    int r = wwrite(&f->w, d, n);
    if (r) { f->u.err = pinsys_fail(r, "write error (card full?)"); return -1; }
    return 0;
}

static int full_end(void *ctx)
{
    struct full *f = ctx;
    if (!f->have_manifest) {
        f->mbuf[f->mlen] = 0;
        int r = manifest_parse(&f->m, f->mbuf, f->mlen);
        f->mbuf = 0;
        if (r) { f->u.err = pinsys_fail(PINSYS_E_FORMAT, "package: bad manifest.json"); return -1; }
        if (f->expected_id[0] && (strcmp(f->m.id,f->expected_id) || f->m.version!=f->expected_to ||
            f->expected_to<=f->expected_from || sideload_policy(f))) {
            f->u.err = pinsys_fail(PINSYS_E_VERIFY,"The selected update no longer matches the local app or its permissions");
            return -1;
        }
        f->have_manifest = 1;
        {   // store bridges: what a bridge package may hold, and what may come out of a bridge
            const char **paths = malloc(sizeof *paths * (size_t)(f->m.nfiles + 1));
            if (!paths) { f->u.err = PIN_E_NOMEM; return -1; }
            for (int i = 0; i < f->m.nfiles; i++) paths[i] = f->m.files[i].path;
            int b = pinsys_bridge_package_check(f->m.raw, f->m.raw_len, paths, f->m.nfiles, f->bridge_title, sizeof f->bridge_title);
            const char *from = (f->flags & PINSYS_INSTALL_FROM_STORE) ? pinsys_bridge_url_id(pinsys_store_url(pinsys_store_active())) : 0;
            if (b >= 0 && from) {
                b = b == 1 ? pinsys_fail(PINSYS_E_VERIFY, "a bridge cannot deliver another bridge")
                           : pinsys_bridged_item_check(from, f->m.raw, f->m.raw_len, paths, f->m.nfiles);
            }
            free(paths);
            if (b < 0) { f->u.err = b; return -1; }
            f->is_bridge = b == 1;
        }
        int inst = pinsys_installed_version(f->m.id);
        if (inst >= f->m.version && !(f->flags & PINSYS_INSTALL_FORCE)) {
            f->u.err = pinsys_fail(PINSYS_E_OLDER, "%s v%d is installed; package is v%d", f->m.id, inst, f->m.version);
            return -1;
        }
        snprintf(f->stage, sizeof f->stage, PINSYS_GAMES "/%s.new", f->m.id);
        pinsys_rmtree(PIN_ROOT_CARD, f->stage);
        return 0;
    }
    if (!f->cur) return 0;
    char hex[65];
    int closed=wclose(&f->w, hex);
    if (closed || f->w.n != f->cur->size || strcmp(hex, f->cur->sha)) {
        f->u.err = pinsys_fail(PINSYS_E_VERIFY, "package: %s fails its sha256", f->cur->path);
        return -1;
    }
    f->cur->seen = 1;
    f->cur = 0;
    return 0;
}

static int install_package(const char *pkg,uint32_t flags,char *id_out,volatile int *progress,
                           const char *expected_id,int from,int to)
{
    struct full *f = calloc(1, sizeof *f);
    if (!f) return PIN_E_NOMEM;
    f->flags = flags;
    if(expected_id){snprintf(f->expected_id,sizeof f->expected_id,"%s",expected_id);f->expected_from=from;f->expected_to=to;}
    f->w.fd = -1;
    f->u.progress = progress;
    f->u.tar.on_entry = full_entry;
    f->u.tar.on_data = full_data;
    f->u.tar.on_end = full_end;
    f->u.tar.u = f;
    int r = unpack_file(pkg, &f->u);
    if (f->w.fd >= 0) { char h[65]; wclose(&f->w, h); }
    if (!r && !f->have_manifest) r = pinsys_fail(PINSYS_E_FORMAT, "package: empty");
    for (int i = 0; !r && i < f->m.nfiles; i++)
        if (!f->m.files[i].seen) r = pinsys_fail(PINSYS_E_FORMAT, "package: %s missing", f->m.files[i].path);
    if (!r && f->expected_id[0] && sideload_entry_ok(f)) r=pinsys_fail(PINSYS_E_CONSOLE,"Update executable needs a compatible console");
    if (!r && f->expected_id[0] && sideload_policy(f)) r=pinsys_fail(PINSYS_E_VERIFY,"Local app changed before replacement");
    if (!r) {
        char p[120];
        snprintf(p, sizeof p, "%s/manifest.json", f->stage);
        r = pinsys_write_file(PIN_ROOT_CARD, p, f->m.raw, f->m.raw_len);
        if (!r) r = swap_in(f->m.id, f->stage);
        if (!r) {
            char sd[100];
            snprintf(sd, sizeof sd, PINSYS_SAVES "/%s/x", f->m.id);
            pinsys_card_mkdirs(sd);          // the save folder exists from install on
            if (id_out) snprintf(id_out, 65, "%s", f->m.id);
            pin_log("pinsys: installed %s v%d", f->m.id, f->m.version);
            if (f->is_bridge) {
                int br = pinsys_bridge_installed(f->m.id, f->bridge_title);       // its store entry
                if (br < 0) pin_log("pinsys: bridge %s installed, but its store entry failed (%d)", f->m.id, br);
            }
        }
    }
    if (r && f->stage[0]) pinsys_rmtree(PIN_ROOT_CARD, f->stage);
    free(f->mbuf);
    manifest_free(&f->m);
    free(f);
    if (progress) *progress = 1000;
    return r;
}

int pinsys_install_package(const char *pkg,uint32_t flags,char *id_out,volatile int *progress)
{
    return install_package(pkg,flags,id_out,progress,0,0,0);
}
int pinsys_install_sideload_update(const char *pkg,const char *id,int from,int to,volatile int *progress)
{
    if(!id||!id_ok(id)||from<1||to<=from)return PIN_E_INVAL;
    return install_package(pkg,PINSYS_INSTALL_FORCE,0,progress,id,from,to);
}

// ------------------------------------------------------------ deltas (5.1)
struct dpath { char *path; char from_sha[65], to_sha[65]; uint64_t to_size; int window_log; int seen; };
struct delta {
    struct unpack u;
    const char *id;
    const char *base;            // folder with the version we patch from
    char out[100];               // stage folder being written
    struct manifest basem, newm;
    int from, to, member;        // member index in the tar
    char *buf; size_t blen, bcap;
    struct dpath *added, *patched;
    int nadded, npatched;
    char **unchanged; int nunch;
    // current member
    int kind;                    // 0 none, 1 json buffer, 2 added file, 3 patch
    struct dpath *cur;
    struct wfile w;
    uint8_t *old; size_t old_len;
    ZSTD_DCtx *dz;
    uint8_t *zout;
};

static void dpaths_free(struct dpath *p, int n) { for (int i = 0; i < n; i++) free(p[i].path); free(p); }

static int parse_delta_json(struct delta *d, char *js, size_t len)
{
    int max = (int)(len / 2) + 64, r = PINSYS_E_FORMAT;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return PIN_E_NOMEM;
    int n = json_parse(js, len, t, max);
    char id[65];
    int64_t fmt = 0, from = 0, to = 0;
    if (n <= 0 || json_get_int(js, t, n, 0, "format", &fmt) < 0 || fmt != 1 ||
        json_get_str(js, t, n, 0, "id", id, sizeof id) < 0 || strcmp(id, d->id) ||
        json_get_int(js, t, n, 0, "from", &from) < 0 || json_get_int(js, t, n, 0, "to", &to) < 0)
        goto out;
    d->from = (int)from; d->to = (int)to;
    const char *lists[3] = { "added", "unchanged", "patched" };
    for (int L = 0; L < 3; L++) {
        int a = json_obj_get(js, t, n, 0, lists[L]);
        if (a < 0) goto out;
        int cnt = t[a].size;
        if (L == 1) { d->unchanged = calloc((size_t)cnt + 1, sizeof(char *)); if (!d->unchanged) goto out; }
        else {
            struct dpath *p = calloc((size_t)cnt + 1, sizeof *p);
            if (!p) goto out;
            if (L == 0) d->added = p; else d->patched = p;
        }
        for (int i = 0; i < cnt; i++) {
            int e = json_arr_get(t, n, a, i);
            char path[256];
            if (L < 2) {
                if (e < 0 || json_str(js, &t[e], path, sizeof path) < 0 || !pinsys_path_ok(path)) goto out;
                if (L == 0) d->added[d->nadded++].path = strdup(path);
                else d->unchanged[d->nunch++] = strdup(path);
            } else {
                struct dpath *p = &d->patched[d->npatched];
                int64_t sz, wl = 27;
                if (e < 0 || json_get_str(js, t, n, e, "path", path, sizeof path) < 0 || !pinsys_path_ok(path) ||
                    get_sha(js, t, n, e, "from_sha256", p->from_sha, sizeof p->from_sha) != 64 ||
                    get_sha(js, t, n, e, "to_sha256", p->to_sha, sizeof p->to_sha) != 64 ||
                    json_get_int(js, t, n, e, "to_size", &sz) < 0)
                    goto out;
                json_get_int(js, t, n, e, "window_log", &wl);
                p->to_size = (uint64_t)sz;
                p->window_log = wl < 10 ? 10 : wl > 31 ? 31 : (int)wl;
                p->path = strdup(path);
                d->npatched++;
            }
        }
    }
    r = 0;
out:
    free(t);
    return r;
}

static struct dpath *dfind(struct dpath *p, int n, const char *path)
{
    for (int i = 0; i < n; i++) if (!strcmp(p[i].path, path)) return &p[i];
    return 0;
}

static int d_entry(void *ctx, const char *path, uint64_t size, int type)
{
    struct delta *d = ctx;
    d->member++;
    d->kind = 0;
    if (type == TAR_DIR) return 0;
    if (type != TAR_FILE) goto bad;
    if (d->member <= 2) {
        if (strcmp(path, d->member == 1 ? "delta.json" : "manifest.json") || size > (4u << 20)) goto bad;
        free(d->buf);
        d->buf = malloc((size_t)size + 1);
        d->blen = 0;
        d->kind = 1;
        return d->buf ? 0 : -1;
    }
    char p[400];
    if (!strncmp(path, "files/", 6)) {
        d->cur = dfind(d->added, d->nadded, path + 6);
        if (!d->cur || d->cur->seen) goto bad;
        snprintf(p, sizeof p, "%s/%s", d->out, d->cur->path);
        if (wopen(&d->w, p) < 0) { d->u.err = pinsys_fail(d->w.fd, "cannot write %s", p); return -1; }
        d->kind = 2;
        return 0;
    }
    size_t n = strlen(path);
    if (!strncmp(path, "patches/", 8) && n > 12 && !strcmp(path + n - 4, ".zst")) {
        char rel[256];
        snprintf(rel, sizeof rel, "%.*s", (int)(n - 12), path + 8);
        d->cur = dfind(d->patched, d->npatched, rel);
        if (!d->cur || d->cur->seen) goto bad;
        // the old file fully in RAM, checked against from_sha256
        snprintf(p, sizeof p, "%s/%s", d->base, rel);
        free(d->old);
        d->old = pinsys_read_file(PIN_ROOT_CARD, p, &d->old_len);
        if (!d->old) { d->old = malloc(1); d->old_len = 0; struct pin_stat st;
                       if (A->fs_stat(PIN_ROOT_CARD, p, &st) < 0 || st.size) goto bad; }
        uint8_t h[32]; char hex[65];
        sha256(d->old, d->old_len, h);
        sha256_hex(h, hex);
        if (strcmp(hex, d->cur->from_sha)) { d->u.err = pinsys_fail(PINSYS_E_VERIFY, "delta: installed %s differs", rel); return -1; }
        if (!d->dz) d->dz = ZSTD_createDCtx();
        if (!d->zout) d->zout = malloc(ZSTD_DStreamOutSize());
        if (!d->dz || !d->zout) return -1;
        ZSTD_DCtx_reset(d->dz, ZSTD_reset_session_and_parameters);
        ZSTD_DCtx_setParameter(d->dz, ZSTD_d_windowLogMax, d->cur->window_log);
        ZSTD_DCtx_refPrefix(d->dz, d->old, d->old_len);
        snprintf(p, sizeof p, "%s/%s", d->out, rel);
        if (wopen(&d->w, p) < 0) { d->u.err = pinsys_fail(d->w.fd, "cannot write %s", p); return -1; }
        d->kind = 3;
        return 0;
    }
bad:
    d->u.err = pinsys_fail(PINSYS_E_FORMAT, "delta: unexpected member %s", path);
    return -1;
}

static int d_data(void *ctx, const void *p, size_t n)
{
    struct delta *d = ctx;
    if (d->kind == 1) { memcpy(d->buf + d->blen, p, n); d->blen += n; return 0; }
    if (d->kind == 2) return wwrite(&d->w, p, n) ? -1 : 0;
    if (d->kind == 3) {
        ZSTD_inBuffer ib = { p, n, 0 };
        while (ib.pos < ib.size) {
            ZSTD_outBuffer ob = { d->zout, ZSTD_DStreamOutSize(), 0 };
            size_t zr = ZSTD_decompressStream(d->dz, &ob, &ib);
            if (ZSTD_isError(zr)) { d->u.err = pinsys_fail(PINSYS_E_FORMAT, "delta patch %s: %s", d->cur->path, ZSTD_getErrorName(zr)); return -1; }
            if (ob.pos && wwrite(&d->w, d->zout, ob.pos)) return -1;
        }
    }
    return 0;
}

static int d_end(void *ctx)
{
    struct delta *d = ctx;
    if (d->kind == 1) {
        d->buf[d->blen] = 0;
        if (d->member == 1) {
            if (parse_delta_json(d, d->buf, d->blen)) { d->u.err = pinsys_fail(PINSYS_E_FORMAT, "delta: bad delta.json"); return -1; }
            if (d->from != d->basem.version) {
                d->u.err = pinsys_fail(PINSYS_E_FORMAT, "delta %d->%d does not apply to v%d", d->from, d->to, d->basem.version);
                return -1;
            }
        } else {
            if (manifest_parse(&d->newm, d->buf, d->blen) || d->newm.version != d->to || strcmp(d->newm.id, d->id)) {
                d->buf = 0;
                d->u.err = pinsys_fail(PINSYS_E_FORMAT, "delta: bad manifest.json");
                return -1;
            }
        }
        d->buf = 0;                  // owned by the manifest now (or freed by parse_delta_json's caller)
        return 0;
    }
    if (d->kind == 2 || d->kind == 3) {
        char hex[65];
        wclose(&d->w, hex);
        if (d->kind == 3) {
            if (d->w.n != d->cur->to_size || strcmp(hex, d->cur->to_sha)) {
                d->u.err = pinsys_fail(PINSYS_E_VERIFY, "delta: patched %s fails its sha256", d->cur->path);
                return -1;
            }
            free(d->old); d->old = 0;
        } else {
            struct mfile *mf = manifest_find(&d->newm, d->cur->path);
            if (!mf || mf->size != d->w.n || strcmp(mf->sha, hex)) {
                d->u.err = pinsys_fail(PINSYS_E_VERIFY, "delta: added %s fails its sha256", d->cur->path);
                return -1;
            }
        }
        d->cur->seen = 1;
    }
    d->kind = 0;
    return 0;
}

static int copy_verified(const char *from, const char *to, const struct mfile *mf)
{
    int in = A->fs_open(PIN_ROOT_CARD, from, PIN_O_READ);
    if (in < 0) return in;
    struct wfile w;
    if (wopen(&w, to) < 0) { A->fs_close(in); return w.fd; }
    static uint8_t buf[65536];
    int64_t k;
    int r = 0;
    while ((k = A->fs_read(in, buf, sizeof buf)) > 0) {
        if ((r = wwrite(&w, buf, (size_t)k))) break;
        pinsys_busy();
    }
    A->fs_close(in);
    char hex[65];
    wclose(&w, hex);
    if (k < 0) return (int)k;
    if (r) return r;
    if (w.n != mf->size || strcmp(hex, mf->sha)) return PINSYS_E_VERIFY;
    return 0;
}

static int apply_one(const char *id, const char *base, const char *out, const char *delta_path, volatile int *progress)
{
    struct delta *d = calloc(1, sizeof *d);
    if (!d) return PIN_E_NOMEM;
    d->id = id;
    d->base = base;
    d->w.fd = -1;
    snprintf(d->out, sizeof d->out, "%s", out);
    int r = manifest_load(base, &d->basem);
    if (r) { r = pinsys_fail(r, "no installed manifest in %s", base); goto done; }
    pinsys_rmtree(PIN_ROOT_CARD, out);
    d->u.progress = progress;
    d->u.tar.on_entry = d_entry;
    d->u.tar.on_data = d_data;
    d->u.tar.on_end = d_end;
    d->u.tar.u = d;
    r = unpack_file(delta_path, &d->u);
    if (d->w.fd >= 0) { char h[65]; wclose(&d->w, h); }
    if (r) goto done;
    if (d->member < 2 || !d->newm.raw) { r = pinsys_fail(PINSYS_E_FORMAT, "delta: incomplete"); goto done; }
    for (int i = 0; i < d->nadded; i++) if (!d->added[i].seen) { r = pinsys_fail(PINSYS_E_FORMAT, "delta: %s missing", d->added[i].path); goto done; }
    for (int i = 0; i < d->npatched; i++) if (!d->patched[i].seen) { r = pinsys_fail(PINSYS_E_FORMAT, "delta: patch %s missing", d->patched[i].path); goto done; }
    // unchanged files: copy, verifying against the new manifest
    for (int i = 0; i < d->nunch; i++) {
        struct mfile *mf = manifest_find(&d->newm, d->unchanged[i]);
        if (!mf) { r = pinsys_fail(PINSYS_E_FORMAT, "delta: unchanged %s not in manifest", d->unchanged[i]); goto done; }
        char a[400], b[400];
        snprintf(a, sizeof a, "%s/%s", base, mf->path);
        snprintf(b, sizeof b, "%s/%s", out, mf->path);
        if ((r = copy_verified(a, b, mf))) { r = pinsys_fail(r, "delta: copying %s failed", mf->path); goto done; }
        mf->seen = 1;
    }
    // every file of the new manifest is accounted for
    for (int i = 0; i < d->newm.nfiles; i++) {
        struct mfile *mf = &d->newm.files[i];
        if (mf->seen || dfind(d->added, d->nadded, mf->path) || dfind(d->patched, d->npatched, mf->path)) continue;
        r = pinsys_fail(PINSYS_E_FORMAT, "delta: %s not provided", mf->path);
        goto done;
    }
    {
        char p[120];
        snprintf(p, sizeof p, "%s/manifest.json", out);
        r = pinsys_write_file(PIN_ROOT_CARD, p, d->newm.raw, d->newm.raw_len);
    }
done:
    if (r) pinsys_rmtree(PIN_ROOT_CARD, out);
    free(d->buf); free(d->old); free(d->zout);
    if (d->dz) ZSTD_freeDCtx(d->dz);
    dpaths_free(d->added, d->nadded);
    dpaths_free(d->patched, d->npatched);
    for (int i = 0; i < d->nunch; i++) free(d->unchanged[i]);
    free(d->unchanged);
    manifest_free(&d->basem);
    manifest_free(&d->newm);
    free(d);
    return r;
}

int pinsys_apply_deltas(const char *id, const char *const *deltas, int count, volatile int *progress)
{
    if (!id_ok(id) || count < 1) return PIN_E_INVAL;
    char inst[100], st[2][100];
    snprintf(inst, sizeof inst, PINSYS_GAMES "/%s", id);
    snprintf(st[0], sizeof st[0], PINSYS_GAMES "/%s.new", id);
    snprintf(st[1], sizeof st[1], PINSYS_GAMES "/%s.new2", id);
    const char *base = inst;
    int r = 0, cur = 0;
    for (int i = 0; i < count; i++) {
        r = apply_one(id, base, st[cur], deltas[i], 0);
        if (r) break;
        if (progress) *progress = (i + 1) * 1000 / count;
        if (base != inst) pinsys_rmtree(PIN_ROOT_CARD, base);
        base = st[cur];
        cur ^= 1;
    }
    if (!r) r = swap_in(id, base);
    pinsys_rmtree(PIN_ROOT_CARD, st[0]);
    pinsys_rmtree(PIN_ROOT_CARD, st[1]);
    if (!r) pin_log("pinsys: %s updated by %d delta(s) to v%d", id, count, pinsys_installed_version(id));
    return r;
}

int pinsys_uninstall(const char *id, int with_saves)
{
    if (!id_ok(id)) return PIN_E_INVAL;
    char p[100];
    pinsys_bridge_removed(id);                 // a bridge: its store entry and cache go with it
    snprintf(p, sizeof p, PINSYS_GAMES "/%s", id);
    int r = pinsys_rmtree(PIN_ROOT_CARD, p);
    pinsys_apps_changed++;
    snprintf(p, sizeof p, "pinstant/media/%s", id);
    pinsys_rmtree(PIN_ROOT_CARD, p);
    if (with_saves) { snprintf(p, sizeof p, PINSYS_SAVES "/%s", id); pinsys_rmtree(PIN_ROOT_CARD, p); }
    pinsys_game_clear_origin(id);
    return r;
}

int pinsys_install_inbox(volatile int *progress)
{
    int fd = A->fs_open(PIN_ROOT_CARD, PINSYS_INBOX, PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return 0;
    char names[32][256];
    int n = 0;
    struct pin_dirent e;
    while (n < 32 && A->fs_readdir(fd, &e) == 1) {
        size_t l = strlen(e.name);
        if (e.type == PIN_FT_FILE && l > 8 && !strcmp(e.name + l - 8, ".tar.zst")) memcpy(names[n++], e.name, 256);
    }
    A->fs_close(fd);
    int ok = 0;
    for (int i = 0; i < n; i++) {
        char p[300];
        snprintf(p, sizeof p, PINSYS_INBOX "/%s", names[i]);
        char id[65] = "";
        int r = pinsys_install_package(p, 0, id, progress);
        if (r == 0 || r == PINSYS_E_OLDER) A->fs_remove(PIN_ROOT_CARD, p);
        if (r == 0) { ok++; pinsys_game_clear_origin(id); }   // sideloaded (7a)
    }
    return ok;
}

// ------------------------------------------------------------ from the marketplace
int pinsys_needs_console_update(const char *js, const json_tok_t *t, int n, int obj)
{
    int v = obj >= 0 ? json_obj_get(js, t, n, obj, "needs_console_update") : -1, b = 0;
    return v >= 0 && !json_bool(js, &t[v], &b) && b;
}

// PINSYS_E_CONSOLE with a readable message when the server says so.
static int console_check(const char *id, const char *js, const json_tok_t *t, int n)
{
    if (!pinsys_needs_console_update(js, t, n, 0)) return 0;
    uint32_t ma, mi;
    int64_t gma = 0, gmi = 0;
    pinsys_console_abi(&ma, &mi);
    int ab = json_obj_get(js, t, n, 0, "abi");
    if (ab >= 0 && t[ab].type == JSON_OBJ) { json_get_int(js, t, n, ab, "major", &gma); json_get_int(js, t, n, ab, "minor", &gmi); }
    if (gma) return pinsys_fail(PINSYS_E_CONSOLE, "%s needs a console system update (game ABI %d.%d, console %u.%u)", id, (int)gma, (int)gmi, (unsigned)ma, (unsigned)mi);
    return pinsys_fail(PINSYS_E_CONSOLE, "%s needs a console system update (console ABI %u.%u)", id, (unsigned)ma, (unsigned)mi);
}

static int get_full(const char *id, const char *js, json_tok_t *t, int n, int obj, volatile int *progress)
{
    char url[300], sha[65], pkg[200];
    int64_t size = 0, ver = 0;
    if (obj < 0 || json_get_str(js, t, n, obj, "url", url, sizeof url) < 0 ||
        json_get_int(js, t, n, obj, "size", &size) < 0 || get_sha(js, t, n, obj, "sha256", sha, sizeof sha) != 64)
        return pinsys_fail(PINSYS_E_FORMAT, "no package for %s", id);
    json_get_int(js, t, n, obj, "version", &ver);
    snprintf(pkg, sizeof pkg, PINSYS_CACHE "/%s-%d.tar.zst", id, (int)ver);
    int r = pinsys_download(url, pkg, (uint64_t)size, sha, 0);
    if (r) return r;
    r = pinsys_install_package(pkg, PINSYS_INSTALL_FORCE | PINSYS_INSTALL_FROM_STORE, 0, progress);
    A->fs_remove(PIN_ROOT_CARD, pkg);
    return r ? r : (int)ver;
}

int pinsys_get_game(const char *id, volatile int *progress)
{
    char path[160], *js = 0;
    size_t len;
    // A bridge builds the package when asked to (the answer then has "full").
    snprintf(path, sizeof path, "/api/v1/games/%s%s", id, pinsys_store_is_bridge(pinsys_store_active()) ? "?prepare=1" : "");
    int st = pinsys_api("GET", path, 0, 1, &js, &len);          // signed in: the publisher's own pending version too
    if (st != 200) { free(js); return st < 0 ? st : pinsys_fail(PINSYS_E_STATUS, "game %s: HTTP %d", id, st); }
    json_tok_t *t = malloc(sizeof *t * 4096);
    int n = t ? json_parse(js, len, t, 4096) : -1;
    int pk = n > 0 ? json_obj_get(js, t, n, 0, "package") : -1;
    if (pk < 0 && n > 0) pk = json_obj_get(js, t, n, 0, "full");
    int r = n <= 0 ? pinsys_fail(PINSYS_E_FORMAT, "bad JSON") : console_check(id, js, t, n);
    if (!r) r = get_full(id, js, t, n, pk, progress);
    if (r >= 0) pinsys_game_set_origin(id, pinsys_store_active());   // 7a: updates come from here
    free(t); free(js);
    return r;
}

static int update_game(const char *id, volatile int *progress);

// 7a: updates and deltas only from the game's origin store.
int pinsys_update_game(const char *id, volatile int *progress)
{
    if (!pinsys_installed_version(id)) return pinsys_get_game(id, progress);
    int was = pinsys_enter_origin(id);
    if (was < 0) return was;
    int r = update_game(id, progress);
    pinsys_store_use(was);
    return r;
}

static int update_game(const char *id, volatile int *progress)
{
    int from = pinsys_installed_version(id);
    char path[200], *js = 0;
    size_t len;
    snprintf(path, sizeof path, "/api/v1/games/%s/update?from=%d", id, from);
    int st = pinsys_api("GET", path, 0, 1, &js, &len);
    if (st != 200) { free(js); return st < 0 ? st : pinsys_fail(PINSYS_E_STATUS, "update %s: HTTP %d", id, st); }
    json_tok_t *t = malloc(sizeof *t * 4096);
    int n = t ? json_parse(js, len, t, 4096) : -1, r = 0;
    int64_t latest = 0, dsize = 0, fsize = 0;
    if (n <= 0 || json_get_int(js, t, n, 0, "latest", &latest) < 0) { r = pinsys_fail(PINSYS_E_FORMAT, "bad update plan"); goto out; }
    if (latest <= from) goto out;                     // up to date
    if ((r = console_check(id, js, t, n))) goto out;
    int full = json_obj_get(js, t, n, 0, "full");
    int da = json_obj_get(js, t, n, 0, "deltas");
    json_get_int(js, t, n, 0, "deltas_size", &dsize);
    if (full >= 0) json_get_int(js, t, n, full, "size", &fsize);
    if (da >= 0 && t[da].size > 0 && t[da].size <= 64 && dsize < fsize) {
        int cnt = t[da].size;
        char (*paths)[200] = malloc((size_t)cnt * 200);
        const char **pp = malloc(sizeof(char *) * (size_t)cnt);
        if (!paths || !pp) { free(paths); free(pp); r = PIN_E_NOMEM; goto out; }
        for (int i = 0; i < cnt && !r; i++) {
            int o = json_arr_get(t, n, da, i);
            char url[300], sha[65];
            int64_t sz = 0, f = 0, to = 0;
            if (o < 0 || json_get_str(js, t, n, o, "url", url, sizeof url) < 0 || json_get_int(js, t, n, o, "size", &sz) < 0 ||
                get_sha(js, t, n, o, "sha256", sha, sizeof sha) != 64 || json_get_int(js, t, n, o, "from", &f) < 0 ||
                json_get_int(js, t, n, o, "to", &to) < 0) { r = pinsys_fail(PINSYS_E_FORMAT, "bad delta entry"); break; }
            snprintf(paths[i], 200, PINSYS_CACHE "/%s-%d-%d.delta.tar.zst", id, (int)f, (int)to);
            pp[i] = paths[i];
            r = pinsys_download(url, paths[i], (uint64_t)sz, sha, 0);
        }
        if (!r) r = pinsys_apply_deltas(id, pp, cnt, progress);
        for (int i = 0; i < cnt; i++) A->fs_remove(PIN_ROOT_CARD, paths[i]);
        free(paths); free(pp);
        if (r) {                                       // fall back to the full package
            pin_logl(PIN_LOG_WARN, "pinsys: delta update of %s failed (%s), using the full package", id, pinsys_last_error());
            r = get_full(id, js, t, n, full, progress);
        } else r = (int)latest;
    } else {
        r = get_full(id, js, t, n, full, progress);
    }
out:
    free(t); free(js);
    return r;
}

// ---------------------------------------------------- sliced automatic installs
// Isolated cache stages; no active game or save tree is written during prepare.
#include <pinstant/pin_version.h>
#define AUTO_JOURNAL PINSYS_CACHE "/auto-update.json"
#define AUTO_MANIFEST_MAX (128u*1024u)
#define AUTO_FILES_MAX 512
#define AUTO_IO 4096
struct auto_walk { char path[256]; int fd; };
struct pinsys_auto_stage {
    struct manifest base;
    struct full full;
    int phase,after_verify,index,fd,package_fd,manifest_fd,verify_entry;
    int error,tr,finished_z,have_note,ph_index,ph_count,trusted;
    uint64_t pos,total,package_size,package_pos,ph_offset;
    uint32_t stamp;
    char id[65],stage[100],old[100],package[240],entry[256],verify_root[100];
    int origin_set;char bridge[65];   /* the caller named the origin: "" = not a store bridge */
    struct pinsys_auto_stage *persisted;
    int from,to;
    sha256_ctx hash;
    ZSTD_DStream *z;
    ZSTD_inBuffer input;
    uint8_t in[AUTO_IO],out[AUTO_IO];
    struct auto_walk walk[16];int depth;
};
enum { AU_BASE=1,AU_TREE,AU_CLEAN,AU_UNPACK,AU_MANIFEST,AU_ELF,AU_PERSISTED,AU_READY };
static uint32_t auto_serial;
static int auto_recover_reset;
static struct pinsys_auto_stage *auto_active;
static void auto_paths(uint32_t stamp,char stage[100],char old[100]){
    snprintf(stage,100,PINSYS_CACHE "/.auto-%08x-new",stamp);
    snprintf(old,100,PINSYS_CACHE "/.auto-%08x-old",stamp);
}
static void auto_raw_hash(const char *raw,size_t n,char hex[65]){
    sha256_ctx hash;uint8_t bytes[32];sha256_init(&hash);sha256_update(&hash,raw,n);sha256_final(&hash,bytes);sha256_hex(bytes,hex);
}
static int auto_journal(const struct pinsys_auto_stage *j,int phase){
    char text[512],base[65],target[65]="";auto_raw_hash(j->base.raw,j->base.raw_len,base);
    if(phase)auto_raw_hash(j->full.m.raw,j->full.m.raw_len,target);
    int n=snprintf(text,sizeof text,"{\"id\":\"%s\",\"from\":%d,\"to\":%d,\"stamp\":%u,\"phase\":%d,\"base\":\"%s\",\"target\":\"%s\"}\n",j->id,j->from,j->to,j->stamp,phase,base,target);
    int result=pinsys_card_write(AUTO_JOURNAL,text,(size_t)n);
    if(!result)auto_recover_reset=1;
    return result;
}
static int auto_tokens(const char *raw,json_tok_t **out){
    size_t length=strlen(raw);if(length>AUTO_MANIFEST_MAX)return -1;
    int capacity=(int)length/2+64;*out=malloc((size_t)capacity*sizeof **out);
    return *out?json_parse(raw,length,*out,capacity):-1;
}
static int auto_subtree_equal(const char *a,const json_tok_t *at,int ai,const char *b,const json_tok_t *bt,int bi){
    if(ai<0||bi<0)return ai<0&&bi<0;
    // Conservative equality permits whitespace changes, never new requirements.
    if(at[ai].type!=bt[bi].type)return 0;
    size_t x=(size_t)at[ai].start,y=(size_t)bt[bi].start;int quoted=at[ai].type==JSON_STR,escape=0;
    while(x<(size_t)at[ai].end&&y<(size_t)bt[bi].end){
        if(!quoted){while(x<(size_t)at[ai].end&&strchr(" \r\n\t",a[x]))x++;while(y<(size_t)bt[bi].end&&strchr(" \r\n\t",b[y]))y++;}
        if(x==(size_t)at[ai].end||y==(size_t)bt[bi].end)break;
        if(a[x]!=b[y])return 0;
        if(a[x]=='"'&&!escape)quoted=!quoted;
        if(a[x]=='\\'&&!escape)escape=1;else escape=0;x++;y++;
    }
    while(x<(size_t)at[ai].end&&strchr(" \r\n\t",a[x]))x++;
    while(y<(size_t)bt[bi].end&&strchr(" \r\n\t",b[y]))y++;
    return x==(size_t)at[ai].end&&y==(size_t)bt[bi].end;
}
// The verifier and collector must both be able to walk every accepted file.
// Collector needs one frame for the leaf as well as the root/directories.
static int auto_file_bounds(const char *root,const char *path){
    if(strlen(root)+1+strlen(path)>=256)return 0;
    int dirs=0;for(const char *p=path;*p;p++)if(*p=='/'&&++dirs>14)return 0;
    return 1;
}
static int auto_case_equal(const char *a,const char *b){
    while(*a&&*b){unsigned x=(unsigned char)*a++,y=(unsigned char)*b++;if(x>='A'&&x<='Z')x+=32;if(y>='A'&&y<='Z')y+=32;if(x!=y)return 0;}
    return !*a&&!*b;
}
static int auto_ordinary_app(const char *raw,const json_tok_t *t,int n){
    int at=json_obj_get(raw,t,n,0,"background"),background=0;
    if(at>=0&&(json_bool(raw,&t[at],&background)||background))return 0;
    char text[96];at=json_obj_get(raw,t,n,0,"category");
    if(at>=0){if(json_str(raw,&t[at],text,sizeof text)<0)return 0;
        if(auto_case_equal(text,"screen savers")||auto_case_equal(text,"screensaver"))return 0;}
    at=json_obj_get(raw,t,n,0,"presentation");
    if(at>=0){if(json_str(raw,&t[at],text,sizeof text)<0)return 0;
        if(strcmp(text,"fullscreen")&&strcmp(text,"modal")&&strcmp(text,"micro"))return 0;}
    return 1;
}
static int auto_policy(struct pinsys_auto_stage *j){
    json_tok_t *a=0,*b=0;int an=auto_tokens(j->base.raw,&a),bn=auto_tokens(j->full.m.raw,&b),ok=0,bridge=0;
    if(an<=0||bn<=0)goto done;
    char oldtype[16]="game",newtype[16]="game",minimum[48]="";
    if(json_obj_get(j->base.raw,a,an,0,"type")>=0&&json_get_str(j->base.raw,a,an,0,"type",oldtype,sizeof oldtype))goto done;
    if(json_obj_get(j->full.m.raw,b,bn,0,"type")>=0&&json_get_str(j->full.m.raw,b,bn,0,"type",newtype,sizeof newtype))goto done;
    if(strcmp(oldtype,newtype))goto done;
    if(!strcmp(newtype,"app")){
        if(!auto_ordinary_app(j->base.raw,a,an)||!auto_ordinary_app(j->full.m.raw,b,bn))goto done;
    }else if(!strcmp(newtype,"bridge")){
        // A store bridge updates by itself only while what it may reach stays
        // the same: hosts, folders, what it delivers and its id prefix.
        static const char *const same[]={"hosts","folders","delivers","id_prefix"};
        int ob=json_obj_get(j->base.raw,a,an,0,"bridge"),nb=json_obj_get(j->full.m.raw,b,bn,0,"bridge");
        if(ob<0||nb<0)goto done;
        for(size_t i=0;i<sizeof same/sizeof same[0];i++)
            if(!auto_subtree_equal(j->base.raw,a,json_obj_get(j->base.raw,a,an,ob,same[i]),j->full.m.raw,b,json_obj_get(j->full.m.raw,b,bn,nb,same[i])))goto done;
        const char **paths=malloc(sizeof *paths*(size_t)(j->full.m.nfiles+1));if(!paths)goto done;
        for(int i=0;i<j->full.m.nfiles;i++)paths[i]=j->full.m.files[i].path;
        int rules=pinsys_bridge_package_check(j->full.m.raw,j->full.m.raw_len,paths,j->full.m.nfiles,0,0);
        free(paths);if(rules!=1)goto done;
        bridge=1;
    }else if(strcmp(newtype,"game")&&strcmp(newtype,"engine"))goto done;
    int declared_min=json_obj_get(j->full.m.raw,b,bn,0,"sdk_min");
    // Engine-run data from a store bridge (no entry, a format an engine plays)
    // calls no ABI and is built with no SDK: there is no minimum to compare.
    // Only for a game whose origin is a bridge; the item rules below still run.
    // The updater names the origin it already read and re-checks (one card
    // read fewer per step); any other caller's is read from the record here.
    const char *from_bridge=j->bridge[0]?j->bridge:0;
    if(!j->origin_set){char o_sid[40],o_url[128];const char *b=0;
        if(!pinsys_game_origin_info(j->id,o_sid,o_url))b=pinsys_bridge_url_id(o_url);
        if(b&&strlen(b)<sizeof j->bridge){snprintf(j->bridge,sizeof j->bridge,"%s",b);from_bridge=j->bridge;}
        else if(b)goto done;
    }
    int data_only=from_bridge&&!strcmp(newtype,"game")&&json_obj_get(j->full.m.raw,b,bn,0,"entry")<0&&json_obj_get(j->full.m.raw,b,bn,0,"requires")>=0&&
        json_obj_get(j->full.m.raw,b,bn,0,"sdk_api")<0&&json_obj_get(j->full.m.raw,b,bn,0,"sdk_version")<0&&json_obj_get(j->full.m.raw,b,bn,0,"abi")<0;
    if(declared_min<0&&data_only){
    }else if(declared_min>=0){
        if(json_get_str(j->full.m.raw,b,bn,0,"sdk_min",minimum,sizeof minimum)||!pinsys_sdk_minimum_ok(minimum))goto done;
    }else{
        // Old packages record build provenance, not a minimum. Catalogs infer
        // sdk_min from sdk_version, including the pre-release-era "1.0.0".
        // An executable still MUST pass the actual ELF ABI note/table check.
        if(json_get_str(j->full.m.raw,b,bn,0,"sdk_version",minimum,sizeof minimum)||
           (!pinsys_sdk_minimum_ok(minimum)&&strcmp(minimum,"1.0.0")))goto done;
        int abi=json_obj_get(j->full.m.raw,b,bn,0,"abi");
        if(abi>=0){int64_t major,minor;
            if(b[abi].type!=JSON_OBJ||json_get_int(j->full.m.raw,b,bn,abi,"major",&major)||
               json_get_int(j->full.m.raw,b,bn,abi,"minor",&minor)||major!=A->abi_major||minor<0||(uint64_t)minor>A->abi_minor)goto done;
        }
    }
    int permissions=json_obj_get(j->full.m.raw,b,bn,0,"permissions"),oldpermissions=json_obj_get(j->base.raw,a,an,0,"permissions");
    if(permissions>=0){
        if(b[permissions].type!=JSON_ARR)goto done;
        for(int i=0;i<b[permissions].size;i++){
            int token=json_arr_get(b,bn,permissions,i),found=0;char permission[80];
            if(token<0||json_str(j->full.m.raw,&b[token],permission,sizeof permission)<0)goto done;
            if(oldpermissions>=0&&a[oldpermissions].type==JSON_ARR)
                for(int k=0;k<a[oldpermissions].size;k++){
                    int oldtoken=json_arr_get(a,an,oldpermissions,k);char previous[80];
                    if(oldtoken>=0&&json_str(j->base.raw,&a[oldtoken],previous,sizeof previous)>=0&&!strcmp(permission,previous))found=1;
                }
            if(!found)goto done;
        }
    }
    int requirements=json_obj_get(j->full.m.raw,b,bn,0,"requires"),oldrequirements=json_obj_get(j->base.raw,a,an,0,"requires");
    if(!auto_subtree_equal(j->base.raw,a,oldrequirements,j->full.m.raw,b,requirements))goto done;
    if(!strcmp(newtype,"engine")&&!auto_subtree_equal(j->base.raw,a,json_obj_get(j->base.raw,a,an,0,"provides"),j->full.m.raw,b,json_obj_get(j->full.m.raw,b,bn,0,"provides")))goto done;
    j->entry[0]=0;
    json_get_str(j->full.m.raw,b,bn,0,"entry",j->entry,sizeof j->entry);
    if(bridge){if(j->entry[0]||requirements>=0)goto done;}
    else if(!j->entry[0]&&requirements<0)goto done;
    {   // an item that came from a bridge stays engine-run data, whatever its update says
        const char *from=from_bridge;
        if(from){
            const char **paths=malloc(sizeof *paths*(size_t)(j->full.m.nfiles+1));if(!paths)goto done;
            for(int i=0;i<j->full.m.nfiles;i++)paths[i]=j->full.m.files[i].path;
            int rules=pinsys_bridged_item_check(from,j->full.m.raw,j->full.m.raw_len,paths,j->full.m.nfiles);
            free(paths);if(rules)goto done;
        }
    }
    if(j->entry[0]&&(!pinsys_path_ok(j->entry)||!manifest_find(&j->full.m,j->entry)))goto done;
    struct pin_fs_info info;uint64_t need=j->full.m.raw_len;
    char current[100];snprintf(current,sizeof current,PINSYS_GAMES "/%s",j->id);
    for(int i=0;i<j->full.m.nfiles;i++){
        if(!auto_file_bounds(j->stage,j->full.m.files[i].path)||!auto_file_bounds(current,j->full.m.files[i].path)||
           UINT64_MAX-need<j->full.m.files[i].size)goto done;
        need+=j->full.m.files[i].size;
    }
    if(!A->fs_info||A->fs_info(PIN_ROOT_CARD,&info)||need>info.free_bytes)goto done;
    ok=1;
done:free(a);free(b);return ok?0:PINSYS_E_CONSOLE;
}
// A manual confirmed replacement may be locally divergent: use the complete
// verified archive, never a delta or a trust claim about old payload hashes.
static int sideload_policy(struct full *f)
{
    char origin[140],current[100];struct pin_stat stat;
    snprintf(origin,sizeof origin,PINSYS_GAMES "/%s.origin.json",f->expected_id);
    if(A->fs_stat(PIN_ROOT_CARD,origin,&stat)!=PIN_E_NOENT)return PINSYS_E_STORE;
    struct pinsys_auto_stage *policy=calloc(1,sizeof *policy);if(!policy)return PIN_E_NOMEM;
    snprintf(current,sizeof current,PINSYS_GAMES "/%s",f->expected_id);
    int r=manifest_load(current,&policy->base);
    if(!r&&(policy->base.version!=f->expected_from||strcmp(policy->base.id,f->expected_id)))r=PIN_E_BUSY;
    if(!r){
        snprintf(policy->id,sizeof policy->id,"%s",f->expected_id);
        snprintf(policy->stage,sizeof policy->stage,PINSYS_GAMES "/%s.new",f->expected_id);
        policy->full.m=f->m; // borrowed only; free the owned base below
        r=auto_policy(policy);
    }
    manifest_free(&policy->base);free(policy);return r;
}
static int auto_fail(struct pinsys_auto_stage *j,int error){j->error=error;return error;}
static int auto_file_order(const void *a,const void *b){return strcmp((*(const struct mfile *const*)a)->path,(*(const struct mfile *const*)b)->path);}
static int auto_verify_start(struct pinsys_auto_stage *j,int after){
    j->index=0;j->pos=0;j->total=0;j->after_verify=after;j->phase=AU_BASE;
    struct mfile **order=malloc((size_t)(j->base.nfiles?j->base.nfiles:1)*sizeof *order);if(!order)return PIN_E_NOMEM;
    for(int i=0;i<j->base.nfiles;i++){
        if(!j->base.files[i].path||!auto_file_bounds(j->verify_root,j->base.files[i].path)||j->base.files[i].size>UINT64_MAX-j->total){free(order);return PINSYS_E_FORMAT;}
        order[i]=&j->base.files[i];j->total+=j->base.files[i].size;
    }
    qsort(order,(size_t)j->base.nfiles,sizeof *order,auto_file_order);
    int result=0;for(int i=1;i<j->base.nfiles;i++)if(!strcmp(order[i-1]->path,order[i]->path)){result=PINSYS_E_FORMAT;break;}
    free(order);return result;
}
static struct pinsys_auto_stage *auto_stage_open_at(const char *id,int from,const char *directory){
    if(!id||!id_ok(id)||from<1)return 0;
    struct pinsys_auto_stage *j=calloc(1,sizeof *j);if(!j)return 0;
    j->fd=j->package_fd=j->manifest_fd=j->full.w.fd=-1;
    for(int i=0;i<16;i++)j->walk[i].fd=-1;
    snprintf(j->id,sizeof j->id,"%s",id);j->from=from;
    char path[100];snprintf(path,sizeof path,"%s",directory);snprintf(j->verify_root,sizeof j->verify_root,"%s",directory);
    struct pin_stat stat;char manifest[120];snprintf(manifest,sizeof manifest,"%s/manifest.json",path);
    if(A->fs_stat(PIN_ROOT_CARD,manifest,&stat)||stat.size>AUTO_MANIFEST_MAX||manifest_load(path,&j->base)||strcmp(j->base.id,id)||j->base.version!=from||j->base.nfiles>AUTO_FILES_MAX||auto_verify_start(j,0)){
        pinsys_auto_stage_close(j);return 0;
    }
    return j;
}
// The origin store's address, as the updater read it from the origin record
// (it checks that record again before it commits).
void pinsys_auto_stage_origin(struct pinsys_auto_stage *j,const char *store_url){
    const char *b=store_url?pinsys_bridge_url_id(store_url):0;
    if(!j||(b&&strlen(b)>=sizeof j->bridge))return;      /* left unset: the policy reads the record itself */
    snprintf(j->bridge,sizeof j->bridge,"%s",b?b:"");j->origin_set=1;
}
struct pinsys_auto_stage *pinsys_auto_stage_open(const char *id,int from){
    char directory[100];if(!id||!id_ok(id))return 0;
    snprintf(directory,sizeof directory,PINSYS_GAMES "/%s",id);return auto_stage_open_at(id,from,directory);
}
int pinsys_auto_stage_trust(struct pinsys_auto_stage *j,const char *raw){
    if(!j||!raw||strlen(raw)>AUTO_MANIFEST_MAX||j->phase!=AU_BASE)return PIN_E_INVAL;
    struct manifest origin;char *copy=strdup(raw);if(!copy)return PIN_E_NOMEM;
    int result=manifest_parse(&origin,copy,strlen(copy));
    if(result){manifest_free(&origin);return auto_fail(j,PINSYS_E_VERIFY);}
    int same=!strcmp(origin.id,j->id)&&origin.version==j->from&&origin.nfiles==j->base.nfiles;
    for(int i=0;same&&i<j->base.nfiles;i++){
        struct mfile *file=manifest_find(&origin,j->base.files[i].path);
        if(!file||file->size!=j->base.files[i].size||strcmp(file->sha,j->base.files[i].sha))same=0;
    }
    json_tok_t *a=0,*b=0;int an=auto_tokens(j->base.raw,&a),bn=auto_tokens(raw,&b);
    if(an<=0||bn<=0)same=0;
    for(int at=1;same&&at<an;){
        int value=at+1;char key[80];
        if(value>=an||json_str(j->base.raw,&a[at],key,sizeof key)<0){same=0;break;}
        if(strcmp(key,"files")&&strcmp(key,"origin")){
            int original=json_obj_get(raw,b,bn,0,key);
            if(!auto_subtree_equal(j->base.raw,a,value,raw,b,original))same=0;
        }
        at=json_next(a,an,value);
    }
    free(a);free(b);manifest_free(&origin);
    if(!same)return auto_fail(j,PINSYS_E_VERIFY);
    j->trusted=1;return 0;
}
static int auto_verify_step(struct pinsys_auto_stage *j){
    char path[400];
    if(j->index==j->base.nfiles){
        snprintf(j->walk[0].path,sizeof j->walk[0].path,"%s",j->verify_root);j->depth=0;j->phase=AU_TREE;return 0;
    }
    struct mfile *f=&j->base.files[j->index];snprintf(path,sizeof path,"%s/%s",j->verify_root,f->path);
    if(j->fd<0){
        struct pin_stat st;if(A->fs_stat(PIN_ROOT_CARD,path,&st)||st.type!=PIN_FT_FILE||st.size!=f->size)return auto_fail(j,PINSYS_E_VERIFY);
        j->fd=A->fs_open(PIN_ROOT_CARD,path,PIN_O_READ);if(j->fd<0)return auto_fail(j,j->fd);sha256_init(&j->hash);j->pos=0;return 0;
    }
    int64_t n=A->fs_read(j->fd,j->out,sizeof j->out);if(n<0)return auto_fail(j,(int)n);
    if(n){sha256_update(&j->hash,j->out,(size_t)n);j->pos+=(uint64_t)n;return 0;}
    uint8_t digest[32];char hex[65];sha256_final(&j->hash,digest);sha256_hex(digest,hex);
    A->fs_close(j->fd);j->fd=-1;
    if(j->pos!=f->size||strcmp(hex,f->sha))return auto_fail(j,PINSYS_E_VERIFY);
    j->index++;return 0;
}
static int auto_tree_step(struct pinsys_auto_stage *j){
    struct auto_walk *w=&j->walk[j->depth];
    if(w->fd<0){w->fd=A->fs_open(PIN_ROOT_CARD,w->path,PIN_O_READ|PIN_O_DIRECTORY);return w->fd<0?auto_fail(j,w->fd):0;}
    struct pin_dirent entry;int n=A->fs_readdir(w->fd,&entry);if(n<0)return auto_fail(j,n);
    if(!n){
        A->fs_close(w->fd);w->fd=-1;
        if(j->depth){j->depth--;return 0;}
        j->phase=j->after_verify?AU_READY:AU_CLEAN;return j->after_verify?2:1;
    }
    if(!strcmp(entry.name,".")||!strcmp(entry.name,".."))return 0;
    if(strchr(entry.name,'/')||strchr(entry.name,'\\'))return auto_fail(j,PINSYS_E_FORMAT);
    char child[256];int length=snprintf(child,sizeof child,"%s/%s",w->path,entry.name);if(length<0||length>=(int)sizeof child)return auto_fail(j,PINSYS_E_FORMAT);
    if(entry.type==PIN_FT_DIR){if(j->depth==15)return auto_fail(j,PINSYS_E_FORMAT);j->depth++;snprintf(j->walk[j->depth].path,256,"%s",child);return 0;}
    size_t prefix=strlen(j->verify_root)+1;
    if(!strcmp(child+prefix,"manifest.json"))return 0;
    return manifest_find(&j->base,child+prefix)?0:auto_fail(j,PINSYS_E_VERIFY);
}
// Full archive callbacks reuse the same real file/hash verifier as manual
// installs, but the first manifest is validated before creating a unique stage.
static int auto_full_entry(void *ctx,const char *path,uint64_t size,int type){
    struct pinsys_auto_stage *j=ctx;
    if(!j->full.have_manifest&&size>AUTO_MANIFEST_MAX)return -1;
    return full_entry(&j->full,path,size,type);
}
static int auto_full_data(void *ctx,const void *data,size_t size){return full_data(&((struct pinsys_auto_stage*)ctx)->full,data,size);}
static int auto_full_end(void *ctx){
    struct pinsys_auto_stage *j=ctx;struct full *f=&j->full;
    if(f->have_manifest){
        if(!f->cur)return 0;
        uint8_t bytes[32];char hex[65];sha256_final(&f->w.sha,bytes);sha256_hex(bytes,hex);
        int synced=A->fs_sync(f->w.fd),closed=A->fs_close(f->w.fd);f->w.fd=-1;
        if(synced||closed||f->w.n!=f->cur->size||strcmp(hex,f->cur->sha)){f->u.err=PINSYS_E_VERIFY;return -1;}
        f->cur->seen=1;f->cur=0;return 0;
    }
    f->mbuf[f->mlen]=0;int result=manifest_parse(&f->m,f->mbuf,f->mlen);f->mbuf=0;
    if(result)return -1;
    if(strcmp(f->m.id,j->id)||f->m.version!=j->to||j->to<=j->from||f->m.nfiles>AUTO_FILES_MAX||auto_policy(j))return -1;
    f->have_manifest=1;snprintf(f->stage,sizeof f->stage,"%s",j->stage);
    return 0;
}
int pinsys_auto_stage_package(struct pinsys_auto_stage *j,const char *package,int to){
    if(!j||j->error||j->phase!=AU_CLEAN||!package||!pinsys_path_ok(package)||to<=j->from)return PIN_E_INVAL;
    if(auto_active)return PIN_E_BUSY;
    int ready=pinsys_auto_recover_step();if(ready!=1)return ready<0?ready:PIN_E_BUSY;
    j->to=to;snprintf(j->package,sizeof j->package,"%s",package);
    struct pin_stat st;int chosen=0;
    for(int i=0;i<32;i++){
        j->stamp=(uint32_t)pin_time_us()+ ++auto_serial;auto_paths(j->stamp,j->stage,j->old);
        int stage_status=A->fs_stat(PIN_ROOT_CARD,j->stage,&st),old_status=A->fs_stat(PIN_ROOT_CARD,j->old,&st);
        if((stage_status<0&&stage_status!=PIN_E_NOENT)||(old_status<0&&old_status!=PIN_E_NOENT))return PIN_E_IO;
        if(stage_status==PIN_E_NOENT&&old_status==PIN_E_NOENT){chosen=1;break;}
    }
    if(!chosen)return PIN_E_BUSY;
    int result=auto_journal(j,0);if(result)return result;
    auto_active=j;
    j->package_fd=A->fs_open(PIN_ROOT_CARD,package,PIN_O_READ);if(j->package_fd<0)return auto_fail(j,j->package_fd);
    if(A->fs_stat(PIN_ROOT_CARD,package,&st))return auto_fail(j,PIN_E_IO);j->package_size=st.size;
    j->z=ZSTD_createDStream();if(!j->z)return auto_fail(j,PIN_E_NOMEM);
    ZSTD_DCtx_setParameter(j->z,ZSTD_d_windowLogMax,24);
    j->full.u.tar.on_entry=auto_full_entry;j->full.u.tar.on_data=auto_full_data;j->full.u.tar.on_end=auto_full_end;j->full.u.tar.u=j;
    tar_init(&j->full.u.tar);j->input=(ZSTD_inBuffer){j->in,0,0};j->phase=AU_UNPACK;return 0;
}
static int auto_unpack_step(struct pinsys_auto_stage *j){
    if(j->input.pos==j->input.size){
        int64_t n=A->fs_read(j->package_fd,j->in,sizeof j->in);if(n<0)return auto_fail(j,(int)n);
        if(!n){
            if(!j->finished_z||(!j->tr&&tar_finish(&j->full.u.tar)!=TAR_OK)||!j->full.have_manifest)return auto_fail(j,PINSYS_E_FORMAT);
            for(int i=0;i<j->full.m.nfiles;i++)if(!j->full.m.files[i].seen)return auto_fail(j,PINSYS_E_VERIFY);
            A->fs_close(j->package_fd);j->package_fd=-1;ZSTD_freeDStream(j->z);j->z=0;
            char path[130];snprintf(path,sizeof path,"%s/manifest.json",j->stage);pinsys_card_mkdirs(path);
            j->manifest_fd=A->fs_open(PIN_ROOT_CARD,path,PIN_O_WRITE|PIN_O_CREATE|PIN_O_TRUNC);
            if(j->manifest_fd<0)return auto_fail(j,j->manifest_fd);j->pos=0;j->phase=AU_MANIFEST;return 0;
        }
        j->input.size=(size_t)n;j->input.pos=0;j->package_pos+=(uint64_t)n;return 0;
    }
    ZSTD_outBuffer output={j->out,sizeof j->out,0};size_t result=ZSTD_decompressStream(j->z,&output,&j->input);
    if(ZSTD_isError(result))return auto_fail(j,PINSYS_E_FORMAT);
    j->finished_z=result==0;
    if(output.pos&&!j->tr){int tr=tar_feed(&j->full.u.tar,j->out,output.pos);if(tr<0)return auto_fail(j,PINSYS_E_VERIFY);j->tr=tr==TAR_END;}
    return 0;
}
static int auto_persisted_start(struct pinsys_auto_stage *j){
    j->persisted=auto_stage_open_at(j->id,j->to,j->stage);
    if(!j->persisted)return auto_fail(j,PINSYS_E_VERIFY);
    if(j->persisted->base.raw_len!=j->full.m.raw_len||memcmp(j->persisted->base.raw,j->full.m.raw,j->full.m.raw_len))return auto_fail(j,PINSYS_E_VERIFY);
    j->persisted->trusted=1;j->phase=AU_PERSISTED;return 0;
}
static int auto_persisted_step(struct pinsys_auto_stage *j){
    int result=pinsys_auto_stage_step(j->persisted);if(result<0)return auto_fail(j,result);if(!result)return 0;
    pinsys_auto_stage_close(j->persisted);j->persisted=0;
    char path[120];snprintf(path,sizeof path,"%s/manifest.json",j->verify_root);size_t length;char *raw=pinsys_read_file(PIN_ROOT_CARD,path,&length);
    int same=raw&&length==j->base.raw_len&&!memcmp(raw,j->base.raw,length);free(raw);
    return same?auto_verify_start(j,1):auto_fail(j,PINSYS_E_VERIFY);
}
static int auto_manifest_step(struct pinsys_auto_stage *j){
    size_t remaining=j->full.m.raw_len-(size_t)j->pos;
    if(remaining){
        size_t n=remaining>AUTO_IO?AUTO_IO:remaining;int64_t wrote=A->fs_write(j->manifest_fd,j->full.m.raw+j->pos,n);
        if(wrote<=0||(uint64_t)wrote>n)return auto_fail(j,PIN_E_IO);j->pos+=(uint64_t)wrote;return 0;
    }
    int result=A->fs_sync(j->manifest_fd),closed=A->fs_close(j->manifest_fd);j->manifest_fd=-1;if(result||closed)return auto_fail(j,result?result:closed);
    if(!j->entry[0])return auto_persisted_start(j);
    char path[400];snprintf(path,sizeof path,"%s/%s",j->stage,j->entry);j->fd=A->fs_open(PIN_ROOT_CARD,path,PIN_O_READ);
    if(j->fd<0)return auto_fail(j,j->fd);
    uint8_t header[64];if(A->fs_read(j->fd,header,64)!=64||memcmp(header,"\177ELF\2\1",6))return auto_fail(j,PINSYS_E_CONSOLE);
    uint16_t type,machine,stride;memcpy(&type,header+16,2);memcpy(&machine,header+18,2);memcpy(&j->ph_offset,header+32,8);memcpy(&stride,header+54,2);uint16_t count;memcpy(&count,header+56,2);
    if(type!=3||machine!=183||stride!=56||!count||count>128)return auto_fail(j,PINSYS_E_CONSOLE);
    j->ph_count=count;j->phase=AU_ELF;return 0;
}
static int auto_elf_step(struct pinsys_auto_stage *j){
    if(j->ph_index==j->ph_count){A->fs_close(j->fd);j->fd=-1;return j->have_note?auto_persisted_start(j):auto_fail(j,PINSYS_E_CONSOLE);}
    uint8_t h[56];if(j->ph_offset>(uint64_t)INT64_MAX-56u*(unsigned)j->ph_count||A->fs_seek(j->fd,(int64_t)(j->ph_offset+56u*(unsigned)j->ph_index++),PIN_SEEK_SET)<0||A->fs_read(j->fd,h,56)!=56)return auto_fail(j,PINSYS_E_FORMAT);
    uint32_t type;uint64_t off,size;memcpy(&type,h,4);memcpy(&off,h+8,8);memcpy(&size,h+32,8);
    if(type==3)return auto_fail(j,PINSYS_E_CONSOLE);
    if(type!=4)return 0;
    if(size>sizeof j->out||off>INT64_MAX||A->fs_seek(j->fd,(int64_t)off,PIN_SEEK_SET)<0||A->fs_read(j->fd,j->out,(size_t)size)!=(int64_t)size)return auto_fail(j,PINSYS_E_FORMAT);
    for(size_t at=0;at+12<=size;){
        uint32_t ns,ds,kind;memcpy(&ns,j->out+at,4);memcpy(&ds,j->out+at+4,4);memcpy(&kind,j->out+at+8,4);
        if(ns>size-at-12)return auto_fail(j,PINSYS_E_FORMAT);size_t desc=at+12+((ns+3u)&~3u);if(desc>size||ds>size-desc)return auto_fail(j,PINSYS_E_FORMAT);
        if(ns==9&&!memcmp(j->out+at+12,"Pinstant",9)&&kind==1){
            uint32_t major,table;if(ds<32)return auto_fail(j,PINSYS_E_FORMAT);memcpy(&major,j->out+desc,4);memcpy(&table,j->out+desc+4,4);
            if(major!=1||table>A->size)return auto_fail(j,PINSYS_E_CONSOLE);j->have_note=1;
        }
        size_t next=desc+((ds+3u)&~3u);if(next<=at||next>size)return auto_fail(j,PINSYS_E_FORMAT);at=next;
    }
    return 0;
}
// Manual adoption uses the same real ELF ABI/table gate as automatic staging,
// including legacy manifests that do not declare a minimum SDK version.
static int sideload_entry_ok(struct full *f)
{
    json_tok_t *t=0;int n=auto_tokens(f->m.raw,&t);char entry[256]="";
    if(n<=0){free(t);return PINSYS_E_FORMAT;}
    json_get_str(f->m.raw,t,n,0,"entry",entry,sizeof entry);free(t);
    if(!entry[0])return 0; // content-only package; unchanged format checked above
    struct pinsys_auto_stage *check=calloc(1,sizeof *check);if(!check)return PIN_E_NOMEM;
    char path[400];snprintf(path,sizeof path,"%s/%s",f->stage,entry);
    check->fd=A->fs_open(PIN_ROOT_CARD,path,PIN_O_READ);
    int r=PINSYS_E_CONSOLE;
    if(check->fd>=0){
        uint8_t h[64];
        if(A->fs_read(check->fd,h,64)==64&&!memcmp(h,"\177ELF\2\1",6)){
            uint16_t type,machine,stride,count;
            memcpy(&type,h+16,2);memcpy(&machine,h+18,2);memcpy(&check->ph_offset,h+32,8);memcpy(&stride,h+54,2);memcpy(&count,h+56,2);
            if(type==3&&machine==183&&stride==56&&count&&count<=128){
                check->ph_count=count;r=0;
                while(!r&&check->ph_index<check->ph_count)r=auto_elf_step(check);
                if(!check->have_note)r=PINSYS_E_CONSOLE;
            }
        }
        int closed=A->fs_close(check->fd);if(!r&&closed)r=closed;
    }
    free(check);return r;
}
int pinsys_auto_stage_step(struct pinsys_auto_stage *j){
    if(!j)return PIN_E_INVAL;if(j->error)return j->error;if(!j->trusted)return PINSYS_E_VERIFY;
    switch(j->phase){case AU_BASE:return auto_verify_step(j);case AU_TREE:return auto_tree_step(j);case AU_CLEAN:return 1;
    case AU_UNPACK:return auto_unpack_step(j);case AU_MANIFEST:return auto_manifest_step(j);case AU_ELF:return auto_elf_step(j);case AU_PERSISTED:return auto_persisted_step(j);case AU_READY:return 2;default:return PIN_E_INVAL;}
}
int pinsys_auto_stage_progress(const struct pinsys_auto_stage *j){return j&&j->phase>=AU_UNPACK&&j->package_size?(int)(j->package_pos*1000/j->package_size):0;}
int pinsys_auto_stage_commit(struct pinsys_auto_stage *j){
    if(!j||j->error||j->phase!=AU_READY||auto_active!=j)return PIN_E_BUSY;
    char current[100];snprintf(current,sizeof current,PINSYS_GAMES "/%s",j->id);
    struct manifest latest;
    if(manifest_load(current,&latest))return PIN_E_BUSY;
    int unchanged=latest.version==j->from&&!strcmp(latest.id,j->id)&&latest.raw_len==j->base.raw_len&&
                  !memcmp(latest.raw,j->base.raw,j->base.raw_len);
    manifest_free(&latest);if(!unchanged)return PIN_E_BUSY;
    int result=auto_journal(j,1);if(result)return result;
    // No busy hook, yield, network or UI callback between these two renames.
    result=A->fs_rename(PIN_ROOT_CARD,current,j->old);if(result)return result;
    result=A->fs_rename(PIN_ROOT_CARD,j->stage,current);
    if(result){int restored=A->fs_rename(PIN_ROOT_CARD,j->old,current);return restored?restored:result;}
    pinsys_apps_changed++;auto_recover_reset=1;
    {   // a bridge was updated: nothing its old script built is reused
        char url[128],cache[160];snprintf(url,sizeof url,"bridge://%s",j->id);
        if(pinsys_store_find(0,url)>=0){snprintf(cache,sizeof cache,PINSYS_CACHE "/bridge/%s",j->id);pinsys_rmtree(PIN_ROOT_CARD,cache);}
    }
    return 0;
}
void pinsys_auto_stage_close(struct pinsys_auto_stage *j){
    if(!j)return;
    if(auto_active==j){auto_active=0;auto_recover_reset=1;}
    if(j->fd>=0)A->fs_close(j->fd);
    if(j->package_fd>=0)A->fs_close(j->package_fd);
    if(j->manifest_fd>=0)A->fs_close(j->manifest_fd);
    if(j->full.w.fd>=0)A->fs_close(j->full.w.fd);
    for(int i=0;i<16;i++)if(j->walk[i].fd>=0)A->fs_close(j->walk[i].fd);
    if(j->persisted)pinsys_auto_stage_close(j->persisted);
    if(j->z)ZSTD_freeDStream(j->z);free(j->full.mbuf);manifest_free(&j->full.m);manifest_free(&j->base);free(j);
}
// A depth-first collector reopens a directory after each removal; FatFs does
// not guarantee iterator validity after deleting a child. Never follows links.
static struct {
    int loaded,phase,depth,error,from,to,recorded_phase;
    char id[65],stage[100],old[100],base_hash[65],target_hash[65];
    struct auto_walk walk[16];struct pinsys_auto_stage *validator;
} auto_recovery;
static int auto_recovery_fail(int error){
    if(auto_recovery.validator)pinsys_auto_stage_close(auto_recovery.validator);
    auto_recovery.validator=0;auto_recovery.error=error;return error;
}
void pinsys_auto_recover_retry(void){auto_recover_reset=1;}
static int auto_recovery_verify(const char *path,int version,const char *expected,int phase){
    struct pinsys_auto_stage *check=auto_stage_open_at(auto_recovery.id,version,path);
    if(!check)return auto_recovery_fail(PINSYS_E_VERIFY);
    char actual[65];auto_raw_hash(check->base.raw,check->base.raw_len,actual);
    if(strlen(expected)!=64||strcmp(expected,actual)){pinsys_auto_stage_close(check);return auto_recovery_fail(PINSYS_E_VERIFY);}
    check->trusted=1;auto_recovery.validator=check;auto_recovery.phase=phase;return 0;
}
static int auto_collect(const char *path){
    if(!path||strncmp(path,PINSYS_CACHE "/.auto-",sizeof(PINSYS_CACHE "/.auto-")-1))return PINSYS_E_FORMAT;
    if(!auto_recovery.depth){snprintf(auto_recovery.walk[0].path,256,"%s",path);auto_recovery.depth=1;}
    struct auto_walk *w=&auto_recovery.walk[auto_recovery.depth-1];struct pin_stat stat;
    int stated=A->fs_stat(PIN_ROOT_CARD,w->path,&stat);if(stated<0){if(stated!=PIN_E_NOENT)return stated;auto_recovery.depth--;return auto_recovery.depth?0:1;}
    if(stat.type!=PIN_FT_DIR){int result=A->fs_remove(PIN_ROOT_CARD,w->path);if(result)return result;auto_recovery.depth--;return auto_recovery.depth?0:1;}
    int fd=A->fs_open(PIN_ROOT_CARD,w->path,PIN_O_READ|PIN_O_DIRECTORY);if(fd<0)return fd;
    struct pin_dirent entry;int count=A->fs_readdir(fd,&entry);A->fs_close(fd);if(count<0)return count;
    if(!count){int result=A->fs_remove(PIN_ROOT_CARD,w->path);if(result)return result;auto_recovery.depth--;return auto_recovery.depth?0:1;}
    if(!strcmp(entry.name,".")||!strcmp(entry.name,"..")||strchr(entry.name,'/')||strchr(entry.name,'\\')||auto_recovery.depth==16)return PINSYS_E_FORMAT;
    struct auto_walk *child=&auto_recovery.walk[auto_recovery.depth];int n=snprintf(child->path,256,"%s/%s",w->path,entry.name);if(n<0||n>=256)return PINSYS_E_FORMAT;
    auto_recovery.depth++;return 0;
}
int pinsys_auto_recover_step(void){
    if(auto_active)return PIN_E_BUSY; // never collect a live prepare/commit tree
    if(auto_recover_reset){
        if(auto_recovery.validator)pinsys_auto_stage_close(auto_recovery.validator);
        memset(&auto_recovery,0,sizeof auto_recovery);auto_recover_reset=0;
    }
    if(auto_recovery.error)return auto_recovery.error;
    if(!auto_recovery.loaded){
        auto_recovery.loaded=1;auto_recovery.phase=3;
        struct pin_stat stat;int stated=A->fs_stat(PIN_ROOT_CARD,AUTO_JOURNAL,&stat);
        if(stated==PIN_E_NOENT)return 1;
        if(stated<0)return auto_recovery_fail(stated);
        if(stat.size>768)return auto_recovery_fail(PINSYS_E_FORMAT);
        size_t length;char *raw=pinsys_read_file(PIN_ROOT_CARD,AUTO_JOURNAL,&length);
        if(!raw)return auto_recovery_fail(PIN_E_IO);
        json_tok_t t[64];int n=json_parse(raw,length,t,64);int64_t stamp,from,to,phase;
        int valid=n>0&&!json_get_str(raw,t,n,0,"id",auto_recovery.id,sizeof auto_recovery.id)&&id_ok(auto_recovery.id)&&
            !json_get_int(raw,t,n,0,"stamp",&stamp)&&stamp>=0&&stamp<=UINT32_MAX&&
            !json_get_int(raw,t,n,0,"from",&from)&&from>0&&from<=INT32_MAX&&
            !json_get_int(raw,t,n,0,"to",&to)&&to>from&&to<=INT32_MAX&&
            !json_get_int(raw,t,n,0,"phase",&phase)&&(phase==0||phase==1)&&
            !json_get_str(raw,t,n,0,"base",auto_recovery.base_hash,65)&&strlen(auto_recovery.base_hash)==64;
        if(valid&&phase==1)valid=!json_get_str(raw,t,n,0,"target",auto_recovery.target_hash,65)&&strlen(auto_recovery.target_hash)==64;
        free(raw);if(!valid)return auto_recovery_fail(PINSYS_E_FORMAT);
        auto_recovery.from=(int)from;auto_recovery.to=(int)to;auto_recovery.recorded_phase=(int)phase;
        auto_paths((uint32_t)stamp,auto_recovery.stage,auto_recovery.old);
        char current[100];snprintf(current,sizeof current,PINSYS_GAMES "/%s",auto_recovery.id);
        int current_status=A->fs_stat(PIN_ROOT_CARD,current,&stat),old_status=A->fs_stat(PIN_ROOT_CARD,auto_recovery.old,&stat);
        if((current_status<0&&current_status!=PIN_E_NOENT)||(old_status<0&&old_status!=PIN_E_NOENT))return auto_recovery_fail(PIN_E_IO);
        int current_exists=current_status>=0,old_exists=old_status>=0;
        if(old_exists){
            if(phase!=1)return auto_recovery_fail(PINSYS_E_VERIFY);
            if(!current_exists)return auto_recovery_verify(auto_recovery.old,auto_recovery.from,auto_recovery.base_hash,6);
            // The new directory must reverify after reboot before its old
            // backup is collected. A readable version number is insufficient.
            struct pinsys_auto_stage *check=auto_stage_open_at(auto_recovery.id,auto_recovery.to,current);
            if(check){
                char hash[65];auto_raw_hash(check->base.raw,check->base.raw_len,hash);
                if(!strcmp(hash,auto_recovery.target_hash)){check->trusted=1;auto_recovery.validator=check;auto_recovery.phase=4;return 0;}
                pinsys_auto_stage_close(check);
            }
            return auto_recovery_verify(auto_recovery.old,auto_recovery.from,auto_recovery.base_hash,5);
        }
        auto_recovery.phase=0;return 0; // never moved, or a rollback completed
    }
    if(auto_recovery.phase==3)return 1;
    if(auto_recovery.phase>=4){
        int result=pinsys_auto_stage_step(auto_recovery.validator);
        if(!result)return 0;
        pinsys_auto_stage_close(auto_recovery.validator);auto_recovery.validator=0;
        if(result<0){
            if(auto_recovery.phase==4)return auto_recovery_verify(auto_recovery.old,auto_recovery.from,auto_recovery.base_hash,5);
            return auto_recovery_fail(result);
        }
        char current[100];snprintf(current,sizeof current,PINSYS_GAMES "/%s",auto_recovery.id);
        if(auto_recovery.phase==5){
            struct pin_stat stat;int status=A->fs_stat(PIN_ROOT_CARD,auto_recovery.stage,&stat);
            if(status!=PIN_E_NOENT)return auto_recovery_fail(status<0?status:PIN_E_BUSY);
            result=A->fs_rename(PIN_ROOT_CARD,current,auto_recovery.stage);
            if(result)return auto_recovery_fail(result);
            result=A->fs_rename(PIN_ROOT_CARD,auto_recovery.old,current);
            if(result){A->fs_rename(PIN_ROOT_CARD,auto_recovery.stage,current);return auto_recovery_fail(result);}
        }else if(auto_recovery.phase==6){
            result=A->fs_rename(PIN_ROOT_CARD,auto_recovery.old,current);
            if(result)return auto_recovery_fail(result);
        }
        auto_recovery.phase=0;return 0;
    }
    int result=auto_collect(auto_recovery.phase==0?auto_recovery.stage:auto_recovery.old);
    if(result<0)return auto_recovery_fail(result);
    if(result){
        auto_recovery.phase++;
        if(auto_recovery.phase==2){
            int removed=A->fs_remove(PIN_ROOT_CARD,AUTO_JOURNAL);if(removed<0)return auto_recovery_fail(removed);
            auto_recovery.phase=3;return 1;
        }
    }
    return 0;
}
