// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_send.c - libpinshell: send to console (PLATFORM_PLAN 7c). The
// console opens a one-time upload code at its default store, shows the
// link as a QR code, long-polls until the phone has uploaded, then
// downloads the converted file with its device token
// (docs/marketplace-api.md "Send to console"):
//   POST /api/v1/console/uploads {"kind":"background"}  -> {session, code, url, expires_in}
//   GET  /api/v1/console/uploads/<session>?wait=25      -> {status, expires_in, item}
//   GET  item.url (X-Sha256)                             -> the file
//   POST /api/v1/console/uploads/<session>/cancel
// Everything runs on libpinsys' non-blocking HTTP client from
// pin_shell_poll(); nothing blocks. Also the public image decoder
// (pin_shell_image_decode) over shell_image.c.

#define PIN_SHELL_PROPOSE_08 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "pinshell_int.h"

#define SEND_WAIT_S     25             // long-poll hold the store may use (it allows 0..30)
#define SEND_MAX_BODY   (24u << 20)    // a background is ~0.5 MB; uploads are at most 20 MB
#define SEND_RETRY_MS   2000           // after a network error while waiting

enum { R_NONE = 0, R_START, R_POLL, R_FILE, R_CANCEL };

static struct {
    struct pin_send_info i;
    char     session[64];
    char     file_url[320];
    char     sha[65];                  // announced (item.sha256, or X-Sha256)
    uint64_t expires_at;               // psa_now_ms() deadline
    uint64_t retry_at;
    int      store;
    // the request in flight (one at a time, plus a fire-and-forget cancel)
    int      rkind, rdone, rerr, rstatus, too_big;
    char     url[400];
    char     body[64];
    char    *buf;
    size_t   n, cap;
    http_req r;
    // cancel of an older session, sent on its own request slot
    int      c_busy;
    char     c_url[400];
    http_req c;
} S;

static void *take_buf;
static size_t take_len;

static void set_fail(int status, const char *why)
{
    S.i.state = PIN_SEND_FAILED;
    S.i.error_status = status;
    snprintf(S.i.error, sizeof S.i.error, "%s", why);
    psa_log("send: %s (HTTP %d)", why, status);
}

// ------------------------------------------------------------------ HTTP
static int s_data(http_req *r, const void *d, size_t n)
{
    (void)r;
    if (S.n + n + 1 > S.cap) {
        size_t c = S.cap ? S.cap * 2 : 8192;
        while (c < S.n + n + 1) c *= 2;
        if (c > SEND_MAX_BODY) { S.too_big = 1; return -1; }
        char *b = realloc(S.buf, c);
        if (!b) return -1;
        S.buf = b;
        S.cap = c;
    }
    memcpy(S.buf + S.n, d, n);
    S.n += n;
    S.buf[S.n] = 0;
    if (S.rkind == R_FILE && S.i.size > 0) {
        long p = (long)(S.n * 1000 / (size_t)S.i.size);
        S.i.progress = p > 1000 ? 1000 : (int)p;
    }
    return 0;
}

static int s_header(http_req *r, const char *name, const char *value)
{
    (void)r;
    static const char want[] = "x-sha256";
    if (S.rkind != R_FILE || S.sha[0]) return 0;
    for (int i = 0; i < (int)sizeof want; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != want[i]) return 0;
    }
    snprintf(S.sha, sizeof S.sha, "%s", value);
    return 0;
}

static void s_done(http_req *r, int err)
{
    S.rdone = 1;
    S.rerr = err;
    S.rstatus = r->status;
}

static void c_done(http_req *r, int err) { (void)r; (void)err; S.c_busy = 0; }

static void url_of(char *out, size_t cap, const char *path)
{
    if (!strncmp(path, "http://", 7) || !strncmp(path, "https://", 8)) snprintf(out, cap, "%s", path);
    else snprintf(out, cap, "%s%s", pinsys_store_url(S.store), path);
}

static void req_drop(void)
{
    if (S.rkind && !S.rdone) http_cancel(&S.r);
    free(S.buf);
    S.buf = 0;
    S.n = S.cap = 0;
    S.too_big = 0;
    S.rkind = R_NONE;
    S.rdone = 0;
}

static int req_go(int kind, const char *method, const char *path, const char *json, uint32_t timeout_ms)
{
    req_drop();
    url_of(S.url, sizeof S.url, path);
    http_req_init(&S.r, method, S.url);
    S.r.bearer = pinsys_store_token(S.store);
    S.r.headers = pinsys_abi_header();
    if (json) {
        snprintf(S.body, sizeof S.body, "%s", json);
        S.r.body = S.body;
        S.r.body_len = strlen(S.body);
        S.r.content_type = "application/json";
    }
    S.r.on_data = s_data;
    S.r.on_header = s_header;
    S.r.on_done = s_done;
    S.r.timeout_ms = timeout_ms;
    S.rkind = kind;
    if (http_request(&S.r) != HTTP_OK) { S.rkind = R_NONE; return -1; }
    return 0;
}

// The store forgets a code on its own after 10 minutes; tell it sooner
// when the player leaves (best effort, on a separate slot).
static void cancel_at_store(void)
{
    if (!S.session[0] || S.c_busy) return;
    char path[128];
    snprintf(path, sizeof path, "/api/v1/console/uploads/%s/cancel", S.session);
    url_of(S.c_url, sizeof S.c_url, path);
    http_req_init(&S.c, "POST", S.c_url);
    S.c.bearer = pinsys_store_token(S.store);
    S.c.body = "";
    S.c.body_len = 0;
    S.c.content_type = "application/json";
    S.c.on_done = c_done;
    S.c.timeout_ms = 10000;
    S.c.max_retries = -1;
    if (http_request(&S.c) == HTTP_OK) S.c_busy = 1;
}

static int parse(json_tok_t **tp)
{
    *tp = 0;
    if (!S.buf || !S.n) return -1;
    int max = (int)(S.n / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return -1;
    int n = json_parse(S.buf, S.n, t, max);
    if (n <= 0 || t[0].type != JSON_OBJ) { free(t); return -1; }
    *tp = t;
    return n;
}

static void store_error(const char *what)
{
    char why[96];
    json_tok_t *t;
    int n = parse(&t);
    char code[40] = "";
    if (n > 0) json_get_str(S.buf, t, n, 0, "error", code, sizeof code);
    free(t);
    if (S.rerr != HTTP_OK) snprintf(why, sizeof why, "%s: cannot reach the store (%d)", what, S.rerr);
    else if (S.rstatus == 401) snprintf(why, sizeof why, "%s: sign in again", what);
    else if (S.rstatus == 404) snprintf(why, sizeof why, "%s: this store cannot receive files", what);
    else if (S.rstatus == 429) snprintf(why, sizeof why, "%s: too many codes, try again in a few minutes", what);
    else if (code[0]) snprintf(why, sizeof why, "%s: %s", what, code);
    else snprintf(why, sizeof why, "%s: the store answered HTTP %d", what, S.rstatus);
    set_fail(S.rerr != HTTP_OK ? 0 : S.rstatus, why);
}

static void poll_go(void)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/console/uploads/%s?wait=%d", S.session, SEND_WAIT_S);
    if (req_go(R_POLL, "GET", path, 0, (SEND_WAIT_S + 15) * 1000u) < 0) S.retry_at = psa_now_ms() + SEND_RETRY_MS;
}

static void item_read(const char *js, json_tok_t *t, int n, int o)
{
    int64_t v;
    json_get_str(js, t, n, o, "id", S.i.file_id, sizeof S.i.file_id);
    json_get_str(js, t, n, o, "name", S.i.name, sizeof S.i.name);
    json_get_str(js, t, n, o, "mime", S.i.mime, sizeof S.i.mime);
    json_get_str(js, t, n, o, "fit", S.i.fit, sizeof S.i.fit);
    json_get_str(js, t, n, o, "sha256", S.sha, sizeof S.sha);
    json_get_str(js, t, n, o, "url", S.file_url, sizeof S.file_url);
    if (!json_get_int(js, t, n, o, "width", &v)) S.i.width = (int)v;
    if (!json_get_int(js, t, n, o, "height", &v)) S.i.height = (int)v;
    if (!json_get_int(js, t, n, o, "size", &v)) S.i.size = (int)v;
}

static void got_start(void)
{
    json_tok_t *t;
    int n = parse(&t);
    int64_t v = 600;
    if (n <= 0 || json_get_str(S.buf, t, n, 0, "session", S.session, sizeof S.session) < 0 ||
        json_get_str(S.buf, t, n, 0, "code", S.i.code, sizeof S.i.code) < 0 ||
        json_get_str(S.buf, t, n, 0, "url", S.i.url, sizeof S.i.url) < 0) {
        free(t);
        set_fail(S.rstatus, "the store's answer was not understood");
        return;
    }
    json_get_int(S.buf, t, n, 0, "expires_in", &v);
    free(t);
    S.expires_at = psa_now_ms() + (uint64_t)(v > 0 ? v : 0) * 1000;
    S.i.state = PIN_SEND_WAITING;
    poll_go();
}

static void got_poll(void)
{
    json_tok_t *t;
    int n = parse(&t);
    if (n <= 0) { free(t); S.retry_at = psa_now_ms() + SEND_RETRY_MS; return; }
    int64_t v;
    if (!json_get_int(S.buf, t, n, 0, "expires_in", &v) && v >= 0) S.expires_at = psa_now_ms() + (uint64_t)v * 1000;
    int st = json_obj_get(S.buf, t, n, 0, "status");
    if (st >= 0 && json_streq(S.buf, &t[st], "uploaded")) {
        int it = json_obj_get(S.buf, t, n, 0, "item");
        if (it >= 0 && t[it].type == JSON_OBJ) item_read(S.buf, t, n, it);
        free(t);
        if (!S.file_url[0]) { set_fail(S.rstatus, "the store sent no file"); return; }
        S.i.state = PIN_SEND_DOWNLOADING;
        S.i.progress = 0;
        if (req_go(R_FILE, "GET", S.file_url, 0, 20000) < 0) set_fail(0, "cannot download the file");
        return;
    }
    if (st >= 0 && (json_streq(S.buf, &t[st], "expired") || json_streq(S.buf, &t[st], "cancelled"))) {
        free(t);
        S.i.state = PIN_SEND_EXPIRED;
        S.session[0] = 0;
        req_drop();
        return;
    }
    free(t);
    poll_go();                                       // still waiting: hold again
}

static void got_file(void)
{
    if (S.sha[0]) {
        uint8_t d[32];
        char hex[65];
        sha256(S.buf ? S.buf : "", S.n, d);
        sha256_hex(d, hex);
        for (char *p = S.sha; *p; p++) if (*p >= 'A' && *p <= 'F') *p = (char)(*p - 'A' + 'a');
        if (strcmp(hex, S.sha)) { set_fail(S.rstatus, "the file arrived damaged; send it again"); return; }
    }
    free(take_buf);
    take_buf = S.buf;
    take_len = S.n;
    S.buf = 0;
    S.n = S.cap = 0;
    S.rkind = R_NONE;
    S.i.size = (int)take_len;
    S.i.progress = 1000;
    S.i.state = PIN_SEND_DONE;
    S.session[0] = 0;                                // used: nothing to cancel
}

void ps_send_poll(void)
{
    if (S.i.state == PIN_SEND_WAITING && S.expires_at && psa_now_ms() >= S.expires_at) {
        req_drop();
        S.session[0] = 0;
        S.i.state = PIN_SEND_EXPIRED;
        return;
    }
    if (!S.rkind) {
        if (S.i.state == PIN_SEND_WAITING && S.retry_at && psa_now_ms() >= S.retry_at) { S.retry_at = 0; poll_go(); }
        return;
    }
    if (!S.rdone) return;
    int kind = S.rkind;
    if (kind == R_FILE && (S.rerr != HTTP_OK || S.rstatus != 200)) {
        if (S.too_big) set_fail(S.rstatus, "the file is too big");
        else store_error("download");
        req_drop();
        return;
    }
    if (kind == R_POLL && S.rerr != HTTP_OK) {      // network hiccup or a held poll timed out: ask again
        req_drop();
        S.retry_at = psa_now_ms() + SEND_RETRY_MS;
        return;
    }
    if ((kind == R_START && S.rstatus != 201 && S.rstatus != 200) || (kind != R_START && S.rstatus != 200)) {
        if (kind == R_POLL && (S.rstatus == 404 || S.rstatus == 410)) { req_drop(); S.session[0] = 0; S.i.state = PIN_SEND_EXPIRED; return; }
        if (kind == R_POLL && S.rstatus >= 500) { req_drop(); S.retry_at = psa_now_ms() + SEND_RETRY_MS; return; }
        store_error(kind == R_START ? "code" : "waiting");
        req_drop();
        return;
    }
    if (kind == R_START) got_start();
    else if (kind == R_POLL) got_poll();
    else if (kind == R_FILE) got_file();
    if (S.rkind == kind && S.rdone) req_drop();      // finished and nothing new started
}

// ------------------------------------------------------------------ API
int pin_shell_send_start(const char *kind)
{
    ps_init();
    if (S.session[0] && (S.i.state == PIN_SEND_WAITING || S.i.state == PIN_SEND_STARTING)) cancel_at_store();
    req_drop();
    memset(&S.i, 0, sizeof S.i);
    S.session[0] = S.file_url[0] = S.sha[0] = 0;
    S.expires_at = S.retry_at = 0;
    S.store = 0;                                     // the default store: the console's linked account
    if (!kind || !kind[0] || strlen(kind) >= sizeof S.i.kind || strspn(kind, "abcdefghijklmnopqrstuvwxyz_") != strlen(kind)) {
        set_fail(0, "unknown kind of file");
        return -1;
    }
    snprintf(S.i.kind, sizeof S.i.kind, "%s", kind);
    if (!ps_net_online()) { set_fail(0, "no network"); return -1; }
    if (!pinsys_store_url(S.store)[0]) { set_fail(0, "no store"); return -1; }
    if (!pinsys_store_token(S.store)[0]) { set_fail(401, "sign in to the store first"); return -1; }
    char js[64];
    snprintf(js, sizeof js, "{\"kind\":\"%s\"}", kind);
    S.i.state = PIN_SEND_STARTING;
    if (req_go(R_START, "POST", "/api/v1/console/uploads", js, 15000) < 0) { set_fail(0, "cannot reach the store"); return -1; }
    return 0;
}

void pin_shell_send_info(struct pin_send_info *out)
{
    if (!out) return;
    *out = S.i;
    if (S.i.state == PIN_SEND_WAITING && S.expires_at) {
        uint64_t now = psa_now_ms();
        out->expires_in = now >= S.expires_at ? 0 : (int)((S.expires_at - now + 999) / 1000);
    }
}

int pin_shell_send_take(void **data, size_t *len)
{
    if (S.i.state != PIN_SEND_DONE || !take_buf || !data || !len) return -1;
    *data = take_buf;
    *len = take_len;
    take_buf = 0;
    take_len = 0;
    memset(&S.i, 0, sizeof S.i);
    return 0;
}

void pin_shell_send_cancel(void)
{
    if (S.session[0] && (S.i.state == PIN_SEND_WAITING || S.i.state == PIN_SEND_STARTING)) cancel_at_store();
    req_drop();
    S.session[0] = 0;
    memset(&S.i, 0, sizeof S.i);
    free(take_buf);
    take_buf = 0;
    take_len = 0;
}

struct pin_image pin_shell_image_decode(const void *data, size_t len)
{
    struct pin_image im = { 0, 0, 0 };
    int w = 0, h = 0;
    uint32_t *px = ps_decode_image(data, len, &w, &h);
    if (px) { im.pixels = px; im.w = w; im.h = h; }
    return im;
}

void pin_shell_image_free(struct pin_image *img)
{
    if (!img) return;
    free((void *)img->pixels);
    img->pixels = 0;
    img->w = img->h = 0;
}
