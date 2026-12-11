// pin_trust.c - the trusted-root store of libpinhttp.
//
// Copyright (c) 2026 The Pinstant SDK authors
// SPDX-License-Identifier: MIT
//
// Sources, in order (docs/https.md "Trusted roots"):
//  1. the system bundle sys:/system/certs/cacert.pem (curl's extract of
//     Mozilla's roots, PEM) if the program may read it and it is newer than
//     the built-in one: OS updates refresh it;
//  2. else the bundle built into libpinhttp (ca_bundle.c, made by
//     tools/mkcabundle.py from runtime/libpinhttp/ca/cacert.pem);
//  3. plus the app's extra PEM roots (pin_http_configure), or only those
//     with PIN_HTTP_CFG_ONLY_EXTRA_CA.
// Loading is incremental: each pht_trust_poll() parses certificates until the
// poll budget is spent, so the first HTTPS request never stalls a frame. The
// built-in DER is parsed in place (no copy).

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <pinstant/pin.h>
#include "pin_http_int.h"
#include "mbedtls/x509_crt.h"

#define A (__pin_abi)
#define SYS_BUNDLE "certs/cacert.pem"

extern const unsigned char pin_ca_der[];
extern const uint32_t pin_ca_off[];       // count + 1 offsets
extern const uint32_t pin_ca_count;
extern const uint32_t pin_ca_date;        // YYYYMMDD of Mozilla's data

enum { L_START, L_SYS_READ, L_SYS_PARSE, L_BUILTIN, L_EXTRA, L_DONE, L_FAILED };
static int st = L_START;
static mbedtls_x509_crt chain;            // stable address: the TLS configurations point at it
static int chain_init;
static uint32_t idx, loaded, skipped;
static char *extra;                       // NUL-terminated copy
static size_t extra_len;
static int only_extra;
static char *sysbuf;                      // the system bundle being read / parsed
static size_t sys_len, sys_cap, sys_pos;
static int sys_fd = -1;

static void sys_drop(void)
{
    if (sys_fd >= 0) A->fs_close(sys_fd);
    sys_fd = -1;
    pht_free(sysbuf);
    sysbuf = 0; sys_len = sys_cap = sys_pos = 0;
}

void pht_trust_free(void)
{
    sys_drop();
    if (chain_init) mbedtls_x509_crt_free(&chain);
    chain_init = 0;
    st = L_START;
    idx = loaded = skipped = 0;
}

int pht_trust_set_extra(const char *pem, size_t len, int only)
{
    pht_trust_free();
    pht_free(extra);
    extra = 0; extra_len = 0;
    only_extra = only;
    if (pem && len) {
        if (pem[len - 1] == 0) len--;
        extra = pht_calloc(1, len + 1);
        if (!extra) return -1;
        memcpy(extra, pem, len);
        extra_len = len + 1;                              // mbedTLS: PEM length includes the NUL
    }
    return 0;
}

// "## Certificate data from Mozilla as of: Thu Dec  3 04:12:02 2026 GMT" -> 20261203
static uint32_t pem_bundle_date(const char *s, size_t n)
{
    static const char *mon[] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
    const char *k = "as of: ";
    size_t kl = strlen(k);
    for (size_t i = 0; i + kl + 24 < n && i < 4096; i++) {
        if (memcmp(s + i, k, kl)) continue;
        const char *p = s + i + kl + 4;                   // skip "Thu "
        int m = -1;
        for (int j = 0; j < 12; j++) if (!memcmp(p, mon[j], 3)) m = j + 1;
        if (m < 0) return 0;
        int day = atoi(p + 4);
        const char *y = p + 4;
        while (*y == ' ') y++;
        while (*y >= '0' && *y <= '9') y++;
        while (*y == ' ') y++;
        while (*y && *y != ' ') y++;                      // the time
        int year = atoi(y);
        if (year < 2000 || day < 1 || day > 31) return 0;
        return (uint32_t)(year * 10000 + m * 100 + day);
    }
    return 0;
}

// One PEM certificate from sysbuf at sys_pos. 1 parsed/skipped, 0 none left.
static int sys_next(void)
{
    static const char B[] = "-----BEGIN CERTIFICATE-----", E[] = "-----END CERTIFICATE-----";
    char *b = 0, *p = sysbuf + sys_pos, *end = sysbuf + sys_len;
    for (; p + sizeof B - 1 <= end; p++) if (*p == '-' && !memcmp(p, B, sizeof B - 1)) { b = p; break; }
    if (!b) return 0;
    char *e = 0;
    for (p = b; p + sizeof E - 1 <= end; p++) if (*p == '-' && !memcmp(p, E, sizeof E - 1)) { e = p + sizeof E - 1; break; }
    if (!e) return 0;
    char save = *e;
    *e = 0;                                               // mbedTLS wants a NUL-terminated PEM
    if (mbedtls_x509_crt_parse(&chain, (const unsigned char *)b, (size_t)(e - b) + 1) == 0) loaded++;
    else skipped++;
    *e = save;
    sys_pos = (size_t)(e - sysbuf);
    return 1;
}

int pht_trust_poll(void)
{
    if (st == L_DONE) return 1;
    if (st == L_FAILED) return -1;
    if (!chain_init) { mbedtls_x509_crt_init(&chain); chain_init = 1; }
    while (pht_budget_left()) {
        switch (st) {
        case L_START:
            st = only_extra ? L_EXTRA : L_BUILTIN;
            if (!only_extra && PIN_ABI_HAS(A, fs_open)) {
                int fd = A->fs_open(PIN_ROOT_SYSTEM, SYS_BUNDLE, PIN_O_READ);
                if (fd >= 0) { sys_fd = fd; st = L_SYS_READ; }
            }
            break;
        case L_SYS_READ: {
            if (sys_len + 32768 + 1 > sys_cap) {
                size_t nc = sys_cap ? sys_cap * 2 : 262144;
                if (nc > (4u << 20)) { sys_drop(); st = L_BUILTIN; break; }
                char *q = pht_calloc(1, nc);
                if (!q) { sys_drop(); st = L_BUILTIN; break; }
                if (sysbuf) memcpy(q, sysbuf, sys_len);
                pht_free(sysbuf);
                sysbuf = q; sys_cap = nc;
            }
            int64_t k = A->fs_read(sys_fd, sysbuf + sys_len, 32768);
            if (k < 0) { sys_drop(); st = L_BUILTIN; break; }
            sys_len += (size_t)k;
            if (k > 0) break;
            A->fs_close(sys_fd);
            sys_fd = -1;
            sysbuf[sys_len] = 0;
            if (pem_bundle_date(sysbuf, sys_len) <= pin_ca_date) { sys_drop(); st = L_BUILTIN; break; }
            st = L_SYS_PARSE;
            break;
        }
        case L_SYS_PARSE:
            if (!sys_next()) {
                sys_drop();
                if (!loaded) { mbedtls_x509_crt_free(&chain); mbedtls_x509_crt_init(&chain); st = L_BUILTIN; }
                else st = L_EXTRA;
            }
            break;
        case L_BUILTIN:
            if (idx >= pin_ca_count) { st = L_EXTRA; break; }
            if (mbedtls_x509_crt_parse_der_nocopy(&chain, pin_ca_der + pin_ca_off[idx],
                                                  pin_ca_off[idx + 1] - pin_ca_off[idx]) == 0) loaded++;
            else skipped++;
            idx++;
            break;
        case L_EXTRA:
            if (extra) {
                int r = mbedtls_x509_crt_parse(&chain, (const unsigned char *)extra, extra_len);
                if (r != 0) { st = L_FAILED; return -1; } // the app's own roots must all parse
                loaded++;
            }
            if (!loaded && !extra) { st = L_FAILED; return -1; }
            st = L_DONE;
            return 1;
        default:
            return st == L_DONE ? 1 : -1;
        }
    }
    return 0;
}

struct mbedtls_x509_crt *pht_trust_chain(void)
{
    if (!chain_init) { mbedtls_x509_crt_init(&chain); chain_init = 1; }
    return &chain;
}

uint32_t pht_trust_count(void)
{
    uint32_t n = 0;
    if (!chain_init) return 0;
    for (mbedtls_x509_crt *c = &chain; c && c->raw.len; c = c->next) n++;
    return n;
}
