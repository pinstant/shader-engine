/* pin_http.h - pollable HTTP/1.1 + verified HTTPS client for apps and games.
 *
 * Copyright (c) 2026 The Pinstant SDK authors
 * SPDX-License-Identifier: MIT
 *
 * Link it with "build": {"libs": ["pinhttp"]} in pin.json (pin adds libpinsys
 * and libmbedtls). The program needs "permissions": ["net"]. Full guide:
 * docs/https.md.
 *
 * Model: nothing blocks and there are no threads. Start requests, call
 * pin_http_poll() once per frame (or more often), and pull the response body
 * out of each request's bounded buffer with pin_http_read()/pin_http_peek().
 * A request whose buffer is full stops reading from its socket (TCP flow
 * control stalls the server) until the app consumes bytes: backpressure.
 * pin_http_poll() does at most about poll_budget_us of work (default 1 ms):
 * DNS, TCP, the TLS handshake (in slices), decryption and parsing all happen
 * inside it, so input and lifecycle events keep being serviced.
 *
 *   struct pin_http_request rq;
 *   pin_http_request_init(&rq);
 *   rq.url = "https://example.org/data.json";
 *   pin_http *h;
 *   int e = pin_http_start(&rq, &h);           // PIN_HTTP_OK or PIN_HTTP_E_*
 *   ... every frame:
 *   pin_http_poll();
 *   long n = pin_http_read(h, buf, sizeof buf); // > 0 bytes, 0 nothing yet,
 *                                               // PIN_E_EOF finished, < 0 error
 *   pin_http_close(h);                          // any time: cancels and frees all
 *
 * HTTPS: TLS 1.2 and 1.3 (mbedTLS 3.6 LTS), SNI, certificate chain, host name
 * and validity dates are always checked against the system's trusted roots
 * (Mozilla's set). There is no way to turn verification off. Keys come only
 * from the hardware RNG (sys_random); dates only from the platform clock
 * (time_utc), which must be at least PIN_TIME_ESTIMATED. See docs/https.md.
 */
#ifndef PIN_HTTP_H
#define PIN_HTTP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIN_HTTP_API_VERSION 1

/* ---- results (all < 0 are errors; distinct from the kernel's PIN_E_*) ---- */
#define PIN_HTTP_OK                     0
#define PIN_HTTP_E_URL               (-101)  /* bad or unsupported URL */
#define PIN_HTTP_E_DNS               (-102)  /* host name did not resolve */
#define PIN_HTTP_E_CONNECT           (-103)  /* network down, refused, reset while connecting */
#define PIN_HTTP_E_TIMEOUT           (-104)  /* no progress for timeout_ms */
#define PIN_HTTP_E_CLOSED            (-105)  /* connection lost mid-response (after retries) */
#define PIN_HTTP_E_PROTO             (-106)  /* malformed HTTP response */
#define PIN_HTTP_E_NOMEM             (-107)  /* out of memory */
#define PIN_HTTP_E_BUSY              (-108)  /* too many requests at once (16) */
#define PIN_HTTP_E_RANGE             (-109)  /* resuming an interrupted transfer was impossible */
#define PIN_HTTP_E_TLS               (-110)  /* TLS handshake failed (alert, no common version/suite) */
#define PIN_HTTP_E_CERT_UNTRUSTED    (-111)  /* chain does not end at a trusted root */
#define PIN_HTTP_E_CERT_HOSTNAME     (-112)  /* certificate is not for this host name */
#define PIN_HTTP_E_CERT_EXPIRED      (-113)  /* a certificate in the chain has expired */
#define PIN_HTTP_E_CERT_NOT_YET_VALID (-114) /* a certificate in the chain is not valid yet */
#define PIN_HTTP_E_CERT              (-115)  /* other certificate problem (signature, key usage, weak key) */
#define PIN_HTTP_E_TIME              (-116)  /* UTC unknown (time_utc PIN_TIME_UNKNOWN): dates can't be checked */
#define PIN_HTTP_E_ENTROPY           (-117)  /* hardware RNG unavailable: no secure keys */
#define PIN_HTTP_E_REDIRECT          (-118)  /* too many redirects, bad Location, or https -> http */
#define PIN_HTTP_E_STATUS            (-119)  /* status >= 400 and PIN_HTTP_F_STATUS_ERRORS */
#define PIN_HTTP_E_CANCELLED         (-120)  /* pin_http_close() (only seen by on_header callers) */
#define PIN_HTTP_E_NOSYS             (-121)  /* kernel without net / sys_random, or no "net" permission */
#define PIN_HTTP_E_ABORTED           (-122)  /* on_header or body_read returned < 0 */
#define PIN_HTTP_E_STALE             (-123)  /* pin_http_discard_connections() hit a transfer that
                                                can't be resumed (start it again) */
#define PIN_HTTP_E_TRUST             (-124)  /* the trusted-root store could not be loaded */

/* ---- request states (pin_http_state) ---- */
#define PIN_HTTP_S_PREPARE   1   /* waiting for the clock / RNG / root store (https only) */
#define PIN_HTTP_S_RESOLVE   2   /* DNS */
#define PIN_HTTP_S_CONNECT   3   /* TCP connect + TLS handshake */
#define PIN_HTTP_S_WAIT      4   /* request sent, waiting for the response head */
#define PIN_HTTP_S_BODY      5   /* status and headers known (pin_http_info), body arriving */
#define PIN_HTTP_S_DONE      6   /* response complete (buffered bytes may remain to read) */
#define PIN_HTTP_S_FAILED    7   /* pin_http_error() says why */

/* ---- request flags ---- */
#define PIN_HTTP_F_STATUS_ERRORS  (1u << 0)  /* a final status >= 400 fails with PIN_HTTP_E_STATUS */
#define PIN_HTTP_F_NO_REDIRECTS   (1u << 1)  /* report 3xx responses instead of following them */
#define PIN_HTTP_F_ALLOW_HTTP_REDIRECT (1u << 2) /* allow https -> http redirects (credentials never follow) */
#define PIN_HTTP_F_TLS12_ONLY     (1u << 3)  /* cap at TLS 1.2 (its ECDSA handshakes run in smaller slices) */
#define PIN_HTTP_F_REQUIRE_SYNCED (1u << 4)  /* https: PIN_TIME_ESTIMATED is not good enough */

typedef struct pin_http pin_http;

struct pin_http_request {
    const char *method;          /* "GET" (default), "POST", "HEAD", "PUT", "DELETE"... */
    const char *url;             /* http:// or https://; copied */
    const char *headers;         /* extra raw header lines, each ending "\r\n"; copied */
    const char *bearer;          /* "Authorization: Bearer <token>"; copied; only sent to the
                                    original origin (scheme, host, port) */
    const char *content_type;    /* of the request body, e.g. "application/json" */
    const void *body;            /* request body (copied), body_len bytes ... */
    size_t      body_len;
    /* ... or streamed: fill up to max bytes of the body from offset off (may be
     * called again from 0 after a redirect or retry). Return bytes, < 0 to abort. */
    long      (*body_read)(void *user, uint64_t off, void *buf, size_t max);
    uint64_t    body_read_len;   /* total length of the streamed body */
    int64_t     range_from;      /* >= 0: "Range: bytes=from-[to]"; default -1 (whole) */
    int64_t     range_to;        /* inclusive; -1 = to the end */
    uint32_t    timeout_ms;      /* connect + inactivity timeout; default 15000 */
    int         max_retries;     /* transport retries of idempotent requests; default 3, -1 none */
    int         max_redirects;   /* default 5; 0 = PIN_HTTP_F_NO_REDIRECTS */
    uint32_t    buffer_bytes;    /* response buffer; default 65536, minimum 4096 */
    uint32_t    flags;           /* PIN_HTTP_F_* */
    /* every response header of the final response, from inside pin_http_poll;
     * return < 0 to abort (PIN_HTTP_E_ABORTED) */
    int       (*on_header)(void *user, const char *name, const char *value);
    void       *user;
};

struct pin_http_info {
    int      state;              /* PIN_HTTP_S_* */
    int      error;              /* PIN_HTTP_OK or PIN_HTTP_E_* */
    int      status;             /* HTTP status of the final response (0 before headers) */
    int64_t  content_length;     /* -1 unknown (chunked / close-delimited) */
    int64_t  total_size;         /* Content-Range ".../total", else content_length of a 200 */
    int64_t  range_start;        /* offset of the first body byte (206), else 0 */
    uint64_t received;           /* body bytes received into the buffer */
    uint64_t consumed;           /* body bytes the app has read */
    uint32_t buffered;           /* received - consumed */
    int      redirects;          /* redirects followed */
    int      attempts;           /* connections used by the last hop (1 = no retry) */
    int      tls_version;        /* 0 plain HTTP, 12 or 13 */
    char     tls_suite[48];      /* e.g. "TLS1-3-CHACHA20-POLY1305-SHA256" */
    uint32_t cert_flags;         /* mbedTLS X.509 verify flags of a certificate failure */
    int      time_quality;       /* PIN_TIME_* the certificate dates were checked against */
    uint32_t handshake_ms;       /* TCP connect start -> TLS handshake done (last connection) */
    const char *final_url;       /* URL of the final response (after redirects) */
    char     content_type[96];
    char     etag[96];
    char     location[512];      /* Location of a reported (not followed) 3xx, truncated */
    int      tls_resumed;        /* 1: the last TLS connection resumed an earlier session (no chain check, cheaper) */
};

/* Optional global settings (call before the first request; again to change). */
struct pin_http_config {
    uint32_t    poll_budget_us;  /* work per pin_http_poll(); default 1000 */
    uint32_t    time_wait_ms;    /* https with an unknown clock waits this long for the platform's
                                    SNTP before PIN_HTTP_E_TIME; default 10000 */
    uint32_t    ecc_max_ops;     /* restartable-ECC slice (mbedtls_ecp_set_max_ops); default 400 */
    const char *extra_ca_pem;    /* PEM certificates trusted in addition to the system roots */
    size_t      extra_ca_pem_len;/* its length (a terminating 0 may be included or not) */
    uint32_t    flags;           /* PIN_HTTP_CFG_* */
};
#define PIN_HTTP_CFG_ONLY_EXTRA_CA (1u << 0)   /* trust only extra_ca_pem (private servers, tests) */

struct pin_http_stats {
    uint64_t heap_now, heap_peak;      /* bytes held by libpinhttp + mbedTLS (incl. buffers, roots) */
    uint32_t requests;                 /* open pin_http handles */
    uint32_t sockets;                  /* TCP connections (active + kept alive) */
    uint32_t tls_sessions;             /* TLS contexts */
    uint32_t roots;                    /* trusted roots loaded */
    uint32_t poll_us_last, poll_us_max;/* pin_http_poll() durations */
    uint32_t handshakes;               /* TLS handshakes completed */
    uint32_t handshake_ms_last, handshake_ms_max;
    uint32_t handshake_slice_us_max;   /* longest single handshake slice (one crypto step) */
    uint32_t handshakes_resumed;       /* of those, resumed sessions (TLS tickets) */
    uint32_t sessions_kept;            /* hosts with a session ready to resume (at most 8) */
};

void        pin_http_request_init(struct pin_http_request *rq);
int         pin_http_configure(const struct pin_http_config *cfg);
int         pin_http_start(const struct pin_http_request *rq, pin_http **out);
int         pin_http_poll(void);                          /* -> number of unfinished requests */
long        pin_http_read(pin_http *h, void *buf, size_t n);
const void *pin_http_peek(pin_http *h, size_t *n);        /* contiguous buffered bytes, no copy */
void        pin_http_consume(pin_http *h, size_t n);      /* after peek */
int         pin_http_state(const pin_http *h);            /* PIN_HTTP_S_* */
int         pin_http_error(const pin_http *h);            /* PIN_HTTP_OK or PIN_HTTP_E_* */
const struct pin_http_info *pin_http_info(const pin_http *h);
void        pin_http_close(pin_http *h);                  /* cancel (any state) and free */
/* After a resume from suspend, PIN_EV_NET_CHANGED or a network switch: drop
 * every connection. Running GETs reconnect and continue with Range; transfers
 * that can't be resumed fail with PIN_HTTP_E_STALE. */
void        pin_http_discard_connections(void);
void        pin_http_shutdown(void);                      /* close everything, free the root store */
void        pin_http_stats(struct pin_http_stats *out);
const char *pin_http_strerror(int err);

/* libpinsys / libpinshell over this library: their requests (store and
 * account calls, downloads, installs, libpinshell's async requests) may then
 * use https:// URLs, verified like pin_http's (same roots, time wait and
 * budget from pin_http_configure; TLS 1.2 + 1.3, session resumption). Call
 * once, before or after pinsys_init. Link "pinhttp" (it brings pinsys). */
int         pin_http_enable_pinsys(void);

/* application/x-www-form-urlencoded / URL component escaping: appends
 * "name=value" (with '&' when out is not empty). -> 0, or -1 if out is full. */
int         pin_http_form_add(char *out, size_t cap, const char *name, const char *value);
size_t      pin_http_urlencode(char *out, size_t cap, const char *s);

#ifdef __cplusplus
}
#endif
#endif
