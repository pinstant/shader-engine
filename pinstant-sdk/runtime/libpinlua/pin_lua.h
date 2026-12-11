// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pin_lua.h - the SDK's shared Lua runtime (docs/lua-runtime.md).
//
// One interpreter build (vendored PUC-Rio Lua 5.4, runtime/libpinlua/lua),
// used by every scripted feature. A *consumer* (the store-bridge host today;
// scripted microapps later) opens a state with:
//   - limits: memory, instructions per slice, run time, coroutines;
//   - a capability set: which standard libraries the script gets and which
//     host modules (C tables the consumer registers under a global name).
// A script can reach nothing else: there is no io, os, debug, package,
// require, dofile, loadfile or string.dump, and load() takes source text only.
//
// Calls into a script run as *tasks* (coroutines). A task runs in slices:
// pin_lua_task_resume() returns after at most limits.slice_instr VM
// instructions, so the caller's frame loop is never blocked. A host function
// may park its task (pin_lua_wait) until the consumer has a result.
//
// Nothing here knows about bridges.
#ifndef PIN_LUA_H
#define PIN_LUA_H

#include <stddef.h>
#include <stdint.h>
#include "lua.h"
#include "lauxlib.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pin_lua pin_lua;
typedef struct pin_lua_task pin_lua_task;

// Standard libraries a consumer may grant. BASE is the filtered base library
// (see the top of this file) and is always present.
#define PIN_LUA_LIB_TABLE      (1u << 0)
#define PIN_LUA_LIB_STRING     (1u << 1)   // without string.dump
#define PIN_LUA_LIB_MATH       (1u << 2)
#define PIN_LUA_LIB_UTF8       (1u << 3)
#define PIN_LUA_LIB_COROUTINE  (1u << 4)   // slices are not honoured inside script coroutines
#define PIN_LUA_LIBS_DATA      (PIN_LUA_LIB_TABLE | PIN_LUA_LIB_STRING | PIN_LUA_LIB_MATH | PIN_LUA_LIB_UTF8)

struct pin_lua_limits {          // 0 = the default in brackets
    size_t   mem_bytes;          // everything the state allocates [16 MiB]
    uint32_t slice_instr;        // VM instructions per resume [20000]
    uint32_t task_ms;            // run time per task, waits excluded [2000]
    uint64_t task_instr;         // VM instructions per task [200 million]
    uint32_t pattern_steps;      // pattern-matcher steps per task [2 million]
    uint32_t max_coroutines;     // live script coroutines [64]
    size_t   max_source;         // bytes of source text per chunk [1 MiB]
    size_t   rep_bytes;          // largest string.rep result [256 KiB]
};

// A host module: `open` runs once (protected) and leaves one value on the
// stack, which becomes the global `name`.
struct pin_lua_module {
    const char   *name;
    lua_CFunction open;
};

struct pin_lua_config {
    const char *consumer;                    // for log lines, e.g. "bridge"
    struct pin_lua_limits limits;
    unsigned    libs;                        // PIN_LUA_LIB_*
    const struct pin_lua_module *modules;    // the capability set
    int         n_modules;
    uint32_t  (*now_ms)(void *ud);           // monotonic milliseconds (required)
    void      (*log)(void *ud, const char *line);   // print() and runtime notes (optional)
    void       *ud;                          // the consumer's context
};

pin_lua   *pin_lua_open(const struct pin_lua_config *cfg);   // 0 = out of memory / bad config
// Close the state. Finalizers get a small budget and are then cut off.
// Returns the bytes still allocated afterwards (0 = clean teardown).
size_t     pin_lua_close(pin_lua *P);
lua_State *pin_lua_state(pin_lua *P);
pin_lua   *pin_lua_from(lua_State *L);       // from any thread of the state
void      *pin_lua_ud(lua_State *L);         // the consumer's context
size_t     pin_lua_mem_used(const pin_lua *P);
size_t     pin_lua_mem_peak(const pin_lua *P);
const char *pin_lua_error(const pin_lua *P); // the last error text

// Compile source text (never bytecode) and run its top level to completion
// under the task limits. 0 = ok, else PIN_LUA_E_*.
int pin_lua_load(pin_lua *P, const char *chunk_name, const char *src, size_t len);

enum {
    PIN_LUA_DONE     = 0,     // finished: the results are on pin_lua_task_state()
    PIN_LUA_SLICE    = 1,     // slice used up: resume again with nargs = 0
    PIN_LUA_WAIT     = 2,     // parked by a host function: resume with its results
    PIN_LUA_E_ERROR  = -1,    // script error (pin_lua_error)
    PIN_LUA_E_MEM    = -2,    // over limits.mem_bytes
    PIN_LUA_E_TIME   = -3,    // over task_ms / task_instr / pattern_steps
    PIN_LUA_E_SYNTAX = -4,
    PIN_LUA_E_BINARY = -5,    // precompiled code refused
    PIN_LUA_E_ARG    = -6,
};

// A task calls the global function `fn`. Arguments and results cross the
// boundary inside the task, where an error (out of memory, a metamethod that
// loops) is caught and counted against the task:
//   push_args(L, ud)      push the arguments, return how many;
//   take_results(L, n, ud) read the n results at stack index 1..n.
// Outside those callbacks, touch a task's stack only with calls that cannot
// allocate or run script code (lua_pushinteger, lua_tointeger, lua_type...).
pin_lua_task *pin_lua_task_new(pin_lua *P, const char *fn);   // 0 = no such function / no memory
void          pin_lua_task_set_io(pin_lua_task *t, int (*push_args)(lua_State *L, void *ud),
                                  int (*take_results)(lua_State *L, int nresults, void *ud), void *ud);
lua_State    *pin_lua_task_state(pin_lua_task *t);
// First call: nargs is ignored (push_args supplies them). After PIN_LUA_WAIT:
// the number of values pushed for the parked host function. After
// PIN_LUA_SLICE: 0.
int           pin_lua_task_resume(pin_lua_task *t, int nargs);
void          pin_lua_task_free(pin_lua_task *t);
void         *pin_lua_task_ud(lua_State *L);     // set/get a pointer on the running task
void          pin_lua_task_set_ud(pin_lua_task *t, void *ud);

// For host functions: `return pin_lua_wait(L, k, ctx);` parks the calling
// task. The consumer later pushes results on the task state and resumes with
// their count; `k` then runs and returns them to the script. Raises a script
// error when called outside a task or inside a script coroutine.
int pin_lua_wait(lua_State *L, lua_KFunction k, lua_KContext ctx);

// For host functions that do long work (parsing, file reads): make them
// sliceable like script code.
//   pin_lua_work(L, units)  counts `units` (one is about one VM instruction)
//       against the running task; raises the time-limit error when the task
//       is over its limits; returns 1 when the slice is used up.
//   pin_lua_pause(L, k, ctx)  gives the slice back: the task returns
//       PIN_LUA_SLICE and `k` continues the function on the next resume.
//       Returns 0 (without pausing) where a pause is impossible, e.g. inside
//       a script coroutine: carry on then.
// Keep the function's state on the Lua stack or in a userdata, not in C
// locals: they are gone when `k` runs.
int pin_lua_work(lua_State *L, uint32_t units);
int pin_lua_pause(lua_State *L, lua_KFunction k, lua_KContext ctx);

#ifdef __cplusplus
}
#endif
#endif
