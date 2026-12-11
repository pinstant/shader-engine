#!/usr/bin/env python3
"""pin - the Pinstant SDK command-line tool.

  pin doctor                     check the toolchain
  pin new <id> [dir] [--template 2d|3d] [--graphics opengl|vulkan] [--title T]
                                 create a game project (pin.json, src/, media/).
                                 --template 2d (default): CPU framebuffer.
                                 --template 3d: GPU; --graphics picks the API:
                                 opengl (default; pgl, the SDK's OpenGL 1.1 subset)
                                 or vulkan (docs/vulkan.md; C and C++ only)
  pin build [dir]                compile + link game.elf, check it, stage build/pkg/
  pin check <game.elf>           validate an ELF (AArch64 static PIE, relocations, note)
  pin package [dir] [--art V]    build + make dist/<id>-<version>.tar.zst (V: art variant)
  pin run [dir] --card E:        package + copy into <card>/pinstant/inbox/
  pin run [dir] --to <folder>    package + copy into any folder
  pin shaders                    regenerate runtime/v3d/pgl_shaders.h (tools/shaders)
  pin publish [dir] [args...]    package + upload with tools/pinpub (marketplace)
  pin art [dir]                  placeholder art: icon, hero, logo, card, cover (missing only; --force)
  pin vendor [dir]               copy this SDK into <dir>/pinstant-sdk (pin the SDK version)
  pin sdk                        (re)build the SDK runtime libraries only

Works on Windows, Linux and macOS with Python 3.8+ and LLVM (clang, ld.lld,
llvm-ar). Set PIN_LLVM=<dir with clang> if LLVM is not on PATH.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

SDK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(SDK, 'tools', 'pinpkg'))
import pinpkg  # noqa: E402
sys.path.insert(0, os.path.join(SDK, 'tools', 'pinlib'))
import pinlib  # noqa: E402  (library dependencies: docs/libraries.md)

TARGET = ['--target=aarch64-none-elf', '-mcpu=cortex-a72']
VERBOSE = False
ART_VARIANT = 'original'      # pin build/package/run/publish --art NAME (pin.json build.media_variants)


def die(msg, code=1):
    print(f'pin: error: {msg}', file=sys.stderr)
    sys.exit(code)


def sdk_version():
    """The SDK version from VERSION (the one source of truth, docs/versioning.md):
    MAJOR.MINOR.PATCH, with -rcN while ABI v1 is a draft (N = the ABI rc)."""
    with open(os.path.join(SDK, 'VERSION')) as f:
        return f.read().strip()


VERSION_RE = re.compile(r'^(\d+)\.(\d+)\.(\d+)(?:-rc(\d+))?$')


def version_key(s):
    """'1.0.0-rc10' -> (1, 0, 0, 10); a release sorts after its rcs. None if malformed."""
    m = VERSION_RE.match(str(s or '').strip())
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)) if m.group(4) else 1 << 30)


def sdk_core():
    """MAJOR.MINOR.PATCH without the -rc (library SDK ranges and compat records use it)."""
    return re.match(r'\d+\.\d+\.\d+', sdk_version()).group(0)


_BUILD_META = None


def sdk_build_meta():
    """'+<commits>.<hash>' of the SDK checkout (git), else what `pin vendor` wrote to
    BUILD_INFO, else '' (a copy without either: the version alone)."""
    global _BUILD_META
    if _BUILD_META is None:
        _BUILD_META = ''
        try:
            top = subprocess.run(['git', '-C', SDK, 'rev-parse', '--show-toplevel'],
                                 capture_output=True, text=True, timeout=20)
            # A vendored SDK sits inside a game's repository. That game's
            # history is not the SDK revision; use its retained BUILD_INFO.
            if (top.returncode == 0 and
                    os.path.normcase(os.path.realpath(top.stdout.strip())) == os.path.normcase(os.path.realpath(SDK))):
                n = subprocess.run(['git', '-C', SDK, 'rev-list', '--count', 'HEAD'], capture_output=True, text=True, timeout=20)
                h = subprocess.run(['git', '-C', SDK, 'rev-parse', '--short=7', 'HEAD'], capture_output=True, text=True, timeout=20)
                if n.returncode == 0 and h.returncode == 0 and n.stdout.strip().isdigit() and h.stdout.strip():
                    _BUILD_META = f'+{n.stdout.strip()}.{h.stdout.strip()}'
        except (OSError, subprocess.SubprocessError):
            pass
        if not _BUILD_META:
            try:
                with open(os.path.join(SDK, 'BUILD_INFO')) as f:
                    meta = f.read().strip()
                if re.match(r'^\+[0-9A-Za-z.]+$', meta):
                    _BUILD_META = meta
            except OSError:
                pass
    return _BUILD_META


def sdk_built():
    """The exact SDK a package was built with, e.g. '1.0.0-rc10+157.abcdef0'."""
    return sdk_version() + sdk_build_meta()


def project_sdk_min(proj):
    """pin.json "sdk_min" (older projects: "sdk"): the oldest SDK the project builds with."""
    return str(proj.get('sdk_min') or proj.get('sdk') or '').strip()


def abi_minor():
    with open(os.path.join(SDK, 'include', 'pinstant', 'pin_abi.h')) as f:
        m = re.search(r'#define\s+PIN_ABI_MINOR\s+(\d+)', f.read())
    return int(m.group(1))


def abi_major():
    with open(os.path.join(SDK, 'include', 'pinstant', 'pin_abi.h')) as f:
        m = re.search(r'#define\s+PIN_ABI_MAJOR\s+(\d+)', f.read())
    return int(m.group(1))


# ------------------------------------------------------------------ toolchain
def find_tool(name):
    exts = ['.exe', ''] if os.name == 'nt' else ['']
    dirs = []
    if os.environ.get('PIN_LLVM'):
        dirs.append(os.environ['PIN_LLVM'])
    dirs += os.environ.get('PATH', '').split(os.pathsep)
    if os.name == 'nt':
        dirs.append(r'C:\Program Files\LLVM\bin')
    else:
        dirs += ['/opt/homebrew/opt/llvm/bin', '/usr/local/opt/llvm/bin', '/usr/lib/llvm-18/bin',
                 '/usr/lib/llvm-17/bin', '/usr/lib/llvm-16/bin', '/usr/lib/llvm-15/bin']
    for d in dirs:
        for e in exts:
            p = os.path.join(d, name + e)
            if d and os.path.isfile(p):
                return p
    # versioned names (Debian: clang-15, ld.lld-15)
    for v in range(20, 13, -1):
        p = shutil.which(f'{name}-{v}')
        if p:
            return p
    return None


class Toolchain:
    def __init__(self):
        self.cc = find_tool('clang')
        self.ld = find_tool('ld.lld')
        self.ar = find_tool('llvm-ar')
        missing = [n for n, p in (('clang', self.cc), ('ld.lld', self.ld), ('llvm-ar', self.ar)) if not p]
        if missing:
            die('LLVM tools not found: ' + ', '.join(missing) +
                '. Install LLVM (https://github.com/llvm/llvm-project/releases; Windows: winget install LLVM.LLVM; '
                'Debian/Ubuntu: apt install clang lld llvm; macOS: brew install llvm lld) or set PIN_LLVM.')
        out = subprocess.run([self.cc, '-print-resource-dir'], capture_output=True, text=True).stdout.strip()
        self.res_inc = os.path.join(out, 'include')

    def version(self):
        return subprocess.run([self.cc, '--version'], capture_output=True, text=True).stdout.splitlines()[0]


def needs_response_file(cmd, windows=None):
    """Leave headroom below CreateProcess's32767 UTF-16 code-unit limit."""
    if windows is None:
        windows = os.name == 'nt'
    return windows and len(subprocess.list2cmdline(cmd).encode('utf-16-le')) // 2 > 24000


def response_text(args):
    # LLVM's explicitly selected POSIX tokenizer: double quotes protect empty
    # args/whitespace, and only backslash/double quote need escaping inside.
    if any('\0' in arg for arg in args):
        raise ValueError('NUL in tool argument')
    return '\n'.join('"' + arg.replace('\\', '\\\\').replace('"', '\\"') + '"' for arg in args) + '\n'


def run(cmd):
    if VERBOSE:
        print('  $ ' + ' '.join(cmd))
    if needs_response_file(cmd):
        with tempfile.TemporaryDirectory(prefix='pinstant-rsp-') as tmp:
            rsp = os.path.join(tmp, 'args.rsp')
            with open(rsp, 'w', encoding='utf-8', newline='\n') as f:
                f.write(response_text(cmd[1:]))
            r = subprocess.run([cmd[0], '--rsp-quoting=posix', '@' + rsp])
    else:
        r = subprocess.run(cmd)
    if r.returncode:
        die(f'command failed: {os.path.basename(cmd[0])} (exit {r.returncode})')


def newest(paths):
    t = 0
    for p in paths:
        try:
            t = max(t, os.path.getmtime(p))
        except OSError:
            pass
    return t


def sdk_headers():
    return (glob.glob(os.path.join(SDK, 'include', '**', '*.h'), recursive=True) +
            glob.glob(os.path.join(SDK, 'runtime', '**', '*.h'), recursive=True))


def base_cflags(tc):
    return TARGET + ['-fPIE', '-fvisibility=hidden', '-nostdinc', '-isystem', tc.res_inc,
                     '-isystem', os.path.join(SDK, 'runtime', 'libc', 'include'),
                     '-I', os.path.join(SDK, 'include'),
                     '-ffunction-sections', '-fdata-sections', '-fno-math-errno', '-g0']


CXX_EXTS = ('.cpp', '.cc', '.cxx', '.c++')


def cxx_flags(std='c++17'):
    """C++ is freestanding: no exceptions, no RTTI, the SDK's small <...> subset."""
    return [f'-std={std}', '-fno-exceptions', '-fno-rtti',
            '-isystem', os.path.join(SDK, 'include', 'c++')]


def relp(path, start=None):
    """os.path.relpath that falls back to the absolute path across drives (Windows)."""
    try:
        return os.path.relpath(path, start) if start else os.path.relpath(path)
    except ValueError:
        return path


def compile_one(tc, src, obj, flags, hdr_time, cxx_std='c++17'):
    fl = list(flags)
    if src.lower().endswith(CXX_EXTS):
        fl = cxx_flags(cxx_std) + fl
    command = [tc.cc] + fl + ['-c', src, '-o', obj]
    fingerprint = json.dumps(command, ensure_ascii=False)
    stamp = obj + '.cmd.json'
    try:
        with open(stamp, encoding='utf-8') as f:
            same = f.read() == fingerprint
    except OSError:
        same = False
    if same and os.path.exists(obj) and os.path.getmtime(obj) >= max(os.path.getmtime(src), hdr_time):
        return False
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    print(f'  cc  {relp(src)}')
    try:
        os.remove(stamp)
    except FileNotFoundError:
        pass
    run(command)
    with open(stamp, 'w', encoding='utf-8') as f:
        f.write(fingerprint)
    return True


# ------------------------------------------------------------------ SDK libs
MBEDTLS_FLAGS = ['-I', 'runtime/mbedtls/include', '-I', 'runtime/mbedtls/pin',
                 '-DMBEDTLS_CONFIG_FILE="mbedtls_config_pin.h"']
# The shared Lua runtime (docs/lua-runtime.md): vendored Lua 5.4 without io, os, debug, package
# and linit, plus the SDK's sandbox (pin_lua.c). pinlua_conf.h is force-included into Lua's files.
LUA_CORE = ('lapi lauxlib lbaselib lcode lcorolib lctype ldebug ldo ldump lfunc lgc llex lmathlib lmem lobject '
            'lopcodes lparser lstate lstring lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio').split()
LIBS = {
    'c':   (['runtime/libc/*.c', 'runtime/libc/*.S'], ['-O2', '-fno-builtin', '-Wall']),
    'm':   (['runtime/libm/*.c'], ['-O2', '-fno-builtin', '-Wall']),   # no libcall rewrites: (float)fmod(...) -> fmodf would recurse
    'pin': (['runtime/libpin/*.c', 'runtime/libpin/*.S', 'runtime/libpin/*.cc'], ['-O2', '-Wall']),
    'pinsys': (['runtime/libpinsys/*.c'], ['-O2', '-Wall', '-Wno-unused-function', '-I', 'runtime/libpinsys',
               '-DZSTD_NO_INTRINSICS', '-DZSTD_DISABLE_ASM', '-DXXH_NO_XXH3', '-DZSTD_MULTITHREAD=0', '-DDEBUGLEVEL=0']),
    'pgl': (['runtime/pgl/*.c'], ['-O2', '-Wall', '-Wno-unused-function', '-I', 'runtime/v3d', '-I', 'runtime/pgl']),
    'pinshell': (['runtime/libpinshell/*.c'], ['-O2', '-Wall', '-I', 'runtime/libpinshell', '-I', 'runtime/libpinsys', '-I', 'runtime/libpinbridge']),
    'pinui': (['runtime/libpinui/*.c'], ['-O2', '-Wall', '-I', 'runtime/libpinui']),
    'pinthread': (['runtime/libpinthread/*.c'], ['-O2', '-Wall', '-Wextra']),
    'pinv3d': (['runtime/libpinv3d/*.c'], ['-O2', '-Wall', '-Wextra']),
    # mbedTLS 3.6 (Apache-2.0 OR GPL-2.0-or-later), the SDK's TLS-client configuration; linked
    # by "pinhttp" (docs/https.md)
    'mbedtls': (['runtime/mbedtls/library/*.c'], ['-O2', '-w'] + MBEDTLS_FLAGS),
    'pinhttp': (['runtime/libpinhttp/*.c'], ['-O2', '-Wall', '-I', 'runtime/libpinhttp',
                '-I', 'runtime/libpinsys'] + MBEDTLS_FLAGS),
    'pinlua': ([f'runtime/libpinlua/lua/{f}.c' for f in LUA_CORE] + ['runtime/libpinlua/*.c'],
               ['-O2', '-Wall', '-I', 'runtime/libpinlua', '-I', 'runtime/libpinlua/lua',
                '-include', 'runtime/libpinlua/pinlua_conf.h']),
    'pinbridge': (['runtime/libpinbridge/*.c'], ['-O2', '-Wall', '-I', 'runtime/libpinbridge', '-I', 'runtime/libpinlua',
                  '-I', 'runtime/libpinlua/lua', '-I', 'runtime/libpinsys']),
}
# "build.libs" names -> the archives they link (in this order, before libpin/libc/libm)
LIB_LINK = {'pinvulkan': ['pinvulkan','pinthread'], 'pinthread': ['pinthread'], 'pinv3d': ['pinv3d'], 'pinui': ['pinui'], 'pinshell': ['pinshell', 'pinbridge', 'pinlua'], 'pinsys': ['pinsys'], 'pgl': ['pgl'],
            'pinhttp': ['pinhttp', 'pinsys', 'mbedtls'],
            'pinlua': ['pinlua'], 'pinbridge': ['pinbridge', 'pinlua', 'pinsys']}


def lib_dir():
    return os.path.join(SDK, 'lib', 'aarch64')


PINVULKAN_PREBUILT = os.path.join('prebuilt', 'pinvulkan')
# Previews: features the SDK ships before they are ready for the store (docs/versioning.md).
# PREVIEW_LIBS: build.libs name -> (feature, note). A project that links one gets the feature in its
# manifest's "preview" list, set by the tool, and "pin publish" / "pinpub publish" refuse it.
# A project can also list a feature by hand in pin.json "manifest". No SDK library is a preview now:
# Vulkan left preview in rc16, so a "vulkan" entry in an older pin.json is dropped when packaging.
PREVIEW_LIBS = {}
PREVIEW_GRADUATED = ('vulkan',)
VULKAN_NOTE = 'Vulkan needs an OS with the Vulkan GPU interface (docs/vulkan.md)'


def preview_features(proj):
    """Preview features a project uses: from its libraries, and those its pin.json declares."""
    declared = (proj.get('manifest') or {}).get('preview')
    found = [str(p) for p in declared] if isinstance(declared, list) else []
    found += [PREVIEW_LIBS[lib][0] for lib in (proj.get('build', {}).get('libs') or []) if lib in PREVIEW_LIBS]
    return [p for i, p in enumerate(found) if p not in PREVIEW_GRADUATED and p not in found[:i]]


def pinvulkan_provenance():
    """prebuilt/pinvulkan/provenance.json (None if this SDK does not carry the library)."""
    path = os.path.join(SDK, PINVULKAN_PREBUILT, 'provenance.json')
    if not os.path.isfile(path):
        return None
    with open(path, encoding='utf-8') as f:
        return json.load(f)


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def pinvulkan_state():
    """(state, detail) of lib/aarch64/libpinvulkan.a against the shipped library:
    'shipped' = it is the shipped library; 'local' = another build (e.g. made by the native Vulkan
    repository); 'missing' = not unpacked yet; 'absent' = this SDK carries no prebuilt library."""
    prov = pinvulkan_provenance()
    archive = os.path.join(lib_dir(), 'libpinvulkan.a')
    if not os.path.isfile(archive):
        return ('missing' if prov else 'absent'), None
    digest = file_sha256(archive)
    if prov and digest == prov['library']['sha256']:
        return 'shipped', prov['version']
    try:        # unpacked by an earlier SDK version (pin records what it unpacked): replace it
        with open(archive + '.shipped', encoding='utf-8') as f:
            if prov and f.read().strip() == digest:
                return 'missing', None
    except OSError:
        pass
    return 'local', digest


def ensure_pinvulkan():
    """Make lib/aarch64/libpinvulkan.a available: unpack the shipped library, checking it
    against prebuilt/pinvulkan/provenance.json. A library already there is kept as it is."""
    state, detail = pinvulkan_state()
    archive = os.path.join(lib_dir(), 'libpinvulkan.a')
    if state == 'shipped':
        return archive
    if state == 'local':
        print(f'pin: note: lib/aarch64/libpinvulkan.a is a local build (sha256 {detail[:16]}...), '
              'not the library shipped with this SDK; delete it to use the shipped one')
        return archive
    if state == 'absent':
        die('this SDK does not carry the Vulkan library (prebuilt/pinvulkan); see docs/vulkan.md')
    prov = pinvulkan_provenance()
    packed_path = os.path.join(SDK, PINVULKAN_PREBUILT, *prov['library']['file'].split('/'))
    with open(packed_path, 'rb') as f:
        packed = f.read()
    if packed[:4] != b'\x28\xb5\x2f\xfd' or hashlib.sha256(packed).hexdigest() != prov['library']['zst_sha256']:
        die(f'{relp(packed_path)} does not match prebuilt/pinvulkan/provenance.json '
            '(an incomplete checkout?); restore it from the SDK repository')
    try:
        import zstandard
        data = zstandard.ZstdDecompressor().decompress(packed, max_output_size=prov['library']['bytes'])
    except ImportError:         # like packaging: the zstd command-line tool also does
        z = shutil.which('zstd')
        if not z:
            die('unpacking the Vulkan library needs zstd: pip install zstandard, or install the zstd tool')
        data = subprocess.run([z, '-d', '-c', '-q', packed_path], stdout=subprocess.PIPE, check=True).stdout
    if len(data) != prov['library']['bytes'] or hashlib.sha256(data).hexdigest() != prov['library']['sha256']:
        die('the Vulkan library does not match its recorded sha256; restore prebuilt/pinvulkan')
    os.makedirs(lib_dir(), exist_ok=True)
    tmp = archive + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(data)
    os.replace(tmp, archive)
    with open(archive + '.shipped', 'w', encoding='utf-8', newline='\n') as f:
        f.write(prov['library']['sha256'] + '\n')
    print(f'  unpack lib/aarch64/libpinvulkan.a (Vulkan driver {prov["version"]}, Mesa {prov["mesa"]["commit"][:12]})')
    return archive


def uses_vulkan(proj):
    return 'pinvulkan' in (proj.get('build', {}).get('libs') or [])


def build_sdk_libs(tc, force=False):
    hdr = newest(sdk_headers() + [__file__])
    out = lib_dir()
    os.makedirs(out, exist_ok=True)
    for name, (pats, flags) in LIBS.items():
        srcs = sorted(sum((glob.glob(os.path.join(SDK, p)) for p in pats), []))
        archive = os.path.join(out, f'lib{name}.a')
        objdir = os.path.join(SDK, 'build', 'sdk', name)
        fl = base_cflags(tc) + [f if not f.startswith('runtime') else os.path.join(SDK, f) for f in flags]
        changed = force or not os.path.exists(archive)
        objs = []
        for s in srcs:
            o = os.path.join(objdir, os.path.basename(s) + '.o')
            if compile_one(tc, s, o, fl, hdr) or force:
                changed = True
            objs.append(o)
        if changed or newest(objs) > os.path.getmtime(archive):
            if os.path.exists(archive):
                os.remove(archive)
            print(f'  ar  lib/aarch64/lib{name}.a')
            run([tc.ar, 'rcs', archive] + objs)


# ------------------------------------------------------------------ ELF check
R_AARCH64_RELATIVE = 1027


def check_elf(path, quiet=False):
    """Validate a game ELF. Returns a dict with facts; raises SystemExit on errors."""
    with open(path, 'rb') as f:
        d = f.read()
    errs = []
    if d[:4] != b'\x7fELF':
        die(f'{path}: not an ELF file')
    if d[4] != 2 or d[5] != 1:
        die(f'{path}: not ELF64 little-endian')
    e_type, e_machine = struct.unpack_from('<HH', d, 16)
    e_entry, e_phoff, e_shoff = struct.unpack_from('<QQQ', d, 24)
    e_phentsize, e_phnum = struct.unpack_from('<HH', d, 54)
    if e_machine != 183:
        errs.append(f'e_machine is {e_machine}, need 183 (AArch64)')
    if e_type != 3:
        errs.append('not ET_DYN: must be linked as a static PIE (-pie, ldscripts/pinstant.ld)')
    loads, dyn, note, interp = [], None, None, False
    for i in range(e_phnum):
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            '<IIQQQQQQ', d, e_phoff + i * e_phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_filesz, p_memsz, p_flags, p_offset))
        elif p_type == 2:
            dyn = (p_offset, p_filesz)
        elif p_type == 3:
            interp = True
        elif p_type == 4:
            note = (p_offset, p_filesz)
    if interp:
        errs.append('has PT_INTERP (a dynamic linker): link with --no-dynamic-linker')
    if not loads:
        errs.append('no PT_LOAD segments')
    image = max((v + m for v, f_, m, fl, o in loads), default=0)

    def v2o(vaddr):
        for v, fs, ms, fl, o in loads:
            if v <= vaddr < v + fs:
                return o + vaddr - v
        return None

    rela = relasz = None
    relaent = 24
    relocs = 0
    bad = {}
    if dyn:
        off, size = dyn
        tags = {}
        for k in range(0, size, 16):
            tag, val = struct.unpack_from('<qQ', d, off + k)
            if tag == 0:
                break
            tags.setdefault(tag, []).append(val)
        if 1 in tags:
            errs.append('DT_NEEDED present: shared libraries are not supported')
        if tags.get(2, [0])[0]:
            errs.append('PLT relocations present (DT_PLTRELSZ): link statically')
        if 36 in tags:
            errs.append('DT_RELR present: link with --pack-dyn-relocs=none')
        if 17 in tags:
            errs.append('DT_REL present: AArch64 uses RELA only')
        rela = tags.get(7, [None])[0]
        relasz = tags.get(8, [0])[0]
        relaent = tags.get(9, [24])[0]
        if rela is not None and relasz:
            ro = v2o(rela)
            if ro is None:
                errs.append('DT_RELA points outside the file image')
            else:
                for k in range(0, relasz, relaent):
                    r_off, r_info, r_add = struct.unpack_from('<QQq', d, ro + k)
                    t = r_info & 0xffffffff
                    relocs += 1
                    if t != R_AARCH64_RELATIVE:
                        bad[t] = bad.get(t, 0) + 1
    for t, n in bad.items():
        errs.append(f'{n} relocation(s) of type {t} (only R_AARCH64_RELATIVE={R_AARCH64_RELATIVE} is allowed)')
    abi = None
    sdkv = ''
    if note:
        off, size = note
        k = 0
        while k + 12 <= size:
            namesz, descsz, ntype = struct.unpack_from('<III', d, off + k)
            name = d[off + k + 12: off + k + 12 + namesz].rstrip(b'\0').decode('latin-1')
            desc_off = off + k + 12 + ((namesz + 3) & ~3)
            if name == 'Pinstant' and ntype == 1 and descsz >= 32:
                abi, minsize, stack, flags = struct.unpack_from('<IIII', d, desc_off)
                sdkv = d[desc_off + 16: desc_off + 32].rstrip(b'\0').decode('latin-1')
            k = desc_off - off + ((descsz + 3) & ~3)
    if abi is None:
        errs.append('no "Pinstant" ELF note (.note.pinstant): link libpin (crt0 + pin_note.c)')
    if errs:
        for e in errs:
            print(f'pin check: {path}: {e}', file=sys.stderr)
        die('ELF check failed')
    facts = {'entry': e_entry, 'image_bytes': image, 'relocations': relocs, 'abi_major': abi,
             'sdk_version': sdkv, 'segments': len(loads)}
    if not quiet:
        print(f'pin check: OK  AArch64 static PIE, {len(loads)} PT_LOAD, image {image} bytes, entry 0x{e_entry:x}, '
              f'{relocs} R_AARCH64_RELATIVE relocs, ABI v{abi}, SDK {sdkv}')
    return facts


# ------------------------------------------------------------------ project
def load_project(dirpath):
    p = os.path.join(dirpath, 'pin.json')
    if not os.path.isfile(p):
        die(f'{dirpath}: no pin.json (create a project with "pin new <id>")')
    with open(p, encoding='utf-8') as f:
        try:
            proj = json.load(f)
        except json.JSONDecodeError as e:
            die(f'pin.json: {e}')
    if 'manifest' not in proj or 'build' not in proj:
        die('pin.json needs "manifest" and "build" objects (docs/packaging.md)')
    return proj


def project_sdk_check(proj):
    want = project_sdk_min(proj)
    have = sdk_version()
    if not want:
        return
    if version_key(want) is None:
        print(f'pin: warning: pin.json "sdk_min" "{want}" is not a version like 1.0.0 or 1.0.0-rc10', file=sys.stderr)
    elif version_key(have)[:4 if '-rc' in want else 3] < version_key(want)[:4 if '-rc' in want else 3]:
        # (a minimum without -rc, e.g. "1.0.0" from before the SDK had rc versions, is met by its rcs)
        print(f'pin: warning: project needs SDK {want} or newer, this is SDK {have} '
              f'(update the SDK, or run "pin vendor" in the project to pin the SDK it builds with)', file=sys.stderr)


# ------------------------------------------------------------------ Rust (docs/rust.md)
RUST_TARGET = 'aarch64-unknown-none'
# The target compiles unaligned loads byte by byte (+strict-align). Games may opt out with pin.json
# "rustflags": ["-C", "target-feature=-strict-align"] (faster; rustc warns it is unstable). docs/rust.md
RUSTFLAGS = ['-C', 'relocation-model=pie', '-C', 'target-cpu=cortex-a72']


def build_rust_crate(proj_dir, b):
    """pin.json build "lang": "rust": cargo-build the staticlib crate in build.cargo
    (default ".") and return [path to lib<name>.a] for the link group."""
    cargo = shutil.which('cargo')
    if not cargo:
        die('cargo not found: install Rust (https://rustup.rs), then: rustup target add ' + RUST_TARGET)
    crate = os.path.normpath(os.path.join(proj_dir, b.get('cargo', '.')))
    if not os.path.isfile(os.path.join(crate, 'Cargo.toml')):
        die(f'build.cargo: no Cargo.toml in {crate}')
    env = dict(os.environ)
    env['CARGO_TARGET_DIR'] = os.path.join(proj_dir, 'build', 'cargo')
    env['RUSTFLAGS'] = ' '.join(RUSTFLAGS + b.get('rustflags', []))
    env['CARGO_PROFILE_RELEASE_PANIC'] = 'abort'
    env.pop('CARGO_ENCODED_RUSTFLAGS', None)
    cmd = [cargo, 'build', '--release', '--target', RUST_TARGET,
           '--message-format=json-render-diagnostics'] + b.get('cargo_args', [])
    print(f'  cargo {os.path.basename(crate) if b.get("cargo", ".") == "." else b["cargo"]}')
    if VERBOSE:
        print('  $ ' + ' '.join(cmd))
    r = subprocess.run(cmd, cwd=crate, env=env, stdout=subprocess.PIPE, text=True, encoding='utf-8')
    if r.returncode:   # (rustc's messages went to stderr above)
        die(f'cargo build failed (exit {r.returncode}); "can\'t find crate for `core`" means: '
            f'rustup target add {RUST_TARGET}')
    libs = []
    for line in r.stdout.splitlines():
        try:
            msg = json.loads(line)
        except ValueError:
            continue
        if msg.get('reason') == 'compiler-artifact' and 'staticlib' in msg.get('target', {}).get('crate_types', []):
            libs = [f for f in msg.get('filenames', []) if f.endswith('.a')]
    if not libs:
        die('cargo built no staticlib: set crate-type = ["staticlib"] in [lib] of Cargo.toml (docs/rust.md)')
    return libs[-1:]


RUST_TEMPLATE_2D = r'''// {title} - a Pinstant game in Rust (2D template). Build: pin build; package: pin package.
#![no_std]

extern crate alloc;

use pinstant::fb::Framebuffer;
use pinstant::input::{self, Key};
use pinstant::rgb;

fn game() -> i32 {
    let mut fb = Framebuffer::new(640, 360).expect("no framebuffer");
    let (mut x, mut y) = (300, 170);
    while !input::quit_requested() {
        input::update();
        if input::pressed(Key::ESCAPE) { break; }
        if input::down(Key::LEFT) { x -= 3; }
        if input::down(Key::RIGHT) { x += 3; }
        if input::down(Key::UP) { y -= 3; }
        if input::down(Key::DOWN) { y += 3; }
        fb.clear(rgb(16, 24, 48));
        fb.text(16, 16, 2, rgb(255, 255, 255), "{title}");
        fb.rect(x, y, 32, 32, rgb(255, 200, 40));
        fb.present();
    }
    0
}

pinstant::main!(game);
'''

RUST_TEMPLATE_3D_OPENGL = r'''// {title} - a Pinstant game in Rust (3D template, OpenGL (pgl)). Build: pin build; package: pin package.
// pgl is the SDK's OpenGL 1.1 subset on the GPU (pin new --template 3d --graphics opengl).
#![no_std]

extern crate alloc;

use pinstant::input::{self, Key};
use pinstant_gl::{self as pgl, gl::*};

fn game() -> i32 {
    pgl::init(1280, 720);
    let mut a = 0.0f32;
    while !input::quit_requested() {
        input::update();
        if input::pressed(Key::ESCAPE) { break; }
        a += 1.0;
        unsafe {
            glViewport(0, 0, 1280, 720);
            glClearColor(0.05, 0.05, 0.15, 1.0);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glMatrixMode(GL_PROJECTION); glLoadIdentity();
            glFrustum(-0.1 * 16.0 / 9.0, 0.1 * 16.0 / 9.0, -0.1, 0.1, 0.1, 100.0);
            glMatrixMode(GL_MODELVIEW); glLoadIdentity();
            glTranslatef(0.0, 0.0, -3.0);
            glRotatef(a, 0.0, 1.0, 0.0);
            glBegin(GL_TRIANGLES);
            glColor3f(1.0, 0.0, 0.0); glVertex3f(-1.0, -1.0, 0.0);
            glColor3f(0.0, 1.0, 0.0); glVertex3f(1.0, -1.0, 0.0);
            glColor3f(0.0, 0.0, 1.0); glVertex3f(0.0, 1.0, 0.0);
            glEnd();
        }
        pgl::swap();
    }
    pgl::shutdown();
    0
}

pinstant::main!(game);
'''


def write_rust_project(d, gid, title, gfx, kind='game'):
    """pin new --lang rust: Cargo.toml (staticlib, path deps on this SDK's rust/ crates) + src/lib.rs.
    gfx: the GRAPHICS entry for --template 3d, None for 2d."""
    name = re.sub(r'[^a-z0-9_-]', '-', gid.split('.')[-1].lower())
    if not name or name[0].isdigit():
        name = 'game-' + name
    rust_dir = os.path.join(SDK, 'rust')
    try:
        rel = relp(rust_dir, d)
    except ValueError:      # other drive (Windows)
        rel = rust_dir
    rel = rel.replace(os.sep, '/')
    deps = f'pinstant = {{ path = "{rel}/pinstant" }}\n'
    for crate in (gfx['rust_deps'] if gfx else []):
        deps += f'{crate} = {{ path = "{rel}/{crate}" }}\n'
    with open(os.path.join(d, 'Cargo.toml'), 'w', newline='\n') as f:
        f.write(f'[package]\nname = "{name}"\nversion = "0.1.0"\nedition = "2021"\npublish = false\n\n'
                f'[lib]\ncrate-type = ["staticlib"]\npath = "src/lib.rs"\n\n[dependencies]\n{deps}\n'
                '[profile.release]\npanic = "abort"\nopt-level = 3\nlto = true\ncodegen-units = 1\n\n'
                '[profile.dev]\npanic = "abort"\n')
    tpl = gfx['rust'] if gfx else RUST_TEMPLATE_2D
    if kind == 'engine':
        tpl = read_template('engine', 'lib.rs')
    with open(os.path.join(d, 'src', 'lib.rs'), 'w', newline='\n') as f:
        f.write(tpl.replace('{title}', title.replace('"', "'")))


def rust_doctor():
    """Print cargo/rustc/target status for "pin doctor" (Rust is optional)."""
    cargo, rustc = shutil.which('cargo'), shutil.which('rustc')
    ver = lambda t: subprocess.run([t, '--version'], capture_output=True, text=True).stdout.strip() if t else ''
    print(f'cargo       {ver(cargo) or "not found (optional: Rust games, https://rustup.rs)"}')
    print(f'rustc       {ver(rustc) or "not found"}')
    if rustc:
        rustup = shutil.which('rustup')
        tgt = ''
        if rustup:
            tgt = subprocess.run([rustup, 'target', 'list', '--installed'], capture_output=True, text=True).stdout
        else:
            sysroot = subprocess.run([rustc, '--print', 'sysroot'], capture_output=True, text=True).stdout.strip()
            if os.path.isdir(os.path.join(sysroot, 'lib', 'rustlib', RUST_TARGET)):
                tgt = RUST_TARGET
        ok = RUST_TARGET in tgt.split()
        print(f'rust target {RUST_TARGET} ' + ('installed' if ok else f'MISSING (rustup target add {RUST_TARGET})'))


def is_engine_game(proj):
    """Engine-run game (PLATFORM_PLAN.md 6d): manifest "requires": {"format"}, no ELF."""
    m = proj['manifest']
    # also a data-only screensaver run by an engine ("type": "app" + "requires"): docs/shader-savers.md
    return m.get('type', 'game') in ('game', 'app') and 'requires' in m


def cmd_build(a, quiet_check=False):
    proj_dir = os.path.abspath(a.dir)
    proj = load_project(proj_dir)
    project_sdk_check(proj)
    if is_engine_game(proj):
        print(f'pin: {proj["manifest"]["id"]} is an engine-run game '
              f'(format "{proj["manifest"]["requires"].get("format")}"): nothing to compile')
        stage(proj_dir, proj, None)
        return proj_dir, proj, None
    tc = Toolchain()
    build_sdk_libs(tc)
    b = proj['build']
    # library dependencies (pin.json "dependencies" -> pin.lock -> static archives); docs/libraries.md
    P = sys.modules[__name__]
    lock = pinlib.resolve_project(P, proj_dir, proj, locked=getattr(a, 'locked', False))
    dep_built = pinlib.build_libs(P, tc, proj_dir, proj, lock) if lock.get('packages') else []
    pinlib.effective_abi_min_minor(P, proj, lock)
    dep_lgpl = pinlib.license_report(proj, [bl.p for bl in dep_built], strict=False) if dep_built else []
    dep_inc = []
    for bl in dep_built:
        for inc in bl.public_includes:
            if inc not in dep_inc:
                dep_inc.append(inc)
    srcs = []
    for pat in b.get('sources', [] if b.get('lang') == 'rust' else ['src/*.c']):
        hits = sorted(glob.glob(os.path.join(proj_dir, pat), recursive=True))
        if not hits:
            die(f'build.sources: "{pat}" matches nothing')
        srcs += hits
    flags = base_cflags(tc) + ['-O2']
    for inc in b.get('include', []):
        flags += ['-I', os.path.join(proj_dir, inc)]
    for inc in dep_inc:
        flags += ['-isystem', inc]
    for bl in dep_built:
        flags += ['-D' + x for x in bl.public_defines if '-D' + x not in flags]
    libs = b.get('libs', [])
    if 'pgl' in libs:
        pass  # GL headers are in include/ already
    if 'pinlua' in libs or 'pinbridge' in libs:   # pin_lua.h + the Lua headers (docs/lua-runtime.md)
        flags += ['-I', os.path.join(SDK, 'runtime', 'libpinlua'), '-I', os.path.join(SDK, 'runtime', 'libpinlua', 'lua')]
    if 'pinbridge' in libs:                       # pin_bridge.h + http.h (docs/store-bridge.md)
        flags += ['-I', os.path.join(SDK, 'runtime', 'libpinbridge'), '-I', os.path.join(SDK, 'runtime', 'libpinsys')]
    for dfn in b.get('defines', []):
        flags.append('-D' + dfn)
    flags += b.get('cflags', [])
    flags += ['-DPINSTANT=1', f'-DPIN_GAME_ID="{proj["manifest"]["id"]}"']
    out = os.path.join(proj_dir, 'build')
    objdir = os.path.join(out, 'obj')
    hdr = newest(sdk_headers() + glob.glob(os.path.join(proj_dir, '**', '*.h'), recursive=True) +
                 glob.glob(os.path.join(proj_dir, '**', '*.hpp'), recursive=True) +
                 [os.path.join(proj_dir, 'pin.json')])
    objs = []
    for s in srcs:
        rel = relp(s, proj_dir).replace(os.sep + os.sep, '').replace(':', '').replace(os.sep, '_').replace('..', 'up')
        o = os.path.join(objdir, rel + '.o')
        compile_one(tc, s, o, flags, hdr, b.get('cxx_std', 'c++17'))
        objs.append(o)
    # the game's ELF note + stack (stack size from pin.json)
    stack = int(b.get('stack_size', 1 << 20))
    note_o = os.path.join(objdir, '_pin_note.o')
    note_flags = base_cflags(tc) + ['-O2', f'-DPIN_STACK_SIZE={stack}']
    if 'abi_min_minor' in b:
        note_flags.append(f'-DPIN_ABI_MIN_MINOR={int(b["abi_min_minor"])}')
    # compile_one checks its command/flag cache as well as header timestamps.
    # A changed stack/ABI requirement must refresh the ELF note even if all
    # SDK headers are older than the existing object.
    compile_one(tc, os.path.join(SDK, 'runtime', 'libpin', 'pin_note.c'), note_o, note_flags, hdr)
    elf = os.path.join(out, 'game.elf')
    L = lib_dir()
    if dep_inc:     # for -sys crates' build.rs (docs/libraries.md)
        os.environ['PIN_DEPS_INCLUDE'] = os.pathsep.join(dep_inc)
    libfiles = build_rust_crate(proj_dir, b) if b.get('lang') == 'rust' else []
    libfiles += [bl.archive for bl in dep_built]
    linked = []
    for extra_lib in ('pinvulkan', 'pinthread', 'pinv3d', 'pinui', 'pinshell', 'pinbridge', 'pinlua', 'pinhttp', 'pinsys', 'pgl'):
        if extra_lib in libs:
            for a_ in LIB_LINK[extra_lib]:
                if a_ not in linked:
                    linked.append(a_)
    for a_ in linked:
        archive=os.path.join(L,f'lib{a_}.a')
        if a_=='pinvulkan':
            ensure_pinvulkan()
        libfiles.append(archive)
    unknown = [x for x in libs if x not in LIB_LINK]
    if unknown:
        die(f'build.libs: unknown SDK libraries {unknown} (known: {", ".join(sorted(LIB_LINK))})')
    libfiles += [os.path.join(L, 'libpin.a'), os.path.join(L, 'libc.a'), os.path.join(L, 'libm.a')]
    proj['_libs'] = {'built': dep_built, 'lgpl': dep_lgpl,
                     'link': {'objs': objs + [note_o], 'sdk': sdk_version(),
                              'sdk_libs': [os.path.basename(x) for x in libfiles if x.startswith(L)],
                              'ldflags': list(b.get('ldflags', []))}}
    print('  ld  build/game.elf')
    run([tc.ld, '-pie', '--no-dynamic-linker', '-z', 'max-page-size=4096', '-z', 'norelro',
         '--pack-dyn-relocs=none', '--gc-sections', '--hash-style=sysv', '-nostdlib',
         '-T', os.path.join(SDK, 'ldscripts', 'pinstant.ld'), '-e', '_pin_start',
         '-Map', os.path.join(out, 'game.map'), '-o', elf]
        + objs + [note_o, '--start-group'] + libfiles + ['--end-group'] + b.get('ldflags', []))
    facts = check_elf(elf, quiet=quiet_check)
    stage(proj_dir, proj, elf)
    return proj_dir, proj, facts


def art_variant(proj_dir, proj):
    """The selected build.media_variants entry (None = the default media_dir).
    {"dir": "art/x", "generate": ["python", "art/make_x.py"], "license_note": "...",
     "description_append": "..."}; "generate" runs (from the project folder,
    "python" = this Python) before the media is staged."""
    name, implicit = ART_VARIANT, ART_VARIANT is None
    if implicit:            # no --art: the project's build.default_art (e.g. Quake: "official")
        name = proj['build'].get('default_art')
    if name in (None, '', 'original', 'default'):
        return None
    vs = proj['build'].get('media_variants', {})
    if name not in vs:
        die(f'--art {name}: no build.media_variants.{name} in pin.json '
            f'(have: original{", " if vs else ""}{", ".join(vs)})')
    v = dict(vs[name])
    v['_dir'] = os.path.join(proj_dir, v.get('dir', 'media-' + name))
    if v.get('generate') and not v.get('_generated'):
        cmd = [sys.executable if c == 'python' else c for c in v['generate']]
        print(f'  art ({name}): ' + ' '.join(v['generate']))
        if subprocess.run(cmd, cwd=proj_dir).returncode:
            if implicit:    # a fresh clone without the variant's source files: the original art, loudly
                print(f'pin: WARNING: default art "{name}" could not be made; using the original art '
                      f'(pass --art {name} to make this an error, --art original to silence it)')
                return None
            die(f'--art {name}: generator failed')
        vs[name]['_generated'] = True
    print(f'  art: {name}')
    return v


def stage(proj_dir, proj, elf):
    pkg = os.path.join(proj_dir, 'build', 'pkg')
    if os.path.isdir(pkg):
        shutil.rmtree(pkg)
    os.makedirs(pkg)
    if elf:
        shutil.copy2(elf, os.path.join(pkg, 'game.elf'))
    for item in proj['build'].get('data', []):
        src = os.path.join(proj_dir, item['from'])
        dst = os.path.normpath(os.path.join(pkg, item.get('to', '.')))
        if not dst.startswith(os.path.normpath(pkg)):
            die(f'build.data: "to" escapes the package: {item}')
        if os.path.isdir(src):
            shutil.copytree(src, dst, dirs_exist_ok=True)
        elif os.path.isfile(src):
            os.makedirs(os.path.dirname(dst) if item.get('to', '').endswith(os.path.basename(src)) else dst,
                        exist_ok=True)
            shutil.copy2(src, dst if not os.path.isdir(dst) else os.path.join(dst, os.path.basename(src)))
        else:
            die(f'build.data: "{item["from"]}" not found')
    media_src = os.path.join(proj_dir, proj['build'].get('media_dir', 'media'))
    variant = art_variant(proj_dir, proj)
    if variant:
        media_src = variant['_dir']
    if os.path.isdir(media_src):
        shutil.copytree(media_src, os.path.join(pkg, 'media'), dirs_exist_ok=True)
    lic = os.path.join(pkg, 'licenses')
    extras = proj['build'].get('licenses', [])
    if elf or extras:
        os.makedirs(lic, exist_ok=True)
    if elf:     # the program contains SDK code (an engine-run game does not)
        shutil.copy2(os.path.join(SDK, 'LICENSE'), os.path.join(lic, 'pinstant-sdk.txt'))
        if 'pinhttp' in proj['build'].get('libs', []):   # mbedTLS + Mozilla's roots (docs/https.md)
            shutil.copy2(os.path.join(SDK, 'runtime', 'mbedtls', 'LICENSE'), os.path.join(lic, 'mbedtls.txt'))
            shutil.copy2(os.path.join(SDK, 'runtime', 'libpinhttp', 'ca', 'README.md'),
                         os.path.join(lic, 'ca-roots-MPL-2.0.txt'))
        if 'pinvulkan' in proj['build'].get('libs', []):
            shutil.copy2(os.path.join(SDK,'runtime','libpinvulkan','MESA-LICENSE.rst'),
                         os.path.join(lic,'mesa-vulkan.txt'))
    for extra in extras:
        shutil.copy2(os.path.join(proj_dir, extra), os.path.join(lic, os.path.basename(extra)))
    pinlib.stage_licences(proj, pkg)
    m = dict(proj['manifest'])
    if elf:
        m['entry'] = 'game.elf'
        m['sdk_api'] = abi_major()
        # The kernel ABI this program needs (docs/versioning.md). minor = the
        # SDK's PIN_ABI_MINOR unless pin.json lowers it with build.abi_min_minor
        # (only if every newer call is guarded with PIN_ABI_HAS).
        amin = proj['build'].get('abi_min_minor', abi_minor())
        if not isinstance(amin, int) or not 0 <= amin <= abi_minor():
            die(f'build.abi_min_minor must be an integer 0..{abi_minor()}')
        m['abi'] = {'major': abi_major(), 'minor': amin}
    else:
        m.pop('entry', None)
        m.pop('sdk_api', None)
        m.pop('abi', None)
    # sdk_min: the oldest SDK the project builds with (pin.json); sdk_version: the
    # same, the key older consoles and stores read; sdk_built: the exact SDK used.
    m['sdk_min'] = project_sdk_min(proj) or sdk_version()
    m['sdk_version'] = m['sdk_min']
    m['sdk_built'] = sdk_built()
    # Previews: the package says so, and stores refuse it (docs/versioning.md). Features of
    # PREVIEW_LIBS are set by the tool from build.libs, so one cannot be left out of a package that
    # links a preview library. Vulkan is no longer one; its driver's identity is still recorded.
    previews = preview_features(proj)
    if elf and uses_vulkan(proj):
        prov = pinvulkan_provenance()
        state, detail = pinvulkan_state()
        m['vulkan_driver'] = ({'version': prov['version'], 'sha256': prov['library']['sha256']} if state == 'shipped'
                              else {'version': 'local build', 'sha256': detail})
    else:
        m.pop('vulkan_driver', None)
    if previews:
        m['preview'] = previews
    else:
        m.pop('preview', None)
    m.setdefault('media', dict(DEFAULT_MEDIA))
    if variant and variant.get('description_append'):
        m['description'] = m.get('description', '').rstrip() + '\n\n' + variant['description_append']
    m.pop('files', None)
    with open(os.path.join(pkg, 'manifest.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(m, f, indent=2, ensure_ascii=False)
        f.write('\n')
    for e in m.get('provides', []) if isinstance(m.get('provides'), list) else []:
        if isinstance(e, dict) and 'TODO' in json.dumps(e.get('system', {})):
            print(f'pin: warning: provides "{e.get("format")}": fill in the system metadata (TODO) '
                  'before publishing', file=sys.stderr)
    errs = pinpkg.validate_manifest(m, pkg)
    if errs:
        for e in errs:
            print(f'pin: {e}', file=sys.stderr)
        die('manifest is not valid (fix pin.json "manifest")')
    kind = (f'engine-run {"screensaver" if m.get("type") == "app" else "game"}, format {m["requires"]["format"]}' if not elf else
            f'{m.get("type", "game")}, sdk_api {m["sdk_api"]}, ABI {m["abi"]["major"]}.{m["abi"]["minor"]}')
    print(f'pin: staged build/pkg/ ({m["id"]} v{m["version"]}, {kind}, SDK {m["sdk_built"]}, needs SDK {m["sdk_min"]})')
    for feature in m.get('preview', []):
        note = next((n for f, n in PREVIEW_LIBS.values() if f == feature), None)
        print(f'pin: note: {note or feature + " is a PREVIEW: this package cannot be published to a store yet"}')


def cmd_package(a):
    proj_dir, proj, facts = cmd_build(a)
    if proj.get('_libs'):
        pinlib.license_report(proj, [bl.p for bl in proj['_libs']['built']], strict=True)
    dist = os.path.join(proj_dir, 'dist')
    try:
        pkg, m = pinpkg.build_package(os.path.join(proj_dir, 'build', 'pkg'), dist)
    except pinpkg.PackageError as e:
        die(str(e))
    return pkg, m


def cmd_run(a):
    pkg, m = cmd_package(a)
    if a.card:
        root = a.card
        if os.name == 'nt' and re.fullmatch(r'[A-Za-z]:?', root):
            root = root[0] + ':\\'
        if not os.path.isdir(os.path.join(root, 'pinstant')):
            die(f'{root}: no /pinstant folder - is this a Pinstant card? (insert it in the console once, '
                'choose "Use this card" or Format)')
        dest = os.path.join(root, 'pinstant', 'inbox')
    elif a.to:
        dest = a.to
    else:
        die('pin run needs --card <drive or mount point> or --to <folder> (see docs/getting-started.md)')
    os.makedirs(dest, exist_ok=True)
    shutil.copy2(pkg, os.path.join(dest, os.path.basename(pkg)))
    print(f'pin: copied {os.path.basename(pkg)} -> {dest}')
    print('pin: put the card in the console; the dashboard offers to install packages from the inbox.')


# ------------------------------------------------------------------ stores (PLATFORM_PLAN.md 7a)
DEFAULT_STORE_URL = 'https://pinstant.ezmuze.co.uk'   # "pinstant" (alias "public"): the public store, the default
NAS_STORE_URL = 'http://store.local:8095'           # the old LAN store (being retired): only by URL


def stores_path():
    if os.name == 'nt' and os.environ.get('APPDATA'):
        return os.path.join(os.environ['APPDATA'], 'pinstant', 'stores.json')
    base = os.environ.get('XDG_CONFIG_HOME') or os.path.join(os.path.expanduser('~'), '.config')
    return os.path.join(base, 'pinstant', 'stores.json')


def load_stores():
    """Creator-side store list: {"default": name, "stores": {name: {url, store_id, title, token}}}.
    Kept in the user's config folder (never in a project: it may hold tokens)."""
    cfg = {}
    try:
        with open(stores_path(), encoding='utf-8') as f:
            cfg = json.load(f)
    except (OSError, ValueError):
        pass
    cfg.setdefault('stores', {})
    if 'pinstant' not in cfg['stores']:
        cfg['stores']['pinstant'] = {'url': DEFAULT_STORE_URL}
    elif cfg['stores']['pinstant'].get('url', '').rstrip('/') == NAS_STORE_URL:
        cfg['stores']['pinstant'] = {'url': DEFAULT_STORE_URL}     # the default moved off the NAS (old token dropped)
    st = cfg['stores'].get('public')
    if st is not None and st.get('url', '').rstrip('/') == DEFAULT_STORE_URL and not st.get('token'):
        del cfg['stores']['public']            # the short-lived separate "public" entry: now "pinstant"
    cfg.setdefault('default', 'pinstant')
    return cfg


def save_stores(cfg):
    p = stores_path()
    os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = p + '.tmp'
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(cfg, f, indent=2)
        f.write('\n')
    os.replace(tmp, p)
    if os.name != 'nt':
        os.chmod(p, 0o600)


def store_identity(url):
    """GET <url>/api/v1/store -> dict, or None if the server has no identity endpoint."""
    import urllib.request
    try:
        with urllib.request.urlopen(url.rstrip('/') + '/api/v1/store', timeout=10) as r:
            return json.loads(r.read().decode('utf-8'))
    except Exception:
        return None


def resolve_store(name_or_url):
    """--store NAME|URL -> (label, url, token or None)."""
    cfg = load_stores()
    key = name_or_url or cfg['default']
    if key not in cfg['stores']:
        key = {'public': 'pinstant', 'nas': NAS_STORE_URL}.get(key, key)
    if key in cfg['stores']:
        st = cfg['stores'][key]
        return key, st['url'].rstrip('/'), st.get('token')
    if re.match(r'^https?://', key):
        for n, st in cfg['stores'].items():
            if st['url'].rstrip('/') == key.rstrip('/'):
                return n, key.rstrip('/'), st.get('token')
        return key, key.rstrip('/'), None
    die(f'--store {key}: unknown store (pin stores list; pin stores add NAME URL)')


def cmd_stores(a):
    cfg = load_stores()
    act = a.action
    if act == 'list':
        for n, st in sorted(cfg['stores'].items()):
            star = '*' if n == cfg['default'] else ' '
            tok = 'token' if st.get('token') else 'no token'
            print(f'{star} {n:14s} {st["url"]:40s} {st.get("title", ""):24s} ({tok})')
        print(f'(* = default for pin publish; config: {stores_path()})')
        return
    if act in ('info', 'add'):
        url = a.url if act == 'add' else resolve_store(a.name)[1]
        ident = store_identity(url)
        if ident:
            for k in ('name', 'store_id', 'url', 'operator', 'description', 'api_version', 'terms_url', 'features'):
                if k in ident:
                    print(f'  {k:12s} {ident[k]}')
        else:
            print(f'  {url}: no store identity (GET /api/v1/store failed)')
        if act == 'info':
            return
        if not ident and not a.force:
            die('not adding a store whose identity cannot be fetched (use --force to add anyway)')
        if a.name in cfg['stores'] and not a.force:
            die(f'store "{a.name}" exists (pin stores remove {a.name}, or --force)')
        cfg['stores'][a.name] = {'url': url.rstrip('/'), 'store_id': (ident or {}).get('store_id', ''),
                                 'title': (ident or {}).get('name', '')}
        save_stores(cfg)
        print(f'pin: added store "{a.name}". Games published there are not reviewed by the default store; '
              f'sign in with: pin stores login {a.name} --token <TOKEN>')
        return
    if a.name not in cfg['stores']:
        die(f'unknown store "{a.name}" (pin stores list)')
    if act == 'remove':
        if a.name == 'pinstant':
            die('the default Pinstant store cannot be removed (pick another default with pin stores default)')
        del cfg['stores'][a.name]
        if cfg['default'] == a.name:
            cfg['default'] = 'pinstant'
    elif act == 'default':
        cfg['default'] = a.name
    elif act == 'login':
        if not a.token:
            die('pin stores login NAME --token <TOKEN> (create a token on that store\'s web UI)')
        cfg['stores'][a.name]['token'] = a.token
    elif act == 'logout':
        cfg['stores'][a.name].pop('token', None)
    save_stores(cfg)
    print(f'pin: stores: {act} {a.name}: done')


def cmd_publish(a, extra):
    """Package, then with tools/pinpub: store metadata (game update, or create
    the first time), the package itself (its media/ art goes with it), then
    marketplace-only media: store/screenshots/*.png|jpg (1920x1080, replaced
    as a set) and store/video.(mp4|webm). Extra args (e.g. --server URL) are
    passed to every pinpub call. Sign in first: pinpub login --token ..."""
    early = preview_features(load_project(os.path.abspath(a.dir)))
    if early:                            # before anything is built or sent
        die(f'this project uses a preview feature ({", ".join(early)}), which cannot be published '
            'to a store yet. "pin package" still makes a package for private and developer use. '
            'See docs/versioning.md, "Previews".')
    pkg, m = cmd_package(a)
    if m.get('preview'):
        die(f'this package is marked preview ({", ".join(m["preview"])}) and cannot be published to a store')
    tool = os.path.join(SDK, 'tools', 'pinpub', 'pinpub.py')
    if not os.path.isfile(tool):
        die('tools/pinpub is missing from this SDK (see docs/publishing.md)')
    proj_dir = os.path.abspath(a.dir)
    manifest = os.path.join(proj_dir, 'build', 'pkg', 'manifest.json')

    label, url, token = resolve_store(getattr(a, 'store', None))
    env = dict(os.environ)
    for i, x in enumerate(extra):              # --server URL passed through to pinpub wins
        if x == '--server' and i + 1 < len(extra):
            label, url, token = 'from --server', extra[i + 1].rstrip('/'), None
        elif x.startswith('--server='):
            label, url, token = 'from --server', x.split('=', 1)[1].rstrip('/'), None
    url = {'public': DEFAULT_STORE_URL, 'nas': NAS_STORE_URL}.get(url, url)
    env['PINPUB_SERVER'] = url
    if token:
        env['PINPUB_TOKEN'] = token
    channel = 'release' if getattr(a, 'channel', 'dev') in ('release', 'stable') else 'dev'
    print(f'pin: publishing to store "{label}" ({url}), channel: {channel.upper() if channel == "release" else channel}',
          flush=True)
    if channel == 'release':
        print('pin: RELEASE channel: every console gets it once approved. Agents: only with the user\'s go '
              '(docs/for-ai-agents.md).', flush=True)

    def pub(*args, check=True):
        cmd = [sys.executable, tool] + list(args) + extra
        print('  $ pinpub ' + ' '.join(args))
        r = subprocess.run(cmd, env=env)
        if check and r.returncode:
            die(f'pinpub {args[0]} failed (exit {r.returncode})')
        return r.returncode

    variant = art_variant(proj_dir, load_project(proj_dir))
    meta = ['--license-note', variant['license_note']] if variant and variant.get('license_note') else []
    if pub('game', 'update', '--from', manifest, *meta, check=False):
        pub('game', 'create', '--from', manifest, *meta)
    pub('publish', pkg, '--channel', channel)
    store = os.path.join(proj_dir, 'store')
    shots = sorted(glob.glob(os.path.join(store, 'screenshots', '*.png')) +
                   glob.glob(os.path.join(store, 'screenshots', '*.jpg')))
    if shots:
        pub('media', 'clear-screenshots', m['id'])
        for sh in shots:
            pub('media', 'upload', m['id'], 'screenshot', sh)
    for ext in ('mp4', 'webm'):
        v = os.path.join(store, 'video.' + ext)
        if os.path.isfile(v):
            pub('media', 'upload', m['id'], 'video', v)
    print(f'pin: published {m["id"]} v{m["version"]} (check: pinpub status {m["id"]})')


# ------------------------------------------------------------------ art
def _font():
    path = os.path.join(SDK, 'runtime', 'libpin', 'font8x8.c')
    rows = re.findall(r'\{ ((?:0x[0-9A-F]{2}, ){7}0x[0-9A-F]{2}) \}', open(path).read())
    return [[int(x, 16) for x in r.split(', ')] for r in rows]


def write_png(path, w, h, px, alpha=False):
    """8-bit RGB (or RGBA with alpha=True) PNG from a flat bytearray."""
    bpp = 4 if alpha else 3
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += px[y * w * bpp:(y + 1) * w * bpp]

    def chunk(t, data):
        c = struct.pack('>I', len(data)) + t + data
        return c + struct.pack('>I', zlib.crc32(t + data) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' +
                chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6 if alpha else 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


class _Canvas:
    """Tiny RGB(A) canvas for placeholder art (no Pillow needed)."""

    def __init__(self, w, h, alpha=False):
        self.w, self.h, self.bpp = w, h, 4 if alpha else 3
        self.px = bytearray(w * h * self.bpp)

    def gradient(self, c1, c2, diagonal=False):
        w, h, bpp = self.w, self.h, self.bpp
        for y in range(h):
            if diagonal:
                row = bytearray()
                for x in range(0, w, 8):
                    t = min(1.0, (x / w + y / h) / 2)
                    col = bytes(int(c1[i] + (c2[i] - c1[i]) * t) for i in range(3)) + (b'\xff' if bpp == 4 else b'')
                    row += col * min(8, w - x)
                self.px[y * w * bpp:(y + 1) * w * bpp] = row
            else:
                t = y / max(1, h - 1)
                col = bytes(int(c1[i] + (c2[i] - c1[i]) * t) for i in range(3)) + (b'\xff' if bpp == 4 else b'')
                self.px[y * w * bpp:(y + 1) * w * bpp] = col * w

    def rect(self, x, y, w, h, color):
        x0, y0, x1, y1 = max(0, x), max(0, y), min(self.w, x + w), min(self.h, y + h)
        if x1 <= x0 or y1 <= y0:
            return
        col = bytes(color) + (b'\xff' if self.bpp == 4 and len(color) == 3 else b'')
        for yy in range(y0, y1):
            o = (yy * self.w + x0) * self.bpp
            self.px[o:o + (x1 - x0) * self.bpp] = col * (x1 - x0)

    def circle(self, cx, cy, r, color):
        for yy in range(max(0, cy - r), min(self.h, cy + r)):
            dx = int((r * r - (yy - cy) ** 2) ** 0.5)
            self.rect(cx - dx, yy, 2 * dx, 1, color)

    def text(self, s, scale, cx, cy, color, shadow=None):
        font = _font()
        s = s[: max(1, (self.w - 16) // (8 * scale))]
        x0 = cx - len(s) * 8 * scale // 2
        y0 = cy - 4 * scale
        for pass_, col, off in ((0, shadow, max(1, scale // 2)), (1, color, 0)):
            if col is None:
                continue
            for i, ch in enumerate(s):
                code = ord(ch) if 32 <= ord(ch) <= 126 else 63
                g = font[code - 32]
                for r in range(8):
                    for b in range(8):
                        if g[r] >> b & 1:
                            self.rect(x0 + (i * 8 + b) * scale + off, y0 + r * scale + off, scale, scale, col)

    def save(self, path):
        write_png(path, self.w, self.h, self.px, alpha=self.bpp == 4)


def _fit_scale(text, width, max_scale=12):
    return max(2, min(max_scale, (width - 32) // (8 * max(len(text), 1))))


def _title_lines(title, width, max_scale=12):
    scale = _fit_scale(title, width, max_scale)
    words = title.split()
    if scale < 4 and len(words) > 1:
        half = (len(words) + 1) // 2
        lines = [' '.join(words[:half]), ' '.join(words[half:])]
        return lines, _fit_scale(max(lines, key=len), width, max_scale)
    return [title], scale


def make_art_set(media, title, creator, seed, keys=None, force=False):
    """Placeholder art at the exact PLATFORM_PLAN.md 4a sizes. Replace with
    your own art before publishing. Returns the files written."""
    import hashlib
    hsh = hashlib.sha256(seed.encode()).digest()
    c1 = (hsh[0] // 3, hsh[1] // 3, 60 + hsh[2] // 3)
    c2 = (hsh[3] // 6, hsh[4] // 6, hsh[5] // 6)
    accent = (155 + hsh[6] // 3, 120 + hsh[7] // 3, 60 + hsh[8] // 4)
    white, shade = (255, 255, 255), (0, 0, 0)
    wrote = []

    def want(key):
        p = os.path.join(media, key + '.png')
        return (keys is None or key in keys) and (force or not os.path.exists(p)), p

    def shapes(cv, x0):
        # abstract "key art": a few discs + bars, kept in the right two-thirds
        for i in range(6):
            r = cv.h // 8 + hsh[10 + i] * cv.h // 900
            cx = x0 + (hsh[16 + i] * (cv.w - x0)) // 256
            cy = cv.h // 6 + (hsh[22 + i] * cv.h * 2 // 3) // 256
            k = 0.35 + i * 0.1
            cv.circle(cx, cy, r, tuple(int(accent[j] * k + c1[j] * (1 - k)) for j in range(3)))
        cv.rect(0, cv.h - cv.h // 10, cv.w, cv.h // 10, tuple(v // 2 for v in c2))

    ok, p = want('icon')
    if ok:
        cv = _Canvas(512, 512)
        cv.gradient(c1, c2, diagonal=True)
        cv.circle(256, 256, 170, accent)
        letter = (title.strip()[:1] or '?').upper()
        cv.text(letter, 24, 256, 256, white, shadow=shade)
        cv.save(p); wrote.append(p)
    ok, p = want('hero')
    if ok:                                    # no text, subject in the right two-thirds
        cv = _Canvas(1920, 620)
        cv.gradient(c2, c1, diagonal=True)
        shapes(cv, 640)
        cv.save(p); wrote.append(p)
    ok, p = want('logo')
    if ok:                                    # the title on transparency, trimmed to its edges
        lines, scale = _title_lines(title, 1280, 12)
        lh = 10 * scale
        w = min(1280, max(len(l) for l in lines) * 8 * scale + 8)
        h = min(400, len(lines) * lh)
        cv = _Canvas(w, h, alpha=True)
        for i, l in enumerate(lines):
            cv.text(l, scale, w // 2, lh // 2 + i * lh, white + (255,), shadow=(0, 0, 0, 200))
        cv.save(p); wrote.append(p)
    ok, p = want('card')
    if ok:
        cv = _Canvas(1280, 720)
        cv.gradient(c1, c2)
        shapes(cv, 0)
        lines, scale = _title_lines(title, 1280, 12)
        for i, l in enumerate(lines):
            cv.text(l, scale, 640, 360 + int((i - (len(lines) - 1) / 2) * 10 * scale), white, shadow=shade)
        if creator:
            cv.text(creator, 3, 640, 720 - 40, (220, 220, 230))
        cv.save(p); wrote.append(p)
    ok, p = want('cover')
    if ok:
        cv = _Canvas(600, 900)
        cv.gradient(c1, c2)
        shapes(cv, 0)
        lines, scale = _title_lines(title, 600, 8)
        for i, l in enumerate(lines):
            cv.text(l, scale, 300, 200 + i * 10 * scale, white, shadow=shade)
        cv.save(p); wrote.append(p)
    return wrote


DEFAULT_MEDIA = {'icon': 'media/icon.png', 'hero': 'media/hero.png', 'logo': 'media/logo.png',
                 'card': 'media/card.png', 'cover': 'media/cover.png'}


def cmd_art(a):
    proj_dir = os.path.abspath(a.dir)
    proj = load_project(proj_dir)
    m = proj['manifest']
    media = os.path.join(proj_dir, proj['build'].get('media_dir', 'media'))
    os.makedirs(media, exist_ok=True)
    wrote = make_art_set(media, m['title'], m.get('creator', {}).get('name', ''), m['id'],
                         force=getattr(a, 'force', False))
    for p in wrote:
        print(f'pin: wrote placeholder {os.path.basename(p)}')
    if not wrote:
        print('pin: all art present (use pin art --force to regenerate placeholders)')
    # keep pin.json in step with the 4a keys (an old "banner" becomes "card"); custom paths are kept
    mm = m.get('media') or {}
    def keep(rel):
        return rel if rel and os.path.isfile(os.path.join(proj_dir, rel)) else None
    newm = {k: keep(mm.get(k)) or (keep(mm.get('banner')) if k == 'card' else None) or v
            for k, v in DEFAULT_MEDIA.items()}
    if newm != mm:
        m['media'] = newm
        with open(os.path.join(proj_dir, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
            json.dump(proj, f, indent=2, ensure_ascii=False)
            f.write('\n')
        print('pin: pin.json manifest.media now lists icon, hero, logo, card, cover')
    system_art(proj_dir, proj, force=getattr(a, 'force', False))


def system_art(proj_dir, proj, force=False):
    """Engines (6e): placeholder art for each "kind": "system" format it provides,
    in <media_dir>/systems/<format>/ (icon, hero, logo, card at the 4a sizes)."""
    m = proj['manifest']
    if m.get('type') != 'engine':
        return
    media_dir = proj['build'].get('media_dir', 'media')
    changed = False
    for e in m.get('provides', []):
        if not isinstance(e, dict) or e.get('kind') != 'system' or not isinstance(e.get('system'), dict):
            continue
        fmt = e.get('format', 'system')
        sysm = e['system']
        d = os.path.join(proj_dir, media_dir, 'systems', fmt)
        os.makedirs(d, exist_ok=True)
        wrote = make_art_set(d, sysm.get('name') or fmt.upper(), sysm.get('maker', ''), 'system:' + fmt,
                             keys=pinpkg.SYSTEM_ART, force=force)
        for f in wrote:
            print(f'pin: wrote placeholder systems/{fmt}/{os.path.basename(f)}')
        want = {k: f'media/systems/{fmt}/{k}.png' for k in pinpkg.SYSTEM_ART}
        have = sysm.get('media') or {}
        newm = {k: have.get(k) if have.get(k) and os.path.isfile(os.path.join(proj_dir, have[k])) else v
                for k, v in want.items()}
        if newm != have:
            sysm['media'] = newm
            changed = True
    if changed:
        with open(os.path.join(proj_dir, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
            json.dump(proj, f, indent=2, ensure_ascii=False)
            f.write('\n')


# ------------------------------------------------------------------ new / vendor
TEMPLATE_2D = r'''// {title} - a Pinstant game (2D template). Build: pin build; package: pin package.
#include <pinstant/pin.h>

int pin_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct pin_fb fb;
    if (pin_fb_init(&fb, 640, 360) < 0) pin_panic("no framebuffer");
    int x = 300, y = 170;
    while (!pin_quit_requested()) {
        pin_input_update();
        if (pin_key_pressed(PIN_KEY_ESCAPE)) break;
        if (pin_key_down(PIN_KEY_LEFT))  x -= 3;
        if (pin_key_down(PIN_KEY_RIGHT)) x += 3;
        if (pin_key_down(PIN_KEY_UP))    y -= 3;
        if (pin_key_down(PIN_KEY_DOWN))  y += 3;
        pin_fb_clear(&fb, PIN_RGB(16, 24, 48));
        pin_fb_text(&fb, 16, 16, 2, PIN_RGB(255, 255, 255), "{title}");
        pin_fb_rect(&fb, x, y, 32, 32, PIN_RGB(255, 200, 40));
        pin_fb_present(&fb);
    }
    return 0;
}
'''

TEMPLATE_3D_OPENGL = r'''// {title} - a Pinstant game (3D template, OpenGL (pgl)). Build: pin build; package: pin package.
// pgl is the SDK's OpenGL 1.1 subset on the GPU (pin new --template 3d --graphics opengl).
#include <pinstant/pin.h>
#include <GL/gl.h>
#include <pgl/pgl.h>

int pin_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    pgl_init(1280, 720);
    float a = 0;
    while (!pin_quit_requested()) {
        pin_input_update();
        if (pin_key_pressed(PIN_KEY_ESCAPE)) break;
        glViewport(0, 0, 1280, 720);
        glClearColor(0.05f, 0.05f, 0.15f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION); glLoadIdentity();
        glFrustum(-0.1 * 16 / 9, 0.1 * 16 / 9, -0.1, 0.1, 0.1, 100);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        glTranslatef(0, 0, -3);
        glRotatef(a += 1.0f, 0, 1, 0);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 0, 0); glVertex3f(-1, -1, 0);
        glColor3f(0, 1, 0); glVertex3f(1, -1, 0);
        glColor3f(0, 0, 1); glVertex3f(0, 1, 0);
        glEnd();
        pgl_swap();
    }
    pgl_shutdown();
    return 0;
}
'''

# The graphics APIs of "pin new --template 3d", picked with --graphics (the 2d template is a CPU
# framebuffer and has none). ready: False = listed in --help but refused before anything is written.
# To turn one on: write its C and Rust starter sources above, set 'c' / 'rust' (and 'rust_deps', the
# rust/ crates it needs), set 'ready': True, and drop "not ready" from the --graphics help in main()
# and the usage text at the top. rust/pin-cli mirrors this table in src/project_templates.json.
# 'c_template': the C starter is the file templates/<dir>/<name> instead of a string here.
# 'rust': None on a ready entry = no Rust starter yet: --lang rust is refused for it.
# 'preview': '<sentence>' = the API is a preview; pin new prints the sentence. None is one now.
# 'note': '<sentence>' = printed by pin new for this API.
GRAPHICS = {
    'opengl': {'ready': True, 'label': 'OpenGL (pgl)', 'libs': ['pgl'], 'rust_deps': ['pinstant-gl'],
               'c': TEMPLATE_3D_OPENGL, 'rust': RUST_TEMPLATE_3D_OPENGL},
    'vulkan': {'ready': True, 'note': VULKAN_NOTE, 'label': 'Vulkan', 'libs': ['pinvulkan'], 'rust_deps': [],
               'c': None, 'c_template': ['vulkan', 'main.c'], 'rust': None},
}
DEFAULT_GRAPHICS = 'opengl'


def new_graphics(a):
    """pin new: the GRAPHICS entry for --template 3d (None for 2d). Dies on a --graphics that does
    not apply or is not ready; call it before anything is written."""
    name = getattr(a, 'graphics', None)
    if a.template != '3d':
        if name:
            die('--graphics only applies to --template 3d (the 2d template is a CPU framebuffer); add --template 3d')
        return None
    gfx = GRAPHICS[name or DEFAULT_GRAPHICS]
    if not gfx['ready']:
        die(f'{gfx["label"]} project scaffolding is not ready yet; use --graphics {DEFAULT_GRAPHICS} for now')
    if getattr(a, 'lang', 'c') == 'rust' and not gfx['rust']:
        die(f'{gfx["label"]} has no Rust starter yet; use --lang c or cpp, or --graphics {DEFAULT_GRAPHICS}')
    return gfx


def read_template(kind, name):
    with open(os.path.join(SDK, 'templates', kind, name), encoding='utf-8') as f:
        return f.read()


def new_engine_game(a, d, gid, title, creator):
    """pin new --kind engine-game: a game package for an engine (6d): no code,
    manifest "requires": {"format"} + "content" (main file first)."""
    fmt = a.format or die('pin new --kind engine-game needs --format <format id> (e.g. --format doom-wad)')
    if not pinpkg.FORMAT_RE.match(fmt):
        die('--format must match [a-z0-9-]{1,32}')
    os.makedirs(os.path.join(d, 'content'), exist_ok=True)
    if a.content:
        src = os.path.abspath(a.content)
        if not os.path.isfile(src):
            die(f'--content {a.content}: no such file')
        name = os.path.basename(src)
        shutil.copy2(src, os.path.join(d, 'content', name))
    else:
        name = 'game.' + (a.ext or 'bin').lstrip('.')
        with open(os.path.join(d, 'content', name), 'w', newline='\n') as f:
            f.write(f'Placeholder: replace content/{name} with the game file for format "{fmt}"\n'
                    'and list every file the engine needs in pin.json manifest.content (main file first).\n')
    proj = {
        'sdk_min': sdk_version(),
        'manifest': {
            'id': gid, 'title': title, 'version': 1, 'version_name': '1.0',
            'creator': {'id': creator, 'name': creator.title()},
            'category': 'Arcade', 'age_rating': {'system': 'PEGI', 'value': 3},
            'description': f'{title} for Pinstant.', 'license': 'Proprietary', 'links': [],
            'requires': {'format': fmt},
            'tags': [t.strip() for t in (a.tags or '').split(',') if t.strip()],
            'content': [f'content/{name}'],
            'media': dict(DEFAULT_MEDIA),
        },
        'build': {'data': [{'from': 'content', 'to': 'content'}]},
    }
    with open(os.path.join(d, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(proj, f, indent=2)
        f.write('\n')
    with open(os.path.join(d, '.gitignore'), 'w', newline='\n') as f:
        f.write('build/\ndist/\n')


def cmd_new(a):
    gid = a.id
    if not pinpkg.ID_RE.match(gid) or len(gid) > 64:
        die('id must be reverse-DNS: lowercase [a-z0-9-] parts joined by dots, e.g. com.example.mygame')
    d = os.path.abspath(a.target or gid.split('.')[-1])
    if os.path.exists(os.path.join(d, 'pin.json')):
        die(f'{d} already has a pin.json')
    title = a.title or gid.split('.')[-1].replace('-', ' ').title()
    creator = gid.split('.')[1] if gid.count('.') >= 2 else gid.split('.')[0]
    kind = getattr(a, 'kind', 'game')
    gfx = new_graphics(a)       # before anything is written: vulkan is not ready, 2d has no --graphics
    if kind == 'engine-game':
        if not a.format:
            die('pin new --kind engine-game needs --format <format id> (e.g. --format doom-wad)')
        os.makedirs(d, exist_ok=True)
        new_engine_game(a, d, gid, title, creator)
        a.dir = d
        cmd_art(a)
        print(f'pin: created {d} (runs on an engine for "{a.format}")\n'
              f'  next: put the game files in content/, list them in pin.json manifest.content, '
              f'then: cd {relp(d)} && pin package')
        return
    os.makedirs(os.path.join(d, 'src'), exist_ok=True)
    proj = {
        'sdk_min': sdk_version(),
        'manifest': {
            'id': gid, 'title': title, 'version': 1, 'version_name': '0.1.0',
            'creator': {'id': creator, 'name': creator.title()},
            'category': 'Arcade', 'age_rating': {'system': 'PEGI', 'value': 3},
            'description': f'{title} for Pinstant.', 'license': 'Proprietary', 'links': [],
            'media': dict(DEFAULT_MEDIA),
        },
        'build': {'sources': ['src/*.c'], 'include': ['src'], 'libs': list(gfx['libs']) if gfx else [],
                  'defines': [], 'cflags': ['-Wall'], 'stack_size': 1048576, 'data': []},
    }
    if getattr(a, 'tags', None):
        proj['manifest']['tags'] = [t.strip() for t in a.tags.split(',') if t.strip()]
    if kind == 'engine':
        fmt = a.format or gid.split('.')[-1].lower()
        if not pinpkg.FORMAT_RE.match(fmt):
            die(f'format id "{fmt}" must match [a-z0-9-]{{1,32}}; pass --format')
        ext = '.' + (a.ext or fmt.split('-')[0])[:15].lstrip('.')
        m = proj['manifest']
        m['type'] = 'engine'
        m['category'] = 'Engines'
        m['description'] = f'{title}: a Pinstant engine for "{fmt}" games.'
        prov = {'format': fmt, 'name': (a.system_name or fmt.upper())[:31], 'kind': a.format_kind,
                'extensions': [ext], 'format_api': 1}
        if a.format_kind == 'system':
            prov['system'] = {'name': a.system_name or fmt.upper(), 'maker': 'TODO maker', 'year': 1980,
                              'generation': 2, 'description': 'TODO: a short history of the system.',
                              'media': {k: f'media/systems/{fmt}/{k}.png' for k in pinpkg.SYSTEM_ART}}
        m['provides'] = [prov]
        proj['build']['libs'] = []
    lang = getattr(a, 'lang', 'c')
    if lang == 'cpp':
        proj['build'].update({'lang': 'cpp', 'sources': ['src/*.cpp']})
    elif lang == 'rust':
        proj['build'] = {'lang': 'rust', 'cargo': '.', 'libs': proj['build']['libs'],
                         'stack_size': 1048576, 'data': []}
    with open(os.path.join(d, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(proj, f, indent=2)
        f.write('\n')
    if lang == 'rust':
        write_rust_project(d, gid, title, gfx, kind)
    else:
        tpl = (read_template(*gfx['c_template']) if gfx.get('c_template') else gfx['c']) if gfx else TEMPLATE_2D
        if kind == 'engine':
            tpl = read_template('engine', 'main.c')
        with open(os.path.join(d, 'src', 'main.cpp' if lang == 'cpp' else 'main.c'), 'w', newline='\n') as f:
            f.write(tpl.replace('{title}', title))
    with open(os.path.join(d, '.gitignore'), 'w', newline='\n') as f:
        f.write('build/\ndist/\n' + ('target/\n' if lang == 'rust' else ''))
    a.dir = d
    cmd_art(a)
    print(f'pin: created {d}\n  next: cd {relp(d)} && pin build')
    if gfx and kind != 'engine':
        for note in (gfx.get('preview'), gfx.get('note')):
            if note:
                print(f'pin: note: {note}')


def cmd_vendor(a):
    d = os.path.join(os.path.abspath(a.dir), 'pinstant-sdk')
    if os.path.exists(d):
        shutil.rmtree(d)
    for sub in ('include', 'runtime', 'ldscripts', 'tools', 'docs'):
        shutil.copytree(os.path.join(SDK, sub), os.path.join(d, sub),
                        ignore=shutil.ignore_patterns('__pycache__', 'pinpub-cache'))
    for f in ('VERSION', 'LICENSE', 'README.md', 'CHANGELOG.md', 'THIRD_PARTY.md'):
        shutil.copy2(os.path.join(SDK, f), d)
    # The Vulkan library (2.6 MB compressed) goes along only with projects that use it.
    pj = os.path.join(os.path.abspath(a.dir), 'pin.json')
    if os.path.isfile(pj) and os.path.isdir(os.path.join(SDK, PINVULKAN_PREBUILT)) and uses_vulkan(load_project(os.path.abspath(a.dir))):
        shutil.copytree(os.path.join(SDK, PINVULKAN_PREBUILT), os.path.join(d, PINVULKAN_PREBUILT))
    with open(os.path.join(d, 'BUILD_INFO'), 'w', newline='\n') as f:   # the copy has no git: keep +count.hash
        f.write(sdk_build_meta() + '\n')
    print(f'pin: SDK {sdk_built()} copied to {d}; build with "{os.path.join("pinstant-sdk", "tools", "pin")} build"')
    if getattr(a, 'libs', False):
        pinlib.vendor_libs(sys.modules[__name__], os.path.abspath(a.dir), load_project(os.path.abspath(a.dir)))


def cmd_doctor(a):
    ok = True
    print(f'Pinstant SDK {sdk_built()} at {SDK}  (ABI v{abi_major()}.{abi_minor()})')
    print(f'python      {sys.version.split()[0]}')
    for n in ('clang', 'ld.lld', 'llvm-ar'):
        p = find_tool(n)
        print(f'{n:11s} {p or "MISSING"}')
        ok &= bool(p)
    if ok:
        print('clang       ' + Toolchain().version())
    try:
        import zstandard  # noqa
        print('zstd        python zstandard module')
    except ImportError:
        z = shutil.which('zstd')
        print(f'zstd        {z or "MISSING (pip install zstandard)"}')
        ok &= bool(z)
    pub = os.path.isfile(os.path.join(SDK, 'tools', 'pinpub', 'pinpub.py'))
    print(f'pinpub      {"present" if pub else "not installed (pin publish unavailable)"}')
    state, detail = pinvulkan_state()
    prov = pinvulkan_provenance()
    print('vulkan      ' + {'shipped': f'driver {detail}, unpacked and verified',
                            'missing': f'driver {prov["version"] if prov else "?"}, unpacked on first use',
                            'local': f'local build of libpinvulkan.a (sha256 {(detail or "")[:16]}...), not the shipped driver',
                            'absent': 'not in this SDK'}[state])
    rust_doctor()
    print('doctor: ' + ('OK' if ok else 'problems found'))
    return 0 if ok else 1


def main():
    global VERBOSE
    if sys.argv[1:] == ['--version']:
        print(f'pin (Pinstant SDK) {sdk_built()}')
        return
    if sys.argv[1:2] == ['shader']:      # pin shader new/check/package: shader screensaver packages
        sys.path.insert(0, os.path.join(SDK, 'tools', 'pinshader'))
        import pinshader
        return pinshader.main(sys.argv[2:])
    if sys.argv[1:2] == ['bridge']:     # store bridges (docs/store-bridge.md): its own argument parser
        sys.path.insert(0, os.path.join(SDK, 'tools', 'pinbridge'))
        import pinbridge
        return pinbridge.main(sys.argv[2:])
    # `pin package <dir>` / `pin check <dir>` on a bridge folder (bridge.json, no pin.json) mean the bridge
    if sys.argv[1:2] in (['package'], ['check']):
        dirs = [x for x in sys.argv[2:] if not x.startswith('-')]
        d = dirs[0] if dirs else '.'
        if os.path.isfile(os.path.join(d, 'bridge.json')) and not os.path.isfile(os.path.join(d, 'pin.json')):
            sys.path.insert(0, os.path.join(SDK, 'tools', 'pinbridge'))
            import pinbridge
            return pinbridge.main(sys.argv[1:])
    ap = argparse.ArgumentParser(prog='pin', description='Pinstant SDK tool (pin --version: the SDK version)')
    ap.add_argument('-v', '--verbose', action='store_true')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('doctor')
    sub.add_parser('bridge', help='store bridges: pin bridge new / check / test / request / serve (docs/store-bridge.md)')
    p = sub.add_parser('new'); p.add_argument('id'); p.add_argument('target', nargs='?')
    p.add_argument('--template', choices=['2d', '3d'], default='2d',
                   help='starter project: 2d = CPU framebuffer (default), 3d = GPU, drawn with the --graphics API')
    p.add_argument('--graphics', choices=list(GRAPHICS),
                   help='graphics API for --template 3d: opengl = OpenGL through pgl, the SDK\'s OpenGL 1.1 '
                        'subset (default); vulkan = Vulkan (docs/vulkan.md), C and C++ only')
    p.add_argument('--title')
    p.add_argument('--lang', choices=['c', 'cpp', 'rust'], default='c')
    p.add_argument('--kind', choices=['game', 'engine', 'engine-game'], default='game',
                   help='game (native), engine (runs a format), engine-game (content for an engine)')
    p.add_argument('--format', help='engine / engine-game: format id, e.g. nes, doom-wad')
    p.add_argument('--ext', help='engine: file extension it runs; engine-game: placeholder content extension')
    p.add_argument('--content', help='engine-game: copy this file in as the main content file')
    p.add_argument('--format-kind', choices=['system', 'runtime'], default='system',
                   help='engine: "system" = emulated hardware (adds system metadata + art), '
                        '"runtime" = game data for an engine (e.g. doom-wad)')
    p.add_argument('--system-name', help='engine: display name of the system/format, e.g. "Atari 2600"')
    p.add_argument('--tags', help='comma-separated manifest tags, e.g. homebrew,arcade')
    for name in ('build', 'package', 'art', 'vendor'):
        p = sub.add_parser(name); p.add_argument('dir', nargs='?', default='.')
        if name in ('build', 'package'):
            p.add_argument('--art', default=None, help='art variant (pin.json build.media_variants; default build.default_art or original)')
            p.add_argument('--locked', action='store_true', help='fail if pin.lock is missing or out of date')
        if name == 'vendor':
            p.add_argument('--libs', action='store_true', help='also copy the locked library archives')
        if name == 'art':
            p.add_argument('--force', action='store_true', help='overwrite existing art with placeholders')
    p = sub.add_parser('run'); p.add_argument('dir', nargs='?', default='.')
    p.add_argument('--card'); p.add_argument('--to'); p.add_argument('--art', default=None)
    p = sub.add_parser('publish'); p.add_argument('dir', nargs='?', default='.')
    p.add_argument('--art', default=None)
    p.add_argument('--store', help='store name (pin stores list) or URL; default: the default store '
                   '(pinstant = the public store)')
    p.add_argument('--channel', choices=['dev', 'release'], default='dev',
                   help='dev (default): developer-mode consoles only, no review unless privileged; '
                        'release: every console after review (agents: only with the user\'s go)')
    p = sub.add_parser('stores', help='stores you publish to (PLATFORM_PLAN.md 7a)')
    p.add_argument('action', choices=['list', 'info', 'add', 'remove', 'default', 'login', 'logout'])
    p.add_argument('name', nargs='?', default='pinstant')
    p.add_argument('url', nargs='?')
    p.add_argument('--token'); p.add_argument('--force', action='store_true')
    p = sub.add_parser('check'); p.add_argument('elf')
    p = sub.add_parser('sdk'); p.add_argument('--force', action='store_true')
    sub.add_parser('shaders', help='regenerate runtime/v3d/pgl_shaders.h from tools/shaders dumps')
    # libraries (docs/libraries.md)
    p = sub.add_parser('add', help='add library dependencies: pin add lua@~5.4 zlib')
    p.add_argument('specs', nargs='+'); p.add_argument('--dir', default='.')
    p.add_argument('--features', help='comma-separated features'); p.add_argument('--path', help='a local library folder')
    p.add_argument('--no-default-features', action='store_true')
    p = sub.add_parser('remove', help='remove library dependencies'); p.add_argument('names', nargs='+')
    p.add_argument('--dir', default='.')
    p = sub.add_parser('update', help='re-resolve libraries to the newest compatible versions')
    p.add_argument('names', nargs='*'); p.add_argument('--dir', default='.')
    p = sub.add_parser('libs', help='list the resolved libraries'); p.add_argument('--tree', action='store_true')
    p.add_argument('--dir', default='.')
    p = sub.add_parser('search', help='search the library registry'); p.add_argument('words', nargs='*')
    p = sub.add_parser('info', help='a library\'s versions, SDK ranges and test results'); p.add_argument('name')
    p = sub.add_parser('lib', help='library authors: new / build / test / package')
    p.add_argument('sub', choices=['new', 'build', 'test', 'package'])
    p.add_argument('name', nargs='?', help='new: the library name')
    p.add_argument('dir', nargs='?', default='.')
    a, extra = ap.parse_known_args()
    VERBOSE = a.verbose
    global ART_VARIANT
    ART_VARIANT = getattr(a, 'art', None)      # None: pin.json build.default_art, else original
    if extra and a.cmd != 'publish':
        ap.error('unrecognized arguments: ' + ' '.join(extra))
    if a.cmd == 'doctor':
        sys.exit(cmd_doctor(a))
    elif a.cmd == 'new':
        cmd_new(a)
    elif a.cmd == 'build':
        cmd_build(a)
    elif a.cmd == 'package':
        cmd_package(a)
    elif a.cmd == 'run':
        cmd_run(a)
    elif a.cmd == 'publish':
        cmd_publish(a, extra)
    elif a.cmd == 'stores':
        if a.action == 'add' and not a.url:
            ap.error('pin stores add NAME URL')
        cmd_stores(a)
    elif a.cmd == 'shaders':
        gen = os.path.join(SDK, 'tools', 'shaders', 'pgl', 'gen_pgl_shaders.py')
        sys.exit(subprocess.run([sys.executable, gen, '-o', os.path.join(SDK, 'runtime', 'v3d', 'pgl_shaders.h')]).returncode)
    elif a.cmd == 'art':
        cmd_art(a)
    elif a.cmd == 'vendor':
        cmd_vendor(a)
    elif a.cmd == 'check':
        check_elf(a.elf)
    elif a.cmd == 'sdk':
        build_sdk_libs(Toolchain(), force=a.force)
    elif a.cmd in ('add', 'remove', 'update', 'libs', 'search', 'info', 'lib'):
        P = sys.modules[__name__]
        if a.cmd == 'lib' and a.sub != 'new' and a.name and a.dir == '.':
            a.dir, a.name = a.name, None       # pin lib test DIR
        {'add': pinlib.cmd_add, 'remove': pinlib.cmd_remove, 'update': pinlib.cmd_update, 'libs': pinlib.cmd_libs,
         'search': pinlib.cmd_search, 'info': pinlib.cmd_info, 'lib': pinlib.cmd_lib}[a.cmd](P, a)


if __name__ == '__main__':
    main()
