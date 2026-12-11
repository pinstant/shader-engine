// pinsys_account.c - libpinsys: device-code sign-in (marketplace-api.md
// "Console sign-in") and cloud save sync (PLATFORM_PLAN.md section 8).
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
#define ACCOUNT_FILE "pinstant/account.json"

// ------------------------------------------------------------ account
// Per store since 7a (pinsys_stores.c); these act on the active store.
int pinsys_signed_in(void) { return pinsys_token[0] != 0; }
const char *pinsys_user_name(void) { return pinsys_user; }

int pinsys_signin_start(const char *client_name, struct pinsys_signin *s)
{
    char body[200], name[96], *js = 0;
    size_t len;
    json_escape(name, sizeof name, client_name ? client_name : "Pinstant console");
    snprintf(body, sizeof body, "{\"client_name\":%s}", name);
    int st = pinsys_api("POST", "/api/v1/auth/device", body, 0, &js, &len);
    if (st != 200) { free(js); return st < 0 ? st : pinsys_fail(PINSYS_E_STATUS, "sign-in: HTTP %d", st); }
    json_tok_t t[64];
    int n = json_parse(js, len, t, 64), r = 0;
    int64_t iv = 5, ex = 600;
    memset(s, 0, sizeof *s);
    if (n <= 0 || json_get_str(js, t, n, 0, "device_code", s->device_code, sizeof s->device_code) < 0 ||
        json_get_str(js, t, n, 0, "user_code", s->user_code, sizeof s->user_code) < 0)
        r = pinsys_fail(PINSYS_E_FORMAT, "sign-in: bad reply");
    else {
        json_get_str(js, t, n, 0, "verification_url", s->verification_url, sizeof s->verification_url);
        json_get_str(js, t, n, 0, "verification_url_complete", s->verification_url_complete,
                     sizeof s->verification_url_complete);
        json_get_int(js, t, n, 0, "interval", &iv);
        json_get_int(js, t, n, 0, "expires_in", &ex);
        s->interval_s = (int)iv;
        s->expires_in_s = (int)ex;
    }
    free(js);
    return r;
}

int pinsys_signin_poll(struct pinsys_signin *s)
{
    char body[160], *js = 0;
    size_t len;
    snprintf(body, sizeof body, "{\"device_code\":\"%s\"}", s->device_code);
    int st = pinsys_api("POST", "/api/v1/auth/token", body, 0, &js, &len);
    if (st < 0) { free(js); return st; }
    json_tok_t t[96];
    int n = json_parse(js, len, t, 96), r;
    char err[48] = "";
    if (st == 200 && n > 0) {
        char tok[128], disp[64] = "", user[64] = "";
        int u = json_obj_get(js, t, n, 0, "user");
        if (json_get_str(js, t, n, 0, "access_token", tok, sizeof tok) < 0) { free(js); return pinsys_fail(PINSYS_E_FORMAT, "sign-in: no token"); }
        if (u >= 0) {
            json_get_str(js, t, n, u, "display", disp, sizeof disp);
            json_get_str(js, t, n, u, "username", user, sizeof user);
        }
        r = pinsys_store_set_account(pinsys_store_active(), tok, user, disp[0] ? disp : user);
    } else {
        if (n > 0) json_get_str(js, t, n, 0, "error", err, sizeof err);
        if (!strcmp(err, "authorization_pending")) r = PINSYS_E_PENDING;
        else if (!strcmp(err, "slow_down")) {
            int64_t iv = s->interval_s + 5;
            json_get_int(js, t, n, 0, "interval", &iv);
            s->interval_s = (int)iv;
            r = PINSYS_E_PENDING;
        } else r = pinsys_fail(PINSYS_E_DENIED, "sign-in: %s", err[0] ? err : "failed");
    }
    free(js);
    return r;
}

int pinsys_signout(void)
{
    if (pinsys_token[0]) { char *js = 0; pinsys_api("POST", "/api/v1/auth/logout", "{}", 1, &js, 0); free(js); }
    pinsys_store_set_account(pinsys_store_active(), 0, 0, 0);   // installed games stay playable
    return 0;
}

// ------------------------------------------------------------ save sync (section 8)
struct sfile {
    char path[244];
    // local
    int have_local; char lsha[65]; int64_t lmod;
    // base (.sync.json): server state we last agreed with
    int have_base; int64_t brev; char bsha[65];
    // server
    int have_srv; int64_t srev; char ssha[65]; int64_t smod; int sdel;
};

struct sset { struct sfile *f; int n, cap; };

static struct sfile *sget(struct sset *s, const char *path)
{
    for (int i = 0; i < s->n; i++) if (!strcmp(s->f[i].path, path)) return &s->f[i];
    if (s->n == s->cap) {
        int c = s->cap ? s->cap * 2 : 32;
        void *q = realloc(s->f, sizeof *s->f * (size_t)c);
        if (!q) return 0;
        s->f = q; s->cap = c;
    }
    struct sfile *f = &s->f[s->n++];
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    return f;
}

static int skip_name(const char *rel)
{
    size_t n = strlen(rel);
    // ".cache/" at the top of a save folder: derived data the program can rebuild (a driver's
    // pipeline cache). It stays on the console and goes when the program is uninstalled.
    if (!strncmp(rel, ".cache/", 7)) return 1;
    return !strcmp(rel, ".sync.json") || strstr(rel, ".conflict-") ||
           (n > 8 && !strcmp(rel + n - 8, ".pin-tmp")) || (n > 5 && !strcmp(rel + n - 5, ".part"));
}

static void scan_local(struct sset *s, const char *root, const char *rel)
{
    char dir[400];
    snprintf(dir, sizeof dir, "%s%s%s", root, rel[0] ? "/" : "", rel);
    int fd = A->fs_open(PIN_ROOT_CARD, dir, PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return;
    struct pin_dirent e;
    while (A->fs_readdir(fd, &e) == 1) {
        char sub[300], full[520];
        snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", e.name);
        if (e.type == PIN_FT_DIR) { scan_local(s, root, sub); continue; }
        if (skip_name(sub) || !pinsys_path_ok(sub)) continue;
        snprintf(full, sizeof full, "%s/%s", root, sub);
        struct sfile *f = sget(s, sub);
        struct pin_stat st;
        if (!f || pinsys_sha256_file(PIN_ROOT_CARD, full, f->lsha, 0) < 0) continue;
        f->have_local = 1;
        f->lmod = A->fs_stat(PIN_ROOT_CARD, full, &st) >= 0 && st.mtime_us ? st.mtime_us / 1000000 : 0;
    }
    A->fs_close(fd);
}

static void urlenc(char *out, size_t cap, const char *s)
{
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s && o + 4 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~/", c)) out[o++] = (char)c;
        else { out[o++] = '%'; out[o++] = hx[c >> 4]; out[o++] = hx[c & 15]; }
    }
    out[o] = 0;
}

static int64_t now_s(void) { int64_t us; A->time_utc(&us); return us / 1000000; }

static void write_state(const char *dir, struct sset *s)
{
    size_t cap = 64 + (size_t)s->n * 400, o = 0;
    char *b = malloc(cap);
    if (!b) return;
    o += (size_t)snprintf(b + o, cap - o, "{\"format\":1,\"files\":{");
    int first = 1;
    for (int i = 0; i < s->n; i++) {
        struct sfile *f = &s->f[i];
        if (!f->have_base) continue;
        char ep[500];
        json_escape(ep, sizeof ep, f->path);
        o += (size_t)snprintf(b + o, cap - o, "%s%s:{\"rev\":%lld,\"sha256\":\"%s\",\"modified\":%lld}",
                              first ? "" : ",", ep, (long long)f->brev, f->bsha, (long long)f->lmod);
        first = 0;
    }
    o += (size_t)snprintf(b + o, cap - o, "}}\n");
    char p[200];
    snprintf(p, sizeof p, "%s/.sync.json", dir);
    pinsys_card_write(p, b, o);
    free(b);
}

// ---- the sync as steps (pinsys_int.h): one rule set, two drivers ----
// pinsys_sync_saves (below) runs the steps with blocking requests;
// libpinshell (pin_shell_cloud_download) runs them on its async HTTP.
enum { ACT_PUT = 1, ACT_DEL, ACT_GET, ACT_RM, ACT_MV };
struct act { int kind, main; char path[440]; };   // main: its result decides the file's outcome

struct pinsys_ssync {
    char id[72], dir[120];
    struct sset s;
    int listed, list_ok, i, decided, ai, nact, agree_with, counts, pending, err, err_file, changed, fatal;
    struct act a[3];
};

static void act(struct pinsys_ssync *S, int kind, int main_, const char *path)
{
    struct act *x = &S->a[S->nact++];
    x->kind = kind; x->main = main_;
    snprintf(x->path, sizeof x->path, "%s", path ? path : "");
}

// What to do with file i (the rules of PLATFORM_PLAN.md section 8).
static void decide(struct pinsys_ssync *S)
{
    struct sfile *f = &S->s.f[S->i];
    char lp[400], cp[440];
    snprintf(lp, sizeof lp, "%s/%s", S->dir, f->path);
    S->nact = S->ai = 0;
    S->counts = 1;
    S->agree_with = -1;                             // -1: nothing to agree (no change)
    S->decided = 1;
    int srv_exists = f->have_srv && !f->sdel;
    int local_changed = f->have_local ? (!f->have_base || strcmp(f->lsha, f->bsha)) : f->have_base && f->bsha[0];
    int srv_changed = f->have_base ? (!f->have_srv || f->srev != f->brev) : srv_exists;
    if (!local_changed && !srv_changed) return;
    if (f->have_local && srv_exists && !strcmp(f->lsha, f->ssha)) { S->agree_with = 1; S->counts = 0; return; }   // same bytes
    if (local_changed && !srv_changed) {
        if (f->have_local) act(S, ACT_PUT, 1, lp);
        else if (srv_exists) act(S, ACT_DEL, 1, 0);
        S->agree_with = f->have_local;
    } else if (!local_changed && srv_changed) {
        if (srv_exists) act(S, ACT_GET, 1, lp);
        else act(S, ACT_RM, 0, lp);
        S->agree_with = srv_exists;
    } else {
        // both changed: newer "modified" wins on both sides; loser kept as .conflict-<t>
        int64_t lm = f->have_local ? f->lmod : 0, sm = srv_exists ? f->smod : 0;
        snprintf(cp, sizeof cp, "%s.conflict-%lld", lp, (long long)now_s());
        if (lm >= sm) {                             // local wins
            if (srv_exists) act(S, ACT_GET, 0, cp);
            if (f->have_local) act(S, ACT_PUT, 1, lp);
            else act(S, ACT_DEL, 1, 0);
            S->agree_with = f->have_local;
        } else {                                    // server wins
            if (f->have_local) act(S, ACT_MV, 0, lp);   // to cp
            if (srv_exists) act(S, ACT_GET, 1, lp);
            S->agree_with = srv_exists;
        }
    }
}

struct pinsys_ssync *pinsys_ssync_open(const char *id)
{
    struct pinsys_ssync *S = calloc(1, sizeof *S);
    if (!S) return 0;
    snprintf(S->id, sizeof S->id, "%s", id);
    snprintf(S->dir, sizeof S->dir, PINSYS_SAVES "/%s", id);
    // 1. base state
    char p[200]; size_t len;
    snprintf(p, sizeof p, "%s/.sync.json", S->dir);
    char *js = pinsys_card_read(p, &len);
    if (js) {
        int max = (int)(len / 2) + 32;
        json_tok_t *t = malloc(sizeof *t * (size_t)max);
        int n = t ? json_parse(js, len, t, max) : -1;
        int fo = n > 0 ? json_obj_get(js, t, n, 0, "files") : -1;
        if (fo >= 0) {
            int k = fo + 1;
            for (int i = 0; i < t[fo].size; i++) {
                char path[244];
                json_str(js, &t[k], path, sizeof path);
                int v = k + 1;
                struct sfile *f = pinsys_path_ok(path) ? sget(&S->s, path) : 0;
                if (f) {
                    f->have_base = 1;
                    json_get_int(js, t, n, v, "rev", &f->brev);
                    json_get_str(js, t, n, v, "sha256", f->bsha, sizeof f->bsha);
                }
                k = json_next(t, n, v);
            }
        }
        free(t); free(js);
    }
    // 2. local files
    scan_local(&S->s, S->dir, "");
    return S;
}

int pinsys_ssync_next(struct pinsys_ssync *S, struct pinsys_ssync_op *op)
{
    memset(op, 0, sizeof *op);
    if (S->fatal) return 0;
    if (!S->listed) {                               // 3. server state
        S->listed = 1;
        S->pending = -1;
        op->kind = PINSYS_SSYNC_LIST;
        snprintf(op->method, sizeof op->method, "GET");
        snprintf(op->path, sizeof op->path, "/api/v1/me/saves/%s", S->id);
        return 1;
    }
    for (; S->i < S->s.n; S->i++, S->decided = 0) { // 4. per file
        if (!S->decided) decide(S);
        struct sfile *f = &S->s.f[S->i];
        while (S->ai < S->nact) {
            struct act *x = &S->a[S->ai];
            if (x->kind == ACT_RM) { A->fs_remove(PIN_ROOT_CARD, x->path); S->ai++; continue; }
            if (x->kind == ACT_MV) {
                char cp[460];
                snprintf(cp, sizeof cp, "%s.conflict-%lld", x->path, (long long)now_s());
                A->fs_rename(PIN_ROOT_CARD, x->path, cp);
                S->ai++;
                continue;
            }
            char enc[400], iso[32];
            urlenc(enc, sizeof enc, f->path);
            snprintf(op->path, sizeof op->path, "/api/v1/me/saves/%s/%s", S->id, enc);
            op->index = S->i;
            op->count = S->s.n;
            if (x->kind == ACT_GET) {
                op->kind = PINSYS_SSYNC_GET;
                snprintf(op->method, sizeof op->method, "GET");
            } else if (x->kind == ACT_PUT) {
                op->kind = PINSYS_SSYNC_PUT;
                snprintf(op->method, sizeof op->method, "PUT");
                snprintf(op->card, sizeof op->card, "%s", x->path);
                clock_format_iso8601(f->lmod ? f->lmod : now_s(), iso);
                if (!f->have_srv || f->sdel) snprintf(op->headers, sizeof op->headers, "If-None-Match: *\r\nX-Modified: %s\r\n", iso);
                else snprintf(op->headers, sizeof op->headers, "If-Match: %lld\r\nX-Modified: %s\r\n", (long long)f->srev, iso);
            } else {
                op->kind = PINSYS_SSYNC_DELETE;
                snprintf(op->method, sizeof op->method, "DELETE");
                snprintf(op->headers, sizeof op->headers, "If-Match: %lld\r\n", (long long)f->srev);
            }
            S->pending = S->ai;
            return 1;
        }
        if (S->agree_with >= 0 && !S->err_file) {   // after a successful step both sides hold the server's state
            f->have_base = S->agree_with || !f->sdel;
            f->brev = f->srev;
            memcpy(f->bsha, f->sdel ? "" : f->ssha, f->sdel ? 1 : 65);
            S->changed += S->counts;
        }
        S->err_file = 0;
    }
    return 0;
}

void pinsys_ssync_result(struct pinsys_ssync *S, int status, const char *body, size_t len)
{
    if (S->pending < 0) {                           // the server's list
        if (status == 401) { S->err = pinsys_fail(PINSYS_E_AUTH, "token rejected; sign in again"); S->fatal = 1; return; }
        if (status != 200 && status != 404) {
            S->err = status < 0 ? status : pinsys_fail(PINSYS_E_STATUS, "saves list: HTTP %d", status);
            S->fatal = 1;
            return;
        }
        S->list_ok = 1;
        if (status != 200 || !body) return;
        int max = (int)(len / 2) + 32;
        json_tok_t *t = malloc(sizeof *t * (size_t)max);
        int n = t ? json_parse(body, len, t, max) : -1;
        int arr = n > 0 && t[0].type == JSON_ARR ? 0 : (n > 0 ? json_obj_get(body, t, n, 0, "files") : -1);
        for (int i = 0; arr >= 0 && i < t[arr].size; i++) {
            int o = json_arr_get(t, n, arr, i);
            char p[244], iso[40] = "";
            if (json_get_str(body, t, n, o, "path", p, sizeof p) < 0 || !pinsys_path_ok(p)) continue;
            struct sfile *f = sget(&S->s, p);
            if (!f) continue;
            f->have_srv = 1;
            json_get_int(body, t, n, o, "rev", &f->srev);
            json_get_str(body, t, n, o, "sha256", f->ssha, sizeof f->ssha);
            json_get_str(body, t, n, o, "modified", iso, sizeof iso);
            f->smod = clock_parse_iso8601(iso);
            int del = 0;
            int dt = json_obj_get(body, t, n, o, "deleted");
            if (dt >= 0) json_bool(body, &t[dt], &del);
            f->sdel = del;
        }
        free(t);
        return;
    }
    struct act *x = &S->a[S->pending];
    struct sfile *f = &S->s.f[S->i];
    S->ai = S->pending + 1;
    S->pending = -2;
    int e = 0;
    if (x->kind == ACT_GET) {
        if (status != 200) e = status < 0 ? status : pinsys_fail(PINSYS_E_STATUS, "save %s: HTTP %d", f->path, status);
        else {
            uint8_t h[32]; char hex[65];
            sha256(body ? body : "", len, h); sha256_hex(h, hex);
            if (strcmp(hex, f->ssha)) e = pinsys_fail(PINSYS_E_VERIFY, "save %s: sha256 differs", f->path);
            else e = pinsys_card_write(x->path, body ? body : "", len);
        }
    } else if (x->kind == ACT_PUT) {
        if (status == 200 || status == 201) {
            json_tok_t t[32];
            int n = body ? json_parse(body, len, t, 32) : -1;
            if (n <= 0 || json_get_int(body, t, n, 0, "rev", &f->srev) < 0) e = pinsys_fail(PINSYS_E_FORMAT, "save upload: bad reply");
            else { json_get_str(body, t, n, 0, "sha256", f->ssha, sizeof f->ssha); f->have_srv = 1; f->sdel = 0; }
        } else if (status == 412) e = pinsys_fail(PINSYS_E_CONFLICT, "save %s changed on the server meanwhile", f->path);
        else e = status < 0 ? status : pinsys_fail(PINSYS_E_STATUS, "save upload %s: HTTP %d", f->path, status);
    } else {                                        // DELETE
        if (status == 200) {
            json_tok_t t[16];
            int n = body ? json_parse(body, len, t, 16) : -1;
            if (n > 0) json_get_int(body, t, n, 0, "rev", &f->srev);
            f->sdel = 1;
        } else if (status == 412) e = PINSYS_E_CONFLICT;
        else e = status < 0 ? status : PINSYS_E_STATUS;
    }
    if (e && x->main) {
        S->err_file = 1;
        if (!S->err) S->err = e;
    }
}

int pinsys_ssync_close(struct pinsys_ssync *S)
{
    if (!S) return PIN_E_NOMEM;
    if (S->list_ok) write_state(S->dir, &S->s);
    int r = S->err && S->err != PINSYS_E_CONFLICT ? S->err : S->changed;
    free(S->s.f);
    free(S);
    return r;
}

// The blocking driver.
static int sync_saves(const char *id)
{
    if (!pinsys_token[0]) return pinsys_fail(PINSYS_E_AUTH, "not signed in");
    struct pinsys_ssync *S = pinsys_ssync_open(id);
    if (!S) return PIN_E_NOMEM;
    struct pinsys_ssync_op op;
    while (pinsys_ssync_next(S, &op)) {
        char *out = 0, *data = 0;
        size_t len = 0;
        int st;
        if (op.kind == PINSYS_SSYNC_LIST) {
            st = pinsys_api("GET", op.path, 0, 1, &out, &len);
        } else if (op.kind == PINSYS_SSYNC_GET) {
            st = pinsys_request("GET", op.path, 0, 0, 0, 0, 1, &out, &len, 0);
        } else if (op.kind == PINSYS_SSYNC_PUT) {
            data = pinsys_card_read(op.card, &len);
            st = data ? pinsys_request("PUT", op.path, op.headers, data, len, "application/octet-stream", 1, &out, 0, 0)
                      : PIN_E_IO;
            len = out ? strlen(out) : 0;
        } else {
            st = pinsys_request("DELETE", op.path, op.headers, 0, 0, 0, 1, &out, 0, 0);
            len = out ? strlen(out) : 0;
        }
        pinsys_ssync_result(S, st, out, len);
        free(out);
        free(data);
        pinsys_busy();
    }
    return pinsys_ssync_close(S);
}

// Saves sync with the game's origin store account (7a).
int pinsys_sync_saves(const char *id)
{
    int was = pinsys_enter_origin(id);
    if (was < 0) return was;
    int r = sync_saves(id);
    pinsys_store_use(was);
    return r;
}

int pinsys_sync_all(void)
{
    int fd = A->fs_open(PIN_ROOT_CARD, PINSYS_GAMES, PIN_O_READ | PIN_O_DIRECTORY);
    if (fd < 0) return 0;
    char ids[64][65];
    int n = 0;
    struct pin_dirent e;
    while (n < 64 && A->fs_readdir(fd, &e) == 1) {
        size_t l = strlen(e.name);
        if (e.type != PIN_FT_DIR || l >= 65) continue;
        if ((l > 4 && (!strcmp(e.name + l - 4, ".new") || !strcmp(e.name + l - 4, ".old"))) ||
            (l > 5 && !strcmp(e.name + l - 5, ".new2"))) continue;
        snprintf(ids[n++], 65, "%s", e.name);
    }
    A->fs_close(fd);
    int total = 0;
    for (int i = 0; i < n; i++) {
        if (pinsys_game_origin(ids[i]) == PINSYS_ORIGIN_SIDELOADED) continue;   // no store to sync with
        int r = pinsys_sync_saves(ids[i]);
        if (r > 0) total += r;                 // not signed in to one store: the others still sync
    }
    return total;
}
