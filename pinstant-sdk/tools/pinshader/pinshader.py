#!/usr/bin/env python3
"""pin shader - Shadertoy-style shader screensaver packages (docs/shader-savers.md).

A shader package is data only: GLSL sources, a pass graph, per-shader settings,
a licence block and the SPIR-V compiled here. The shader engine
(format "shadertoy") runs it as a screensaver.

    pin shader new DIR --from-shadertoy UNPACKED_DIR   start a package from an unpacked definition
    pin shader check DIR [--release]                   validate graph + licence, compile, spirv-val
    pin shader package DIR [--release]                 check, then build dist/<id>-<version>.tar.zst
    pin shader bundle DIR -o FILE                      only write the engine bundle (shader.pshd)

Needs glslangValidator and spirv-val (LunarG Vulkan SDK, or the distribution's
glslang-tools and spirv-tools packages).

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import datetime
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.dirname(os.path.dirname(HERE))

FORMAT_ID = 'shadertoy'          # requires.format of a shader package
FORMAT_API = 1
PSHD_MAGIC = 0x44485350          # "PSHD"
PSHD_VERSION = 1

# ---- tables shared with the engine (shader-engine/src/se_format.h; a test compares them) ----
PASS_TYPES = {'image': 0, 'buffer': 1, 'cubemap': 2, 'volume': 3}
TARGET_FORMATS = {'rgba16f': 0, 'rgba32f': 1}
FILTERS = {'nearest': 0, 'linear': 1, 'mipmap': 2}
WRAPS = {'clamp': 0, 'repeat': 1}
IN_NONE, IN_PASS, IN_ASSET = 0, 1, 2
DIM_2D, DIM_CUBE, DIM_3D = 0, 1, 2
ASSETS = {                        # name: (id, dimension)
    'black': (0, DIM_2D),
    'noise-rgba-256': (1, DIM_2D),
    'noise-rgba-64': (2, DIM_2D),
    'noise-grey-256': (3, DIM_2D),
    'texture-abstract': (4, DIM_2D),
    'texture-organic': (5, DIM_2D),
    'font-atlas': (6, DIM_2D),
    'noise3d-rgba-32': (7, DIM_3D),
    'noise3d-grey-32': (8, DIM_3D),
    'cubemap-sky': (9, DIM_CUBE),
    'keyboard': (10, DIM_2D),     # 256x3, all zero: no keys are ever down
}
UPSCALE = {'linear': 0, 'nearest': 1}
MOUSE_MODES = {'none': 0, 'fixed': 1, 'orbit': 2}
PASS_FLAG_LOAD, PASS_FLAG_MIPS = 1, 2
WD_FROZEN, WD_NAN, WD_SLOW = 1, 2, 4

# Shadertoy stock inputs are not redistributed. Known stock files -> the engine's own asset.
# Keys are the first 8 characters of the stock file name. Which picture each file is was taken
# from memory of the site, not verified: every substitution needs a visual check.
STOCK_SUBSTITUTES = {
    'f735bee5': 'noise-rgba-256',     # RGBA noise, 256x256
    '1f7dca9c': 'texture-abstract',   # a colourful abstract picture
}

# Licences the store accepts for shaders (user decision 2026-12-09).
LICENCES = {
    'MIT': 'MIT', 'CC0-1.0': 'CC0 1.0', 'WTFPL': 'WTFPL',
    'CC-BY-3.0': 'CC BY 3.0', 'CC-BY-4.0': 'CC BY 4.0',
    'CC-BY-SA-3.0': 'CC BY-SA 3.0', 'CC-BY-SA-4.0': 'CC BY-SA 4.0',
    'CC-BY-NC-SA-3.0': 'CC BY-NC-SA 3.0', 'CC-BY-NC-SA-4.0': 'CC BY-NC-SA 4.0',
}
CLASSES = ('A', 'A-', 'B', 'C', 'X', 'own')
STATUSES = ('confirmed', 'needs-author-confirmation', 'incomplete')

WRAP_HEAD = '''#version {glsl}
precision highp float;
precision highp int;
precision highp sampler2D;
precision highp samplerCube;
precision highp sampler3D;
layout(std140, set = 0, binding = 0) uniform PinShaderInputs {{
    vec3  iResolution;
    float iTime;
    vec4  iMouse;
    vec4  iDate;
    vec3  iChannelResolution[4];
    float iChannelTime[4];
    float iTimeDelta;
    float iFrameRate;
    int   iFrame;
    float iSampleRate;
    vec4  _pin_extra;
}};
layout(push_constant) uniform PinDraw {{ vec4 _pin_draw; }};
{samplers}
layout(location = 0) out vec4 _pin_out;
#define _pin_empty
// pow(x, 2.0) with x < 0 is undefined in GLSL, yet shaders written for the web rely on it: browsers'
// drivers turn small whole exponents into multiplications. Do the same on every driver. With a
// literal exponent the compiler folds the test away.
float _pin_pow(float x, float y) {{ return y == 2.0 ? x * x : y == 3.0 ? x * x * x : y == 4.0 ? (x * x) * (x * x) : pow(x, y); }}
vec2 _pin_pow(vec2 x, vec2 y) {{ return vec2(_pin_pow(x.x, y.x), _pin_pow(x.y, y.y)); }}
vec3 _pin_pow(vec3 x, vec3 y) {{ return vec3(_pin_pow(x.x, y.x), _pin_pow(x.y, y.y), _pin_pow(x.z, y.z)); }}
vec4 _pin_pow(vec4 x, vec4 y) {{ return vec4(_pin_pow(x.x, y.x), _pin_pow(x.y, y.y), _pin_pow(x.z, y.z), _pin_pow(x.w, y.w)); }}
#define pow(x, y) _pin_pow(x, y)
'''
# Shadertoy's wrapper starts the output at a huge sentinel; this one starts at zero, so a pass
# that returns without writing stores 0 (a half-float target would turn the sentinel into +Inf).
WRAP_MAIN = {
    'buffer': '''
void main() {
    vec4 c = vec4(0.0);
    mainImage(c, gl_FragCoord.xy + _pin_extra.yz);     // .yz: the seed offset (watchdog.seed_frames), else 0
    _pin_out = c;
}
''',
    # The image pass draws straight to the screen, whose row 0 is the top: flip it here.
    'image': '''
void main() {
    vec4 c = vec4(0.0);
    mainImage(c, vec2(gl_FragCoord.x, iResolution.y - gl_FragCoord.y));
    _pin_out = vec4(c.rgb, 1.0);
}
''',
    # One draw per face; _pin_draw.x = face (+X -X +Y -Y +Z -Z). The ray is the direction that
    # samples this texel back through a samplerCube, so what a pass writes is what it reads.
    'cubemap': '''
void main() {
    vec2 s = gl_FragCoord.xy / iResolution.xy * 2.0 - 1.0;
    int f = int(_pin_draw.x);
    vec3 d = f == 0 ? vec3(1.0, -s.y, -s.x) : f == 1 ? vec3(-1.0, -s.y, s.x) :
             f == 2 ? vec3(s.x, 1.0, s.y)   : f == 3 ? vec3(s.x, -1.0, -s.y) :
             f == 4 ? vec3(s.x, -s.y, 1.0)  : vec3(-s.x, -s.y, -1.0);
    vec4 c = vec4(0.0);
    mainCubemap(c, gl_FragCoord.xy, vec3(0.0), normalize(d));
    _pin_out = c;
}
''',
    # One draw per slice; _pin_draw.x = slice. iResolution = the volume's size in voxels.
    'volume': '''
void main() {
    vec4 c = vec4(0.0);
    mainVolume(c, vec3(gl_FragCoord.xy, _pin_draw.x + 0.5));
    _pin_out = c;
}
''',
}
SAMPLER_TYPES = {DIM_2D: 'sampler2D', DIM_CUBE: 'samplerCube', DIM_3D: 'sampler3D'}


class ShaderError(Exception):
    pass


def find_tool(name):
    exe = name + ('.exe' if os.name == 'nt' else '')
    hit = shutil.which(name)
    if hit:
        return hit
    sdk = os.environ.get('VULKAN_SDK')
    for d in ([os.path.join(sdk, 'Bin'), os.path.join(sdk, 'bin')] if sdk else []):
        if os.path.isfile(os.path.join(d, exe)):
            return os.path.join(d, exe)
    raise ShaderError(f'{name} not found: install the LunarG Vulkan SDK (or glslang-tools and spirv-tools) '
                      'and put it on PATH')


# ---------------------------------------------------------------- loading + validation

def load(d):
    p = os.path.join(d, 'shader.json')
    if not os.path.isfile(p):
        raise ShaderError(f'{d}: no shader.json (pin shader new makes one)')
    with open(p, encoding='utf-8') as f:
        return json.load(f)


def licence_flags(spdx):
    return {'non_commercial': '-NC' in spdx, 'share_alike': '-SA' in spdx,
            'attribution_required': spdx not in ('CC0-1.0', 'WTFPL')}


def pass_order(passes):
    """Shadertoy's execution order: Buffer A-D, cubemap, volume, image."""
    key = {'buffer': 0, 'cubemap': 1, 'volume': 2, 'image': 3}
    r = [p for p in passes if p.get('type') in key]
    return sorted(r, key=lambda p: (key[p['type']], p.get('slot', '')))


def validate(sh, d, release=False):
    """Returns (errors, warnings)."""
    E, W = [], []

    def need(o, k, t, where):
        if not isinstance(o.get(k), t) or (t is str and not o[k]):
            E.append(f'{where}: missing or bad "{k}"')
            return None
        return o[k]

    if sh.get('format') != 1:
        E.append('shader.json: "format" must be 1')
    if sh.get('availability', 'release') not in ('release', 'engine-test'):
        E.append('shader.json: "availability" must be "release" or "engine-test"')
    sid = need(sh, 'id', str, 'shader.json')
    if sid and not re.match(r'^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)+$', sid):
        E.append('shader.json: "id" must be reverse-DNS, e.g. "org.pinstant.shader.starfield"')
    title = need(sh, 'title', str, 'shader.json')
    if title and len(title) > 63:
        E.append('shader.json: "title" is longer than 63 characters')
    v = sh.get('version')
    if not isinstance(v, int) or isinstance(v, bool) or v < 1:
        E.append('shader.json: "version" must be an integer >= 1')
    need(sh, 'description', str, 'shader.json')

    # ---- licence block: mandatory for every shader ----
    src = sh.get('source') if isinstance(sh.get('source'), dict) else {}
    lic = sh.get('license') if isinstance(sh.get('license'), dict) else {}
    if not src:
        E.append('shader.json: missing "source" (author, url, retrieved)')
    if not lic:
        E.append('shader.json: missing "license"')
    author = need(src, 'author', str, 'source') if src else None
    cls = lic.get('class')
    if lic:
        spdx = need(lic, 'spdx', str, 'license')
        if spdx and spdx not in LICENCES:
            E.append(f'license.spdx "{spdx}" is not accepted for shaders (accepted: {", ".join(LICENCES)})')
        if cls not in CLASSES:
            E.append(f'license.class must be one of {", ".join(CLASSES)} (SHORTLIST.md section 1)')
        if lic.get('status') not in STATUSES:
            E.append(f'license.status must be one of {", ".join(STATUSES)}')
        for k in ('source_header', 'page_label'):
            if not isinstance(lic.get(k), str):
                E.append(f'license.{k} must be a string (what the source header / the page says; "" if nothing)')
        need(lic, 'attribution', str, 'license')
        tf = need(lic, 'text', str, 'license')
        if tf and (not os.path.isfile(os.path.join(d, tf)) or os.path.getsize(os.path.join(d, tf)) < 20):
            E.append(f'license.text: "{tf}" not found or empty: the licence text ships with the package')
        if spdx and author and isinstance(lic.get('attribution'), str) and author not in lic['attribution']:
            E.append('license.attribution must name the author')
        if spdx in LICENCES and licence_flags(spdx)['non_commercial'] and lic.get('price') not in (None, 'free-only'):
            E.append('license.price: a non-commercial licence can only be "free-only"')
    if src and cls != 'own' and lic.get('status') == 'incomplete' and not (src.get('url') and src.get('retrieved')):
        # Work in progress: it can be built and run locally, never released (--release needs "confirmed").
        W.append('source.url / source.retrieved are missing: this package cannot be released until they are known')
    elif src and cls != 'own':
        url = need(src, 'url', str, 'source')
        if url and not re.match(r'^https://', url):
            E.append('source.url must be an https URL')
        rd = need(src, 'retrieved', str, 'source')
        if rd:
            try:
                datetime.date.fromisoformat(rd)
            except ValueError:
                E.append('source.retrieved must be a date, YYYY-MM-DD')
    if release and lic:
        if lic.get('status') != 'confirmed':
            E.append(f'--release: license.status is "{lic.get("status")}": {lic.get("notes", "see ATTRIBUTION.md")}')
        if cls in ('B', 'C', 'X') and not lic.get('author_confirmation'):
            E.append(f'--release: licence class {cls} needs the author\'s confirmation recorded in '
                     'license.author_confirmation (who, when, where)')

    # ---- settings ----
    r = sh.get('render', {})
    w, h = r.get('width'), r.get('height')
    if not (isinstance(w, int) and isinstance(h, int) and 64 <= w <= 1920 and 36 <= h <= 1080):
        E.append('render.width/height: integers, 64x36 .. 1920x1080 (the internal resolution)')
    elif w % 2 or h % 2:
        E.append('render.width/height must be even')
    if r.get('upscale', 'linear') not in UPSCALE:
        E.append('render.upscale must be "linear" or "nearest"')
    if r.get('glsl', '320 es') not in ('300 es', '310 es', '320 es'):
        E.append('render.glsl must be "310 es" or "320 es" ("300 es" is compiled as 310 es)')
    t = sh.get('time', {})
    for k, lo, hi in (('wrap_s', 0, 86400), ('max_delta_s', 0.001, 1), ('scale', 0.01, 100)):
        if k in t and not (isinstance(t[k], (int, float)) and lo <= t[k] <= hi):
            E.append(f'time.{k} must be a number in {lo}..{hi}')
    mo = sh.get('mouse', {})
    if mo.get('mode', 'none') not in MOUSE_MODES:
        E.append('mouse.mode must be "none", "fixed" or "orbit"')
    wd = sh.get('watchdog', {})
    for k in ('frozen_s', 'activity', 'reseed_s', 'slow_ms', 'min_height', 'seed_frames'):
        if k in wd and not (isinstance(wd[k], (int, float)) and wd[k] >= 0):
            E.append(f'watchdog.{k} must be a number >= 0')

    # ---- pass graph ----
    for c in sh.get('compat', []) if isinstance(sh.get('compat', []), list) else [{}]:
        if not (isinstance(c, dict) and all(isinstance(c.get(k), str) and c.get(k) for k in ('file', 'find', 'replace', 'why'))):
            E.append('compat: each entry needs "file", "find", "replace" and "why"')
    passes = sh.get('passes')
    if not isinstance(passes, list) or not passes:
        E.append('shader.json: "passes" must be a non-empty list')
        return E, W
    names = {}
    for p in passes:
        n = p.get('name')
        if not isinstance(n, str) or not n or n in names:
            E.append(f'passes: every pass needs a unique "name" ({n!r})')
            continue
        names[n] = p
        ty = p.get('type')
        if ty not in list(PASS_TYPES) + ['common']:
            E.append(f'pass "{n}": type must be image, buffer, cubemap, volume or common')
            continue
        f = p.get('file')
        if not isinstance(f, str) or not os.path.isfile(os.path.join(d, f)):
            E.append(f'pass "{n}": file "{f}" not found')
        if ty == 'buffer' and p.get('slot') not in ('A', 'B', 'C', 'D'):
            E.append(f'pass "{n}": a buffer needs "slot": "A".."D"')
        if ty in ('buffer', 'cubemap', 'volume') and p.get('format', 'rgba16f') not in TARGET_FORMATS:
            E.append(f'pass "{n}": format must be rgba16f or rgba32f')
        if ty == 'cubemap':
            s = p.get('size', 256)
            if s not in (64, 128, 256, 512, 1024):
                E.append(f'pass "{n}": cubemap "size" must be 64, 128, 256, 512 or 1024')
        if ty == 'volume':
            s = p.get('size', [32, 32, 32])
            if not (isinstance(s, list) and len(s) == 3 and all(isinstance(x, int) and 4 <= x <= 128 for x in s)):
                E.append(f'pass "{n}": volume "size" must be [x, y, z], each 4..128')
    count = lambda ty: sum(1 for p in passes if p.get('type') == ty)
    if count('image') != 1:
        E.append('passes: exactly one image pass is needed')
    for ty, mx in (('cubemap', 1), ('volume', 1), ('common', 1), ('buffer', 4)):
        if count(ty) > mx:
            E.append(f'passes: at most {mx} {ty} pass(es)')
    slots = [p.get('slot') for p in passes if p.get('type') == 'buffer']
    if len(set(slots)) != len(slots):
        E.append('passes: two buffers use the same slot')
    for p in passes:
        n, seen = p.get('name'), set()
        if p.get('type') == 'common' and p.get('inputs'):
            E.append(f'pass "{n}": the common block has no inputs')
        for i in p.get('inputs', []) if p.get('type') != 'common' else []:
            ch = i.get('channel')
            where = f'pass "{n}" channel {ch}'
            if ch not in (0, 1, 2, 3) or ch in seen:
                E.append(f'{where}: channel must be 0..3, once each')
                continue
            seen.add(ch)
            if i.get('filter', 'linear') not in FILTERS:
                E.append(f'{where}: filter must be nearest, linear or mipmap')
            if i.get('wrap', 'clamp') not in WRAPS:
                E.append(f'{where}: wrap must be clamp or repeat')
            if ('pass' in i) == ('asset' in i):
                E.append(f'{where}: give either "pass" or "asset"')
            elif 'pass' in i:
                srcp = names.get(i['pass'])
                if not srcp or srcp.get('type') not in ('buffer', 'cubemap', 'volume'):
                    E.append(f'{where}: "{i["pass"]}" is not a buffer, cubemap or volume pass')
                elif srcp.get('format', 'rgba16f') == 'rgba32f' and i.get('filter', 'linear') != 'nearest':
                    E.append(f'{where}: "{i["pass"]}" is rgba32f, which V3D 4.2 cannot filter: '
                             'use filter nearest, or make the pass rgba16f')
            elif i['asset'] not in ASSETS:
                E.append(f'{where}: unknown asset "{i["asset"]}" (known: {", ".join(ASSETS)})')
            if i.get('srgb') in (True, 'true'):
                W.append(f'{where}: the sRGB flag is ignored (not supported)')
    return E, W


# ---------------------------------------------------------------- compiling

def input_dim(sh, i):
    if 'asset' in i:
        return ASSETS[i['asset']][1]
    ty = next(p for p in sh['passes'] if p['name'] == i['pass'])['type']
    return {'buffer': DIM_2D, 'cubemap': DIM_CUBE, 'volume': DIM_3D}[ty]


def wrap_source(sh, d, p):
    glsl = sh.get('render', {}).get('glsl', '320 es')
    if glsl == '300 es':
        glsl = '310 es'       # Vulkan SPIR-V needs ES 3.10 or later; 3.10 accepts 3.00 source
    dims = {i['channel']: input_dim(sh, i) for i in p.get('inputs', [])}
    samplers = ''.join(f'layout(set = 0, binding = {1 + c}) uniform {SAMPLER_TYPES[dims.get(c, DIM_2D)]} iChannel{c};\n'
                       for c in range(4))
    out = WRAP_HEAD.format(glsl=glsl, samplers=samplers)
    if p['type'] == 'image':
        out += '#define dFdy(v) (-dFdy(v))\n'       # the image pass is flipped (see WRAP_MAIN)
    common = next((c for c in sh['passes'] if c['type'] == 'common'), None)
    n = 1
    for part in ([common] if common else []) + [p]:
        with open(os.path.join(d, part['file']), encoding='utf-8') as f:
            code = f.read().replace('\r\n', '\n')
        # "compat": compile-time edits for source that WebGL accepts and glslang does not.
        # The shipped source stays as the author wrote it; the edits are listed in shader.json.
        for c in sh.get('compat', []):
            if c.get('file') == part['file']:
                if c['find'] not in code:
                    raise ShaderError(f'compat: "{c["find"]}" not found in {part["file"]}')
                code = code.replace(c['find'], c['replace'])
        # WebGL accepts M() for a one-parameter macro (an empty argument, as in C); glslang
        # does not. M(_pin_empty) is the same thing: _pin_empty expands to nothing.
        for name in set(re.findall(r'^[ \t]*#[ \t]*define[ \t]+(\w+)\([ \t]*\w+[ \t]*\)', code, re.M)):
            code = re.sub(r'\b%s\([ \t]*\)' % re.escape(name), name + '(_pin_empty)', code)
        out += f'#line 1 {n}\n' + code + '\n'
        n += 1
    return out + '#line 1 9\n' + WRAP_MAIN[p['type']]


def spv_stats(spv):
    """Static counts from a SPIR-V binary: instructions inside functions, loops, texture
    reads, discards, and the built-ins a V3D shader pays most for."""
    words = struct.unpack('<%dI' % (len(spv) // 4), spv)
    i, infn = 5, False
    st = {'instructions': 0, 'loops': 0, 'texture_ops': 0, 'branches': 0, 'discard': 0, 'ext_calls': 0, 'functions': 0}
    while i < len(words):
        op, n = words[i] & 0xFFFF, words[i] >> 16
        if n == 0:
            break
        if op == 54:
            infn = True
            st['functions'] += 1
        elif op == 56:
            infn = False
        elif infn:
            st['instructions'] += 1
            if op == 246:
                st['loops'] += 1
            elif 87 <= op <= 104:        # OpImageSample* / OpImageFetch / queries
                st['texture_ops'] += 1
            elif op in (250, 251):
                st['branches'] += 1
            elif op == 252:
                st['discard'] += 1
            elif op == 12:
                st['ext_calls'] += 1
        i += n
    return st


def zero_init_locals(spv):
    """Give every function-local variable a zero initialiser.

    WebGL guarantees that a variable read before it is written is zero (browsers add the
    initialisers), and Shadertoy shaders lean on it: "vec2 a, b = vec2(0);" then "a += ...".
    In SPIR-V such a read is undefined. This rewrites each OpVariable of storage class Function
    that has no initialiser to use an OpConstantNull of its type. (A variable declared inside a
    loop is zeroed once per function call, not once per iteration.)"""
    w = list(struct.unpack('<%dI' % (len(spv) // 4), spv))
    head, body = w[:5], w[5:]
    bound = head[3]
    pointee, insts, i = {}, [], 0
    while i < len(body):
        n = body[i] >> 16
        insts.append(body[i:i + n])
        i += n
    for ins in insts:
        if ins[0] & 0xFFFF == 32:                    # OpTypePointer result, storage class, type
            pointee[ins[1]] = ins[3]
    nulls, out, done = {}, [], 0
    for ins in insts:
        if ins[0] & 0xFFFF == 59 and len(ins) == 4 and ins[3] == 7:      # OpVariable ..., Function, no initialiser
            ty = pointee[ins[1]]
            if ty not in nulls:
                nulls[ty] = bound
                bound += 1
            ins = [(5 << 16) | 59, ins[1], ins[2], 7, nulls[ty]]
            done += 1
        out.append(ins)
    first_fn = next(k for k, ins in enumerate(out) if ins[0] & 0xFFFF == 54)
    out[first_fn:first_fn] = [[(3 << 16) | 46, ty, rid] for ty, rid in nulls.items()]       # OpConstantNull
    head[3] = bound
    flat = head + [x for ins in out for x in ins]
    return struct.pack('<%dI' % len(flat), *flat), done


def compile_pass(sh, d, p, tmp, optimize=False):
    src = wrap_source(sh, d, p)
    base = os.path.join(tmp, re.sub(r'[^a-z0-9]+', '-', p['name'].lower()))
    with open(base + '.frag', 'w', encoding='utf-8', newline='\n') as f:
        f.write(src)
    r = subprocess.run([find_tool('glslangValidator'), '-V', '--target-env', 'vulkan1.0', '-S', 'frag',
                        '-o', base + '.spv', base + '.frag'], capture_output=True, text=True)
    if r.returncode:
        files = {'1': next((c['file'] for c in sh['passes'] if c['type'] == 'common'), p['file']), '2': p['file'],
                 '9': '(engine wrapper)'}
        if not any(c['type'] == 'common' for c in sh['passes']):
            files['1'] = p['file']
        msg = re.sub(r'ERROR: (\d+):', lambda m: f'ERROR: {files.get(m.group(1), m.group(1))}:', r.stdout + r.stderr)
        raise ShaderError(f'pass "{p["name"]}" does not compile:\n{msg.strip()}')
    with open(base + '.spv', 'rb') as f:
        fixed, _ = zero_init_locals(f.read())
    with open(base + '.spv', 'wb') as f:
        f.write(fixed)
    if optimize:
        subprocess.run([find_tool('spirv-opt'), '-O', base + '.spv', '-o', base + '.spv'], check=True)
    v = subprocess.run([find_tool('spirv-val'), '--target-env', 'vulkan1.0', base + '.spv'], capture_output=True, text=True)
    if v.returncode:
        raise ShaderError(f'pass "{p["name"]}": spirv-val rejects the module:\n{(v.stdout + v.stderr).strip()}')
    with open(base + '.spv', 'rb') as f:
        spv = f.read()
    return spv, spv_stats(spv)


def build_bundle(sh, d, optimize=False, keep=None):
    """Compile every pass and return (pshd bytes, per-pass report)."""
    order = pass_order(sh['passes'])
    index = {p['name']: k for k, p in enumerate(order)}
    mip_targets = {i['pass'] for p in order for i in p.get('inputs', []) if 'pass' in i and i.get('filter') == 'mipmap'}
    tmp = keep or tempfile.mkdtemp(prefix='pinshader-')
    os.makedirs(tmp, exist_ok=True)
    blobs, recs, report = [], [], []
    HEAD, PASS = 220, 88
    off = HEAD + PASS * len(order)
    try:
        for p in order:
            spv, st = compile_pass(sh, d, p, tmp, optimize)
            flags = (PASS_FLAG_LOAD if st['discard'] else 0) | (PASS_FLAG_MIPS if p['name'] in mip_targets else 0)
            size = [0, 0, 0]
            if p['type'] == 'cubemap':
                size = [p.get('size', 256)] * 2 + [0]
            elif p['type'] == 'volume':
                size = list(p.get('size', [32, 32, 32]))
            ins = [(IN_NONE, 0, 0, 0, 0, 0, 0)] * 4
            for i in p.get('inputs', []):
                dim = input_dim(sh, i)
                kind = IN_PASS if 'pass' in i else IN_ASSET
                ins[i['channel']] = (kind, index[i['pass']] if kind == IN_PASS else 0,
                                     FILTERS[i.get('filter', 'linear')], WRAPS[i.get('wrap', 'clamp')],
                                     0 if i.get('vflip', True) in (False, 'false') else 1, dim,
                                     ASSETS[i['asset']][0] if kind == IN_ASSET else 0)
            rec = struct.pack('<24sBBBB3HHII3I', p['name'].encode()[:23], PASS_TYPES[p['type']],
                              'ABCD'.index(p['slot']) if p['type'] == 'buffer' else 0,
                              TARGET_FORMATS[p.get('format', 'rgba16f')] if p['type'] != 'image' else 0, flags,
                              size[0], size[1], size[2], 0, off, len(spv),
                              st['instructions'], st['loops'], st['texture_ops'])
            for i in ins:
                rec += struct.pack('<8B', *i, 0)
            assert len(rec) == PASS
            recs.append(rec)
            blobs.append(spv)
            off += len(spv)
            report.append({'pass': p['name'], 'type': p['type'], 'spv_bytes': len(spv), **st,
                           'mips': bool(flags & PASS_FLAG_MIPS), 'load': bool(flags & PASS_FLAG_LOAD)})
    finally:
        if not keep:
            shutil.rmtree(tmp, ignore_errors=True)
    r, t, mo, wd = sh.get('render', {}), sh.get('time', {}), sh.get('mouse', {}), sh.get('watchdog', {})
    wd_flags = ((WD_FROZEN if wd.get('frozen_s', 0) > 0 else 0) | (WD_NAN if wd.get('nan', True) else 0) |
                (WD_SLOW if wd.get('slow_ms', 0) > 0 else 0))
    min_h = int(wd.get('min_height', max(90, r['height'] // 2))) & ~1
    min_w = (r['width'] * min_h // r['height']) & ~1
    head = struct.pack('<4I4H4B5f3f4f4I64s64s', PSHD_MAGIC, PSHD_VERSION, off, len(order),
                       r['width'], r['height'], min_w, min_h,
                       UPSCALE[r.get('upscale', 'linear')], MOUSE_MODES[mo.get('mode', 'none')],
                       1 if mo.get('button') else 0, wd_flags,
                       float(mo.get('x', 0.5)), float(mo.get('y', 0.5)), float(mo.get('rx', 0.25)),
                       float(mo.get('ry', 0.25)), float(mo.get('period_s', 60)),
                       float(t.get('wrap_s', 3600)), float(t.get('max_delta_s', 1 / 15)), float(t.get('scale', 1)),
                       float(wd.get('frozen_s', 0)), float(wd.get('activity', 0.002)), float(wd.get('reseed_s', 0)),
                       float(wd.get('slow_ms', 0)), int(wd.get('seed_frames', 0)), 0, 0, 0,
                       sh['id'].encode()[:63], sh['title'].encode()[:63])
    assert len(head) == HEAD
    return head + b''.join(recs) + b''.join(blobs), report


# ---------------------------------------------------------------- commands

def check(d, release=False, optimize=False, quiet=False):
    sh = load(d)
    E, W = validate(sh, d, release)
    for w in W:
        print(f'pin shader: warning: {w}', file=sys.stderr)
    if E:
        raise ShaderError('\n'.join(E))
    pshd, report = build_bundle(sh, d, optimize)
    if not quiet:
        f = licence_flags(sh['license']['spdx'])
        print(f'pin shader: {sh["id"]} v{sh["version"]} "{sh["title"]}" by {sh["source"]["author"]}: '
              f'{LICENCES[sh["license"]["spdx"]]}, class {sh["license"]["class"]}, {sh["license"]["status"]}'
              + (', non-commercial (free only)' if f['non_commercial'] else '') + (', share-alike' if f['share_alike'] else ''))
        r = sh['render']
        print(f'  internal {r["width"]}x{r["height"]}, upscale {r.get("upscale", "linear")}, bundle {len(pshd)} bytes')
        for x in report:
            print(f'  {x["pass"]:<12} {x["type"]:<8} spv {x["spv_bytes"]:>6} B  instr {x["instructions"]:>5}  '
                  f'loops {x["loops"]:>2}  tex {x["texture_ops"]:>3}  ext {x["ext_calls"]:>3}'
                  + ('  mips' if x['mips'] else '') + ('  discard' if x['load'] else ''))
        print('pin shader check: OK (every pass compiles and passes spirv-val)')
    return sh, pshd, report


def manifest_for(sh):
    lic, src = sh['license'], sh['source']
    f = licence_flags(lic['spdx'])
    terms = []
    if f['non_commercial']:
        terms.append('non-commercial use only')
    if f['share_alike']:
        terms.append('share-alike: adaptations must carry the same licence')
    line = f'{lic["attribution"]}. Licence: {LICENCES[lic["spdx"]]}' + (f' ({"; ".join(terms)})' if terms else '') + '.'
    m = {
        'id': sh['id'], 'title': sh['title'], 'version': sh['version'],
        'version_name': sh.get('version_name', f'{sh["version"]}.0'),
        'creator': sh.get('creator', {'id': 'pinstant', 'name': 'Pinstant'}),
        'type': 'app', 'category': 'Screen savers', 'suspend': 'none',
        'requires': {'format': FORMAT_ID, 'format_api': FORMAT_API},
        'content': ['shader/shader.pshd'],
        'description': sh['description'].rstrip() + '\n\n' + line,
        'license': lic['spdx'],
        'age_rating': sh.get('age_rating', {'system': 'PEGI', 'value': 3}),
        # Shown by stores and the dashboard: attribution is mandatory under every CC licence,
        # and the NC / SA terms must be visible. "price": "free-only" can never be lifted for
        # a non-commercial licence (pinpkg refuses the package otherwise).
        'license_terms': {
            'attribution': lic['attribution'], 'author': src['author'], 'source_url': src.get('url', ''),
            'retrieved': src.get('retrieved', ''), 'source_header': lic['source_header'],
            'page_label': lic['page_label'], 'class': lic['class'], 'status': lic['status'],
            'non_commercial': f['non_commercial'], 'share_alike': f['share_alike'],
            'attribution_required': f['attribution_required'],
            'price': 'free-only' if f['non_commercial'] else lic.get('price', 'any'),
            'text': 'licenses/' + os.path.basename(lic['text']),
        },
        'links': ([{'type': 'source', 'url': src['url']}] if src.get('url') else []),
        'tags': sh.get('tags', ['shader']),
    }
    # No marker of its own: a shader package is an ordinary package. What keeps an unsettled one out
    # of a store is license_terms.status (pinpub refuses anything but "confirmed"), --release, and
    # "availability": "engine-test".
    if src.get('ai_disclosure'):
        m['license_terms']['ai_disclosure'] = src['ai_disclosure']
    return m


def cmd_package(a):
    d = os.path.abspath(a.dir)
    av = load(d).get('availability', 'release')
    if av != 'release':
        # "availability": "engine-test" = a shader kept to exercise the engine on a PC (too slow for
        # the console, or its licence is not settled). It compiles, checks and renders on the host,
        # but no console package is ever made from it.
        raise ShaderError(f'this shader is marked "availability": "{av}": it is not packaged for the console '
                          '(pin shader check and pin shader bundle still work)')
    sh, pshd, report = check(d, a.release, a.optimize)
    if 'age_rating' not in sh:
        print('pin shader: note: age rating PEGI 3 is the default, not an assessment (set "age_rating" in shader.json)', file=sys.stderr)
    proj = os.path.join(d, 'build', 'project')
    if os.path.isdir(proj):
        shutil.rmtree(proj)
    os.makedirs(os.path.join(proj, 'shader', 'src'))
    with open(os.path.join(proj, 'shader', 'shader.pshd'), 'wb') as f:
        f.write(pshd)
    # The sources travel with the package, unchanged, with their headers (share-alike and
    # attribution need them; so does anyone who wants to rebuild the SPIR-V).
    shutil.copy2(os.path.join(d, 'shader.json'), os.path.join(proj, 'shader', 'shader.json'))
    for p in sh['passes']:
        shutil.copy2(os.path.join(d, p['file']), os.path.join(proj, 'shader', 'src', os.path.basename(p['file'])))
    lic_files = [sh['license']['text']] + [x for x in ('ATTRIBUTION.md',) if os.path.isfile(os.path.join(d, x))]
    media = os.path.join(d, 'media')
    if os.path.isdir(media):
        shutil.copytree(media, os.path.join(proj, 'media'))
    pj = {'manifest': manifest_for(sh),
          'build': {'data': [{'from': 'shader', 'to': 'shader'}], 'licenses': [os.path.basename(x) for x in lic_files]}}
    if sh.get('sdk_min'):
        pj['sdk_min'] = sh['sdk_min']
    for x in lic_files:
        shutil.copy2(os.path.join(d, x), os.path.join(proj, os.path.basename(x)))
    with open(os.path.join(proj, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(pj, f, indent=2, ensure_ascii=False)
        f.write('\n')
    pin = [sys.executable, os.path.join(SDK, 'tools', 'pin.py')]
    sys.stdout.flush()       # keep this tool's lines ahead of pin's when the output is a pipe
    if not os.path.isdir(os.path.join(proj, 'media')):
        subprocess.run(pin + ['art', proj], check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run(pin + ['package', proj])
    if r.returncode:
        raise ShaderError('pin package failed')
    dist = os.path.join(d, 'dist')
    os.makedirs(dist, exist_ok=True)
    name = f'{sh["id"]}-{sh["version"]}.tar.zst'
    shutil.copy2(os.path.join(proj, 'dist', name), os.path.join(dist, name))
    with open(os.path.join(d, 'build', 'report.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(report, f, indent=2)
        f.write('\n')
    print(f'pin shader: dist/{name}')


def cmd_bundle(a):
    sh, pshd, _ = check(os.path.abspath(a.dir), False, a.optimize, quiet=True)
    os.makedirs(os.path.dirname(os.path.abspath(a.output)) or '.', exist_ok=True)
    with open(a.output, 'wb') as f:
        f.write(pshd)


def cmd_new(a):
    d = os.path.abspath(a.dir)
    srcd = os.path.abspath(a.from_shadertoy)
    with open(os.path.join(srcd, 'passes.json'), encoding='utf-8') as f:
        pj = json.load(f)
    info = pj['info']
    os.makedirs(os.path.join(d, 'src'), exist_ok=True)
    outs = {o['id']: p['name'] for p in pj['passes'] for o in p.get('outputs', [])}
    passes, slot = [], 0
    for p in sorted(pj['passes'], key=lambda p: p['name']):
        shutil.copy2(os.path.join(srcd, p['file']), os.path.join(d, 'src', p['file']))
        q = {'name': p['name'], 'type': p['type'], 'file': 'src/' + p['file']}
        if p['type'] == 'buffer':
            m = re.search(r'([A-D])\s*$', p['name'])
            q['slot'] = m.group(1) if m else 'ABCD'[slot]
            slot += 1
        ins = []
        for i in sorted(p.get('inputs', []), key=lambda i: i['channel']):
            e = {'channel': i['channel']}
            sp = i.get('sourcePass') or outs.get(i['id'])
            if sp:
                e['pass'] = sp
            elif i['type'] == 'keyboard':
                e['asset'] = 'keyboard'
            else:
                key = os.path.basename(i.get('filepath', ''))[:8]
                e['asset'] = STOCK_SUBSTITUTES.get(key, 'TODO-choose-an-engine-asset')
                e['substitutes'] = i.get('filepath', '')
            e.update({'filter': i['filter'], 'wrap': i['wrap'], 'vflip': i['vflip'] in (True, 'true')})
            ins.append(e)
        if p['type'] != 'common':
            q['inputs'] = ins
        passes.append(q)
    slug = os.path.basename(d)
    sh = {
        'format': 1, 'id': a.id or f'org.pinstant.shader.{slug}', 'title': info['name'], 'version': 1,
        'description': info.get('description', ''),
        'source': {'author': info['username'], 'url': pj['source'], 'retrieved': a.retrieved or 'TODO',
                   'shadertoy_id': info['id'], 'fork_of': info.get('parentid') or None,
                   'ai_disclosure': info.get('ai_disclosure', 0)},
        'license': {'spdx': 'TODO', 'source_header': 'TODO: quote the licence lines of the source',
                    'page_label': 'TODO', 'class': 'TODO', 'status': 'incomplete',
                    'attribution': f'{info["name"]} by {info["username"]}, {pj["source"]}', 'text': 'LICENSE.txt'},
        'render': {'width': 640, 'height': 360, 'upscale': 'linear'},
        'time': {'wrap_s': 3600, 'max_delta_s': 0.0667},
        'mouse': {'mode': 'none'},
        'watchdog': {'frozen_s': 0, 'reseed_s': 0, 'nan': True, 'slow_ms': 0},
        'passes': passes,
    }
    for x in ('ATTRIBUTION.md',) + tuple(f for f in os.listdir(srcd) if f.startswith('shadertoy-') and f.endswith('.json')):
        if os.path.isfile(os.path.join(srcd, x)):
            shutil.copy2(os.path.join(srcd, x), os.path.join(d, x))
    with open(os.path.join(d, 'shader.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(sh, f, indent=2, ensure_ascii=False)
        f.write('\n')
    print(f'pin shader: wrote {os.path.join(d, "shader.json")}: fill in the licence block (TODO), add LICENSE.txt, '
          'then pin shader check')


def main(argv=None):
    ap = argparse.ArgumentParser(prog='pin shader', description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('new'); p.add_argument('dir'); p.add_argument('--from-shadertoy', required=True)
    p.add_argument('--id'); p.add_argument('--retrieved')
    for name in ('check', 'package'):
        p = sub.add_parser(name); p.add_argument('dir', nargs='?', default='.')
        p.add_argument('--release', action='store_true', help='also require a confirmed licence (store builds)')
        p.add_argument('--optimize', action='store_true', help='run spirv-opt -O on every pass')
    p = sub.add_parser('bundle'); p.add_argument('dir'); p.add_argument('-o', '--output', required=True)
    p.add_argument('--optimize', action='store_true')
    a = ap.parse_args(argv)
    try:
        if a.cmd == 'new':
            cmd_new(a)
        elif a.cmd == 'check':
            check(os.path.abspath(a.dir), a.release, a.optimize)
        elif a.cmd == 'package':
            cmd_package(a)
        else:
            cmd_bundle(a)
    except ShaderError as e:
        print(f'pin shader: {e}', file=sys.stderr)
        sys.exit(1)


if __name__ == '__main__':
    main()
