// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_int.h - libpinbridge internals.
#ifndef BRIDGE_INT_H
#define BRIDGE_INT_H

#include "pin_bridge.h"
#include "pin_lua.h"
#include "http.h"
#include "json.h"
#include "sha256.h"
#include <pinstant/pin_abi.h>

extern const struct pin_abi *__pin_abi;
#define BA __pin_abi

// ---- limits (docs/store-bridge.md) ----
#define BR_MAX_JOBS        8
#define BR_HTTP_BODY_MAX   (2u << 20)      // http.get body a script may hold
#define BR_HTTP_TIMEOUT_MS 20000
#define BR_HTTP_REDIRECTS  3
#define BR_TASK_FETCHES    48              // outbound requests per script call
#define BR_ITEM_BYTES_DEF  (64ull << 20)   // one item's files (manifest may lower/raise)
#define BR_ITEM_BYTES_MAX  (256ull << 20)
#define BR_PKG_FILES       64
#define BR_LIST_ITEMS      200             // items in one answer
#define BR_LIST_PAGES      10              // script pages joined into one answer
#define BR_DIR_ENTRIES     5000
#define BR_FILE_READ_MAX   (1u << 20)
#define BR_CACHE_VALUE_MAX (256u << 10)
#define BR_CACHE_ENTRIES   512
#define BR_CACHE_KV_MAX    (16u << 20)     // all cache.put values of one bridge
#define BR_CACHE_PKG_MAX   (256ull << 20)  // built packages kept (env.cache_max_bytes overrides)
#define BR_CACHE_PKG_COUNT 200
#define BR_CACHE_MANIFESTS 512
#define BR_IO_CHUNK        (16u << 10)     // file bytes handed over (or built) per step
#define BR_IDLE_MS         60000
#define BR_REQ_WALL_MS     120000          // a whole request, waits included
#define BR_POLL_RUN_MS     3               // script run time in one pin_bridge_poll() (env.poll_run_ms overrides)

// ---- growable byte buffer (C heap) ----
struct sb { char *p; size_t n, cap; int fail; };
void sb_put(struct sb *s, const void *d, size_t n);
void sb_str(struct sb *s, const char *z);
void sb_fmt(struct sb *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void sb_json(struct sb *s, const char *z);              // a JSON string literal, quotes included
void sb_free(struct sb *s);

// ---- text helpers ----
int  br_id_ok(const char *id);                 // a package id (docs/packaging.md)
int  br_item_id_ok(const char *s);             // [a-z0-9][a-z0-9-]*, at most 52 characters
int  br_name_ok(const char *s, size_t max);    // [a-z0-9-]{1,max}
int  br_host_ok(const char *h, int unsafe);    // a declared host name
int  br_relpath_ok(const char *p);             // relative, no "..", no '\\', no ':', no leading '/'
void br_slug(char *out, size_t cap, const char *in);
void br_store_id(char out[40], const char *package_id);

struct br_url { int tls; char host[128]; unsigned port; };
// Parse and check an outbound URL against the bridge's declared hosts.
// 0 = allowed; else why (a short sentence) is set.
int  br_url_check(const struct pin_bridge_info *bi, int unsafe, const char *url, struct br_url *out, const char **why);
int  br_ip_public(uint32_t ip_be);
// A transport that refuses non-public addresses at connect time.
void br_guard_init(struct http_transport *guard, const struct http_transport *base, int *unsafe_flag);

// ---- file helpers over pin_abi ----
int   br_mkdirs(uint32_t root, const char *path);
char *br_read_all(uint32_t root, const char *path, size_t max, size_t *len);    // malloc'd, NUL-terminated
int   br_write_all(uint32_t root, const char *path, const void *d, size_t n);   // via <path>.pin-tmp + rename

// ---- one item, as a script describes it ----
struct br_item {
    char id[56], title[64], format[33], version_name[32], creator[64], license[64], section[48], home[256];
    int  version;
    int64_t size;
    char *description;                // malloc'd or 0
    char tags[10][33]; int n_tags;
    char art[5][512];                 // icon, hero, logo, card, cover (declared hosts only)
};
void br_item_free(struct br_item *it);

// ---- package builder (bridge_pkg.c) ----
struct br_pkg_file {
    char   path[101];                 // inside the package
    char   src[200];                  // card path to read from
    int    spooled;                   // 1 = src is a spool file to delete afterwards
    uint64_t size;
    char   sha[65];
};
struct br_pkg {
    struct pin_bridge *b;
    const struct br_item *item;       // set by br_pkg_begin; must outlive the build
    struct br_pkg_file f[BR_PKG_FILES];
    int      n;
    uint64_t total;                   // bytes of all files so far
    // build state
    int      stage, cur, fd_in, fd_out;
    int      slow;                    // the last step opened, closed or renamed a file
    uint64_t off, tar_size, tar_done, out_size;
    sha256_ctx sha_file, sha_out;
    struct sb manifest;
    char     out_tmp[200];
    char     err[160];
    unsigned char *blk; size_t blk_n;
    int      lua_open;                // the script may still add files
};
struct br_pkg *br_pkg_new(struct pin_bridge *b);
void br_pkg_free(struct br_pkg *p);                                  // removes spool files
int  br_pkg_path_ok(const char *path);
// Start building after the script returned. 0 ok.
int  br_pkg_begin(struct br_pkg *p, const struct br_item *it, const char *out_path);
// 0 = more work, 1 = done (out_size / sha hex valid), < 0 failed (p->err).
int  br_pkg_step(struct br_pkg *p, char sha_hex[65]);
const char *br_pkg_stage_name(const struct br_pkg *p);     // what the next step does (measurement)
int  br_pkg_step_was_slow(const struct br_pkg *p);         // the last step opened, closed or renamed a file
// The manifest text for an item and its files (fixed template).
void br_manifest_build(struct sb *out, const struct pin_bridge_info *bi, const struct br_item *it,
                       const struct br_pkg_file *f, int n);

// ---- outbound fetch (bridge_api.c) ----
struct br_job;
struct br_fetch {
    http_req r;
    struct pin_bridge *b;
    char   url[2100], location[2100], ctype[64], err[160];
    int    redirects, done, failed, to_file, fd, status, restart;
    struct sb body;
    uint64_t cap, got;
    sha256_ctx sha;
};

// ---- a running request ----
enum { RT_STORE = 1, RT_CATS, RT_LIST, RT_DETAIL, RT_UPDATE, RT_VMANIFEST, RT_FILE, RT_STATIC };
enum { JS_START = 0, JS_INFO, JS_LIST, JS_DETAIL, JS_FETCH, JS_BUILD, JS_SAVE, JS_OPEN, JS_EMIT, JS_FILE, JS_DONE };
struct br_job {
    int    used, route, state;
    int    sub;                       // the step within JS_SAVE / JS_OPEN (one file job a poll)
    struct pin_bridge *b;
    pin_bridge_req *r;
    uint32_t t_start;
    pin_lua_task *task;
    int    task_run;                  // 1 = resume it on the next poll (slice used up)
    int    fetches;                   // outbound requests made by the current script call
    struct br_fetch *fx;              // the fetch the task waits for
    // parameters
    char   id[56], query[128], section[64], format[33];
    int    page, per_page, prepare, prepare_newer, from, version, want_game;
    // list state
    struct br_item *items; int n_items, cap_items;
    int    spage, spage_end, pages, total;
    struct br_item item;              // detail
    struct br_pkg *pkg;
    char   pkg_path[200], pkg_sha[65]; uint64_t pkg_size;
    // answer
    struct sb out; size_t out_off; int headers_sent;
    int    fd; uint64_t file_left;
};

struct pin_bridge {
    struct pin_bridge_env env;
    struct pin_bridge_info info;
    char   bridge_dir[160], cache_dir[160], store_url[160];
    struct pin_bridge_folder folders[PIN_BRIDGE_MAX_FOLDERS];
    char   folder_name[PIN_BRIDGE_MAX_FOLDERS][33], folder_path[PIN_BRIDGE_MAX_FOLDERS][160];
    int    n_folders;
    struct http_transport guard;
    int    unsafe;
    pin_lua *P;
    uint32_t t_last;                  // last request activity
    size_t  mem_peak;
    // info() result, kept while the state is up
    int    info_ok;
    char   name[64], description[512], home[256];
    char   sections[32][48]; int n_sections;
    int    page_size;
    struct br_job jobs[BR_MAX_JOBS];
    unsigned spool_seq;
    int64_t  cache_seq;               // the "used" counter of the package cache
    // the package cache's index, read a little per poll and kept while the bridge is open
    struct br_centry *cx; int cx_n, cx_cap, cx_state, cx_fd, cx_junk_n;
    uint64_t cx_total;
    char   (*cx_junk)[120];
    int    man_fd, man_state, man_count, man_drop_n;      // bounding <cache>/manifests, also a little per poll
    char   (*man_drop)[120];
    uint32_t poll_max_us;             // the longest pin_bridge_poll() so far
    const char *step_what, *poll_max_what;   // what the job was doing (measurement)
    uint32_t op_max_us;               // the longest single file operation of a build, and which
    const char *op_max_what;
    uint64_t op_excl_us;              // time inside the current script run that was noted by itself
};

void br_op_note(struct pin_bridge *b, const char *what, uint64_t t0);     // measurement (bridge_host.c)

// bridge_cache.c: keeping the cache folder bounded
// Every call below does at most a few file calls, so that a caller with a
// frame to draw can do one a poll. The "_step" ones return 1 when finished.
struct br_centry { char name[120]; uint64_t size; int64_t used; };
int  br_cache_index_step(struct pin_bridge *b);                       // read the next sidecar of <cache>/pkg
int  br_cache_side_write(struct pin_bridge *b, const char *side, uint64_t size, const char *sha);   // index ready first
int  br_cache_trim_step(struct pin_bridge *b, const char *keep);      // drop one package over the cap (never `keep`)
int  br_cache_manifests_step(struct pin_bridge *b, int added);        // keep <cache>/manifests bounded
void br_cache_touch(struct pin_bridge *b, const char *side);          // index ready first
void br_cache_free(struct pin_bridge *b);
void br_cache_sweep(struct pin_bridge *b);
int  br_cache_kv_room(struct pin_bridge *b, const char *writing, size_t add);

uint32_t br_now_ms(void);
void br_log(struct pin_bridge *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// bridge_api.c: the capability set given to bridge scripts
extern const struct pin_lua_module br_modules[];
extern const int br_n_modules;
struct br_fetch *br_fetch_start(struct pin_bridge *b, const char *url, int to_file, const char *spool_path,
                                uint64_t cap, const char **why);
void br_fetch_free(struct br_fetch *fx);
void br_fetch_poll(struct br_fetch *fx);            // restarts a request that was redirected
void br_push_pkg(lua_State *L, struct br_pkg *p);       // the `pkg` object given to fetch()
// bridge_json.c
int  br_open_json(lua_State *L);

#endif
