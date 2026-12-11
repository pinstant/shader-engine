// pinsys_stores.c - libpinsys: several marketplaces (PLATFORM_PLAN.md 7a).
//
// The list lives on the console's system drive as system/stores.json
// (PIN_ROOT_SYSTEM "stores.json", ABI rc5) when there is one, else on the
// game card as pinstant/system/stores.json (PINSYS_STORES_FILE):
//   [{"id": "<store_id>", "name": "...", "url": "http(s)://host[:port]",
//     "enabled": true, "added": <unix s>,
//     "account": {"username", "display", "token"} | null, ...}]
// Members we don't know are kept as they are. Entry 0 is the default
// store (created when the file is missing; can be disabled, not removed).
// The default store's account is mirrored to pinstant/account.json (the
// pre-7a file, still read by older shells for "server").
//
// Persistence (sign-ins survive a reboot): every write is atomic
// (<file>.pin-tmp, sync, rename; a <file>.pin-tmp left by a power cut
// between the kernel's unlink and rename is read when <file> is missing).
// With a system drive whose stores.json is missing, the card's file is
// migrated (copied; the card copy stays for older shells). If neither place
// is reachable at pinsys_init() (card not mounted yet), pinsys_poll() loads
// the list as soon as one is.
//
// One store is "active" at a time: pinsys_server / pinsys_token follow it,
// so every older single-store call (pinsys_api, sign-in, get) works on it.
// Updates and save sync pick the game's origin store themselves.
//
// Origin of an installed game: pinstant/games/<id>.origin.json
// = {"store_id": "...", "url": "..."} (a sidecar, so the installed
// manifest stays byte-identical to the store's; it sits outside the game
// folder, so delta swaps keep it). No sidecar = SIDELOADED (inbox / copied
// installs, and installs by pre-7a SDK code): no store, so no updates and
// no save sync until pinsys_game_set_origin() links it to a store.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"

#define A (__pin_abi)
#define LEGACY_ACCOUNT "pinstant/account.json"

struct pstore {
    char id[40], name[64], url[128];
    int  enabled;
    int64_t added;
    char token[128], username[64], display[64];
    char *extra;                    // unknown members, raw "k":v,"k2":v2
};

static struct pstore st[PINSYS_MAX_STORES];
static int n_st, active, file_ok;
static uint32_t st_gen = 1;
#define SYS_STORES "stores.json"        // PIN_ROOT_SYSTEM
static int loc;                          // PINSYS_STORES_* where the list lives
static int pending;                      // 1: not loaded from a file yet, retry in pinsys_poll
static uint64_t pending_t;
static char load_url[128];               // pinsys_init()'s server, for a later load

static int64_t now_s(void) { int64_t us = 0; A->time_utc(&us); return us > 0 ? us / 1000000 : 0; }

static void norm_url(char *out, size_t cap, const char *url)
{
    snprintf(out, cap, "%s", url ? url : "");
    size_t n = strlen(out);
    while (n && out[n - 1] == '/') out[--n] = 0;
}

static int url_ok(const char *u)          // http://host[:port] or https:// (needs pin_http_enable_pinsys)
{
    size_t k = !strncmp(u, "http://", 7) ? 7 : !strncmp(u, "https://", 8) ? 8 : 0;
    if (!k || strlen(u) <= k || strlen(u) > 120) return 0;
    for (const char *p = u; *p; p++) if ((unsigned char)*p <= ' ' || *p == '"' || *p == '\\') return 0;
    return 1;
}

// A listed bridge: "bridge://<package id>". Never typed by the user: the
// entry is made when a bridge package is installed (pinsys_bridge.c).
static int any_url_ok(const char *u) { return url_ok(u) || pinsys_bridge_url_id(u) != 0; }

static void apply_active(void)
{
    struct pstore *s = &st[active];
    snprintf(pinsys_server, sizeof pinsys_server, "%s", s->url);
    snprintf(pinsys_token, sizeof pinsys_token, "%s", s->token);
    snprintf(pinsys_user, sizeof pinsys_user, "%s", s->display[0] ? s->display : s->username);
}

// ------------------------------------------------------------ file
static int save(void)
{
    size_t cap = 512, o = 0;
    for (int i = 0; i < n_st; i++) cap += 1024 + (st[i].extra ? strlen(st[i].extra) : 0);
    char *out = malloc(cap);
    if (!out) return PIN_E_NOMEM;
#define OUT(...) do { int k_ = snprintf(out + o, cap - o, __VA_ARGS__); if (k_ > 0) o += (size_t)k_ < cap - o ? (size_t)k_ : cap - o - 1; } while (0)
    OUT("[");
    for (int i = 0; i < n_st; i++) {
        struct pstore *s = &st[i];
        char e1[96], e2[140], e3[280];
        json_escape(e1, sizeof e1, s->id);
        json_escape(e2, sizeof e2, s->name);
        json_escape(e3, sizeof e3, s->url);
        OUT("%s\n {\"id\":%s,\"name\":%s,\"url\":%s,\"enabled\":%s,\"added\":%lld,\"account\":", i ? "," : "", e1, e2, e3,
            s->enabled ? "true" : "false", (long long)s->added);
        if (s->token[0]) {
            char u[140], d[140], tk[280];
            json_escape(u, sizeof u, s->username);
            json_escape(d, sizeof d, s->display);
            json_escape(tk, sizeof tk, s->token);
            OUT("{\"username\":%s,\"display\":%s,\"token\":%s}", u, d, tk);
        } else OUT("null");
        if (s->extra && s->extra[0]) OUT(",%s", s->extra);
        OUT("}");
    }
    OUT("\n]\n");
#undef OUT
    int r = o >= cap - 1 ? PIN_E_NOMEM : loc == PINSYS_STORES_SYSTEM ? pinsys_write_file(PIN_ROOT_SYSTEM, SYS_STORES, out, o)
                                                              : pinsys_card_write(PINSYS_STORES_FILE, out, o);
    free(out);
    if (!r) { file_ok = 1; pending = 0; }
    st_gen++;
    return r;
}

// Mirror the default store's account to the legacy account.json.
static void save_legacy(void)
{
    struct pstore *s = &st[0];
    if (!s->token[0]) { A->fs_remove(PIN_ROOT_CARD, LEGACY_ACCOUNT); return; }
    char out[700], es[280], et[280], eu[140], ed[140];
    json_escape(es, sizeof es, s->url);
    json_escape(et, sizeof et, s->token);
    json_escape(eu, sizeof eu, s->username);
    json_escape(ed, sizeof ed, s->display);
    snprintf(out, sizeof out, "{\"server\":%s,\"token\":%s,\"username\":%s,\"display\":%s}\n", es, et, eu, ed);
    pinsys_card_write(LEGACY_ACCOUNT, out, strlen(out));
}

static void parse_account(struct pstore *s, const char *js, const json_tok_t *t, int n, int o)
{
    s->token[0] = s->username[0] = s->display[0] = 0;
    if (o < 0 || t[o].type != JSON_OBJ) return;
    json_get_str(js, t, n, o, "token", s->token, sizeof s->token);
    json_get_str(js, t, n, o, "username", s->username, sizeof s->username);
    json_get_str(js, t, n, o, "display", s->display, sizeof s->display);
}

// The system drive's stores.json is reachable (the file may not exist yet).
// Older kernels (no PIN_ROOT_SYSTEM): PIN_E_INVAL; no drive: PIN_E_GONE.
static int sys_reachable(void)
{
    struct pin_stat ps;
    int r = A->fs_stat(PIN_ROOT_SYSTEM, SYS_STORES, &ps);
    return r >= 0 || r == PIN_E_NOENT;
}
static int card_reachable(void)
{
    struct pin_stat ps;
    return A->fs_stat(PIN_ROOT_CARD, "pinstant", &ps) >= 0 && ps.type == PIN_FT_DIR;
}
// A file, or the <file>.pin-tmp an interrupted atomic write left behind.
static char *read_rec(uint32_t root, const char *path, size_t *len)
{
    char *js = pinsys_read_file(root, path, len);
    if (!js) {
        char tmp[160];
        snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
        js = pinsys_read_file(root, tmp, len);
        if (js && !*len) { free(js); js = 0; }
    }
    return js;
}

// The default store moved from the NAS to the public https address with the
// same store id and accounts (2026-12-06). Its old entry is rewritten (the
// sign-in kept); an entry with another id at the old address (the NAS as a
// dev store, added by hand) is left alone. A second entry for the public
// store is dropped, its sign-in kept if the first has none. 1 if changed.
static int migrate_moved_store(void)
{
    int moved = 0;
    for (int i = 0; i < n_st; i++) {
        struct pstore *s = &st[i];
        if (strcmp(s->url, PINSYS_MOVED_FROM_URL) || (s->id[0] && strcmp(s->id, PINSYS_MOVED_STORE_ID))) continue;
        snprintf(s->url, sizeof s->url, "%s", PINSYS_DEFAULT_STORE_URL);
        moved = 1;

    }
    for (int i = 0; i < n_st; i++)
        for (int j = i + 1; j < n_st; j++) {
            if (strcmp(st[i].url, st[j].url)) continue;
            if (!st[i].token[0] && st[j].token[0]) {
                memcpy(st[i].token, st[j].token, sizeof st[i].token);
                memcpy(st[i].username, st[j].username, sizeof st[i].username);
                memcpy(st[i].display, st[j].display, sizeof st[i].display);
            }
            if (!st[i].id[0]) memcpy(st[i].id, st[j].id, sizeof st[i].id);
            free(st[j].extra);
            memmove(&st[j], &st[j + 1], sizeof st[0] * (size_t)(n_st - j - 1));
            memset(&st[--n_st], 0, sizeof st[0]);
            if (active == j) active = i; else if (active > j) active--;
            j--;
            moved = 1;
        }
    return moved;
}

// Recovery-only build: restore opaque local bytes without immediately rewriting
// the NAS URL again. Normal application builds leave this at zero.
#ifndef PINSYS_DEFER_STORE_MIGRATION
#define PINSYS_DEFER_STORE_MIGRATION 0
#endif
static int migration_retry_without_rewrite;
static char *migration_retry_json;
static size_t migration_retry_len;
static int load(const char *default_url)
{
    int original_active = active;
    for (int i = 0; i < n_st; i++) free(st[i].extra);
    memset(st, 0, sizeof st);
    n_st = 0;
    file_ok = 0;
    size_t len = 0;
    char *js = 0;
    int migrate = 0;
    if (sys_reachable()) {
        loc = PINSYS_STORES_SYSTEM;
        js = read_rec(PIN_ROOT_SYSTEM, SYS_STORES, &len);
        if (!js && (js = read_rec(PIN_ROOT_CARD, PINSYS_STORES_FILE, &len)) != 0) migrate = 1;
        // nothing on the drive and the card not mounted (yet): it may still
        // hold the list to migrate, so don't write a fresh one yet
        pending = !js && !card_reachable();
    } else {
        js = read_rec(PIN_ROOT_CARD, PINSYS_STORES_FILE, &len);
        loc = card_reachable() ? PINSYS_STORES_CARD : PINSYS_STORES_NONE;
        pending = loc == PINSYS_STORES_NONE;
    }
    if (migration_retry_without_rewrite && migration_retry_json) {
        free(js);
        js = migration_retry_json;
        len = migration_retry_len;
        migration_retry_json = 0;
    }
    // Keep the pre-mutation bytes until persistence succeeds. A failed
    // replace may leave only the new .pin-tmp; rereading it is not rollback.
    char *original = js;
    size_t original_len = len;
    int had_file = js != 0;
    int max = js ? (int)(len / 2) + 64 : 0, n = -1;
    json_tok_t *t = js ? malloc(sizeof *t * (size_t)max) : 0;
    if (t) n = json_parse(js, len, t, max);
    if (n > 0 && t[0].type == JSON_ARR) {
        file_ok = 1;
        for (int i = 0; i < t[0].size && n_st < PINSYS_MAX_STORES; i++) {
            int o = json_arr_get(t, n, 0, i);
            if (o < 0 || t[o].type != JSON_OBJ) continue;
            struct pstore *s = &st[n_st];
            memset(s, 0, sizeof *s);
            char u[160] = "";
            json_get_str(js, t, n, o, "url", u, sizeof u);
            norm_url(s->url, sizeof s->url, u);
            if (!any_url_ok(s->url)) continue;
            json_get_str(js, t, n, o, "id", s->id, sizeof s->id);
            json_get_str(js, t, n, o, "name", s->name, sizeof s->name);
            int en = json_obj_get(js, t, n, o, "enabled"), b = 1;
            s->enabled = en < 0 || json_bool(js, &t[en], &b) ? 1 : b;
            json_get_int(js, t, n, o, "added", &s->added);
            parse_account(s, js, t, n, json_obj_get(js, t, n, o, "account"));
            // unknown members, kept verbatim
            size_t ecap = (size_t)(t[o].end - t[o].start) + 2, eo = 0;
            s->extra = malloc(ecap);
            if (s->extra) s->extra[0] = 0;
            for (int k = o + 1, m = 0; s->extra && m < t[o].size; m++) {
                int key = k, val = k + 1;
                static const char *const known[] = { "id", "name", "url", "enabled", "added", "account" };
                int kn = 0;
                for (int q = 0; q < 6; q++) kn |= json_streq(js, &t[key], known[q]);
                if (!kn) {
                    int ks = t[key].start - 1, ve = t[val].end + (t[val].type == JSON_STR ? 1 : 0);
                    eo += (size_t)snprintf(s->extra + eo, ecap - eo, "%s%.*s", eo ? "," : "", ve - ks, js + ks);
                }
                k = json_next(t, n, val);
            }
            n_st++;
        }
    }
    free(t);
    js = 0;
    // Existing card-only sign-ins stay compatible. The protected on-device
    // checkpoint lives on the system drive, so defer the rewrite until then.
    int moved = !PINSYS_DEFER_STORE_MIGRATION && loc == PINSYS_STORES_SYSTEM &&
                !migration_retry_without_rewrite && migrate_moved_store();
    if (moved) file_ok = 0;            // written back below
    if (!n_st) {                                       // missing / unreadable: the default store
        struct pstore *s = &st[0];
        memset(s, 0, sizeof *s);
        norm_url(s->url, sizeof s->url, default_url && url_ok(default_url) ? default_url : PINSYS_DEFAULT_STORE_URL);
        snprintf(s->name, sizeof s->name, "Pinstant Store");
        s->enabled = 1;
        s->added = now_s();
        n_st = 1;
        file_ok = 0;
    }
    // the pre-7a account file (the default store's mirror): adopt it when
    // the default store has no account. A sign-out removes the mirror (and
    // revokes the token at the server), so a mirror that is still there
    // means the console never signed out - e.g. a list that was rewritten
    // without its account by an older shell ("sign-in forgotten on reboot").
    // A stale mirror left by a sign-out without a card is rejected by the
    // server (401) and cleared on the first call.
    if (!st[0].token[0] && loc == PINSYS_STORES_SYSTEM && had_file && !card_reachable())
        pending = 1;                                   // the card may still hold the mirror: look again when it appears
    else if (!st[0].token[0]) {
        js = pinsys_card_read(LEGACY_ACCOUNT, &len);
        if (js) {
            json_tok_t tt[64];
            int nn = json_parse(js, len, tt, 64);
            char su[160] = "", sn[128] = "";
            if (nn > 0 && tt[0].type == JSON_OBJ) {
                json_get_str(js, tt, nn, 0, "server", su, sizeof su);
                norm_url(sn, sizeof sn, su);
                if (!su[0] || !strcmp(sn, st[0].url) ||       // same store (old files had no server) ...
                    (!strcmp(sn, PINSYS_MOVED_FROM_URL) && !strcmp(st[0].url, PINSYS_DEFAULT_STORE_URL))) {   // ... or moved
                    parse_account(&st[0], js, tt, nn, 0);
                    if (st[0].token[0] && had_file) file_ok = 0;   // write the account back to the list
                }
            }
            free(js);
        }
    }
    // create the file (system drive, or a Pinstant card); migrate the card's
    if (migrate) file_ok = 0;
    if (!file_ok && !pending && loc != PINSYS_STORES_NONE && !migration_retry_without_rewrite) {
        int saved = save();
        if (saved && moved) {
            // The kernel refused its protected pre-write snapshot, or the
            // atomic write failed. Reload the unchanged source without a
            // second rewrite: a failed migration must not select its new URL.
            pin_logl(PIN_LOG_WARN, "pinsys: store migration deferred (%d)", saved);
            active = original_active;
            migration_retry_without_rewrite = 1;
            migration_retry_json = original;
            migration_retry_len = original_len;
            int result = load(default_url);
            migration_retry_without_rewrite = 0;
            return result;
        }
        if (!saved && moved) pin_logl(PIN_LOG_INFO, "pinsys: store migration persisted (sign-ins kept)");
        if (!saved && migrate) pin_logl(PIN_LOG_INFO, "pinsys: stores.json moved to the system drive (sign-ins kept)");
    }
    free(original);
    if (active >= n_st) active = 0;
    apply_active();
    st_gen++;
    return n_st;
}

void pinsys_account_load(void)
{
    active = 0;
    snprintf(load_url, sizeof load_url, "%s", pinsys_server);
    load(load_url);
}

int pinsys_stores_location(void) { return loc; }

// pinsys_poll(): the list could not be read at pinsys_init() (card not
// mounted yet / no system drive yet): load it once a place appears. Only
// while nothing was saved meanwhile (pending is cleared by save()).
void pinsys_stores_poll(void)
{
    if (!pending) return;
    uint64_t now = A->time_us();
    if (pending_t && now - pending_t < 1000000) return;
    pending_t = now;
    int sys = sys_reachable(), card = card_reachable();
    if (loc == PINSYS_STORES_SYSTEM ? !card : !sys && !card) return;
    char keep[128];
    snprintf(keep, sizeof keep, "%s", st[active].url);
    load(load_url);
    int k = pinsys_store_find(0, keep);
    if (k >= 0) pinsys_store_use(k);
}

// ------------------------------------------------------------ list
uint32_t pinsys_stores_generation(void) { return st_gen; }
int pinsys_store_count(void) { return n_st; }
int pinsys_store_active(void) { return active; }

int pinsys_store_get(int i, struct pinsys_store *o)
{
    if (i < 0 || i >= n_st || !o) return PIN_E_INVAL;
    memset(o, 0, sizeof *o);
    struct pstore *s = &st[i];
    memcpy(o->id, s->id, sizeof o->id);
    memcpy(o->name, s->name, sizeof o->name);
    memcpy(o->url, s->url, sizeof o->url);
    o->enabled = s->enabled;
    o->is_default = i == 0;
    o->added = s->added;
    o->signed_in = s->token[0] != 0;
    snprintf(o->user_name, sizeof o->user_name, "%s", s->display[0] ? s->display : s->username);
    return 0;
}

int pinsys_store_find(const char *store_id, const char *url)
{
    if (store_id && store_id[0])
        for (int i = 0; i < n_st; i++) if (st[i].id[0] && !strcmp(st[i].id, store_id)) return i;
    if (url && url[0]) {
        char u[128];
        norm_url(u, sizeof u, url);
        for (int i = 0; i < n_st; i++) if (!strcmp(st[i].url, u)) return i;
    }
    return -1;
}

int pinsys_store_use(int i)
{
    if (i < 0 || i >= n_st) return PIN_E_INVAL;
    active = i;
    apply_active();
    return 0;
}

const char *pinsys_store_url(int i) { return i >= 0 && i < n_st ? st[i].url : ""; }
const char *pinsys_store_token(int i) { return i >= 0 && i < n_st ? st[i].token : ""; }

// ------------------------------------------------------------ identity
int pinsys_store_identity_parse(const char *js, size_t len, struct pinsys_store_identity *o)
{
    memset(o, 0, sizeof *o);
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int n = t ? json_parse(js, len, t, max) : -1, r = PINSYS_E_FORMAT;
    if (n > 0 && t[0].type == JSON_OBJ && json_get_str(js, t, n, 0, "store_id", o->store_id, sizeof o->store_id) == 0 &&
        o->store_id[0]) {
        int64_t v = 0;
        json_get_str(js, t, n, 0, "name", o->name, sizeof o->name);
        json_get_str(js, t, n, 0, "description", o->description, sizeof o->description);
        json_get_str(js, t, n, 0, "url", o->url, sizeof o->url);
        json_get_str(js, t, n, 0, "terms_url", o->terms_url, sizeof o->terms_url);
        json_get_str(js, t, n, 0, "icon", o->icon_url, sizeof o->icon_url);
        if (!json_get_int(js, t, n, 0, "api_version", &v)) o->api_version = (int)v;
        int op = json_obj_get(js, t, n, 0, "operator");
        if (op >= 0 && t[op].type == JSON_OBJ) json_get_str(js, t, n, op, "name", o->operator_name, sizeof o->operator_name);
        else json_get_str(js, t, n, 0, "operator", o->operator_name, sizeof o->operator_name);
        int fa = json_obj_get(js, t, n, 0, "features");
        for (int k = 0; fa >= 0 && t[fa].type == JSON_ARR && k < t[fa].size && o->n_features < 8; k++) {
            int e = json_arr_get(t, n, fa, k);
            if (e >= 0 && json_str(js, &t[e], o->features[o->n_features], sizeof o->features[0]) > 0) o->n_features++;
        }
        if (!o->name[0]) snprintf(o->name, sizeof o->name, "%s", o->store_id);
        r = 0;
    }
    free(t);
    return r;
}

int pinsys_store_fetch_identity(const char *url, struct pinsys_store_identity *o)
{
    char u[128], full[200], *js = 0;
    size_t len = 0;
    norm_url(u, sizeof u, url);
    if (!strncmp(u, "bridge:", 7)) return pinsys_fail(PIN_E_INVAL, "a bridge is added by installing it, not by its address");
    if (!url_ok(u)) return pinsys_fail(PIN_E_INVAL, "a store address looks like https://host or http://host:port");
    snprintf(full, sizeof full, "%s/api/v1/store", u);
    int stc = pinsys_api("GET", full, 0, 0, &js, &len);
    if (stc != 200) {
        free(js);
        return stc < 0 ? pinsys_fail(stc, "cannot reach %s", u) : pinsys_fail(PINSYS_E_STATUS, "%s is not a Pinstant store (HTTP %d)", u, stc);
    }
    int r = pinsys_store_identity_parse(js, len, o);
    free(js);
    return r ? pinsys_fail(r, "%s: no store identity", u) : 0;
}

// Fill in the store_id (and an empty name) once a store answers.
int pinsys_store_set_identity(int i, const struct pinsys_store_identity *id)
{
    if (i < 0 || i >= n_st || !id->store_id[0]) return PIN_E_INVAL;
    struct pstore *s = &st[i];
    int ch = 0;
    for (int k = 0; k < n_st; k++)
        if (k != i && st[k].id[0] && !strcmp(st[k].id, id->store_id)) return pinsys_fail(PINSYS_E_STORE, "store %s is listed twice", id->store_id);
    if (strcmp(s->id, id->store_id)) { snprintf(s->id, sizeof s->id, "%s", id->store_id); ch = 1; }
    if (!s->name[0] && id->name[0]) { snprintf(s->name, sizeof s->name, "%s", id->name); ch = 1; }
    return ch ? save() : 0;
}

int pinsys_store_refresh(int i)
{
    struct pinsys_store_identity id;
    if (i < 0 || i >= n_st) return PIN_E_INVAL;
    int r = pinsys_store_fetch_identity(st[i].url, &id);
    return r ? r : pinsys_store_set_identity(i, &id);
}

// ------------------------------------------------------------ edit
int pinsys_store_add(const char *url, const char *name)
{
    char u[128];
    norm_url(u, sizeof u, url);
    if (!url_ok(u)) return pinsys_fail(PIN_E_INVAL, "a store address looks like https://host or http://host:port");
    if (pinsys_store_find(0, u) >= 0) return pinsys_fail(PINSYS_E_STORE, "%s is already in the list", u);
    if (n_st >= PINSYS_MAX_STORES) return pinsys_fail(PINSYS_E_STORE, "too many stores");
    struct pinsys_store_identity id;
    int r = pinsys_store_fetch_identity(u, &id);
    return r ? r : pinsys_store_add_known(u, name, &id);
}

// Add with an identity fetched before (libpinshell fetches it async).
int pinsys_store_add_known(const char *url, const char *name, const struct pinsys_store_identity *idp)
{
    char u[128];
    struct pinsys_store_identity id = *idp;
    int r;
    norm_url(u, sizeof u, url);
    if (!url_ok(u)) return pinsys_fail(PIN_E_INVAL, "a store address looks like https://host or http://host:port");
    if (pinsys_store_find(0, u) >= 0) return pinsys_fail(PINSYS_E_STORE, "%s is already in the list", u);
    if (n_st >= PINSYS_MAX_STORES) return pinsys_fail(PINSYS_E_STORE, "too many stores");
    int dup = pinsys_store_find(id.store_id, 0);
    if (dup >= 0) return pinsys_fail(PINSYS_E_STORE, "this store is already in the list (as %s)", st[dup].name);
    struct pstore *s = &st[n_st];
    memset(s, 0, sizeof *s);
    snprintf(s->id, sizeof s->id, "%s", id.store_id);
    snprintf(s->name, sizeof s->name, "%s", name && name[0] ? name : id.name);
    memcpy(s->url, u, sizeof s->url);
    s->enabled = 1;
    s->added = now_s();
    n_st++;
    r = save();
    if (r) { n_st--; return pinsys_fail(r, "cannot write " PINSYS_STORES_FILE); }
    return n_st - 1;
}

// The entry of an installed bridge (pinsys_bridge_installed). Returns the index.
int pinsys_store_add_bridge(const char *url, const struct pinsys_store_identity *id)
{
    if (!pinsys_bridge_url_id(url) || !id->store_id[0]) return PIN_E_INVAL;
    if (pinsys_store_find(0, url) >= 0 || pinsys_store_find(id->store_id, 0) >= 0) return pinsys_fail(PINSYS_E_STORE, "%s is already in the list", url);
    if (n_st >= PINSYS_MAX_STORES) return pinsys_fail(PINSYS_E_STORE, "too many stores");
    struct pstore *s = &st[n_st];
    memset(s, 0, sizeof *s);
    snprintf(s->id, sizeof s->id, "%s", id->store_id);
    snprintf(s->name, sizeof s->name, "%s", id->name);
    snprintf(s->url, sizeof s->url, "%s", url);
    s->enabled = 1;
    s->added = now_s();
    n_st++;
    int r = save();
    if (r) { n_st--; return pinsys_fail(r, "cannot write " PINSYS_STORES_FILE); }
    return n_st - 1;
}

int pinsys_store_remove(int i)
{
    if (i <= 0 || i >= n_st) return pinsys_fail(PINSYS_E_STORE, i == 0 ? "the default store cannot be removed (disable it)" : "no such store");
    free(st[i].extra);
    memmove(&st[i], &st[i + 1], sizeof *st * (size_t)(n_st - i - 1));
    n_st--;
    memset(&st[n_st], 0, sizeof st[0]);
    if (active == i) active = 0;
    else if (active > i) active--;
    apply_active();
    return save();
}

int pinsys_store_set_enabled(int i, int on)
{
    if (i < 0 || i >= n_st) return PIN_E_INVAL;
    st[i].enabled = !!on;
    return save();
}

int pinsys_store_rename(int i, const char *name)
{
    if (i < 0 || i >= n_st || !name || !name[0]) return PIN_E_INVAL;
    snprintf(st[i].name, sizeof st[i].name, "%s", name);
    return save();
}

// ------------------------------------------------------------ accounts (per store)
int pinsys_store_set_account(int i, const char *token, const char *username, const char *display)
{
    if (i < 0 || i >= n_st) return PIN_E_INVAL;
    struct pstore *s = &st[i];
    snprintf(s->token, sizeof s->token, "%s", token ? token : "");
    snprintf(s->username, sizeof s->username, "%s", username ? username : "");
    snprintf(s->display, sizeof s->display, "%s", display ? display : "");
    int r = save();
    if (i == 0) save_legacy();
    if (i == active) apply_active();
    return r;
}

int pinsys_store_signed_in(int i) { return i >= 0 && i < n_st && st[i].token[0]; }

int pinsys_store_signout(int i)
{
    if (i < 0 || i >= n_st) return PIN_E_INVAL;
    int was = active;
    pinsys_store_use(i);
    int r = pinsys_signout();
    pinsys_store_use(was < n_st ? was : 0);
    return r;
}

// ------------------------------------------------------------ origins
static void origin_path(char *p, size_t cap, const char *id) { snprintf(p, cap, PINSYS_GAMES "/%s.origin.json", id); }

int pinsys_game_origin_info(const char *id, char store_id[40], char url[128])
{
    if (store_id) store_id[0] = 0;
    if (url) url[0] = 0;
    char p[120];
    size_t len;
    origin_path(p, sizeof p, id);
    char *js = pinsys_card_read(p, &len);
    int rec = 0;
    if (js) {
        json_tok_t t[32];
        int n = json_parse(js, len, t, 32);
        char sid[40] = "", u[160] = "";
        if (n > 0 && t[0].type == JSON_OBJ) {
            json_get_str(js, t, n, 0, "store_id", sid, sizeof sid);
            json_get_str(js, t, n, 0, "url", u, sizeof u);
            rec = sid[0] || u[0];
            if (store_id) snprintf(store_id, 40, "%s", sid);
            if (url) norm_url(url, 128, u);
        }
        free(js);
    }
    return rec ? 0 : 1;                                // 1 = sideloaded
}

int pinsys_game_origin(const char *id)
{
    char sid[40], u[128];
    if (pinsys_game_origin_info(id, sid, u) == 1) return PINSYS_ORIGIN_SIDELOADED;
    int i = pinsys_store_find(sid, u);
    return i < 0 ? PINSYS_ORIGIN_GONE : i;
}

int pinsys_game_set_origin(const char *id, int i)
{
    if (i < 0 || i >= n_st || !id || !id[0]) return PIN_E_INVAL;
    char p[120], out[400], e1[96], e2[280];
    origin_path(p, sizeof p, id);
    json_escape(e1, sizeof e1, st[i].id);
    json_escape(e2, sizeof e2, st[i].url);
    snprintf(out, sizeof out, "{\"store_id\":%s,\"url\":%s}\n", e1, e2);
    return pinsys_card_write(p, out, strlen(out));
}

void pinsys_game_clear_origin(const char *id)
{
    char p[120];
    origin_path(p, sizeof p, id);
    A->fs_remove(PIN_ROOT_CARD, p);
}

// Select the origin store of an installed game (for updates / save sync).
// Returns the previously active store index (to restore) or < 0.
int pinsys_enter_origin(const char *id)
{
    int i = pinsys_game_origin(id), was = active;
    if (i == PINSYS_ORIGIN_SIDELOADED)
        return pinsys_fail(PINSYS_E_STORE, "%s is sideloaded: link it to a store first (no updates or save sync)", id);
    if (i < 0) {
        char sid[40], u[128];
        pinsys_game_origin_info(id, sid, u);
        return pinsys_fail(PINSYS_E_STORE, "%s comes from a store that is no longer in the list (%s)", id, u);
    }
    if (!st[i].enabled) return pinsys_fail(PINSYS_E_STORE, "%s comes from %s, which is disabled", id, st[i].name);
    pinsys_store_use(i);
    return was;
}
