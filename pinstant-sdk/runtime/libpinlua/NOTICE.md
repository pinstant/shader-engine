# libpinlua: third-party notice

`runtime/libpinlua/lua/` is **Lua 5.4.9**, Copyright (C) 1994-2026 Lua.org,
PUC-Rio, under the MIT licence ([lua/LICENSE](lua/LICENSE)).

| | |
|---|---|
| Source | <https://www.lua.org/ftp/lua-5.4.9.tar.gz> |
| SHA-256 of the tarball | `2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6` (as published on <https://www.lua.org/ftp/>, checked 2026-12-09) |
| Vendored | `src/*.c`, `src/*.h`, `src/lua.hpp`, `README`. Not vendored: `lua.c`, `luac.c`, the Makefiles, `doc/`. |
| Not compiled | `liolib.c`, `loslib.c`, `ldblib.c`, `loadlib.c`, `linit.c` (no io, os, debug or package library) |
| Changes | One: [patches/0001-lstrlib-pattern-step-hook.patch](patches/0001-lstrlib-pattern-step-hook.patch) adds a step hook to the pattern matcher in `lstrlib.c`. Every other file is byte-identical to the tarball. |
| Configuration | No edit to `luaconf.h`. `pinlua_conf.h` is force-included and uses Lua's own configuration points. |

[PROVENANCE.json](PROVENANCE.json) lists the SHA-256 of every vendored file.
`pin_lua.c`, `pin_lua.h` and `pinlua_conf.h` are the SDK's own MIT code.

To update Lua: unpack the new tarball's `src/` over `lua/`, apply the patch,
remove `lua.c` and `luac.c`, regenerate `PROVENANCE.json`, and run
`python tests/host/run_pinlua_tests.py`.
