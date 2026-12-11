// pin_http.c - the public pollable HTTP(S) client (<pinstant/pin_http.h>)
// on libpinsys's http.c engine and pin_tls.c's transport.
//
// Copyright (c) 2026 The Pinstant SDK authors
// SPDX-License-Identifier: MIT
//
// What this layer adds to http.c: verified TLS (pin_tls.c), a bounded
// response buffer per request with backpressure (http.c rx_space), redirects
// that never carry credentials to another origin, the PREPARE phase (clock,
// RNG, root store; https only), the poll work budget, error mapping, resume
// after pin_http_discard_connections(), and statistics.

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <pinstant/pin.h>
#include <pinstant/pin_http.h>
#include "pin_http_int.h"

#define NH 16                                 // = http.c's NREQ

enum { X_PREPARE = 1, X_RUNNING, X_BODY, X_DONE, X_FAILED };

struct pin_http {
    http_req r;                               // the current hop (first: callbacks cast)
    int      state, err, abort_reason, closing, prepared;
    uint32_t flags;
    struct pin_http_info info;
    char    *url;                             // current hop
    int      orig_https;                      // the first URL's origin
    char    *orig_host;
    uint16_t orig_port;
    char    *headers, *headers_safe, *bearer, *method, *ctype;
    uint8_t *body;
    size_t   body_len;
    long   (*body_read)(void *, uint64_t, void *, size_t);
    uint64_t body_read_len;
    int64_t  range_from, range_to;
    int64_t  resume_at;                       // >= 0: this hop continues at that offset
    char    *if_range;                        // "If-Range: <etag>\r\n" + headers for a resume hop
    uint32_t timeout_ms;
    int      max_retries, max_redirects, resumable;
    int    (*on_header)(void *, const char *, const char *);
    void    *user;
    uint8_t *ring;
    size_t   cap, rpos, count;
    int      redirect_pending;
    char    *location;
    uint32_t t_prepare_ms;
};

static pin_http *hs[NH];
static int in_poll;
static uint32_t cfg_budget_us = 1000, cfg_time_wait_ms = 10000;
static uint32_t poll_us_last, poll_us_max;

static uint32_t now_ms(void) { return (uint32_t)(pht_now_us() / 1000); }

// --------------------------------------------------------------- strings --
const char *pin_http_strerror(int e)
{
    switch (e) {
    case PIN_HTTP_OK: return "ok";
    case PIN_HTTP_E_URL: return "bad or unsupported URL";
    case PIN_HTTP_E_DNS: return "host name did not resolve";
    case PIN_HTTP_E_CONNECT: return "could not connect (network down or refused)";
    case PIN_HTTP_E_TIMEOUT: return "timed out";
    case PIN_HTTP_E_CLOSED: return "connection lost";
    case PIN_HTTP_E_PROTO: return "malformed HTTP response";
    case PIN_HTTP_E_NOMEM: return "out of memory";
    case PIN_HTTP_E_BUSY: return "too many requests";
    case PIN_HTTP_E_RANGE: return "could not resume the transfer";
    case PIN_HTTP_E_TLS: return "TLS handshake failed";
    case PIN_HTTP_E_CERT_UNTRUSTED: return "certificate not trusted";
    case PIN_HTTP_E_CERT_HOSTNAME: return "certificate is for another host";
    case PIN_HTTP_E_CERT_EXPIRED: return "certificate expired";
    case PIN_HTTP_E_CERT_NOT_YET_VALID: return "certificate not valid yet";
    case PIN_HTTP_E_CERT: return "certificate invalid";
    case PIN_HTTP_E_TIME: return "clock not set: certificate dates can't be checked";
    case PIN_HTTP_E_ENTROPY: return "hardware random number generator unavailable";
    case PIN_HTTP_E_REDIRECT: return "bad or unsafe redirect";
    case PIN_HTTP_E_STATUS: return "HTTP error status";
    case PIN_HTTP_E_CANCELLED: return "cancelled";
    case PIN_HTTP_E_NOSYS: return "networking not available to this program";
    case PIN_HTTP_E_ABORTED: return "aborted by the app";
    case PIN_HTTP_E_STALE: return "connection lost on suspend; start again";
    case PIN_HTTP_E_TRUST: return "trusted root certificates could not be loaded";
    }
    return "unknown error";
}

static int map_terr(int t)
{
    switch (t) {
    case TLS_F_UNTRUSTED: return PIN_HTTP_E_CERT_UNTRUSTED;
    case TLS_F_HOSTNAME: return PIN_HTTP_E_CERT_HOSTNAME;
    case TLS_F_EXPIRED: return PIN_HTTP_E_CERT_EXPIRED;
    case TLS_F_FUTURE: return PIN_HTTP_E_CERT_NOT_YET_VALID;
    case TLS_F_CERT: return PIN_HTTP_E_CERT;
    case TLS_F_TIME: return PIN_HTTP_E_TIME;
    case TLS_F_ENTROPY: return PIN_HTTP_E_ENTROPY;
    case TLS_F_NOMEM: return PIN_HTTP_E_NOMEM;
    case TLS_F_TRUST: return PIN_HTTP_E_TRUST;
    }
    return PIN_HTTP_E_TLS;
}

// For pin_sys.c (libpinsys requests over this library's transport).
const char *pht_terr_string(int terr) { return pin_http_strerror(map_terr(terr)); }

static int map_err(pin_http *h, int e)
{
    switch (e) {
    case HTTP_OK: return PIN_HTTP_OK;
    case HTTP_ERR_URL: return PIN_HTTP_E_URL;
    case HTTP_ERR_DNS: return PIN_HTTP_E_DNS;
    case HTTP_ERR_CONNECT: return PIN_HTTP_E_CONNECT;
    case HTTP_ERR_TIMEOUT: return PIN_HTTP_E_TIMEOUT;
    case HTTP_ERR_CLOSED: return PIN_HTTP_E_CLOSED;
    case HTTP_ERR_PROTO: return PIN_HTTP_E_PROTO;
    case HTTP_ERR_ABORTED: return h->abort_reason ? h->abort_reason : PIN_HTTP_E_ABORTED;
    case HTTP_ERR_CANCEL: return PIN_HTTP_E_CANCELLED;
    case HTTP_ERR_MEM: return PIN_HTTP_E_BUSY;
    case HTTP_ERR_RANGE: return PIN_HTTP_E_RANGE;
    case HTTP_ERR_BUSY: return PIN_HTTP_E_BUSY;
    case HTTP_ERR_NOTRANSPORT: return PIN_HTTP_E_NOSYS;
    case HTTP_ERR_TLS: return map_terr(h->r.terr);
    }
    return PIN_HTTP_E_PROTO;
}

// ------------------------------------------------------------------- URLs --
// scheme://host[:port]... -> https flag, host (lowercased into out), port.
static int url_origin(const char *u, int *https, char *host, size_t cap, uint16_t *port)
{
    if (!strncasecmp(u, "http://", 7)) { *https = 0; u += 7; *port = 80; }
    else if (!strncasecmp(u, "https://", 8)) { *https = 1; u += 8; *port = 443; }
    else return -1;
    size_t n = 0;
    while (*u && *u != ':' && *u != '/' && *u != '?' && *u != '#') {
        if (n + 1 >= cap) return -1;
        char c = *u++;
        host[n++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    host[n] = 0;
    if (!n) return -1;
    if (*u == ':') {
        char *e;
        unsigned long p = strtoul(u + 1, &e, 10);
        if (!p || p > 65535) return -1;
        *port = (uint16_t)p;
    }
    return 0;
}

static int same_origin(pin_http *h, const char *url)
{
    int https; uint16_t port; char host[256];
    if (url_origin(url, &https, host, sizeof host, &port)) return 0;
    return https == h->orig_https && port == h->orig_port && !strcmp(host, h->orig_host);
}

static int bad_url_chars(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s <= 0x20 || *s == 0x7f) return 1;
    return 0;
}

// Resolve a Location against the current URL. -> heap string or 0.
static char *resolve_location(const char *base, const char *loc)
{
    size_t ll = strcspn(loc, "#");                        // fragments are not sent
    char *l = pht_calloc(1, ll + 1);
    if (!l) return 0;
    memcpy(l, loc, ll);
    char *out = 0;
    if (!strncasecmp(l, "http://", 7) || !strncasecmp(l, "https://", 8)) {
        out = pht_strdup(l);
    } else {
        const char *se = strstr(base, "://");
        if (!se) goto done;
        const char *hs_ = se + 3;
        const char *pe = hs_ + strcspn(hs_, "/?#");       // end of host[:port]
        size_t cap = strlen(base) + ll + 4;
        out = pht_calloc(1, cap);
        if (!out) goto done;
        if (l[0] == '/' && l[1] == '/') {                 // scheme-relative
            snprintf(out, cap, "%.*s%s", (int)(se + 1 - base), base, l);
        } else if (l[0] == '/') {                         // absolute path
            snprintf(out, cap, "%.*s%s", (int)(pe - base), base, l);
        } else if (l[0] == '?') {
            size_t q = strcspn(pe, "?#");
            snprintf(out, cap, "%.*s%s", (int)(pe + q - base), base, l);
        } else {                                          // relative to the base's directory
            size_t q = strcspn(pe, "?#");
            const char *slash = 0;
            for (const char *p = pe; p < pe + q; p++) if (*p == '/') slash = p;
            if (slash) snprintf(out, cap, "%.*s%s", (int)(slash + 1 - base), base, l);
            else snprintf(out, cap, "%.*s/%s", (int)(pe - base), base, l);
        }
    }
done:
    pht_free(l);
    if (out && bad_url_chars(out)) { pht_free(out); out = 0; }
    return out;
}

// The user's extra headers without credentials (for other origins).
static char *strip_credentials(const char *hd)
{
    char *o = pht_calloc(1, strlen(hd) + 1);
    if (!o) return 0;
    size_t n = 0;
    while (*hd) {
        size_t L = strcspn(hd, "\n");
        if (hd[L] == '\n') L++;
        size_t nl = strcspn(hd, ":\r\n");
        int cred = (nl == 13 && !strncasecmp(hd, "Authorization", 13)) ||
                   (nl == 19 && !strncasecmp(hd, "Proxy-Authorization", 19)) ||
                   (nl == 6 && !strncasecmp(hd, "Cookie", 6));
        if (!cred) { memcpy(o + n, hd, L); n += L; }
        hd += L;
    }
    o[n] = 0;
    return o;
}

// ----------------------------------------------------------------- buffer --
static size_t ring_space(http_req *r)
{
    pin_http *h = (pin_http *)r;
    return h->cap - h->count;
}

static int ring_put(http_req *r, const void *d, size_t n)
{
    pin_http *h = (pin_http *)r;
    if (h->redirect_pending) return 0;
    if (n > h->cap - h->count) { h->abort_reason = PIN_HTTP_E_NOMEM; return -1; }   // never: rx_space
    size_t w = (h->rpos + h->count) % h->cap;
    size_t a = h->cap - w < n ? h->cap - w : n;
    memcpy(h->ring + w, d, a);
    memcpy(h->ring, (const uint8_t *)d + a, n - a);
    h->count += n;
    h->info.received += n;
    return 0;
}

// -------------------------------------------------------------- callbacks --
static int is_redirect(int s) { return s == 301 || s == 302 || s == 303 || s == 307 || s == 308; }
static int following(pin_http *h) { return !(h->flags & PIN_HTTP_F_NO_REDIRECTS) && h->max_redirects > 0; }

static int cb_header(http_req *r, const char *name, const char *value)
{
    pin_http *h = (pin_http *)r;
    if (is_redirect(r->status) && !strcasecmp(name, "Location")) {
        pht_free(h->location);
        h->location = pht_strdup(value);
        if (following(h)) return 0;                       // an intermediate hop: not the app's business
        snprintf(h->info.location, sizeof h->info.location, "%s", value);
    }
    if (is_redirect(r->status) && following(h)) return 0;
    if (h->resume_at >= 0 || !h->on_header) return 0;
    int k = h->on_header(h->user, name, value);
    if (k < 0 || h->closing) { h->abort_reason = h->closing ? PIN_HTTP_E_CANCELLED : PIN_HTTP_E_ABORTED; return -1; }
    return 0;
}

static void capture_tls(pin_http *h)
{
    int s = http_req_socket(&h->r);
    if (s < 0) return;
    pht_tls_conn_info(s, &h->info.tls_version, h->info.tls_suite, sizeof h->info.tls_suite,
                      &h->info.cert_flags, &h->info.handshake_ms);
    h->info.tls_resumed = pht_tls_conn_resumed(s);
}

static int cb_headers(http_req *r)
{
    pin_http *h = (pin_http *)r;
    capture_tls(h);
    h->info.attempts = r->attempts;
    if (is_redirect(r->status) && following(h) && h->location) {
        h->redirect_pending = 1;
        h->abort_reason = PIN_HTTP_E_REDIRECT;           // replaced by the next hop in cb_done
        return -1;                                        // drop the 3xx body and its connection
    }
    if (h->resume_at >= 0) {                              // continuing after a discard
        if (r->status != 206 || r->range_start != h->resume_at) { h->abort_reason = PIN_HTTP_E_RANGE; return -1; }
        h->state = X_BODY;
        return 0;
    }
    h->info.status = r->status;
    h->info.content_length = r->content_length;
    h->info.total_size = r->total_size;
    h->info.range_start = r->range_start;
    snprintf(h->info.content_type, sizeof h->info.content_type, "%s", r->content_type_out);
    snprintf(h->info.etag, sizeof h->info.etag, "%s", r->etag);
    h->resumable = r->resumable;
    if ((h->flags & PIN_HTTP_F_STATUS_ERRORS) && r->status >= 400) { h->abort_reason = PIN_HTTP_E_STATUS; return -1; }
    h->state = X_BODY;
    return 0;
}

static long cb_body_read(http_req *r, uint64_t off, void *buf, size_t max)
{
    pin_http *h = (pin_http *)r;
    long k = h->body_read(h->user, off, buf, max);
    if (k < 0) h->abort_reason = PIN_HTTP_E_ABORTED;
    return k;
}

static void fail(pin_http *h, int err)
{
    h->state = X_FAILED;
    h->err = err;
    h->info.error = err;
}

static void launch(pin_http *h);
static void cb_done(http_req *r, int err);

static void start_hop(pin_http *h)
{
    h->redirect_pending = 0;
    h->abort_reason = 0;
    if (!strncasecmp(h->url, "https://", 8) && !h->prepared) {
        h->state = X_PREPARE;
        h->t_prepare_ms = now_ms();
        return;
    }
    launch(h);
}

static void follow_redirect(pin_http *h)
{
    int st = h->r.status;
    if (h->info.redirects >= h->max_redirects) { fail(h, PIN_HTTP_E_REDIRECT); return; }
    char *nu = resolve_location(h->url, h->location);
    if (!nu) { fail(h, PIN_HTTP_E_REDIRECT); return; }
    int was_https = !strncasecmp(h->url, "https://", 8);
    int now_https = !strncasecmp(nu, "https://", 8);
    if (!now_https && strncasecmp(nu, "http://", 7)) { pht_free(nu); fail(h, PIN_HTTP_E_REDIRECT); return; }
    if (was_https && !now_https && !(h->flags & PIN_HTTP_F_ALLOW_HTTP_REDIRECT)) {
        pht_free(nu); fail(h, PIN_HTTP_E_REDIRECT); return;
    }
    if (st == 303 || ((st == 301 || st == 302) && !strcmp(h->method, "POST"))) {
        if (strcmp(h->method, "HEAD")) {                  // the body is not re-sent
            pht_free(h->method);
            h->method = pht_strdup("GET");
            pht_free(h->body); h->body = 0; h->body_len = 0;
            h->body_read = 0; h->body_read_len = 0;
            if (!h->method) { pht_free(nu); fail(h, PIN_HTTP_E_NOMEM); return; }
        }
    }
    pht_free(h->url);
    h->url = nu;
    h->info.final_url = nu;
    h->info.redirects++;
    start_hop(h);
}

static void cb_done(http_req *r, int err)
{
    pin_http *h = (pin_http *)r;
    if (h->closing) { fail(h, PIN_HTTP_E_CANCELLED); return; }
    if (h->redirect_pending && err == HTTP_ERR_ABORTED) { follow_redirect(h); return; }
    if (err == HTTP_OK) {
        h->state = X_DONE;
        h->info.error = PIN_HTTP_OK;
        return;
    }
    if (err == HTTP_ERR_TLS) h->info.cert_flags = pht_tls_last_cert_flags();
    fail(h, map_err(h, err));
}

static void launch(pin_http *h)
{
    http_req *r = &h->r;
    http_req_init(r, h->method, h->url);
    int same = same_origin(h, h->url);
    r->headers = h->resume_at >= 0 ? h->if_range : (same ? h->headers : h->headers_safe);
    r->bearer = same ? h->bearer : 0;
    r->content_type = h->ctype;
    if (h->body) { r->body = h->body; r->body_len = h->body_len; }
    else if (h->body_read) { r->body_read = cb_body_read; r->body_len = h->body_read_len; }
    if (h->resume_at >= 0) { r->range_from = h->resume_at; r->range_to = h->range_to; }
    else { r->range_from = h->range_from; r->range_to = h->range_to; }
    r->timeout_ms = h->timeout_ms;
    r->max_retries = h->max_retries;
    r->transport = (h->flags & PIN_HTTP_F_TLS12_ONLY) ? &pht_transport_tls12 : &pht_transport;
    r->on_header = cb_header;
    r->on_headers = cb_headers;
    r->on_data = ring_put;
    r->rx_space = ring_space;
    r->on_done = cb_done;
    r->user = h;
    h->state = X_RUNNING;
    int e = http_request(r);
    if (e != HTTP_OK) fail(h, map_err(h, e));
}

// ------------------------------------------------------------------- API --
void pin_http_request_init(struct pin_http_request *rq)
{
    memset(rq, 0, sizeof *rq);
    rq->method = "GET";
    rq->range_from = -1;
    rq->range_to = -1;
    rq->max_redirects = 5;
}

int pin_http_configure(const struct pin_http_config *c)
{
    if (!c) return PIN_HTTP_E_URL;
    pht_platform_init();
    cfg_budget_us = c->poll_budget_us ? c->poll_budget_us : 1000;
    cfg_time_wait_ms = c->time_wait_ms ? c->time_wait_ms : 10000;
    pht_tls_set_ecc_ops(c->ecc_max_ops);
    uint32_t tls;
    pht_tls_counts(0, &tls, 0, 0, 0, 0);
    if (tls) return PIN_HTTP_E_BUSY;                      // roots can't change under a TLS session
    for (int i = 0; i < NH; i++) if (hs[i] && hs[i]->state == X_PREPARE) return PIN_HTTP_E_BUSY;
    pht_tls_forget_sessions();                            // sessions verified under the old roots
    if (pht_trust_set_extra(c->extra_ca_pem, c->extra_ca_pem_len, !!(c->flags & PIN_HTTP_CFG_ONLY_EXTRA_CA)))
        return PIN_HTTP_E_NOMEM;
    return PIN_HTTP_OK;
}

static void h_free(pin_http *h)
{
    pht_free(h->url); pht_free(h->orig_host); pht_free(h->headers); pht_free(h->headers_safe);
    pht_free(h->bearer); pht_free(h->method); pht_free(h->ctype); pht_free(h->body);
    pht_free(h->if_range); pht_free(h->location); pht_free(h->ring);
    for (int i = 0; i < NH; i++) if (hs[i] == h) hs[i] = 0;
    pht_free(h);
}

int pin_http_start(const struct pin_http_request *rq, pin_http **out)
{
    if (out) *out = 0;
    if (!rq || !rq->url || !out) return PIN_HTTP_E_URL;
    const struct pin_abi *A = __pin_abi;
    if (!A || !PIN_ABI_HAS(A, net_tcp_connect) || !A->net_tcp_connect) return PIN_HTTP_E_NOSYS;
    pht_platform_init();
    int slot = -1;
    for (int i = 0; i < NH; i++) if (!hs[i]) { slot = i; break; }
    if (slot < 0) return PIN_HTTP_E_BUSY;
    int https; uint16_t port; char host[256];
    if (url_origin(rq->url, &https, host, sizeof host, &port) || bad_url_chars(rq->url) ||
        strlen(rq->url) > 2300) return PIN_HTTP_E_URL;
    pin_http *h = pht_calloc(1, sizeof *h);
    if (!h) return PIN_HTTP_E_NOMEM;
    h->flags = rq->flags;
    h->url = pht_strdup(rq->url);
    h->orig_https = https; h->orig_port = port;
    h->orig_host = pht_strdup(host);
    h->method = pht_strdup(rq->method ? rq->method : "GET");
    h->headers = pht_strdup(rq->headers ? rq->headers : "");
    h->headers_safe = h->headers ? strip_credentials(h->headers) : 0;
    if (rq->bearer && rq->bearer[0]) h->bearer = pht_strdup(rq->bearer);
    if (rq->content_type) h->ctype = pht_strdup(rq->content_type);
    if (rq->body && rq->body_len) {
        h->body = pht_calloc(1, rq->body_len);
        if (h->body) { memcpy(h->body, rq->body, rq->body_len); h->body_len = rq->body_len; }
    } else if (rq->body_read) {
        h->body_read = rq->body_read; h->body_read_len = rq->body_read_len;
    }
    h->range_from = rq->range_from; h->range_to = rq->range_to;
    h->resume_at = -1;
    h->timeout_ms = rq->timeout_ms ? rq->timeout_ms : 15000;
    h->max_retries = rq->max_retries;
    h->max_redirects = rq->max_redirects < 0 ? 0 : rq->max_redirects;
    h->on_header = rq->on_header; h->user = rq->user;
    h->cap = rq->buffer_bytes ? rq->buffer_bytes : 65536;
    if (h->cap < 4096) h->cap = 4096;
    h->ring = pht_calloc(1, h->cap);
    if (!h->url || !h->orig_host || !h->method || !h->headers || !h->headers_safe || !h->ring ||
        (rq->bearer && rq->bearer[0] && !h->bearer) || (rq->content_type && !h->ctype) ||
        (rq->body && rq->body_len && !h->body)) {
        h_free(h);
        return PIN_HTTP_E_NOMEM;
    }
    h->info.final_url = h->url;
    h->info.content_length = -1;
    h->info.total_size = -1;
    hs[slot] = h;
    start_hop(h);
    if (h->state == X_FAILED) { int e = h->err; h_free(h); return e; }
    *out = h;
    return PIN_HTTP_OK;
}

int pin_http_poll(void)
{
    uint64_t t0 = pht_now_us();
    pht_budget_start(cfg_budget_us);
    in_poll = 1;
    for (int i = 0; i < NH; i++) {
        pin_http *h = hs[i];
        if (!h || h->state != X_PREPARE || h->closing) continue;
        int q = pht_tls_prepare(h->t_prepare_ms, cfg_time_wait_ms, !!(h->flags & PIN_HTTP_F_REQUIRE_SYNCED),
                                &h->info.time_quality);
        if (q < 0) fail(h, map_terr(q));
        else if (q > 0) { h->prepared = 1; launch(h); }
    }
    http_poll();
    in_poll = 0;
    int left = 0;
    for (int i = 0; i < NH; i++) {
        pin_http *h = hs[i];
        if (!h) continue;
        if (h->closing) { if (h->r.running) http_cancel(&h->r); h_free(h); continue; }
        if (h->state != X_DONE && h->state != X_FAILED) left++;
    }
    poll_us_last = (uint32_t)(pht_now_us() - t0);
    if (poll_us_last > poll_us_max) poll_us_max = poll_us_last;
    return left;
}

int pht_in_poll(void) { return in_poll; }
uint32_t pht_cfg_budget_us(void) { return cfg_budget_us; }
uint32_t pht_cfg_time_wait_ms(void) { return cfg_time_wait_ms; }

long pin_http_read(pin_http *h, void *buf, size_t n)
{
    if (!h) return PIN_HTTP_E_URL;
    if (h->count) {
        size_t k = n < h->count ? n : h->count;
        size_t a = h->cap - h->rpos < k ? h->cap - h->rpos : k;
        memcpy(buf, h->ring + h->rpos, a);
        memcpy((uint8_t *)buf + a, h->ring, k - a);
        h->rpos = (h->rpos + k) % h->cap;
        h->count -= k;
        h->info.consumed += k;
        return (long)k;
    }
    if (h->state == X_DONE) return PIN_E_EOF;
    if (h->state == X_FAILED) return h->err;
    return 0;
}

const void *pin_http_peek(pin_http *h, size_t *n)
{
    size_t a = h->count;
    if (a > h->cap - h->rpos) a = h->cap - h->rpos;
    if (n) *n = a;
    return a ? h->ring + h->rpos : 0;
}

void pin_http_consume(pin_http *h, size_t n)
{
    if (n > h->count) n = h->count;
    h->rpos = (h->rpos + n) % h->cap;
    h->count -= n;
    h->info.consumed += n;
}

int pin_http_state(const pin_http *h)
{
    switch (h->state) {
    case X_PREPARE: return PIN_HTTP_S_PREPARE;
    case X_BODY: return PIN_HTTP_S_BODY;
    case X_DONE: return PIN_HTTP_S_DONE;
    case X_FAILED: return PIN_HTTP_S_FAILED;
    }
    switch (http_req_phase(&h->r)) {
    case 2: return PIN_HTTP_S_CONNECT;
    case 3: return PIN_HTTP_S_WAIT;
    }
    return PIN_HTTP_S_RESOLVE;
}

int pin_http_error(const pin_http *h) { return h->state == X_FAILED ? h->err : PIN_HTTP_OK; }

const struct pin_http_info *pin_http_info(const pin_http *h)
{
    pin_http *m = (pin_http *)h;
    m->info.state = pin_http_state(h);
    m->info.buffered = (uint32_t)h->count;
    return &h->info;
}

void pin_http_close(pin_http *h)
{
    if (!h) return;
    if (in_poll) { h->closing = 1; return; }              // freed at the end of pin_http_poll
    if (h->r.running) http_cancel(&h->r);
    h_free(h);
}

void pin_http_discard_connections(void)
{
    for (int i = 0; i < NH; i++) {
        pin_http *h = hs[i];
        if (!h || !h->r.running) continue;
        int phase = http_req_phase(&h->r);
        int get = !strcmp(h->method, "GET") || !strcmp(h->method, "HEAD");
        uint64_t got = h->info.received;
        http_cancel(&h->r);
        if (!got && (phase < 3 || get)) {                 // nothing of the response yet: again
            h->resume_at = -1;
            h->info.status = 0;
            h->state = X_RUNNING;
            start_hop(h);
            continue;
        }
        if (get && h->resumable && h->state == X_BODY) {              // continue with Range
            int64_t base = h->info.range_start;
            h->resume_at = base + (int64_t)got;
            pht_free(h->if_range);
            size_t L = strlen(h->headers) + strlen(h->info.etag) + 16;
            h->if_range = pht_calloc(1, L);
            if (!h->if_range) { fail(h, PIN_HTTP_E_NOMEM); continue; }
            if (h->info.etag[0]) snprintf(h->if_range, L, "If-Range: %s\r\n%s", h->info.etag,
                                          same_origin(h, h->url) ? h->headers : h->headers_safe);
            else snprintf(h->if_range, L, "%s", same_origin(h, h->url) ? h->headers : h->headers_safe);
            h->state = X_RUNNING;
            start_hop(h);
            continue;
        }
        fail(h, PIN_HTTP_E_STALE);
    }
    http_close_idle_transport(&pht_transport);
    http_close_idle_transport(&pht_transport_tls12);
    http_close_idle_transport(&pht_transport_sys);         // libpinsys's (pin_http_enable_pinsys)
}

void pin_http_shutdown(void)
{
    for (int i = 0; i < NH; i++) if (hs[i]) { if (hs[i]->r.running) http_cancel(&hs[i]->r); h_free(hs[i]); }
    http_close_idle_transport(&pht_transport);
    http_close_idle_transport(&pht_transport_tls12);
    http_close_idle_transport(&pht_transport_sys);
    pht_tls_shutdown();
    pht_trust_set_extra(0, 0, 0);                         // forgets pin_http_configure's roots too
}

void pin_http_stats(struct pin_http_stats *o)
{
    memset(o, 0, sizeof *o);
    pht_heap(&o->heap_now, &o->heap_peak);
    for (int i = 0; i < NH; i++) if (hs[i]) o->requests++;
    pht_tls_counts(&o->sockets, &o->tls_sessions, &o->handshakes, &o->handshake_ms_last,
                   &o->handshake_ms_max, &o->handshake_slice_us_max);
    o->roots = pht_trust_count();
    o->poll_us_last = poll_us_last;
    o->poll_us_max = poll_us_max;
    o->handshakes_resumed = pht_tls_resumed_count();
    o->sessions_kept = pht_tls_sessions_kept();
}

// ------------------------------------------------------------------ forms --
size_t pin_http_urlencode(char *out, size_t cap, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        int plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) { if (n + 1 < cap) out[n] = (char)c; n++; }
        else { if (n + 3 < cap) { out[n] = '%'; out[n + 1] = hex[c >> 4]; out[n + 2] = hex[c & 15]; } n += 3; }
    }
    if (cap) out[n < cap ? n : cap - 1] = 0;
    return n;
}

int pin_http_form_add(char *out, size_t cap, const char *name, const char *value)
{
    size_t L = strlen(out);
    size_t need = (L ? 1 : 0) + pin_http_urlencode(0, 0, name) + 1 + pin_http_urlencode(0, 0, value);
    if (L + need + 1 > cap) return -1;
    if (L) out[L++] = '&';
    L += pin_http_urlencode(out + L, cap - L, name);
    out[L++] = '=';
    pin_http_urlencode(out + L, cap - L, value);
    return 0;
}
