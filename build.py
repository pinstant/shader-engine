#!/usr/bin/env python3
"""Build everything this repository ships.

    python build.py                    the engine package and every releasable shader package
    python build.py --engine           only the engine package
    python build.py --shaders          only the shader packages (needs glslangValidator, spirv-val)
    python build.py --shaders-if-possible   as --shaders, but skip with a note when the tools are missing

Uses the SDK in pinstant-sdk/ (SDK-PIN.json says which commit). Results: dist/*.tar.zst for the
engine and shaders/<name>/dist/*.tar.zst copied to dist/shaders/. Shaders marked
"availability": "engine-test" are not packaged: they are PC tests of the engine only.
SPDX-License-Identifier: MIT
"""
import json, os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.abspath(__file__))
PIN = [sys.executable, os.path.join(ROOT, 'pinstant-sdk', 'tools', 'pin.py')]


def have(tool):
    sdk = os.environ.get('VULKAN_SDK')
    exe = tool + ('.exe' if os.name == 'nt' else '')
    return bool(shutil.which(tool)) or bool(sdk and any(os.path.isfile(os.path.join(sdk, d, exe)) for d in ('Bin', 'bin')))


def main():
    args = set(sys.argv[1:])
    if not args or '--engine' in args:
        subprocess.run(PIN + ['package', ROOT], check=True)
    if not args or args & {'--shaders', '--shaders-if-possible'}:
        if not (have('glslangValidator') and have('spirv-val')):
            if '--shaders-if-possible' in args:
                print('build: glslangValidator / spirv-val not installed: shader packages not built')
                return
            sys.exit('build: shader packages need glslangValidator and spirv-val (LunarG Vulkan SDK, or glslang-tools and spirv-tools)')
        out = os.path.join(ROOT, 'dist', 'shaders')
        os.makedirs(out, exist_ok=True)
        for slug in sorted(os.listdir(os.path.join(ROOT, 'shaders'))):
            d = os.path.join(ROOT, 'shaders', slug)
            if not os.path.isfile(os.path.join(d, 'shader.json')):
                continue
            sh = json.load(open(os.path.join(d, 'shader.json'), encoding='utf-8'))
            if sh.get('availability', 'release') != 'release':
                subprocess.run(PIN + ['shader', 'check', d], check=True, stdout=subprocess.DEVNULL)
                print(f'build: {slug}: engine test only, checked, not packaged')
                continue
            subprocess.run(PIN + ['shader', 'package', d], check=True, stdout=subprocess.DEVNULL)
            name = f'{sh["id"]}-{sh["version"]}.tar.zst'
            shutil.copy2(os.path.join(d, 'dist', name), os.path.join(out, name))
            print(f'build: {slug}: dist/shaders/{name} ({os.path.getsize(os.path.join(out, name))} bytes)')


if __name__ == '__main__':
    main()
