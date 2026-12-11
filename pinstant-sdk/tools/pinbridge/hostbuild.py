#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Pinstant SDK authors
"""Build the PC programs of the store bridge (docs/store-bridge.md).

The bridge host is C (runtime/libpinbridge on runtime/libpinlua); on a PC it
is linked with the host test ABI (tests/host/host_abi.c), libpinsys' HTTP
client and libpinhttp + mbedTLS. Objects are cached in build/host/pinbridge.
Windows + host clang only, like the SDK's other host tests.
"""
import glob, os, subprocess, sys

SDK = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
H = os.path.join(SDK, 'tests', 'host')
OUT = os.path.join(SDK, 'build', 'host', 'pinbridge')
LUA = os.path.join(SDK, 'runtime', 'libpinlua')
LUA_SKIP = {'liolib.c', 'loslib.c', 'ldblib.c', 'loadlib.c', 'linit.c'}

FLAGS = ['-O2', '-g', '-w', '-D_CRT_SECURE_NO_WARNINGS', '-I', os.path.join(H, 'compat'),
         '-I', os.path.join(SDK, 'include'), '-I', os.path.join(SDK, 'runtime', 'libpinsys'),
         '-I', os.path.join(SDK, 'runtime', 'libpinhttp'), '-I', os.path.join(SDK, 'runtime', 'libpinbridge'),
         '-I', LUA, '-I', os.path.join(LUA, 'lua'),
         '-I', os.path.join(SDK, 'runtime', 'mbedtls', 'include'), '-I', os.path.join(SDK, 'runtime', 'mbedtls', 'pin'),
         '-DMBEDTLS_CONFIG_FILE="mbedtls_config_pin.h"', '-DPINHOST_USE_HTTPS=1',
         '-DZSTD_DISABLE_ASM', '-DZSTD_MULTITHREAD=0']
LUA_FLAGS = ['-include', os.path.join(LUA, 'pinlua_conf.h')]


def sources():
    g = lambda *p: sorted(glob.glob(os.path.join(SDK, *p)))
    lua = [f for f in g('runtime', 'libpinlua', 'lua', '*.c') if os.path.basename(f) not in LUA_SKIP]
    common = (g('runtime', 'libpinlua', '*.c') + g('runtime', 'libpinbridge', '*.c') + g('runtime', 'libpinsys', '*.c') +
              g('runtime', 'libpinhttp', '*.c') + g('runtime', 'mbedtls', 'library', '*.c') + [os.path.join(H, 'host_abi.c')])
    return lua, common


def build(main_src, exe_name, extra_flags=(), verbose=False, link_flags=None, tag=''):
    """Compile (cached by mtime) and link one program. Returns the exe path."""
    os.makedirs(OUT, exist_ok=True)
    lua, common = sources()
    hdr = max(os.path.getmtime(f) for f in glob.glob(os.path.join(SDK, 'runtime', '**', '*.h'), recursive=True) +
              glob.glob(os.path.join(SDK, 'include', '**', '*.h'), recursive=True) + [__file__])
    objs, procs = [], []
    for s in lua + common + [main_src]:
        name = os.path.basename(os.path.dirname(s)) + '_' + os.path.basename(s)
        o = os.path.join(OUT, name + tag + '.o')
        objs.append(o)
        if os.path.exists(o) and os.path.getmtime(o) >= max(os.path.getmtime(s), hdr):
            continue
        cmd = ['clang'] + FLAGS + list(extra_flags) + (LUA_FLAGS if s in lua else []) + ['-c', s, '-o', o]
        if verbose:
            print(' '.join(cmd))
        procs.append((s, subprocess.Popen(cmd)))
        if len(procs) >= (os.cpu_count() or 4):
            for src, p in procs:
                if p.wait():
                    sys.exit(f'compile failed: {src}')
            procs = []
    for src, p in procs:
        if p.wait():
            sys.exit(f'compile failed: {src}')
    exe = os.path.join(OUT, exe_name + ('.exe' if os.name == 'nt' else ''))
    if not os.path.exists(exe) or any(os.path.getmtime(o) > os.path.getmtime(exe) for o in objs):
        r = subprocess.run(['clang', '-g'] + list(extra_flags if link_flags is None else link_flags) + objs + ['-lws2_32', '-ladvapi32', '-o', exe])
        if r.returncode:
            sys.exit('link failed')
    return exe


def host_exe(verbose=False):
    return build(os.path.join(SDK, 'tools', 'pinbridge', 'host_main.c'), 'pinbridge-host', verbose=verbose)


if __name__ == '__main__':
    print(host_exe(verbose='-v' in sys.argv))
