// pin_http_int.h - libpinhttp internals shared by pin_http.c, pin_tls.c and
// pin_trust.c. Not installed; apps use <pinstant/pin_http.h>.
//
// Copyright (c) 2026 The Pinstant SDK authors
// SPDX-License-Identifier: MIT
#ifndef PIN_HTTP_INT_H
#define PIN_HTTP_INT_H

#include <stdint.h>
#include <stddef.h>
#include "http.h"

// ---- final transport errors (<= HTTP_T_FATAL: no retry; http_req.terr) ----
#define TLS_F_HANDSHAKE  (-1001)
#define TLS_F_UNTRUSTED  (-1002)
#define TLS_F_HOSTNAME   (-1003)
#define TLS_F_EXPIRED    (-1004)
#define TLS_F_FUTURE     (-1005)
#define TLS_F_CERT       (-1006)
#define TLS_F_TIME       (-1007)
#define TLS_F_ENTROPY    (-1008)
#define TLS_F_NOMEM      (-1009)
#define TLS_F_TRUST      (-1010)

// ---- the work budget of the current pin_http_poll() ----
uint64_t pht_now_us(void);
void     pht_budget_start(uint32_t us);
int      pht_budget_left(void);           // 1 while the poll may keep working

// ---- counted heap (mbedTLS and libpinhttp) ----
void    *pht_calloc(size_t n, size_t sz);
void     pht_free(void *p);
char    *pht_strdup(const char *s);
void     pht_heap(uint64_t *now, uint64_t *peak);

// ---- pin_tls.c: transports (plain and TLS) over the pin_abi net calls ----
void     pht_platform_init(void);                 // mbedTLS heap + clock hooks (idempotent)
extern const struct http_transport pht_transport;        // TLS 1.2 + 1.3
extern const struct http_transport pht_transport_tls12;  // TLS 1.2 only
extern const struct http_transport pht_transport_sys;    // pin_sys.c: for libpinsys (prepares itself)
int      pht_tls_prepare(uint32_t started_ms, uint32_t time_wait_ms, int require_synced,
                         int *time_quality);              // 1 ready, 0 wait, < 0 TLS_F_*
void     pht_tls_set_ecc_ops(uint32_t ops);
void     pht_tls_conn_info(int handle, int *version, char *suite, size_t cap,
                           uint32_t *cert_flags, uint32_t *handshake_ms);
void     pht_tls_counts(uint32_t *sockets, uint32_t *tls, uint32_t *handshakes,
                        uint32_t *hs_ms_last, uint32_t *hs_ms_max, uint32_t *slice_us_max);
void     pht_tls_shutdown(void);
int      pht_tls_conn_resumed(int handle);           // 1 = this TLS connection resumed a session
uint32_t pht_tls_resumed_count(void);
void     pht_tls_forget_sessions(void);             // the roots changed: no resuming what they verified
uint32_t pht_tls_sessions_kept(void);
uint32_t pht_tls_last_cert_flags(void);

// ---- pin_trust.c: the trusted-root store ----
struct mbedtls_x509_crt;
int      pht_trust_set_extra(const char *pem, size_t len, int only_extra);
int      pht_trust_poll(void);                    // 1 loaded, 0 loading (budget used), < 0 failed
struct mbedtls_x509_crt *pht_trust_chain(void);   // valid after pht_trust_poll() == 1
uint32_t pht_trust_count(void);
void     pht_trust_free(void);

// ---- pin_http.c: for pin_sys.c ----
int         pht_in_poll(void);                    // 1 inside pin_http_poll (its budget is running)
uint32_t    pht_cfg_budget_us(void);
uint32_t    pht_cfg_time_wait_ms(void);
const char *pht_terr_string(int terr);            // TLS_F_* -> pin_http_strerror text
#endif
