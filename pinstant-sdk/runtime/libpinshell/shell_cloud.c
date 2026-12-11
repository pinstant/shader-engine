// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_cloud.c - libpinshell: cloud suspends (pin_shell_cloud.h, PROPOSED
// by agent A). The card snapshot of a suspended game
// (<card>/pinstant/suspend/<id>/suspend.pss, written by the kernel) synced
// with the game's origin store (docs/marketplace-api.md "Cloud suspends"):
//   GET  /api/v1/me/suspends                         the list
//   POST /api/v1/me/suspends/<id>/uploads            {size, sha256, meta} -> {upload_id, chunk_size, received}
//   GET  .../uploads/<upload_id>                     {received}: resume
//   PUT  .../uploads/<upload_id> + Content-Range     a chunk (416 + received: resend from there)
//   POST .../uploads/<upload_id>/commit + If-Match / If-None-Match: *   -> entry; 412 + current
//   GET  <data_url> (+ Range)                        the snapshot
//   POST /api/v1/me/suspends/<id>/claim {rev, device}
//   DELETE /api/v1/me/suspends/<id> + If-Match
// A download lands in pinstant/suspend/<id>/cloud.pss and the kernel takes
// it over with app_suspend_import (it checks the header and the kernel
// build). One request at a time on libpinsys' non-blocking HTTP client;
// card reads are sliced per pin_shell_poll(). Per-game sync state (the
// revision this card holds, an unfinished upload or download) is kept in
// pinstant/suspend-cloud/<id>.json, the console's cloud identity in
// pinstant/suspend-cloud/console.json.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pinsys.h>
#include <pinstant/pin_shell_cloud.h>
#include "pinsys_int.h"
#include "pinshell_int.h"
#include "sha256.h"

#define A (__pin_abi)

#define CLOUD_DIR   "pinstant/suspend-cloud"
#define SNAP_DIR    "pinstant/suspend"
#define SNAP_FILE   "suspend.pss"
#define CLOUD_FILE  "cloud.pss"            // the kernel's SUSPEND_CLOUD_FILE
#define SLICE       (128u << 10)           // card bytes read per poll while hashing
#define MAXE        32
#define LIST_MAX    (512u << 10)
#define RETRIES     3
#define SAVE_MAX    (32u << 20)            // one save file in memory (pinsys_sync_saves holds it whole too)

// The kernel's snapshot header (console src/kernel/suspend.c struct
// snap_hdr, 512 bytes, "PINSUSP1" version 1): the fields sent as meta.
#define H_MAGIC     0
#define H_VERSION   8
#define H_KIND      12
#define H_CREATED   16
#define H_KERNEL    48
#define H_ELF       80
#define H_KEY       144
#define H_PROG      216
#define H_TITLE     288
#define H_ABI       360
#define H_GAMEVER   364
#define H_SIZE      512

enum { R_NONE = 0, R_LIST, R_START, R_STATUS, R_PUT, R_COMMIT, R_GET, R_CLAIM, R_DELETE,
       R_SLIST, R_SGET, R_SPUT, R_SDEL };       // the save sync before a download

struct local {                              // pinstant/suspend-cloud/<id>.json
    int64_t  rev;                           // the cloud revision this card's snapshot is (0 none)
    int64_t  created;                       // ... identified by the header's created time
    char     upload_id[80];                 // unfinished upload of
    char     up_sha[65];                    //   these bytes
    uint64_t up_size;
    int64_t  up_created;
    int64_t  dl_rev;                        // unfinished download (the .part file) of this revision
    int64_t  c_rev, c_created, c_local;     // a conflict waiting for the player: the cloud's rev, when,
    char     c_dev[64];                     //   by whom, against this card's suspend (created) c_local
    int64_t  skip_created;                  // auto-upload: not this one (too big for the store / its limit)
};

static struct {
    int      inited;
    struct pin_cloud_info i;
    char     dev_id[40], dev_name[64];
    uint8_t  khash[32];
    int      khash_known;
    // the list
    struct pin_cloud_suspend e[MAXE];
    char     e_sha[MAXE][65], e_url[MAXE][200];
    int      n, listed;
    struct pin_cloud_suspend t[MAXE];       // being listed
    char     t_sha[MAXE][65], t_url[MAXE][200];
    int      tn, lstore;
    // the op
    int      store, replace, tries;
    char     gid[72];
    struct local lo;
    // request
    http_req r;
    int      rkind, rdone, rerr, rstatus, too_big;
    char     url[400], hdrs[600];
    char    *body, *buf;
    size_t   n_buf, cap, raw_len;
    struct pinsys_ssync *ss;                // the save sync before a download
    // file
    int      fd;
    uint64_t fsize, fpos;
    sha256_ctx sha;
    char     sha_hex[65];
    uint8_t  hdr[H_SIZE];
    // upload
    uint64_t chunk, sent, c_from, c_len;
    int64_t  conflict_rev;
    // download
    int      ei;                            // entry being downloaded / deleted
    uint64_t have;
    // automatic upload (user rule: every suspend goes up in the background)
    int      auto_off;
    uint64_t auto_next;                     // psa_now_ms() of the next look at the card
    char     take[72];                      // KEEP_CLOUD: download this once the list is fresh
} C = { .listed = -1, .fd = -1 };

#define AUTO_LOOK_MS   5000                 // how often the card is checked for new snapshots
#define AUTO_RETRY_MS  60000                // after an automatic upload failed (no network, store down)

static void put_hex(const uint8_t *d, int n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (int k = 0; k < n; k++) { out[2 * k] = hx[d[k] >> 4]; out[2 * k + 1] = hx[d[k] & 15]; }
    out[2 * n] = 0;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int64_t rd64(const uint8_t *p) { return (int64_t)((uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32); }
static void hstr(const uint8_t *p, int n, char *out, size_t cap)
{
    size_t k = 0;
    while (k + 1 < cap && (int)k < n && p[k]) { out[k] = (char)p[k]; k++; }
    out[k] = 0;
}

static int id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) > 70) return 0;
    for (const char *s = id; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '-')) return 0;
    return 1;
}

// ------------------------------------------------------------ identity
static void init(void)
{
    if (C.inited) return;
    C.inited = 1;
    struct pin_sys_info si;
    memset(&si, 0, sizeof si);
    si.size = sizeof si;
    if (A->sys_info && A->sys_info(&si) == 0 && si.size >= sizeof si) {
        memcpy(C.khash, si._reserved, 32);  // rc9 proposal: kernel_build (0 on older kernels)
        for (int k = 0; k < 32; k++) if (C.khash[k]) C.khash_known = 1;
    }
    size_t len;
    char *js = pinsys_card_read(CLOUD_DIR "/console.json", &len);
    if (js) {
        json_tok_t t[16];
        int n = json_parse(js, len, t, 16);
        if (n > 0) {
            json_get_str(js, t, n, 0, "id", C.dev_id, sizeof C.dev_id);
            json_get_str(js, t, n, 0, "name", C.dev_name, sizeof C.dev_name);
        }
        free(js);
    }
    if (!C.dev_id[0]) {
        uint8_t rnd[8];
        int64_t us = 0;
        if (!A->sys_random || A->sys_random(rnd, sizeof rnd) != 0) {
            A->time_utc(&us);
            uint64_t x = (uint64_t)us ^ (uint64_t)psa_now_ms() * 0x9E3779B97F4A7C15ull;
            for (int k = 0; k < 8; k++) rnd[k] = (uint8_t)(x >> (8 * k));
        }
        put_hex(rnd, 8, C.dev_id);
        if (!C.dev_name[0]) snprintf(C.dev_name, sizeof C.dev_name, "Pinstant console");
        pin_shell_cloud_set_name(C.dev_name);
    }
    if (!C.dev_name[0]) snprintf(C.dev_name, sizeof C.dev_name, "Pinstant console");
}

int pin_shell_cloud_set_name(const char *name)
{
    init();
    if (!name || !name[0] || strlen(name) >= sizeof C.dev_name) return -1;
    snprintf(C.dev_name, sizeof C.dev_name, "%s", name);
    char e1[96], e2[150], out[300];
    json_escape(e1, sizeof e1, C.dev_id);
    json_escape(e2, sizeof e2, C.dev_name);
    snprintf(out, sizeof out, "{\"id\":%s,\"name\":%s}\n", e1, e2);
    pinsys_card_mkdirs(CLOUD_DIR "/console.json");
    return pinsys_card_write(CLOUD_DIR "/console.json", out, strlen(out)) < 0 ? -1 : 0;
}

const char *pin_shell_cloud_name(void) { init(); return C.dev_name; }

static void device_json(char *out, size_t cap)
{
    char e1[96], e2[150];
    json_escape(e1, sizeof e1, C.dev_id);
    json_escape(e2, sizeof e2, C.dev_name);
    snprintf(out, cap, "{\"id\":%s,\"name\":%s}", e1, e2);
}

// ------------------------------------------------------------ local state
static void local_path(char *p, size_t n, const char *id, const char *ext) { snprintf(p, n, CLOUD_DIR "/%s.%s", id, ext); }

static void local_load(const char *id, struct local *l)
{
    memset(l, 0, sizeof *l);
    char p[128];
    local_path(p, sizeof p, id, "json");
    size_t len;
    char *js = pinsys_card_read(p, &len);
    if (!js) return;
    json_tok_t t[32];
    int n = json_parse(js, len, t, 32);
    int64_t v;
    if (n > 0) {
        if (!json_get_int(js, t, n, 0, "rev", &v)) l->rev = v;
        if (!json_get_int(js, t, n, 0, "created", &v)) l->created = v;
        json_get_str(js, t, n, 0, "upload_id", l->upload_id, sizeof l->upload_id);
        json_get_str(js, t, n, 0, "up_sha256", l->up_sha, sizeof l->up_sha);
        if (!json_get_int(js, t, n, 0, "up_size", &v)) l->up_size = (uint64_t)v;
        if (!json_get_int(js, t, n, 0, "up_created", &v)) l->up_created = v;
        if (!json_get_int(js, t, n, 0, "dl_rev", &v)) l->dl_rev = v;
        if (!json_get_int(js, t, n, 0, "c_rev", &v)) l->c_rev = v;
        if (!json_get_int(js, t, n, 0, "c_created", &v)) l->c_created = v;
        if (!json_get_int(js, t, n, 0, "c_local", &v)) l->c_local = v;
        json_get_str(js, t, n, 0, "c_device", l->c_dev, sizeof l->c_dev);
        if (!json_get_int(js, t, n, 0, "skip_created", &v)) l->skip_created = v;
    }
    free(js);
}

static void local_save(const char *id, const struct local *l)
{
    char p[128], out[768], e[100], cd[150];
    local_path(p, sizeof p, id, "json");
    json_escape(e, sizeof e, l->upload_id);
    json_escape(cd, sizeof cd, l->c_dev);
    snprintf(out, sizeof out,
             "{\"rev\":%lld,\"created\":%lld,\"upload_id\":%s,\"up_sha256\":\"%s\",\"up_size\":%llu,"
             "\"up_created\":%lld,\"dl_rev\":%lld,\"c_rev\":%lld,\"c_created\":%lld,\"c_local\":%lld,"
             "\"c_device\":%s,\"skip_created\":%lld}\n",
             (long long)l->rev, (long long)l->created, e, l->up_sha, (unsigned long long)l->up_size,
             (long long)l->up_created, (long long)l->dl_rev, (long long)l->c_rev, (long long)l->c_created,
             (long long)l->c_local, cd, (long long)l->skip_created);
    pinsys_card_mkdirs(p);
    pinsys_card_write(p, out, strlen(out));
}

// The card's snapshot header of id: 0 ok (C.hdr filled when out is 0), -1 none / not a snapshot.
static int read_header(const char *id, uint8_t *out, uint64_t *size)
{
    char p[160];
    snprintf(p, sizeof p, SNAP_DIR "/%s/" SNAP_FILE, id);
    struct pin_stat st;
    if (A->fs_stat(PIN_ROOT_CARD, p, &st) < 0 || st.type != PIN_FT_FILE || st.size < H_SIZE) return -1;
    int fd = A->fs_open(PIN_ROOT_CARD, p, PIN_O_READ);
    if (fd < 0) return -1;
    int64_t r = A->fs_read(fd, out, H_SIZE);
    A->fs_close(fd);
    if (r != H_SIZE || memcmp(out + H_MAGIC, "PINSUSP1", 8)) return -1;
    if (size) *size = st.size;
    return 0;
}

// ------------------------------------------------------------ state
static void set_fail(int status, const char *fmt, const char *arg)
{
    C.i.state = PIN_CLOUD_FAILED;
    C.i.step = PIN_CLOUD_STEP_NONE;
    C.i.error_status = status;
    snprintf(C.i.error, sizeof C.i.error, fmt, arg ? arg : "");
    psa_log("cloud: %s %s: %s (HTTP %d)", C.i.op == PIN_CLOUD_OP_UPLOAD ? "upload" : C.i.op == PIN_CLOUD_OP_DOWNLOAD ?
            "download" : C.i.op == PIN_CLOUD_OP_DELETE ? "delete" : "list", C.gid, C.i.error, status);
}

static void file_close(void)
{
    if (C.fd >= 0) A->fs_close(C.fd);
    C.fd = -1;
}

static void progress(int lo, int hi)
{
    C.i.progress = lo + (C.i.total ? (int)((uint64_t)(hi - lo) * C.i.done / C.i.total) : 0);
}

// ------------------------------------------------------------ HTTP
static int r_data(http_req *r, const void *d, size_t n)
{
    (void)r;
    if (C.rkind == R_GET) {                      // the snapshot: straight to the card
        if (C.fd < 0 || A->fs_write(C.fd, d, n) != (int64_t)n) return -1;
        sha256_update(&C.sha, d, n);
        C.have += n;
        C.i.done = C.have;
        progress(50, 950);
        return 0;
    }
    size_t lim = (C.rkind == R_SGET ? SAVE_MAX : LIST_MAX) + 1;
    if (C.n_buf + n + 1 > lim) { C.too_big = 1; return -1; }
    if (C.n_buf + n + 1 > C.cap) {
        size_t c = C.cap ? C.cap * 2 : 4096;
        while (c < C.n_buf + n + 1) c *= 2;
        if (c > lim) c = lim;
        char *b = realloc(C.buf, c);
        if (!b) return -1;
        C.buf = b;
        C.cap = c;
    }
    memcpy(C.buf + C.n_buf, d, n);
    C.n_buf += n;
    C.buf[C.n_buf] = 0;
    return 0;
}

static long r_body(http_req *r, uint64_t off, void *buf, size_t max)   // PUT: a chunk from the snapshot
{
    (void)r;
    if (off >= C.c_len) return 0;
    if (max > C.c_len - off) max = (size_t)(C.c_len - off);
    if (A->fs_seek(C.fd, (int64_t)(C.c_from + off), PIN_SEEK_SET) < 0) return -1;
    int64_t got = A->fs_read(C.fd, buf, max);
    return got > 0 ? (long)got : -1;
}

static void r_done(http_req *r, int err) { C.rdone = 1; C.rerr = err; C.rstatus = r->status; }

static void req_drop(void)
{
    if (C.rkind && !C.rdone) http_cancel(&C.r);
    free(C.buf);
    free(C.body);
    C.buf = C.body = 0;
    C.n_buf = C.cap = 0;
    C.too_big = 0;
    C.rkind = R_NONE;
    C.rdone = 0;
}

// method + path (or a full URL) on store C.store; extra: header lines.
static int req_go(int kind, const char *method, const char *path, char *json, const char *extra)
{
    req_drop();
    const char *base = pinsys_store_url(C.store);
    if (!strncmp(path, "http://", 7) || !strncmp(path, "https://", 8)) snprintf(C.url, sizeof C.url, "%s", path);
    else snprintf(C.url, sizeof C.url, "%s%s", base, path);
    snprintf(C.hdrs, sizeof C.hdrs, "%s%s", pinsys_abi_header(), extra ? extra : "");
    http_req_init(&C.r, method, C.url);
    C.r.bearer = pinsys_store_token(C.store);
    C.r.headers = C.hdrs;
    if (json) {
        C.body = json;                           // taken over (freed by req_drop)
        C.r.body = C.body;
        C.r.body_len = kind == R_SPUT ? C.raw_len : strlen(C.body);
        C.r.content_type = kind == R_SPUT ? "application/octet-stream" : "application/json";
    }
    if (kind == R_GET && C.have) { C.r.range_from = (int64_t)C.have; C.r.range_to = -1; }   // resume the .part
    if (kind == R_PUT) {                         // a chunk, streamed from the snapshot
        C.r.body_read = r_body;
        C.r.body_len = C.c_len;
        C.r.content_type = "application/octet-stream";
    }
    C.r.on_data = r_data;
    C.r.on_done = r_done;
    C.r.timeout_ms = 30000;
    C.rkind = kind;
    if (http_request(&C.r) != HTTP_OK) { C.rkind = R_NONE; return -1; }
    return 0;
}

static int parse(json_tok_t **tp, int *np)
{
    int max = 64 + (int)(C.n_buf / 4);
    json_tok_t *t = malloc((size_t)max * sizeof *t);
    if (!t) return -1;
    int n = C.buf ? json_parse(C.buf, C.n_buf, t, max) : -1;
    if (n <= 0) { free(t); return -1; }
    *tp = t;
    *np = n;
    return 0;
}

static void http_fail(const char *what)
{
    char msg[96] = "";
    json_tok_t *t;
    int n;
    if (C.rerr == HTTP_OK && !parse(&t, &n)) {
        json_get_str(C.buf, t, n, 0, "error", msg, sizeof msg);
        free(t);
    }
    if (C.rerr != HTTP_OK) set_fail(0, "%s: no answer from the store", what);
    else set_fail(C.rstatus, "%s", msg[0] ? msg : what);
}

// ------------------------------------------------------------ list
static void entry_read(const char *js, json_tok_t *t, int n, int o)
{
    if (C.tn >= MAXE) return;
    struct pin_cloud_suspend *e = &C.t[C.tn];
    memset(e, 0, sizeof *e);
    int64_t v;
    if (json_get_str(js, t, n, o, "game_id", e->game_id, sizeof e->game_id) < 0 || !id_ok(e->game_id)) return;
    e->store = C.lstore;
    if (!json_get_int(js, t, n, o, "rev", &v)) e->rev = v;
    json_get_str(js, t, n, o, "kind", e->kind, sizeof e->kind);
    if (!json_get_int(js, t, n, o, "size", &v)) e->size = (uint64_t)v;
    if (!json_get_int(js, t, n, o, "created", &v)) e->created = v;
    if (!json_get_int(js, t, n, o, "game_version", &v)) e->game_version = (int)v;
    C.t_sha[C.tn][0] = C.t_url[C.tn][0] = 0;
    json_get_str(js, t, n, o, "sha256", C.t_sha[C.tn], sizeof C.t_sha[C.tn]);
    json_get_str(js, t, n, o, "data_url", C.t_url[C.tn], sizeof C.t_url[C.tn]);
    int d = json_obj_get(js, t, n, o, "device");
    if (d >= 0 && t[d].type == JSON_OBJ) {
        json_get_str(js, t, n, d, "id", e->device_id, sizeof e->device_id);
        json_get_str(js, t, n, d, "name", e->device_name, sizeof e->device_name);
    }
    e->from_here = e->device_id[0] && !strcmp(e->device_id, C.dev_id);
    e->same_kernel = -1;
    int m = json_obj_get(js, t, n, o, "meta");
    if (m >= 0 && t[m].type == JSON_OBJ) {
        char k[72] = "";
        json_get_str(js, t, n, m, "title", e->title, sizeof e->title);
        if (json_get_str(js, t, n, m, "kernel", k, sizeof k) >= 0 && strlen(k) == 64 && C.khash_known) {
            char mine[65];
            put_hex(C.khash, 32, mine);
            e->same_kernel = !strcmp(k, mine);
        }
    }
    int c = json_obj_get(js, t, n, o, "claimed");
    if (c >= 0 && t[c].type == JSON_OBJ) {
        e->claimed = 1;
        int cd = json_obj_get(js, t, n, c, "device");
        if (cd >= 0 && t[cd].type == JSON_OBJ) json_get_str(js, t, n, cd, "name", e->claimed_by, sizeof e->claimed_by);
    }
    struct local l;
    uint8_t h[H_SIZE];
    local_load(e->game_id, &l);
    e->synced = l.rev && l.rev == e->rev && !read_header(e->game_id, h, 0) && rd64(h + H_CREATED) == l.created;
    C.tn++;
}

static int next_store(void)                       // 1 asked, 0 no more stores
{
    for (C.lstore++; C.lstore < pinsys_store_count(); C.lstore++) {
        struct pinsys_store s;
        if (pinsys_store_get(C.lstore, &s) || !s.enabled || !s.signed_in) continue;
        C.store = C.lstore;
        if (!req_go(R_LIST, "GET", "/api/v1/me/suspends", 0, 0)) return 1;
    }
    return 0;
}

static void got_list(void)
{
    json_tok_t *t;
    int n;
    if (C.rerr == HTTP_OK && C.rstatus == 200 && !parse(&t, &n)) {
        int a = json_obj_get(C.buf, t, n, 0, "suspends");
        if (a >= 0 && t[a].type == JSON_ARR)
            for (int k = 0; k < t[a].size; k++) entry_read(C.buf, t, n, json_arr_get(t, n, a, k));
        free(t);
    } else if (C.rerr != HTTP_OK || (C.rstatus != 404 && C.rstatus != 401)) {
        psa_log("cloud: list at store %d: HTTP %d / %d", C.lstore, C.rstatus, C.rerr);   // other stores still count
    }
    if (next_store()) return;
    req_drop();
    memcpy(C.e, C.t, sizeof C.e);
    memcpy(C.e_sha, C.t_sha, sizeof C.e_sha);
    memcpy(C.e_url, C.t_url, sizeof C.e_url);
    C.n = C.tn;
    C.listed = 1;
    C.i.state = PIN_CLOUD_DONE;
    C.i.step = PIN_CLOUD_STEP_NONE;
    C.i.progress = 1000;
    if (C.take[0]) {                            // KEEP_CLOUD asked for a fresh list first
        char g[72];
        snprintf(g, sizeof g, "%s", C.take);
        C.take[0] = 0;
        if (pin_shell_cloud_find(g, 0) < 0) {
            snprintf(C.gid, sizeof C.gid, "%s", g);
            C.i.op = PIN_CLOUD_OP_DOWNLOAD;
            set_fail(0, "the cloud's suspend is gone%s", "");
        } else pin_shell_cloud_download(g);
    }
}

static void yield_auto(void)
{
    if (C.i.state == PIN_CLOUD_BUSY && C.i.automatic) {
        pin_shell_cloud_cancel();               // resumes from where it got to, later
        C.auto_next = psa_now_ms() + AUTO_LOOK_MS;
    }
}

int pin_shell_cloud_refresh(void)
{
    init();
    yield_auto();
    if (C.i.state == PIN_CLOUD_BUSY) return -1;
    memset(&C.i, 0, sizeof C.i);
    C.i.state = PIN_CLOUD_BUSY;
    C.i.op = PIN_CLOUD_OP_LIST;
    C.i.step = PIN_CLOUD_STEP_LISTING;
    C.tn = 0;
    C.lstore = -1;
    C.gid[0] = 0;
    if (!next_store()) { set_fail(0, "not signed in to a store%s", ""); return -1; }
    return 0;
}

int pin_shell_cloud_count(void) { return C.listed < 0 ? -1 : C.n; }

int pin_shell_cloud_get(int i, struct pin_cloud_suspend *out)
{
    if (i < 0 || i >= C.n || C.listed < 0 || !out) return -1;
    *out = C.e[i];
    return 0;
}

int pin_shell_cloud_find(const char *game_id, struct pin_cloud_suspend *out)
{
    for (int k = 0; game_id && k < C.n; k++)
        if (!strcmp(C.e[k].game_id, game_id)) { if (out) *out = C.e[k]; return k; }
    return -1;
}

// ------------------------------------------------------------ upload
static int start_op(int op, const char *id)
{
    init();
    yield_auto();
    if (C.i.state == PIN_CLOUD_BUSY || !id_ok(id)) return -1;
    memset(&C.i, 0, sizeof C.i);
    C.i.op = op;
    snprintf(C.gid, sizeof C.gid, "%s", id);
    snprintf(C.i.game_id, sizeof C.i.game_id, "%s", id);
    C.tries = 0;
    C.store = pinsys_game_origin(id);
    if (C.store < 0) {
        set_fail(0, "%s", C.store == PINSYS_ORIGIN_SIDELOADED ? "this game isn't from a store" : "this game's store is gone");
        return -1;
    }
    if (!pinsys_store_signed_in(C.store)) { set_fail(0, "not signed in to this game's store%s", ""); return -1; }
    C.i.state = PIN_CLOUD_BUSY;
    return 0;
}

static void upload_post(void)
{
    char *b = malloc(1600), k[65], elf[65], dev[256], eng[160], title[64], prog[72], et[150], ep[100];
    if (!b) { set_fail(0, "out of memory%s", ""); return; }
    put_hex(C.hdr + H_KERNEL, 32, k);
    put_hex(C.hdr + H_ELF, 32, elf);
    device_json(dev, sizeof dev);
    hstr(C.hdr + H_TITLE, 64, title, sizeof title);
    hstr(C.hdr + H_PROG, 72, prog, sizeof prog);
    json_escape(et, sizeof et, title);
    json_escape(ep, sizeof ep, prog);
    if (prog[0] && strcmp(prog, C.gid)) snprintf(eng, sizeof eng, "{\"id\":%s}", ep);   // engine-run game
    else snprintf(eng, sizeof eng, "null");
    snprintf(b, 1600,
             "{\"size\":%llu,\"sha256\":\"%s\",\"meta\":{\"kind\":\"image\",\"created\":%lld,\"device\":%s,"
             "\"game_version\":%u,\"engine\":%s,\"abi\":%u,\"kernel\":\"%s\",\"elf_sha256\":\"%s\","
             "\"title\":%s,\"snap_version\":%u}}",
             (unsigned long long)C.fsize, C.sha_hex, (long long)rd64(C.hdr + H_CREATED), dev,
             rd32(C.hdr + H_GAMEVER), eng, rd32(C.hdr + H_ABI), k, elf, et, rd32(C.hdr + H_VERSION));
    char path[160];
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s/uploads", C.gid);
    C.i.step = PIN_CLOUD_STEP_STARTING;
    if (req_go(R_START, "POST", path, b, 0)) set_fail(0, "no network%s", "");
}

static void upload_status(void)
{
    char path[200];
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s/uploads/%s", C.gid, C.lo.upload_id);
    C.i.step = PIN_CLOUD_STEP_STARTING;
    if (req_go(R_STATUS, "GET", path, 0, 0)) set_fail(0, "no network%s", "");
}

static void upload_put(void)
{
    C.c_from = C.sent;
    C.c_len = C.fsize - C.sent < C.chunk ? C.fsize - C.sent : C.chunk;
    char path[200], extra[96];
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s/uploads/%s", C.gid, C.lo.upload_id);
    snprintf(extra, sizeof extra, "Content-Range: bytes %llu-%llu/%llu\r\n", (unsigned long long)C.c_from,
             (unsigned long long)(C.c_from + C.c_len - 1), (unsigned long long)C.fsize);
    C.i.step = PIN_CLOUD_STEP_SENDING;
    if (req_go(R_PUT, "PUT", path, 0, extra)) set_fail(0, "no network%s", "");
}

static void upload_commit(void)
{
    char path[220], extra[64];
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s/uploads/%s/commit", C.gid, C.lo.upload_id);
    if (C.replace && C.conflict_rev > 0) snprintf(extra, sizeof extra, "If-Match: \"%lld\"\r\n", (long long)C.conflict_rev);
    else if (C.replace) snprintf(extra, sizeof extra, "If-None-Match: *\r\n");
    else if (C.lo.rev > 0) snprintf(extra, sizeof extra, "If-Match: \"%lld\"\r\n", (long long)C.lo.rev);
    else snprintf(extra, sizeof extra, "If-None-Match: *\r\n");
    char *b = malloc(4);
    if (b) strcpy(b, "{}");
    C.i.step = PIN_CLOUD_STEP_COMMITTING;
    if (req_go(R_COMMIT, "POST", path, b, extra)) set_fail(0, "no network%s", "");
}

static int64_t received_of(void)
{
    json_tok_t *t;
    int n;
    int64_t v = -1;
    if (!parse(&t, &n)) { json_get_int(C.buf, t, n, 0, "received", &v); free(t); }
    return v;
}

static void retry_or_fail(void (*again)(void), const char *what)
{
    if (C.rerr != HTTP_OK && ++C.tries <= RETRIES) { again(); return; }
    http_fail(what);
}

static void got_upload(void)
{
    json_tok_t *t;
    int n;
    int64_t v;
    switch (C.rkind) {
    case R_START:
        if (C.rerr == HTTP_OK && C.rstatus == 413) {   // too big for the store or the player's limit (0 = never)
            C.lo.skip_created = rd64(C.hdr + H_CREATED);
            local_save(C.gid, &C.lo);
            http_fail("too big for the cloud");
            return;
        }
        if (C.rerr != HTTP_OK || C.rstatus != 201 || parse(&t, &n)) { retry_or_fail(upload_post, "upload refused"); return; }
        json_get_str(C.buf, t, n, 0, "upload_id", C.lo.upload_id, sizeof C.lo.upload_id);
        C.chunk = !json_get_int(C.buf, t, n, 0, "chunk_size", &v) && v > 0 ? (uint64_t)v : (4u << 20);
        C.sent = !json_get_int(C.buf, t, n, 0, "received", &v) && v > 0 ? (uint64_t)v : 0;
        free(t);
        snprintf(C.lo.up_sha, sizeof C.lo.up_sha, "%s", C.sha_hex);
        C.lo.up_size = C.fsize;
        C.lo.up_created = rd64(C.hdr + H_CREATED);
        local_save(C.gid, &C.lo);
        C.tries = 0;
        if (C.sent >= C.fsize) upload_commit(); else upload_put();
        return;
    case R_STATUS:
        if (C.rerr == HTTP_OK && (C.rstatus == 404 || C.rstatus == 410)) {   // expired: start a new one
            C.lo.upload_id[0] = 0;
            upload_post();
            return;
        }
        if (C.rerr != HTTP_OK || C.rstatus != 200 || (v = received_of()) < 0) { retry_or_fail(upload_status, "upload lost"); return; }
        if (!parse(&t, &n)) {
            int64_t cs;
            if (!json_get_int(C.buf, t, n, 0, "chunk_size", &cs) && cs > 0) C.chunk = (uint64_t)cs;
            free(t);
        }
        if (!C.chunk) C.chunk = 4u << 20;
        C.sent = (uint64_t)v;
        C.tries = 0;
        if (C.sent >= C.fsize) upload_commit(); else upload_put();
        return;
    case R_PUT:
        if (C.rerr == HTTP_OK && (C.rstatus == 200 || C.rstatus == 416) && (v = received_of()) >= 0) {
            C.sent = (uint64_t)v;
            C.tries = C.rstatus == 416 ? C.tries + 1 : 0;
            if (C.tries > RETRIES) { http_fail("upload out of step"); return; }
        } else if (C.rerr == HTTP_OK && (C.rstatus == 404 || C.rstatus == 410)) {
            C.lo.upload_id[0] = 0;
            upload_post();
            return;
        } else if (C.rerr != HTTP_OK && ++C.tries <= RETRIES) {
            upload_status();                     // where did it get to?
            return;
        } else { http_fail("upload failed"); return; }
        C.i.done = C.sent;
        progress(100, 980);
        if (C.sent >= C.fsize) upload_commit(); else upload_put();
        return;
    case R_COMMIT:
        if (C.rerr == HTTP_OK && (C.rstatus == 200 || C.rstatus == 201) && !parse(&t, &n)) {
            json_get_int(C.buf, t, n, 0, "rev", &v);
            free(t);
            C.lo.rev = v;
            C.lo.created = rd64(C.hdr + H_CREATED);
            C.lo.upload_id[0] = 0;
            C.lo.up_sha[0] = 0;
            C.lo.up_size = 0;
            C.lo.c_rev = C.lo.c_created = C.lo.c_local = 0;   // a conflict, if any, is settled
            C.lo.c_dev[0] = 0;
            local_save(C.gid, &C.lo);
            file_close();
            req_drop();
            C.i.rev = v;
            C.i.state = PIN_CLOUD_DONE;
            C.i.step = PIN_CLOUD_STEP_NONE;
            C.i.progress = 1000;
            psa_log("cloud: %s uploaded as rev %lld", C.gid, (long long)v);
            return;
        }
        if (C.rerr == HTTP_OK && C.rstatus == 412) {
            C.conflict_rev = 0;
            C.i.conflict_device[0] = 0;
            C.i.conflict_created = 0;
            if (!parse(&t, &n)) {
                int c = json_obj_get(C.buf, t, n, 0, "current");
                if (c >= 0 && t[c].type == JSON_OBJ) {
                    json_get_int(C.buf, t, n, c, "rev", &C.conflict_rev);
                    json_get_int(C.buf, t, n, c, "created", &C.i.conflict_created);
                    int d = json_obj_get(C.buf, t, n, c, "device");
                    if (d >= 0 && t[d].type == JSON_OBJ)
                        json_get_str(C.buf, t, n, d, "name", C.i.conflict_device, sizeof C.i.conflict_device);
                }
                free(t);
            }
            if (C.replace && !C.tries++) { upload_commit(); return; }   // it changed (or went) meanwhile: once more
            // user rule: never settled here; it waits for the player (pin_shell_cloud_conflicts)
            C.lo.c_rev = C.conflict_rev;
            C.lo.c_created = C.i.conflict_created;
            C.lo.c_local = rd64(C.hdr + H_CREATED);
            snprintf(C.lo.c_dev, sizeof C.lo.c_dev, "%s", C.i.conflict_device);
            local_save(C.gid, &C.lo);
            file_close();
            req_drop();
            C.i.rev = C.conflict_rev;
            C.i.state = PIN_CLOUD_CONFLICT;
            C.i.step = PIN_CLOUD_STEP_NONE;
            psa_log("cloud: %s: the cloud has rev %lld from %s", C.gid, (long long)C.conflict_rev, C.i.conflict_device);
            return;
        }
        if (C.rerr == HTTP_OK && C.rstatus == 409) { upload_status(); return; }   // incomplete: resume
        if (C.rerr == HTTP_OK && C.rstatus == 422) {                            // the bytes don't match: from scratch
            C.lo.upload_id[0] = 0;
            local_save(C.gid, &C.lo);
        }
        retry_or_fail(upload_commit, "upload not accepted");
        return;
    }
}

static void hash_slice(void)                     // HASHING: SLICE bytes of the snapshot per poll
{
    static uint8_t *b;
    if (!b && !(b = malloc(SLICE))) { set_fail(0, "out of memory%s", ""); return; }
    uint64_t want = C.fsize - C.fpos < SLICE ? C.fsize - C.fpos : SLICE;
    int64_t got = want ? A->fs_read(C.fd, b, want) : 0;
    if (got < 0 || (uint64_t)got != want) { set_fail(0, "can't read the snapshot%s", ""); file_close(); return; }
    sha256_update(&C.sha, b, (size_t)got);
    C.fpos += (uint64_t)got;
    C.i.done = C.fpos;
    progress(0, 100);
    if (C.fpos < C.fsize) return;
    uint8_t d[32];
    sha256_final(&C.sha, d);
    put_hex(d, 32, C.sha_hex);
    C.i.done = 0;
    C.i.total = C.fsize;
    if (C.lo.upload_id[0] && !strcmp(C.lo.up_sha, C.sha_hex) && C.lo.up_size == C.fsize) upload_status();
    else { C.lo.upload_id[0] = 0; upload_post(); }
}

int pin_shell_cloud_upload(const char *game_id, int replace)
{
    int again = replace && C.i.state == PIN_CLOUD_CONFLICT && !strcmp(C.gid, game_id ? game_id : "");
    int64_t crev = again ? C.conflict_rev : 0;
    if (start_op(PIN_CLOUD_OP_UPLOAD, game_id)) return -1;
    C.replace = replace;
    C.conflict_rev = crev;
    if (replace && !crev) {                     // the player's choice after a restart: the recorded conflict
        struct local l;
        local_load(C.gid, &l);
        C.conflict_rev = l.c_rev;
    }
    uint64_t size;
    if (read_header(C.gid, C.hdr, &size)) { set_fail(0, "no suspended game on the card%s", ""); return -1; }
    char p[160];
    snprintf(p, sizeof p, SNAP_DIR "/%s/" SNAP_FILE, C.gid);
    file_close();
    C.fd = A->fs_open(PIN_ROOT_CARD, p, PIN_O_READ);
    if (C.fd < 0) { set_fail(0, "can't read the snapshot%s", ""); return -1; }
    C.fsize = size;
    C.fpos = 0;
    C.chunk = 0;
    local_load(C.gid, &C.lo);
    C.i.total = size;
    // the same bytes as an unfinished upload: no need to hash them again
    if (C.lo.upload_id[0] && C.lo.up_size == size && C.lo.up_created == rd64(C.hdr + H_CREATED) && strlen(C.lo.up_sha) == 64) {
        snprintf(C.sha_hex, sizeof C.sha_hex, "%s", C.lo.up_sha);
        upload_status();
    } else {
        sha256_init(&C.sha);
        C.i.step = PIN_CLOUD_STEP_HASHING;
    }
    return C.i.state == PIN_CLOUD_BUSY ? 0 : -1;
}

// ------------------------------------------------------------ download
static void dl_get(void)
{
    char extra[8] = "";
    C.i.step = PIN_CLOUD_STEP_RECEIVING;
    if (req_go(R_GET, "GET", C.e_url[C.ei], 0, extra)) set_fail(0, "no network%s", "");
}

static void dl_part(char *p, size_t n) { local_path(p, n, C.gid, "part"); }

static void dl_restart(void)
{
    file_close();
    char p[128];
    dl_part(p, sizeof p);
    C.fd = A->fs_open(PIN_ROOT_CARD, p, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
    C.have = 0;
    sha256_init(&C.sha);
}

static void claim(void)
{
    char *b = malloc(400), dev[256], path[160];
    if (!b) { set_fail(0, "out of memory%s", ""); return; }
    device_json(dev, sizeof dev);
    snprintf(b, 400, "{\"rev\":%lld,\"device\":%s}", (long long)C.e[C.ei].rev, dev);
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s/claim", C.gid);
    C.i.step = PIN_CLOUD_STEP_CLAIMING;
    if (req_go(R_CLAIM, "POST", path, b, 0)) set_fail(0, "no network%s", "");
}

static void import(void)
{
    char part[128], dir[160], dst[176];
    dl_part(part, sizeof part);
    snprintf(dir, sizeof dir, SNAP_DIR "/%s/" CLOUD_FILE, C.gid);
    snprintf(dst, sizeof dst, "%s", dir);
    pinsys_card_mkdirs(dst);
    A->fs_remove(PIN_ROOT_CARD, dst);
    if (A->fs_rename(PIN_ROOT_CARD, part, dst) < 0) { set_fail(0, "can't move the download%s", ""); return; }
    C.i.step = PIN_CLOUD_STEP_IMPORTING;
    C.i.progress = 970;
    int r = A->app_suspend_import ? A->app_suspend_import(C.gid) : PIN_E_NOSYS;
    C.lo.dl_rev = 0;
    if (r) {
        A->fs_remove(PIN_ROOT_CARD, dst);
        local_save(C.gid, &C.lo);
        set_fail(0, "%s", r == PIN_E_NOSYS ? "suspended with another version of the console software" :
                         r == PIN_E_BUSY ? "the game is running or paused here: quit it first" :
                         r == PIN_E_NOENT ? "the game isn't installed" :
                         r == PIN_E_NOSPC ? "not enough room on the card" : "the snapshot is damaged");
        return;
    }
    uint8_t h[H_SIZE];
    C.lo.rev = C.e[C.ei].rev;
    C.lo.created = read_header(C.gid, h, 0) ? 0 : rd64(h + H_CREATED);
    C.lo.c_rev = C.lo.c_created = C.lo.c_local = 0;   // the card now holds the cloud's: settled
    C.lo.c_dev[0] = 0;
    local_save(C.gid, &C.lo);
    C.tries = 0;
    claim();
}

static void got_download(void)
{
    if (C.rkind == R_GET) {
        if (C.rerr == HTTP_OK && C.rstatus == 200 && C.r.range_from > 0) {   // the range was ignored: from the start
            dl_restart();
            if (C.fd < 0) { set_fail(0, "can't write to the card%s", ""); return; }
            dl_get();
            return;
        }
        if (C.rerr != HTTP_OK && ++C.tries <= RETRIES) { A->fs_sync(C.fd); dl_get(); return; }   // resume
        if (C.rerr != HTTP_OK || (C.rstatus != 200 && C.rstatus != 206)) { file_close(); http_fail("download failed"); return; }
        A->fs_sync(C.fd);
        file_close();
        uint8_t d[32];
        char hex[65];
        sha256_final(&C.sha, d);
        put_hex(d, 32, hex);
        if (C.have != C.e[C.ei].size || strcmp(hex, C.e_sha[C.ei])) {
            char p[128];
            dl_part(p, sizeof p);
            A->fs_remove(PIN_ROOT_CARD, p);
            C.lo.dl_rev = 0;
            local_save(C.gid, &C.lo);
            set_fail(0, "the download doesn't match (size / SHA-256)%s", "");
            return;
        }
        req_drop();
        import();
        return;
    }
    if (C.rkind == R_CLAIM) {
        if (C.rerr != HTTP_OK && ++C.tries <= RETRIES) { claim(); return; }
        if (C.rerr != HTTP_OK || C.rstatus != 200)   // imported anyway: the claim is a courtesy to the other console
            psa_log("cloud: claim of %s rev %lld: HTTP %d", C.gid, (long long)C.e[C.ei].rev, C.rstatus);
        else C.e[C.ei].claimed = 1, snprintf(C.e[C.ei].claimed_by, sizeof C.e[C.ei].claimed_by, "%s", C.dev_name);
        C.e[C.ei].synced = 1;
        req_drop();
        C.i.rev = C.e[C.ei].rev;
        C.i.state = PIN_CLOUD_DONE;
        C.i.step = PIN_CLOUD_STEP_NONE;
        C.i.progress = 1000;
        psa_log("cloud: %s rev %lld downloaded", C.gid, (long long)C.i.rev);
    }
}

static void dl_begin(void);

// SAVES: the game's saves first (suspend-design 7.3), one request at a time,
// on the rules libpinsys's blocking pinsys_sync_saves uses (pinsys_ssync_*).
static void saves_next(void)
{
    struct pinsys_ssync_op op;
    while (pinsys_ssync_next(C.ss, &op)) {
        C.i.done = (uint64_t)op.index;
        C.i.total = (uint64_t)op.count;
        C.i.progress = op.count ? 50 * op.index / op.count : 0;
        int kind = op.kind == PINSYS_SSYNC_LIST ? R_SLIST : op.kind == PINSYS_SSYNC_GET ? R_SGET :
                   op.kind == PINSYS_SSYNC_PUT ? R_SPUT : R_SDEL;
        char *body = 0;
        if (kind == R_SPUT) {
            size_t len = 0;
            body = pinsys_card_read(op.card, &len);
            if (!body) { pinsys_ssync_result(C.ss, PIN_E_IO, 0, 0); continue; }
            C.raw_len = len;
        }
        if (!req_go(kind, op.method, op.path, body, op.headers)) return;   // the answer: ps_cloud_poll
        pinsys_ssync_result(C.ss, pinsys_fail(PINSYS_E_HTTP, "no network"), 0, 0);   // (body: req_go took it over)
    }
    int r = pinsys_ssync_close(C.ss);
    C.ss = 0;
    if (r < 0) { set_fail(0, "couldn't sync the game's saves first: %s", pinsys_last_error()); return; }
    psa_log("cloud: %s: saves synced (%d changed)", C.gid, r);
    C.i.done = C.i.total = 0;
    dl_begin();
}

static void got_saves(void)
{
    int st = C.rerr != HTTP_OK ? pinsys_fail(PINSYS_E_HTTP, "no answer from the store") :
             C.too_big ? pinsys_fail(PIN_E_NOMEM, "a save file is too big") : C.rstatus;
    pinsys_ssync_result(C.ss, st, C.buf, C.n_buf);
    req_drop();
    saves_next();
}

int pin_shell_cloud_download(const char *game_id)
{
    int k = pin_shell_cloud_find(game_id, 0);
    if (k < 0) return -1;
    if (C.e[k].same_kernel == 0) {
        if (start_op(PIN_CLOUD_OP_DOWNLOAD, game_id) == 0)
            set_fail(0, "suspended with another version of the console software%s", "");
        return -1;
    }
    if (start_op(PIN_CLOUD_OP_DOWNLOAD, game_id)) return -1;
    C.ei = k;
    C.ss = pinsys_ssync_open(C.gid);
    if (!C.ss) { set_fail(0, "out of memory%s", ""); return -1; }
    C.i.step = PIN_CLOUD_STEP_SAVES;
    saves_next();
    return C.i.state == PIN_CLOUD_BUSY ? 0 : -1;
}

static void dl_begin(void)
{
    int k = C.ei;
    C.i.total = C.e[k].size;
    local_load(C.gid, &C.lo);
    char p[128];
    dl_part(p, sizeof p);
    struct pin_stat st;
    pinsys_card_mkdirs(p);
    if (C.lo.dl_rev == C.e[k].rev && A->fs_stat(PIN_ROOT_CARD, p, &st) >= 0 && st.size <= C.e[k].size) {
        // the rest of an unfinished download: hash what is there first
        file_close();
        C.fd = A->fs_open(PIN_ROOT_CARD, p, PIN_O_READ);
        C.fsize = st.size;
        C.fpos = 0;
        sha256_init(&C.sha);
        C.i.step = PIN_CLOUD_STEP_HASHING;
        if (C.fd < 0) { dl_restart(); dl_get(); }
    } else {
        C.lo.dl_rev = C.e[k].rev;
        local_save(C.gid, &C.lo);
        dl_restart();
        if (C.fd < 0) { set_fail(0, "can't write to the card%s", ""); return; }
        dl_get();
    }
}

static void dl_hash_slice(void)                  // resuming: SHA-256 of the part already here
{
    static uint8_t *b;
    if (!b && !(b = malloc(SLICE))) { set_fail(0, "out of memory%s", ""); return; }
    uint64_t want = C.fsize - C.fpos < SLICE ? C.fsize - C.fpos : SLICE;
    int64_t got = want ? A->fs_read(C.fd, b, want) : 0;
    if (got < 0 || (uint64_t)got != want) { dl_restart(); dl_get(); return; }
    sha256_update(&C.sha, b, (size_t)got);
    C.fpos += (uint64_t)got;
    if (C.fpos < C.fsize) return;
    file_close();
    char p[128];
    dl_part(p, sizeof p);
    C.fd = A->fs_open(PIN_ROOT_CARD, p, PIN_O_WRITE);
    if (C.fd < 0 || A->fs_seek(C.fd, (int64_t)C.fsize, PIN_SEEK_SET) < 0) { dl_restart(); dl_get(); return; }
    C.have = C.fsize;
    C.i.done = C.have;
    dl_get();
}

// ------------------------------------------------------------ delete
int pin_shell_cloud_delete(const char *game_id)
{
    int k = pin_shell_cloud_find(game_id, 0);
    if (k < 0) return -1;
    if (start_op(PIN_CLOUD_OP_DELETE, game_id)) return -1;
    C.ei = k;
    C.store = C.e[k].store;
    char path[160], extra[48];
    snprintf(path, sizeof path, "/api/v1/me/suspends/%s", C.gid);
    snprintf(extra, sizeof extra, "If-Match: \"%lld\"\r\n", (long long)C.e[k].rev);
    C.i.step = PIN_CLOUD_STEP_DELETING;
    if (req_go(R_DELETE, "DELETE", path, 0, extra)) { set_fail(0, "no network%s", ""); return -1; }
    return 0;
}

static void got_delete(void)
{
    if (C.rerr == HTTP_OK && (C.rstatus == 200 || C.rstatus == 204)) {
        int k = pin_shell_cloud_find(C.gid, 0);
        if (k >= 0) {
            memmove(&C.e[k], &C.e[k + 1], (size_t)(C.n - k - 1) * sizeof C.e[0]);
            memmove(C.e_sha[k], C.e_sha[k + 1], (size_t)(C.n - k - 1) * sizeof C.e_sha[0]);
            memmove(C.e_url[k], C.e_url[k + 1], (size_t)(C.n - k - 1) * sizeof C.e_url[0]);
            C.n--;
        }
        local_load(C.gid, &C.lo);
        C.lo.rev = 0;
        uint8_t h[H_SIZE];
        if (!read_header(C.gid, h, 0)) C.lo.skip_created = rd64(h + H_CREATED);   // deleted on purpose: not again
        local_save(C.gid, &C.lo);
        req_drop();
        C.i.state = PIN_CLOUD_DONE;
        C.i.step = PIN_CLOUD_STEP_NONE;
        C.i.progress = 1000;
        return;
    }
    if (C.rerr == HTTP_OK && C.rstatus == 412) {
        req_drop();
        C.i.state = PIN_CLOUD_CONFLICT;
        C.i.step = PIN_CLOUD_STEP_NONE;
        snprintf(C.i.error, sizeof C.i.error, "it changed in the cloud: refresh the list");
        return;
    }
    http_fail("delete failed");
}

// ------------------------------------------------------------ conflicts
// Walk the card's snapshots: fn(id, header, local state) for each; stops
// when fn returns nonzero.
static int each_snapshot(int (*fn)(const char *id, const uint8_t *h, struct local *l, void *u), void *u)
{
    int fd = A->fs_open(PIN_ROOT_CARD, SNAP_DIR, PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return 0;
    struct pin_dirent de;
    int r = 0;
    while (!r && A->fs_readdir(fd, &de) == 1) {
        if (de.type != PIN_FT_DIR || !id_ok(de.name)) continue;
        uint8_t h[H_SIZE];
        struct local l;
        if (read_header(de.name, h, 0)) continue;
        local_load(de.name, &l);
        r = fn(de.name, h, &l, u);
    }
    A->fs_close(fd);
    return r;
}

struct cl { struct pin_cloud_conflict *out; int max, n; };
static int conflict_of(const char *id, const uint8_t *h, struct local *l, void *u)
{
    struct cl *c = u;
    if (!l->c_rev || l->c_local != rd64(h + H_CREATED)) return 0;   // none, or a newer suspend here since
    if (c->n < c->max) {
        struct pin_cloud_conflict *o = &c->out[c->n];
        memset(o, 0, sizeof *o);
        snprintf(o->game_id, sizeof o->game_id, "%s", id);
        hstr(h + H_TITLE, 64, o->title, sizeof o->title);
        o->here_created = l->c_local;
        snprintf(o->here_name, sizeof o->here_name, "%s", C.dev_name);
        o->cloud_rev = l->c_rev;
        o->cloud_created = l->c_created;
        snprintf(o->cloud_name, sizeof o->cloud_name, "%s", l->c_dev);
    }
    c->n++;
    return 0;
}

int pin_shell_cloud_conflicts(struct pin_cloud_conflict *out, int max)
{
    init();
    struct cl c = { out, out ? max : 0, 0 };
    each_snapshot(conflict_of, &c);
    return c.n;
}

int pin_shell_cloud_resolve(const char *game_id, int keep)
{
    init();
    struct pin_cloud_conflict cf[MAXE];
    int n = pin_shell_cloud_conflicts(cf, MAXE), k = -1;
    for (int j = 0; j < n && j < MAXE; j++) if (game_id && !strcmp(cf[j].game_id, game_id)) k = j;
    if (k < 0) return -1;
    if (keep == PIN_CLOUD_KEEP_HERE) return pin_shell_cloud_upload(game_id, 1);
    if (keep != PIN_CLOUD_KEEP_CLOUD) return -1;
    struct pin_cloud_suspend e;
    if (pin_shell_cloud_find(game_id, &e) >= 0 && e.rev == cf[k].cloud_rev) return pin_shell_cloud_download(game_id);
    if (pin_shell_cloud_refresh()) return -1;  // the list first, then the download (got_list)
    snprintf(C.take, sizeof C.take, "%s", game_id);
    return 0;
}

// ------------------------------------------------------------ automatic upload
void pin_shell_cloud_auto(int on) { C.auto_off = !on; C.auto_next = 0; }

static int auto_pick(const char *id, const uint8_t *h, struct local *l, void *u)
{
    (void)u;
    int64_t created = rd64(h + H_CREATED);
    if (l->rev && l->created == created) return 0;            // the cloud has this one
    if (l->c_rev && l->c_local == created) return 0;          // waiting for the player
    if (l->skip_created == created) return 0;                 // too big for the cloud
    int st = pinsys_game_origin(id);
    if (st < 0 || !pinsys_store_signed_in(st)) return 0;      // sideloaded / signed out
    if (pin_shell_cloud_upload(id, 0)) return 0;
    C.i.automatic = 1;
    psa_log("cloud: uploading the suspend of %s (automatic)", id);
    return 1;
}

static void auto_look(void)
{
    uint64_t now = psa_now_ms();
    if (C.auto_off || now < C.auto_next) return;
    if (C.i.state == PIN_CLOUD_BUSY || C.take[0]) return;
    C.auto_next = now + AUTO_LOOK_MS;
    struct pin_cloud_info keep = C.i;           // the dashboard's last result stays readable if nothing starts
    if (!each_snapshot(auto_pick, 0)) C.i = keep;
}

// ------------------------------------------------------------ poll
void ps_cloud_poll(void)
{
    init();
    if (C.i.state != PIN_CLOUD_BUSY) { auto_look(); return; }
    if (C.i.step == PIN_CLOUD_STEP_HASHING) {
        if (C.i.op == PIN_CLOUD_OP_UPLOAD) hash_slice(); else dl_hash_slice();
        return;
    }
    if (!C.rkind || !C.rdone) return;
    if (C.rkind >= R_SLIST) got_saves();
    else if (C.too_big) { set_fail(0, "the store's answer is too big%s", ""); req_drop(); }
    else
    switch (C.i.op) {
    case PIN_CLOUD_OP_LIST:     got_list(); break;
    case PIN_CLOUD_OP_UPLOAD:   got_upload(); break;
    case PIN_CLOUD_OP_DOWNLOAD: got_download(); break;
    case PIN_CLOUD_OP_DELETE:   got_delete(); break;
    }
    if (C.i.state != PIN_CLOUD_BUSY) {
        if (C.ss) { pinsys_ssync_close(C.ss); C.ss = 0; }
        file_close();
        if (C.i.automatic && C.i.state == PIN_CLOUD_FAILED) C.auto_next = psa_now_ms() + AUTO_RETRY_MS;
    }
}

void pin_shell_cloud_info(struct pin_cloud_info *out)
{
    if (out) *out = C.i;
}

void pin_shell_cloud_cancel(void)
{
    req_drop();
    if (C.ss) { pinsys_ssync_close(C.ss); C.ss = 0; }   // what was agreed so far is kept
    if (C.i.op == PIN_CLOUD_OP_DOWNLOAD && C.fd >= 0) A->fs_sync(C.fd);
    file_close();
    memset(&C.i, 0, sizeof C.i);
}
