#include <pinstant/pin_auto_update.h>
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_core.c - libpinshell: pin_shell.h for SDK-built shells. This file:
// setup, the per-frame poll, the busy hook, card, installed apps + their
// art, launch / last run, the suspended game, network status, inbox job.
// Store, account, library and downloads are in shell_store.c.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "json.h"
#include "pinshell_int.h"

#define DEFAULT_SERVER PINSYS_DEFAULT_STORE_URL   // moved from the NAS (pinsys_stores.c migrates)
#define GAMES_DIR      "pinstant/games"
#define INBOX_DIR      "pinstant/inbox"
#define STATE_FILE     "pinstant/state.json"
#define ACCOUNT_FILE   "pinstant/account.json"

static int inited;
int ps_in_job;
static void (*ui_busy)(void);
static int in_ui_busy;
static char server_url[128], server_hp[64];
static int server_ok;

// ------------------------------------------------------------------ setup
static void on_event(int type, int value);
static void card_refresh(void);
static void net_refresh(int force);
// Failed local image loads are retried, not latched until a full app rescan.
// A READY/install transition invalidates only the failure deadlines.
static uint32_t art_retry_epoch = 1;
static void art_retry_reset(void)
{
    if (++art_retry_epoch == 0) art_retry_epoch = 1;
}


static void busy_cb(void *ctx)
{
    (void)ctx;
    ps_busy_tick();
    if (ui_busy && !in_ui_busy) {
        in_ui_busy = 1;
        ui_busy();
        in_ui_busy = 0;
    }
}

static int web_url(const char *v) { return !strncmp(v, "http://", 7) || !strncmp(v, "https://", 8); }

static void server_location(const char *url)
{
    snprintf(server_url, sizeof server_url, "%s", url);
    size_t n = strlen(server_url);
    while (n && server_url[n - 1] == '/') server_url[--n] = 0;
    const char *h = server_url + (strncmp(server_url, "https://", 8) ? 7 : 8);
    size_t k = 0;
    while (h[k] && h[k] != '/') k++;
    if (k >= sizeof server_hp) k = sizeof server_hp - 1;
    memcpy(server_hp, h, k);
    server_hp[k] = 0;
}

// Legacy settings bootstrap libpinsys only. Its configured default store is
// authoritative after initialization (and after a deferred store-list load).
static void pick_server(void)
{
    char key[96], v[128] = "";
    snprintf(key, sizeof key, "x-%s.server", psa_self_id());
    if (psa_setting_get(key, v, sizeof v) <= 0 || !web_url(v)) {
        v[0] = 0;
        size_t len;
        char *js = psa_read(PSA_ROOT_CARD, ACCOUNT_FILE, &len);
        if (js) {
            json_tok_t t[64];
            int n = json_parse(js, len, t, 64);
            if (n > 0 && json_get_str(js, t, n, 0, "server", v, sizeof v) < 0) v[0] = 0;
            free(js);
        }
        if (!web_url(v)) v[0] = 0;
    }
    server_location(v[0] ? v : DEFAULT_SERVER);
}

static void sync_default_server(int log_change)
{
    struct pinsys_store store;
    if (pinsys_store_get(0, &store) || !web_url(store.url)) return;
    if (!strcmp(server_url, store.url)) return;
    char before[sizeof server_url];
    memcpy(before, server_url, sizeof before);
    server_location(store.url);
    if (!strcmp(before, server_url)) return;
    server_ok = 0;                           // reachability belonged to the old URL
    if (log_change) psa_log("default store %s", server_url);
}

void ps_init(void)
{
    if (inited) return;
    inited = 1;
    pick_server();
    pinsys_init(server_url);
    sync_default_server(0);
    pinsys_set_busy_hook(busy_cb, 0);
    psa_hook_events(on_event);
    card_refresh();
    net_refresh(1);
    ps_store_init();
    ps_bridge_init();                        // "bridge://" stores (shell_bridge.c)
    ps_system_init();
    psa_log("server %s", server_url);
}

void pin_shell_set_busy_hook(void (*hook)(void))
{
    ps_init();
    ui_busy = hook;
}

const char *ps_server_hostport(void) { sync_default_server(1); return server_hp; }
void ps_set_server_ok(int ok) { server_ok = ok; }

// ------------------------------------------------------------------ card
static psa_card_t kc;                  // last kernel card state
static int kc_ok = -1;                 // card_info result (< 0: no access)
static uint32_t card_gen = 1;
static int inbox_n;
static uint64_t inbox_t;
static int apps_dirty = 1;
static uint64_t apps_t;
static int job_inbox;                  // 1 queued, 2 running
static volatile int inbox_prog;

static int count_cb_n;
static void inbox_cb(const char *name, int is_dir, uint64_t size, void *ctx)
{
    (void)size; (void)ctx;
    size_t l = strlen(name);
    if (!is_dir && l > 8 && !strcmp(name + l - 8, ".tar.zst")) count_cb_n++;
}

static void inbox_count(void)
{
    int n = 0;
    if (kc_ok >= 0 && kc.state == PIN_CARD_READY) {
        count_cb_n = 0;
        if (psa_list(PSA_ROOT_CARD, INBOX_DIR, inbox_cb, 0) >= 0) n = count_cb_n;
    }
    inbox_t = psa_now_ms();
    if (n != inbox_n) { inbox_n = n; card_gen++; }
}

static void card_refresh(void)
{
    psa_card_t c;
    int r = psa_card_info(&c);
    if (r < 0) {
        if (kc_ok != r) { kc_ok = r; card_gen++; apps_dirty = 1; }
        memset(&kc, 0, sizeof kc);
        return;
    }
    if (kc_ok < 0 || c.generation != kc.generation || c.state != kc.state) {
        int state_changed = kc_ok < 0 || c.state != kc.state;
        kc = c;
        kc_ok = 0;
        card_gen++;
        apps_dirty = 1;
        if (c.state == PIN_CARD_READY) art_retry_reset();
        if (state_changed) inbox_count();
    } else {
        kc.progress = c.progress;
    }
}

static void on_event(int type, int value)
{
    (void)value;
    if (type == PSA_EV_CARD || type == PSA_EV_JOB) {
        card_refresh(); apps_dirty = 1; inbox_t = 0;
        if (type == PSA_EV_JOB && kc_ok >= 0 && kc.state == PIN_CARD_READY) art_retry_reset();
    }
}

void ps_card_touch(void) { card_gen++; }
int ps_card_ready(void) { return kc_ok >= 0 && kc.state == PIN_CARD_READY && !kc.read_only; }

uint32_t pin_shell_card_generation(void)
{
    ps_init();
    if (!ps_in_job) card_refresh();
    return card_gen;
}

int64_t pin_shell_time(void) { return psa_utc_s(); }

void pin_shell_card_info(struct pin_shell_card_info *o)
{
    ps_init();
    if (!ps_in_job) card_refresh();
    memset(o, 0, sizeof *o);
    if (kc_ok < 0) {
        o->state = PIN_CARD_ERROR;
        snprintf(o->error, sizeof o->error, "%s", kc_ok == PSA_E_ACCES ? "This shell lacks the storage.all permission"
                                                                     : "The system reports no card service");
        return;
    }
    o->state = kc.state;
    o->fs = kc.fs;
    o->size_bytes = kc.size_bytes;
    o->free_bytes = kc.free_bytes;
    memcpy(o->label, kc.label, sizeof o->label);
    memcpy(o->volume_id, kc.volume_id, sizeof o->volume_id);
    o->format = kc.format;
    o->read_only = kc.read_only;
    memcpy(o->error, kc.error, sizeof o->error);
    memcpy(o->busy_text, kc.busy_text, sizeof o->busy_text);
    o->inbox_count = kc.state == PIN_CARD_READY ? inbox_n : 0;
    if (job_inbox && kc.state == PIN_CARD_READY) {
        o->state = PIN_CARD_BUSY;
        snprintf(o->busy_text, sizeof o->busy_text, "Installing games...");
    }
}

int pin_shell_card_format(void)
{
    ps_init();
    card_refresh();
    if (kc_ok < 0 || kc.state == PIN_CARD_NONE || kc.state == PIN_CARD_BUSY || job_inbox || ps_in_job || ps_store_busy())
        return -1;
    int r = psa_card_format();
    if (r < 0) return r;
    card_gen++;
    apps_dirty = 1;
    return 0;
}

int pin_shell_card_adopt(void)
{
    ps_init();
    card_refresh();
    if (kc_ok < 0 || kc.state != PIN_CARD_FOREIGN || job_inbox || ps_in_job) return -1;
    int r = psa_card_adopt();
    if (r < 0) return r;
    card_gen++;
    return 0;
}

int pin_shell_install_inbox(void)
{
    ps_init();
    if (!ps_card_ready() || job_inbox || ps_in_job || ps_store_busy()) return -1;
    inbox_count();
    if (!inbox_n) return -1;
    job_inbox = 1;
    inbox_prog = 0;
    card_gen++;
    return 0;
}

int pin_shell_job_progress(void)
{
    ps_init();
    if (job_inbox) return inbox_prog < 0 ? 0 : inbox_prog > 1000 ? 1000 : inbox_prog;
    if (kc_ok < 0) return -1;
    return kc.progress < 0 ? -1 : kc.progress > 1000 ? 1000 : kc.progress;
}

static void run_inbox(void)
{
    int ready=ps_auto_manual_step();if(!ready)return;
    job_inbox = 2;
    ps_in_job = 1;
    int r = ready<0?ready:pinsys_install_inbox(&inbox_prog);
    ps_in_job = 0;
    job_inbox = 0;
    psa_log("inbox: %d installed%s%s", r, r < 0 ? ", " : "", r < 0 ? pinsys_last_error() : "");
    inbox_count();
    card_gen++;
    ps_apps_rescan();
}

// ------------------------------------------------------------------ installed apps
static const char *const art_key[PIN_ART_KINDS] = { "icon", "hero", "logo", "card", "cover" };

typedef struct {
    struct pin_app_info info;
    char     media[PIN_ART_KINDS][128];
    uint32_t *art[PIN_ART_KINDS];
    int      art_w[PIN_ART_KINDS], art_h[PIN_ART_KINDS];
    uint64_t art_retry_at[PIN_ART_KINDS];
    uint32_t art_retry_gen[PIN_ART_KINDS];
    uint64_t art_hash[PIN_ART_KINDS], art_used[PIN_ART_KINDS];
    int      origin;                         // 7a: origin store index, -1 removed, -2 sideloaded
    int      n_tags;                         // 6e: manifest tags + derived emulated/native
    char     tags[PINSYS_MAX_TAGS + 1][33];
} app_t;

static app_t *apps;
static int n_apps;
static uint32_t apps_gen = 1, apps_sig;
static uint64_t art_clock;
#define LOCAL_ART_BYTES (64u * 1024u * 1024u)

static void apps_free(app_t *a, int n)
{
    for (int i = 0; i < n; i++)
        for (int k = 0; k < PIN_ART_KINDS; k++) free(a[i].art[k]);
    free(a);
}

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

static uint64_t art_hash_text(const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}
static uint64_t app_art_revision(const app_t *a, int kind)
{
    if (!a->media[kind][0]) return 0;
    // Modern packages contain a SHA-256 for every asset. The asset identity
    // is independent of the package version or changes to other files.
    if (a->art_hash[kind]) return a->art_hash[kind];
    return art_hash_text(a->media[kind]) ^ ((uint64_t)(uint32_t)a->info.version << 32);
}
static void retain_app_art(app_t *next, int n)
{
    for (int i=0; i<n; i++) for (int j=0; j<n_apps; j++) {
        if (strcmp(next[i].info.id, apps[j].info.id)) continue;
        for (int k=0; k<PIN_ART_KINDS; k++) {
            uint64_t rev=app_art_revision(&next[i],k);
            if (!rev || rev!=app_art_revision(&apps[j],k)) continue;
            next[i].art[k]=apps[j].art[k]; apps[j].art[k]=0;
            next[i].art_w[k]=apps[j].art_w[k]; next[i].art_h[k]=apps[j].art_h[k];
            next[i].art_used[k]=apps[j].art_used[k];
        }
        break;
    }
}
static void trim_app_art(int keep, int kind)
{
    size_t total=0;
    for (int i=0; i<n_apps; i++) for (int k=0; k<PIN_ART_KINDS; k++)
        if (apps[i].art[k]) total+=(size_t)apps[i].art_w[k]*apps[i].art_h[k]*4;
    size_t limit=LOCAL_ART_BYTES;
#if !__STDC_HOSTED__
    size_t heap=libc_heap_size();
    if (heap && limit>heap/6) limit=heap/6;
#endif
    while (total>limit) {
        int oi=-1, ok=-1;
        for (int i=0; i<n_apps; i++) for (int k=0; k<PIN_ART_KINDS; k++)
            if (apps[i].art[k] && (i!=keep || k!=kind) &&
                (oi<0 || apps[i].art_used[k]<apps[oi].art_used[ok])) { oi=i; ok=k; }
        if (oi<0) break;
        total-=(size_t)apps[oi].art_w[ok]*apps[oi].art_h[ok]*4;
        free(apps[oi].art[ok]); apps[oi].art[ok]=0;
    }
}

static int media_path_ok(const char *p)
{
    return p[0] && p[0] != '/' && !strstr(p, "..") && !strchr(p, '\\') && !strchr(p, ':');
}

// Fill a from manifest.json text; returns 0 if it parsed.
static int parse_manifest(app_t *a, const char *js, size_t len)
{
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int n = t ? json_parse(js, len, t, max) : -1;
    if (n <= 0 || t[0].type != JSON_OBJ) { free(t); return -1; }
    struct pin_app_info *o = &a->info;
    int64_t v;
    json_get_str(js, t, n, 0, "title", o->title, sizeof o->title);
    char type[16] = "";
    json_get_str(js, t, n, 0, "type", type, sizeof type);
    if (type[0]) snprintf(o->type, sizeof o->type, "%s", type);
    if (!json_get_int(js, t, n, 0, "version", &v)) o->version = (int)v;
    json_get_str(js, t, n, 0, "version_name", o->version_name, sizeof o->version_name);
    int c = json_obj_get(js, t, n, 0, "creator");
    if (c >= 0 && t[c].type == JSON_OBJ) {
        json_get_str(js, t, n, c, "id", o->creator_id, sizeof o->creator_id);
        json_get_str(js, t, n, c, "name", o->creator_name, sizeof o->creator_name);
    }
    json_get_str(js, t, n, 0, "category", o->category, sizeof o->category);
    int ar = json_obj_get(js, t, n, 0, "age_rating");
    if (ar >= 0 && t[ar].type == JSON_OBJ) {
        json_get_str(js, t, n, ar, "system", o->age_system, sizeof o->age_system);
        if (!json_get_int(js, t, n, ar, "value", &v)) o->age_value = (int)v;
    }
    json_get_str(js, t, n, 0, "description", o->description, sizeof o->description);
    int lk = json_obj_get(js, t, n, 0, "links");
    if (lk >= 0 && t[lk].type == JSON_ARR)
        for (int k = 0; k < t[lk].size && o->n_links < PIN_SHELL_MAX_LINKS; k++) {
            int e = json_arr_get(t, n, lk, k);
            struct pin_link *L = &o->links[o->n_links];
            if (e < 0 || t[e].type != JSON_OBJ) continue;
            json_get_str(js, t, n, e, "type", L->type, sizeof L->type);
            if (json_get_str(js, t, n, e, "url", L->url, sizeof L->url) == 0 && L->url[0]) o->n_links++;
        }
    if (!json_get_int(js, t, n, 0, "sdk_api", &v)) o->sdk_api = (int)v;
    int rq = json_obj_get(js, t, n, 0, "requires");       // engine-run game (6d)
    if (rq >= 0 && t[rq].type == JSON_OBJ && strcmp(o->type, "engine") &&
        json_get_str(js, t, n, rq, "format", o->format, sizeof o->format) < 0)
        o->format[0] = 0;
    int md = json_obj_get(js, t, n, 0, "media");
    if (md >= 0 && t[md].type == JSON_OBJ)
        for (int k = 0; k < PIN_ART_KINDS; k++) {
            char p[128] = "";
            json_get_str(js, t, n, md, art_key[k], p, sizeof p);
            if (!p[0] && k == PIN_ART_CARD) json_get_str(js, t, n, md, "banner", p, sizeof p);
            if (media_path_ok(p)) snprintf(a->media[k], sizeof a->media[k], "%s", p);
        }
    int fl = json_obj_get(js, t, n, 0, "files");
    if (fl >= 0 && t[fl].type == JSON_ARR)
        for (int k = 0; k < t[fl].size; k++) {
            int e = json_arr_get(t, n, fl, k);
            if (e >= 0 && !json_get_int(js, t, n, e, "size", &v) && v > 0) o->size_bytes += (uint64_t)v;
            char path[128], sha[65];
            if (e >= 0 && !json_get_str(js,t,n,e,"path",path,sizeof path) &&
                !json_get_str(js,t,n,e,"sha256",sha,sizeof sha) && strlen(sha)==64)
                for (int aidx=0; aidx<PIN_ART_KINDS; aidx++)
                    if (!strcmp(path,a->media[aidx])) a->art_hash[aidx]=art_hash_text(sha);
        }
    free(t);
    return 0;
}

struct dirlist { char (*names)[65]; int n, cap; };
static void games_cb(const char *name, int is_dir, uint64_t size, void *ctx)
{
    (void)size;
    struct dirlist *d = ctx;
    size_t l = strlen(name);
    if (!is_dir || !l || l > 64 || name[0] == '.') return;
    if ((l > 4 && (!strcmp(name + l - 4, ".new") || !strcmp(name + l - 4, ".old"))) ||
        (l > 5 && !strcmp(name + l - 5, ".new2")))
        return;
    if (d->n == d->cap) {
        int c = d->cap ? d->cap * 2 : 32;
        void *q = realloc(d->names, (size_t)c * 65);
        if (!q) return;
        d->names = q;
        d->cap = c;
    }
    memcpy(d->names[d->n++], name, l + 1);
}

static void load_last_played(app_t *a, int n)
{
    size_t len;
    char *js = psa_read(PSA_ROOT_CARD, STATE_FILE, &len);
    if (!js) return;
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int nt = t ? json_parse(js, len, t, max) : -1;
    int lp = nt > 0 ? json_obj_get(js, t, nt, 0, "last_played") : -1;
    if (lp >= 0 && t[lp].type == JSON_OBJ)
        for (int i = 0; i < n; i++) {
            int64_t v;
            if (!json_get_int(js, t, nt, lp, a[i].info.id, &v)) a[i].info.last_played = v;
        }
    free(t);
    free(js);
}

static void rescan(void)
{
    apps_dirty = 0;
    apps_t = psa_now_ms() | 1;
    app_t *na = 0;
    int nn = 0;
    uint32_t sig = 2166136261u;
    if (kc_ok >= 0 && (kc.state == PIN_CARD_READY || kc.state == PIN_CARD_NEWER)) {
        psa_app_t *k = 0;
        int nk = 0, kcap = 0;
        for (;;) {
            if (nk == kcap) {
                if (kcap > 100000000) break;
                int next = kcap ? kcap * 2 : 64;
                psa_app_t *more = realloc(k, (size_t)next * sizeof *k);
                if (!more) break;
                k = more; kcap = next;
            }
            int got = psa_app_scan(k + nk, kcap - nk, nk);
            if (got <= 0) break;
            nk += got;
            if (nk < kcap) break;
        }
        struct dirlist d = { 0, 0, 0 };
        psa_list(PSA_ROOT_CARD, GAMES_DIR, games_cb, &d);
        pinsys_formats_scan();                   // engines + formats (6d) from the same card state
        // ids: the kernel's list first, then folders it does not know yet
        int cap = nk + d.n;
        na = cap ? calloc((size_t)cap, sizeof *na) : 0;
        if (cap && !na) { free(k); free(d.names); apps_dirty=1; return; }
        for (int i = 0; na && i < cap; i++) {
            const char *id = i < nk ? k[i].id : d.names[i - nk];
            int known = i < nk, dup = 0;
            if (!known)
                for (int j = 0; j < nk; j++) if (!strcmp(k[j].id, id)) { dup = 1; break; }
            if (dup) continue;
            app_t *a = &na[nn];
            snprintf(a->info.id, sizeof a->info.id, "%s", id);
            snprintf(a->info.type, sizeof a->info.type, "%s", known && k[i].shell ? "shell" : "game");
            char p[200];
            size_t len = 0;
            snprintf(p, sizeof p, GAMES_DIR "/%s/manifest.json", id);
            char *js = psa_read(PSA_ROOT_CARD, p, &len);
            if (!js) {
                snprintf(p, sizeof p, "%s/manifest.json", id);
                js = psa_read(PSA_ROOT_APPS, p, &len);
            }
            int ok = js && !parse_manifest(a, js, len);
            if (js) sig = fnv(sig, js, len);
            free(js);
            if (!known && !ok) continue;             // stray folder
            if (!a->info.title[0]) snprintf(a->info.title, sizeof a->info.title, "%s", id);
            if (known) {
                a->info.playable = k[i].playable;
                if (k[i].version) a->info.version = k[i].version;
                if (k[i].sdk_api) a->info.sdk_api = k[i].sdk_api;
            } else {
                // installed after the kernel scanned the card: best guess
                a->info.playable = a->info.sdk_api == 1;
            }
            if (a->info.format[0]) {                 // engine-run: runs only if an engine provides the format
                struct pinsys_format f;
                int fi = pinsys_format_find(a->info.format);
                pinsys_format_name(a->info.format, a->info.format_name, sizeof a->info.format_name);
                if (fi >= 0 && !pinsys_format_get(fi, &f))
                    snprintf(a->info.engine_name, sizeof a->info.engine_name, "%s", f.engines[f.default_engine].name);
                a->info.playable = fi >= 0;
            }
            sig = fnv(sig, a->info.id, strlen(a->info.id) + 1);
            sig = fnv(sig, &a->info.playable, sizeof a->info.playable);
            sig = fnv(sig, a->info.engine_name, strlen(a->info.engine_name) + 1);
            a->origin = pinsys_game_origin(a->info.id);
            sig = fnv(sig, &a->origin, sizeof a->origin);
            int nt = pinsys_game_tags(a->info.id, a->tags, PINSYS_MAX_TAGS + 1);
            a->n_tags = nt < 0 ? 0 : nt > PINSYS_MAX_TAGS + 1 ? PINSYS_MAX_TAGS + 1 : nt;
            for (int k = 0; k < a->n_tags; k++) sig = fnv(sig, a->tags[k], strlen(a->tags[k]) + 1);
            nn++;
        }
        free(k);
        free(d.names);
        if (na) load_last_played(na, nn);
        for (int i = 0; na && i < nn; i++) sig = fnv(sig, &na[i].info.last_played, 8);
    }
    sig = fnv(sig, &nn, sizeof nn);
    uint32_t fg = nn ? pinsys_formats_generation() : 0;   // a default engine changed
    sig = fnv(sig, &fg, sizeof fg);
    if (sig == apps_sig && nn == n_apps) { apps_free(na, nn); return; }
    retain_app_art(na, nn);
    apps_free(apps, n_apps);
    apps = na;
    n_apps = nn;
    apps_sig = sig;
    apps_gen++;
}

void ps_apps_rescan(void) { rescan(); }

static void apps_ensure(void)
{
    ps_init();
    if (!apps_t && !ps_in_job) rescan();        // first use: no need to wait for a poll
}

uint32_t pin_shell_apps_generation(void) { apps_ensure(); return apps_gen; }
int pin_shell_app_count(void) { apps_ensure(); return n_apps; }

int pin_shell_app_get(int i, struct pin_app_info *o)
{
    apps_ensure();
    if (i < 0 || i >= n_apps) return -1;
    *o = apps[i].info;
    return 0;
}

int ps_app_title(const char *id, char *title, int n)
{
    for (int i = 0; i < n_apps; i++)
        if (!strcmp(apps[i].info.id, id)) { snprintf(title, (size_t)n, "%s", apps[i].info.title); return 0; }
    return -1;
}

// Shared by app and system art. No path is not an I/O failure; do not log it.
// The timeout is measured after the failed read/decode, so slow I/O cannot
// accidentally make its own retry deadline expire.
static uint32_t *local_art_read(const char *path, const char *fallback,
                                int *w, int *h, const char **failure)
{
    size_t len = 0;
    void *raw = psa_read(PSA_ROOT_CARD, path, &len);
    if (!raw && fallback) raw = psa_read(PSA_ROOT_APPS, fallback, &len);
    if (!raw) { *failure = "read"; return 0; }
    uint32_t *pixels = ps_decode_image(raw, len, w, h);
    free(raw);
    if (!pixels) *failure = "decode";
    return pixels;
}

static int local_art_due(uint32_t gen, uint64_t retry_at)
{
    return gen != art_retry_epoch || psa_now_ms() >= retry_at;
}

static void local_art_failed(uint32_t *gen, uint64_t *retry_at,
                             const char *type, const char *id, int kind,
                             const char *path, const char *failure)
{
    *gen = art_retry_epoch;
    *retry_at = psa_now_ms() + 5000;
    psa_log("art: %s %s kind %d %s failed: %s (retry in 5s)",
            type, id, kind, failure, path);
}

uint64_t pin_shell_app_art_revision(int i, int kind)
{
    apps_ensure();
    return i>=0 && i<n_apps && kind>=0 && kind<PIN_ART_KINDS ? app_art_revision(&apps[i],kind) : 0;
}
struct pin_image pin_shell_app_art(int i, int kind)
{
    struct pin_image g = { 0, 0, 0 };
    ps_init();
    if (i < 0 || i >= n_apps || kind < 0 || kind >= PIN_ART_KINDS) return g;
    app_t *a = &apps[i];
    if (!a->art[kind] && a->media[kind][0] &&
        local_art_due(a->art_retry_gen[kind], a->art_retry_at[kind])) {
        char path[260], fallback[200];
        const char *failure = 0;
        snprintf(path, sizeof path, GAMES_DIR "/%s/%s", a->info.id, a->media[kind]);
        snprintf(fallback, sizeof fallback, "%s/%s", a->info.id, a->media[kind]);
        a->art[kind] = local_art_read(path, fallback, &a->art_w[kind], &a->art_h[kind], &failure);
        if (!a->art[kind]) local_art_failed(&a->art_retry_gen[kind], &a->art_retry_at[kind],
                                           "app", a->info.id, kind, path, failure);
    }
    if (a->art[kind]) { a->art_used[kind]=++art_clock; trim_app_art(i,kind); g.pixels = a->art[kind]; g.w = a->art_w[kind]; g.h = a->art_h[kind]; }
    return g;
}

// ------------------------------------------------------------------ launch
static char launch_err[96];

// pinstant/state.json "last_played": {id: unix seconds}; other members kept.
static void record_last_played(const char *id)
{
    int64_t now = psa_utc_s();
    if (!ps_card_ready() || now <= 0) return;
    size_t len = 0;
    char *js = psa_read(PSA_ROOT_CARD, STATE_FILE, &len);
    int max = js ? (int)(len / 2) + 64 : 0;
    json_tok_t *t = js ? malloc(sizeof *t * (size_t)max) : 0;
    int nt = t ? json_parse(js, len, t, max) : -1;
    if (nt > 0 && t[0].type != JSON_OBJ) nt = -1;
    size_t cap = len + 256 + (size_t)n_apps * 96, o = 0;
    char *out = malloc(cap), esc[160];
    if (!out) { free(t); free(js); return; }
#define OUT(...) do { int k_ = snprintf(out + o, cap - o, __VA_ARGS__); if (k_ > 0) o += (size_t)k_ < cap - o ? (size_t)k_ : cap - o - 1; } while (0)
    OUT("{");
    int first = 1, lp = -1;
    if (nt > 0) {
        int i = 1;
        for (int m = 0; m < t[0].size && i < nt; m++) {
            int key = i, val = i + 1, next = json_next(t, nt, val);
            if (json_streq(js, &t[key], "last_played")) lp = val;
            else {
                int ks = t[key].start - 1, ve = t[val].end + (t[val].type == JSON_STR ? 1 : 0);
                OUT("%s%.*s", first ? "" : ",", ve - ks, js + ks);
                first = 0;
            }
            i = next;
        }
    }
    OUT("%s\"last_played\":{", first ? "" : ",");
    int f2 = 1;
    if (lp >= 0 && t[lp].type == JSON_OBJ) {
        int i = lp + 1;
        for (int m = 0; m < t[lp].size && i < nt; m++) {
            int key = i, val = i + 1;
            char kid[72];
            int64_t v;
            json_str(js, &t[key], kid, sizeof kid);
            if (strcmp(kid, id) && !json_int(js, &t[val], &v)) {
                json_escape(esc, sizeof esc, kid);
                OUT("%s%s:%lld", f2 ? "" : ",", esc, (long long)v);
                f2 = 0;
            }
            i = json_next(t, nt, val);
        }
    }
    json_escape(esc, sizeof esc, id);
    OUT("%s%s:%lld}}\n", f2 ? "" : ",", esc, (long long)now);
#undef OUT
    if (o < cap - 1) pinsys_card_write(STATE_FILE, out, o);
    free(out);
    free(t);
    free(js);
}

int pin_shell_launch(const char *id)
{
    ps_init();
    launch_err[0] = 0;
    if (!id || !id[0]) { snprintf(launch_err, sizeof launch_err, "No app given"); return PSA_E_INVAL; }
    if (ps_in_job || job_inbox) { snprintf(launch_err, sizeof launch_err, "Busy: wait for the install to finish"); return PSA_E_BUSY; }
    pin_shell_auto_games_pause();
    ps_bridge_close_all();                   // a game gets the memory back
    record_last_played(id);
    int r = psa_app_launch(id);              // a modal app returns after it closes
    pin_shell_auto_games_resume();
    if (r == 0) { apps_dirty = 1; return 0; }
    if (r > 0) r = PSA_E_INVAL;
    switch (r) {
    case PSA_E_NOENT: snprintf(launch_err, sizeof launch_err, "Not found by the system (installed after the card was mounted? Re-insert the card)"); break;
    case PSA_E_NOSYS: snprintf(launch_err, sizeof launch_err, "This console cannot run it (needs a newer system)"); break;
    case PSA_E_BUSY:  snprintf(launch_err, sizeof launch_err, "Quit the suspended game first"); break;
    case PSA_E_ACCES: snprintf(launch_err, sizeof launch_err, "This shell may not launch apps (apps.manage)"); break;
    default:          snprintf(launch_err, sizeof launch_err, "Could not start %s (error %d)", id, r); break;
    }
    apps_dirty = 1;                          // last_played changed
    return r;
}

const char *pin_shell_launch_error(void) { return launch_err; }

int pin_shell_last_run(char *id, int idsz, int *status)
{
    ps_init();
    return psa_last_run(id, idsz, status);
}

// ------------------------------------------------------------------ suspended game
void pin_shell_suspended(struct pin_suspended *o)
{
    ps_init();
    memset(o, 0, sizeof *o);
    char id[65] = "";
    if (psa_app_suspended(id) != 1 || !id[0]) return;
    o->present = 1;
    memcpy(o->id, id, sizeof o->id);
    if (ps_app_title(id, o->title, sizeof o->title)) snprintf(o->title, sizeof o->title, "%s", id);
}

int pin_shell_resume(void)
{
    ps_init();
    pin_shell_auto_games_pause();
    int r = psa_app_resume();                // does not return on success
    pin_shell_auto_games_resume();
    return r < 0 ? r : 0;
}

int pin_shell_quit_suspended(void)
{
    ps_init();
    int r = psa_app_quit_suspended(5000);
    if (r == PSA_E_NOENT || r == PSA_E_ACCES || r == PSA_E_NOSYS) return -1;
    apps_dirty = 1;
    return 0;
}

// ------------------------------------------------------------------ network
static int net_state;
static char net_ip[16];
static uint64_t net_t;

static void net_refresh(int force)
{
    uint64_t now = psa_now_ms();
    if (!force && now - net_t < 500) return;
    net_t = now;
    char ip[16];
    int f = psa_net(ip);
    int st = f < 0 ? PIN_NET_NONE : !(f & 1) ? PIN_NET_NO_LINK : !(f & 2) ? PIN_NET_CONNECTING : PIN_NET_ONLINE;
    if (st != PIN_NET_ONLINE) { ip[0] = 0; server_ok = 0; }
    net_state = st;
    memcpy(net_ip, ip, sizeof net_ip);
}

int ps_net_online(void) { return net_state == PIN_NET_ONLINE; }

void pin_shell_net(struct pin_shell_net_info *o)
{
    ps_init();
    sync_default_server(1);
    net_refresh(0);
    memset(o, 0, sizeof *o);
    o->state = net_state;
    memcpy(o->ip, net_ip, sizeof o->ip);
    o->speed_mbps = 0;                       // not reported by the kernel ABI (v1)
    snprintf(o->server, sizeof o->server, "%s", server_hp);
    o->server_ok = server_ok;
}

// ------------------------------------------------------------------ poll
void ps_busy_tick(void)
{
    card_refresh();
    ps_store_poll();                         // re-entrant light path (ps_in_job set)
}

void ps_cloud_poll(void);                 // shell_cloud.c

void pin_shell_poll(void)
{
    ps_sound_poll();                         // UI sounds: cheap, also during jobs
    ps_init();
    if (ps_in_job) return;                   // called from the busy hook: nothing heavy
    card_refresh();
    net_refresh(0);
    uint64_t now = psa_now_ms();
    if (apps_dirty && (!apps_t || now - apps_t >= 1000)) rescan();
    if (kc_ok >= 0 && kc.state == PIN_CARD_READY && now - inbox_t >= 5000) inbox_count();
    pinsys_poll();
    sync_default_server(1);
    if (job_inbox == 1) { run_inbox(); return; }
    ps_bridge_sync();                        // bridge packages <-> their store entries
    ps_store_poll();
    ps_send_poll();                          // send to console (7c, shell_send.c)
    ps_web_poll();                           // web store commands (7b, shell_web.c)
    ps_cloud_poll();                         // cloud suspends (shell_cloud.c, pin_shell_cloud.h)
    ps_auto_poll();
}

// ------------------------------------------------------------------ engines (6d, pin_shell.h 0.4)
// Over the libpinsys registry (pinsys_engines.c): formats provided by the
// installed engines, their engines and the default (engines.json).
int pin_shell_format_count(void)
{
    apps_ensure();
    return n_apps ? pinsys_format_count() : 0;
}

int pin_shell_format_get(int i, struct pin_format_info *o)
{
    struct pinsys_format f;
    apps_ensure();
    if (!o || !n_apps || pinsys_format_get(i, &f)) return -1;
    memset(o, 0, sizeof *o);
    snprintf(o->format, sizeof o->format, "%s", f.format);
    snprintf(o->name, sizeof o->name, "%s", f.name);
    for (int k = 0; k < f.n_engines; k++) {
        int slot = o->n_engines;
        if (slot == PIN_SHELL_MAX_ENGINES) {         // keep the default in the list
            if (k != f.default_engine) continue;
            slot = PIN_SHELL_MAX_ENGINES - 1;
        } else o->n_engines++;
        struct pin_engine_info *e = &o->engines[slot];
        snprintf(e->id, sizeof e->id, "%s", f.engines[k].id);
        snprintf(e->name, sizeof e->name, "%s", f.engines[k].name);
        snprintf(e->version_name, sizeof e->version_name, "%s", f.engines[k].version_name);
        if (k == f.default_engine) o->default_engine = slot;
    }
    return 0;
}

int pin_shell_format_set_default(const char *format, const char *engine_id)
{
    ps_init();
    if (!format || !engine_id || !engine_id[0] || !ps_card_ready() || ps_in_job || job_inbox) return -1;
    int r = pinsys_format_set_default(format, engine_id);
    if (r < 0) { psa_log("engines: %s", pinsys_last_error()); return -1; }
    rescan();                                    // engine_name of its games; bumps the generation
    return 0;
}

// ------------------------------------------------------------------ systems + tags (6e)
// Proposed pin_shell.h 0.5 API (declarations in pinshell_int.h until the
// header has them): systems with an installed engine and their art, tags
// of installed apps, filters.
#ifdef PIN_SHELL_HAS_SYSTEMS
typedef struct {
    struct pinsys_format f;
    uint32_t *art[PINSYS_SYS_ART];
    int      art_w[PINSYS_SYS_ART], art_h[PINSYS_SYS_ART];
    uint64_t art_retry_at[PINSYS_SYS_ART];
    uint32_t art_retry_gen[PINSYS_SYS_ART];
} sys_t;
static sys_t *syss;
static int n_syss;
static uint32_t syss_apps_gen;

static void systems_ensure(void)
{
    apps_ensure();
    if (syss_apps_gen == apps_gen) return;
    syss_apps_gen = apps_gen;
    for (int i = 0; i < n_syss; i++)
        for (int k = 0; k < PINSYS_SYS_ART; k++) free(syss[i].art[k]);
    free(syss);
    syss = 0;
    n_syss = 0;
    int n = n_apps ? pinsys_system_count() : 0;
    syss = n > 0 ? calloc((size_t)n, sizeof *syss) : 0;
    for (int i = 0; syss && i < n; i++)
        if (!pinsys_system_get(i, &syss[n_syss].f)) n_syss++;
}

int pin_shell_system_count(void) { systems_ensure(); return n_syss; }

int pin_shell_system_get(int i, struct pin_system_info *o)
{
    systems_ensure();
    if (!o || i < 0 || i >= n_syss) return -1;
    const struct pinsys_format *f = &syss[i].f;
    memset(o, 0, sizeof *o);
    snprintf(o->format, sizeof o->format, "%s", f->format);
    snprintf(o->name, sizeof o->name, "%s", f->system.name);
    snprintf(o->short_name, sizeof o->short_name, "%s", f->name);
    snprintf(o->maker, sizeof o->maker, "%s", f->system.maker);
    o->year = f->system.year;
    o->generation = f->system.generation;
    snprintf(o->description, sizeof o->description, "%s", f->system.description);
    snprintf(o->engine_name, sizeof o->engine_name, "%s", f->engines[f->default_engine].name);
    for (int a = 0; a < n_apps; a++) o->n_games += !strcmp(apps[a].info.format, f->format);
    return 0;
}

struct pin_image pin_shell_system_art(int i, int kind)
{
    struct pin_image g = { 0, 0, 0 };
    systems_ensure();
    if (i < 0 || i >= n_syss || kind < 0 || kind >= PINSYS_SYS_ART) return g;
    sys_t *y = &syss[i];
    if (!y->art[kind] && y->f.system.media[kind][0] &&
        local_art_due(y->art_retry_gen[kind], y->art_retry_at[kind])) {
        const char *failure = 0;
        y->art[kind] = local_art_read(y->f.system.media[kind], 0,
                                     &y->art_w[kind], &y->art_h[kind], &failure);
        if (!y->art[kind]) local_art_failed(&y->art_retry_gen[kind], &y->art_retry_at[kind],
                                           "system", y->f.format, kind, y->f.system.media[kind], failure);
    }
    if (y->art[kind]) { g.pixels = y->art[kind]; g.w = y->art_w[kind]; g.h = y->art_h[kind]; }
    return g;
}

int pin_shell_app_tags(int i, char (*tags)[33], int max)
{
    apps_ensure();
    if (i < 0 || i >= n_apps) return -1;
    for (int k = 0; tags && k < apps[i].n_tags && k < max; k++) memcpy(tags[k], apps[i].tags[k], 33);
    return apps[i].n_tags;
}

int pin_shell_app_has_tag(int i, const char *tag)
{
    apps_ensure();
    if (i < 0 || i >= n_apps || !tag) return 0;
    for (int k = 0; k < apps[i].n_tags; k++) if (!strcmp(apps[i].tags[k], tag)) return 1;
    return 0;
}

int pin_shell_tag_count(void)
{
    apps_ensure();
    return n_apps ? pinsys_tags(0, 0) : 0;
}

int pin_shell_tag_get(int i, char *tag, int n)
{
    apps_ensure();
    if (n > 0) tag[0] = 0;
    int c = n_apps ? pinsys_tags(0, 0) : 0;
    if (i < 0 || i >= c || n <= 0) return -1;
    char (*all)[33] = malloc(sizeof *all * (size_t)c);
    if (!all) return -1;
    pinsys_tags(all, c);
    snprintf(tag, (size_t)n, "%s", all[i]);
    free(all);
    return 0;
}

int pin_shell_apps_filter(const char *system_format, const char *tag, int *idx, int max)
{
    apps_ensure();
    int n = 0;
    for (int i = 0; i < n_apps; i++) {
        const struct pin_app_info *a = &apps[i].info;
        if (!strcmp(a->type, "engine")) continue;
        if (system_format && system_format[0] && strcmp(a->format, system_format)) continue;
        if (tag && tag[0] && !pin_shell_app_has_tag(i, tag)) continue;
        if (idx && n < max) idx[n] = i;
        n++;
    }
    return n;
}
#endif

#ifdef PIN_SHELL_HAS_STORES
int pin_shell_app_origin(int i)
{
    apps_ensure();
    return i >= 0 && i < n_apps ? apps[i].origin : -1;
}

int pin_shell_app_set_origin(int i, int s)
{
    apps_ensure();
    if (i < 0 || i >= n_apps || !ps_card_ready() || ps_in_job || pinsys_game_set_origin(apps[i].info.id, s) < 0) return -1;
    rescan();
    return 0;
}
#endif
