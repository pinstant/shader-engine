// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_web.c - libpinshell: web store "Install on" / "Play on" (PLATFORM_PLAN
// 7b; pin_shell.h 0.9, PROPOSED by E for D). The console side of
// docs/marketplace-api.md "Remote install and launch", with the default
// store's device token:
//   POST /api/v1/console/hello {state, installed, dashboard, abi, can_switch}
//   GET  /api/v1/console/commands?wait=25     (long-poll)
//   POST /api/v1/console/commands/<id> {status, progress?, detail?}
// Each command's sig (HMAC-SHA256, key = hex sha256(device token)) and
// expiry are checked here; the shell gets each new command once
// (pin_shell_web_next), acts on it with its normal install / launch paths
// and reports (pin_shell_web_report). Everything runs on libpinsys'
// non-blocking HTTP client from pin_shell_poll(), on two request slots:
// the long-poll, and one for the hello and the reports (in order).
// The calls match src/ui's ui_web_t (next / report / cancelled / hello).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "pinshell_int.h"

#define WEB_WAIT_S     25              // long-poll hold asked of the store (it allows 0..30)
#define WEB_MAX_BODY   (256u << 10)
#define WEB_CMDS       16              // commands remembered (the store keeps at most 8 unfinished)
#define WEB_REPORTS    16

enum { K_NONE = 0, K_POLL, K_HELLO, K_REPORT };

struct slot {
    http_req r;                        // first: on_data/on_done get the slot back by cast
    int      kind, busy, done, err, status;
    char     url[400];
    char    *body;                     // request body (malloc'd)
    char    *buf;                      // response
    size_t   n, cap;
};

struct cmd {
    struct pin_web_cmd c;
    int handed;                        // given to the shell
    int finished;                      // a final status was queued (final_status)
    int final_status;
    int cancelled;                     // listed in "cancelled" (or expired)
    int seen;                          // in the latest commands list
};

struct rep {
    char id[40];
    int  status, progress;
    char detail[96];
};

static struct {
    int      on;
    struct pin_web_info i;
    struct slot p, q;                  // p: long-poll; q: hello + reports
    struct cmd cmds[WEB_CMDS];
    int      ncmd;
    char     drop[8][40];              // ids dropped (bad sig / expired): counted once
    int      ndrop, dropk;
    struct rep reps[WEB_REPORTS];
    int      nrep;
    int      hello_due;
    char     viewer_origin[64];        // private LAN address; never contains credentials
    uint64_t viewer_check_at;
    uint64_t poll_at, post_at;         // retry times (0 = now)
    uint32_t backoff_ms;
} W;

// ------------------------------------------------------------------ HMAC-SHA256
static void hmac_sha256(const void *key, size_t kn, const void *msg, size_t mn, uint8_t out[32])
{
    uint8_t k[64], pad[64], ih[32];
    memset(k, 0, sizeof k);
    if (kn > 64) sha256(key, kn, k); else memcpy(k, key, kn);
    sha256_ctx c;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
    sha256_init(&c); sha256_update(&c, pad, 64); sha256_update(&c, msg, mn); sha256_final(&c, ih);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    sha256_init(&c); sha256_update(&c, pad, 64); sha256_update(&c, ih, 32); sha256_final(&c, out);
}

// ------------------------------------------------------------------ HTTP slots
static int sl_data(http_req *r, const void *d, size_t n)
{
    struct slot *s = (struct slot *)r;
    if (s->n + n + 1 > s->cap) {
        size_t c = s->cap ? s->cap * 2 : 4096;
        while (c < s->n + n + 1) c *= 2;
        if (c > WEB_MAX_BODY) return -1;
        char *b = realloc(s->buf, c);
        if (!b) return -1;
        s->buf = b;
        s->cap = c;
    }
    memcpy(s->buf + s->n, d, n);
    s->n += n;
    s->buf[s->n] = 0;
    return 0;
}

static void sl_done(http_req *r, int err)
{
    struct slot *s = (struct slot *)r;
    s->done = 1;
    s->err = err;
    s->status = r->status;
}

static void sl_drop(struct slot *s)
{
    if (s->busy && !s->done) http_cancel(&s->r);
    free(s->buf);
    free(s->body);
    s->buf = s->body = 0;
    s->n = s->cap = 0;
    s->busy = s->done = 0;
    s->kind = K_NONE;
}

static int sl_go(struct slot *s, int kind, const char *method, const char *path, char *json, uint32_t timeout_ms)
{
    sl_drop(s);
    snprintf(s->url, sizeof s->url, "%s%s", pinsys_store_url(0), path);
    http_req_init(&s->r, method, s->url);
    s->r.bearer = pinsys_store_token(0);
    s->r.headers = pinsys_abi_header();
    if (json) {
        s->body = json;                              // owned from here
        s->r.body = json;
        s->r.body_len = strlen(json);
        s->r.content_type = "application/json";
    }
    s->r.on_data = sl_data;
    s->r.on_done = sl_done;
    s->r.timeout_ms = timeout_ms;
    s->r.max_retries = -1;                           // retried here, with backoff
    s->kind = kind;
    if (http_request(&s->r) != HTTP_OK) { free(s->body); s->body = 0; s->kind = K_NONE; return -1; }
    s->busy = 1;
    return 0;
}

static int parse(struct slot *s, json_tok_t **tp)
{
    *tp = 0;
    if (!s->buf || !s->n) return -1;
    int max = (int)(s->n / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return -1;
    int n = json_parse(s->buf, s->n, t, max);
    if (n <= 0 || t[0].type != JSON_OBJ) { free(t); return -1; }
    *tp = t;
    return n;
}

static void set_error(int status, const char *why)
{
    W.i.error_status = status;
    snprintf(W.i.error, sizeof W.i.error, "%s", why);
}

// Stop for good (until pin_shell_web_start): the store can't do this, or
// the token is not accepted.
static void unavailable(int status, const char *why)
{
    sl_drop(&W.p);
    sl_drop(&W.q);
    W.on = 0;
    W.i.state = PIN_WEB_UNAVAILABLE;
    set_error(status, why);
    psa_log("web: %s (HTTP %d)", why, status);
}

// Kernel log line on every state change (pin_log; "web: online" etc.).
static int logged_state = -1;
static void log_state(int st, int http)
{
    static const char *nm[] = { "off", "connecting", "online", "offline", "unavailable" };
    if (st == logged_state) return;
    logged_state = st;
    psa_log("web: %s (HTTP %d)", st >= 0 && st <= PIN_WEB_UNAVAILABLE ? nm[st] : "?", http);
}

static void retry_later(void)
{
    W.backoff_ms = W.backoff_ms ? W.backoff_ms * 2 : 2000;
    if (W.backoff_ms > 30000) W.backoff_ms = 30000;
    W.i.state = PIN_WEB_OFFLINE;
}

// ------------------------------------------------------------------ commands
static struct cmd *find_cmd(const char *id)
{
    for (int i = 0; i < W.ncmd; i++) if (!strcmp(W.cmds[i].c.id, id)) return &W.cmds[i];
    return 0;
}

// Raw text of a token (numbers as the store wrote them; "" for null).
static void tok_text(const char *js, const json_tok_t *t, char *out, size_t cap)
{
    out[0] = 0;
    if (t->type == JSON_NULL) return;
    if (t->type == JSON_STR) { json_str(js, t, out, cap); return; }
    size_t L = (size_t)(t->end - t->start);
    if (L >= cap) L = cap - 1;
    memcpy(out, js + t->start, L);
    out[L] = 0;
}

static int sig_ok(const char *id, const char *console, const char *action, const char *game,
                  const char *version, const char *expires, const char *sig)
{
    const char *tok = pinsys_store_token(0);
    uint8_t kd[32], mac[32];
    char key[65], hex[65], msg[512];
    sha256(tok, strlen(tok), kd);
    sha256_hex(kd, key);
    int n = snprintf(msg, sizeof msg, "pinstant-remote-v1\n%s\n%s\n%s\n%s\n%s\n%s", id, console, action, game, version, expires);
    if (n <= 0 || n >= (int)sizeof msg) return 0;
    hmac_sha256(key, 64, msg, (size_t)n, mac);
    sha256_hex(mac, hex);
    char s[72];
    snprintf(s, sizeof s, "%s", sig);
    for (char *p = s; *p; p++) if (*p >= 'A' && *p <= 'F') *p = (char)(*p - 'A' + 'a');
    return !strcmp(hex, s);
}

static void got_commands(void)
{
    json_tok_t *t;
    int n = parse(&W.p, &t);
    if (n <= 0) { free(t); return; }
    const char *js = W.p.buf;
    int64_t now = 0;
    if (json_get_int(js, t, n, 0, "server_time", &now) || now <= 0) now = pin_shell_time();
    for (int i = 0; i < W.ncmd; i++) W.cmds[i].seen = 0;
    int cl = json_obj_get(js, t, n, 0, "commands");
    for (int k = 0; cl >= 0 && t[cl].type == JSON_ARR && k < t[cl].size; k++) {
        int o = json_arr_get(t, n, cl, k);
        if (o < 0 || t[o].type != JSON_OBJ) continue;
        char id[40] = "", console[48] = "", action[16] = "", game[65] = "", ver[24] = "", exp[24] = "", sig[72] = "";
        int v;
        json_get_str(js, t, n, o, "id", id, sizeof id);
        // console is tokens.id: a JSON number at the store (signed as str(id)); take it as written
        if ((v = json_obj_get(js, t, n, o, "console")) >= 0) tok_text(js, &t[v], console, sizeof console);
        json_get_str(js, t, n, o, "action", action, sizeof action);
        json_get_str(js, t, n, o, "game_id", game, sizeof game);
        json_get_str(js, t, n, o, "sig", sig, sizeof sig);
        if ((v = json_obj_get(js, t, n, o, "version")) >= 0) tok_text(js, &t[v], ver, sizeof ver);
        if ((v = json_obj_get(js, t, n, o, "expires_ts")) >= 0) tok_text(js, &t[v], exp, sizeof exp);
        if (!id[0]) continue;
        struct cmd *c = find_cmd(id);
        if (c) { c->seen = 1; continue; }            // known: handed over once only
        int dropped = 0;
        for (int d = 0; d < W.ndrop && !dropped; d++) dropped = !strcmp(W.drop[d], id);
        if (dropped) continue;
        int64_t ex = strtoll(exp, 0, 10);
        int bad = !sig_ok(id, console, action, game, ver, exp, sig);
        if (bad || (ex && now && ex <= now)) {
            W.i.dropped++;
            snprintf(W.drop[W.dropk++ % 8], 40, "%s", id);
            if (W.ndrop < 8) W.ndrop++;
            if (bad) psa_log("web: command %s dropped: bad signature", id);
            continue;
        }
        int act = !strcmp(action, "install") ? PIN_WEB_INSTALL : !strcmp(action, "launch") ? PIN_WEB_LAUNCH : 0;
        if (W.ncmd >= WEB_CMDS) break;               // full: it comes again next poll
        c = &W.cmds[W.ncmd++];
        memset(c, 0, sizeof *c);
        c->seen = 1;
        snprintf(c->c.id, sizeof c->c.id, "%s", id);
        c->c.action = act;                            // 0: unknown (the shell reports failed)
        snprintf(c->c.game, sizeof c->c.game, "%s", game);
        json_get_str(js, t, n, o, "title", c->c.title, sizeof c->c.title);
        c->c.version = (int)strtol(ver, 0, 10);
        c->c.expires = ex;
        snprintf(W.i.console, sizeof W.i.console, "%s", console);
    }
    int cc = json_obj_get(js, t, n, 0, "cancelled");
    for (int k = 0; cc >= 0 && t[cc].type == JSON_ARR && k < t[cc].size; k++) {
        int o = json_arr_get(t, n, cc, k);
        char id[40];
        if (o < 0 || json_str(js, &t[o], id, sizeof id) < 0) continue;
        struct cmd *c = find_cmd(id);
        if (c) c->cancelled = 1;
    }
    free(t);
    // forget what the store no longer sends: finished, or cancelled and never
    // handed over (a handed one stays until the shell has seen it cancelled)
    for (int i = W.ncmd - 1; i >= 0; i--) {
        struct cmd *c = &W.cmds[i];
        int gone = !c->seen && (c->finished || (c->cancelled && !c->handed) || (c->c.expires && now && c->c.expires <= now - 3600));
        if (gone) W.cmds[i] = W.cmds[--W.ncmd];
        else if (!c->seen && !c->finished && c->c.expires && now && c->c.expires <= now) c->cancelled = 1;   // expired
    }
}

static void poll_go(void)
{
    char path[64];
    snprintf(path, sizeof path, "/api/v1/console/commands?wait=%d", WEB_WAIT_S);
    if (sl_go(&W.p, K_POLL, "GET", path, 0, (WEB_WAIT_S + 15) * 1000u) < 0) { retry_later(); W.poll_at = psa_now_ms() + W.backoff_ms; }
}

// ------------------------------------------------------------------ hello + reports
static char *hello_json(void)
{
    int na = pin_shell_app_count();
    size_t cap = 256 + (size_t)(na > 0 ? na : 0) * 100;
    char *b = malloc(cap);
    if (!b) return 0;
    uint32_t maj = 1, min = 0;
    pinsys_console_abi(&maj, &min);
    long dv = -1;
    struct pin_app_info a;
    size_t k = (size_t)snprintf(b, cap, "{\"state\":\"dashboard\",\"abi\":\"%u.%u\",\"can_switch\":true,\"viewer_origin\":\"%s\",\"installed\":[",
                                (unsigned)maj, (unsigned)min, W.viewer_origin);
    int first = 1;
    for (int i = 0; i < na && k < cap - 120; i++) {
        if (pin_shell_app_get(i, &a)) continue;
        if (!strcmp(a.type, "shell")) { if (!strcmp(a.id, psa_self_id())) dv = a.version; continue; }
        // The default store is told only about what was installed from it:
        // not games from other stores or from a bridge, not copied ones.
        if (pinsys_game_origin(a.id) != 0) continue;
        k += (size_t)snprintf(b + k, cap - k, "%s{\"id\":\"%s\",\"version\":%d}", first ? "" : ",", a.id, a.version);
        first = 0;
    }
    if (dv >= 0) snprintf(b + k, cap - k, "],\"dashboard\":\"%s@%ld\"}", psa_self_id(), dv);
    else snprintf(b + k, cap - k, "],\"dashboard\":\"%s\"}", psa_self_id());
    return b;
}

static int is_final(int st) { return st == PIN_WEB_INSTALLED || st == PIN_WEB_LAUNCHED || st == PIN_WEB_FAILED; }

static void post_next(void)
{
    if (W.q.busy || psa_now_ms() < W.post_at) return;
    if (W.hello_due) {
        char *js = hello_json();
        if (js && sl_go(&W.q, K_HELLO, "POST", "/api/v1/console/hello", js, 15000) == 0) { W.hello_due = 0; return; }
        if (!js) return;
        W.post_at = psa_now_ms() + 2000;
        return;
    }
    if (!W.nrep) return;
    static const char *nm[] = { "", "acknowledged", "downloading", "installed", "busy", "launched", "failed" };
    struct rep *r = &W.reps[0];
    char path[96], esc[200];
    snprintf(path, sizeof path, "/api/v1/console/commands/%s", r->id);
    json_escape(esc, sizeof esc, r->detail);
    char *js = malloc(320);
    if (!js) return;
    snprintf(js, 320, "{\"status\":\"%s\",\"progress\":%d,\"detail\":%s}", nm[r->status], r->progress, esc);
    if (sl_go(&W.q, K_REPORT, "POST", path, js, 15000) < 0) W.post_at = psa_now_ms() + 2000;
}

static void pop_report(void)
{
    if (!W.nrep) return;
    memmove(W.reps, W.reps + 1, sizeof W.reps[0] * (size_t)--W.nrep);
}

// ------------------------------------------------------------------ poll
void ps_web_poll(void)
{
    if (!W.on) return;
    uint64_t now = psa_now_ms();
    if (now >= W.viewer_check_at) {
        struct pin_remote_info remote;
        char origin[64] = "";
        pin_shell_remote(&remote);
        if (remote.enabled && remote.listening && remote.ip[0] && remote.port == 7800)
            snprintf(origin, sizeof origin, "http://%s:7800", remote.ip);
        if (strcmp(origin, W.viewer_origin)) {
            snprintf(W.viewer_origin, sizeof W.viewer_origin, "%s", origin);
            W.hello_due = 1;
        }
        W.viewer_check_at = now + 5000;
    }
    // the long-poll
    if (!W.p.busy) {
        if (now >= W.poll_at) poll_go();
    } else if (W.p.done) {
        int st = W.p.status, err = W.p.err;
        if (err != HTTP_OK || st >= 500 || st == 0) {
            sl_drop(&W.p); retry_later(); W.poll_at = now + W.backoff_ms;
            if (logged_state != PIN_WEB_OFFLINE) psa_log("web: poll failed (err %d, HTTP %d), retry in %u ms", err, st, (unsigned)W.backoff_ms);
        }
        else if (st == 401) { unavailable(401, "sign in to the store again"); return; }
        else if (st == 403) { unavailable(403, "this console's sign-in can't receive commands"); return; }
        else if (st == 404) { unavailable(404, "this store can't send commands to consoles"); return; }
        else if (st != 200) {
            sl_drop(&W.p); retry_later(); W.poll_at = now + W.backoff_ms;
            if (logged_state != PIN_WEB_OFFLINE) psa_log("web: poll answered HTTP %d, retry in %u ms", st, (unsigned)W.backoff_ms);
        }
        else {
            got_commands();
            sl_drop(&W.p);
            W.backoff_ms = 0;
            W.i.state = PIN_WEB_ONLINE;
            W.poll_at = 0;
            poll_go();                               // hold the next one at once
        }
    }
    // hello and reports, one at a time, in order
    if (W.q.busy && W.q.done) {
        int st = W.q.status, err = W.q.err, kind = W.q.kind;
        sl_drop(&W.q);
        if (kind == K_HELLO) psa_log("web: hello -> HTTP %d (err %d)", st, err);
        if (err != HTTP_OK || st == 0 || st >= 500 || st == 429) {   // try again (same one first)
            if (kind == K_HELLO) W.hello_due = 1;
            W.post_at = now + 2000;
        } else if (kind == K_HELLO) {
            if (st == 401 || st == 403 || st == 404) { unavailable(st, st == 404 ? "this store can't send commands to consoles" : "sign in to the store again"); return; }
        } else {
            pop_report();                            // 200, or 409 final / 404: nothing more to say
        }
    }
    post_next();
    if (W.on) log_state(W.i.state, W.p.status);
    W.i.pending = 0;
    for (int i = 0; i < W.ncmd; i++) if (!W.cmds[i].handed && !W.cmds[i].cancelled) W.i.pending++;
}

// ------------------------------------------------------------------ API
static int start_why;                  // last refusal logged (1 no store, 2 no token): once each
int pin_shell_web_start(void)
{
    ps_init();
    if (W.on) return 0;
    memset(&W.i, 0, sizeof W.i);
    if (!ps_net_online()) { W.i.state = PIN_WEB_OFFLINE; set_error(0, "no network"); }
    // Store 0 of stores.json (the first account). It is read at pinsys_init; if the
    // card / system drive wasn't readable yet, pinsys_poll retries every second, and
    // until then there is no token: the shell should call start again later.
    if (!pinsys_store_url(0)[0]) { W.i.state = PIN_WEB_UNAVAILABLE; set_error(0, "no store"); if (start_why != 1) psa_log("web: start: no store"); start_why = 1; return -1; }
    if (!pinsys_store_token(0)[0]) { W.i.state = PIN_WEB_UNAVAILABLE; set_error(401, "sign in to the store first"); if (start_why != 2) psa_log("web: start: no token for %s (not signed in, or stores.json not read yet)", pinsys_store_url(0)); start_why = 2; return -1; }
    start_why = 0;
    psa_log("web: start: %s%s", pinsys_store_url(0), W.i.state == PIN_WEB_OFFLINE ? " (no network yet)" : "");
    logged_state = -1;
    W.on = 1;
    if (W.i.state != PIN_WEB_OFFLINE) W.i.state = PIN_WEB_CONNECTING;
    W.hello_due = 1;
    W.viewer_check_at = 0;
    W.poll_at = W.post_at = 0;
    W.backoff_ms = 0;
    return 0;
}

void pin_shell_web_stop(void)
{
    sl_drop(&W.p);
    sl_drop(&W.q);
    W.on = 0;
    W.ncmd = W.nrep = W.ndrop = W.dropk = 0;
    W.hello_due = 0;
    memset(&W.i, 0, sizeof W.i);
}

void pin_shell_web_info(struct pin_web_info *out)
{
    if (!out) return;
    *out = W.i;
}

int pin_shell_web_next(struct pin_web_cmd *out)
{
    for (int i = 0; i < W.ncmd; i++) {
        struct cmd *c = &W.cmds[i];
        if (c->handed || c->cancelled || c->finished) continue;
        c->handed = 1;
        if (out) *out = c->c;
        return 1;
    }
    return 0;
}

int pin_shell_web_report(const char *id, int status, int progress, const char *detail)
{
    if (!id || !id[0] || strlen(id) >= 40 || status < PIN_WEB_ACK || status > PIN_WEB_FAILED) return -1;
    struct cmd *c = find_cmd(id);
    // One correction is allowed: FAILED after LAUNCHED (the game didn't
    // start: PIN_LAUNCH_APP_FAILED), also for a command this process never
    // saw (the dashboard restarted since; it kept the id). The store may
    // ignore it (409 final) until it accepts corrections.
    int correction = status == PIN_WEB_FAILED && (!c || (c->finished && c->final_status == PIN_WEB_LAUNCHED));
    // A late LAUNCHED by id after a restart: the launch went ahead but its
    // report didn't reach the store before the shell was unloaded (the
    // store takes it while the command is open, else 409 final / expired).
    int dropped = 0;                                 // never for one this session dropped (bad signature, expired)
    for (int d = 0; d < W.ndrop && !dropped; d++) dropped = !strcmp(W.drop[d], id);
    int late = !c && status == PIN_WEB_LAUNCHED && !dropped;
    if (!correction && !late && (!c || c->finished)) return -1;
    if (!W.on) return -1;
    if (c && is_final(status)) { c->finished = 1; c->final_status = status; }
    if (progress < 0) progress = 0;
    if (progress > 100) progress = 100;
    // a newer progress replaces a queued one for the same command (not the one on its way)
    int from = W.q.busy && W.q.kind == K_REPORT ? 1 : 0;
    for (int i = from; i < W.nrep; i++)
        if (!strcmp(W.reps[i].id, id) && W.reps[i].status == PIN_WEB_DOWNLOADING && status == PIN_WEB_DOWNLOADING) {
            W.reps[i].progress = progress;
            return 0;
        }
    if (W.nrep >= WEB_REPORTS) {                     // full: drop the oldest queued progress
        int k = -1;
        for (int i = from; i < W.nrep && k < 0; i++) if (W.reps[i].status == PIN_WEB_DOWNLOADING) k = i;
        if (k < 0) return -1;
        memmove(W.reps + k, W.reps + k + 1, sizeof W.reps[0] * (size_t)(W.nrep - k - 1));
        W.nrep--;
    }
    struct rep *r = &W.reps[W.nrep++];
    snprintf(r->id, sizeof r->id, "%s", id);
    r->status = status;
    r->progress = progress;
    snprintf(r->detail, sizeof r->detail, "%s", detail ? detail : "");
    return 0;
}

int pin_shell_web_cancelled(const char *id)
{
    struct cmd *c = id ? find_cmd(id) : 0;
    return c && c->cancelled && !c->finished;
}

void pin_shell_web_hello(void) { if (W.on) W.hello_due = 1; }

int pin_shell_web_flush(int max_ms)
{
    uint64_t end = psa_now_ms() + (uint64_t)(max_ms > 0 ? max_ms : 0);
    while (W.on && (W.nrep || W.q.busy)) {
        if (psa_now_ms() >= end) { psa_log("web: flush: %d report(s) not sent in %d ms", W.nrep, max_ms); return -1; }
        psa_yield();                                 // the console moves packets only at a pause point
        pin_shell_poll();
    }
    return 0;
}
