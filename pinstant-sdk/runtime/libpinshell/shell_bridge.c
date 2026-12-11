// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_bridge.c - store bridges inside the shell (docs/store-bridge.md).
//
// An installed bridge is a store whose address is "bridge://<package id>".
// This file makes such an address work: it registers the "bridge" scheme
// with libpinsys' HTTP client (http.h, http_set_scheme) and answers each
// request by running the bridge's script in the bridge host (libpinbridge).
// Everything above - browse, detail, download, install, update - is the
// ordinary store code and does not know the difference.
//
//   - Only a shell links this: any other program gets "bad URL" for bridge://.
//   - A bridge is opened on its first request and closed after a minute
//     without one (its Lua state and buffers are freed).
//   - Scripts run for about a millisecond per frame, one bridge per frame.
//   - Nothing of the request but its path reaches the script: no sign-in
//     token, no headers.
//   - A request that fails inside the bridge is answered as HTTP 502 with
//     the store API's error shape, so the store screens show it.
//   - Update checks of bridged games happen once a day per bridge (its
//     manifest's check_hours), less often while they fail.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "pinshell_int.h"
#include "http.h"
#include "json.h"
#include "pin_bridge.h"

#define A (__pin_abi)

#define SB_BRIDGES   4                  // open at once (the least recently used one is closed)
#define SB_REQS      16                 // = http.c's request slots
#ifndef SB_IDLE_MS
#define SB_IDLE_MS   60000              // close a bridge this long after its last request
#endif
#define SB_MEM       (8u << 20)         // script memory per bridge
#define SB_RUN_MS    1                  // script run time per frame
#define SB_KNOWN     PINSYS_MAX_STORES  // bridges we keep health / check times for
// Host tests only (tests/host/run_shell_bridge_tests.py): let a bridge reach
// http:// and loopback addresses. Never defined in a product build.
#ifndef PIN_SHELL_BRIDGE_TEST_UNSAFE
#define PIN_SHELL_BRIDGE_TEST_UNSAFE 0
#endif
#define FOLDERS_ROOT "pinstant/bridge-folders"
#define APPROVALS    "pinstant/system/bridges"

struct sb_bridge {
    char        id[65];
    pin_bridge *b;
    uint64_t    used_ms;
    int         running;
    char        fpath[PIN_BRIDGE_MAX_FOLDERS][160];
    char        fname[PIN_BRIDGE_MAX_FOLDERS][33];
    struct pin_bridge_folder folders[PIN_BRIDGE_MAX_FOLDERS];
    char        dir[100], cache[120], url[80];
};

struct sb_req {
    int             used;
    http_req       *r;
    struct sb_bridge *sb;
    pin_bridge_req  br;
    char           *path;
    char           *fail;               // a ready-made error body (the bridge could not be opened)
    int             fail_status, fail_sent;
};

// What we remember about a bridge while the shell runs (open or not).
struct sb_known {
    char     id[65];
    int      needs_net;                 // -1 unknown, 0 = works offline (no hosts), 1
    int      check_hours;
    int      fails;                     // consecutive failed requests (health)
    char     err[96];
    int      loaded;                    // check record read from the card
    int64_t  checked_at;                // unix seconds of the last update sweep
    int      check_fails;               // failed sweeps in a row (back-off)
    int      due, sweep_failed, sweep_used;
};

static struct sb_bridge bridges[SB_BRIDGES];
static struct sb_req reqs[SB_REQS];
static struct sb_known known[SB_KNOWN];
static int turn;
static uint32_t longest_us;

static void sb_log(void *ud, const char *line) { (void)ud; psa_log("bridge: %s", line); }

static int id_ok(const char *id, size_t n)
{
    if (!n || n > 64 || !memchr(id, '.', n)) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return 0;
    }
    return 1;
}

static struct sb_known *known_get(const char *id)
{
    struct sb_known *free_k = 0;
    for (int i = 0; i < SB_KNOWN; i++) {
        if (!strcmp(known[i].id, id)) return &known[i];
        if (!known[i].id[0] && !free_k) free_k = &known[i];
    }
    if (!free_k) {                       // more bridges than stores can be listed: reuse the first
        free_k = &known[0];
    }
    memset(free_k, 0, sizeof *free_k);
    snprintf(free_k->id, sizeof free_k->id, "%s", id);
    free_k->needs_net = -1;
    free_k->check_hours = 24;
    return free_k;
}

// The manifest facts the shell needs without opening the bridge.
static void known_manifest(struct sb_known *k)
{
    if (k->needs_net >= 0) return;
    char p[160];
    size_t len = 0;
    snprintf(p, sizeof p, PINSYS_GAMES "/%s/manifest.json", k->id);
    char *js = pinsys_read_file(PIN_ROOT_CARD, p, &len);
    k->needs_net = 1;
    if (!js) return;
    struct pin_bridge_info *info = malloc(sizeof *info);
    char err[160];
    if (info && !pin_bridge_manifest_parse(js, len, info, PIN_SHELL_BRIDGE_TEST_UNSAFE, err, sizeof err)) {
        k->needs_net = info->n_hosts > 0;
        k->check_hours = info->check_hours > 0 ? info->check_hours : 24;
    }
    free(info);
    free(js);
}

// ------------------------------------------------------------ folders
// A bridge that reads files names its folders in the manifest. Each name is
// a folder on the card: by default pinstant/bridge-folders/<bridge id>/<name>
// (made here, so there is somewhere to put the files); the file
// pinstant/system/bridges/<bridge id>.json = {"folders": {"<name>": "<path>"}}
// points a name somewhere else on the card.
static void folders_setup(struct sb_bridge *sb, const struct pin_bridge_info *info, struct pin_bridge_env *env)
{
    char p[200];
    size_t len = 0;
    snprintf(p, sizeof p, APPROVALS "/%s.json", sb->id);
    char *js = pinsys_read_file(PIN_ROOT_CARD, p, &len);
    json_tok_t t[64];
    int n = js ? json_parse(js, len, t, 64) : -1;
    int fo = n > 0 && t[0].type == JSON_OBJ ? json_obj_get(js, t, n, 0, "folders") : -1;
    for (int i = 0; i < info->n_folders; i++) {
        snprintf(sb->fname[i], sizeof sb->fname[i], "%s", info->folders[i]);
        sb->fpath[i][0] = 0;
        if (fo >= 0 && t[fo].type == JSON_OBJ) {
            char v[160] = "";
            if (json_get_str(js, t, n, fo, info->folders[i], v, sizeof v) >= 0 && v[0] && pinsys_path_ok(v))
                snprintf(sb->fpath[i], sizeof sb->fpath[i], "%s", v);
        }
        if (!sb->fpath[i][0]) {
            snprintf(sb->fpath[i], sizeof sb->fpath[i], FOLDERS_ROOT "/%s/%s", sb->id, info->folders[i]);
            snprintf(p, sizeof p, "%s/x", sb->fpath[i]);
            pinsys_card_mkdirs(p);
        }
        sb->folders[i].name = sb->fname[i];
        sb->folders[i].path = sb->fpath[i];
    }
    free(js);
    env->folders = sb->folders;
    env->n_folders = info->n_folders;
}

void ps_bridge_folder(const char *id, const char *name, char *out, size_t cap)
{
    snprintf(out, cap, FOLDERS_ROOT "/%s/%s", id, name);
}

// ------------------------------------------------------------ open / close
static void sb_close(struct sb_bridge *sb)
{
    if (!sb->b) return;
    for (int i = 0; i < SB_REQS; i++)        // none should be left; never leave one pointing at a closed bridge
        if (reqs[i].used && reqs[i].sb == sb) reqs[i].sb = 0;
    uint32_t us = pin_bridge_poll_max_us(sb->b, 0);
    if (us > longest_us) longest_us = us;
    const char *op = "";
    uint32_t op_us = pin_bridge_op_max_us(sb->b, &op);
    psa_log("bridge: closed %s (longest poll %u us in \"%s\"; longest build step %u us in \"%s\")", sb->id, (unsigned)us,
            pin_bridge_poll_max_what(sb->b), (unsigned)op_us, op);
    pin_bridge_close(sb->b);
    memset(sb, 0, sizeof *sb);
}

static struct sb_bridge *sb_open(const char *id, char *err, size_t errcap)
{
    struct sb_bridge *sb = 0, *lru = 0;
    for (int i = 0; i < SB_BRIDGES; i++) {
        if (bridges[i].b && !strcmp(bridges[i].id, id)) return &bridges[i];
        if (!bridges[i].b) { if (!sb) sb = &bridges[i]; }
        else if (!bridges[i].running && (!lru || bridges[i].used_ms < lru->used_ms)) lru = &bridges[i];
    }
    if (!sb) {
        if (!lru) { snprintf(err, errcap, "Too many bridges are busy. Try again in a moment."); return 0; }
        sb_close(lru);
        sb = lru;
    }
    memset(sb, 0, sizeof *sb);
    snprintf(sb->id, sizeof sb->id, "%s", id);
    snprintf(sb->dir, sizeof sb->dir, PINSYS_GAMES "/%s", id);
    snprintf(sb->cache, sizeof sb->cache, PINSYS_CACHE "/bridge/%s", id);
    snprintf(sb->url, sizeof sb->url, "bridge://%s", id);
    // the manifest first: its folder names decide what the host may read
    char p[160];
    size_t len = 0;
    snprintf(p, sizeof p, "%s/manifest.json", sb->dir);
    char *js = pinsys_read_file(PIN_ROOT_CARD, p, &len);
    struct pin_bridge_info *info = js ? malloc(sizeof *info) : 0;
    if (!js || !info) { free(js); free(info); snprintf(err, errcap, "This bridge is not installed any more."); sb->id[0] = 0; return 0; }
    if (pin_bridge_manifest_parse(js, len, info, PIN_SHELL_BRIDGE_TEST_UNSAFE, err, errcap)) { free(js); free(info); sb->id[0] = 0; return 0; }
    free(js);
    struct pin_bridge_env env;
    memset(&env, 0, sizeof env);
    env.transport = http_get_transport();
    env.root = PIN_ROOT_CARD;
    env.bridge_dir = sb->dir;
    env.cache_dir = sb->cache;
    env.installed_dir = PINSYS_GAMES;
    env.store_url = sb->url;
    env.mem_bytes = SB_MEM;
    env.poll_run_ms = SB_RUN_MS;
    env.log = sb_log;
    env.unsafe_allow_private = PIN_SHELL_BRIDGE_TEST_UNSAFE;
    folders_setup(sb, info, &env);
    free(info);
    snprintf(p, sizeof p, "%s/x", sb->cache);
    pinsys_card_mkdirs(p);
    sb->b = pin_bridge_open(&env, err, errcap);
    if (!sb->b) { sb->id[0] = 0; return 0; }
    sb->used_ms = psa_now_ms();
    psa_log("bridge: opened %s", sb->id);
    return sb;
}

// ------------------------------------------------------------ one request
static struct sb_req *req_of(http_req *r)
{
    for (int i = 0; i < SB_REQS; i++) if (reqs[i].used && reqs[i].r == r) return &reqs[i];
    return 0;
}

static void req_release(struct sb_req *q)
{
    free(q->path);
    free(q->fail);
    memset(q, 0, sizeof *q);
}

static void health(const char *id, http_req *r, int err)
{
    struct sb_known *k = known_get(id);
    int bad = err != HTTP_OK || r->status >= 500;
    if (bad) {
        k->fails++;
        k->sweep_failed = 1;
    } else if (r->status == 200 || r->status == 206) {
        k->fails = 0;
        k->err[0] = 0;
    }
}

static int a_headers(pin_bridge_req *br)
{
    struct sb_req *q = br->user;
    http_req *r = q->r;
    r->status = br->status;
    r->content_length = br->content_length;
    r->total_size = br->total_size;
    r->range_start = br->range_start;
    snprintf(r->etag, sizeof r->etag, "%s", br->etag);
    snprintf(r->content_type_out, sizeof r->content_type_out, "%s", br->content_type_out);
    return r->on_headers ? r->on_headers(r) : 0;
}

static int a_data(pin_bridge_req *br, const void *data, size_t len)
{
    struct sb_req *q = br->user;
    http_req *r = q->r;
    r->received += len;
    return r->on_data ? r->on_data(r, data, len) : 0;
}

static size_t a_space(pin_bridge_req *br)
{
    struct sb_req *q = br->user;
    return q->r->rx_space ? q->r->rx_space(q->r) : (size_t)-1;
}

static void a_done(pin_bridge_req *br, int err)
{
    struct sb_req *q = br->user;
    http_req *r = q->r;
    struct sb_bridge *sb = q->sb;
    char id[65];
    snprintf(id, sizeof id, "%s", sb ? sb->id : "");
    if (sb) { sb->running--; sb->used_ms = psa_now_ms(); }
    req_release(q);
    if (id[0]) health(id, r, err);
    http_scheme_finish(r, err);              // PIN_BRIDGE_E_* are the HTTP_ERR_* numbers; may free r
}

// The body of an answer made here (not by the bridge): the store API's error shape.
static char *error_body(const char *code, const char *message)
{
    char esc[400];
    size_t cap = strlen(message) * 2 + 120;
    char *b = malloc(cap);
    if (!b) return 0;
    json_escape(esc, sizeof esc, message);
    snprintf(b, cap, "{\"error\":%s,\"code\":\"%s\"}", esc, code);
    return b;
}

static int s_start(void *ctx, http_req *r, const char *rest)
{
    (void)ctx;
    const char *sl = strchr(rest, '/'), *qm = strchr(rest, '?');
    if (qm && (!sl || qm < sl)) sl = qm;
    size_t idl = sl ? (size_t)(sl - rest) : strlen(rest);
    if (!id_ok(rest, idl)) return HTTP_ERR_URL;
    struct sb_req *q = 0;
    for (int i = 0; i < SB_REQS && !q; i++) if (!reqs[i].used) q = &reqs[i];
    if (!q) return HTTP_ERR_MEM;
    memset(q, 0, sizeof *q);
    char id[65], err[200] = "";
    snprintf(id, sizeof id, "%.*s", (int)idl, rest);
    const char *path = sl && *sl == '/' ? sl : "/";
    q->path = strdup(path);
    if (!q->path) return HTTP_ERR_MEM;
    q->r = r;
    q->used = 1;
    r->status = 0; r->content_length = -1; r->total_size = -1; r->range_start = 0; r->received = 0;
    r->etag[0] = 0; r->content_type_out[0] = 0;
    struct sb_bridge *sb = sb_open(id, err, sizeof err);
    if (!sb) {                               // answered from the next poll, like any response
        struct sb_known *k = known_get(id);
        snprintf(k->err, sizeof k->err, "%s", err);
        q->fail = error_body("bridge_error", err[0] ? err : "The bridge could not be opened.");
        q->fail_status = 502;
        if (!q->fail) { req_release(q); return HTTP_ERR_MEM; }
        return HTTP_OK;
    }
    q->sb = sb;
    pin_bridge_req_init(&q->br, r->method ? r->method : "GET", q->path);
    q->br.range_from = r->range_from;
    q->br.range_to = r->range_to;
    q->br.on_headers = a_headers;
    q->br.on_data = a_data;
    q->br.rx_space = a_space;
    q->br.on_done = a_done;
    q->br.user = q;
    int e = pin_bridge_request(sb->b, &q->br);
    if (e != PIN_BRIDGE_OK) { req_release(q); return e == PIN_BRIDGE_E_BUSY ? HTTP_ERR_BUSY : HTTP_ERR_MEM; }
    sb->running++;
    sb->used_ms = psa_now_ms();
    return HTTP_OK;
}

static void s_cancel(void *ctx, http_req *r)
{
    (void)ctx;
    struct sb_req *q = req_of(r);
    if (!q) return;
    if (q->sb) {
        pin_bridge_cancel(q->sb->b, &q->br);     // no on_done
        q->sb->running--;
        q->sb->used_ms = psa_now_ms();
    }
    req_release(q);
}

static void s_poll(void *ctx)
{
    (void)ctx;
    // answers made here
    for (int i = 0; i < SB_REQS; i++) {
        struct sb_req *q = &reqs[i];
        if (!q->used || !q->fail) continue;
        http_req *r = q->r;
        size_t n = strlen(q->fail);
        r->status = q->fail_status;
        r->content_length = r->total_size = (int64_t)n;
        snprintf(r->content_type_out, sizeof r->content_type_out, "application/json");
        int e = HTTP_OK;
        if (!q->fail_sent && r->on_headers && r->on_headers(r) < 0) e = HTTP_ERR_ABORTED;
        q->fail_sent = 1;
        if (!e && r->rx_space && r->rx_space(r) < n) continue;      // the consumer is full: next frame
        if (!e && r->on_data && r->on_data(r, q->fail, n) < 0) e = HTTP_ERR_ABORTED;
        if (!e) r->received = n;
        req_release(q);
        http_scheme_finish(r, e);
    }
    // one bridge with work per frame, in turn: scripts never add up to more than SB_RUN_MS
    uint64_t now = psa_now_ms();
    int ran = 0;
    for (int k = 0; k < SB_BRIDGES; k++) {
        struct sb_bridge *sb = &bridges[(turn + 1 + k) % SB_BRIDGES];
        if (!sb->b) continue;
        if (sb->running > 0) {
            if (ran) continue;
            ran = 1;
            turn = (int)(sb - bridges);
            pin_bridge_poll(sb->b);
        } else if (now - sb->used_ms >= SB_IDLE_MS) sb_close(sb);
    }
}

static const struct http_scheme scheme = { "bridge", 0, s_start, s_cancel, s_poll };

void ps_bridge_init(void) { http_set_scheme(&scheme); }

// Close everything now (before a game starts: its memory is wanted back).
void ps_bridge_close_all(void)
{
    for (int i = 0; i < SB_REQS; i++) {
        if (!reqs[i].used) continue;
        http_req *r = reqs[i].r;
        http_cancel(r);                          // -> s_cancel
    }
    for (int i = 0; i < SB_BRIDGES; i++) sb_close(&bridges[i]);
}

// A bridge package was removed or replaced: nothing of it stays open.
void ps_bridge_forget(const char *id)
{
    for (int i = 0; i < SB_BRIDGES; i++) {
        if (!bridges[i].b || strcmp(bridges[i].id, id)) continue;
        for (int k = 0; k < SB_REQS; k++)
            if (reqs[k].used && reqs[k].sb == &bridges[i]) http_cancel(reqs[k].r);
        sb_close(&bridges[i]);
    }
    for (int i = 0; i < SB_KNOWN; i++) if (!strcmp(known[i].id, id)) memset(&known[i], 0, sizeof known[i]);
}

int ps_bridge_open_count(void)
{
    int n = 0;
    for (int i = 0; i < SB_BRIDGES; i++) n += bridges[i].b != 0;
    return n;
}

uint32_t ps_bridge_longest_poll_us(void)
{
    uint32_t m = longest_us;
    for (int i = 0; i < SB_BRIDGES; i++)
        if (bridges[i].b) { uint32_t us = pin_bridge_poll_max_us(bridges[i].b, 0); if (us > m) m = us; }
    return m;
}

// ------------------------------------------------------------ what the store code asks
// Store s is a bridge that needs no network (it has no hosts): it works offline.
int ps_bridge_local(int s)
{
    const char *id = pinsys_bridge_url_id(pinsys_store_url(s));
    if (!id) return 0;
    struct sb_known *k = known_get(id);
    known_manifest(k);
    return k->needs_net == 0;
}

// Requests to this bridge keep failing: how many in a row, and why (0 = healthy).
int ps_bridge_failing(int s, char *why, size_t cap)
{
    const char *id = pinsys_bridge_url_id(pinsys_store_url(s));
    if (why && cap) why[0] = 0;
    if (!id) return 0;
    struct sb_known *k = known_get(id);
    if (why && cap) snprintf(why, cap, "%s", k->err);
    return k->fails;
}

// ------------------------------------------------------------ update checks, once a day per bridge
// The automatic update sweep (shell_auto.c) walks the installed apps again
// and again. For a game that came from a bridge every check runs the
// bridge's script and usually reaches a third party, so a bridge is asked at
// most once per check_hours (24 by default), and after a failed sweep the
// wait doubles (up to 8 times). The time of the last sweep is kept on the
// card (pinstant/system/bridges/<id>.check.json).
static void check_path(char *p, size_t cap, const char *id) { snprintf(p, cap, APPROVALS "/%s.check.json", id); }

static void check_load(struct sb_known *k)
{
    if (k->loaded) return;
    k->loaded = 1;
    char p[200];
    size_t len = 0;
    check_path(p, sizeof p, k->id);
    char *js = pinsys_read_file(PIN_ROOT_CARD, p, &len);
    if (!js) return;
    json_tok_t t[16];
    int n = json_parse(js, len, t, 16);
    int64_t v = 0;
    if (n > 0 && t[0].type == JSON_OBJ) {
        if (!json_get_int(js, t, n, 0, "at", &v)) k->checked_at = v;
        if (!json_get_int(js, t, n, 0, "fails", &v) && v >= 0 && v < 100) k->check_fails = (int)v;
    }
    free(js);
}

static int64_t check_wait_s(const struct sb_known *k)
{
    int shift = k->check_fails > 3 ? 3 : k->check_fails;
    return ((int64_t)k->check_hours * 3600) << shift;
}

// A new pass over the installed apps starts: which bridges are due?
void ps_bridge_sweep_begin(void)
{
    int64_t now = psa_utc_s();
    for (int s = 1; s < pinsys_store_count(); s++) {
        const char *id = pinsys_bridge_url_id(pinsys_store_url(s));
        if (!id) continue;
        struct sb_known *k = known_get(id);
        known_manifest(k);
        check_load(k);
        k->sweep_failed = k->sweep_used = 0;
        // no clock yet: once per run of the shell (checked_at stays 0 until a sweep ends)
        // checked_at: 0 = never, -1 = in this run without a clock (not again until restart)
        k->due = !k->checked_at || (now > 0 && k->checked_at > 0 && (now < k->checked_at || now - k->checked_at >= check_wait_s(k)));
    }
}

// May the sweep check a game from this store now?
int ps_bridge_sweep_allows(int s)
{
    const char *id = pinsys_bridge_url_id(pinsys_store_url(s));
    if (!id) return 1;
    struct sb_known *k = known_get(id);
    if (!k->due) return 0;
    k->sweep_used = 1;
    return 1;
}

// The pass is over: remember when, and whether it worked.
void ps_bridge_sweep_end(void)
{
    int64_t now = psa_utc_s();
    for (int i = 0; i < SB_KNOWN; i++) {
        struct sb_known *k = &known[i];
        if (!k->id[0] || !k->due) continue;
        k->due = 0;
        if (!k->sweep_used) continue;             // nothing installed from it
        k->check_fails = k->sweep_failed ? k->check_fails + 1 : 0;
        k->checked_at = now > 0 ? now : -1;       // -1: checked in this run, the clock was not set
        if (now <= 0) continue;
        char p[200], js[96];
        check_path(p, sizeof p, k->id);
        snprintf(js, sizeof js, "{\"at\":%lld,\"fails\":%d}\n", (long long)now, k->check_fails);
        pinsys_card_write(p, js, strlen(js));
        psa_log("bridge: %s update check done (%s), next in %lld h", k->id, k->sweep_failed ? "failed" : "ok",
                (long long)(check_wait_s(k) / 3600));
    }
}

// ------------------------------------------------------------ packages <-> store entries
// The list of stores follows the installed bridge packages, however they got
// there or went away (the installer, the inbox, the storage screen's
// uninstall, a card edited on a PC): a bridge package without an entry gets
// one, an entry without its package is removed with its cache.
void ps_bridge_sync(void)
{
    static uint32_t seen_apps, seen_card;
    if (ps_in_job || !ps_card_ready()) return;
    uint32_t ag = pin_shell_apps_generation(), cg = pin_shell_card_generation();
    if (ag == seen_apps && cg == seen_card) return;
    seen_apps = ag; seen_card = cg;
    int na = pin_shell_app_count();
    for (int i = 0; i < na; i++) {
        struct pin_app_info a;
        if (pin_shell_app_get(i, &a) || strcmp(a.type, "bridge") || !id_ok(a.id, strlen(a.id))) continue;
        char p[160], err[160];
        size_t len = 0;
        snprintf(p, sizeof p, PINSYS_GAMES "/%s/manifest.json", a.id);
        char *js = pinsys_read_file(PIN_ROOT_CARD, p, &len);
        struct pin_bridge_info *info = js ? malloc(sizeof *info) : 0;
        // only what this console runs: a valid manifest that delivers data and nothing else
        int ok = info && !pin_bridge_manifest_parse(js, len, info, PIN_SHELL_BRIDGE_TEST_UNSAFE, err, sizeof err) && info->delivers_data && !info->delivers_native &&
                 !strcmp(info->id, a.id);
        if (ok && pinsys_bridge_ensure(a.id, info->title) == 1) psa_log("bridge: %s is now in the list of stores", a.id);
        else if (js && !ok) psa_log("bridge: %s is not listed (%s)", a.id, info ? err : "no memory");
        free(info);
        free(js);
    }
    for (int s = pinsys_store_count() - 1; s > 0; s--) {     // entries whose package went away
        const char *sid = pinsys_bridge_url_id(pinsys_store_url(s));
        char id[65];
        if (!sid) continue;
        snprintf(id, sizeof id, "%s", sid);
        char p[160];
        struct pin_stat st;
        snprintf(p, sizeof p, PINSYS_GAMES "/%s/manifest.json", id);
        if (A->fs_stat(PIN_ROOT_CARD, p, &st) != PIN_E_NOENT) continue;
        ps_bridge_forget(id);
        pinsys_bridge_removed(id);
        snprintf(p, sizeof p, APPROVALS "/%s.check.json", id);
        A->fs_remove(PIN_ROOT_CARD, p);
        psa_log("bridge: %s was removed: its store entry and cache are gone", id);
    }
}
