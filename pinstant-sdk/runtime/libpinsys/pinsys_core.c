// pinsys_core.c - libpinsys core: HTTP transport on the pin_abi net calls,
// blocking request helper with a busy hook, API/JSON access, resumable
// downloads, card file helpers.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pinstant/pin.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"

#define A (__pin_abi)

char pinsys_server[128];
char pinsys_token[128];
char pinsys_user[64];
static char last_err[160];
static int last_status;
static void (*busy_hook)(void *);
static void *busy_ctx;
static uint64_t busy_last;

const char *pinsys_last_error(void) { return last_err; }
int pinsys_last_status(void) { return last_status; }

int pinsys_fail(int code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_err, sizeof last_err, fmt, ap);
    va_end(ap);
    pin_logl(PIN_LOG_WARN, "pinsys: %s (%d)", last_err, code);
    return code;
}

void pinsys_set_busy_hook(void (*hook)(void *), void *ctx) { busy_hook = hook; busy_ctx = ctx; }

void pinsys_busy(void)
{
    uint64_t now = A->time_us();
    if (now - busy_last < 30000) return;
    busy_last = now;
    A->sys_yield();
    if (busy_hook) busy_hook(busy_ctx);
}

// ------------------------------------------------------------ transport
static int t_resolve_start(void *c, const char *host) { (void)c; return A->net_resolve_start(host); }
static int t_resolve_result(void *c, int h, uint32_t *ip) { (void)c; return A->net_resolve_result(h, ip); }
static void t_resolve_cancel(void *c, int h) { (void)c; A->net_resolve_cancel(h); }
static int t_connect(void *c, uint32_t ip, uint16_t port, int tls, const char *host)
{
    (void)c; (void)host;
    if (tls) return -1;                       // https needs libpinhttp: pin_http_enable_pinsys()
    return A->net_tcp_connect(ip, port);
}
static int t_state(void *c, int h) { (void)c; return A->net_state(h); }
static long t_send(void *c, int h, const void *p, size_t n) { (void)c; return (long)A->net_send(h, p, n); }
static long t_recv(void *c, int h, void *p, size_t n) { (void)c; return (long)A->net_recv(h, p, n); }
static void t_close(void *c, int h, int abort) { (void)c; if (abort) A->net_abort(h); else A->net_close(h); }
static uint32_t t_now(void *c) { (void)c; return (uint32_t)(A->time_us() / 1000); }
static uint64_t uptime_ms(void) { return A->time_us() / 1000; }

static const struct http_transport transport = {
    0, t_resolve_start, t_resolve_result, t_resolve_cancel, t_connect, t_state, t_send, t_recv, t_close, t_now,
};

// https: libpinhttp (pin_http_enable_pinsys) hands over its transport, which
// does plain http too, so it simply becomes the global one (pinsys requests and
// libpinshell's async ones alike). Without it https:// requests fail at connect.
static const struct http_transport *tls_transport;
static const char *(*tls_describe)(int terr);
static int inited;

void pinsys_set_tls(const struct http_transport *t, const char *(*describe)(int terr))
{
    const struct http_transport *was = tls_transport ? tls_transport : &transport;
    tls_transport = t;
    tls_describe = t ? describe : 0;
    if (!inited) return;
    http_close_idle_transport(was);           // new requests use the new transport
    http_set_transport(t ? t : &transport);
}

int pinsys_https_available(void) { return tls_transport != 0; }

// "X-Pinstant-ABI: <major>.<minor>" (the kernel's ABI from sys_info; the
// SDK's own when the kernel does not say), sent on every marketplace API
// request so the server can mark games compatible / needs_console_update.
static uint32_t abi_major, abi_minor;
static char abi_hdr[48];

void pinsys_console_abi(uint32_t *major, uint32_t *minor)
{
    if (!abi_major) {
        struct pin_sys_info si;
        memset(&si, 0, sizeof si);
        si.size = sizeof si;
        if (A->sys_info && A->sys_info(&si) >= 0 && si.size >= 12) { abi_major = si.abi_major; abi_minor = si.abi_minor; }
        else { abi_major = PIN_ABI_MAJOR; abi_minor = PIN_ABI_MINOR; }      // kernel without sys_info / host
        snprintf(abi_hdr, sizeof abi_hdr, "X-Pinstant-ABI: %u.%u\r\n", (unsigned)abi_major, (unsigned)abi_minor);
    }
    if (major) *major = abi_major;
    if (minor) *minor = abi_minor;
}

// Developer mode (agent C) = the console's remote tools are on: the store then
// also lists dev-channel builds ("X-Pinstant-Channel: dev"). Asked on every
// request (a cheap call), so switching it applies at once. Programs without
// the "system" permission can't ask: no header.
int pinsys_dev_mode(void)
{
    if (!PIN_ABI_HAS(A, remote_status) || !A->remote_status) return 0;
    struct pin_remote_status rs;
    memset(&rs, 0, sizeof rs);
    rs.size = sizeof rs;
    return A->remote_status(&rs) >= 0 && (rs.flags & PIN_REMOTE_ENABLED);
}

const char *pinsys_abi_header(void)
{
    static char hdr[96];
    pinsys_console_abi(0, 0);
    snprintf(hdr, sizeof hdr, "%s%s", abi_hdr, pinsys_dev_mode() ? "X-Pinstant-Channel: dev\r\n" : "");
    return hdr;
}

int pinsys_init(const char *server)
{
    snprintf(pinsys_server, sizeof pinsys_server, "%s", server ? server : PINSYS_DEFAULT_STORE_URL);
    size_t n = strlen(pinsys_server);
    while (n && pinsys_server[n - 1] == '/') pinsys_server[--n] = 0;
    clock_set_uptime_source(uptime_ms);
    int64_t us;
    if (A->time_utc(&us) >= PIN_TIME_ESTIMATED) clock_seed_estimate(us / 1000000);
    http_set_transport(tls_transport ? tls_transport : &transport);
    inited = 1;
    pinsys_account_load();
    return 0;
}

void ps_auto_before_http(void) __attribute__((weak));
void pinsys_poll(void) { if(ps_auto_before_http)ps_auto_before_http(); http_poll(); pinsys_stores_poll(); }

// After a response: Date -> clock -> kernel (system permission; ignore failure).
static void anchor_clock(void)
{
    if (clock_source() == 2) {
        int64_t t = clock_now_utc();
        if (t > 0) A->time_set_utc(t * 1000000, PIN_TIME_SYNCED);
    }
}

// ------------------------------------------------------------ blocking requests
struct membuf { char *p; size_t n, cap; int too_big; };

static int mem_data(http_req *r, const void *d, size_t n)
{
    struct membuf *b = r->user;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 4096;
        while (c < b->n + n + 1) c *= 2;
        if (c > (64u << 20)) { b->too_big = 1; return -1; }
        char *q = realloc(b->p, c);
        if (!q) return -1;
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
    b->p[b->n] = 0;
    return 0;
}

static volatile int req_done;
static void on_done(http_req *r, int err) { (void)r; (void)err; req_done = 1; }

// Run r to completion (busy hook meanwhile). Returns HTTP status or < 0.
int pinsys_run(http_req *r)
{
    r->on_done = on_done;
    req_done = 0;
    int e = http_request(r);
    if (e != HTTP_OK) return pinsys_fail(PINSYS_E_HTTP, "HTTP request not started (%d) %s", e, r->url);
    while (!req_done) {
        http_poll();
        pinsys_busy();
    }
    last_status = r->status;
    anchor_clock();
    if (r->err == HTTP_ERR_TLS && tls_describe)
        return pinsys_fail(PINSYS_E_HTTP, "HTTPS: %s (%s)", tls_describe(r->terr), r->url);
    if (r->err != HTTP_OK && r->tls && !tls_transport)
        return pinsys_fail(PINSYS_E_HTTP, "HTTPS not available in this program (%s)", r->url);
    if (r->err != HTTP_OK) return pinsys_fail(PINSYS_E_HTTP, "HTTP error %d for %s", r->err, r->url);
    return r->status;
}

void pinsys_url(char *out, size_t cap, const char *path)
{
    if (!strncmp(path, "http://", 7) || !strncmp(path, "https://", 8)) snprintf(out, cap, "%s", path);
    else snprintf(out, cap, "%s%s", pinsys_server, path);
}

int pinsys_request(const char *method, const char *path, const char *headers, const void *body,
                   size_t body_len, const char *ctype, int auth, char **out, size_t *out_len, http_req *keep)
{
    static char url[640];
    pinsys_url(url, sizeof url, path);
    http_req local, *r = keep ? keep : &local;
    struct membuf b = { 0, 0, 0, 0 };
    http_req_init(r, method, url);
    static char hb[640];
    snprintf(hb, sizeof hb, "%s%s", pinsys_abi_header(), headers ? headers : "");
    r->headers = hb;
    if (auth && pinsys_token[0]) r->bearer = pinsys_token;
    if (body) { r->body = body; r->body_len = body_len; r->content_type = ctype ? ctype : "application/json"; }
    r->on_data = mem_data;
    r->user = &b;
    int st = pinsys_run(r);
    if (st < 0 || !out) { free(b.p); if (out) *out = 0; return st; }
    if (!b.p) { b.p = malloc(1); if (b.p) b.p[0] = 0; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    return st;
}

int pinsys_api(const char *method, const char *path, const char *json_body, int auth, char **out, size_t *out_len)
{
    return pinsys_request(method, path, 0, json_body, json_body ? strlen(json_body) : 0, "application/json",
                          auth, out, out_len, 0);
}

// ------------------------------------------------------------ card helpers
int pinsys_card_mkdirs(const char *path)
{
    char d[512];
    size_t n = strlen(path);
    if (n >= sizeof d) return PIN_E_NAMETOOLONG;
    memcpy(d, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (d[i] != '/') continue;
        d[i] = 0;
        struct pin_stat st;
        if (A->fs_stat(PIN_ROOT_CARD, d, &st) < 0) {
            int r = A->fs_mkdir(PIN_ROOT_CARD, d);
            if (r < 0 && r != PIN_E_EXIST) return r;
        }
        d[i] = '/';
    }
    return 0;
}

int pinsys_rmtree(uint32_t root, const char *path)
{
    struct pin_stat st;
    if (A->fs_stat(root, path, &st) < 0) return 0;
    if (st.type == PIN_FT_DIR) {
        int fd = A->fs_open(root, path, PIN_O_READ | PIN_O_DIRECTORY);
        if (fd < 0) return fd;
        struct pin_dirent e;
        char sub[512];
        // collect names first: removing while iterating is not guaranteed safe
        char (*names)[256] = 0;
        int n = 0, cap = 0;
        while (A->fs_readdir(fd, &e) == 1) {
            if (n == cap) {
                cap = cap ? cap * 2 : 32;
                void *q = realloc(names, (size_t)cap * 256);
                if (!q) break;
                names = q;
            }
            memcpy(names[n++], e.name, 256);
            pinsys_busy();
        }
        A->fs_close(fd);
        for (int i = 0; i < n; i++) {
            snprintf(sub, sizeof sub, "%s/%s", path, names[i]);
            pinsys_rmtree(root, sub);
        }
        free(names);
    }
    return A->fs_remove(root, path);
}
int pinsys_card_rmtree(const char *path) { return pinsys_rmtree(PIN_ROOT_CARD, path); }

int pinsys_write_file(uint32_t root, const char *path, const void *data, size_t len)
{
    char tmp[520];
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
    if (root == PIN_ROOT_CARD) pinsys_card_mkdirs(path);
    int fd = A->fs_open(root, tmp, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
    if (fd < 0) return fd;
    size_t done = 0;
    while (done < len) {
        int64_t w = A->fs_write(fd, (const uint8_t *)data + done, len - done);
        if (w <= 0) { A->fs_close(fd); A->fs_remove(root, tmp); return w < 0 ? (int)w : PIN_E_IO; }
        done += (size_t)w;
    }
    int r = A->fs_sync(fd);
    A->fs_close(fd);
    if (r < 0) { A->fs_remove(root, tmp); return r; }
    return A->fs_rename(root, tmp, path);
}
int pinsys_card_write(const char *path, const void *data, size_t len) { return pinsys_write_file(PIN_ROOT_CARD, path, data, len); }

void *pinsys_read_file(uint32_t root, const char *path, size_t *len)
{
    struct pin_stat st;
    if (A->fs_stat(root, path, &st) < 0 || st.type != PIN_FT_FILE) return 0;
    uint8_t *b = malloc((size_t)st.size + 1);
    if (!b) return 0;
    int fd = A->fs_open(root, path, PIN_O_READ);
    if (fd < 0) { free(b); return 0; }
    size_t got = 0;
    while (got < st.size) {
        int64_t k = A->fs_read(fd, b + got, st.size - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    A->fs_close(fd);
    if (got != st.size) { free(b); return 0; }
    b[got] = 0;
    if (len) *len = got;
    return b;
}
void *pinsys_card_read(const char *path, size_t *len) { return pinsys_read_file(PIN_ROOT_CARD, path, len); }

int pinsys_sha256_file(uint32_t root, const char *path, char hex[65], uint64_t *size)
{
    int fd = A->fs_open(root, path, PIN_O_READ);
    if (fd < 0) return fd;
    sha256_ctx c;
    sha256_init(&c);
    static uint8_t buf[65536];
    uint64_t total = 0;
    int64_t k;
    while ((k = A->fs_read(fd, buf, sizeof buf)) > 0) {
        sha256_update(&c, buf, (size_t)k);
        total += (uint64_t)k;
        pinsys_busy();
    }
    A->fs_close(fd);
    if (k < 0) return (int)k;
    uint8_t d[32];
    sha256_final(&c, d);
    sha256_hex(d, hex);
    if (size) *size = total;
    return 0;
}

// ------------------------------------------------------------ downloads
struct dl { int fd; sha256_ctx sha; uint64_t pos; volatile uint64_t *progress; int err; };

static int dl_data(http_req *r, const void *d, size_t n)
{
    struct dl *x = r->user;
    size_t done = 0;
    while (done < n) {
        int64_t w = A->fs_write(x->fd, (const uint8_t *)d + done, n - done);
        if (w <= 0) { x->err = w < 0 ? (int)w : PIN_E_IO; return -1; }
        done += (size_t)w;
    }
    x->pos += n;
    if (x->progress) *x->progress = x->pos;
    return 0;
}

int pinsys_download(const char *url, const char *dest, uint64_t size, const char *sha_hex, volatile uint64_t *progress)
{
    char part[520];
    snprintf(part, sizeof part, "%s.part", dest);
    pinsys_card_mkdirs(dest);
    struct pin_stat st;
    uint64_t have = 0;
    if (A->fs_stat(PIN_ROOT_CARD, part, &st) >= 0 && st.type == PIN_FT_FILE) have = st.size;
    if (size && have > size) { A->fs_remove(PIN_ROOT_CARD, part); have = 0; }
    struct dl x = { 0 };
    x.progress = progress;
    for (int attempt = 0; attempt < 2; attempt++) {
        x.fd = A->fs_open(PIN_ROOT_CARD, part, PIN_O_WRITE | PIN_O_CREATE | (have ? 0 : PIN_O_TRUNC));
        if (x.fd < 0) return pinsys_fail(x.fd, "cannot write %s", part);
        A->fs_seek(x.fd, (int64_t)have, PIN_SEEK_SET);
        x.pos = have;
        if (size && have == size) { A->fs_close(x.fd); break; }
        static char full[640];
        pinsys_url(full, sizeof full, url);
        static http_req r;
        http_req_init(&r, "GET", full);
        if (url[0] == '/' && pinsys_token[0]) r.bearer = pinsys_token;   // the store's own files: a publisher's pending version
        if (have) { r.range_from = (int64_t)have; r.range_to = -1; }
        r.on_data = dl_data;
        r.user = &x;
        r.timeout_ms = 30000;
        int stc = pinsys_run(&r);
        A->fs_sync(x.fd);
        A->fs_close(x.fd);
        if (stc == 416 || (have && stc == 200)) {
            // server ignored/refused the range: start over once
            A->fs_remove(PIN_ROOT_CARD, part);
            have = 0;
            continue;
        }
        if (stc < 0) return stc;
        if (x.err) return pinsys_fail(x.err, "write error while downloading %s", url);
        if (stc != 200 && stc != 206) return pinsys_fail(PINSYS_E_STATUS, "download %s: HTTP %d", url, stc);
        break;
    }
    char hex[65];
    uint64_t got;
    int e = pinsys_sha256_file(PIN_ROOT_CARD, part, hex, &got);
    if (e < 0) return pinsys_fail(e, "cannot read %s", part);
    if ((size && got != size) || (sha_hex && *sha_hex && strcmp(hex, sha_hex))) {
        A->fs_remove(PIN_ROOT_CARD, part);
        return pinsys_fail(PINSYS_E_VERIFY, "download %s: size/sha256 mismatch", url);
    }
    A->fs_remove(PIN_ROOT_CARD, dest);
    int r2 = A->fs_rename(PIN_ROOT_CARD, part, dest);
    return r2 < 0 ? pinsys_fail(r2, "rename %s", dest) : 0;
}
