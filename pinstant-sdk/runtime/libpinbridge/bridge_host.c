// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_host.c - the store-bridge host: manifest validation, the store
// contract (docs/marketplace-api.md) mapped onto the script functions info /
// list / detail / fetch, and the request state machine. See pin_bridge.h.
#include "bridge_int.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t br_now_ms(void) { return (uint32_t)(BA->time_us() / 1000); }

void br_log(struct pin_bridge *b, const char *fmt, ...)
{
    char line[600];
    va_list ap;
    if (!b->env.log) return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    b->env.log(b->env.ud, line);
}

// ================================================================= manifest
static int mfail(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (err && cap) vsnprintf(err, cap, fmt, ap);
    va_end(ap);
    return -1;
}

// Copy a JSON array of strings into rows of `width` bytes. Returns the count or -1.
static int str_list(const char *js, const json_tok_t *t, int n, int obj, const char *key,
                    char *rows, size_t width, int max)
{
    int a = json_obj_get(js, t, n, obj, key);
    if (a < 0) return 0;
    if (t[a].type != JSON_ARR || t[a].size > max) return -1;
    for (int i = 0; i < t[a].size; i++) {
        int e = json_arr_get(t, n, a, i);
        if (e < 0 || t[e].type != JSON_STR) return -1;
        int l = json_str(js, &t[e], rows + (size_t)i * width, width);
        if (l < 0 || (size_t)l >= width) return -1;
    }
    return t[a].size;
}

int pin_bridge_manifest_parse(const char *js, size_t len, struct pin_bridge_info *o,
                              int unsafe, char *err, size_t cap)
{
    enum { MAXT = 512 };
    json_tok_t *t = malloc(sizeof *t * MAXT);
    char type[16] = "", delivers[4][33];
    int64_t v = 0;
    int r = -1;
    memset(o, 0, sizeof *o);
    if (!t) return mfail(err, cap, "out of memory");
    int n = json_parse(js, len, t, MAXT);
    if (n <= 0 || t[0].type != JSON_OBJ) { mfail(err, cap, "bridge.json is not a JSON object (or is too large)"); goto out; }
    json_get_str(js, t, n, 0, "type", type, sizeof type);
    if (strcmp(type, "bridge")) { mfail(err, cap, "\"type\" must be \"bridge\""); goto out; }
    // A bridge package holds a script, never a program.
    static const char *const banned[] = { "entry", "permissions", "provides", "requires", "sdk_api", "abi" };
    for (size_t i = 0; i < sizeof banned / sizeof banned[0]; i++)
        if (json_obj_get(js, t, n, 0, banned[i]) >= 0) { mfail(err, cap, "a bridge manifest must not have \"%s\"", banned[i]); goto out; }
    if (json_get_str(js, t, n, 0, "id", o->id, sizeof o->id) < 0 || !br_id_ok(o->id)) { mfail(err, cap, "\"id\" must be a package id like org.example.bridge.name"); goto out; }
    if (json_get_str(js, t, n, 0, "title", o->title, sizeof o->title) < 0 || !o->title[0]) { mfail(err, cap, "\"title\" is missing"); goto out; }
    if (json_get_int(js, t, n, 0, "version", &v) < 0 || v < 1 || v > 0x7fffffff) { mfail(err, cap, "\"version\" must be an integer >= 1"); goto out; }
    o->version = (int)v;
    json_get_str(js, t, n, 0, "version_name", o->version_name, sizeof o->version_name);
    int b = json_obj_get(js, t, n, 0, "bridge");
    if (b < 0 || t[b].type != JSON_OBJ) { mfail(err, cap, "the \"bridge\" object is missing"); goto out; }
    if (json_get_int(js, t, n, b, "api", &v) < 0 || v != PIN_BRIDGE_API) { mfail(err, cap, "\"bridge.api\" must be %d", PIN_BRIDGE_API); goto out; }
    o->api = (int)v;
    snprintf(o->script, sizeof o->script, "bridge.lua");
    if (json_obj_get(js, t, n, b, "script") >= 0) {
        if (json_get_str(js, t, n, b, "script", o->script, sizeof o->script) < 0) { mfail(err, cap, "\"bridge.script\" must be a file name"); goto out; }
        size_t sl = strlen(o->script);
        int ok = sl > 4 && sl < 60 && !strcmp(o->script + sl - 4, ".lua") && o->script[0] != '.';
        for (const char *p = o->script; *p && ok; p++)
            ok = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-';
        if (!ok) { mfail(err, cap, "\"bridge.script\" must be a plain .lua file name in the package root"); goto out; }
    }
    int nd = str_list(js, t, n, b, "delivers", delivers[0], 33, 4);
    if (nd < 1) { mfail(err, cap, "\"bridge.delivers\" must list \"data\" (and \"native\" if the bridge delivers programs)"); goto out; }
    for (int i = 0; i < nd; i++) {
        if (!strcmp(delivers[i], "data")) o->delivers_data = 1;
        else if (!strcmp(delivers[i], "native")) o->delivers_native = 1;
        else { mfail(err, cap, "\"bridge.delivers\": unknown value \"%s\"", delivers[i]); goto out; }
    }
    o->n_formats = str_list(js, t, n, b, "formats", o->formats[0], 33, PIN_BRIDGE_MAX_FORMATS);
    if (o->n_formats < 1) { mfail(err, cap, "\"bridge.formats\" must list at least one format id"); goto out; }
    for (int i = 0; i < o->n_formats; i++)
        if (!br_name_ok(o->formats[i], 32)) { mfail(err, cap, "\"bridge.formats\": \"%s\" is not a format id", o->formats[i]); goto out; }
    if (json_get_str(js, t, n, b, "id_prefix", o->id_prefix, sizeof o->id_prefix) < 0 || !br_id_ok(o->id_prefix) || strlen(o->id_prefix) > 30) {
        mfail(err, cap, "\"bridge.id_prefix\" must be a package id prefix of at most 30 characters, like bridged.example"); goto out;
    }
    o->n_hosts = str_list(js, t, n, b, "hosts", o->hosts[0], 128, PIN_BRIDGE_MAX_HOSTS);
    if (o->n_hosts < 0) { mfail(err, cap, "\"bridge.hosts\" must be a list of at most %d host names", PIN_BRIDGE_MAX_HOSTS); goto out; }
    for (int i = 0; i < o->n_hosts; i++)
        if (!br_host_ok(o->hosts[i], unsafe)) { mfail(err, cap, "\"bridge.hosts\": \"%s\" is not a public host name (lowercase, no addresses, no local names)", o->hosts[i]); goto out; }
    o->n_folders = str_list(js, t, n, b, "folders", o->folders[0], 33, PIN_BRIDGE_MAX_FOLDERS);
    if (o->n_folders < 0) { mfail(err, cap, "\"bridge.folders\" must be a list of at most %d names", PIN_BRIDGE_MAX_FOLDERS); goto out; }
    for (int i = 0; i < o->n_folders; i++)
        if (!br_name_ok(o->folders[i], 32)) { mfail(err, cap, "\"bridge.folders\": \"%s\" is not a folder name ([a-z0-9-])", o->folders[i]); goto out; }
    o->check_hours = 24;
    if (json_obj_get(js, t, n, b, "check_hours") >= 0) {
        if (json_get_int(js, t, n, b, "check_hours", &v) < 0 || v < 1 || v > 720) { mfail(err, cap, "\"bridge.check_hours\" must be 1..720"); goto out; }
        o->check_hours = (int)v;
    }
    o->max_item_bytes = BR_ITEM_BYTES_DEF;
    if (json_obj_get(js, t, n, b, "max_item_mb") >= 0) {
        if (json_get_int(js, t, n, b, "max_item_mb", &v) < 0 || v < 1 || v > (int64_t)(BR_ITEM_BYTES_MAX >> 20)) { mfail(err, cap, "\"bridge.max_item_mb\" must be 1..256"); goto out; }
        o->max_item_bytes = (uint64_t)v << 20;
    }
    br_store_id(o->store_id, o->id);
    r = 0;
out:
    free(t);
    return r;
}

// ============================================================ open / close
pin_bridge *pin_bridge_open(const struct pin_bridge_env *env, char *err, size_t errcap)
{
    char path[220];
    size_t len = 0;
    if (!env || !env->bridge_dir || !env->cache_dir) { mfail(err, errcap, "bad arguments"); return 0; }
    pin_bridge *b = calloc(1, sizeof *b);
    if (!b) { mfail(err, errcap, "out of memory"); return 0; }
    b->env = *env;
    b->unsafe = env->unsafe_allow_private;
    snprintf(b->bridge_dir, sizeof b->bridge_dir, "%s", env->bridge_dir);
    snprintf(b->cache_dir, sizeof b->cache_dir, "%s", env->cache_dir);
    snprintf(path, sizeof path, "%s/manifest.json", b->bridge_dir);       // an installed package
    char *js = br_read_all(env->root, path, 64u << 10, &len);
    if (!js) {                                                            // a source folder (pin bridge ...)
        snprintf(path, sizeof path, "%s/bridge.json", b->bridge_dir);
        js = br_read_all(env->root, path, 64u << 10, &len);
    }
    if (!js) { mfail(err, errcap, "cannot read %s", path); free(b); return 0; }
    int r = pin_bridge_manifest_parse(js, len, &b->info, b->unsafe, err, errcap);
    free(js);
    if (r) { free(b); return 0; }
    if (env->store_url && env->store_url[0]) snprintf(b->store_url, sizeof b->store_url, "%s", env->store_url);
    else snprintf(b->store_url, sizeof b->store_url, "bridge://%s", b->info.id);
    for (int i = 0; i < env->n_folders && b->n_folders < PIN_BRIDGE_MAX_FOLDERS; i++) {
        const struct pin_bridge_folder *f = &env->folders[i];
        int declared = 0;
        for (int k = 0; k < b->info.n_folders; k++) declared |= !strcmp(b->info.folders[k], f->name);
        // "" = the root itself; otherwise a relative path under the root.
        if (!declared || (f->path[0] && !br_relpath_ok(f->path)) || strlen(f->path) >= sizeof b->folder_path[0]) continue;
        snprintf(b->folder_name[b->n_folders], sizeof b->folder_name[0], "%s", f->name);
        snprintf(b->folder_path[b->n_folders], sizeof b->folder_path[0], "%s", f->path);
        b->n_folders++;
    }
    if (env->transport) br_guard_init(&b->guard, env->transport, &b->unsafe);
    br_mkdirs(env->root, b->cache_dir);
    br_cache_sweep(b);
    b->t_last = br_now_ms();
    return b;
}

const struct pin_bridge_info *pin_bridge_get_info(const pin_bridge *b) { return &b->info; }

size_t pin_bridge_script_memory(const pin_bridge *b, size_t *peak)
{
    if (peak) *peak = b->P ? pin_lua_mem_peak(b->P) : b->mem_peak;
    return b->P ? pin_lua_mem_used(b->P) : 0;
}

static void job_release(struct br_job *j);

void pin_bridge_spin_down(pin_bridge *b)
{
    for (int i = 0; i < BR_MAX_JOBS; i++)
        if (b->jobs[i].used && b->jobs[i].task) return;        // still in use
    if (b->P) {
        b->mem_peak = pin_lua_mem_peak(b->P);
        size_t left = pin_lua_close(b->P);
        if (left) br_log(b, "lua state closed with %u bytes still allocated", (unsigned)left);
        b->P = 0;
        b->info_ok = 0;
    }
}

void pin_bridge_close(pin_bridge *b)
{
    if (!b) return;
    for (int i = 0; i < BR_MAX_JOBS; i++) if (b->jobs[i].used) job_release(&b->jobs[i]);
    pin_bridge_spin_down(b);
    br_cache_free(b);
    if (b->env.transport) {
        http_close_idle_transport(&b->guard);
        free(b->guard.ctx);
    }
    free(b);
}

static uint32_t lua_now(void *ud) { (void)ud; return br_now_ms(); }
static void lua_logcb(void *ud, const char *line) { br_log(ud, "script: %s", line); }

static int lua_up(pin_bridge *b, char *err, size_t cap)
{
    char path[240];
    size_t len = 0;
    if (b->P) return 0;
    snprintf(path, sizeof path, "%s/%s", b->bridge_dir, b->info.script);
    char *src = br_read_all(b->env.root, path, 1u << 20, &len);
    if (!src) return mfail(err, cap, "the bridge script %s cannot be read (or is over 1 MiB)", b->info.script);
    struct pin_lua_config c;
    memset(&c, 0, sizeof c);
    c.consumer = "bridge";
    c.libs = PIN_LUA_LIBS_DATA;                    // no coroutine library: the host owns scheduling
    c.modules = br_modules;
    c.n_modules = br_n_modules;
    c.now_ms = lua_now;
    c.log = lua_logcb;
    c.ud = b;
    c.limits.mem_bytes = b->env.mem_bytes;
    b->P = pin_lua_open(&c);
    if (!b->P) { free(src); return mfail(err, cap, "out of memory"); }
    char name[80];
    snprintf(name, sizeof name, "=%s", b->info.script);
    int r = pin_lua_load(b->P, name, src, len);
    free(src);
    if (r) {
        mfail(err, cap, "the bridge script failed to load: %s", pin_lua_error(b->P));
        pin_lua_close(b->P);
        b->P = 0;
        return -1;
    }
    b->info_ok = 0;
    return 0;
}

int pin_bridge_check_script(pin_bridge *b, char *err, size_t cap)
{
    static const char *const fn[] = { "info", "list", "detail", "fetch" };
    if (lua_up(b, err, cap)) return -1;
    for (int i = 0; i < 4; i++) {
        pin_lua_task *t = pin_lua_task_new(b->P, fn[i]);
        if (!t) return mfail(err, cap, "%s", pin_lua_error(b->P));
        pin_lua_task_free(t);
    }
    return 0;
}

// ============================================================ Lua -> C data
// All of these run inside a task (protected, budgeted) and use raw access,
// so a metatable on a returned table cannot run code here.
static int raw_field(lua_State *L, int idx, const char *key)
{
    idx = lua_absindex(L, idx);
    lua_pushstring(L, key);
    return lua_rawget(L, idx);
}

// Copy a string field, cut at cap-1 bytes on a UTF-8 boundary. 1 if present.
static int get_text(lua_State *L, int idx, const char *key, char *out, size_t cap)
{
    int ok = 0;
    out[0] = 0;
    if (raw_field(L, idx, key) == LUA_TSTRING) {
        size_t n;
        const char *s = lua_tolstring(L, -1, &n);
        if (n >= cap) { n = cap - 1; while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--; }
        memcpy(out, s, n);
        out[n] = 0;
        for (size_t i = 0; i < n; i++) if ((unsigned char)out[i] < 0x20) out[i] = ' ';
        ok = n > 0;
    }
    lua_pop(L, 1);
    return ok;
}

static int64_t get_int(lua_State *L, int idx, const char *key, int64_t def)
{
    int64_t v = def;
    if (raw_field(L, idx, key) == LUA_TNUMBER) {
        if (lua_isinteger(L, -1)) v = lua_tointeger(L, -1);
        else { double d = lua_tonumber(L, -1); if (d >= 0 && d < 9e15) v = (int64_t)d; }
    }
    lua_pop(L, 1);
    return v;
}

static int url_declared(pin_bridge *b, const char *url)
{
    struct br_url u;
    const char *why;
    return br_url_check(&b->info, b->unsafe, url, &u, &why) == 0;
}

static const char *const ART_KEY[5] = { "icon", "hero", "logo", "card", "cover" };

// Read one item table at idx. 0 ok; else *why says what is wrong.
static int parse_item(lua_State *L, int idx, pin_bridge *b, struct br_item *it, const char **why)
{
    char tmp[512];
    memset(it, 0, sizeof *it);
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) != LUA_TTABLE) { *why = "an item must be a table"; return -1; }
    // "<id_prefix>.<id>" is the package id: at most 64 characters in all.
    if (!get_text(L, idx, "id", it->id, sizeof it->id) || !br_item_id_ok(it->id) || strlen(it->id) + strlen(b->info.id_prefix) + 1 > 64) {
        *why = "item.id must be a-z, 0-9 and '-', starting with a letter or digit, and short enough that <id_prefix>.<id> fits 64 characters (util.slug makes one)";
        return -1;
    }
    if (!get_text(L, idx, "title", it->title, sizeof it->title)) { *why = "item.title is missing"; return -1; }
    get_text(L, idx, "format", it->format, sizeof it->format);
    int fmt_ok = 0;
    for (int i = 0; i < b->info.n_formats; i++) fmt_ok |= !strcmp(b->info.formats[i], it->format);
    if (!fmt_ok) { *why = "item.format is not one of the bridge's declared formats"; return -1; }
    int64_t v = get_int(L, idx, "version", 1);
    if (v < 1 || v > 0x7fffffff) { *why = "item.version must be an integer >= 1"; return -1; }
    it->version = (int)v;
    if (!get_text(L, idx, "version_name", it->version_name, sizeof it->version_name))
        snprintf(it->version_name, sizeof it->version_name, "%d", it->version);
    get_text(L, idx, "creator", it->creator, sizeof it->creator);
    get_text(L, idx, "license", it->license, sizeof it->license);
    get_text(L, idx, "section", it->section, sizeof it->section);
    it->size = get_int(L, idx, "size", 0);
    if (it->size < 0) it->size = 0;
    if (get_text(L, idx, "home", tmp, sizeof it->home) && !strncmp(tmp, "https://", 8)) snprintf(it->home, sizeof it->home, "%s", tmp);
    if (raw_field(L, idx, "description") == LUA_TSTRING) {
        size_t n;
        const char *s = lua_tolstring(L, -1, &n);
        if (n > 4000) { n = 4000; while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--; }
        it->description = malloc(n + 1);
        if (it->description) {
            memcpy(it->description, s, n);
            it->description[n] = 0;
            for (size_t i = 0; i < n; i++)
                if ((unsigned char)it->description[i] < 0x20 && it->description[i] != '\n') it->description[i] = ' ';
        }
    }
    lua_pop(L, 1);
    if (raw_field(L, idx, "tags") == LUA_TTABLE) {
        for (lua_Integer i = 1; i <= 32 && it->n_tags < 10; i++) {
            int ty = lua_rawgeti(L, -1, i);
            if (ty == LUA_TNIL) { lua_pop(L, 1); break; }
            if (ty == LUA_TSTRING) {
                br_slug(tmp, 33, lua_tostring(L, -1));
                if (tmp[0] && strcmp(tmp, "emulated") && strcmp(tmp, "native")) snprintf(it->tags[it->n_tags++], 33, "%s", tmp);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    // Art: only addresses on the bridge's declared hosts are passed on.
    if (raw_field(L, idx, "art") == LUA_TTABLE) {
        for (int k = 0; k < 5; k++)
            if (get_text(L, -1, ART_KEY[k], tmp, sizeof tmp) && url_declared(b, tmp)) snprintf(it->art[k], sizeof it->art[k], "%s", tmp);
    }
    lua_pop(L, 1);
    return 0;
}

// ---- task io: info ----
static int take_info(lua_State *L, int n, void *ud)
{
    struct br_job *j = ud;
    pin_bridge *b = j->b;
    char tmp[256];
    if (n < 1 || lua_type(L, 1) != LUA_TTABLE) return 0;
    get_text(L, 1, "name", b->name, sizeof b->name);
    get_text(L, 1, "description", b->description, sizeof b->description);
    if (get_text(L, 1, "home", tmp, sizeof tmp) && !strncmp(tmp, "https://", 8)) snprintf(b->home, sizeof b->home, "%s", tmp);
    b->page_size = (int)get_int(L, 1, "page_size", 0);
    if (b->page_size < 0 || b->page_size > 100) b->page_size = 0;
    b->n_sections = 0;
    if (raw_field(L, 1, "sections") == LUA_TTABLE) {
        for (lua_Integer i = 1; i <= 32; i++) {
            int ty = lua_rawgeti(L, -1, i);
            if (ty == LUA_TSTRING) {
                size_t l;
                const char *s = lua_tolstring(L, -1, &l);
                if (l && l < sizeof b->sections[0]) memcpy(b->sections[b->n_sections++], s, l + 1);
            }
            lua_pop(L, 1);
            if (ty == LUA_TNIL) break;
        }
    }
    lua_pop(L, 1);
    b->info_ok = 1;
    return 0;
}

// ---- task io: list ----
static int push_list(lua_State *L, void *ud)
{
    struct br_job *j = ud;
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, j->spage);               lua_setfield(L, -2, "page");
    if (j->query[0])   { lua_pushstring(L, j->query);   lua_setfield(L, -2, "query"); }
    if (j->section[0]) { lua_pushstring(L, j->section); lua_setfield(L, -2, "section"); }
    if (j->format[0])  { lua_pushstring(L, j->format);  lua_setfield(L, -2, "format"); }
    return 1;
}

static int take_list(lua_State *L, int n, void *ud)
{
    struct br_job *j = ud;
    pin_bridge *b = j->b;
    if (n < 1 || lua_type(L, 1) != LUA_TTABLE) return 0;
    j->pages = (int)get_int(L, 1, "pages", 1);
    j->total = (int)get_int(L, 1, "total", -1);
    if (raw_field(L, 1, "items") == LUA_TTABLE) {
        for (lua_Integer i = 1; i <= BR_LIST_ITEMS && j->n_items < BR_LIST_ITEMS; i++) {
            const char *why = 0;
            if (lua_rawgeti(L, -1, i) == LUA_TNIL) { lua_pop(L, 1); break; }
            if (j->n_items == j->cap_items) {
                int c = j->cap_items ? j->cap_items * 2 : 32;
                struct br_item *q = realloc(j->items, sizeof *q * (size_t)c);
                if (!q) { lua_pop(L, 1); break; }
                j->items = q;
                j->cap_items = c;
            }
            struct br_item *it = &j->items[j->n_items];
            if (parse_item(L, -1, b, it, &why) == 0) {
                if (j->format[0] && strcmp(j->format, it->format)) br_item_free(it);
                else j->n_items++;
            } else {
                br_item_free(it);
                br_log(b, "list(): item %d dropped: %s", (int)i, why);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return 0;
}

// ---- task io: detail ----
static int push_id(lua_State *L, void *ud)
{
    struct br_job *j = ud;
    lua_pushstring(L, j->id);
    return 1;
}

static int take_detail(lua_State *L, int n, void *ud)
{
    struct br_job *j = ud;
    const char *why = 0;
    j->version = 0;
    if (n < 1 || lua_type(L, 1) != LUA_TTABLE) return 0;                 // nil: no such item
    if (parse_item(L, 1, j->b, &j->item, &why)) {
        br_item_free(&j->item);
        br_log(j->b, "detail(\"%s\"): %s", j->id, why);
        return 0;
    }
    if (strcmp(j->item.id, j->id)) { br_item_free(&j->item); br_log(j->b, "detail(\"%s\") returned a different id", j->id); return 0; }
    j->version = j->item.version;
    return 0;
}

// ---- task io: fetch ----
static int push_fetch(lua_State *L, void *ud)
{
    struct br_job *j = ud;
    lua_pushstring(L, j->id);
    br_push_pkg(L, j->pkg);
    return 2;
}

// ================================================================= answers
static void emit_origin(struct sb *o, pin_bridge *b)
{
    sb_str(o, "\"origin\":{\"store_id\":"); sb_json(o, b->info.store_id);
    sb_str(o, ",\"url\":"); sb_json(o, b->store_url); sb_str(o, "}");
}

static void emit_art(struct sb *o, const struct br_item *it)
{
    static const char *const key[5] = { "icon_url", "hero_url", "logo_url", "card_url", "cover_url" };
    for (int k = 0; k < 5; k++) {
        sb_fmt(o, ",\"%s\":", key[k]);
        if (it->art[k][0]) sb_json(o, it->art[k]); else sb_str(o, "null");
    }
}

// One summary object (docs/marketplace-api.md, GET /api/v1/games), left open.
static void emit_summary(struct sb *o, pin_bridge *b, const struct br_item *it)
{
    char pid[80], slug[64];
    snprintf(pid, sizeof pid, "%s.%s", b->info.id_prefix, it->id);
    br_slug(slug, sizeof slug, it->creator);
    sb_str(o, "{\"id\":"); sb_json(o, pid);
    sb_str(o, ",\"title\":"); sb_json(o, it->title);
    sb_fmt(o, ",\"latest_version\":%d,\"version_name\":", it->version); sb_json(o, it->version_name);
    sb_str(o, ",\"category\":"); sb_json(o, it->section[0] ? it->section : "Bridged");
    sb_str(o, ",\"age_rating\":null,\"creator\":{\"id\":"); sb_json(o, slug[0] ? slug : "unknown");
    sb_str(o, ",\"name\":"); sb_json(o, it->creator[0] ? it->creator : "Unknown"); sb_str(o, "}");
    emit_art(o, it);
    sb_fmt(o, ",\"rating_avg\":null,\"rating_count\":0,\"size\":%lld,\"type\":\"game\"", (long long)it->size);
    sb_str(o, ",\"requires\":{\"format\":"); sb_json(o, it->format);
    sb_str(o, ",\"name\":"); sb_json(o, it->format); sb_str(o, "},\"provides\":null,\"tags\":[");
    for (int i = 0; i < it->n_tags; i++) { if (i) sb_str(o, ","); sb_json(o, it->tags[i]); }
    sb_str(o, "],\"derived_tags\":[],\"system\":null,\"license\":");
    if (it->license[0]) sb_json(o, it->license); else sb_str(o, "null");
    sb_str(o, ",\"compatible\":true,\"needs_console_update\":false,\"bridged\":true,");
    emit_origin(o, b);
}

static void emit_full(struct sb *o, struct br_job *j)
{
    if (!j->pkg_sha[0]) { sb_str(o, "null"); return; }
    char pid[80];
    snprintf(pid, sizeof pid, "%s.%s", j->b->info.id_prefix, j->id);
    sb_fmt(o, "{\"version\":%d,\"url\":\"/files/%s-%d.tar.zst\",\"size\":%llu,\"sha256\":\"%s\"}",
           j->version, pid, j->version, (unsigned long long)j->pkg_size, j->pkg_sha);
}

static void answer_json(struct br_job *j, int status)
{
    j->r->status = status;
    snprintf(j->r->content_type_out, sizeof j->r->content_type_out, "application/json");
    j->state = JS_EMIT;
}

static void answer_error(struct br_job *j, int status, const char *code, const char *msg)
{
    sb_free(&j->out);
    sb_str(&j->out, "{\"error\":"); sb_json(&j->out, msg);
    sb_str(&j->out, ",\"code\":"); sb_json(&j->out, code); sb_str(&j->out, "}");
    answer_json(j, status);
}

static void answer_store(struct br_job *j)
{
    pin_bridge *b = j->b;
    struct sb *o = &j->out;
    sb_str(o, "{\"store_id\":"); sb_json(o, b->info.store_id);
    sb_str(o, ",\"name\":"); sb_json(o, b->name[0] ? b->name : b->info.title);
    sb_str(o, ",\"description\":"); sb_json(o, b->description);
    sb_str(o, ",\"url\":"); sb_json(o, b->store_url);
    sb_str(o, ",\"api_version\":1,\"icon\":null,\"icon_variants\":null,\"operator\":null,\"terms_url\":null,"
              "\"features\":[\"bridge\"],\"abi_majors\":[1],\"signing_key\":null,\"app_categories\":[],"
              "\"bridge\":{\"id\":");
    sb_json(o, b->info.id);
    sb_fmt(o, ",\"version\":%d,\"api\":%d,\"check_hours\":%d,\"home\":", b->info.version, b->info.api, b->info.check_hours);
    if (b->home[0]) sb_json(o, b->home); else sb_str(o, "null");
    sb_str(o, ",\"formats\":[");
    for (int i = 0; i < b->info.n_formats; i++) { if (i) sb_str(o, ","); sb_json(o, b->info.formats[i]); }
    sb_str(o, "],\"delivers\":[\"data\"");
    if (b->info.delivers_native) sb_str(o, ",\"native\"");
    sb_str(o, "]}}");
    answer_json(j, 200);
}

static void answer_cats(struct br_job *j)
{
    pin_bridge *b = j->b;
    sb_str(&j->out, "{\"categories\":[");
    for (int i = 0; i < b->n_sections; i++) {
        if (i) sb_str(&j->out, ",");
        sb_str(&j->out, "{\"name\":"); sb_json(&j->out, b->sections[i]); sb_str(&j->out, ",\"count\":null}");
    }
    sb_str(&j->out, "]}");
    answer_json(j, 200);
}

static void answer_list(struct br_job *j)
{
    pin_bridge *b = j->b;
    struct sb *o = &j->out;
    int pages = j->pages < 1 ? 1 : j->pages, per = j->per_page;
    if (b->page_size > 0) pages = (pages * b->page_size + per - 1) / per;      // script pages -> answer pages
    sb_str(o, "{\"games\":[");
    for (int i = 0; i < j->n_items; i++) {
        if (i) sb_str(o, ",");
        if (!j->items[i].section[0] && j->section[0]) snprintf(j->items[i].section, sizeof j->items[i].section, "%s", j->section);
        emit_summary(o, b, &j->items[i]);
        sb_str(o, "}");
    }
    sb_fmt(o, "],\"page\":%d,\"per_page\":%d,\"total\":%d,\"pages\":%d}", j->page, per,
           j->total >= 0 ? j->total : j->n_items, pages);
    answer_json(j, 200);
}

static void answer_detail(struct br_job *j)
{
    struct sb *o = &j->out;
    emit_summary(o, j->b, &j->item);
    sb_str(o, ",\"description\":"); sb_json(o, j->item.description ? j->item.description : "");
    sb_str(o, ",\"links\":[");
    if (j->item.home[0]) { sb_str(o, "{\"type\":\"homepage\",\"url\":"); sb_json(o, j->item.home); sb_str(o, "}"); }
    sb_str(o, "],\"screenshots\":[],\"video_url\":null,\"banner_url\":null,\"media\":null,\"license_note\":null,"
              "\"permissions\":[],\"sdk_api\":null,\"sdk_version\":null");
    sb_fmt(o, ",\"installed_size\":%lld,\"full\":", (long long)(j->pkg_sha[0] ? (long long)j->pkg_size : j->item.size));
    emit_full(o, j);
    // The versions a client needs to update an installed copy by itself: the
    // one it has (?from=N) and, once its package is built, the newer one with
    // its size and hash. A bridge has one channel and no review states.
    sb_str(o, ",\"versions\":[");
    if (j->from > 0) {
        sb_fmt(o, "{\"version\":%d,\"status\":\"published\",\"channel\":\"stable\",\"sdk_min\":\"1.0.0\"}", j->from);
        if (j->version > j->from && j->pkg_sha[0])
            sb_fmt(o, ",{\"version\":%d,\"status\":\"published\",\"channel\":\"stable\",\"sdk_min\":\"1.0.0\",\"size\":%llu,\"sha256\":\"%s\"}",
                   j->version, (unsigned long long)j->pkg_size, j->pkg_sha);
    }
    sb_str(o, "]}");
    answer_json(j, 200);
}

static void answer_update(struct br_job *j)
{
    struct sb *o = &j->out;
    char pid[80];
    snprintf(pid, sizeof pid, "%s.%s", j->b->info.id_prefix, j->id);
    sb_str(o, "{\"id\":"); sb_json(o, pid);
    sb_fmt(o, ",\"from\":%d,\"latest\":%d,\"full\":", j->from, j->version);
    emit_full(o, j);
    sb_str(o, ",\"channel\":\"stable\",\"withdrawn_from\":false,\"deltas\":[],\"deltas_size\":0,\"compatible\":true,\"needs_console_update\":false,");
    emit_origin(o, j->b);
    sb_str(o, "}");
    answer_json(j, 200);
}

// ============================================================ request path
static int hexv(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// The value of query parameter `key`, url-decoded. 1 if present.
static int qparam(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    out[0] = 0;
    while (q && *q) {
        const char *e = strchr(q, '&');
        size_t l = e ? (size_t)(e - q) : strlen(q);
        if (l > kl && !strncmp(q, key, kl) && q[kl] == '=') {
            size_t k = 0;
            for (size_t i = kl + 1; i < l && k + 1 < cap; i++) {
                int c = (unsigned char)q[i];
                if (c == '+') c = ' ';
                else if (c == '%' && i + 2 < l + 0 && hexv(q[i + 1]) >= 0 && hexv(q[i + 2]) >= 0) { c = hexv(q[i + 1]) * 16 + hexv(q[i + 2]); i += 2; }
                if (c < 0x20) c = ' ';
                out[k++] = (char)c;
            }
            out[k] = 0;
            return 1;
        }
        q = e ? e + 1 : 0;
    }
    return 0;
}

// "<id_prefix>.<item>" -> item. 0 ok.
static int item_from_pid(pin_bridge *b, const char *pid, size_t len, char *out, size_t cap)
{
    size_t pl = strlen(b->info.id_prefix);
    if (len <= pl + 1 || len - pl - 1 >= cap || strncmp(pid, b->info.id_prefix, pl) || pid[pl] != '.') return -1;
    memcpy(out, pid + pl + 1, len - pl - 1);
    out[len - pl - 1] = 0;
    return br_item_id_ok(out) ? 0 : -1;
}

static void pkg_paths(struct br_job *j, char *pkg, char *side, char *man, size_t cap)
{
    pin_bridge *b = j->b;
    if (pkg)  snprintf(pkg, cap, "%s/pkg/%s.%s-%d.tar.zst", b->cache_dir, b->info.id_prefix, j->id, j->version);
    if (side) snprintf(side, cap, "%s/pkg/%s.%s-%d.json", b->cache_dir, b->info.id_prefix, j->id, j->version);
    if (man)  snprintf(man, cap, "%s/manifests/%s.%s-%d.json", b->cache_dir, b->info.id_prefix, j->id, j->version);
}

// "version" of a manifest text, 0 if it cannot be read.
static int manifest_version(const char *m, size_t len)
{
    enum { NT = 4096 };
    json_tok_t *t = malloc(sizeof *t * NT);
    int64_t v = 0;
    int n = t ? json_parse(m, len, t, NT) : -1;
    if (n <= 0 || t[0].type != JSON_OBJ || json_get_int(m, t, n, 0, "version", &v) < 0 || v < 1 || v > 0x7fffffff) v = 0;
    free(t);
    return (int)v;
}

// Is this item's package already built? Fills pkg_size / pkg_sha.
static int prepared(struct br_job *j)
{
    char pkg[220], side[220];
    struct pin_stat st;
    size_t len = 0;
    json_tok_t t[16];
    int64_t size = 0;
    pkg_paths(j, pkg, side, 0, sizeof pkg);
    char *js = br_read_all(j->b->env.root, side, 1024, &len);
    if (!js) return 0;
    int n = json_parse(js, len, t, 16), ok = 0;
    if (n > 0 && !json_get_int(js, t, n, 0, "size", &size) && json_get_str(js, t, n, 0, "sha256", j->pkg_sha, sizeof j->pkg_sha) >= 0 && strlen(j->pkg_sha) == 64 &&
        BA->fs_stat(j->b->env.root, pkg, &st) == 0 && st.size == (uint64_t)size) {
        j->pkg_size = (uint64_t)size;
        snprintf(j->pkg_path, sizeof j->pkg_path, "%s", pkg);
        ok = 1;
    } else j->pkg_sha[0] = 0;
    free(js);
    return ok;
}

static void route(struct br_job *j)
{
    pin_bridge *b = j->b;
    const char *path = j->r->path ? j->r->path : "/";
    const char *q = strchr(path, '?');
    size_t pl = q ? (size_t)(q - path) : strlen(path);
    char num[16], tmp[64];
    q = q ? q + 1 : "";
    j->route = RT_STATIC;
    if (strcmp(j->r->method ? j->r->method : "GET", "GET") && strcmp(j->r->method, "HEAD")) {
        answer_error(j, 405, "method_not_allowed", "A bridge store is read-only.");
        return;
    }
    if (pl == 13 && !strncmp(path, "/api/v1/store", 13)) { j->route = RT_STORE; return; }
    if (pl == 18 && !strncmp(path, "/api/v1/categories", 18)) { j->route = RT_CATS; return; }
    if (pl == 13 && !strncmp(path, "/api/v1/games", 13)) {
        j->route = RT_LIST;
        qparam(q, "q", j->query, sizeof j->query);
        qparam(q, "category", j->section, sizeof j->section);
        qparam(q, "format", j->format, sizeof j->format);
        j->page = qparam(q, "page", num, sizeof num) ? atoi(num) : 1;
        j->per_page = qparam(q, "per_page", num, sizeof num) ? atoi(num) : 50;
        if (j->page < 1) j->page = 1;
        if (j->per_page < 1) j->per_page = 50;
        if (j->per_page > 100) j->per_page = 100;
        // A bridge only lists engine-run games: type=engine / shell ask for nothing here.
        j->want_game = !qparam(q, "type", tmp, sizeof tmp) || strstr(tmp, "game") != 0;
        if (qparam(q, "creator", tmp, sizeof tmp) && tmp[0]) j->want_game = 0;
        return;
    }
    if (pl > 14 && !strncmp(path, "/api/v1/games/", 14)) {
        const char *id = path + 14, *end = path + pl, *sl = memchr(id, '/', (size_t)(end - id));
        size_t idl = sl ? (size_t)(sl - id) : (size_t)(end - id);
        if (item_from_pid(b, id, idl, j->id, sizeof j->id) == 0) {
            if (!sl) {
                // ?prepare=1 builds the package; ?prepare=newer&from=N builds it
                // only when the source has a version above N (an update check)
                j->route = RT_DETAIL;
                int has = qparam(q, "prepare", num, sizeof num);
                j->prepare = (has && num[0] == '1') || b->env.prepare_on_detail;
                j->prepare_newer = has && !strcmp(num, "newer");
                j->from = qparam(q, "from", num, sizeof num) ? atoi(num) : 0;
                return;
            }
            if ((size_t)(end - sl) == 7 && !strncmp(sl, "/update", 7)) {
                j->route = RT_UPDATE;
                j->from = qparam(q, "from", num, sizeof num) ? atoi(num) : 0;
                return;
            }
            snprintf(tmp, sizeof tmp, "%.*s", (int)(end - sl), sl);
            if (!strncmp(tmp, "/versions/", 10)) {
                char *e;
                long v = strtol(tmp + 10, &e, 10);
                if (e != tmp + 10 && !strcmp(e, "/manifest") && v > 0 && v <= 0x7fffffff) {
                    j->route = RT_VMANIFEST;
                    j->version = (int)v;
                    return;
                }
            }
        }
    }
    if (pl > 7 && !strncmp(path, "/files/", 7)) {
        // "<id_prefix>.<item>-<version>.tar.zst", nothing else
        const char *name = path + 7, *end = path + pl;
        size_t nl = (size_t)(end - name);
        const char *dash = 0;
        for (const char *p = name; p < end; p++) { if (*p == '/' || *p == '\\') { nl = 0; break; } if (*p == '-') dash = p; }
        if (nl > 8 && nl < 120 && dash && !strncmp(end - 8, ".tar.zst", 8) && item_from_pid(b, name, (size_t)(dash - name), j->id, sizeof j->id) == 0) {
            snprintf(tmp, sizeof tmp, "%.*s", (int)(end - 8 - dash - 1), dash + 1);
            j->version = atoi(tmp);
            snprintf(num, sizeof num, "%d", j->version);
            if (j->version > 0 && !strcmp(num, tmp)) { j->route = RT_FILE; return; }
        }
    }
    answer_error(j, 404, "not_found", "A bridge store does not have this.");
}

// ================================================================= the job
static void job_release(struct br_job *j)
{
    if (j->fx) br_fetch_free(j->fx);
    if (j->task) pin_lua_task_free(j->task);
    if (j->pkg) br_pkg_free(j->pkg);
    for (int i = 0; i < j->n_items; i++) br_item_free(&j->items[i]);
    free(j->items);
    br_item_free(&j->item);
    sb_free(&j->out);
    if (j->fd >= 0) BA->fs_close(j->fd);
    if (j->r) j->r->priv = 0;
    memset(j, 0, sizeof *j);
    j->fd = -1;
}

static void job_finish(struct br_job *j, int err)
{
    pin_bridge_req *r = j->r;
    r->err = err;
    job_release(j);
    if (r->on_done) r->on_done(r, err);
}

static int task_start(struct br_job *j, const char *fn, int (*push)(lua_State *, void *), int (*take)(lua_State *, int, void *))
{
    j->task = pin_lua_task_new(j->b->P, fn);
    if (!j->task) {
        char msg[300];
        snprintf(msg, sizeof msg, "bridge script: %s", pin_lua_error(j->b->P));
        answer_error(j, 502, "bridge_error", msg);
        return -1;
    }
    pin_lua_task_set_ud(j->task, j);
    pin_lua_task_set_io(j->task, push, take, j);
    j->task_run = 1;
    j->fetches = 0;
    return 0;
}

// 1 = the task finished, 0 = still running, -1 = failed (answer set).
// Measurement: the longest single operation so far (one file call, one network poll, one run of the script).
void br_op_note(struct pin_bridge *b, const char *what, uint64_t t0);
static void op_note(pin_bridge *b, const char *what, uint64_t t0) { br_op_note(b, what, t0); }
void br_op_note(struct pin_bridge *b, const char *what, uint64_t t0)
{
    uint64_t d = BA->time_us() - t0;
    if (d > b->op_max_us) { b->op_max_us = d > 0xffffffffu ? 0xffffffffu : (uint32_t)d; b->op_max_what = what; }
}

static int task_drive(struct br_job *j)
{
    if (j->fx) {
        uint64_t n0 = BA->time_us();
        br_fetch_poll(j->fx);
        op_note(j->b, "network", n0);
        if (!j->fx->done) return 0;
    } else if (!j->task_run) {
        answer_error(j, 502, "bridge_error", "bridge script: parked with nothing to wait for");
        return -1;
    }
    // Several slices a poll, for at most BR_POLL_RUN_MS: a script gets on
    // with its work and the caller's frame still gets its time.
    uint64_t t0 = BA->time_us(), budget = (uint64_t)(j->b->env.poll_run_ms ? j->b->env.poll_run_ms : BR_POLL_RUN_MS) * 1000;
    int rc;
    do rc = pin_lua_task_resume(j->task, 0);
    while (rc == PIN_LUA_SLICE && BA->time_us() - t0 < budget);
    {   // the script's own share: a request it started is counted by itself ("request-start")
        uint64_t all = BA->time_us() - t0, mine = all > j->b->op_excl_us ? all - j->b->op_excl_us : 0;
        j->b->op_excl_us = 0;
        if (mine > j->b->op_max_us) { j->b->op_max_us = (uint32_t)mine; j->b->op_max_what = "script"; }
    }
    if (rc == PIN_LUA_SLICE) { j->task_run = 1; return 0; }
    if (rc == PIN_LUA_WAIT) { j->task_run = 0; return 0; }
    if (j->fx) { br_fetch_free(j->fx); j->fx = 0; }
    if (rc == PIN_LUA_DONE) {
        pin_lua_task_free(j->task);
        j->task = 0;
        return 1;
    }
    char msg[400];
    snprintf(msg, sizeof msg, "bridge script: %s", pin_lua_error(j->b->P));
    br_log(j->b, "%s", msg);
    pin_lua_task_free(j->task);
    j->task = 0;
    answer_error(j, rc == PIN_LUA_E_TIME ? 504 : 502, "bridge_error", msg);
    return -1;
}

static void start_list_page(struct br_job *j)
{
    if (task_start(j, "list", push_list, take_list) == 0) j->state = JS_LIST;
}

static void after_info(struct br_job *j)
{
    pin_bridge *b = j->b;
    switch (j->route) {
    case RT_STORE: answer_store(j); break;
    case RT_CATS: answer_cats(j); break;
    case RT_LIST:
        if (!j->want_game) { answer_list(j); break; }
        if (b->page_size > 0) {                 // join script pages into one answer
            int first = (j->page - 1) * j->per_page;
            j->spage = first / b->page_size + 1;
            j->spage_end = j->spage + (j->per_page + b->page_size - 1) / b->page_size - 1;
            if (j->spage_end - j->spage + 1 > BR_LIST_PAGES) j->spage_end = j->spage + BR_LIST_PAGES - 1;
        } else j->spage = j->spage_end = j->page;
        start_list_page(j);
        break;
    case RT_DETAIL:
    case RT_UPDATE:
        if (task_start(j, "detail", push_id, take_detail) == 0) j->state = JS_DETAIL;
        break;
    default: answer_error(j, 500, "internal", "bad route"); break;
    }
}

static void after_detail(struct br_job *j)
{
    if (!j->version) { answer_error(j, 404, "not_found", "The bridge has no such item."); return; }
    int need = j->route == RT_DETAIL ? (j->prepare || (j->prepare_newer && j->from > 0 && j->version > j->from)) : j->version > j->from;
    if (!need || prepared(j)) {
        if (j->route == RT_DETAIL) answer_detail(j); else answer_update(j);
        return;
    }
    char dir[200];
    snprintf(dir, sizeof dir, "%s/pkg", j->b->cache_dir);
    br_mkdirs(j->b->env.root, dir);
    snprintf(dir, sizeof dir, "%s/manifests", j->b->cache_dir);
    br_mkdirs(j->b->env.root, dir);
    j->pkg = br_pkg_new(j->b);
    if (!j->pkg) { answer_error(j, 500, "internal", "out of memory"); return; }
    if (task_start(j, "fetch", push_fetch, 0) == 0) j->state = JS_FETCH;
}

// The package is built: record it and bring the cache back under its cap.
// One file job a call (a write, a sidecar read, a removal), because the
// caller may have a frame to draw between them. Returns 1 when answered.
static int save_step(struct br_job *j)
{
    pin_bridge *b = j->b;
    char side[220], man[220], keep[160];
    pkg_paths(j, 0, side, man, sizeof side);
    snprintf(keep, sizeof keep, "%s.%s-%d", b->info.id_prefix, j->id, j->version);
    switch (j->sub) {
    case 0:
        j->pkg_size = j->pkg->out_size;
        br_write_all(b->env.root, man, j->pkg->manifest.p, j->pkg->manifest.n);
        j->sub = 1;
        return 0;
    case 1:                                       // what else is cached (read once per open bridge)
        if (br_cache_index_step(b)) j->sub = 2;
        return 0;
    case 2:
        if (br_cache_side_write(b, side, j->pkg_size, j->pkg_sha) < 0) { answer_error(j, 500, "internal", "the cache cannot be written"); return 1; }
        j->sub = 3;
        return 0;
    case 3:                                       // least recently used first, never this one
        if (br_cache_trim_step(b, keep)) j->sub = 4;
        return 0;
    case 4:
        if (br_cache_manifests_step(b, 1)) j->sub = 6;
        else j->sub = 5;
        return 0;
    case 5:
        if (br_cache_manifests_step(b, 0)) j->sub = 6;
        return 0;
    default:
        br_log(b, "prepared %s.%s version %d: %llu bytes, sha256 %s", b->info.id_prefix, j->id, j->version,
               (unsigned long long)j->pkg_size, j->pkg_sha);
        br_pkg_free(j->pkg);
        j->pkg = 0;
        if (j->route == RT_DETAIL) answer_detail(j); else answer_update(j);
        return 1;
    }
}

// Start handing a built package over, one file job a call (JS_OPEN).
static void start_file(struct br_job *j)
{
    pin_bridge_req *r = j->r;
    if (j->sub == 0) { if (br_cache_index_step(j->b)) j->sub = 1; return; }
    if (j->sub == 1) {
        if (!prepared(j)) { answer_error(j, 404, "not_found", "This package has not been prepared (ask for the item first)."); return; }
        j->sub = r->range_from <= 0 ? 2 : 3;
        return;
    }
    if (j->sub == 2) {                            // a new download (not a resumed one): it was just used
        char side[220];
        pkg_paths(j, 0, side, 0, sizeof side);
        br_cache_touch(j->b, side);
        j->sub = 3;
        return;
    }
    uint64_t size = j->pkg_size, from = 0, to = size ? size - 1 : 0;
    r->status = 200;
    if (r->range_from >= 0) {
        if ((uint64_t)r->range_from >= size) {
            answer_error(j, 416, "range", "The range starts past the end of the file.");
            return;
        }
        from = (uint64_t)r->range_from;
        if (r->range_to >= 0 && (uint64_t)r->range_to < to) to = (uint64_t)r->range_to;
        if (to < from) { answer_error(j, 416, "range", "Bad range."); return; }
        r->status = 206;
    }
    j->fd = BA->fs_open(j->b->env.root, j->pkg_path, PIN_O_READ);
    if (j->fd < 0 || (from && BA->fs_seek(j->fd, (int64_t)from, PIN_SEEK_SET) < 0)) { answer_error(j, 500, "internal", "the package cannot be opened"); return; }
    r->content_length = size ? (int64_t)(to - from + 1) : 0;
    r->total_size = (int64_t)size;
    r->range_start = (int64_t)from;
    snprintf(r->etag, sizeof r->etag, "\"%.64s\"", j->pkg_sha);
    snprintf(r->content_type_out, sizeof r->content_type_out, "application/zstd");
    j->file_left = (uint64_t)r->content_length;
    j->state = JS_FILE;
}

// Run one job a little. 0 = keep going, 1 = it finished (the slot is free).
static int job_step(struct br_job *j)
{
    pin_bridge *b = j->b;
    pin_bridge_req *r = j->r;
    char msg[400];
    if ((uint32_t)(br_now_ms() - j->t_start) > BR_REQ_WALL_MS && j->state < JS_EMIT) {
        if (j->fx) { br_fetch_free(j->fx); j->fx = 0; }
        if (j->task) { pin_lua_task_free(j->task); j->task = 0; }
        answer_error(j, 504, "bridge_timeout", "The bridge took too long.");
    }
    switch (j->state) {
    case JS_START:
        route(j);
        if (j->state == JS_EMIT) break;
        if (j->route == RT_FILE) { j->state = JS_OPEN; j->sub = 0; break; }
        if (j->route == RT_VMANIFEST) {
            char man[220];
            size_t len = 0;
            pkg_paths(j, 0, 0, man, sizeof man);
            char *m = br_read_all(b->env.root, man, 1u << 20, &len);
            if (!m && b->env.installed_dir) {
                // The cache was trimmed or cleared: the installed copy's own
                // manifest is the record of that version, if it is that version.
                snprintf(man, sizeof man, "%s/%s.%s/manifest.json", b->env.installed_dir, b->info.id_prefix, j->id);
                m = br_read_all(b->env.root, man, 1u << 20, &len);
                if (m && manifest_version(m, len) != j->version) { free(m); m = 0; }
            }
            while (m && len && (m[len - 1] == '\n' || m[len - 1] == '\r' || m[len - 1] == ' ' || m[len - 1] == '\t')) len--;
            if (!m || len < 2 || m[len - 1] != '}') { free(m); answer_error(j, 404, "not_found", "The bridge no longer has this version's manifest."); break; }
            sb_put(&j->out, m, len - 1);          // as the store does: the manifest plus where it came from
            sb_str(&j->out, ",");
            emit_origin(&j->out, b);
            sb_str(&j->out, "}");
            free(m);
            answer_json(j, 200);
            break;
        }
        uint64_t l0 = BA->time_us();
        int up = lua_up(b, msg, sizeof msg);
        op_note(b, "script-load", l0);
        if (up) { br_log(b, "%s", msg); answer_error(j, 502, "bridge_error", msg); break; }
        if (b->info_ok) { after_info(j); break; }
        if (task_start(j, "info", 0, take_info) == 0) j->state = JS_INFO;
        break;
    case JS_INFO: {
        int d = task_drive(j);
        if (d == 1) {
            if (!b->info_ok) answer_error(j, 502, "bridge_error", "bridge script: info() must return a table");
            else after_info(j);
        }
        break;
    }
    case JS_LIST: {
        int d = task_drive(j);
        if (d == 1) {
            if (j->spage < j->spage_end && j->spage < j->pages && j->n_items < j->per_page) { j->spage++; start_list_page(j); }
            else answer_list(j);
        }
        break;
    }
    case JS_DETAIL:
        if (task_drive(j) == 1) after_detail(j);
        break;
    case JS_FETCH:
        if (task_drive(j) == 1) {
            char pkg[220];
            pkg_paths(j, pkg, 0, 0, sizeof pkg);
            snprintf(j->pkg_path, sizeof j->pkg_path, "%s", pkg);
            if (br_pkg_begin(j->pkg, &j->item, pkg)) {
                snprintf(msg, sizeof msg, "bridge script: %s", j->pkg->err);
                answer_error(j, 502, "bridge_error", msg);
            } else j->state = JS_BUILD;
        }
        break;
    case JS_BUILD:
        // small steps (16 KiB of reading, hashing or writing each) for the poll's time budget
        for (uint64_t t0 = BA->time_us(), budget = (uint64_t)(b->env.poll_run_ms ? b->env.poll_run_ms : BR_POLL_RUN_MS) * 1000;
             j->state == JS_BUILD; ) {
            const char *what = br_pkg_stage_name(j->pkg);
            uint64_t o0 = BA->time_us();
            int s = br_pkg_step(j->pkg, j->pkg_sha);
            op_note(b, what, o0);
            if (s < 0) {
                snprintf(msg, sizeof msg, "bridge: %s", j->pkg->err);
                j->pkg_sha[0] = 0;
                answer_error(j, 502, "bridge_error", msg);
            } else if (s == 1) { j->state = JS_SAVE; j->sub = 0; }
            // a step that opened, closed or renamed a file ends this poll: those
            // calls are the slow ones on a card, and the caller has a frame to draw
            if (BA->time_us() - t0 >= budget || br_pkg_step_was_slow(j->pkg)) break;
        }
        break;
    case JS_SAVE: {
        static const char *const what[] = { "save:manifest", "save:index", "save:sidecar", "save:trim", "save:manifests", "save:manifests", "save:answer" };
        const char *w = what[j->sub < 6 ? j->sub : 6];
        uint64_t o0 = BA->time_us();
        b->step_what = w;
        save_step(j);
        op_note(b, w, o0);
        break;
    }
    case JS_OPEN: {
        static const char *const what[] = { "file:index", "file:check", "file:touch", "file:open" };
        const char *w = what[j->sub < 3 ? j->sub : 3];
        uint64_t o0 = BA->time_us();
        b->step_what = w;
        start_file(j);
        op_note(b, w, o0);
        break;
    }
    case JS_EMIT:
        if (!j->headers_sent) {
            j->headers_sent = 1;
            if (j->out.fail) { sb_free(&j->out); sb_str(&j->out, "{\"error\":\"out of memory\",\"code\":\"internal\"}"); r->status = 500; }
            r->content_length = r->total_size = (int64_t)j->out.n;
            r->range_start = 0;
            if (r->on_headers && r->on_headers(r) < 0) { job_finish(j, PIN_BRIDGE_E_ABORT); return 1; }
            if (r->method && !strcmp(r->method, "HEAD")) j->out_off = j->out.n;
        }
        while (j->out_off < j->out.n) {
            size_t n = j->out.n - j->out_off, room = r->rx_space ? r->rx_space(r) : n;
            if (!room) return 0;
            if (n > room) n = room;
            if (r->on_data && r->on_data(r, j->out.p + j->out_off, n) < 0) { job_finish(j, PIN_BRIDGE_E_ABORT); return 1; }
            j->out_off += n;
            r->received += n;
        }
        job_finish(j, PIN_BRIDGE_OK);
        return 1;
    case JS_FILE: {
        static char chunk[BR_IO_CHUNK];
        if (!j->headers_sent) {
            j->headers_sent = 1;
            if (r->on_headers && r->on_headers(r) < 0) { job_finish(j, PIN_BRIDGE_E_ABORT); return 1; }
            if (r->method && !strcmp(r->method, "HEAD")) j->file_left = 0;
        }
        // 16 KiB at a time (what a socket read hands over), for the poll's time budget
        for (uint64_t t0 = BA->time_us(), budget = (uint64_t)(b->env.poll_run_ms ? b->env.poll_run_ms : BR_POLL_RUN_MS) * 1000; j->file_left; ) {
            size_t n = j->file_left > sizeof chunk ? sizeof chunk : (size_t)j->file_left, room = r->rx_space ? r->rx_space(r) : n;
            if (!room) return 0;
            if (n > room) n = room;
            int64_t got = BA->fs_read(j->fd, chunk, n);
            if (got <= 0) { job_finish(j, -5 /* HTTP_ERR_CLOSED */); return 1; }
            if (r->on_data && r->on_data(r, chunk, (size_t)got) < 0) { job_finish(j, PIN_BRIDGE_E_ABORT); return 1; }
            j->file_left -= (uint64_t)got;
            r->received += (uint64_t)got;
            if (BA->time_us() - t0 >= budget) break;
        }
        if (!j->file_left) { job_finish(j, PIN_BRIDGE_OK); return 1; }
        break;
    }
    default: break;
    }
    return 0;
}

void pin_bridge_req_init(pin_bridge_req *r, const char *method, const char *path)
{
    memset(r, 0, sizeof *r);
    r->method = method ? method : "GET";
    r->path = path;
    r->range_from = -1;
    r->range_to = -1;
    r->content_length = -1;
    r->total_size = -1;
}

int pin_bridge_request(pin_bridge *b, pin_bridge_req *r)
{
    if (r->priv) return PIN_BRIDGE_E_BUSY;
    for (int i = 0; i < BR_MAX_JOBS; i++) {
        struct br_job *j = &b->jobs[i];
        if (j->used) continue;
        memset(j, 0, sizeof *j);
        j->used = 1;
        j->b = b;
        j->r = r;
        j->fd = -1;
        j->t_start = b->t_last = br_now_ms();
        r->priv = j;
        r->status = 0;
        r->received = 0;
        r->err = 0;
        r->etag[0] = 0;
        r->content_type_out[0] = 0;
        return PIN_BRIDGE_OK;
    }
    return PIN_BRIDGE_E_MEM;
}

void pin_bridge_cancel(pin_bridge *b, pin_bridge_req *r)
{
    (void)b;
    struct br_job *j = r->priv;
    if (j && j->used && j->r == r) job_release(j);
}

const char *pin_bridge_poll_max_what(pin_bridge *b) { return b->poll_max_what ? b->poll_max_what : ""; }
uint32_t pin_bridge_op_max_us(pin_bridge *b, const char **what) { if (what) *what = b->op_max_what ? b->op_max_what : ""; return b->op_max_us; }

uint32_t pin_bridge_poll_max_us(pin_bridge *b, int reset)
{
    uint32_t v = b->poll_max_us;
    if (reset) b->poll_max_us = 0;
    return v;
}

int pin_bridge_poll(pin_bridge *b)
{
    int running = 0;
    uint64_t t0 = BA->time_us();
    for (int i = 0; i < BR_MAX_JOBS; i++) {
        struct br_job *j = &b->jobs[i];
        if (!j->used) continue;
        b->t_last = br_now_ms();
        static const char *const what[] = { "start", "info", "list", "detail", "fetch", "build", "save", "open", "emit", "file", "done" };
        uint64_t s0 = BA->time_us();
        b->step_what = what[j->state <= JS_DONE ? j->state : JS_DONE];
        if (j->state == JS_BUILD && j->pkg) b->step_what = br_pkg_stage_name(j->pkg);
        if (!job_step(j)) running++;
        uint64_t sd = BA->time_us() - s0;
        if (sd > b->poll_max_us) b->poll_max_what = b->step_what;
        if (sd > b->poll_max_us) b->poll_max_us = sd > 0xffffffffu ? 0xffffffffu : (uint32_t)sd;
    }
    if (!running && b->P && (uint32_t)(br_now_ms() - b->t_last) > BR_IDLE_MS) pin_bridge_spin_down(b);
    uint64_t dt = BA->time_us() - t0;
    if (dt > b->poll_max_us) b->poll_max_us = dt > 0xffffffffu ? 0xffffffffu : (uint32_t)dt;
    return running;
}
