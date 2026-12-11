#!/usr/bin/env python3
"""Run every shader package in shaders/ on the host reference runner and write PNG frames.

    python tools/render_all.py --sdk <pinstant-sdk dir> --out DIR [--frames 0,60,600] [--size 1280x720]

For each shader: pin shader bundle, then host/shader-host with the validation layers on. The
picture is rendered at the package's internal resolution and scaled to --size with the package's
filter, as on the console (a package whose internal resolution is larger keeps its own size).
Writes DIR/<slug>-<frame>.png and DIR/report.json. SPDX-License-Identifier: MIT
"""
import argparse, json, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE)
ap = argparse.ArgumentParser()
ap.add_argument('--sdk', required=True); ap.add_argument('--out', required=True)
ap.add_argument('--frames', default='0,60,600'); ap.add_argument('--size', default='1280x720')
ap.add_argument('only', nargs='*')
a = ap.parse_args()
host = os.path.join(PROJ, 'host', 'shader-host' + ('.exe' if os.name == 'nt' else ''))
os.makedirs(os.path.join(a.out, 'bundles'), exist_ok=True)
report, bad = {}, 0
for slug in sorted(os.listdir(os.path.join(PROJ, 'shaders'))):
    d = os.path.join(PROJ, 'shaders', slug)
    if not os.path.isfile(os.path.join(d, 'shader.json')) or (a.only and slug not in a.only):
        continue
    sh = json.load(open(os.path.join(d, 'shader.json'), encoding='utf-8'))
    pshd = os.path.join(a.out, 'bundles', slug + '.pshd')
    r = subprocess.run([sys.executable, os.path.join(a.sdk, 'tools', 'pin.py'), 'shader', 'bundle', d, '-o', pshd], capture_output=True, text=True)
    if r.returncode:
        print(f'FAIL  {slug}: does not build\n{r.stderr}'); bad += 1; continue
    w, h = (int(x) for x in a.size.split('x'))
    if sh['render']['width'] > w:
        w, h = sh['render']['width'], sh['render']['height']
    r = subprocess.run([host, pshd, '--assets', os.path.join(PROJ, 'assets'), '--out', os.path.join(a.out, slug),
                        '--frames', a.frames, '--size', f'{w}x{h}', '--validate'], capture_output=True, text=True)
    lines = [json.loads(l) for l in r.stdout.splitlines() if l.startswith('{')]
    done = next((l for l in lines if l.get('done')), None)
    ok = r.returncode == 0 and done is not None
    bad += not ok
    report[slug] = {'ok': ok, 'internal': [sh['render']['width'], sh['render']['height']], 'output': [w, h],
                    'frames': [l['png'] for l in lines if 'png' in l], 'done': done, 'log': r.stderr.strip().splitlines()[-6:]}
    print(('ok    ' if ok else 'FAIL  ') + slug + ('' if ok else '\n' + r.stderr[-800:]))
json.dump(report, open(os.path.join(a.out, 'report.json'), 'w'), indent=1)
sys.exit(1 if bad else 0)
