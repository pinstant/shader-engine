#!/usr/bin/env python3
"""Host checks for the shader engine project. No GPU, no network.

1. src/se_format.h and the SDK's packer describe the same bundle (test/test_format.py).
2. pin.json describes the engine this repository documents.
3. Every shader in shaders/ has its licence block, licence text and (if it is not our own work)
   its attribution file; the non-commercial ones are free-only; nothing that is not settled is
   releasable; the vendored sources are the ones recorded in shaders/SOURCES.json, byte for byte.
4. If glslangValidator and spirv-val are installed: every shader compiles and validates
   (pin shader check).

The rendering tests need a Vulkan GPU: python test/run_tests.py --sdk pinstant-sdk
SPDX-License-Identifier: MIT
"""
import hashlib, json, os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SDK = os.path.join(ROOT, 'pinstant-sdk')
PIN = [sys.executable, os.path.join(SDK, 'tools', 'pin.py')]


def sources():
    out = {}
    for slug in sorted(os.listdir(os.path.join(ROOT, 'shaders'))):
        d = os.path.join(ROOT, 'shaders', slug, 'src')
        if os.path.isdir(d):
            for f in sorted(os.listdir(d)):
                out[f'{slug}/src/{f}'] = hashlib.sha256(open(os.path.join(d, f), 'rb').read()).hexdigest()
    return out


def main():
    rec = os.path.join(ROOT, 'shaders', 'SOURCES.json')
    if sys.argv[1:] == ['--record']:
        json.dump(sources(), open(rec, 'w', newline='\n'), indent=1)
        open(rec, 'a', newline='\n').write('\n')
        return
    assert subprocess.run([sys.executable, os.path.join(ROOT, 'test', 'test_format.py'), SDK]).returncode == 0
    m = json.load(open(os.path.join(ROOT, 'pin.json'), encoding='utf-8'))['manifest']
    assert m['id'] == 'org.pinstant.engine.shader' and m['type'] == 'engine' and m['license'] == 'MIT'
    assert [p['format'] for p in m['provides']] == ['shadertoy']
    assert sources() == json.load(open(rec)), 'a shader source differs from shaders/SOURCES.json (python host/check.py --record after a deliberate change)'
    n = 0
    for slug in sorted(os.listdir(os.path.join(ROOT, 'shaders'))):
        d = os.path.join(ROOT, 'shaders', slug)
        if not os.path.isdir(d):
            continue
        sh = json.load(open(os.path.join(d, 'shader.json'), encoding='utf-8'))
        lic, src = sh['license'], sh['source']
        assert os.path.getsize(os.path.join(d, lic['text'])) > 200, slug
        own = lic['class'] == 'own'
        assert own or (os.path.isfile(os.path.join(d, 'ATTRIBUTION.md')) and src['url'].startswith('https://') and src['retrieved']), slug
        release = sh.get('availability', 'release') == 'release'
        if release:
            assert lic['status'] == 'confirmed', f'{slug}: only a confirmed licence may be packaged'
            assert os.path.isfile(os.path.join(d, 'media', 'card.png')), f'{slug}: no art (python tools/make_art.py)'
        if '-NC' in lic['spdx']:
            assert lic.get('price', 'free-only') == 'free-only', slug
        n += 1
    print(f'check: {n} shaders: licence blocks, texts, attribution and sources in order')
    sdk = os.environ.get('VULKAN_SDK')
    exe = '.exe' if os.name == 'nt' else ''
    have = lambda t: shutil.which(t) or (sdk and any(os.path.isfile(os.path.join(sdk, b, t + exe)) for b in ('Bin', 'bin')))
    if have('glslangValidator') and have('spirv-val'):
        for slug in sorted(os.listdir(os.path.join(ROOT, 'shaders'))):
            if os.path.isdir(os.path.join(ROOT, 'shaders', slug)):
                r = subprocess.run(PIN + ['shader', 'check', os.path.join(ROOT, 'shaders', slug)], capture_output=True, text=True)
                assert r.returncode == 0, f'{slug}:\n{r.stdout}{r.stderr}'
        print(f'check: {n} shaders compile and pass spirv-val')
    else:
        print('check: glslangValidator / spirv-val not installed: shaders not compiled')
    print('check: OK')


if __name__ == '__main__':
    main()
