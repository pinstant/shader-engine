// pin_tls.c - libpinhttp's socket transport for http.c: plain TCP and
// verified TLS (mbedTLS 3.6) over the kernel's non-blocking net_* calls.
//
// Copyright (c) 2026 The Pinstant SDK authors
// SPDX-License-Identifier: MIT
//
// Policies (docs/https.md):
//  - Entropy: only the hardware RNG (pin_abi sys_random). The first read
//    after boot may fail, so pht_tls_prepare() retries for up to 1 s (one try
//    per poll, never blocking), then fails with TLS_F_ENTROPY. There is no
//    other source and no weak fallback.
//  - Time: certificate dates are checked against time_utc. Quality UNKNOWN
//    waits for the platform clock (SNTP) up to time_wait_ms, then fails with
//    TLS_F_TIME; it is checked again before every handshake.
//  - Verification is always on (MBEDTLS_SSL_VERIFY_REQUIRED, SNI + host name).
//  - Work: every call stops at the poll budget. The handshake runs in steps
//    (mbedtls_ssl_handshake_step); TLS 1.2 ECDHE-ECDSA handshakes also slice
//    their ECC and chain verification (MBEDTLS_ECP_RESTARTABLE).
//  - Resumption: the session (TLS 1.2 ticket or session id, TLS 1.3 ticket)
//    of a verified connection is kept per host:port and TLS variant, used
//    once by the next connection there, which then skips the certificate
//    chain and the server's signature. TLS 1.3 resumes with a fresh ECDHE.
//    Forgotten when the trusted roots change and at shutdown.

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <pinstant/pin.h>
#include "pin_http_int.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/entropy.h"
#include "psa/crypto.h"

#define A (__pin_abi)
#define NT 12                               // http.c has 8 connections; spares for closing ones

// BIO errors (mbedTLS's net_sockets values; that module is not built)
#define BIO_RESET   (-0x0050)
#define BIO_SEND    (-0x004E)

// ---------------------------------------------------------------- budget --
static uint64_t deadline_us;
uint64_t pht_now_us(void) { return A->time_us(); }
void pht_budget_start(uint32_t us) { deadline_us = pht_now_us() + us; }
int pht_budget_left(void) { return pht_now_us() < deadline_us; }

// ------------------------------------------------------------------ heap --
// 16-byte header keeps the alignment malloc gives and records the size.
static uint64_t heap_now, heap_peak;
void *pht_calloc(size_t n, size_t sz)
{
    if (sz && n > (SIZE_MAX - 16) / sz) return 0;
    size_t b = n * sz;
    uint8_t *p = calloc(1, b + 16);
    if (!p) return 0;
    *(size_t *)p = b;
    heap_now += b;
    if (heap_now > heap_peak) heap_peak = heap_now;
    return p + 16;
}
void pht_free(void *q)
{
    if (!q) return;
    uint8_t *p = (uint8_t *)q - 16;
    heap_now -= *(size_t *)p;
    free(p);
}
char *pht_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = pht_calloc(1, n);
    if (d) memcpy(d, s, n);
    return d;
}
void pht_heap(uint64_t *now, uint64_t *peak) { if (now) *now = heap_now; if (peak) *peak = heap_peak; }

// ------------------------------------------------------- platform hooks --
// Entropy: the BCM2711 RNG200 via sys_random. Any failure is reported as a
// failed source; mbedTLS then refuses to seed (no weaker data, ever).
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen)
{
    (void)data;
    *olen = 0;
    if (!PIN_ABI_HAS(A, sys_random) || !A->sys_random) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    while (*olen < len) {
        uint32_t n = (uint32_t)((len - *olen) > 65536 ? 65536 : len - *olen);
        if (A->sys_random(out + *olen, n) != (int)n) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        *olen += n;
    }
    return 0;
}

mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)(A->time_us() / 1000); }

static mbedtls_time_t tls_time(mbedtls_time_t *t)
{
    int64_t us = 0;
    A->time_utc(&us);
    mbedtls_time_t s = (mbedtls_time_t)(us / 1000000);
    if (t) *t = s;
    return s;
}

// ------------------------------------------------------------ global TLS --
static int g_ready;                         // entropy + DRBG + PSA + config done
static uint32_t ent_start_ms;               // first entropy attempt of the current window
static int ent_trying;
static mbedtls_entropy_context g_ent;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_ssl_config g_conf[2];        // [0] TLS 1.2..1.3, [1] TLS 1.2 only
static uint32_t g_ecc_ops = 400;
static int g_time_waited;                   // the one-time wait for SYNCED has run out

// The client's preferences: no AES instructions on the Cortex-A72, so
// ChaCha20-Poly1305 first; ECDHE only (forward secrecy), AEAD only.
static const int suites[] = {
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    0
};
static const uint16_t groups[] = {
    MBEDTLS_SSL_IANA_TLS_GROUP_X25519,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1,
    MBEDTLS_SSL_IANA_TLS_GROUP_NONE
};
static const char *alpn[] = { "http/1.1", 0 };

static int conf_init(mbedtls_ssl_config *c, int tls12_only)
{
    mbedtls_ssl_config_init(c);
    if (mbedtls_ssl_config_defaults(c, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT)) return -1;
    mbedtls_ssl_conf_authmode(c, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(c, mbedtls_ctr_drbg_random, &g_drbg);
    mbedtls_ssl_conf_min_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(c, tls12_only ? MBEDTLS_SSL_VERSION_TLS1_2 : MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(c, suites);
    mbedtls_ssl_conf_groups(c, groups);
    mbedtls_ssl_conf_alpn_protocols(c, alpn);
    mbedtls_ssl_conf_ca_chain(c, pht_trust_chain(), 0);
#ifdef MBEDTLS_SSL_SESSION_TICKETS
    mbedtls_ssl_conf_session_tickets(c, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
    mbedtls_ssl_conf_tls13_key_exchange_modes(c, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL |
                                                 MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL);
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(c, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
#endif
#endif
    return 0;
}

// The one-time set-up in stages, each its own slice of a poll (seeding alone
// is ~1.4 ms on a desktop). 1 ready, 0 not yet, < 0 TLS_F_*.
enum { G_PROBE, G_SEED, G_PSA, G_CONF, G_READY };
static int g_stage = G_PROBE;

static void global_undo(void)
{
    if (g_stage > G_CONF) { mbedtls_ssl_config_free(&g_conf[0]); mbedtls_ssl_config_free(&g_conf[1]); }
    if (g_stage > G_PSA) mbedtls_psa_crypto_free();
    if (g_stage > G_SEED) { mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_ent); }
    g_stage = G_PROBE;
    g_ready = 0;
}

static int global_setup(void)
{
    while (!g_ready) {
        if (!pht_budget_left()) return 0;
        switch (g_stage) {
        case G_PROBE: {
            uint32_t now_ms = (uint32_t)(pht_now_us() / 1000);
            if (!ent_trying) { ent_trying = 1; ent_start_ms = now_ms; }
            unsigned char probe[32];
            size_t got;
            int r = mbedtls_hardware_poll(0, probe, sizeof probe, &got);
            mbedtls_platform_zeroize(probe, sizeof probe);
            if (r) {
                if (now_ms - ent_start_ms < 1000) return 0;   // the RNG may need a moment after boot
                ent_trying = 0;                               // a later request gets a new window
                return TLS_F_ENTROPY;
            }
            ent_trying = 0;
            g_stage = G_SEED;
            break;
        }
        case G_SEED: {
            static const unsigned char pers[] = "pinstant-libpinhttp";
            mbedtls_entropy_init(&g_ent);
            mbedtls_ctr_drbg_init(&g_drbg);
            if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_ent, pers, sizeof pers - 1)) {
                mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_ent);
                g_stage = G_PROBE;
                return TLS_F_ENTROPY;
            }
            g_stage = G_PSA;
            break;
        }
        case G_PSA:                                       // TLS 1.3 key schedule, seeded the same way
            if (psa_crypto_init() != PSA_SUCCESS) { g_stage = G_PSA; global_undo(); return TLS_F_ENTROPY; }
            g_stage = G_CONF;
            break;
        case G_CONF:
            if (conf_init(&g_conf[0], 0) || conf_init(&g_conf[1], 1)) {
                mbedtls_ssl_config_free(&g_conf[0]); mbedtls_ssl_config_free(&g_conf[1]);
                g_stage = G_CONF;
                global_undo();
                return TLS_F_NOMEM;
            }
            mbedtls_ecp_set_max_ops(g_ecc_ops);
            g_stage = G_READY;
            g_ready = 1;
            break;
        }
    }
    return 1;
}

void pht_tls_set_ecc_ops(uint32_t ops)
{
    g_ecc_ops = ops ? ops : 400;
    if (g_ready) mbedtls_ecp_set_max_ops(g_ecc_ops);
}

// Before any mbedTLS call (the root store parses certificates too).
void pht_platform_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    mbedtls_platform_set_calloc_free(pht_calloc, pht_free);
    mbedtls_platform_set_time(tls_time);
}

int pht_tls_prepare(uint32_t started_ms, uint32_t time_wait_ms, int require_synced, int *tq)
{
    pht_platform_init();
    // 1. the clock
    int64_t us;
    int q = A->time_utc(&us);
    if (tq) *tq = q;
    uint32_t waited = (uint32_t)(pht_now_us() / 1000) - started_ms;
    if (q < PIN_TIME_ESTIMATED) {
        if (waited < time_wait_ms) return 0;
        return TLS_F_TIME;
    }
    if (q < PIN_TIME_SYNCED && !g_time_waited) {           // give SNTP a moment once per session
        if (waited < time_wait_ms && waited < 3000) return 0;
        if (!require_synced) g_time_waited = 1;
    }
    if (q < PIN_TIME_SYNCED && require_synced) return waited < time_wait_ms ? 0 : TLS_F_TIME;
    // 2. the trusted roots (bounded slices)
    int t = pht_trust_poll();
    if (t <= 0) return t < 0 ? TLS_F_TRUST : 0;
    // 3. entropy, DRBG, PSA, the configurations
    int g = global_setup();
    if (g <= 0) return g;
    return 1;
}

// ----------------------------------------------------------- connections --
enum { P_FREE, P_TCP, P_HANDSHAKE, P_OPEN, P_FAILED };
struct tconn {
    int phase, sock, tls, variant, err;
    mbedtls_ssl_context ssl;
    uint64_t t_start_us;
    uint32_t hs_ms, cert_flags;
    int version;
    int verified, resumed, offered;          // chain verified here / session resumed / a saved one offered
    uint16_t port;
    char host[256];
};
static struct tconn tc[NT];
static uint32_t n_sockets, n_tls, n_handshakes, hs_ms_last, hs_ms_max, slice_us_max, n_resumed;

// ------------------------------------------------------ session resumption --
#ifdef MBEDTLS_SSL_SESSION_TICKETS
#define NS 8                                // hosts remembered
#define SESSION_MAX_MS (2u * 3600 * 1000)   // never offer one older than this (servers' own limits apply too)
struct sess {
    int used, variant;
    uint16_t port;
    uint32_t at_ms;
    char host[256];
    mbedtls_ssl_session s;
};
static struct sess sc[NS];

static void sc_drop(struct sess *e)
{
    if (!e->used) return;
    mbedtls_ssl_session_free(&e->s);
    memset(e, 0, sizeof *e);
}
static struct sess *sc_find(const char *host, uint16_t port, int variant)
{
    uint32_t now = (uint32_t)(pht_now_us() / 1000);
    for (int i = 0; i < NS; i++) {
        struct sess *e = &sc[i];
        if (!e->used) continue;
        if (now - e->at_ms > SESSION_MAX_MS) { sc_drop(e); continue; }
        if (e->port == port && e->variant == variant && !strcmp(e->host, host)) return e;
    }
    return 0;
}
// Keep the session of a verified (or verified-then-resumed) connection.
static void sc_save(struct tconn *c)
{
    struct sess *e = sc_find(c->host, c->port, c->variant);
    if (e) sc_drop(e);
    for (int i = 0; i < NS && !e; i++) if (!sc[i].used) e = &sc[i];
    if (!e) {                                             // the oldest goes
        e = &sc[0];
        for (int i = 1; i < NS; i++) if (sc[i].at_ms < e->at_ms) e = &sc[i];
        sc_drop(e);
    }
    mbedtls_ssl_session_init(&e->s);
    if (mbedtls_ssl_get_session(&c->ssl, &e->s)) { mbedtls_ssl_session_free(&e->s); memset(e, 0, sizeof *e); return; }
    e->used = 1;
    e->variant = c->variant;
    e->port = c->port;
    e->at_ms = (uint32_t)(pht_now_us() / 1000);
    snprintf(e->host, sizeof e->host, "%s", c->host);
}
void pht_tls_forget_sessions(void) { for (int i = 0; i < NS; i++) sc_drop(&sc[i]); }
uint32_t pht_tls_sessions_kept(void) { uint32_t n = 0; for (int i = 0; i < NS; i++) n += sc[i].used; return n; }
#else
void pht_tls_forget_sessions(void) {}
uint32_t pht_tls_sessions_kept(void) { return 0; }
#endif

// Called for each certificate of a chain being verified: only to learn that
// this handshake verified one (a resumed one doesn't). Leaves the flags alone.
static int on_verify(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)crt; (void)depth; (void)flags;
    ((struct tconn *)p)->verified = 1;
    return 0;
}
static uint32_t last_cert_flags;            // of the last verification failure (http.c frees the conn)
uint32_t pht_tls_last_cert_flags(void) { return last_cert_flags; }

static int bio_send(void *ctx, const unsigned char *p, size_t n)
{
    struct tconn *c = ctx;
    int64_t k = A->net_send(c->sock, p, n);
    if (k == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (k < 0) return BIO_SEND;
    return (int)k;
}

static int bio_recv(void *ctx, unsigned char *p, size_t n)
{
    struct tconn *c = ctx;
    int64_t k = A->net_recv(c->sock, p, n);
    if (k == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    if (k == PIN_E_EOF) return 0;
    if (k < 0) return BIO_RESET;
    return (int)k;
}

static int t_resolve_start(void *x, const char *host) { (void)x; return A->net_resolve_start(host); }
static int t_resolve_result(void *x, int h, uint32_t *ip) { (void)x; return A->net_resolve_result(h, ip); }
static void t_resolve_cancel(void *x, int h) { (void)x; A->net_resolve_cancel(h); }
static uint32_t t_now(void *x) { (void)x; return (uint32_t)(A->time_us() / 1000); }

static int t_connect(void *x, uint32_t ip, uint16_t port, int tls, const char *host)
{
    int variant = *(const int *)x;
    int i = 0;
    while (i < NT && tc[i].phase != P_FREE) i++;
    if (i == NT) return -1;
    struct tconn *c = &tc[i];
    if (tls && !g_ready) return -1;                       // pin_http.c prepares first
    int s = A->net_tcp_connect(ip, port);
    if (s < 0) return -1;
    memset(c, 0, sizeof *c);
    c->sock = s; c->tls = tls; c->variant = variant;
    c->t_start_us = pht_now_us();
    n_sockets++;
    if (tls) {
        mbedtls_ssl_init(&c->ssl);
        n_tls++;
        if (mbedtls_ssl_setup(&c->ssl, &g_conf[variant]) || mbedtls_ssl_set_hostname(&c->ssl, host)) {
            mbedtls_ssl_free(&c->ssl);
            n_tls--;
            A->net_abort(s);
            n_sockets--;
            c->phase = P_FREE;
            return -1;
        }
        mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, 0);
        mbedtls_ssl_set_verify(&c->ssl, on_verify, c);
        c->port = port;
        snprintf(c->host, sizeof c->host, "%s", host);
#ifdef MBEDTLS_SSL_SESSION_TICKETS
        struct sess *e = sc_find(host, port, variant);
        if (e) {                                          // single use: the new connection saves its own
            c->offered = mbedtls_ssl_set_session(&c->ssl, &e->s) == 0;
            sc_drop(e);
        }
#endif
    }
    c->phase = P_TCP;
    return i;
}

static int cert_error(uint32_t f)
{
    if (f & (MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_MISSING)) return TLS_F_UNTRUSTED;
    if (f & MBEDTLS_X509_BADCERT_CN_MISMATCH) return TLS_F_HOSTNAME;
    if (f & MBEDTLS_X509_BADCERT_EXPIRED) return TLS_F_EXPIRED;
    if (f & MBEDTLS_X509_BADCERT_FUTURE) return TLS_F_FUTURE;
    return TLS_F_CERT;
}

// Run handshake steps until done, blocked on the network, or out of budget.
static int handshake(struct tconn *c)
{
    for (;;) {
        if (mbedtls_ssl_is_handshake_over(&c->ssl)) {
            c->phase = P_OPEN;
            c->version = mbedtls_ssl_get_version_number(&c->ssl) == MBEDTLS_SSL_VERSION_TLS1_3 ? 13 : 12;
            c->hs_ms = (uint32_t)((pht_now_us() - c->t_start_us) / 1000);
            n_handshakes++;
            hs_ms_last = c->hs_ms;
            if (c->hs_ms > hs_ms_max) hs_ms_max = c->hs_ms;
            c->resumed = c->offered && !c->verified;
            n_resumed += (uint32_t)c->resumed;
#ifdef MBEDTLS_SSL_SESSION_TICKETS
            if (c->version == 12) sc_save(c);             // TLS 1.3 tickets come after the handshake
#endif
            return HTTP_T_OPEN;
        }
        if (!pht_budget_left()) return HTTP_T_CONNECTING;
        uint64_t t0 = pht_now_us();
        int r = mbedtls_ssl_handshake_step(&c->ssl);
        uint32_t d = (uint32_t)(pht_now_us() - t0);
        if (d > slice_us_max) slice_us_max = d;
        if (r == 0 || r == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) continue;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return HTTP_T_CONNECTING;
#ifdef MBEDTLS_SSL_SESSION_TICKETS
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) { sc_save(c); continue; }
#endif
        c->phase = P_FAILED;
        if (r == BIO_RESET || r == BIO_SEND || r == MBEDTLS_ERR_SSL_CONN_EOF) {
            c->err = -2;                                  // the network: http.c may retry
        } else if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            c->cert_flags = last_cert_flags = mbedtls_ssl_get_verify_result(&c->ssl);
            c->err = cert_error(c->cert_flags);
        } else if (r == MBEDTLS_ERR_SSL_ALLOC_FAILED) {
            c->err = TLS_F_NOMEM;
        } else {
            c->err = TLS_F_HANDSHAKE;
        }
        return c->err;
    }
}

static int t_state(void *x, int h)
{
    (void)x;
    if (h < 0 || h >= NT || tc[h].phase == P_FREE) return -1;
    struct tconn *c = &tc[h];
    if (c->phase == P_FAILED) return c->err;
    int st = A->net_state(c->sock);
    if (st < 0) return st == PIN_E_EOF ? HTTP_T_PEER_CLOSED : -1;
    if (c->phase == P_TCP) {
        if (st == PIN_NET_S_CONNECTING) return HTTP_T_CONNECTING;
        if (!c->tls) { c->phase = P_OPEN; return st; }
        // the clock may have been lost since the request was prepared (never accept a guess)
        int64_t us;
        if (A->time_utc(&us) < PIN_TIME_ESTIMATED) { c->phase = P_FAILED; return c->err = TLS_F_TIME; }
        c->phase = P_HANDSHAKE;
    }
    if (c->phase == P_HANDSHAKE) {
        int r = handshake(c);
        if (r != HTTP_T_OPEN) return r;
    }
    if (st == PIN_NET_S_PEER_CLOSED) return HTTP_T_PEER_CLOSED;
    return HTTP_T_OPEN;
}

static long t_send(void *x, int h, const void *p, size_t n)
{
    (void)x;
    struct tconn *c = &tc[h];
    if (!c->tls) return (long)A->net_send(c->sock, p, n);
    if (c->phase != P_OPEN) return -1;
    if (!pht_budget_left()) return 0;
    int r = mbedtls_ssl_write(&c->ssl, p, n);
    if (r >= 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) return 0;
    return -1;
}

static long t_recv(void *x, int h, void *p, size_t n)
{
    (void)x;
    struct tconn *c = &tc[h];
    if (!pht_budget_left()) return 0;
    if (!c->tls) return (long)A->net_recv(c->sock, p, n);
    if (c->phase != P_OPEN) return -1;
    for (;;) {
        int r = mbedtls_ssl_read(&c->ssl, p, n);
        if (r > 0) return r;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
#ifdef MBEDTLS_SSL_SESSION_TICKETS
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) { sc_save(c); continue; }
#endif
        if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return HTTP_T_EOF;
        return -1;
    }
}

static void t_close(void *x, int h, int abort)
{
    (void)x;
    if (h < 0 || h >= NT || tc[h].phase == P_FREE) return;
    struct tconn *c = &tc[h];
    if (c->tls) {
        if (!abort && c->phase == P_OPEN) mbedtls_ssl_close_notify(&c->ssl);   // best effort, no wait
        mbedtls_ssl_free(&c->ssl);
        n_tls--;
    }
    if (abort) A->net_abort(c->sock); else A->net_close(c->sock);
    n_sockets--;
    memset(c, 0, sizeof *c);
    c->phase = P_FREE;
}

static const int v0 = 0, v1 = 1;
const struct http_transport pht_transport = {
    (void *)&v0, t_resolve_start, t_resolve_result, t_resolve_cancel, t_connect, t_state, t_send, t_recv, t_close, t_now,
};
const struct http_transport pht_transport_tls12 = {
    (void *)&v1, t_resolve_start, t_resolve_result, t_resolve_cancel, t_connect, t_state, t_send, t_recv, t_close, t_now,
};

int pht_tls_conn_resumed(int h)
{
    return h >= 0 && h < NT && tc[h].phase == P_OPEN && tc[h].tls ? tc[h].resumed : 0;
}
uint32_t pht_tls_resumed_count(void) { return n_resumed; }

void pht_tls_conn_info(int h, int *version, char *suite, size_t cap, uint32_t *cert_flags, uint32_t *hs_ms)
{
    if (h < 0 || h >= NT || tc[h].phase == P_FREE) return;
    struct tconn *c = &tc[h];
    if (!c->tls) { if (version) *version = 0; return; }
    if (c->phase == P_OPEN) {
        if (version) *version = c->version;
        if (suite) snprintf(suite, cap, "%s", mbedtls_ssl_get_ciphersuite(&c->ssl));
        if (hs_ms) *hs_ms = c->hs_ms;
    }
    if (cert_flags && c->cert_flags) *cert_flags = c->cert_flags;
}

void pht_tls_counts(uint32_t *sockets, uint32_t *tls, uint32_t *hs, uint32_t *last, uint32_t *max, uint32_t *slice)
{
    if (sockets) *sockets = n_sockets;
    if (tls) *tls = n_tls;
    if (hs) *hs = n_handshakes;
    if (last) *last = hs_ms_last;
    if (max) *max = hs_ms_max;
    if (slice) *slice = slice_us_max;
}

void pht_tls_shutdown(void)
{
    for (int i = 0; i < NT; i++) t_close(0, i, 1);
    pht_tls_forget_sessions();
    global_undo();
    ent_trying = 0;
    g_time_waited = 0;
}
