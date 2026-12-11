// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pin_lua.c - the SDK's shared Lua runtime: one sandboxed interpreter state
// per script world, limits, capability sets and sliced tasks. See pin_lua.h
// and docs/lua-runtime.md. No consumer-specific code lives here.
#include "pin_lua.h"
#include "lualib.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define HOOK_EVERY     1000u        // VM instructions between hook calls
#define STRAY_BUDGET   200000u      // instructions for script code run outside a task (__close)
#define CLOSE_BUDGET   200000u      // ... and while closing the state
#define PAT_CLOCK_MASK 4095u        // pattern steps between clock checks

struct pin_lua {
    lua_State *L;
    struct pin_lua_config cfg;
    size_t   used, peak;
    uint32_t threads;               // live script coroutines
    int      internal_thread;       // the runtime itself is creating a thread
    pin_lua_task *cur;              // the task being resumed
    int      closing;
    uint32_t stray;                 // instructions run outside any task
    char     err[512];
};

struct pin_lua_task {
    pin_lua   *P;
    lua_State *co;
    int        ref;                 // registry reference that keeps co alive
    int        waiting, dead, done;
    uint64_t   instr;
    uint32_t   slice, run_ms, sub_ms, t_enter, pat;
    int        started;
    void      *ud;
    int      (*push_args)(lua_State *L, void *ud);
    int      (*take_results)(lua_State *L, int nresults, void *ud);
    void      *io_ud;
};

// ------------------------------------------------------------------ basics
static void *l_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    pin_lua *P = ud;
    if (!ptr) osize = 0;                       // osize is a type tag for new blocks
    if (nsize == 0) {
        free(ptr);
        P->used -= osize;
        return 0;
    }
    if (nsize > osize && P->used + (nsize - osize) > P->cfg.limits.mem_bytes) return 0;
    void *q = realloc(ptr, nsize);
    if (!q) return 0;
    P->used = P->used - osize + nsize;
    if (P->used > P->peak) P->peak = P->used;
    return q;
}

pin_lua *pin_lua_from(lua_State *L) { return *(pin_lua **)lua_getextraspace(L); }
void *pin_lua_ud(lua_State *L) { return pin_lua_from(L)->cfg.ud; }
lua_State *pin_lua_state(pin_lua *P) { return P->L; }
size_t pin_lua_mem_used(const pin_lua *P) { return P->used; }
size_t pin_lua_mem_peak(const pin_lua *P) { return P->peak; }
const char *pin_lua_error(const pin_lua *P) { return P->err; }

static uint32_t now_ms(pin_lua *P) { return P->cfg.now_ms(P->cfg.ud); }

static void set_err(pin_lua *P, const char *msg)
{
    snprintf(P->err, sizeof P->err, "%s", msg ? msg : "error");
}

static void log_line(pin_lua *P, const char *s)
{
    if (P->cfg.log) P->cfg.log(P->cfg.ud, s);
}

// Hooks Lua's sources call through pinlua_conf.h.
void pinlua_write(const char *s, unsigned long len) { (void)s; (void)len; }
void pinlua_write_error(const char *fmt, const char *arg) { (void)fmt; (void)arg; }

void pinlua_thread_new(lua_State *L, lua_State *L1)
{
    (void)L1;
    pin_lua *P = pin_lua_from(L);
    if (!P || P->internal_thread) return;
    P->threads++;
    if (P->threads > P->cfg.limits.max_coroutines) luaL_error(L, "too many coroutines");
}

void pinlua_thread_free(lua_State *L, lua_State *L1)
{
    (void)L1;
    pin_lua *P = pin_lua_from(L);
    if (P && P->threads) P->threads--;
}

static int over_time(pin_lua *P, pin_lua_task *t)
{
    return (uint32_t)(now_ms(P) - t->t_enter) + t->run_ms > P->cfg.limits.task_ms;
}

void pinlua_pattern_step(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    pin_lua_task *t = P ? P->cur : 0;
    if (!t) {
        if (P && ++P->stray > STRAY_BUDGET) luaL_error(L, "script stopped: budget outside a task");
        return;
    }
    t->pat++;
    if (t->pat > P->cfg.limits.pattern_steps || ((t->pat & PAT_CLOCK_MASK) == 0 && over_time(P, t))) {
        t->dead = PIN_LUA_E_TIME;
        luaL_error(L, "script stopped: pattern too slow");
    }
}

// The count hook: time limits and slices. A dead task is unwound with errors
// until it can be suspended for good (a script may catch errors, but it can
// never run more than HOOK_EVERY instructions between two of them).
static void hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    pin_lua *P = pin_lua_from(L);
    pin_lua_task *t = P->cur;
    if (P->closing || !t) {
        P->stray += HOOK_EVERY;
        if (P->stray > (P->closing ? CLOSE_BUDGET : STRAY_BUDGET))
            luaL_error(L, "script stopped: budget outside a task");
        return;
    }
    t->instr += HOOK_EVERY;
    t->slice += HOOK_EVERY;
    if (!t->dead && (t->instr > P->cfg.limits.task_instr || over_time(P, t))) t->dead = PIN_LUA_E_TIME;
    if (t->dead) {
        if (L == t->co && lua_isyieldable(L)) { lua_yield(L, 0); return; }   // never resumed
        luaL_error(L, "script stopped: time limit");
    }
    if (t->slice >= P->cfg.limits.slice_instr && L == t->co && lua_isyieldable(L)) lua_yield(L, 0);
}

// string.rep runs as one C call that the count hook cannot interrupt, and its
// cost grows with the result: cap the result.
static int s_rep(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    size_t l, ls = 0;
    luaL_checklstring(L, 1, &l);
    lua_Integer n = luaL_checkinteger(L, 2);
    if (!lua_isnoneornil(L, 3)) luaL_checklstring(L, 3, &ls);
    if (n > 0 && (l + ls) && (lua_Unsigned)n > P->cfg.limits.rep_bytes / (l + ls))
        return luaL_error(L, "string.rep: the result would be larger than %d bytes", (int)P->cfg.limits.rep_bytes);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

// ------------------------------------------------------------- base library
static int b_print(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    char line[512];
    size_t k = 0;
    int n = lua_gettop(L);
    for (int i = 1; i <= n && k < sizeof line - 1; i++) {
        size_t l;
        const char *s = luaL_tolstring(L, i, &l);
        if (i > 1 && k < sizeof line - 1) line[k++] = '\t';
        if (l > sizeof line - 1 - k) l = sizeof line - 1 - k;
        memcpy(line + k, s, l);
        k += l;
        lua_pop(L, 1);
    }
    line[k] = 0;
    log_line(P, line);
    return 0;
}

// load(text [, chunkname [, mode [, env]]]): source text only, whatever mode says.
static int b_load(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    size_t l;
    const char *s = luaL_checklstring(L, 1, &l);
    const char *name = luaL_optstring(L, 2, "=(load)");
    int env = !lua_isnone(L, 4);
    if (l > P->cfg.limits.max_source) {
        luaL_pushfail(L);
        lua_pushliteral(L, "chunk too large");
        return 2;
    }
    if (luaL_loadbufferx(L, s, l, name, "t") != LUA_OK) {
        luaL_pushfail(L);
        lua_insert(L, -2);
        return 2;
    }
    if (env) {
        lua_pushvalue(L, 4);
        if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
    }
    return 1;
}

// collectgarbage("count") only: scripts do not steer the collector.
static int b_collectgarbage(lua_State *L)
{
    const char *o = luaL_optstring(L, 1, "collect");
    if (!strcmp(o, "count")) {
        lua_pushnumber(L, (lua_Number)lua_gc(L, LUA_GCCOUNT) + (lua_Number)lua_gc(L, LUA_GCCOUNTB) / 1024);
        return 1;
    }
    lua_pushinteger(L, 0);
    return 1;
}

// setmetatable without __gc. Lua runs finalizers with hooks switched off, so a
// looping finalizer could never be stopped; scripts do not get them. (An
// object is only marked for finalization when __gc is present at this call.)
static int b_setmetatable(lua_State *L)
{
    int t = lua_type(L, 2);
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_argexpected(L, t == LUA_TNIL || t == LUA_TTABLE, 2, "nil or table");
    if (t == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "__gc is not available to scripts");
        lua_pop(L, 1);
    }
    if (luaL_getmetafield(L, 1, "__metatable") != LUA_TNIL) return luaL_error(L, "cannot change a protected metatable");
    lua_settop(L, 2);
    lua_setmetatable(L, 1);
    return 1;
}

static void drop_global(lua_State *L, const char *name)
{
    lua_pushnil(L);
    lua_setglobal(L, name);
}

static int open_all(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    unsigned libs = P->cfg.libs;
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    lua_pop(L, 1);
    drop_global(L, "dofile");
    drop_global(L, "loadfile");
    drop_global(L, "warn");
    lua_pushcfunction(L, b_load);            lua_setglobal(L, "load");
    lua_pushcfunction(L, b_print);           lua_setglobal(L, "print");
    lua_pushcfunction(L, b_collectgarbage);  lua_setglobal(L, "collectgarbage");
    lua_pushcfunction(L, b_setmetatable);    lua_setglobal(L, "setmetatable");
    if (libs & PIN_LUA_LIB_TABLE)     { luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1); lua_pop(L, 1); }
    if (libs & PIN_LUA_LIB_STRING) {
        luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");         // no bytecode out, none in
        lua_getfield(L, -1, "rep");          // string.rep with a size cap (one uninterruptible C call)
        lua_pushcclosure(L, s_rep, 1);
        lua_setfield(L, -2, "rep");
        lua_pop(L, 1);
    }
    if (libs & PIN_LUA_LIB_MATH)      { luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1); lua_pop(L, 1); }
    if (libs & PIN_LUA_LIB_UTF8)      { luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1); lua_pop(L, 1); }
    if (libs & PIN_LUA_LIB_COROUTINE) { luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1); lua_pop(L, 1); }
    for (int i = 0; i < P->cfg.n_modules; i++) {
        const struct pin_lua_module *m = &P->cfg.modules[i];
        lua_pushcfunction(L, m->open);
        lua_call(L, 0, 1);
        lua_setglobal(L, m->name);
    }
    return 0;
}

// ---------------------------------------------------------------- lifetime
pin_lua *pin_lua_open(const struct pin_lua_config *cfg)
{
    if (!cfg || !cfg->now_ms) return 0;
    pin_lua *P = calloc(1, sizeof *P);
    if (!P) return 0;
    P->cfg = *cfg;
    struct pin_lua_limits *m = &P->cfg.limits;
    if (!m->mem_bytes)      m->mem_bytes = 16u << 20;
    if (!m->slice_instr)    m->slice_instr = 20000;
    if (!m->task_ms)        m->task_ms = 2000;
    if (!m->task_instr)     m->task_instr = 200000000ull;
    if (!m->pattern_steps)  m->pattern_steps = 2000000;
    if (!m->max_coroutines) m->max_coroutines = 64;
    if (!m->max_source)     m->max_source = 1u << 20;
    if (!m->rep_bytes)      m->rep_bytes = 256u << 10;
    P->L = lua_newstate(l_alloc, P);
    if (!P->L) { free(P); return 0; }
    *(pin_lua **)lua_getextraspace(P->L) = P;
    lua_pushcfunction(P->L, open_all);
    if (lua_pcall(P->L, 0, 0, 0) != LUA_OK) {
        P->closing = 1;
        lua_close(P->L);
        free(P);
        return 0;
    }
    // Threads inherit the hook from the thread that creates them.
    lua_sethook(P->L, hook, LUA_MASKCOUNT, (int)HOOK_EVERY);
    return P;
}

size_t pin_lua_close(pin_lua *P)
{
    if (!P) return 0;
    P->closing = 1;
    P->stray = 0;
    P->cur = 0;
    lua_close(P->L);
    size_t left = P->used;
    free(P);
    return left;
}

// -------------------------------------------------------------------- tasks
// Everything that can raise (allocation, a metamethod on _G) runs protected.
// Arguments: light userdata = global name or NULL, then (NULL only) the
// function. Returns: thread, registry reference, the function to call.
static int p_task_setup(lua_State *L)
{
    const char *fn = lua_touserdata(L, 1);
    lua_newthread(L);
    lua_pushvalue(L, -1);
    lua_pushinteger(L, luaL_ref(L, LUA_REGISTRYINDEX));
    if (fn) {
        lua_pushglobaltable(L);
        lua_pushstring(L, fn);
        lua_rawget(L, -2);
        lua_remove(L, -2);
    } else {
        lua_pushvalue(L, 2);
    }
    return 3;
}

// fn = a global's name, or 0 with the function to call on top of P->L.
static pin_lua_task *task_new(pin_lua *P, const char *fn)
{
    lua_State *L = P->L;
    int base = lua_gettop(L) - (fn ? 0 : 1);
    pin_lua_task *t = calloc(1, sizeof *t);
    if (!t || !lua_checkstack(L, 8)) { free(t); lua_settop(L, base); set_err(P, "out of memory"); return 0; }
    t->P = P;
    lua_pushcfunction(L, p_task_setup);
    lua_pushlightuserdata(L, (void *)fn);
    if (!fn) {
        lua_rotate(L, -3, 2);                     // chunk, setup, name -> setup, name, chunk
    }
    P->internal_thread = 1;
    int st = lua_pcall(L, fn ? 1 : 2, 3, 0);
    P->internal_thread = 0;
    if (st != LUA_OK) { lua_settop(L, base); free(t); set_err(P, "out of memory"); return 0; }
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        luaL_unref(L, LUA_REGISTRYINDEX, (int)lua_tointeger(L, -2));
        lua_settop(L, base);
        free(t);
        snprintf(P->err, sizeof P->err, "the script has no function '%s'", fn ? fn : "?");
        return 0;
    }
    t->co = lua_tothread(L, -3);
    t->ref = (int)lua_tointeger(L, -2);
    lua_xmove(L, t->co, 1);                       // the function
    lua_settop(L, base);
    return t;
}

pin_lua_task *pin_lua_task_new(pin_lua *P, const char *fn)
{
    return fn ? task_new(P, fn) : 0;
}

lua_State *pin_lua_task_state(pin_lua_task *t) { return t->co; }

void pin_lua_task_set_io(pin_lua_task *t, int (*push_args)(lua_State *L, void *ud),
                         int (*take_results)(lua_State *L, int nresults, void *ud), void *ud)
{
    t->push_args = push_args;
    t->take_results = take_results;
    t->io_ud = ud;
}

// The body of every task: arguments are pushed and results are read inside
// the coroutine, where errors (memory, a metamethod) are caught and counted.
static int task_entry_k(lua_State *L, int status, lua_KContext ctx)
{
    (void)status;
    pin_lua_task *t = (pin_lua_task *)ctx;
    int n = lua_gettop(L);
    if (t->take_results) t->take_results(L, n, t->io_ud);
    return n;
}

static int task_entry(lua_State *L)
{
    pin_lua_task *t = lua_touserdata(L, 2);
    lua_settop(L, 1);                             // the function
    int n = t->push_args ? t->push_args(L, t->io_ud) : 0;
    lua_callk(L, n, LUA_MULTRET, (lua_KContext)t, task_entry_k);
    return task_entry_k(L, LUA_OK, (lua_KContext)t);
}
void pin_lua_task_set_ud(pin_lua_task *t, void *ud) { t->ud = ud; }

void *pin_lua_task_ud(lua_State *L)
{
    pin_lua *P = pin_lua_from(L);
    return P->cur ? P->cur->ud : 0;
}

int pin_lua_task_resume(pin_lua_task *t, int nargs)
{
    pin_lua *P = t->P;
    if (t->done || P->cur) return PIN_LUA_E_ARG;
    int nres = 0;
    P->cur = t;
    P->stray = 0;
    t->slice = 0;
    t->waiting = 0;
    t->t_enter = now_ms(P);
    if (!t->started) {                            // [fn] -> [task_entry, fn, t]; none of this allocates
        t->started = 1;
        lua_settop(t->co, 1);
        lua_pushcfunction(t->co, task_entry);
        lua_insert(t->co, 1);
        lua_pushlightuserdata(t->co, t);
        nargs = 2;
    }
    int st = lua_resume(t->co, 0, nargs, &nres);
    uint32_t ran = (uint32_t)(now_ms(P) - t->t_enter);
    // A slice is shorter than the clock's 1 ms step, so many slices can each
    // measure 0. Count such a slice as 1/8 ms: a floor, so the time limit
    // holds however the caller spaces its resumes.
    if (!ran && ++t->sub_ms >= 8) { ran = 1; t->sub_ms = 0; }
    t->run_ms += ran;
    P->cur = 0;
    if (st == LUA_YIELD) {
        if (t->dead) {
            t->done = 1;
            set_err(P, "script stopped: time limit");
            return t->dead;
        }
        lua_pop(t->co, nres);
        return t->waiting ? PIN_LUA_WAIT : PIN_LUA_SLICE;
    }
    t->done = 1;
    if (st == LUA_OK) return PIN_LUA_DONE;
    set_err(P, lua_type(t->co, -1) == LUA_TSTRING ? lua_tostring(t->co, -1) : "the script raised a value that is not a string");
    if (st == LUA_ERRMEM) return PIN_LUA_E_MEM;
    return t->dead ? t->dead : PIN_LUA_E_ERROR;
}

void pin_lua_task_free(pin_lua_task *t)
{
    if (!t) return;
    pin_lua *P = t->P;
    if (P->cur == t) P->cur = 0;
    P->stray = 0;
    lua_closethread(t->co, 0);                    // pending to-be-closed variables (budgeted)
    luaL_unref(P->L, LUA_REGISTRYINDEX, t->ref);
    free(t);
}

int pin_lua_wait(lua_State *L, lua_KFunction k, lua_KContext ctx)
{
    pin_lua *P = pin_lua_from(L);
    pin_lua_task *t = P->cur;
    if (!t || L != t->co || !lua_isyieldable(L))
        return luaL_error(L, "this call is not allowed here (inside a coroutine or a callback)");
    t->waiting = 1;
    return lua_yieldk(L, 0, ctx, k);
}

// Long host functions: count work against the running task as if it were VM
// instructions, and give the slice back when it is used up.
int pin_lua_work(lua_State *L, uint32_t units)
{
    pin_lua *P = pin_lua_from(L);
    pin_lua_task *t = P->cur;
    if (!t) return 0;
    t->instr += units;
    t->slice += units;
    if (!t->dead && (t->instr > P->cfg.limits.task_instr || over_time(P, t))) t->dead = PIN_LUA_E_TIME;
    if (t->dead) return luaL_error(L, "script stopped: time limit");
    return t->slice >= P->cfg.limits.slice_instr;
}

int pin_lua_pause(lua_State *L, lua_KFunction k, lua_KContext ctx)
{
    pin_lua *P = pin_lua_from(L);
    pin_lua_task *t = P->cur;
    if (!t || L != t->co || !lua_isyieldable(L)) return 0;      // cannot pause here: carry on
    return lua_yieldk(L, 0, ctx, k);
}

// --------------------------------------------------------------------- load
int pin_lua_load(pin_lua *P, const char *chunk_name, const char *src, size_t len)
{
    lua_State *L = P->L;
    if (!src || len > P->cfg.limits.max_source) { set_err(P, "source too large"); return PIN_LUA_E_ARG; }
    if (len && src[0] == LUA_SIGNATURE[0]) { set_err(P, "precompiled Lua code is not accepted"); return PIN_LUA_E_BINARY; }
    if (!lua_checkstack(L, 4)) return PIN_LUA_E_MEM;
    int st = luaL_loadbufferx(L, src, len, chunk_name ? chunk_name : "=script", "t");
    if (st != LUA_OK) {
        set_err(P, lua_tostring(L, -1));
        lua_pop(L, 1);
        return st == LUA_ERRMEM ? PIN_LUA_E_MEM : PIN_LUA_E_SYNTAX;
    }
    pin_lua_task *t = task_new(P, 0);
    if (!t) return PIN_LUA_E_MEM;
    int r;
    while ((r = pin_lua_task_resume(t, 0)) == PIN_LUA_SLICE) {}
    if (r == PIN_LUA_WAIT) { set_err(P, "a script may not wait while it loads"); r = PIN_LUA_E_ERROR; }
    pin_lua_task_free(t);
    return r;
}
