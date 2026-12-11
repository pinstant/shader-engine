// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pinbridge-host: the store-bridge host (runtime/libpinbridge) as a PC
// program, for `pin bridge check / test / serve` (docs/store-bridge.md).
// It is the same C code the console shell will link; files and sockets come
// from the host test ABI (tests/host/host_abi.c).
//
//   pinbridge-host manifest <bridge.json>
//   pinbridge-host [options] load <card dir> <bridge dir> <cache dir>
//   pinbridge-host [options] request <card dir> <bridge dir> <cache dir> <METHOD> <path> [from [to]]
//
// <bridge dir> and <cache dir> are relative to <card dir>. Options:
//   --folder name=path   approve a source folder (path relative to the card dir)
//   --store-url URL      the address the store reports for itself
//   --prepare-on-detail  build the package on every item request
//   --no-net             no outbound network
//   --cache-max BYTES    cap of the built-package cache
//   --poll-ms N          script run time per poll (the shell uses 1)
//   --mem BYTES          script memory cap
//   --unsafe-private     tests only: allow http:// and private addresses
//
// `request` writes to stdout: header lines ("status: 200" ...), an empty
// line, then the body bytes. Log lines go to stderr. Exit code 0 = answered.
#include "pin_bridge.h"
#include "http.h"
#include <pinstant/pin_abi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

extern const struct pin_abi *__pin_abi;
extern const struct http_transport pht_transport_sys;     // libpinhttp: plain + verified TLS
void host_abi_init(void);
void host_set_card(const char *p);

uint64_t pin_time_us(void) { return __pin_abi->time_us(); }   // libpinsys expects libpin's clock

static int done, done_err;

static void logcb(void *ud, const char *line) { (void)ud; fprintf(stderr, "bridge: %s\n", line); }

static int on_headers(pin_bridge_req *r)
{
    printf("status: %d\ncontent-type: %s\ncontent-length: %lld\ntotal-size: %lld\nrange-start: %lld\netag: %s\n\n",
           r->status, r->content_type_out, (long long)r->content_length, (long long)r->total_size,
           (long long)r->range_start, r->etag);
    return 0;
}

static int on_data(pin_bridge_req *r, const void *d, size_t n)
{
    (void)r;
    return fwrite(d, 1, n, stdout) == n ? 0 : -1;
}

static void on_done(pin_bridge_req *r, int err) { (void)r; done = 1; done_err = err; }

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *d = malloc((size_t)n + 1);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = 0; }
    fclose(f);
    if (d) { d[n] = 0; *len = (size_t)n; }
    return d;
}

static int cmd_manifest(const char *path)
{
    size_t len = 0;
    char err[300] = "";
    struct pin_bridge_info bi;
    char *js = slurp(path, &len);
    if (!js) { fprintf(stderr, "cannot read %s\n", path); return 2; }
    if (pin_bridge_manifest_parse(js, len, &bi, 0, err, sizeof err)) { printf("error: %s\n", err); return 1; }
    printf("id: %s\ntitle: %s\nversion: %d\nstore_id: %s\nid_prefix: %s\nscript: %s\ncheck_hours: %d\nmax_item_bytes: %llu\ndelivers:%s%s\n",
           bi.id, bi.title, bi.version, bi.store_id, bi.id_prefix, bi.script, bi.check_hours,
           (unsigned long long)bi.max_item_bytes, bi.delivers_data ? " data" : "", bi.delivers_native ? " native" : "");
    printf("formats:"); for (int i = 0; i < bi.n_formats; i++) printf(" %s", bi.formats[i]);
    printf("\nhosts:");  for (int i = 0; i < bi.n_hosts; i++) printf(" %s", bi.hosts[i]);
    printf("\nfolders:"); for (int i = 0; i < bi.n_folders; i++) printf(" %s", bi.folders[i]);
    printf("\n");
    return 0;
}

int main(int argc, char **argv)
{
    struct pin_bridge_env env;
    struct pin_bridge_folder folders[PIN_BRIDGE_MAX_FOLDERS];
    static char fname[PIN_BRIDGE_MAX_FOLDERS][64];
    int a = 1, net = 1;
    memset(&env, 0, sizeof env);
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc >= 3 && !strcmp(argv[1], "manifest")) return cmd_manifest(argv[2]);
    for (; a < argc && !strncmp(argv[a], "--", 2); a++) {
        if (!strcmp(argv[a], "--folder") && a + 1 < argc && env.n_folders < PIN_BRIDGE_MAX_FOLDERS) {
            char *eq = strchr(argv[++a], '=');
            if (!eq || (size_t)(eq - argv[a]) >= sizeof fname[0]) { fprintf(stderr, "--folder name=path\n"); return 2; }
            snprintf(fname[env.n_folders], sizeof fname[0], "%.*s", (int)(eq - argv[a]), argv[a]);
            folders[env.n_folders].name = fname[env.n_folders];
            folders[env.n_folders].path = eq + 1;
            env.n_folders++;
        } else if (!strcmp(argv[a], "--store-url") && a + 1 < argc) env.store_url = argv[++a];
        else if (!strcmp(argv[a], "--prepare-on-detail")) env.prepare_on_detail = 1;
        else if (!strcmp(argv[a], "--no-net")) net = 0;
        else if (!strcmp(argv[a], "--cache-max") && a + 1 < argc) env.cache_max_bytes = strtoull(argv[++a], 0, 10);
        else if (!strcmp(argv[a], "--poll-ms") && a + 1 < argc) env.poll_run_ms = (uint32_t)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--mem") && a + 1 < argc) env.mem_bytes = (size_t)strtoull(argv[++a], 0, 10);
        else if (!strcmp(argv[a], "--unsafe-private")) env.unsafe_allow_private = 1;
        else { fprintf(stderr, "unknown option %s\n", argv[a]); return 2; }
    }
    int load_only = argc - a >= 4 && !strcmp(argv[a], "load");
    if (!load_only && (argc - a < 6 || strcmp(argv[a], "request"))) {
        fprintf(stderr, "usage: pinbridge-host manifest <bridge.json>\n"
                        "       pinbridge-host [options] request <card> <bridge dir> <cache dir> <METHOD> <path> [from [to]]\n");
        return 2;
    }
    host_abi_init();
    host_set_card(argv[a + 1]);
    env.root = PIN_ROOT_CARD;
    env.bridge_dir = argv[a + 2];
    env.cache_dir = argv[a + 3];
    env.folders = folders;
    env.transport = net ? &pht_transport_sys : 0;
    env.log = logcb;
    char err[300] = "";
    pin_bridge *b = pin_bridge_open(&env, err, sizeof err);
    if (!b) { fprintf(stderr, "bridge: %s\n", err); return 1; }
    if (load_only) {
        int bad = pin_bridge_check_script(b, err, sizeof err);
        size_t peak = 0, used = pin_bridge_script_memory(b, &peak);
        if (bad) printf("error: %s\n", err);
        else printf("script: ok\nscript_memory: %u\nscript_memory_peak: %u\n", (unsigned)used, (unsigned)peak);
        pin_bridge_close(b);
        return bad ? 1 : 0;
    }
    pin_bridge_req r;
    pin_bridge_req_init(&r, argv[a + 4], argv[a + 5]);
    if (argc - a > 6) r.range_from = strtoll(argv[a + 6], 0, 10);
    if (argc - a > 7) r.range_to = strtoll(argv[a + 7], 0, 10);
    r.on_headers = on_headers;
    r.on_data = on_data;
    r.on_done = on_done;
    if (pin_bridge_request(b, &r) != PIN_BRIDGE_OK) { fprintf(stderr, "bridge: request not started\n"); return 1; }
    while (!done) {
        pin_bridge_poll(b);
        http_poll();
        if (!done) __pin_abi->time_sleep_us(1000);
    }
    size_t peak = 0;
    pin_bridge_script_memory(b, &peak);
    pin_bridge_spin_down(b);
    pin_bridge_script_memory(b, &peak);
    const char *op = "";
    uint32_t op_us = pin_bridge_op_max_us(b, &op);
    fprintf(stderr, "bridge: done (err %d), script memory peak %u bytes, longest poll %u us in \"%s\", longest single step %u us in \"%s\"\n",
            done_err, (unsigned)peak, (unsigned)pin_bridge_poll_max_us(b, 0), pin_bridge_poll_max_what(b), (unsigned)op_us, op);
    pin_bridge_close(b);
    fflush(stdout);
    return done_err ? 1 : 0;
}
