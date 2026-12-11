// pin_sys.c - libpinhttp's transport for libpinsys (and libpinshell).
//
// Copyright (c) 2026 The Pinstant SDK authors
// SPDX-License-Identifier: MIT
//
// pin_http_enable_pinsys() makes this the global transport of libpinsys's
// HTTP engine, so the marketplace/store calls, downloads and libpinshell's
// async requests can use https:// servers. It wraps pht_transport (plain
// sockets and verified TLS 1.2/1.3, session resumption) with the two things
// pin_http.c otherwise does around it:
//  - the PREPARE step: a TLS connection waits (state() = CONNECTING) until
//    pht_tls_prepare() reports the clock, the trusted roots and the entropy
//    ready, then connects; a final failure (TLS_F_*) ends the request with
//    HTTP_ERR_TLS, its reason in http_req.terr;
//  - the work budget: each call starts pin_http_configure's poll budget
//    unless it runs inside pin_http_poll (whose budget is already running).
// Trusted roots, the time wait and the ECC step size are pin_http_configure's.

#include <stdio.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pin_http.h>
#include "pin_http_int.h"
#include "pinsys_int.h"

#define NW 12                                   // like pin_tls.c's NT

struct wconn {
    int used, inner, tls, err;                  // inner: pht_transport handle, -1 while preparing
    uint32_t ip, started_ms;
    uint16_t port;
    char host[256];
};
static struct wconn wc[NW];
static const struct http_transport *P = &pht_transport;

static void budget(void) { if (!pht_in_poll()) pht_budget_start(pht_cfg_budget_us()); }
static uint32_t ms(void) { return (uint32_t)(pht_now_us() / 1000); }
static struct wconn *get(int h) { return h >= 0 && h < NW && wc[h].used ? &wc[h] : 0; }

static int s_resolve_start(void *x, const char *host) { (void)x; return P->resolve_start(P->ctx, host); }
static int s_resolve_result(void *x, int h, uint32_t *ip) { (void)x; return P->resolve_result(P->ctx, h, ip); }
static void s_resolve_cancel(void *x, int h) { (void)x; P->resolve_cancel(P->ctx, h); }
static uint32_t s_now(void *x) { (void)x; return P->now_ms(P->ctx); }

// 1 connected (inner handle open), 0 still preparing, < 0 failed (TLS_F_* or -1)
static int advance(struct wconn *c)
{
    if (c->inner >= 0) return 1;
    if (c->err) return c->err;
    if (c->tls) {
        int q = pht_tls_prepare(c->started_ms, pht_cfg_time_wait_ms(), 0, 0);
        if (q == 0) return 0;
        if (q < 0) return c->err = q;
    }
    c->inner = P->connect(P->ctx, c->ip, c->port, c->tls, c->host);
    if (c->inner < 0) { c->inner = -1; return c->err = -1; }
    return 1;
}

static int s_connect(void *x, uint32_t ip, uint16_t port, int tls, const char *host)
{
    (void)x;
    int i = 0;
    while (i < NW && wc[i].used) i++;
    if (i == NW) return -1;
    struct wconn *c = &wc[i];
    memset(c, 0, sizeof *c);
    c->used = 1; c->inner = -1; c->tls = tls; c->ip = ip; c->port = port; c->started_ms = ms();
    snprintf(c->host, sizeof c->host, "%s", host ? host : "");
    budget();
    int a = advance(c);
    if (a < 0 && a > HTTP_T_FATAL) { c->used = 0; return -1; }   // plain connect failed: http.c retries
    return i;                                   // preparing, connecting, or a final TLS error for state()
}

static int s_state(void *x, int h)
{
    (void)x;
    struct wconn *c = get(h);
    if (!c) return -1;
    budget();
    int a = advance(c);
    if (a == 0) return HTTP_T_CONNECTING;
    if (a < 0) return a;
    return P->state(P->ctx, c->inner);
}

static long s_send(void *x, int h, const void *p, size_t n)
{
    (void)x;
    struct wconn *c = get(h);
    if (!c || c->inner < 0) return c && !c->err ? 0 : -1;
    budget();
    return P->send(P->ctx, c->inner, p, n);
}

static long s_recv(void *x, int h, void *p, size_t n)
{
    (void)x;
    struct wconn *c = get(h);
    if (!c || c->inner < 0) return c && !c->err ? 0 : -1;
    budget();
    return P->recv(P->ctx, c->inner, p, n);
}

static void s_close(void *x, int h, int abort)
{
    (void)x;
    struct wconn *c = get(h);
    if (!c) return;
    if (c->inner >= 0) P->close(P->ctx, c->inner, abort);
    memset(c, 0, sizeof *c);
}

const struct http_transport pht_transport_sys = {
    0, s_resolve_start, s_resolve_result, s_resolve_cancel, s_connect, s_state, s_send, s_recv, s_close, s_now,
};

int pin_http_enable_pinsys(void)
{
    pht_platform_init();
    pinsys_set_tls(&pht_transport_sys, pht_terr_string);
    return PIN_HTTP_OK;
}
