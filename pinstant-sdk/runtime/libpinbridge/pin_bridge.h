// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pin_bridge.h - the store-bridge host (docs/store-bridge.md).
//
// A bridge is a small package: bridge.json (type "bridge") and one Lua
// script. The host answers the store API (docs/marketplace-api.md, the part
// a console calls) by running four script functions - info, list, detail,
// fetch - inside the shared Lua runtime (runtime/libpinlua), with a small,
// guarded host API. It builds the packages itself from a fixed template.
//
// The request interface below mirrors struct http_req (libpinsys http.h)
// field for field, so the "bridge://" scheme handler in http.c (phase 1) is
// a thin adapter. On a PC the same code runs behind `pin bridge serve`.
//
// Never blocks: call pin_bridge_poll() every frame, next to http_poll().
#ifndef PIN_BRIDGE_H
#define PIN_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct http_transport;
typedef struct pin_bridge pin_bridge;

#define PIN_BRIDGE_API           1
#define PIN_BRIDGE_MAX_HOSTS     16
#define PIN_BRIDGE_MAX_FORMATS   32
#define PIN_BRIDGE_MAX_FOLDERS   8

// A source folder the user approved for this bridge: the manifest's folder
// name -> a path under `root` (PIN_ROOT_CARD).
struct pin_bridge_folder {
    const char *name;
    const char *path;
};

struct pin_bridge_env {
    const struct http_transport *transport;   // outbound HTTP(S); 0 = no network
    uint32_t    root;                         // the pin_abi file root everything below is under
    const char *bridge_dir;                   // the installed bridge: manifest.json (a package) or
                                              // bridge.json (a source folder), and the script
    const char *cache_dir;                    // scratch: spool, prepared packages, cache values
    const struct pin_bridge_folder *folders;  // approved source folders
    int         n_folders;
    const char *store_url;                    // what the store answers as its own address; 0 = "bridge://<id>"
    int         prepare_on_detail;            // build the package on every detail request (consoles
                                              // before phase 1 never send ?prepare=1)
    size_t      mem_bytes;                    // script memory cap; 0 = the runtime's default (16 MiB)
    uint32_t    poll_run_ms;                  // script run time per pin_bridge_poll(); 0 = 3
    uint64_t    cache_max_bytes;              // built packages kept in cache_dir; 0 = 256 MiB
    const char *installed_dir;                // where items are installed ("<dir>/<item id>/manifest.json"), so
                                              // an installed version's manifest can be served after the cache
                                              // was cleared; 0 = not known (PC tools)
    // Tests only: allow http:// and private/loopback addresses. Never set in a product.
    int         unsafe_allow_private;
    void      (*log)(void *ud, const char *line);
    void       *ud;
};

// The parsed, validated manifest.
struct pin_bridge_info {
    char id[65], title[64], version_name[32], script[64], id_prefix[32];
    int  version, api, check_hours;
    int  delivers_data, delivers_native;
    char formats[PIN_BRIDGE_MAX_FORMATS][33];  int n_formats;
    char hosts[PIN_BRIDGE_MAX_HOSTS][128];     int n_hosts;
    char folders[PIN_BRIDGE_MAX_FOLDERS][33];  int n_folders;
    uint64_t max_item_bytes;
    char store_id[40];                         // derived from the package id; stable
};

// Validate a bridge.json text. 0 = ok; else err says what to change.
int pin_bridge_manifest_parse(const char *json, size_t len, struct pin_bridge_info *out,
                              int unsafe_allow_private, char *err, size_t errcap);

pin_bridge *pin_bridge_open(const struct pin_bridge_env *env, char *err, size_t errcap);
void        pin_bridge_close(pin_bridge *b);       // cancels running requests (no on_done)
const struct pin_bridge_info *pin_bridge_get_info(const pin_bridge *b);
// Load the script now and check that it defines info, list, detail and
// fetch. 0 = ok. (Requests load it on demand; this is for tools.)
int         pin_bridge_check_script(pin_bridge *b, char *err, size_t errcap);
// Drop the Lua state now (it is rebuilt on the next request). The host does
// this itself after idle_ms without requests.
void        pin_bridge_spin_down(pin_bridge *b);
size_t      pin_bridge_script_memory(const pin_bridge *b, size_t *peak);   // 0 when spun down

// ---- one request (mirrors http_req) ----
enum {
    PIN_BRIDGE_OK       = 0,
    PIN_BRIDGE_E_ABORT  = -7,     // a callback returned < 0   (HTTP_ERR_ABORTED)
    PIN_BRIDGE_E_MEM    = -9,     // out of request slots        (HTTP_ERR_MEM)
    PIN_BRIDGE_E_BUSY   = -11,
};

typedef struct pin_bridge_req pin_bridge_req;
struct pin_bridge_req {
    // inputs
    const char *method;          // "GET" or "HEAD"
    const char *path;            // "/api/v1/games?page=2" (path + query)
    int64_t     range_from;      // >= 0: "Range: bytes=from-[to]"
    int64_t     range_to;        // inclusive end, -1 = open-ended
    // callbacks (optional; run from pin_bridge_poll)
    int    (*on_headers)(pin_bridge_req *r);
    int    (*on_data)(pin_bridge_req *r, const void *data, size_t len);
    size_t (*rx_space)(pin_bridge_req *r);
    void   (*on_done)(pin_bridge_req *r, int err);     // PIN_BRIDGE_OK (any status) or an error
    void   *user;
    // outputs
    int      status;
    int64_t  content_length;
    int64_t  total_size;
    int64_t  range_start;
    uint64_t received;
    char     etag[96];
    char     content_type_out[64];
    int      err;
    // private
    void    *priv;
};

void pin_bridge_req_init(pin_bridge_req *r, const char *method, const char *path);
int  pin_bridge_request(pin_bridge *b, pin_bridge_req *r);   // PIN_BRIDGE_OK = started
void pin_bridge_cancel(pin_bridge *b, pin_bridge_req *r);
int  pin_bridge_poll(pin_bridge *b);                         // returns the number of running requests
uint32_t pin_bridge_poll_max_us(pin_bridge *b, int reset);   // the longest poll so far (measurement)
uint32_t pin_bridge_op_max_us(pin_bridge *b, const char **what);   // the longest single step of a package build
const char *pin_bridge_poll_max_what(pin_bridge *b);         // ... and what it was doing ("build:write", "file", ...)

#ifdef __cplusplus
}
#endif
#endif
