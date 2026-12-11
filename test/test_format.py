#!/usr/bin/env python3
"""src/se_format.h and the SDK's pinshader.py describe the same file: compare the numbers.

    python test/test_format.py <pinstant-sdk dir>
"""
import importlib.util, os, re, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE)
spec = importlib.util.spec_from_file_location('pinshader', os.path.join(sys.argv[1], 'tools', 'pinshader', 'pinshader.py'))
ps = importlib.util.module_from_spec(spec); spec.loader.exec_module(ps)
h = open(os.path.join(PROJ, 'src', 'se_format.h'), encoding='utf-8').read()
enum = {}
for body in re.findall(r'enum\s*\{(.*?)\};', h, re.S):
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    for name, val in re.findall(r'(\w+)\s*=\s*(\d+)', body):
        enum[name] = int(val)
bad = []
def same(what, a, b):
    if a != b:
        bad.append(f'{what}: header {a}, pinshader {b}')
same('magic', int(re.search(r'PSHD_MAGIC\s+(0x[0-9a-fA-F]+)', h).group(1), 16), ps.PSHD_MAGIC)
same('version', int(re.search(r'PSHD_VERSION\s+(\d+)', h).group(1)), ps.PSHD_VERSION)
for k, v in ps.PASS_TYPES.items(): same('pass ' + k, enum['PSHD_PASS_' + k.upper()], v)
for k, v in ps.TARGET_FORMATS.items(): same('format ' + k, enum['PSHD_FMT_' + k.upper()], v)
for k, v in ps.FILTERS.items(): same('filter ' + k, enum['PSHD_FILTER_' + k.upper()], v)
for k, v in ps.WRAPS.items(): same('wrap ' + k, enum['PSHD_WRAP_' + k.upper()], v)
for k, v in ps.UPSCALE.items(): same('upscale ' + k, enum['PSHD_UPSCALE_' + k.upper()], v)
for k, v in ps.MOUSE_MODES.items(): same('mouse ' + k, enum['PSHD_MOUSE_' + k.upper()], v)
same('in', (enum['PSHD_IN_NONE'], enum['PSHD_IN_PASS'], enum['PSHD_IN_ASSET']), (ps.IN_NONE, ps.IN_PASS, ps.IN_ASSET))
same('dim', (enum['PSHD_DIM_2D'], enum['PSHD_DIM_CUBE'], enum['PSHD_DIM_3D']), (ps.DIM_2D, ps.DIM_CUBE, ps.DIM_3D))
same('pass flags', (enum['PSHD_PASS_LOAD'], enum['PSHD_PASS_MIPS']), (ps.PASS_FLAG_LOAD, ps.PASS_FLAG_MIPS))
same('watchdog flags', (enum['PSHD_WD_FROZEN'], enum['PSHD_WD_NAN'], enum['PSHD_WD_SLOW']), (ps.WD_FROZEN, ps.WD_NAN, ps.WD_SLOW))
names = re.search(r'PSHD_ASSET_NAMES \{(.*?)\}', h, re.S).group(1)
names = re.findall(r'"([^"]+)"', names)
same('asset names', names, [k for k, _ in sorted(ps.ASSETS.items(), key=lambda kv: kv[1][0])])
for k, (i, dim) in ps.ASSETS.items(): same('asset ' + k, enum['PSHD_ASSET_' + k.upper().replace('-', '_')], i)
same('asset count', enum['PSHD_ASSET_COUNT'], len(ps.ASSETS))
same('header size', int(re.search(r'struct pshd_header \{\s*/\* (\d+) bytes', h).group(1)), struct.calcsize('<4I4H4B5f3f4f4I64s64s'))
same('pass size', int(re.search(r'struct pshd_pass \{\s*/\* (\d+) bytes', h).group(1)), struct.calcsize('<24sBBBB3HHII3I') + 32)
for a in ps.ASSETS:
    if a not in ('black', 'keyboard') and not os.path.isfile(os.path.join(PROJ, 'assets', a + '.pstx')):
        bad.append(f'assets/{a}.pstx is missing (python tools/make_assets.py)')
print('\n'.join(bad) if bad else 'format: se_format.h and pinshader.py agree')
sys.exit(1 if bad else 0)
