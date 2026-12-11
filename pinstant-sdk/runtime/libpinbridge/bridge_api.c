// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_api.c - the capability set a bridge script gets (docs/store-bridge.md):
//   http.get            declared hosts only, public addresses only, https
//   files.list / read   read-only, inside folders the user approved
//   cache.get / put     a small scratch store
//   json, util, time, log
//   pkg:add_url / add_file / add_data   (the object passed to fetch())
// Everything else a script could want is absent on purpose.
#include "bridge_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct br_job *cur_job(lua_State *L)
{
    struct br_job *j = pin_lua_task_ud(L);
    if (!j) luaL_error(L, "this call is only available inside info, list, detail or fetch");
    return j;
}

static struct pin_bridge *cur_bridge(lua_State *L) { return pin_lua_ud(L); }

static int fail2(lua_State *L, const char *why)
{
    luaL_pushfail(L);
    lua_pushstring(L, why);
    return 2;
}

// ------------------------------------------------------------ outbound HTTP
static int strieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        int x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

static int is_redirect(int st) { return st == 301 || st == 302 || st == 303 || st == 307 || st == 308; }

static int fx_header(http_req *r, const char *name, const char *value)
{
    struct br_fetch *fx = r->user;
    if (strieq(name, "location")) snprintf(fx->location, sizeof fx->location, "%s", value);
    return 0;
}

static int fx_headers(http_req *r)
{
    struct br_fetch *fx = r->user;
    if (is_redirect(r->status)) return 0;
    if (r->content_length >= 0 && (uint64_t)r->content_length > fx->cap) {
        snprintf(fx->err, sizeof fx->err, "the response is larger than the limit (%llu bytes)", (unsigned long long)fx->cap);
        return -1;
    }
    snprintf(fx->ctype, sizeof fx->ctype, "%s", r->content_type_out);
    return 0;
}

static int fx_data(http_req *r, const void *d, size_t n)
{
    struct br_fetch *fx = r->user;
    if (is_redirect(r->status)) return 0;                 // a redirect's body is never used
    if (fx->to_file && r->status != 200) return 0;
    fx->got += n;
    if (fx->got > fx->cap) {
        snprintf(fx->err, sizeof fx->err, "the response is larger than the limit (%llu bytes)", (unsigned long long)fx->cap);
        return -1;
    }
    if (fx->to_file) {
        size_t off = 0;
        while (off < n) {
            int64_t w = BA->fs_write(fx->fd, (const char *)d + off, n - off);
            if (w <= 0) { snprintf(fx->err, sizeof fx->err, "write error (card full?)"); return -1; }
            off += (size_t)w;
        }
        sha256_update(&fx->sha, d, n);
    } else {
        sb_put(&fx->body, d, n);
        if (fx->body.fail) { snprintf(fx->err, sizeof fx->err, "out of memory"); return -1; }
    }
    return 0;
}

static int fx_begin(struct br_fetch *fx);

static void fx_done(http_req *r, int err)
{
    struct br_fetch *fx = r->user;
    fx->status = r->status;
    if (err != HTTP_OK) {
        if (!fx->err[0]) {
            const char *m = err == HTTP_ERR_DNS ? "the host name did not resolve" :
                            err == HTTP_ERR_CONNECT ? "cannot connect (or the address is not a public one)" :
                            err == HTTP_ERR_TIMEOUT ? "timed out" : err == HTTP_ERR_TLS ? "the secure connection failed" :
                            "the request failed";
            snprintf(fx->err, sizeof fx->err, "%s", m);
        }
        fx->failed = fx->done = 1;
        return;
    }
    if (is_redirect(r->status)) {
        const char *why = 0;
        struct br_url u;
        char next[2100];
        if (++fx->redirects > BR_HTTP_REDIRECTS) { snprintf(fx->err, sizeof fx->err, "too many redirects"); fx->failed = fx->done = 1; return; }
        if (fx->location[0] == '/' && fx->location[1] != '/') {
            // same origin: scheme://host[:port] + path
            const char *p = strstr(fx->url, "://");
            size_t ol = p ? (size_t)(p + 3 - fx->url) + strcspn(p + 3, "/?#") : 0;
            snprintf(next, sizeof next, "%.*s%s", (int)ol, fx->url, fx->location);
        } else snprintf(next, sizeof next, "%s", fx->location);
        if (br_url_check(&fx->b->info, fx->b->unsafe, next, &u, &why)) {
            snprintf(fx->err, sizeof fx->err, "redirect refused: %s", why);
            fx->failed = fx->done = 1;
            return;
        }
        snprintf(fx->url, sizeof fx->url, "%s", next);
        fx->location[0] = 0;
        fx->restart = 1;                                   // restarted from the poll, not from inside http_poll
        return;
    }
    fx->done = 1;
}

static int fx_begin(struct br_fetch *fx)
{
    http_req_init(&fx->r, "GET", fx->url);
    fx->r.headers = "User-Agent: pinstant-bridge/1\r\nAccept: */*\r\n";
    fx->r.transport = &fx->b->guard;
    fx->r.timeout_ms = BR_HTTP_TIMEOUT_MS;
    fx->r.max_retries = 2;
    fx->r.on_header = fx_header;
    fx->r.on_headers = fx_headers;
    fx->r.on_data = fx_data;
    fx->r.on_done = fx_done;
    fx->r.user = fx;
    fx->restart = 0;
    if (http_request(&fx->r) != HTTP_OK) {
        snprintf(fx->err, sizeof fx->err, "the request could not be started");
        fx->failed = fx->done = 1;
        return -1;
    }
    return 0;
}

void br_fetch_poll(struct br_fetch *fx)
{
    if (fx && fx->restart && !fx->done) fx_begin(fx);
}

struct br_fetch *br_fetch_start(struct pin_bridge *b, const char *url, int to_file, const char *spool_path,
                                uint64_t cap, const char **why)
{
    struct br_url u;
    if (!b->env.transport) { *why = "this bridge has no network access"; return 0; }
    if (br_url_check(&b->info, b->unsafe, url, &u, why)) return 0;
    struct br_fetch *fx = calloc(1, sizeof *fx);
    if (!fx) { *why = "out of memory"; return 0; }
    fx->b = b;
    fx->cap = cap;
    fx->fd = -1;
    fx->to_file = to_file;
    snprintf(fx->url, sizeof fx->url, "%s", url);
    if (to_file) {
        fx->fd = BA->fs_open(b->env.root, spool_path, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
        if (fx->fd < 0) { free(fx); *why = "the scratch file cannot be created"; return 0; }
        sha256_init(&fx->sha);
    }
    fx_begin(fx);                                          // a failure shows as fx->failed
    return fx;
}

void br_fetch_free(struct br_fetch *fx)
{
    if (!fx) return;
    if (!fx->done && !fx->restart) http_cancel(&fx->r);
    if (fx->fd >= 0) BA->fs_close(fx->fd);
    sb_free(&fx->body);
    free(fx);
}

// http.get(url [, {max = bytes}]) -> {status, body, content_type} | nil, message
static int k_http_get(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    struct br_job *j = cur_job(L);
    struct br_fetch *fx = j->fx;
    if (!fx) return fail2(L, "the request was lost");
    if (fx->failed) {
        lua_pushnil(L);
        lua_pushstring(L, fx->err);
    } else {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, fx->status);                              lua_setfield(L, -2, "status");
        lua_pushlstring(L, fx->body.p ? fx->body.p : "", fx->body.n); lua_setfield(L, -2, "body");
        lua_pushstring(L, fx->ctype);                                lua_setfield(L, -2, "content_type");
        lua_pushnil(L);
    }
    br_fetch_free(fx);
    j->fx = 0;
    return 2;
}

static int l_http_get(lua_State *L)
{
    struct br_job *j = cur_job(L);
    const char *url = luaL_checkstring(L, 1);
    uint64_t cap = BR_HTTP_BODY_MAX;
    const char *why = "error";
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "max");
        lua_Integer m = luaL_optinteger(L, -1, (lua_Integer)cap);
        if (m > 0 && (uint64_t)m < cap) cap = (uint64_t)m;
        lua_pop(L, 1);
    }
    if (j->fx) return fail2(L, "another request is still running");
    if (++j->fetches > BR_TASK_FETCHES) return fail2(L, "too many requests in one call");
    uint64_t t0 = BA->time_us();
    j->fx = br_fetch_start(j->b, url, 0, 0, cap, &why);
    br_op_note(j->b, "request-start", t0);      // name lookup and connection set-up begin here
    j->b->op_excl_us += BA->time_us() - t0;
    if (!j->fx) return fail2(L, why);
    return pin_lua_wait(L, k_http_get, 0);
}

static int open_http(lua_State *L)
{
    static const luaL_Reg f[] = { { "get", l_http_get }, { 0, 0 } };
    luaL_newlib(L, f);
    return 1;
}

// -------------------------------------------------------------------- files
// folder name -> approved card path, or 0 with *why.
static const char *folder_path(struct pin_bridge *b, const char *name, const char **why)
{
    int declared = 0;
    for (int i = 0; i < b->info.n_folders; i++) declared |= !strcmp(b->info.folders[i], name);
    if (!declared) { *why = "this folder is not in the bridge's declared folders"; return 0; }
    for (int i = 0; i < b->n_folders; i++)
        if (!strcmp(b->folder_name[i], name)) return b->folder_path[i];
    *why = "this folder has not been approved for the bridge";
    return 0;
}

static int join_path(struct pin_bridge *b, const char *folder, const char *rel, char *out, size_t cap, const char **why)
{
    const char *base = folder_path(b, folder, why);
    if (!base) return -1;
    if (rel && *rel) {
        if (!br_relpath_ok(rel)) { *why = "the path must stay inside the folder"; return -1; }
        if ((size_t)snprintf(out, cap, "%s/%s", base, rel) >= cap) { *why = "the path is too long"; return -1; }
    } else if ((size_t)snprintf(out, cap, "%s", base) >= cap) { *why = "the path is too long"; return -1; }
    return 0;
}

// Both file calls keep their state in a userdata at stack index 1 (it closes
// the file and frees the buffer when collected, so a stopped task leaks
// nothing) and give the slice back between steps: a big folder or file never
// holds a frame.
struct fjob { int fd; char *buf; size_t size, got; lua_Integer n; };

static int fjob_gc(lua_State *L)
{
    struct fjob *f = lua_touserdata(L, 1);
    if (f->fd >= 0) BA->fs_close(f->fd);
    free(f->buf);
    f->fd = -1;
    f->buf = 0;
    return 0;
}

static struct fjob *fjob_new(lua_State *L)           // leaves it as the only stack value
{
    lua_settop(L, 0);
    struct fjob *f = lua_newuserdatauv(L, sizeof *f, 0);
    memset(f, 0, sizeof *f);
    f->fd = -1;
    luaL_setmetatable(L, "pin.bridge.file");
    return f;
}

#define LIST_STEP 16             // directory entries between pauses (each is a stat on the card)
#define READ_STEP (16u << 10)    // bytes between pauses

static int files_list_run(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    struct fjob *f = lua_touserdata(L, 1);           // [1] job, [2] result table
    struct pin_dirent e;
    int step = 0;
    while (f->n < BR_DIR_ENTRIES && BA->fs_readdir(f->fd, &e) == 1) {
        if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
        const char *dot = strrchr(e.name, '.');
        char ext[16] = "";
        if (dot && dot != e.name && strlen(dot + 1) < sizeof ext) {
            for (size_t i = 0; dot[1 + i]; i++) ext[i] = (char)(dot[1 + i] >= 'A' && dot[1 + i] <= 'Z' ? dot[1 + i] + 32 : dot[1 + i]);
        } else dot = 0;
        lua_createtable(L, 0, 6);
        lua_pushstring(L, e.name);                                           lua_setfield(L, -2, "name");
        lua_pushlstring(L, e.name, dot ? (size_t)(dot - e.name) : strlen(e.name)); lua_setfield(L, -2, "stem");
        lua_pushstring(L, ext);                                              lua_setfield(L, -2, "ext");
        lua_pushinteger(L, (lua_Integer)e.size);                             lua_setfield(L, -2, "size");
        lua_pushinteger(L, (lua_Integer)(e.mtime_us / 1000000));             lua_setfield(L, -2, "mtime");
        lua_pushboolean(L, e.type == PIN_FT_DIR);                            lua_setfield(L, -2, "dir");
        lua_rawseti(L, 2, ++f->n);
        if (++step >= LIST_STEP) {
            step = 0;
            pin_lua_work(L, LIST_STEP * 40);
            pin_lua_pause(L, files_list_run, 0);     // returns only where it cannot pause
        }
    }
    BA->fs_close(f->fd);
    f->fd = -1;
    return 1;                                        // the table
}

// files.list(folder [, subfolder]) -> { {name, stem, ext, size, mtime, dir}, ... } | nil, message
static int l_files_list(lua_State *L)
{
    struct pin_bridge *b = cur_bridge(L);
    const char *why = "error";
    char path[200];
    if (join_path(b, luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), path, sizeof path, &why)) return fail2(L, why);
    struct fjob *f = fjob_new(L);
    f->fd = BA->fs_open(b->env.root, path, PIN_O_READ | PIN_O_DIRECTORY);
    if (f->fd < 0) return fail2(L, "the folder cannot be opened");
    lua_newtable(L);
    return files_list_run(L, 0, 0);
}

static int files_read_run(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    struct fjob *f = lua_touserdata(L, 1);
    while (f->got < f->size) {
        size_t want = f->size - f->got < READ_STEP ? f->size - f->got : READ_STEP;
        int64_t r = BA->fs_read(f->fd, f->buf + f->got, want);
        if (r <= 0) break;
        f->got += (size_t)r;
        if (f->got < f->size) {
            pin_lua_work(L, 2000);
            pin_lua_pause(L, files_read_run, 0);
        }
    }
    BA->fs_close(f->fd);
    f->fd = -1;
    lua_pushlstring(L, f->buf, f->got);              // may raise (memory): the job's __gc frees buf
    free(f->buf);
    f->buf = 0;
    return 1;
}

// files.read(folder, path [, max]) -> text | nil, message   (at most 1 MiB)
static int l_files_read(lua_State *L)
{
    struct pin_bridge *b = cur_bridge(L);
    const char *why = "error";
    char path[200];
    const char *rel = luaL_checkstring(L, 2);
    lua_Integer max = luaL_optinteger(L, 3, BR_FILE_READ_MAX);
    if (max < 1 || max > BR_FILE_READ_MAX) max = BR_FILE_READ_MAX;
    if (!*rel) return fail2(L, "a file path is needed");
    if (join_path(b, luaL_checkstring(L, 1), rel, path, sizeof path, &why)) return fail2(L, why);
    struct pin_stat st;
    if (BA->fs_stat(b->env.root, path, &st) < 0 || st.type != PIN_FT_FILE || st.size > (uint64_t)max)
        return fail2(L, "not a file, or larger than the limit");
    struct fjob *f = fjob_new(L);
    f->fd = BA->fs_open(b->env.root, path, PIN_O_READ);
    if (f->fd < 0) return fail2(L, "the file cannot be opened");
    f->size = (size_t)st.size;
    f->buf = malloc(f->size + 1);
    if (!f->buf) return fail2(L, "out of memory");
    return files_read_run(L, 0, 0);
}

static int block_gc(lua_State *L)
{
    char **box = lua_touserdata(L, 1);
    free(*box);
    *box = 0;
    return 0;
}

static int open_files(lua_State *L)
{
    static const luaL_Reg f[] = { { "list", l_files_list }, { "read", l_files_read }, { 0, 0 } };
    if (luaL_newmetatable(L, "pin.bridge.file")) { lua_pushcfunction(L, fjob_gc); lua_setfield(L, -2, "__gc"); }
    lua_pop(L, 1);
    if (luaL_newmetatable(L, "pin.bridge.block")) { lua_pushcfunction(L, block_gc); lua_setfield(L, -2, "__gc"); }
    lua_pop(L, 1);
    luaL_newlib(L, f);
    return 1;
}

// -------------------------------------------------------------------- cache
static void cache_path(struct pin_bridge *b, const char *key, size_t kl, char *out, size_t cap)
{
    uint8_t d[32];
    char h[65];
    sha256(key, kl, d);
    sha256_hex(d, h);
    snprintf(out, cap, "%s/kv/%.32s", b->cache_dir, h);
}

// cache.get(key [, max_age_seconds]) -> text | nil
static int l_cache_get(lua_State *L)
{
    struct pin_bridge *b = cur_bridge(L);
    size_t kl, len = 0;
    const char *key = luaL_checklstring(L, 1, &kl);
    lua_Integer max_age = luaL_optinteger(L, 2, 0);
    char path[220];
    cache_path(b, key, kl, path, sizeof path);
    if (max_age > 0) {
        struct pin_stat st;
        int64_t now = 0;
        if (BA->fs_stat(b->env.root, path, &st) < 0) { lua_pushnil(L); return 1; }
        BA->time_utc(&now);
        if (st.mtime_us <= 0 || now <= 0 || now - st.mtime_us > (int64_t)max_age * 1000000) { lua_pushnil(L); return 1; }
    }
    char *d = br_read_all(b->env.root, path, BR_CACHE_VALUE_MAX, &len);
    if (!d) { lua_pushnil(L); return 1; }
    char **box = lua_newuserdatauv(L, sizeof *box, 0);
    *box = d;
    luaL_setmetatable(L, "pin.bridge.block");
    lua_pushlstring(L, d, len);
    free(d);
    *box = 0;
    return 1;
}

// cache.put(key, text) -> true | nil, message   (256 KiB a value, 512 values)
static int l_cache_put(lua_State *L)
{
    struct pin_bridge *b = cur_bridge(L);
    size_t kl, vl;
    const char *key = luaL_checklstring(L, 1, &kl);
    const char *val = luaL_checklstring(L, 2, &vl);
    char path[220], dir[200];
    if (vl > BR_CACHE_VALUE_MAX) return fail2(L, "the value is larger than 256 KiB");
    snprintf(dir, sizeof dir, "%s/kv", b->cache_dir);
    if (br_mkdirs(b->env.root, dir) < 0) return fail2(L, "the cache folder cannot be created");
    cache_path(b, key, kl, path, sizeof path);
    if (br_cache_kv_room(b, strrchr(path, '/') + 1, vl) < 0) return fail2(L, "the cache is full");     // drops the oldest values
    if (br_write_all(b->env.root, path, val, vl) < 0) return fail2(L, "the cache cannot be written");
    lua_pushboolean(L, 1);
    return 1;
}

static int open_cache(lua_State *L)
{
    static const luaL_Reg f[] = { { "get", l_cache_get }, { "put", l_cache_put }, { 0, 0 } };
    luaL_newlib(L, f);
    return 1;
}

// --------------------------------------------------------- util, time, log
static int l_slug(lua_State *L)
{
    char out[56];
    lua_Integer max = luaL_optinteger(L, 2, 33);      // util.slug(text [, max characters])
    if (max < 1 || max > 52) max = 33;
    br_slug(out, (size_t)max + 1, luaL_checkstring(L, 1));
    lua_pushstring(L, out);
    return 1;
}

static int l_urlencode(lua_State *L)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            luaL_addchar(&b, (char)c);
        else { luaL_addchar(&b, '%'); luaL_addchar(&b, hex[c >> 4]); luaL_addchar(&b, hex[c & 15]); }
    }
    luaL_pushresult(&b);
    return 1;
}

static int l_sha256(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    uint8_t d[32];
    char h[65];
    sha256(s, n, d);
    sha256_hex(d, h);
    lua_pushstring(L, h);
    return 1;
}

static int open_util(lua_State *L)
{
    static const luaL_Reg f[] = { { "slug", l_slug }, { "urlencode", l_urlencode }, { "sha256", l_sha256 }, { 0, 0 } };
    luaL_newlib(L, f);
    return 1;
}

static int l_time_now(lua_State *L)
{
    int64_t us = 0;
    BA->time_utc(&us);
    lua_pushinteger(L, (lua_Integer)(us / 1000000));
    return 1;
}

static int open_time(lua_State *L)
{
    static const luaL_Reg f[] = { { "now", l_time_now }, { 0, 0 } };
    luaL_newlib(L, f);
    return 1;
}

static int l_log(lua_State *L)
{
    struct pin_bridge *b = cur_bridge(L);
    br_log(b, "script: %.400s", luaL_tolstring(L, 1, 0));
    return 0;
}

static int open_log(lua_State *L)
{
    lua_pushcfunction(L, l_log);
    return 1;
}

// ---------------------------------------------------------------------- pkg
// The object fetch(id, pkg) receives. It is only usable during that call.
static struct br_pkg *check_pkg(lua_State *L, struct br_job **jo)
{
    struct br_pkg **ud = luaL_checkudata(L, 1, "pin.bridge.pkg");
    struct br_job *j = cur_job(L);
    if (!*ud || j->pkg != *ud || !j->pkg->lua_open) luaL_error(L, "this package object is no longer open");
    *jo = j;
    return *ud;
}

static const char *pkg_slot(struct br_pkg *p, const char *path)
{
    if (!br_pkg_path_ok(path)) return "file names must be content/<name> or media/<icon|hero|logo|card|cover>.png|jpg";
    if (p->n >= BR_PKG_FILES) return "too many files in one item";
    for (int i = 0; i < p->n; i++) if (!strcmp(p->f[i].path, path)) return "this file name was already added";
    return 0;
}

static void spool_path(struct pin_bridge *b, char *out, size_t cap)
{
    char dir[200];
    snprintf(dir, sizeof dir, "%s/spool", b->cache_dir);
    br_mkdirs(b->env.root, dir);
    snprintf(out, cap, "%s/%08x-%u.part", dir, (unsigned)br_now_ms(), b->spool_seq++);
}

static int k_add_url(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    struct br_job *j = cur_job(L);
    struct br_fetch *fx = j->fx;
    struct br_pkg *p = j->pkg;
    struct br_pkg_file *f = p ? &p->f[p->n] : 0;
    int n = 1;
    if (!fx || !p) return fail2(L, "the download was lost");
    if (fx->fd >= 0) { BA->fs_close(fx->fd); fx->fd = -1; }
    if (fx->failed || fx->status != 200) {
        BA->fs_remove(j->b->env.root, f->src);
        lua_pushnil(L);
        if (fx->failed) lua_pushstring(L, fx->err);
        else lua_pushfstring(L, "the source answered HTTP %d", fx->status);
        n = 2;
    } else {
        uint8_t d[32];
        sha256_final(&fx->sha, d);
        sha256_hex(d, f->sha);
        f->size = fx->got;
        f->spooled = 1;
        p->total += fx->got;
        p->n++;
        lua_pushboolean(L, 1);
    }
    br_fetch_free(fx);
    j->fx = 0;
    return n;
}

// pkg:add_url(name, url) -> true | nil, message. The bytes go straight to a
// scratch file and are hashed on the way; the script never holds them.
static int l_pkg_add_url(lua_State *L)
{
    struct br_job *j;
    struct br_pkg *p = check_pkg(L, &j);
    const char *path = luaL_checkstring(L, 2), *url = luaL_checkstring(L, 3);
    const char *why = pkg_slot(p, path);
    if (why) return fail2(L, why);
    if (j->fx) return fail2(L, "another request is still running");
    if (++j->fetches > BR_TASK_FETCHES) return fail2(L, "too many requests in one call");
    if (p->total >= j->b->info.max_item_bytes) return fail2(L, "the item is larger than the bridge's limit");
    struct br_pkg_file *f = &p->f[p->n];
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    spool_path(j->b, f->src, sizeof f->src);
    j->fx = br_fetch_start(j->b, url, 1, f->src, j->b->info.max_item_bytes - p->total, &why);
    if (!j->fx) return fail2(L, why);
    return pin_lua_wait(L, k_add_url, 0);
}

// pkg:add_file(name, folder, path) -> true | nil, message
static int l_pkg_add_file(lua_State *L)
{
    struct br_job *j;
    struct br_pkg *p = check_pkg(L, &j);
    const char *path = luaL_checkstring(L, 2), *rel = luaL_checkstring(L, 4);
    const char *why = pkg_slot(p, path);
    struct pin_stat st;
    if (why) return fail2(L, why);
    struct br_pkg_file *f = &p->f[p->n];
    memset(f, 0, sizeof *f);
    if (!*rel || join_path(j->b, luaL_checkstring(L, 3), rel, f->src, sizeof f->src, &why)) return fail2(L, *rel ? why : "a file path is needed");
    if (BA->fs_stat(j->b->env.root, f->src, &st) < 0 || st.type != PIN_FT_FILE) return fail2(L, "no such file");
    if (st.size > j->b->info.max_item_bytes - (p->total < j->b->info.max_item_bytes ? p->total : j->b->info.max_item_bytes))
        return fail2(L, "the item is larger than the bridge's limit");
    snprintf(f->path, sizeof f->path, "%s", path);
    p->n++;                                               // hashed and counted when the package is built
    lua_pushboolean(L, 1);
    return 1;
}

// pkg:add_data(name, text) -> true | nil, message   (at most 1 MiB)
static int l_pkg_add_data(lua_State *L)
{
    struct br_job *j;
    struct br_pkg *p = check_pkg(L, &j);
    size_t n;
    const char *path = luaL_checkstring(L, 2), *data = luaL_checklstring(L, 3, &n);
    const char *why = pkg_slot(p, path);
    if (why) return fail2(L, why);
    if (n > BR_FILE_READ_MAX) return fail2(L, "the data is larger than 1 MiB");
    struct br_pkg_file *f = &p->f[p->n];
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    spool_path(j->b, f->src, sizeof f->src);
    if (br_write_all(j->b->env.root, f->src, data, n) < 0) return fail2(L, "the scratch file cannot be written");
    uint8_t d[32];
    sha256(data, n, d);
    sha256_hex(d, f->sha);
    f->size = n;
    f->spooled = 1;
    p->total += n;
    p->n++;
    lua_pushboolean(L, 1);
    return 1;
}

static void pkg_meta(lua_State *L)
{
    static const luaL_Reg m[] = { { "add_url", l_pkg_add_url }, { "add_file", l_pkg_add_file },
                                  { "add_data", l_pkg_add_data }, { 0, 0 } };
    if (luaL_newmetatable(L, "pin.bridge.pkg")) {
        luaL_newlib(L, m);
        lua_setfield(L, -2, "__index");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "__metatable");               // scripts cannot read or replace it
    }
    lua_pop(L, 1);
}

void br_push_pkg(lua_State *L, struct br_pkg *p)
{
    struct br_pkg **ud = lua_newuserdatauv(L, sizeof *ud, 0);
    *ud = p;
    luaL_setmetatable(L, "pin.bridge.pkg");
}

static int open_json_and_meta(lua_State *L)
{
    pkg_meta(L);
    return br_open_json(L);
}

const struct pin_lua_module br_modules[] = {
    { "json", open_json_and_meta },
    { "http", open_http },
    { "files", open_files },
    { "cache", open_cache },
    { "util", open_util },
    { "time", open_time },
    { "log", open_log },
};
const int br_n_modules = (int)(sizeof br_modules / sizeof br_modules[0]);
