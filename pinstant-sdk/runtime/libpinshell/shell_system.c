// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_system.c - libpinshell: pin_shell.h 0.7 (PLATFORM_PLAN.md 3a):
// dashboard versions and remote tools, on kernel ABI 1.0-rc5.
//
// Versions: the system drive (PIN_ROOT_SYSTEM) holds every installed
// version of a shell in shells/<id>/<version>/ (version = the manifest's
// integer "version") and the boot choice in shell.json:
//   {"shell": "<id>", "version": "latest" | <n>, "pinned": bool}
// "latest" starts the newest installed version that verifies; a number
// starts that one (the boot flow falls back to the newest if it fails).
// Pinning writes a number, "Always use the latest" writes "latest"; both
// take effect at the next start (pin_shell_restart_shell: sys_exit, and the
// boot flow starts the active version again). Versions only offered by the
// store are not listed yet (no store API for shell versions): in_store = 0,
// pinning one that is not installed is refused, progress stays -1.
// Without a system drive (a shell run from the card) only the running
// version is listed and nothing can be changed.
//
// Remote tools: thin wrappers over the rc5 remote_* calls (permission
// "system"); without them remote tools read as off and can't be switched.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_shell.h>
#include "json.h"
#include "pinshell_int.h"

#define SHELL_JSON "shell.json"
#define MAX_VERS   16

struct ver {
    long n;                             // folder name / manifest "version"
    char name[32];                      // manifest "version_name" ("" = none)
    char title[64];                     // manifest "title"
    uint64_t size;
};

static struct {
    int      inited, sys;               // sys: the system drive is reachable
    uint64_t t;                         // last scan (ms)
    uint32_t gen, sig;
    char     id[80];
    long     running;                   // this program's manifest version, -1 unknown
    char     running_name[32];
    int      latest;                    // shell.json says "latest"
    long     want;                      // pinned / chosen version, -1 none
    int      pinned;
    int      n;
    struct ver v[MAX_VERS];             // newest first
} vs;

static void read_manifest(int root, const char *path, long *ver, char *name, size_t cap, char *title, size_t tcap)
{
    size_t len;
    char *js = psa_read(root, path, &len);
    if (ver) *ver = -1;
    if (name && cap) name[0] = 0;
    if (title && tcap) title[0] = 0;
    if (!js) return;
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int n = t ? json_parse(js, len, t, max) : -1;
    if (n > 0 && t[0].type == JSON_OBJ) {
        int64_t v;
        if (ver && json_get_int(js, t, n, 0, "version", &v) == 0) *ver = (long)v;
        if (name && json_get_str(js, t, n, 0, "version_name", name, cap) < 0) name[0] = 0;
        if (title && json_get_str(js, t, n, 0, "title", title, tcap) < 0) title[0] = 0;
    }
    free(t);
    free(js);
}

static void list_cb(const char *name, int is_dir, uint64_t size, void *ctx)
{
    (void)size; (void)ctx;
    if (!is_dir || vs.n >= MAX_VERS || !name[0]) return;
    char *e;
    long n = strtol(name, &e, 10);
    if (*e || n < 0) return;
    vs.v[vs.n].n = n;
    vs.v[vs.n].name[0] = 0;
    vs.v[vs.n].size = 0;
    vs.n++;
}

// Size of an installed version: its folder's files summed (subfolders
// included, 8 levels). A version folder doesn't change once installed, so
// each one is summed once and kept until it disappears from the list.
struct du { char path[256]; int depth; uint64_t sum; };
static void du_cb(const char *name, int is_dir, uint64_t size, void *ctx)
{
    struct du *d = ctx;
    if (!is_dir) { d->sum += size; return; }
    size_t L = strlen(d->path);
    if (d->depth >= 8 || L + 1 + strlen(name) >= sizeof d->path) return;
    d->path[L] = '/';
    strcpy(d->path + L + 1, name);
    d->depth++;
    psa_list(PSA_ROOT_SYSTEM, d->path, du_cb, d);
    d->depth--;
    d->path[L] = 0;
}

static struct { long n; uint64_t size; } szc[MAX_VERS];   // sizes already summed
static int nszc;

static uint64_t version_size(long n)
{
    for (int i = 0; i < nszc; i++) if (szc[i].n == n) return szc[i].size;
    struct du d;
    snprintf(d.path, sizeof d.path, "shells/%s/%ld", vs.id, n);
    d.depth = 0;
    d.sum = 0;
    if (psa_list(PSA_ROOT_SYSTEM, d.path, du_cb, &d) < 0) return 0;
    if (nszc < MAX_VERS) { szc[nszc].n = n; szc[nszc].size = d.sum; nszc++; }
    return d.sum;
}

// Forget the sizes of versions no longer installed (a reinstall of the same
// number is summed again).
static void size_cache_prune(void)
{
    int k = 0;
    for (int i = 0; i < nszc; i++) {
        int live = 0;
        for (int j = 0; j < vs.n && !live; j++) live = vs.v[j].n == szc[i].n;
        if (live) szc[k++] = szc[i];
    }
    nszc = k;
}

static int cmp_ver(const void *a, const void *b)
{
    long x = ((const struct ver *)a)->n, y = ((const struct ver *)b)->n;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void read_shell_json(void)
{
    vs.latest = 1;
    vs.want = -1;
    vs.pinned = 0;
    size_t len;
    char *js = psa_read(PSA_ROOT_SYSTEM, SHELL_JSON, &len);
    if (!js) return;
    json_tok_t t[32];
    int n = json_parse(js, len, t, 32);
    if (n > 0 && t[0].type == JSON_OBJ) {
        int vt = json_obj_get(js, t, n, 0, "version");
        int64_t vi;
        char s[32] = "";
        if (vt >= 0 && t[vt].type == JSON_NUM && !json_int(js, &t[vt], &vi)) { vs.want = (long)vi; vs.latest = 0; }
        else if (json_get_str(js, t, n, 0, "version", s, sizeof s) >= 0 && strcmp(s, "latest")) {
            char *e;
            long w = strtol(s, &e, 10);
            if (!*e && s[0]) { vs.want = w; vs.latest = 0; }
        }
        int pt = json_obj_get(js, t, n, 0, "pinned");
        if (pt >= 0) json_bool(js, &t[pt], &vs.pinned);
    }
    free(js);
}

static uint32_t sig_now(void)
{
    uint32_t h = 2166136261u;
#define MIX(x) do { h ^= (uint32_t)(x); h *= 16777619u; } while (0)
    MIX(vs.sys); MIX(vs.latest); MIX(vs.want); MIX(vs.pinned); MIX(vs.n);
    for (int i = 0; i < vs.n; i++) { MIX(vs.v[i].n); MIX(vs.v[i].size); }
#undef MIX
    return h;
}

static void scan(void)
{
    if (!vs.inited) {
        vs.inited = 1;
        vs.gen = 1;
        snprintf(vs.id, sizeof vs.id, "%s", psa_self_id());
        read_manifest(PSA_ROOT_GAME, "manifest.json", &vs.running, vs.running_name, sizeof vs.running_name, 0, 0);
    }
    vs.t = psa_now_ms();
    vs.n = 0;
    char dir[128];
    snprintf(dir, sizeof dir, "shells/%s", vs.id);
    vs.sys = psa_list(PSA_ROOT_SYSTEM, dir, list_cb, 0) >= 0;
    if (vs.sys) {
        qsort(vs.v, (size_t)vs.n, sizeof vs.v[0], cmp_ver);
        size_cache_prune();
        for (int i = 0; i < vs.n; i++) {
            vs.v[i].size = version_size(vs.v[i].n);
            char p[200];
            snprintf(p, sizeof p, "shells/%s/%ld/manifest.json", vs.id, vs.v[i].n);
            read_manifest(PSA_ROOT_SYSTEM, p, 0, vs.v[i].name, sizeof vs.v[i].name, vs.v[i].title, sizeof vs.v[i].title);
        }
        read_shell_json();
    } else {
        vs.latest = 1; vs.want = -1; vs.pinned = 0;
    }
    uint32_t s = sig_now();
    if (s != vs.sig) { vs.sig = s; vs.gen++; }
}

static void ensure(int force)
{
    ps_init();
    if (force || !vs.inited || psa_now_ms() - vs.t >= 2000) scan();
}

void ps_system_init(void) { vs.t = 0; }

// The version the next start launches (index into vs.v, -1 none).
static int active_index(void)
{
    if (!vs.n) return -1;
    if (!vs.latest)
        for (int i = 0; i < vs.n; i++) if (vs.v[i].n == vs.want) return i;
    return 0;
}

uint32_t pin_shell_versions_generation(void) { ensure(0); return vs.gen; }

int pin_shell_versions_state(void)
{
    ensure(0);
    return PIN_STORE_READY;             // the installed list is all there is (no store check yet)
}

int pin_shell_version_count(void)
{
    ensure(0);
    return vs.sys ? vs.n : 1;
}

int pin_shell_version_get(int i, struct pin_shell_version *o)
{
    ensure(0);
    if (!o) return -1;
    memset(o, 0, sizeof *o);
    if (!vs.sys) {                      // only the running one
        if (i != 0) return -1;
        snprintf(o->version, sizeof o->version, "%ld", vs.running);
        o->number = vs.running;
        snprintf(o->name, sizeof o->name, "%s", vs.running_name);
        o->installed = o->running = o->active = 1;
        return 0;
    }
    if (i < 0 || i >= vs.n) return -1;
    const struct ver *v = &vs.v[i];
    // 0.7.1: version is the folder number (unique: version_name, e.g. a build
    // date, can repeat, so every entry looked the same and pinning by it
    // picked the newest); the name and title are for the list.
    snprintf(o->version, sizeof o->version, "%ld", v->n);
    o->number = v->n;
    snprintf(o->name, sizeof o->name, "%s", v->name);
    snprintf(o->title, sizeof o->title, "%s", v->title);
    o->installed = 1;
    o->running = v->n == vs.running;
    o->active = i == active_index();
    o->pinned = !vs.latest && v->n == vs.want;
    o->size_bytes = v->size;
    return 0;
}

int pin_shell_version_follow_latest(void) { ensure(0); return vs.latest; }

static int write_choice(long version)    // -1 = "latest"
{
    char js[256], v[24];
    if (version < 0) snprintf(v, sizeof v, "\"latest\"");
    else snprintf(v, sizeof v, "%ld", version);
    for (const char *c = vs.id; *c; c++) if (*c == '"' || *c == '\\' || (unsigned char)*c < 32) return -1;
    int n = snprintf(js, sizeof js, "{\"shell\": \"%s\", \"version\": %s, \"pinned\": %s}\n", vs.id, v, version < 0 ? "false" : "true");
    if (n <= 0 || n >= (int)sizeof js) return -1;
    int r = psa_write(PSA_ROOT_SYSTEM, SHELL_JSON, js, (size_t)n);
    psa_log("shell.json -> %s %s (%d)", vs.id, v, r);
    ensure(1);
    return r < 0 ? -1 : 0;
}

int pin_shell_version_set_follow_latest(int on)
{
    ensure(1);
    if (!vs.sys) return on ? 0 : -1;
    if (on) return vs.latest ? 0 : write_choice(-1);
    // off: keep what runs now (or what would start next)
    long v = vs.running;
    int found = 0;
    for (int i = 0; i < vs.n; i++) found |= vs.v[i].n == v;
    if (!found) { int a = active_index(); if (a < 0) return -1; v = vs.v[a].n; }
    return write_choice(v);
}

int pin_shell_version_pin(const char *version)
{
    ensure(1);
    if (!vs.sys || !version || !version[0]) return -1;
    for (int i = 0; i < vs.n; i++) {
        char num[24];
        snprintf(num, sizeof num, "%ld", vs.v[i].n);
        if (!strcmp(version, num)) return write_choice(vs.v[i].n);   // by number only (names can repeat)
    }
    return -1;                          // only in the store: not supported yet
}

// 0.7.1: delete an installed version (shells/<id>/<n>/ and its
// <n>.origin) to free the system key. Never the running one, the one the
// next start launches, or the pinned one. By folder number only.
int pin_shell_version_remove(const char *version)
{
    ensure(1);
    if (!vs.sys || !version || !version[0]) return -1;
    char *e;
    long n = strtol(version, &e, 10);
    if (*e || n < 0) return -1;
    int i, a = active_index();
    for (i = 0; i < vs.n && vs.v[i].n != n; i++) ;
    if (i == vs.n) return -1;                           // not installed
    if (n == vs.running || i == a || (vs.pinned && n == vs.want)) return -1;
    char p[200];
    snprintf(p, sizeof p, "shells/%s/%ld", vs.id, n);
    int r = psa_rmtree(PSA_ROOT_SYSTEM, p);
    snprintf(p, sizeof p, "shells/%s/%ld.origin", vs.id, n);
    if (r >= 0) psa_rmtree(PSA_ROOT_SYSTEM, p);         // absent is fine
    psa_log("shell version %s %ld removed (%d)", vs.id, n, r);
    ensure(1);
    return r < 0 ? -1 : 0;
}

int pin_shell_version_progress(void) { return -1; }

void pin_shell_restart_shell(void)
{
    ps_init();
    psa_log("restart requested");
    psa_exit(0);                         // the boot flow starts the active version
}

// ------------------------------------------------------------------ remote tools
void pin_shell_remote(struct pin_remote_info *o)
{
    ps_init();
    memset(o, 0, sizeof *o);
    psa_remote_t r;
    if (psa_remote_status(&r) < 0) { o->port = 7800; return; }
    o->enabled = r.enabled;
    o->listening = r.listening;
    o->port = r.port;
    memcpy(o->pairing_code, r.pairing_code, sizeof o->pairing_code);
    o->code_expires_s = r.code_expires_s;
    o->n_paired = r.n_paired;
    memcpy(o->ip, r.ip, sizeof o->ip);
}

int pin_shell_devmode_forced(void)
{
    ps_init();
    psa_remote_t r;
    return psa_remote_status(&r) == 0 && r.forced;
}

int pin_shell_remote_set_enabled(int on)
{
    ps_init();
    return psa_remote_set_enabled(on) < 0 ? -1 : 0;
}

int pin_shell_remote_pc(int i, struct pin_remote_pc *o)
{
    ps_init();
    if (!o) return -1;
    memset(o, 0, sizeof *o);
    return psa_remote_client(i, o->id, o->name, &o->paired, &o->last_seen) < 0 ? -1 : 0;
}

int pin_shell_remote_revoke(const char *id)
{
    ps_init();
    return id && psa_remote_revoke(id) >= 0 ? 0 : -1;
}
