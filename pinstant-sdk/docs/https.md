# HTTP and verified HTTPS: libpinhttp (`pin_http.h`)

`libpinhttp` is the SDK's public HTTP/1.1 client with verified TLS, for games
and ordinary apps. It never blocks, needs no threads, and does a bounded
amount of work per poll, so a frame loop keeps reading input and drawing
while DNS, TCP and the TLS handshake run.

```json
"manifest": { "type": "app", "category": "Internet", "permissions": ["net"] },
"build":    { "libs": ["pinhttp"] }
```

`"libs": ["pinhttp"]` links `libpinhttp.a`, `libpinsys.a` (its HTTP engine)
and `libmbedtls.a`. `pin package` adds `licenses/mbedtls.txt` and
`licenses/ca-roots-MPL-2.0.txt` to the package. A program needs the `"net"`
permission; `"type": "app"` with `"permissions": ["net"]` is accepted by
`pin`/`pinpkg` (apps may ask for `net`; games none in v1).

Sample: [`samples/https_get`](../samples/https_get) (a JSON GET, a form POST,
a byte range and a download, with TLS details, handshake time, poll
durations and peak heap on screen). Tests: `python tests/host/run_https_tests.py`.

## Using it

```c
#include <pinstant/pin_http.h>

struct pin_http_request rq;
pin_http_request_init(&rq);                   // GET, no range, 5 redirects, 64 KiB buffer
rq.url = "https://api.example.org/v1/items?page=2";
rq.bearer = token;                            // only ever sent to this origin
pin_http *h;
if (pin_http_start(&rq, &h) != PIN_HTTP_OK) ...;

while (!pin_quit_requested()) {               // the frame loop
    pin_input_update();
    pin_http_poll();                          // <= ~1 ms of work (poll_budget_us)
    char buf[4096];
    long n;
    while ((n = pin_http_read(h, buf, sizeof buf)) > 0) parse(buf, n);
    if (n == PIN_E_EOF) { /* complete */ }
    else if (n < 0) { /* failed: pin_http_strerror(n) */ }
    draw();
}
pin_http_close(h);                            // in any state: cancels and frees everything
```

- `pin_http_read()` returns bytes (> 0), 0 (nothing buffered yet), `PIN_E_EOF`
  (complete and fully read) or a `PIN_HTTP_E_*` error. Buffered bytes are
  always returned before the error.
- `pin_http_peek()` / `pin_http_consume()` give the buffered bytes without a
  copy (a demuxer can parse in place).
- `pin_http_info()`: status, `content_length`, `total_size` (from
  `Content-Range` or a 200's length), `range_start`, received/consumed bytes,
  redirects, `final_url`, `content_type`, `etag`, TLS version and suite,
  handshake time, the clock quality used, certificate flags of a failure.
- `pin_http_state()`: `PREPARE` (https: waiting for the clock, the RNG or the
  root store) → `RESOLVE` → `CONNECT` (TCP + TLS) → `WAIT` → `BODY` → `DONE`
  or `FAILED`.
- Up to 16 requests at once; 8 connections (kept-alive ones are reused per
  scheme, host and port).

### Bodies

- In memory: `body`/`body_len` (copied at start) plus `content_type`.
  `pin_http_form_add(buf, cap, name, value)` builds
  `application/x-www-form-urlencoded`; `pin_http_urlencode()` escapes one
  component. JSON: `content_type = "application/json"`.
- Streamed: `body_read(user, off, buf, max)` + `body_read_len`. It may be
  called again from offset 0 (retry, 307/308 redirect).
- `Content-Length` is always sent; requests are never chunked.

### Responses: buffering and backpressure

Every request has its own bounded ring buffer (`buffer_bytes`, default
64 KiB, minimum 4 KiB). When it is full, the request stops reading from its
socket: the kernel's TCP window closes and the server waits. Nothing else
grows, and a stalled consumer does not trip the inactivity timeout
(`timeout_ms` counts only time in which the client could have made
progress). Read at the rate you play. Responses of any size stream through;
`Content-Length`, chunked and close-delimited bodies are all handled, and
`Accept-Encoding: identity` is always sent (no compression).

### Ranges and resuming

`range_from`/`range_to` send `Range: bytes=from-to` (`to` -1 = to the end).
A `206` reports `range_start` and `total_size`; a `416` is reported as the
status (not an error). A GET that loses its connection mid-body is resumed
transparently with `Range` + `If-Range` (up to `max_retries`, default 3) when
the server supports ranges; if the server then ignores the range or the file
changed, the request fails with `PIN_HTTP_E_RANGE` instead of returning mixed
data.

### Redirects and credentials

301, 302, 303, 307 and 308 are followed up to `max_redirects` (default 5;
`PIN_HTTP_F_NO_REDIRECTS` reports the 3xx and its `Location` instead).
`final_url` is the URL of the final response.

- **Credentials never cross origins.** `bearer`, and `Authorization`,
  `Proxy-Authorization` and `Cookie` lines in `headers`, are sent only while
  the URL's origin (scheme, host, port) equals the origin of the URL the
  request started with.
- `https` → `http` redirects fail with `PIN_HTTP_E_REDIRECT` unless
  `PIN_HTTP_F_ALLOW_HTTP_REDIRECT` (credentials still never follow).
- 303, and 301/302 after a POST, continue as GET without the body; 307/308
  repeat the method and body.

### Status codes

Every status is a successful *transfer*: check `info->status`.
`PIN_HTTP_F_STATUS_ERRORS` turns a final status >= 400 into
`PIN_HTTP_E_STATUS` (the status stays in `info`).

### Cancel, suspend, network changes

`pin_http_close()` works in every state: it cancels the DNS lookup, aborts
the socket and frees the TLS context and buffers, including in the middle of
a handshake. Don't call it from an `on_header` callback for the same request
(it is deferred to the end of the poll if you do).

After the app is resumed from suspend (`PIN_EV_SUSPENDING` ... `PIN_EV_RESUMED`)
or on `PIN_EV_NET_CHANGED`, call **`pin_http_discard_connections()`**: idle
connections are dropped; running GETs reconnect and continue at the byte they
had reached (Range + If-Range); a request that has not received anything yet
starts again; a transfer that can't be resumed (a POST already sent, a server
without ranges) fails with `PIN_HTTP_E_STALE`. A snapshot never holds a
usable socket or TLS session. `pin_http_shutdown()` frees everything,
including the root store and the configuration.

### libpinsys and libpinshell over libpinhttp

The store and account calls, downloads and installs of libpinsys, and
libpinshell's async requests, use libpinsys's own HTTP engine, which speaks
plain http only. Link `"pinhttp"` and call **`pin_http_enable_pinsys()`**
once (before or after `pinsys_init`) and they accept `https://` servers and
stores too, verified exactly like `pin_http` requests: the same roots, time
wait, poll budget and ECC step size (`pin_http_configure`), TLS 1.2 + 1.3,
session resumption. The transport (`runtime/libpinhttp/pin_sys.c`) does the
PREPARE step itself: a TLS connection waits until the clock, the roots and
the RNG are ready, then connects. A TLS failure ends the call with
`PINSYS_E_HTTP` and `pinsys_last_error()` says why ("HTTPS: certificate is
for another host (https://...)"); without the call an `https://` request
fails with "HTTPS not available in this program". `pinsys_https_available()`
tells which. The dashboard enables it (its ELF grows by about 460 KB:
mbedTLS and the built-in roots). Store lists (`stores.json`) and the shell
server setting accept `https://host[:port]` addresses.

## Errors

| Code | Meaning |
|---|---|
| `PIN_HTTP_E_URL` | bad or unsupported URL (only `http://` and `https://`) |
| `PIN_HTTP_E_DNS` | host name did not resolve |
| `PIN_HTTP_E_CONNECT` | network down, refused, reset while connecting (after retries) |
| `PIN_HTTP_E_TIMEOUT` | no progress for `timeout_ms` (default 15 s) |
| `PIN_HTTP_E_CLOSED` | connection lost mid-response (after retries) |
| `PIN_HTTP_E_PROTO` | malformed HTTP |
| `PIN_HTTP_E_TLS` | handshake failed: alert, no common version or suite |
| `PIN_HTTP_E_CERT_UNTRUSTED` | the chain does not end at a trusted root (also self-signed) |
| `PIN_HTTP_E_CERT_HOSTNAME` | the certificate is for another host name |
| `PIN_HTTP_E_CERT_EXPIRED` / `_NOT_YET_VALID` | validity dates (checked against `time_utc`) |
| `PIN_HTTP_E_CERT` | other certificate problems (signature, key usage, weak key or hash) |
| `PIN_HTTP_E_TIME` | the clock is unknown (or not synced with `PIN_HTTP_F_REQUIRE_SYNCED`) |
| `PIN_HTTP_E_ENTROPY` | the hardware RNG failed for 1 s: no keys can be made |
| `PIN_HTTP_E_TRUST` | the trusted roots could not be loaded |
| `PIN_HTTP_E_REDIRECT` | too many redirects, bad `Location`, refused https → http |
| `PIN_HTTP_E_STATUS` | status >= 400 with `PIN_HTTP_F_STATUS_ERRORS` |
| `PIN_HTTP_E_RANGE` | a resumed transfer could not continue safely |
| `PIN_HTTP_E_STALE` | `pin_http_discard_connections()` could not resume this request |
| `PIN_HTTP_E_BUSY`, `_NOMEM`, `_NOSYS`, `_ABORTED`, `_CANCELLED` | limits, memory, no network ABI, a callback said stop, closed |

Certificate, time and entropy failures are final: they are never retried.

## TLS

- **Library:** mbedTLS **3.6.8** (the 3.6 LTS branch), vendored unmodified in
  `runtime/mbedtls/` from the upstream release tarball
  `mbedtls-3.6.8.tar.bz2` (sha256
  `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`), built
  with the SDK's configuration `runtime/mbedtls/pin/mbedtls_config_pin.h`
  (a TLS client only: no server, DTLS, external PSK, renegotiation,
  compression or CBC suites).
- **Versions:** TLS 1.2 and TLS 1.3. Nothing older. `PIN_HTTP_F_TLS12_ONLY`
  caps a request at 1.2 (see "Work per poll").
- **Cipher suites, in the client's order of preference** (the Cortex-A72 has
  no AES instructions, so ChaCha20-Poly1305 comes first; all are AEAD with
  forward secrecy):
  - TLS 1.3: `TLS_CHACHA20_POLY1305_SHA256`, `TLS_AES_128_GCM_SHA256`,
    `TLS_AES_256_GCM_SHA384`
  - TLS 1.2: `ECDHE-ECDSA-CHACHA20-POLY1305`, `ECDHE-RSA-CHACHA20-POLY1305`,
    `ECDHE-ECDSA-AES128-GCM-SHA256`, `ECDHE-RSA-AES128-GCM-SHA256`,
    `ECDHE-ECDSA-AES256-GCM-SHA384`, `ECDHE-RSA-AES256-GCM-SHA384`
- **Key exchange groups:** X25519, secp256r1, secp384r1. Certificates: RSA
  2048-4096 (PKCS#1 v1.5 and PSS), ECDSA P-256/P-384/P-521; SHA-256 or
  better (mbedTLS's default X.509 profile: SHA-1 and RSA < 2048 are refused).
- **Verification is always on:** SNI is sent, the chain must end at a trusted
  root, the host name must match (subjectAltName / CN), every certificate's
  validity dates are checked. There is no option to skip any of it. ALPN
  offers `http/1.1`.
- **Record buffers:** 16 KiB in, 4 KiB out per connection.
- **Session resumption:** the session of a verified connection (a TLS 1.3
  ticket; a TLS 1.2 ticket or session id) is kept per host:port and TLS
  variant (`PIN_HTTP_F_TLS12_ONLY` or not), for up to 8 hosts and at most
  2 hours (the server's own ticket lifetime applies too). The next new
  connection there offers it once and saves the new one it gets. A resumed
  handshake skips the certificate chain and the server's signature (the
  chain was verified when the session was made); TLS 1.3 still does a fresh
  X25519 exchange (`psk_dhe_ke`, forward secrecy kept). Sessions are
  forgotten when `pin_http_configure()` runs (the roots may change) and at
  `pin_http_shutdown()`. `pin_http_info()->tls_resumed` and
  `pin_http_stats()` (`handshakes_resumed`, `sessions_kept`) show it.
  Kept-alive connections still avoid most handshakes altogether.

### Time: how certificate dates are checked

Dates are checked against the kernel's `time_utc`. Its quality decides:

| `time_utc` quality | https behaviour |
|---|---|
| `PIN_TIME_SYNCED` | used |
| `PIN_TIME_ESTIMATED` | the first https request of a session waits up to 3 s (and at most `time_wait_ms`) for the clock to become synced, then uses the estimate. With `PIN_HTTP_F_REQUIRE_SYNCED` the request waits up to `time_wait_ms` and then fails with `PIN_HTTP_E_TIME` |
| `PIN_TIME_UNKNOWN` | the request waits (state `PREPARE`) up to `time_wait_ms` (default 10 s) and then fails with **`PIN_HTTP_E_TIME`**. Invalid or guessed dates are never accepted; the quality is checked again before every handshake |

**How the platform sets the clock** (console `src/net/nettime.c`): as soon as
the network is up, the kernel asks SNTP servers (`pool.ntp.org`,
`time.cloudflare.com`, `time.google.com`, or the server in
`sys:/system/config/time.json`), and falls back to the default store's HTTP
`Date` header; either makes the clock `SYNCED` for the session. The wall
time is kept on the system drive, which makes it `ESTIMATED` after a reboot
until the next sync. An app cannot and need not set the clock: after
`PIN_HTTP_E_TIME`, tell the user the console's clock isn't set yet (network
or time server unreachable) and retry later. `info->time_quality` says which
quality a request was checked against.

### Entropy

Keys come only from the BCM2711 hardware RNG through `sys_random` (ABI rc7).
mbedTLS's entropy module has that as its only source (`MBEDTLS_NO_PLATFORM_ENTROPY`
+ `MBEDTLS_ENTROPY_HARDWARE_ALT`); a CTR-DRBG and PSA's RNG are seeded from
it. The first read after boot can fail while the generator warms up, so
`PREPARE` retries once per poll for up to 1 s, then fails the request with
`PIN_HTTP_E_ENTROPY`. A later request tries again; there is no weak fallback.

### Trusted roots and their updates

The roots are **Mozilla's set**, as extracted by curl (`cacert.pem`,
<https://curl.se/docs/caextract.html>): currently the data of 2026-12-03,
113 roots. Sources, in order:

1. **System bundle** `sys:/system/certs/cacert.pem` if the program may read
   it and its "Certificate data from Mozilla as of" date is newer than the
   built-in one. Console OS updates ship and refresh this file, so roots can
   be added or removed without rebuilding apps (an OS package carries it as
   `certs/cacert.pem`, and staging the update installs it when it is newer than
   the copy there; an older OS never brings back removed roots). `"net"` programs may read it
   (never write it) without the `"system"` permission (console kernel
   `syspolicy.h`; earlier kernels refuse with `PIN_E_ACCES`, and the
   built-in bundle is used).
2. **Built-in bundle**, compiled into `libpinhttp` (`runtime/libpinhttp/ca_bundle.c`,
   ~120 KB DER), refreshed with every SDK release
   (`python tools/mkcabundle.py --fetch YYYY-MM-DD`; source and hash in
   `runtime/libpinhttp/ca/README.md`).
3. **App roots**: `pin_http_configure()` with `extra_ca_pem` adds PEM roots
   (a private server); with `PIN_HTTP_CFG_ONLY_EXTRA_CA` only those are trusted
   (certificate pinning, tests).

Roots are parsed lazily on the first https request, a few per poll within
the poll budget, from the read-only DER in place. They then use about 180 KB
of heap until `pin_http_shutdown()`.

**Licence of the roots:** `cacert.pem` is MPL-2.0. It is data compiled into
the program; the program is a "Larger Work" under MPL-2.0 §3.3 and keeps its
own licence (MIT, GPL-2.0 or proprietary all work). The obligations are met
by shipping the unmodified source form in the SDK
(`runtime/libpinhttp/ca/cacert.pem`) and the notice that `pin package` adds
(`licenses/ca-roots-MPL-2.0.txt`, which says where the source is).

## Work per poll

`pin_http_poll()` stops starting new work once `poll_budget_us` (default
1000 µs; `pin_http_configure()`) has been used: handshake steps, record
decryption, parsing and the root store loading all check the budget. A
single step can't be split and may overrun it:

- **TLS 1.2 with an ECDSA certificate** (`ECDHE-ECDSA`): mbedTLS's restartable
  ECC (`MBEDTLS_ECP_RESTARTABLE`, `ecc_max_ops`, default 400) slices the key
  exchange and the chain verification, so the steps stay short.
- **TLS 1.3, and TLS 1.2 with RSA certificates:** each handshake step runs
  whole: one key exchange (X25519) or one certificate-chain verification
  (RSA/ECDSA verifies) per step. These are the longest single steps.
- Each received record (up to 16 KiB) is decrypted in one go.

**Known limit: one dropped frame per full handshake on the Pi.** The longest
of those steps takes ~17 ms on the Pi 400 (see below), over a 60 Hz frame.
It is not split for now: for media apps that keep connections alive and
resume sessions it is one hitch per new host. We revisit it when SMP lets
handshakes run on another core (patching mbedTLS's TLS 1.3 state machine is
the other way, and not planned). Until then: keep connections alive, let
sessions resume, open connections before they're needed (behind a
loading screen), or use `PIN_HTTP_F_TLS12_ONLY` for an ECDSA server you
control.

Measured numbers (`pin_http_stats()` reports them in your app too):

| | Host (x86-64 desktop, Windows) | Pi 400 |
|---|---|---|
| longest handshake step, TLS 1.3 / ECDSA P-256 chain | 1.3 ms | not run (local server) |
| longest handshake step, real sites (RSA-4096, P-384) | 3-5 ms | **16.8-16.9 ms** |
| full handshake, local server | 3-5 ms | not run; real sites 155-366 ms incl. network |
| throughput, one stream | 21 MB/s (Cloudflare, Internet-bound) | 1.99 MB/s (Wi-Fi, 1 ms budget) |
| heap: one https request, test CA | 200 KB peak | not run |
| heap: built-in roots loaded + one request | 295 KB peak (180 KB is the roots) | 1.42 MB peak (4 requests at once, 256 KB buffers each: see Memory) |

Pi 400 run (2026-12-06, `samples/https_get` over Wi-Fi, RSSI -35, kernel of
03:18 that day; four requests to real sites, all TLS 1.3 ChaCha20-Poly1305):

- Longest single handshake step: **16.8-16.9 ms** in both runs. That is one
  dropped 60 Hz frame per handshake. It is a step mbedTLS can't split today
  (TLS 1.3 / RSA work is not restartable), so splitting it means patching
  mbedTLS or moving the handshake to another core.
- First request after start: worst `pin_http_poll()` **100.4 ms**, frame max
  116.8 ms. The kernel logged three `rng: timeout` during set-up: `sys_random`
  blocked while the hardware RNG warmed up. That was a kernel-side wait, not
  libpinhttp's budget; fixed in the console kernel (the RNG warms up at boot,
  `sys_random` never waits for it: `PIN_E_AGAIN` until it is warm).
- After that, 8 ms budget: worst poll 18.4 ms, frame max 35.3 ms (the
  handshake step above).
- Handshake wall time, network included: 155-366 ms.
- One 25 MB stream: 1.99 MB/s (1 ms budget) and 0.92 MB/s (8 ms budget,
  run-to-run Wi-Fi variance, not explained yet).
- Heap peak: 1.42 MB. Explained: the sample ran its four requests at once,
  each with a 256 KB response buffer (1 MB), plus the built-in roots
  (180 KB) and four TLS connections (~40 KB each while handshaking). The host
  test reproduces it (1193 KB without the roots). The sample now uses 64 KB
  buffers (~600 KB in all).
- Not run on the Pi yet: the TLS 1.2-only pass (the sample now has a switch:
  T), resumed handshakes, and the local test server.

(Host polls that include DNS are longer: the host test shim resolves names
with a blocking call; the console's resolver is asynchronous.)

To trade frame time for throughput, raise `poll_budget_us` or call
`pin_http_poll()` more than once per frame; one call per 60 Hz frame with the
default budget moves a few MB/s per stream.

## Memory

Per request: the response buffer (`buffer_bytes`, default 64 KB) + ~16 KB
(`http_req`, URL, headers). The buffers dominate when requests run at once:
host test, four at once: 425 KB with 64 KB buffers, 1193 KB with 256 KB
buffers (plus the roots). Size `buffer_bytes` to what you read per frame
(a few frames' worth of your stream rate), not to the whole response. A kept
TLS session (for resumption) holds a few KB, up to 8 of them. Per TLS connection: ~21 KB of record buffers + the peer's
certificate chain + mbedTLS state: a kept-alive connection holds ~28 KB
(host measurement), more while its handshake parses certificates. Global:
the roots (~180 KB built-in), DRBG/PSA state (~6 KB). Everything is counted in
`pin_http_stats()` (`heap_now`, `heap_peak`). Code size: ~350 KB
(mbedTLS ~210 KB, roots ~120 KB, libpinhttp ~16 KB).

## Why mbedTLS is in the SDK, not the library registry

mbedTLS and libpinhttp ship **in the SDK runtime** (`runtime/mbedtls`,
`runtime/libpinhttp`, archives `libmbedtls.a`, `libpinhttp.a`) rather than as
a `pin add mbedtls` registry library:

- **One maintained build, one policy.** The TLS configuration (versions,
  suites, verification always on, entropy only from `sys_random`, dates only
  from `time_utc`) is a platform policy. A registry library can be
  overridden per game (`overrides`, `cflags`, features), which would let a
  build weaken it; the SDK's archive is built one way for everyone.
- **Security fixes reach every app with the SDK.** mbedTLS patch releases go
  into the next SDK release; apps relink. A registry version would stay at
  whatever each game locked.
- **Size is the same either way.** Programs link statically; `--gc-sections`
  keeps only what is used, and apps that don't list `pinhttp` get none of it.
  (A shared, kernel-resident TLS stack would need new kernel ABI and is not
  proposed.)
- **The HTTP engine is shared:** libpinhttp reuses libpinsys's `http.c`
  (streaming, chunked, Range/If-Range resume, keep-alive, retries) through a
  per-request transport; there is no second HTTP client.

A registry `mbedtls` package for games that want the raw crypto/TLS API can
come later; it must declare `"provides": ["mbedtls"]` so it can't be linked
together with `pinhttp`.

## Licences

| Part | Licence | Notes |
|---|---|---|
| libpinhttp, libpinsys (`http.c`) | MIT | SDK code |
| mbedTLS 3.6.8 | Apache-2.0 OR GPL-2.0-or-later | the program's licence picks: MIT/proprietary apps use it under Apache-2.0 (ship its licence: `pin package` adds `licenses/mbedtls.txt`); GPL-2.0 programs (the console, the Quake port) use it under GPL-2.0-or-later, which is compatible with GPL-2.0 |
| Mozilla roots (`cacert.pem`, `ca_bundle.c`) | MPL-2.0 | data in a Larger Work; source form in the SDK |

## Maintenance

- mbedTLS: follow the 3.6 LTS patch releases (security advisories at
  <https://mbed-tls.readthedocs.io/en/latest/security-advisories/>); replace
  `runtime/mbedtls/{include,library}` from the release tarball, keep
  `pin/mbedtls_config_pin.h`, run the host tests and the sample on hardware.
  3.6 is supported until at least March 2027; move to the next LTS (4.x)
  before that.
- Roots: refresh `cacert.pem` every SDK release and whenever Mozilla
  removes a root; OS updates refresh the system copy.

## Tests

`python tests/host/run_https_tests.py [get|reject|stream|range|cancel|resume|pinsys]`
builds the client, mbedTLS and `tests/host/https/test_https.c` with the host
clang and runs them against `tests/host/https/server.py` (Python `ssl`) and
TEST-ONLY certificates (`tests/host/https/make_certs.py`): a test root,
ECDSA and RSA leaves, wrong host, expired, not yet valid, untrusted root.
The clock is pinned to 2026-12-06, so the results don't depend on the date.
`test_https.exe live URL...` fetches real sites with the built-in roots.
Covered: verified GET and form POST (TLS 1.3, TLS 1.2 ECDSA and RSA), each
certificate failure, unknown/estimated clock, failing RNG (and a slow one),
the built-in roots, DNS/refused/timeout errors, a 4 MB and a 3 MB chunked
stream through a 16 KiB buffer with a 2 s stalled consumer (bounded memory,
intact payload, no timeout), ranges (206, 416), redirects (relative, loop,
NO_REDIRECTS, credential stripping across origins, https → http, 303),
60 cancels at random stages with heap/socket/DNS/TLS leak checks, resume
after `pin_http_discard_connections()`, a POST that can't be resumed, TLS
session resumption (TLS 1.3 and 1.2, single use, per host and variant,
forgotten on configure), the heap of four requests at once, and libpinsys
over libpinhttp (store calls, plain http on the same transport, refusals with
their reason, a 3 MB verified download, the clock wait, re-preparing after
`pin_http_shutdown`). `test_https.exe live-pinsys STORE_URL` calls a real
store through libpinsys.
