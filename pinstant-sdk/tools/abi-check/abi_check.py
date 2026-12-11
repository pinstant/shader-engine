#!/usr/bin/env python3
"""abi_check - guard the kernel ABI in include/pinstant/pin_abi.h.

    python tools/abi-check/abi_check.py              # check against every snapshot
    python tools/abi-check/abi_check.py snapshot NAME [--frozen]
                                                     # write tools/abi-check/abi-NAME.json
    python tools/abi-check/abi_check.py dump         # print the current layout
    python tools/abi-check/abi_check.py version      # only the SDK version check (no clang)

The layout comes from clang itself (-fdump-record-layouts for every struct
in pin_abi.h, -dM for every PIN_* macro), for aarch64 - the real target.
Against each snapshot it checks the versioning rules (docs/versioning.md):

  - every struct keeps its size and every named field its offset, type and
    name; only "_reserved*" / "_pad*" bytes may be given a new meaning
    (the struct's size stays the same);
  - struct pin_abi (the function table) only grows: every old entry keeps
    its offset (call number) and signature; new entries go at the end;
  - every macro keeps its value (PIN_ABI_MINOR may only go up); new ones
    may be added.

A violation against a snapshot marked "frozen" is an error (exit 1); against
a draft snapshot (an -rc) it is printed as a warning. Snapshot once per
released ABI minor, e.g. at the freeze: snapshot 1.0 --frozen.

It also checks the SDK version (an error, exit 1, docs/versioning.md): the
VERSION file must be MAJOR.MINOR.PATCH, with -rcN while pin_abi.h's "ABI v1
status" says DRAFT, N = the newest rc that paragraph names (and no -rc once
it doesn't); include/pinstant/pin_version.h must say the same.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.environ.get('ABI_CHECK_SDK') or os.path.dirname(os.path.dirname(HERE))   # override: test an older header
HEADER = os.path.join(SDK, 'include', 'pinstant', 'pin_abi.h')
TARGET = 'aarch64-none-elf'
SKIP_MACROS = {'PINSTANT_PIN_ABI_H', 'PIN_ABI_MINOR'}
GROWING = {'pin_abi'}               # structs that may grow at the end


def clang():
    for n in ('clang', 'clang-18', 'clang-17', 'clang-19', 'clang-20'):
        p = shutil.which(n)
        if p:
            return p
    sys.exit('abi_check: clang not found (pin doctor)')


def current():
    hdr = open(HEADER, encoding='utf-8').read()
    names = sorted(set(re.findall(r'^struct\s+(pin_\w+)\s*\{', hdr, re.M)))
    src = '#include <pinstant/pin_abi.h>\n' + ''.join(
        f'char _s{i}[sizeof(struct {n})];\n' for i, n in enumerate(names))
    with tempfile.TemporaryDirectory() as td:
        c = os.path.join(td, 'abi.c')
        with open(c, 'w') as f:
            f.write(src)
        base = [clang(), f'--target={TARGET}', '-ffreestanding', '-I', os.path.join(SDK, 'include')]
        r = subprocess.run(base + ['-fsyntax-only', '-Xclang', '-fdump-record-layouts', c],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit('abi_check: pin_abi.h does not compile:\n' + r.stderr)
        layout = r.stdout
        r = subprocess.run(base + ['-E', '-dM', c], capture_output=True, text=True)
        macros_txt = r.stdout
    structs = {}
    for block in layout.split('*** Dumping AST Record Layout')[1:]:
        lines = [l for l in block.strip().splitlines() if '|' in l]
        m = re.match(r'\s*0 \| struct (\w+)$', lines[0])
        if not m or m.group(1) not in names:
            continue
        name, fields, depth_name = m.group(1), [], None
        size = align = None
        for l in lines[1:]:
            off, rest = l.split('|', 1)
            sm = re.search(r'\[sizeof=(\d+), align=(\d+)', rest)
            if sm:
                size, align = int(sm.group(1)), int(sm.group(2))
                continue
            if not rest.startswith('   ') or rest.startswith('     '):
                continue            # nested members of an embedded struct: covered by its own entry
            decl = rest.strip()
            fm = re.match(r'(.*?)\s*(\w+)$', decl)
            fields.append([int(off.strip()), fm.group(1).strip(), fm.group(2)])
        structs[name] = {'size': size, 'align': align, 'fields': fields}
    macros = {}
    for l in macros_txt.splitlines():
        m = re.match(r'#define (PIN_\w+) (.*)$', l)
        if m and m.group(1) not in SKIP_MACROS:
            macros[m.group(1)] = re.sub(r'\s+', ' ', m.group(2)).strip()
    minor = int(re.search(r'#define\s+PIN_ABI_MINOR\s+(\d+)', hdr).group(1))
    major = int(re.search(r'#define\s+PIN_ABI_MAJOR\s+(\d+)', hdr).group(1))
    return {'major': major, 'minor': minor, 'target': TARGET, 'structs': structs, 'macros': macros}


def reserved(name):
    return name.startswith('_reserved') or name.startswith('_pad')


def compare(old, new):
    errs = []
    if new['major'] != old['major']:
        return [f'PIN_ABI_MAJOR changed {old["major"]} -> {new["major"]}: a new major needs its own '
                'header generation (the kernel keeps serving the old one); snapshot it separately']
    if new['minor'] < old['minor']:
        errs.append(f'PIN_ABI_MINOR went down ({old["minor"]} -> {new["minor"]})')
    for sname, o in old['structs'].items():
        n = new['structs'].get(sname)
        if not n:
            errs.append(f'struct {sname}: removed')
            continue
        if sname in GROWING:
            if n['size'] < o['size']:
                errs.append(f'struct {sname}: shrank {o["size"]} -> {n["size"]}')
        elif n['size'] != o['size'] or n['align'] != o['align']:
            errs.append(f'struct {sname}: size/align {o["size"]}/{o["align"]} -> {n["size"]}/{n["align"]}')
        nf = {f[2]: f for f in n['fields']}
        for off, typ, fname in o['fields']:
            if reserved(fname):
                continue
            f = nf.get(fname)
            if not f:
                errs.append(f'struct {sname}: field {fname} removed or renamed')
            elif f[0] != off or f[1] != typ:
                errs.append(f'struct {sname}.{fname}: {typ} @{off} -> {f[1]} @{f[0]}')
        # new named fields must sit in old reserved bytes (or past the end of a growing struct)
        old_named = {f[2] for f in o['fields'] if not reserved(f[2])}
        res = [(f[0], (o['size'] if i + 1 == len(o['fields']) else o['fields'][i + 1][0]) - f[0])
               for i, f in enumerate(o['fields']) if reserved(f[2])]
        for off, typ, fname in n['fields']:
            if fname in old_named or reserved(fname):
                continue
            if sname in GROWING and off >= o['size']:
                continue
            if not any(a <= off < a + ln for a, ln in res):
                errs.append(f'struct {sname}: new field {fname} @{off} is not in reserved bytes')
    for k, v in old['macros'].items():
        if k not in new['macros']:
            errs.append(f'macro {k} removed')
        elif new['macros'][k] != v and not k.startswith('PIN_ABI_ASSERT'):
            errs.append(f'macro {k}: {v} -> {new["macros"][k]}')
    return errs


def check_version():
    """VERSION vs pin_abi.h's ABI rc and pin_version.h. Returns a list of errors."""
    errs = []
    try:
        ver = open(os.path.join(SDK, 'VERSION'), encoding='utf-8').read().strip()
    except OSError:
        return ['no VERSION file']
    m = re.match(r'^(\d+)\.(\d+)\.(\d+)(?:-rc(\d+))?$', ver)
    if not m:
        return [f'VERSION "{ver}" is not MAJOR.MINOR.PATCH or MAJOR.MINOR.PATCH-rcN']
    hdr = open(HEADER, encoding='utf-8').read()
    st = re.search(r'ABI v\d+ status:(.*?)\n \*\s*\n', hdr, re.S)
    status = st.group(1) if st else ''
    draft = 'DRAFT' in status
    rcs = [int(x) for x in re.findall(r'\brc(\d+)', status)]
    if draft and not rcs:
        errs.append('pin_abi.h: "ABI v1 status: DRAFT" names no rc')
    elif draft and m.group(4) is None:
        errs.append(f'VERSION "{ver}" has no -rc{max(rcs)} but the ABI is a draft at rc{max(rcs)} (pin_abi.h)')
    elif draft and int(m.group(4)) != max(rcs):
        errs.append(f'VERSION "{ver}" says rc{m.group(4)} but the ABI status in pin_abi.h is at rc{max(rcs)}: '
                    f'bump VERSION and pin_version.h together with the ABI rc')
    elif not draft and m.group(4) is not None:
        errs.append(f'VERSION "{ver}" is an -rc but the ABI in pin_abi.h is no longer a draft')
    try:
        pv = open(os.path.join(SDK, 'include', 'pinstant', 'pin_version.h'), encoding='utf-8').read()
    except OSError:
        return errs + ['no include/pinstant/pin_version.h']

    def mac(n):
        x = re.search(r'#define\s+' + n + r'\s+"?([^"\s]*)', pv)
        return x.group(1) if x else None
    want = {'PIN_SDK_VERSION': ver, 'PIN_SDK_VERSION_MAJOR': m.group(1), 'PIN_SDK_VERSION_MINOR': m.group(2),
            'PIN_SDK_VERSION_PATCH': m.group(3), 'PIN_SDK_VERSION_RC': m.group(4) or '0'}
    for k, v in want.items():
        if mac(k) != v:
            errs.append(f'pin_version.h: {k} is {mac(k)}, VERSION says {v}')
    if len(ver) > 15:
        errs.append(f'VERSION "{ver}" is longer than the 15 characters of the ELF note')
    return errs


def report_version():
    errs = check_version()
    for e in errs:
        print(f'abi_check: version: ERROR: {e}')
    if not errs:
        print(f'abi_check: version: OK ({open(os.path.join(SDK, "VERSION")).read().strip()})')
    return 1 if errs else 0


def main(argv):
    cmd = argv[0] if argv else 'check'
    if cmd == 'version':
        return report_version()
    cur = current()
    if cmd == 'dump':
        json.dump(cur, sys.stdout, indent=1)
        return 0
    if cmd == 'snapshot':
        if len(argv) < 2:
            sys.exit('usage: abi_check.py snapshot NAME [--frozen]')
        cur['name'] = argv[1]
        cur['frozen'] = '--frozen' in argv
        out = os.path.join(HERE, f'abi-{argv[1]}.json')
        with open(out, 'w', newline='\n') as f:
            json.dump(cur, f, indent=1)
            f.write('\n')
        print(f'abi_check: wrote {os.path.basename(out)} ({len(cur["structs"])} structs, '
              f'{len(cur["macros"])} macros, table {cur["structs"]["pin_abi"]["size"]} bytes'
              f'{", FROZEN" if cur["frozen"] else ", draft"})')
        return 0
    if cmd != 'check':
        sys.exit(__doc__)
    bad = report_version()
    snaps = sorted(glob.glob(os.path.join(HERE, 'abi-*.json')))
    if not snaps:
        print('abi_check: no snapshots yet (abi_check.py snapshot 1.0 --frozen at the freeze)')
    for p in snaps:
        old = json.load(open(p))
        if old['major'] != cur['major']:
            print(f'abi_check: {os.path.basename(p)}: ABI major {old["major"]} (served by its own header '
                  'generation), skipped')
            continue
        errs = compare(old, cur)
        tag = 'ERROR' if old.get('frozen') else 'warning (draft snapshot)'
        for e in errs:
            print(f'abi_check: {os.path.basename(p)}: {tag}: {e}')
        if errs and old.get('frozen'):
            bad = 1
        if not errs:
            print(f'abi_check: {os.path.basename(p)}: OK ({"frozen" if old.get("frozen") else "draft"}, '
                  f'ABI {old["major"]}.{old["minor"]} -> {cur["major"]}.{cur["minor"]})')
    return bad


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
