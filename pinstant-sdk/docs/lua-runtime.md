# The shared Lua runtime (libpinlua)

`runtime/libpinlua` is Lua 5.4.9 built as an SDK library, plus a small layer
(`pin_lua.h`) that runs scripts **under limits**: capped memory, bounded run
time in slices, no file, process or debug access, and only the functions the
program that hosts the script chooses to give it.

It is one interpreter build for every use. A program that hosts scripts is a
**consumer**; it passes a **capability set** (a list of modules) and its own
limits. The first consumer is the store-bridge host
([store-bridge.md](store-bridge.md)), which is also the most restricted one.
Nothing in the library is specific to bridges.

Status: Phase 0. The library builds for the console (aarch64) and for the PC
host tests. No program shipped on a console uses it yet.

## Using it

`pin.json`:

```json
"build": { "libs": ["pinlua"] }
```

```c
#include "pin_lua.h"

static uint32_t now_ms(void *ud) { (void)ud; return (uint32_t)(pin_time_us() / 1000); }

static int l_hello(lua_State *L) { lua_pushstring(L, "hello"); return 1; }
static int open_demo(lua_State *L) {            // leaves the module table on the stack
    lua_newtable(L);
    lua_pushcfunction(L, l_hello);
    lua_setfield(L, -2, "hello");
    return 1;
}
static const struct pin_lua_module mods[] = { { "demo", open_demo } };

struct pin_lua_config cfg = {
    .consumer = "demo", .libs = PIN_LUA_LIBS_DATA,
    .modules = mods, .n_modules = 1, .now_ms = now_ms,
};                                              // limits left at 0 = the defaults below
pin_lua *P = pin_lua_open(&cfg);
if (pin_lua_load(P, "=script", src, len) != 0) puts(pin_lua_error(P));

pin_lua_task *t = pin_lua_task_new(P, "update");    // calls the script's global update()
int rc;
do rc = pin_lua_task_resume(t, 0);                  // one slice per call
while (rc == PIN_LUA_SLICE);                        // in a real program: once per frame
pin_lua_task_free(t);
pin_lua_close(P);                                   // returns bytes still allocated: 0
```

The include paths for `pin_lua.h` and the Lua headers come with the library
(`pin build` adds them for `"libs": ["pinlua"]`).

### Tasks

A **task** is one call of a global script function, run as a coroutine.
`pin_lua_task_resume` returns:

| Result | Meaning |
|---|---|
| `PIN_LUA_DONE` | Finished. |
| `PIN_LUA_SLICE` | The slice budget is used up. Resume again (next frame). |
| `PIN_LUA_WAIT` | A host function parked the task (`pin_lua_wait`), e.g. for a network answer. Push the results on the task and resume with their count. |
| `PIN_LUA_E_ERROR` | Script error; `pin_lua_error()` has the text. |
| `PIN_LUA_E_MEM` | Over the memory limit. |
| `PIN_LUA_E_TIME` | Over the run-time, instruction or pattern-step limit. |
| `PIN_LUA_E_SYNTAX`, `PIN_LUA_E_BINARY` | From `pin_lua_load`: bad source; precompiled code (always refused). |

Arguments and results cross the boundary inside the task, through the
`push_args` / `take_results` callbacks (`pin_lua_task_set_io`), so that an
error there (out of memory, a metamethod that loops) is caught and counted
against the script, not the host.

**Long host functions.** A host function that does long work (parsing a
large answer, listing a big folder) should be sliceable like script code.
`pin_lua_work(L, units)` counts work against the running task and returns 1
when the slice is used up; `pin_lua_pause(L, k, ctx)` then gives the slice
back, and `k` continues the function on the next resume. Keep the function's
state on the Lua stack or in a userdata, not in C locals. The bridge host's
`json.decode`, `files.list` and `files.read` work this way.

### Limits

`struct pin_lua_limits`; a field left at 0 takes the default.

| Field | Default | What it bounds |
|---|---|---|
| `mem_bytes` | 16 MiB | Everything the state allocates. Past it, allocation fails and the task ends with `PIN_LUA_E_MEM`. |
| `slice_instr` | 20,000 | VM instructions per `pin_lua_task_resume`. |
| `task_ms` | 2,000 | Run time of one task, time parked in `pin_lua_wait` excluded. |
| `task_instr` | 200 million | VM instructions of one task. |
| `pattern_steps` | 2 million | Steps of the pattern matcher (`string.find`, `gsub`...) per task. |
| `max_coroutines` | 64 | Live coroutines. |
| `max_source` | 1 MiB | Source size for `pin_lua_load` and the script's `load`. |
| `rep_bytes` | 256 KiB | Largest result of one `string.rep`. |

### What a script sees

Always: `assert error ipairs next pairs pcall rawequal rawget rawlen rawset
select tonumber tostring type xpcall`, plus:

- `print` goes to the consumer's `log` callback.
- `load(text)` compiles text only. Precompiled code is refused.
- `setmetatable` refuses a table with `__gc` (see below).
- `collectgarbage("count")` only.

By choice of the consumer (`cfg.libs`): `table`, `string` (without
`string.dump`), `math`, `utf8`, `coroutine`.

Never: `io`, `os`, `debug`, `package`, `require`, `dofile`, `loadfile`,
`string.dump`, `warn`. Those libraries are not compiled into the SDK library
at all.

Everything else is a module from the consumer's capability set.

## How the limits are enforced

| Attack | What stops it |
|---|---|
| Endless loop, in Lua code | A count hook every 1,000 instructions checks the task's budgets. Over the slice: the task yields. Over the task limits: the task is ended. |
| Endless loop inside `pcall`, a `table.sort` comparator, a metamethod | The same hook. Where Lua cannot yield (a C boundary), the hook raises an error on every further check until the call stack has unwound. `pcall` cannot catch its way out: the next check raises again. |
| Slow patterns (`("a"):rep(40):find(("a*"):rep(40).."b")`) | A step counter in the pattern matcher. This is the one change to Lua's source (`patches/0001-lstrlib-pattern-step-hook.patch`, 6 lines). |
| Memory bomb, `string.rep` blow-up | The allocator refuses past `mem_bytes`. |
| Deep recursion | Lua's own C-stack and Lua-stack limits (`LUAI_MAXCCALLS` 200); a stack overflow is an ordinary script error. |
| Coroutine flood | `max_coroutines`, counted in Lua's thread create/free hooks. |
| Precompiled code | `load` and `pin_lua_load` accept text mode only, and reject a first byte of `0x1b`. |
| `__gc` finalizer that loops | Lua runs finalizers with hooks off, so nothing could stop one. Scripts therefore cannot install `__gc` at all: `setmetatable` refuses it. `__close` is allowed (it runs with hooks on and is bounded like any code). |
| Errors of any kind | Every entry into script code is a protected call. Nothing a script does unwinds into the host. |

Teardown is deterministic: `pin_lua_close` frees the whole state and returns
the number of bytes still allocated. The tests require 0.

### Limits of the limits

- The time checks run between VM instructions. One call into a C function
  (a consumer's module, `string.rep`, `table.concat`) is not interrupted;
  memory and input-size caps bound those. A consumer's own functions must
  bound their own work.
- A slice yields only on the task's own coroutine. Inside a script-made
  coroutine the task's time limits still apply, but the task runs on until it
  returns to its own coroutine or hits the limit. A consumer that needs
  strict frame budgets should leave `PIN_LUA_LIB_COROUTINE` out (the bridge
  host does).
- The clock is in milliseconds; a slice is shorter. A slice that measures
  0 ms is counted as 1/8 ms, so `task_ms` holds however resumes are spaced.
- The limits bound what a script can cost. They do not make a consumer's
  modules safe: a module that hands out a file handle has handed it out.

## Capability sets

A consumer passes `struct pin_lua_module { name, open }` entries; each
becomes one global table. Two consumers in one program get separate states
and see only their own modules (`tests/host/test_pinlua.c`, group 6).

The bridge host's set (`runtime/libpinbridge/bridge_api.c`): `json`, `http`,
`files`, `cache`, `util`, `time`, `log`. A future consumer brings its own:
see "Microapps" in the store-bridge design notes for what a Lua microapp
would need.

## Size and memory

Measured on this SDK (clang, `-O2`, aarch64):

| | Bytes |
|---|---|
| `lib/aarch64/libpinlua.a`, code + read-only data | 196,928 |
| ... initialised data | 2,968 |
| ... zero-initialised data | 0 |
| Empty state (data libraries + one module), x86-64 host build | 12,558 |

A program links only what it uses, so the cost in a program is at most the
figure above. The empty-state figure is from the host build; pointer and
value sizes are the same on aarch64, so it should match within a few
percent, but it has not been measured on a console.

## Tests

```
python tests/host/run_pinlua_tests.py          # limits, sandbox, containment, capability sets
python tests/host/run_pinlua_tests.py --size   # also prints the aarch64 library size
python tests/fuzz/run_fuzz.py --target lua     # the loader and VM under limits, coverage-guided
```

## Where the Lua source comes from

`runtime/libpinlua/lua/` is the `src/` directory of
<https://www.lua.org/ftp/lua-5.4.9.tar.gz> (SHA-256
`2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6`, as
published on lua.org), without the two command-line programs. One file is
patched (above). `runtime/libpinlua/NOTICE.md` and `PROVENANCE.json` record
the details and the hash of every file; the licence (MIT) is
`runtime/libpinlua/lua/LICENSE`.

Configuration uses Lua's own hooks through the force-included
`pinlua_conf.h`; `luaconf.h` is not edited.
