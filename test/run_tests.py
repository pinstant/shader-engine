#!/usr/bin/env python3
"""Engine behaviour tests on the host reference runner (host/shader-host).

Each test is a tiny original shader whose picture says whether the engine did the
right thing (white = yes), packed with `pin shader bundle` and run with the Vulkan
validation layers on. A validation message fails the test.

    python test/run_tests.py --sdk <pinstant-sdk dir> [--out DIR] [-k NAME]

Needs: the built host runner (python host/build.py), glslangValidator + spirv-val,
Pillow. SPDX-License-Identifier: MIT. Copyright (c) 2026 The Pinstant SDK authors.
"""
import argparse, json, os, shutil, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE)
HOST = os.path.join(PROJ, 'host', 'shader-host' + ('.exe' if os.name == 'nt' else ''))
HEAD = '// Engine test shader. SPDX-License-Identifier: MIT. Copyright (c) 2026 The Pinstant SDK authors\n'
WHITE = (255, 255, 255)


def buf(slot, code, inputs=(), **kw):
    return dict(name='Buffer ' + slot, type='buffer', slot=slot, code=code, inputs=list(inputs), **kw)


def img(code, inputs=()):
    return dict(name='Image', type='image', code=code, inputs=list(inputs))


def ch(c, src, filter='nearest', wrap='clamp', **kw):
    return dict(channel=c, filter=filter, wrap=wrap, **({'asset': src[1:]} if src.startswith('@') else {'pass': src}), **kw)


def px(im, x, y):
    return im.getpixel((int(x * (im.width - 1)), int(y * (im.height - 1))))[:3]


def near(a, b, tol=3):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


TESTS = []


def test(name, passes, frames=(0,), check=None, args=(), **settings):
    TESTS.append(dict(name=name, passes=passes, frames=list(frames), check=check, args=list(args), settings=settings))


def all_white(points=((0.1, 0.1), (0.5, 0.5), (0.9, 0.9), (0.9, 0.1), (0.1, 0.9))):
    def f(r):
        for fr, im in r['png'].items():
            for p in points:
                assert near(px(im, *p), WHITE), f'frame {fr} at {p}: {px(im, *p)}, expected white'
    return f


# ---- Shadertoy's read rule and frame-0 contents ----
# A runs before B, C after. In frame f: B must see A's value of this frame, its own and C's of frame f - 1;
# in frame 0 everything it reads from "last frame" must be zero.
test('read-rule-and-frame0', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(float(iFrame) + 1.0); }'),
    buf('B', '''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    float f = float(iFrame);
    float a = texture(iChannel0, uv).r, self = texture(iChannel1, uv).a, c = texture(iChannel2, uv).r;
    float earlier = a == f + 1.0 ? 1.0 : 0.0;                                   // this frame's A
    float own = iFrame == 0 ? (self == 0.0 ? 1.0 : 0.0) : (self == f + 9.0 ? 1.0 : 0.0);    // last frame's B (f - 1 + 10)
    float later = iFrame == 0 ? (c == 0.0 ? 1.0 : 0.0) : (c == f + 99.0 ? 1.0 : 0.0);       // last frame's C (f - 1 + 100)
    o = vec4(earlier, own, later, f + 10.0);
}''', [ch(0, 'Buffer A'), ch(1, 'Buffer B'), ch(2, 'Buffer C')]),
    buf('C', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(float(iFrame) + 100.0); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec4 b = texture(iChannel0, p / iResolution.xy);
    float seen = b.a == float(iFrame) + 10.0 ? 1.0 : 0.0;       // the image pass sees this frame's B
    o = vec4(b.rgb * seen, 1.0);
}''', [ch(0, 'Buffer B')])], frames=(0, 1, 2, 3, 8, 61), check=all_white())

# ---- mip generation: the 1x1 level of a 0/1 checkerboard is its average ----
test('mip-generation', [
    buf('A', '''void mainImage(out vec4 o, in vec2 p) {
    ivec2 i = ivec2(p);
    o = vec4(float((i.x + i.y) & 1), p.x < iResolution.x * 0.5 ? 1.0 : 0.0, float(iFrame & 1), 1.0);
}'''),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    vec3 top = textureLod(iChannel0, uv, 20.0).rgb, base = textureLod(iChannel0, uv, 0.0).rgb;
    o = vec4(uv.x < 0.5 ? vec3(top.rg, 0.0) : vec3(base.rg, 1.0), 1.0);
}''', [ch(0, 'Buffer A', 'mipmap')])], frames=(0, 5),
    check=lambda r: [(_ for _ in ()).throw(AssertionError(f'frame {fr}: top mip level {px(im, 0.2, 0.5)}, expected about (128, 128, 0)'))
                     for fr, im in r['png'].items() if not near(px(im, 0.2, 0.5), (128, 128, 0), 26)] and None)

# without the mipmap filter the same texture has no mips: lod 20 reads level 0
test('no-mips-without-mipmap-filter', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(p.x < iResolution.x * 0.5 ? 1.0 : 0.0); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    o = vec4(vec3(textureLod(iChannel0, p / iResolution.xy, 20.0).r), 1.0);
}''', [ch(0, 'Buffer A', 'linear')])], frames=(3,),
    check=lambda r: None if near(px(r['png'][3], 0.2, 0.5), WHITE) and near(px(r['png'][3], 0.8, 0.5), (0, 0, 0)) else
    (_ for _ in ()).throw(AssertionError('a linear input read a lower mip level')))

# ---- wrap modes ----
test('repeat-and-clamp-wrap', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(p.x / iResolution.x); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    float rep = texture(iChannel0, vec2(1.5, 0.5)).r;     // repeat: the ramp at 0.5
    float cla = texture(iChannel1, vec2(1.5, 0.5)).r;     // clamp: the last texel, about 1
    float neg = texture(iChannel0, vec2(-0.25, 0.5)).r;   // repeat: the ramp at 0.75
    o = vec4(rep, cla, neg, 1.0);
}''', [ch(0, 'Buffer A', 'linear', 'repeat'), ch(1, 'Buffer A', 'linear', 'clamp')])], frames=(2,),
    check=lambda r: None if near(px(r['png'][2], 0.5, 0.5), (128, 255, 191), 3) else
    (_ for _ in ()).throw(AssertionError(f'got {px(r["png"][2], 0.5, 0.5)}, expected (128, 255, 191)')))

# ---- the image pass is the right way up, and so are derivatives ----
test('orientation', [
    img('''void mainImage(out vec4 o, in vec2 p) {
    o = vec4(p.y / iResolution.y, dFdy(p.y) > 0.0 ? 1.0 : 0.0, dFdx(p.x) > 0.0 ? 1.0 : 0.0, 1.0);
}''')], frames=(0,),
    check=lambda r: None if px(r['png'][0], 0.5, 0.02)[0] > 240 and px(r['png'][0], 0.5, 0.98)[0] < 15 and
    px(r['png'][0], 0.5, 0.5)[1:] == (255, 255) else
    (_ for _ in ()).throw(AssertionError('fragCoord.y = 0 is not the bottom row, or a derivative has the wrong sign')))

# a buffer and the image agree on which way is up
test('buffer-orientation', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(p / iResolution.xy, 0.0, 1.0); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    o = vec4(vec3(1.0 - 8.0 * length(texture(iChannel0, uv).xy - uv)), 1.0);
}''', [ch(0, 'Buffer A')])], frames=(1,), check=all_white())

# ---- cubemap pass: the direction a texel is written for is the direction that reads it ----
test('cubemap-pass-directions', [
    dict(name='Cube A', type='cubemap', size=64, inputs=[],
         code='void mainCubemap(out vec4 o, in vec2 p, in vec3 ro, in vec3 rd) { o = vec4(rd, 1.0); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy * 2.0 - 1.0;
    float t = uv.x * 3.14159, s = uv.y * 1.5;
    vec3 d = normalize(vec3(cos(s) * sin(t), sin(s), cos(s) * cos(t)));       // every direction
    vec3 got = normalize(texture(iChannel0, d).xyz);
    o = vec4(vec3(1.0 - 8.0 * length(got - d)), 1.0);
}''', [ch(0, 'Cube A', 'linear')])], frames=(1, 2),
    check=all_white(tuple((x / 10, y / 10) for x in range(1, 10) for y in range(1, 10))))

# ---- volume pass: voxel coordinates, slices, and the read back ----
test('volume-pass-coordinates', [
    dict(name='Volume A', type='volume', size=[32, 16, 24], inputs=[],
         code='void mainVolume(out vec4 v, in vec3 c) { v = vec4(c / iResolution, iResolution.z); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec3 q = vec3(p / iResolution.xy, 0.5 + 0.4 * sin(p.x * 0.1));
    q = clamp(q, vec3(0.5) / iChannelResolution[0], 1.0 - vec3(0.5) / iChannelResolution[0]);
    vec4 v = texture(iChannel0, q);
    float size = iChannelResolution[0] == vec3(32.0, 16.0, 24.0) && v.a == 24.0 ? 1.0 : 0.0;
    o = vec4(vec3(1.0 - 8.0 * length(v.xyz - q)) * size, 1.0);
}''', [ch(0, 'Volume A', 'linear')])], frames=(1, 2), check=all_white())

# ---- engine assets, iChannelResolution, an empty channel ----
test('assets', [
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    float ok = 1.0;
    if (iChannelResolution[0].xy != vec2(1024.0)) ok = 0.0;                    // font atlas
    if (iChannelResolution[1] != vec3(32.0)) ok = 0.0;                         // 3D noise
    if (iChannelResolution[2].xy != vec2(256.0)) ok = 0.0;                     // cube map
    // character c is in column c % 16, row 15 - c / 16 from the bottom: '|' (124) is ink, ' ' (32) is not
    if (texture(iChannel0, (vec2(12.0, 8.0) + 0.5) / 16.0).r < 0.5) ok = 0.0;
    if (texture(iChannel0, (vec2(0.0, 13.0) + 0.5) / 16.0).r > 0.1) ok = 0.0;
    vec3 up = texture(iChannel2, vec3(0.0, 1.0, 0.0)).rgb, down = texture(iChannel2, vec3(0.0, -1.0, 0.0)).rgb;
    if (!(up.b > up.r + 0.2 && down.b < 0.3)) ok = 0.0;                        // sky above, ground below
    float n = texture(iChannel1, vec3(uv, 0.3)).r;
    if (texture(iChannel3, uv) != vec4(0.0)) ok = 0.0;                         // nothing bound: black
    o = vec4(ok, ok, ok * (n >= 0.0 ? 1.0 : 0.0), 1.0);
}''', [ch(0, '@font-atlas', 'linear'), ch(1, '@noise3d-rgba-32', 'linear', 'repeat'), ch(2, '@cubemap-sky', 'linear')])],
    frames=(0,), check=all_white())

test('keyboard-is-all-zero-and-noise-channels', [
    img('''void mainImage(out vec4 o, in vec2 p) {
    float ok = iChannelResolution[0].xy == vec2(256.0, 3.0) ? 1.0 : 0.0;
    for (int k = 0; k < 256; k += 5) for (int row = 0; row < 3; row++)
        if (texelFetch(iChannel0, ivec2(k, row), 0).r != 0.0) ok = 0.0;
    // G is R moved by (37, 17): what value-noise code written for Shadertoy's RGBA noise expects
    ivec2 i = ivec2(p) & 255;
    float g = texelFetch(iChannel1, (i + ivec2(37, 17)) & 255, 0).g, r = texelFetch(iChannel1, i, 0).r;
    o = vec4(ok, g == r ? 1.0 : 0.0, 1.0, 1.0);
}''', [ch(0, '@keyboard'), ch(1, '@noise-rgba-256', 'nearest', 'repeat')])], frames=(0,), check=all_white())

# ---- a discarding buffer keeps what its target held (as on Shadertoy: the picture of two frames ago) ----
test('discard-keeps-target', [
    buf('A', '''void mainImage(out vec4 o, in vec2 p) {
    if (iFrame > 1 && p.x > iResolution.x * 0.5) discard;
    o = vec4(iFrame > 1 ? 0.25 : 1.0);
}'''),
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(texture(iChannel0, p / iResolution.xy).rgb, 1.0); }', [ch(0, 'Buffer A')])],
    frames=(6, 7),
    check=lambda r: [(_ for _ in ()).throw(AssertionError(f'frame {f}: {px(im, 0.25, 0.5)} / {px(im, 0.75, 0.5)}'))
                     for f, im in r['png'].items() if not (near(px(im, 0.25, 0.5), (64, 64, 64)) and near(px(im, 0.75, 0.5), WHITE))] and None)

# ---- rgba32f targets keep what a half float cannot ----
test('rgba32f-target', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(1.0 + 1.0 / 65536.0, 16777215.0, 0.0, 1.0); }', format='rgba32f'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec4 v = texture(iChannel0, p / iResolution.xy);
    o = vec4((v.r - 1.0) * 65536.0, v.g == 16777215.0 ? 1.0 : 0.0, 1.0, 1.0);
}''', [ch(0, 'Buffer A')])], frames=(1,), check=all_white())

test('rgba16f-is-the-default', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = vec4(1.0 + 1.0 / 65536.0, 0.5, 0.0, 1.0); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec4 v = texture(iChannel0, p / iResolution.xy);
    o = vec4(v.r == 1.0 ? 1.0 : 0.0, v.g == 0.5 ? 1.0 : 0.0, 1.0, 1.0);
}''', [ch(0, 'Buffer A')])], frames=(1,), check=all_white())

# ---- uniforms ----
test('date-and-mouse-fixed', [
    img('''void mainImage(out vec4 o, in vec2 p) {
    float date = iDate.x == 2026.0 && iDate.y == 11.0 && iDate.z == 9.0 && iDate.w >= 43200.0 && iDate.w < 43300.0 ? 1.0 : 0.0;
    float mouse = abs(iMouse.x / iResolution.x - 0.25) < 0.001 && abs(iMouse.y / iResolution.y - 0.75) < 0.001 &&
                  iMouse.z < 0.0 && iMouse.w < 0.0 ? 1.0 : 0.0;       // a pointer left where a drag ended
    float misc = iSampleRate == 44100.0 && iChannelTime[0] == iTime && iResolution.z == 1.0 && iFrameRate > 1.0 ? 1.0 : 0.0;
    o = vec4(date, mouse, misc, 1.0);
}''')], frames=(0, 30), check=all_white(), mouse=dict(mode='fixed', x=0.25, y=0.75))

test('no-mouse-by-default', [img('void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(iMouse == vec4(0.0) ? 1.0 : 0.0), 1.0); }')],
     frames=(0, 9), check=all_white())

test('mouse-orbit-moves', [
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(iMouse.xy / iResolution.xy, 0.0, 1.0); }')], frames=(0, 150, 300),
    check=lambda r: None if near(px(r['png'][0], .5, .5), (191, 128, 0), 3) and near(px(r['png'][150], .5, .5), (128, 191, 0), 3)
    and near(px(r['png'][300], .5, .5), (64, 128, 0), 3) else
    (_ for _ in ()).throw(AssertionError(f'{[px(im, .5, .5) for im in r["png"].values()]}')),
    mouse=dict(mode='orbit', x=0.5, y=0.5, rx=0.25, ry=0.25, period_s=10))

# ---- time ----
def check_hitch(r):
    t = {x['frame']: x['iTime'] for x in r['lines'] if 'png' in x}
    assert abs(t[29] - 29 / 60) < 1e-4, t
    assert abs(t[30] - (29 / 60 + 0.0667)) < 1e-3, f'a 5 s hitch moved iTime by {t[30] - t[29]:.4f} s, expected the 0.0667 s clamp'
    assert abs(t[31] - t[30] - 1 / 60) < 1e-4, t
    assert near(px(r['png'][30], .5, .5), WHITE), 'iTimeDelta itself was not clamped'

test('time-delta-clamp', [
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(iTimeDelta <= 0.0668 ? 1.0 : 0.0), 1.0); }')],
    frames=(29, 30, 31), args=['--hitch', '30:5.0'], check=check_hitch)

def check_wrap(r):
    assert 0 <= r['done']['iTime'] < 2.0, f'iTime {r["done"]["iTime"]} did not wrap at 2 s'
    assert r['done']['iFrame'] == 400, 'iFrame must keep counting through an iTime wrap'

test('time-wrap', [img('void mainImage(out vec4 o, in vec2 p) { o = vec4(1.0); }')], frames=(0,), args=['--run', '400'],
     check=check_wrap, time=dict(wrap_s=2, max_delta_s=0.0667))

test('frame0-time-is-zero', [
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(iFrame == 0 ? (iTime == 0.0 ? 1.0 : 0.0) : (iTime > 0.0 ? 1.0 : 0.0)), 1.0); }')],
    frames=(0, 1, 2), check=all_white())

# ---- watchdog ----
def reseeds(kind, lo=1, hi=99):
    def f(r):
        n = r['done']['reseed_' + kind]
        assert lo <= n <= hi, f'{n} {kind} restarts, expected {lo}..{hi} ({r["done"]})'
    return f

NAN_BUF = '''void mainImage(out vec4 o, in vec2 p) {
    float v = texture(iChannel0, p / iResolution.xy).r + 0.001;
    if (iFrame == 200 && p.x < 3.0 && p.y < 3.0) v = %s;       // one bad corner, which then spreads
    o = vec4(v + 0.0 * texture(iChannel0, (p - 1.0) / iResolution.xy).r);
}'''
SHOW = 'void mainImage(out vec4 o, in vec2 p) { o = vec4(fract(texture(iChannel0, p / iResolution.xy).rgb * 7.0 + iTime), 1.0); }'
test('watchdog-nan', [buf('A', NAN_BUF % 'uintBitsToFloat(0x7fc00000u)', [ch(0, 'Buffer A')]), img(SHOW, [ch(0, 'Buffer A')])],
     frames=(0,), args=['--run', '330'], check=reseeds('nan', 1, 1))
test('watchdog-inf', [buf('A', NAN_BUF % 'uintBitsToFloat(0x7f800000u)', [ch(0, 'Buffer A')]), img(SHOW, [ch(0, 'Buffer A')])],
     frames=(0,), args=['--run', '330'], check=reseeds('nan', 1, 1))
test('watchdog-nan-off', [buf('A', NAN_BUF % 'uintBitsToFloat(0x7fc00000u)', [ch(0, 'Buffer A')]), img(SHOW, [ch(0, 'Buffer A')])],
     frames=(0,), args=['--run', '330'], check=reseeds('nan', 0, 0), watchdog=dict(nan=False))

def check_frozen(r):
    reseeds('frozen', 2, 4)(r)
    assert px(r['png'][1250], .5, .5)[1] == 255, 'no picture after the restart'

# moves for 3 s, then stops: with frozen_s = 3 the engine restarts it about every 6.5 s
test('watchdog-frozen', [
    img('void mainImage(out vec4 o, in vec2 p) { float t = min(iTime, 3.0); o = vec4(fract(p.x / iResolution.x + t), 1.0, 0.0, 1.0); }')],
    frames=(1250,), args=['--run', '1300'], check=check_frozen, watchdog=dict(frozen_s=3, activity=0.01))
# a picture that only flips between two states every frame is also stuck (a blinker field in Life)
test('watchdog-frozen-blinker', [
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(float((int(p.x) / 8 + iFrame) & 1)), 1.0); }')],
    frames=(0,), args=['--run', '900'], check=reseeds('frozen', 1, 4), watchdog=dict(frozen_s=3, activity=0.01))
test('watchdog-moving-picture-is-left-alone', [
    img('void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(fract(p.x / iResolution.x + iTime * 0.37)), 1.0); }')],
    frames=(0,), args=['--run', '1300'], check=reseeds('frozen', 0, 0), watchdog=dict(frozen_s=3, activity=0.01))
test('watchdog-reseed-timer', [
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { o = texture(iChannel0, p / iResolution.xy) + 1.0; }', [ch(0, 'Buffer A')]),
    img('''void mainImage(out vec4 o, in vec2 p) {
    float n = texture(iChannel0, p / iResolution.xy).r;          // frames since the buffers were cleared
    o = vec4(vec3(n == float(iFrame) + 1.0 ? 1.0 : 0.0), 1.0);
}''', [ch(0, 'Buffer A')])], frames=(100, 400, 650), args=['--run', '700'],
    check=lambda r: (reseeds('timer', 2, 2)(r), all_white()(r)) and None, watchdog=dict(reseed_s=4))

SEED_BUF = '''void mainImage(out vec4 o, in vec2 p) {
    o = texelFetch(iChannel0, ivec2(gl_FragCoord.xy), 0);
    if (iFrame < 2) o = vec4(step(0.5, fract(sin(p.x * 13.0 + fract(sin(p.y * 71.1) * 138.5)) * 138.5)));   // seeded from the position
}'''
SEED_IMG = 'void mainImage(out vec4 o, in vec2 p) { o = vec4(texture(iChannel0, p / iResolution.xy).rgb, 1.0); }'
def check_seed(vary):
    def f(r):
        import numpy as np
        reseeds('timer', 2, 2)(r)
        a, b, c = (np.asarray(r['png'][k]).astype(int) for k in (100, 400, 650))
        assert 0.2 < (a > 128).mean() < 0.8, 'the seed pattern is missing'
        d1, d2 = (a != b).mean(), (b != c).mean()
        if vary:
            assert d1 > 0.2 and d2 > 0.2, f'runs should start from different patterns: {d1:.3f} {d2:.3f}'
        else:
            assert d1 == 0 and d2 == 0, f'runs should be identical without seed_frames: {d1:.3f} {d2:.3f}'
    return f
test('seed-varies-per-run', [buf('A', SEED_BUF, [ch(0, 'Buffer A')]), img(SEED_IMG, [ch(0, 'Buffer A')])],
     frames=(100, 400, 650), args=['--run', '700'], check=check_seed(True), watchdog=dict(reseed_s=4, seed_frames=2))
test('seed-fixed-by-default', [buf('A', SEED_BUF, [ch(0, 'Buffer A')]), img(SEED_IMG, [ch(0, 'Buffer A')])],
     frames=(100, 400, 650), args=['--run', '700'], check=check_seed(False), watchdog=dict(reseed_s=4))

def check_slow(r):
    d = r['done']
    assert d['resizes'] >= 1 and d['internal'] == [160, 90], f'expected a drop to 160x90: {d}'
    assert d['output'] == [640, 360]

# frames that take 100 ms against a 50 ms limit: the internal resolution steps down to the floor and stays
test('slow-frame-guard', [img('void mainImage(out vec4 o, in vec2 p) { o = vec4(p / iResolution.xy, 0.0, 1.0); }')],
     frames=(0,), args=['--run', '400', '--dt', '0.1', '--size', '640x360'], check=check_slow,
     watchdog=dict(slow_ms=50, min_height=90), render=dict(width=320, height=180))

# ---- upscale filter ----
CHECKER = 'void mainImage(out vec4 o, in vec2 p) { o = vec4(vec3(float((int(p.x) + int(p.y)) & 1)), 1.0); }'
def check_levels(only_bw):
    def f(r):
        im = r['png'][0]
        vals = {im.getpixel((x, y))[0] for x in range(40, 90) for y in range(40, 90)}
        mid = [v for v in vals if 8 < v < 247]
        assert (not mid) == only_bw, f'grey levels in the upscaled picture: {sorted(vals)[:12]}'
    return f
test('upscale-nearest', [img(CHECKER)], frames=(0,), args=['--size', '480x270'], check=check_levels(True),
     render=dict(width=160, height=90, upscale='nearest'))
test('upscale-linear', [img(CHECKER)], frames=(0,), args=['--size', '480x270'], check=check_levels(False),
     render=dict(width=160, height=90, upscale='linear'))

# ---- Common is in front of every pass; a pass that writes nothing stores zero ----
test('common-and-default-output', [
    dict(name='Common', type='common', code='#define SEVEN 7.0\nfloat twice(float x) { return x * 2.0; }'),
    buf('A', 'void mainImage(out vec4 o, in vec2 p) { if (p.x > iResolution.x * 0.5) return; o = vec4(twice(SEVEN)); }'),
    img('''void mainImage(out vec4 o, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    float v = texture(iChannel0, uv).r;
    o = vec4(vec3(uv.x < 0.5 ? (v == twice(SEVEN) ? 1.0 : 0.0) : (v == 0.0 ? 1.0 : 0.0)), 1.0);
}''', [ch(0, 'Buffer A')])], frames=(1,), check=all_white(((0.2, 0.5), (0.8, 0.5))))


def run(t, sdk, out, validate=True):
    d = os.path.join(out, t['name'])
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(os.path.join(d, 'src'))
    passes = []
    for p in t['passes']:
        q = {k: v for k, v in p.items() if k != 'code'}
        q['file'] = 'src/' + p['name'].lower().replace(' ', '-') + '.glsl'
        with open(os.path.join(d, q['file']), 'w', newline='\n') as f:
            f.write(HEAD + p['code'] + '\n')
        passes.append(q)
    s = t['settings']
    sh = {'format': 1, 'id': 'org.pinstant.shadertest.' + t['name'], 'title': t['name'], 'version': 1, 'description': 'engine test',
          'source': {'author': 'The Pinstant SDK authors'},
          'license': {'spdx': 'MIT', 'class': 'own', 'status': 'confirmed', 'page_label': '', 'source_header': 'MIT',
                      'attribution': 'engine test by The Pinstant SDK authors', 'text': 'LICENSE.txt'},
          'render': s.get('render', {'width': 256, 'height': 144, 'upscale': 'linear'}),
          'time': s.get('time', {}), 'mouse': s.get('mouse', {'mode': 'none'}),
          'watchdog': s.get('watchdog', {}), 'passes': passes}
    json.dump(sh, open(os.path.join(d, 'shader.json'), 'w'), indent=1)
    shutil.copy(os.path.join(PROJ, 'LICENSE'), os.path.join(d, 'LICENSE.txt'))
    pshd = os.path.join(d, 'shader.pshd')
    r = subprocess.run([sys.executable, os.path.join(sdk, 'tools', 'pin.py'), 'shader', 'bundle', d, '-o', pshd], capture_output=True, text=True)
    if r.returncode:
        raise AssertionError('does not build:\n' + r.stdout + r.stderr)
    cmd = [HOST, pshd, '--assets', os.path.join(PROJ, 'assets'), '--out', os.path.join(d, 'frame'),
           '--frames', ','.join(str(f) for f in t['frames'])] + t['args'] + (['--validate'] if validate else [])
    r = subprocess.run(cmd, capture_output=True, text=True)
    lines = [json.loads(l) for l in r.stdout.splitlines() if l.startswith('{')]
    done = next((l for l in lines if l.get('done')), None)
    if r.returncode or not done:
        raise AssertionError(f'host runner exit {r.returncode}:\n{r.stderr[-1500:]}')
    from PIL import Image
    res = {'lines': lines, 'done': done, 'log': r.stderr, 'png': {l['frame']: Image.open(l['png']).convert('RGB') for l in lines if 'png' in l}}
    if t['check']:
        t['check'](res)
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sdk', required=True)
    ap.add_argument('--out', default=os.path.join(PROJ, 'build', 'test'))
    ap.add_argument('-k', default='')
    ap.add_argument('--no-validate', action='store_true')
    a = ap.parse_args()
    if not os.path.isfile(HOST):
        sys.exit('test: build the host runner first: python host/build.py')
    bad = 0
    for t in TESTS:
        if a.k not in t['name']:
            continue
        try:
            run(t, os.path.abspath(a.sdk), os.path.abspath(a.out), not a.no_validate)
            print(f'ok    {t["name"]}')
        except AssertionError as e:
            bad += 1
            print(f'FAIL  {t["name"]}: {e}')
    n = sum(1 for t in TESTS if a.k in t['name'])
    print(f'{n - bad} of {n} passed')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
