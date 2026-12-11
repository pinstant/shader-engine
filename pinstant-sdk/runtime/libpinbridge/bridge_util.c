// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_util.c - buffers, name checks, URL and address guards, small file helpers.
#include "bridge_int.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------------ buffer
#define SB_MAX (16u << 20)
void sb_put(struct sb *s, const void *d, size_t n)
{
    if (s->fail) return;
    if (s->n + n + 1 > s->cap) {
        size_t c = s->cap ? s->cap * 2 : 1024;
        while (c < s->n + n + 1) c *= 2;
        if (c > SB_MAX) { s->fail = 1; return; }
        char *q = realloc(s->p, c);
        if (!q) { s->fail = 1; return; }
        s->p = q; s->cap = c;
    }
    memcpy(s->p + s->n, d, n);
    s->n += n;
    s->p[s->n] = 0;
}
void sb_str(struct sb *s, const char *z) { sb_put(s, z, strlen(z)); }
void sb_fmt(struct sb *s, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) n = sizeof tmp - 1;
    sb_put(s, tmp, (size_t)n);
}
void sb_json(struct sb *s, const char *z)
{
    static const char hex[] = "0123456789abcdef";
    sb_put(s, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)(z ? z : ""); *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; sb_put(s, e, 2); }
        else if (c < 0x20 || c == 0x7f) { char e[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] }; sb_put(s, e, 6); }
        else sb_put(s, p, 1);
    }
    sb_put(s, "\"", 1);
}
void sb_free(struct sb *s) { free(s->p); memset(s, 0, sizeof *s); }

// ------------------------------------------------------------------- names
static int lower_alnum(int c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

int br_name_ok(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (!n || n > max) return 0;
    for (; *s; s++) if (!lower_alnum(*s) && *s != '-') return 0;
    return 1;
}

int br_item_id_ok(const char *s)
{
    return lower_alnum(s[0]) && br_name_ok(s, 52);
}

int br_id_ok(const char *id)
{
    size_t n = strlen(id);
    int parts = 1, len = 0;
    if (!n || n > 64) return 0;
    for (const char *p = id; *p; p++) {
        if (*p == '.') { if (!len) return 0; parts++; len = 0; }
        else if (lower_alnum(*p) || *p == '-') len++;
        else return 0;
    }
    return len > 0 && parts >= 2;
}

int br_relpath_ok(const char *p)
{
    if (!p || !*p || *p == '/' || strlen(p) > 180) return 0;
    for (const char *q = p; *q; q++) {
        if (*q == '\\' || *q == ':' || (unsigned char)*q < 0x20) return 0;
        if (q[0] == '.' && q[1] == '.' && (q == p || q[-1] == '/') && (q[2] == '/' || !q[2])) return 0;
        if (q[0] == '/' && q[1] == '/') return 0;
    }
    return 1;
}

void br_slug(char *out, size_t cap, const char *in)
{
    size_t k = 0;
    int dash = 1;                                  // no leading dash
    for (const unsigned char *p = (const unsigned char *)in; *p && k + 1 < cap; p++) {
        int c = *p;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (lower_alnum(c)) { out[k++] = (char)c; dash = 0; }
        else if (!dash) { out[k++] = '-'; dash = 1; }
    }
    while (k && out[k - 1] == '-') k--;
    out[k] = 0;
}

// A stable store id shaped like the UUIDs real stores report (the console
// keeps 39 characters): from sha256("pinstant-bridge:" + package id).
void br_store_id(char out[40], const char *package_id)
{
    sha256_ctx c;
    uint8_t d[32];
    char h[65];
    sha256_init(&c);
    sha256_update(&c, "pinstant-bridge:", 16);
    sha256_update(&c, package_id, strlen(package_id));
    sha256_final(&c, d);
    d[6] = (uint8_t)((d[6] & 0x0f) | 0x50);
    d[8] = (uint8_t)((d[8] & 0x3f) | 0x80);
    sha256_hex(d, h);
    snprintf(out, 40, "%.8s-%.4s-%.4s-%.4s-%.12s", h, h + 8, h + 12, h + 16, h + 20);
}

// ------------------------------------------------------------ hosts, URLs
static int all_digits_dots(const char *h)
{
    for (; *h; h++) if (!((*h >= '0' && *h <= '9') || *h == '.')) return 0;
    return 1;
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

int br_host_ok(const char *h, int unsafe)
{
    size_t n = strlen(h);
    if (!n || n > 127 || h[0] == '.' || h[0] == '-' || h[n - 1] == '.') return 0;
    int dots = 0;
    for (const char *p = h; *p; p++) {
        if (*p == '.') { dots++; if (p[1] == '.') return 0; }
        else if (!lower_alnum(*p) && *p != '-') return 0;
    }
    if (unsafe) return 1;
    if (!dots || all_digits_dots(h)) return 0;                 // single labels and IP literals
    if (!strcmp(h, "localhost") || ends_with(h, ".localhost") || ends_with(h, ".local") ||
        ends_with(h, ".lan") || ends_with(h, ".internal") || ends_with(h, ".home.arpa") ||
        ends_with(h, ".intranet") || ends_with(h, ".corp") || ends_with(h, ".home")) return 0;
    return 1;
}

int br_ip_public(uint32_t ip_be)
{
    const uint8_t *b = (const uint8_t *)&ip_be;
    uint8_t a = b[0], c = b[1], d = b[2];
    if (a == 0 || a == 10 || a == 127) return 0;
    if (a == 100 && (c & 0xc0) == 64) return 0;                // 100.64/10 carrier NAT
    if (a == 169 && c == 254) return 0;                        // link-local
    if (a == 172 && (c & 0xf0) == 16) return 0;
    if (a == 192 && c == 168) return 0;
    if (a == 192 && c == 0 && (d == 0 || d == 2)) return 0;    // 192.0.0/24, TEST-NET-1
    if (a == 198 && (c == 18 || c == 19)) return 0;            // benchmarking
    if (a == 198 && c == 51 && d == 100) return 0;             // TEST-NET-2
    if (a == 203 && c == 0 && d == 113) return 0;              // TEST-NET-3
    if (a >= 224) return 0;                                    // multicast, reserved, broadcast
    return 1;
}

int br_url_check(const struct pin_bridge_info *bi, int unsafe, const char *url, struct br_url *out, const char **why)
{
    const char *u = url;
    memset(out, 0, sizeof *out);
    if (!strncmp(u, "https://", 8)) { u += 8; out->tls = 1; out->port = 443; }
    else if (!strncmp(u, "http://", 7)) {
        if (!unsafe) { *why = "only https:// addresses are allowed"; return -1; }
        u += 7; out->port = 80;
    } else { *why = "only https:// addresses are allowed"; return -1; }
    if (strlen(url) > 2000) { *why = "the address is too long"; return -1; }
    size_t al = strcspn(u, "/?#");                 // the authority part
    if (memchr(u, '@', al)) { *why = "addresses with a user name are not allowed"; return -1; }
    size_t hl = strcspn(u, "/?#:");
    if (!hl || hl >= sizeof out->host) { *why = "bad host name"; return -1; }
    for (size_t i = 0; i < hl; i++) {
        int c = (unsigned char)u[i];
        out->host[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    out->host[hl] = 0;
    if (u[hl] == ':') {
        char *e;
        unsigned long p = strtoul(u + hl + 1, &e, 10);
        if (!p || p > 65535 || (*e && *e != '/' && *e != '?' && *e != '#')) { *why = "bad port"; return -1; }
        if (!unsafe && p != 443) { *why = "only the default https port is allowed"; return -1; }
        out->port = (unsigned)p;
    }
    for (const unsigned char *p = (const unsigned char *)url; *p; p++)
        if (*p <= 0x20 || *p == 0x7f) { *why = "the address has a space or control character"; return -1; }
    for (int i = 0; i < bi->n_hosts; i++)
        if (!strcmp(bi->hosts[i], out->host)) return 0;
    *why = "this host is not in the bridge's declared hosts";
    return -1;
}

// ---- guarded transport: the address check happens where the connection is
// made, so it also covers DNS answers that point inward and every redirect.
struct guard_ctx { const struct http_transport *base; int *unsafe; };

static int g_resolve_start(void *c, const char *host) { struct guard_ctx *g = c; return g->base->resolve_start(g->base->ctx, host); }
static int g_resolve_result(void *c, int h, uint32_t *ip) { struct guard_ctx *g = c; return g->base->resolve_result(g->base->ctx, h, ip); }
static void g_resolve_cancel(void *c, int h) { struct guard_ctx *g = c; g->base->resolve_cancel(g->base->ctx, h); }
static int g_connect(void *c, uint32_t ip_be, uint16_t port, int tls, const char *host)
{
    struct guard_ctx *g = c;
    if (!*g->unsafe && !br_ip_public(ip_be)) return PIN_E_ACCES;
    return g->base->connect(g->base->ctx, ip_be, port, tls, host);
}
static int g_state(void *c, int h) { struct guard_ctx *g = c; return g->base->state(g->base->ctx, h); }
static long g_send(void *c, int h, const void *p, size_t n) { struct guard_ctx *g = c; return g->base->send(g->base->ctx, h, p, n); }
static long g_recv(void *c, int h, void *p, size_t n) { struct guard_ctx *g = c; return g->base->recv(g->base->ctx, h, p, n); }
static void g_close(void *c, int h, int abort) { struct guard_ctx *g = c; g->base->close(g->base->ctx, h, abort); }
static uint32_t g_now(void *c) { struct guard_ctx *g = c; return g->base->now_ms(g->base->ctx); }

void br_guard_init(struct http_transport *guard, const struct http_transport *base, int *unsafe_flag)
{
    struct guard_ctx *g = malloc(sizeof *g);       // lives as long as the bridge (freed with it)
    g->base = base;
    g->unsafe = unsafe_flag;
    guard->ctx = g;
    guard->resolve_start = g_resolve_start;
    guard->resolve_result = g_resolve_result;
    guard->resolve_cancel = g_resolve_cancel;
    guard->connect = g_connect;
    guard->state = g_state;
    guard->send = g_send;
    guard->recv = g_recv;
    guard->close = g_close;
    guard->now_ms = g_now;
}

// ------------------------------------------------------------------- files
int br_mkdirs(uint32_t root, const char *path)
{
    char p[200];
    size_t n = strlen(path);
    if (n >= sizeof p) return PIN_E_NAMETOOLONG;
    for (size_t i = 1; i <= n; i++) {
        if (path[i] == '/' || !path[i]) {
            memcpy(p, path, i);
            p[i] = 0;
            int r = BA->fs_mkdir(root, p);
            if (r < 0 && r != PIN_E_EXIST) {
                struct pin_stat st;
                if (BA->fs_stat(root, p, &st) < 0) return r;
            }
        }
    }
    return 0;
}

char *br_read_all(uint32_t root, const char *path, size_t max, size_t *len)
{
    struct pin_stat st;
    if (BA->fs_stat(root, path, &st) < 0 || st.size > max) return 0;
    int fd = BA->fs_open(root, path, PIN_O_READ);
    if (fd < 0) return 0;
    char *d = malloc((size_t)st.size + 1);
    size_t got = 0;
    while (d && got < st.size) {
        int64_t r = BA->fs_read(fd, d + got, st.size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    BA->fs_close(fd);
    if (!d || got != st.size) { free(d); return 0; }
    d[got] = 0;
    if (len) *len = got;
    return d;
}

int br_write_all(uint32_t root, const char *path, const void *d, size_t n)
{
    char tmp[220];
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
    int fd = BA->fs_open(root, tmp, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
    if (fd < 0) return fd;
    size_t off = 0;
    while (off < n) {
        int64_t w = BA->fs_write(fd, (const char *)d + off, n - off);
        if (w <= 0) { BA->fs_close(fd); BA->fs_remove(root, tmp); return PIN_E_IO; }
        off += (size_t)w;
    }
    BA->fs_close(fd);
    return BA->fs_rename(root, tmp, path);
}

void br_item_free(struct br_item *it)
{
    free(it->description);
    it->description = 0;
}
