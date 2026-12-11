#!/usr/bin/env python3
"""Rebuild shaders/<slug>/ from the unpacked Shadertoy definitions in ../../<slug>/ (the
shader-savers folder), then apply this project's per-shader settings and licence blocks.
The licence facts were checked by hand against each source (see each ATTRIBUTION.md).

    python tools/import_shaders.py <shader-savers dir> <sdk dir>
"""
import json, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)
SRC, SDK = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
DAY = '2026-12-09'

MIT = '''The MIT License

{copyright}

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
'''
NCSA = '''{title}
{by}

{statement}

Licence: Creative Commons Attribution-NonCommercial-ShareAlike {ver}
Legal code (the licence itself): https://creativecommons.org/licenses/by-nc-sa/{ver_url}/legalcode
Summary:                         https://creativecommons.org/licenses/by-nc-sa/{ver_url}/

You may copy and adapt this work for non-commercial purposes only, you must credit the author
and link to the licence, and anything you make from it must carry the same licence.
This package may not be sold.

The licence is included by its URI, as the licence allows. The full legal code was not on the
build machine when this package was made; add it here if a copy without network access is wanted.
{extra}'''

def cc0():
    return open(os.path.join(PROJ, 'licenses', 'CC0-1.0.txt'), encoding='utf-8').read()

# slug: settings. "from": folder under the shader-savers dir.
S = {
 'cheap-2d-starfield': dict(
    id='org.pinstant.shader.starfield', title='Cheap 2d Starfield', author_name='spalmer',
    lic=dict(spdx='CC0-1.0', cls='A', status='confirmed', page_label='CC0-1.0',
             source_header='CC0 1.0 Universal (CC0 1.0) / To the extent possible under law, the author has waived all copyright and related or neighboring rights to this work.'),
    text=lambda: 'Cheap 2d Starfield, by spalmer\nhttps://www.shadertoy.com/view/4XdXWS\n\n' + cc0(),
    render=dict(width=1280, height=720, upscale='linear'), tags=['shader', 'retro', 'space']),
 'infinite-chocolate': dict(
    id='org.pinstant.shader.infinite-chocolate', title='Falling Into Infinite Chocolate', author_name='rejp',
    lic=dict(spdx='CC0-1.0', cls='A', status='confirmed', page_label='CC0-1.0', source_header='CC0 - Happy Easter'),
    text=lambda: 'Falling Into Infinite Chocolate, by rejp\nhttps://www.shadertoy.com/view/scj3zd\n\n' + cc0(),
    render=dict(width=320, height=180, upscale='linear'), tags=['shader', 'abstract']),
 'flowmap-cyclone': dict(
    id='org.pinstant.shader.flowmap-cyclone', title='Flowmap Topical Cyclone', author_name='Gehtsiegarnixan',
    lic=dict(spdx='MIT', cls='X', status='needs-author-confirmation', page_label='MIT',
             source_header='The MIT License / Copyright © 2022 Gehtsiegarnixan (full MIT text in the source)',
             notes='The arrow-drawing helpers (arrowTileCenterCoord, arrow) are credited in the source to Reima, shadertoy ls2GWG. Checked 2026-12-09: that shader ("2D Vector Field Quiver Plot", by Matthias Reitinger, based on a shader by Morgan McGuire) has page label CC-BY-NC-SA-4.0 and no licence text in its source. So part of this MIT-labelled shader comes from a non-commercial share-alike work, and the MIT statement cannot be relied on for that part until Reima (and McGuire) agree. Not released; it also draws a debug arrow plot over the picture, with no switch to turn it off.'),
    availability='engine-test',
    addendum='## Follow-up, 2026-12-09\n\nThe credited quiver-plot source, https://www.shadertoy.com/view/ls2GWG ("2D Vector Field Quiver Plot", user reima; its header says "2D vector field visualization by Matthias Reitinger", based on a shader by Morgan McGuire), was opened on 2026-12-09. Its page label is **(CC-BY-NC-SA-4.0)** and its source states no licence. The functions `arrowTileCenterCoord` and `arrow` are present there under the same names. This shader\'s MIT statement therefore does not cover those functions without the consent of their authors: **status changed from confirmed to needs-author-confirmation, class X**. The package is marked `"availability": "engine-test"` and is not built for the console.\n',
    text=lambda: MIT.format(copyright='Copyright © 2022 Gehtsiegarnixan'),
    render=dict(width=640, height=360, upscale='linear'), tags=['shader', 'abstract']),
 'deformation-feedback': dict(
    id='org.pinstant.shader.deformation-feedback', title='Deformation Feedback', author_name='Inigo Quilez',
    lic=dict(spdx='MIT', cls='A', status='confirmed', page_label='MIT',
             source_header='The MIT License / Copyright © 2016 Inigo Quilez'),
    text=lambda: MIT.format(copyright='Copyright © 2016 Inigo Quilez'),
    render=dict(width=960, height=540, upscale='linear'), tags=['shader', 'retro', 'demoscene']),
 'game-of-life': dict(
    id='org.pinstant.shader.game-of-life', title='GameOfLife', author_name='Inigo Quilez',
    lic=dict(spdx='MIT', cls='A', status='confirmed', page_label='MIT',
             source_header='The MIT License / Copyright © 2016 Inigo Quilez'),
    text=lambda: MIT.format(copyright='Copyright © 2016 Inigo Quilez'),
    render=dict(width=480, height=270, upscale='nearest'), tags=['shader', 'simulation'],
    # Life settles into still lifes and blinkers: restart when the picture stops changing.
    # The cells are seeded from a hash of the pixel position in frames 0 and 1: seed_frames shifts
    # that position by a different amount in every run, so no two runs are alike. No source edit.
    watchdog=dict(frozen_s=20, activity=0.004, reseed_s=900, nan=True, slow_ms=0, seed_frames=2)),
 'glowing-lines': dict(
    id='org.pinstant.shader.glowing-lines', title='Glowing lines', author_name='Daniel Forsberg',
    lic=dict(spdx='MIT', cls='A', status='confirmed', page_label='MIT',
             source_header='The MIT License / Copyright © 2017 Daniel Forsberg (full MIT text on every pass)'),
    text=lambda: MIT.format(copyright='Copyright © 2017 Daniel Forsberg'),
    render=dict(width=512, height=288, upscale='linear'), tags=['shader', 'abstract']),
 'procedural-ocean': dict(
    id='org.pinstant.shader.procedural-ocean', title='Very fast procedural ocean', author_name='afl_ext',
    lic=dict(spdx='MIT', cls='A', status='confirmed', page_label='MIT', source_header='afl_ext 2017-2024 / MIT License'),
    text=lambda: MIT.format(copyright='Copyright (c) 2017-2024 afl_ext'),
    render=dict(width=192, height=108, upscale='linear'), tags=['shader', 'nature']),
 'caustic-lbm': dict(
    id='org.pinstant.shader.caustic-lbm', title='Caustic LBM', author_name='davidar',
    lic=dict(spdx='MIT', cls='C', status='needs-author-confirmation', page_label='MIT',
             source_header='None by the author. Third-party notices only: "The MIT License, Copyright © 2013 Nikita Miropolskiy" (common, simplex noise) and "The MIT License, Copyright © 2014 Inigo Quilez" (Buffer B, bicubic filter).',
             notes='Page label MIT is the only evidence for the shader as a whole. Buffer A is ndel\'s lattice-Boltzmann code (fork of lsG3zK, not checked) with no licence text. Needs confirmation from davidar and ndel before any store release.'),
    text=lambda: ('Caustic LBM, by davidar\nhttps://www.shadertoy.com/view/fslyWs\n\nThe Shadertoy page labels this shader MIT. The source carries no licence statement by its\nauthor; that label is NOT CONFIRMED (see ATTRIBUTION.md). Do not redistribute this package\nuntil the authors have confirmed the licence.\n\nThird-party parts and their notices, as found in the source:\n\n'
                  + MIT.format(copyright='Copyright © 2013 Nikita Miropolskiy   (common.glsl: simplex noise, https://www.shadertoy.com/view/XsX3zB)\nCopyright © 2014 Inigo Quilez        (buffer-b.glsl: bicubic filter)')),
    # The image pass works in pixels (4 px stencils, a 15 px border, a 100 px zoom): below about
    # 640x360 the picture is no longer the author's.
    render=dict(width=640, height=360, upscale='linear'), tags=['shader', 'simulation', 'water'],
    # Kept off the console (user decision 2026-12-09): estimated far too slow, licence unconfirmed.
    availability='engine-test',
    # Buffer A holds lattice-Boltzmann state read back with nearest filtering only: full floats.
    formats={'Buffer A': 'rgba32f'},
    watchdog=dict(frozen_s=0, reseed_s=1800, nan=True, slow_ms=0)),
 'multiscale-mip-fluid': dict(
    id='org.pinstant.shader.mip-fluid', title='Multiscale MIP Fluid', author_name='Cornus Ammonis',
    lic=dict(spdx='CC-BY-NC-SA-3.0', cls='X', status='confirmed', page_label='MIT',
             source_header='Created by Cornus Ammonis (2019) / Creative Commons Attribution-NonCommercial-ShareAlike 3.0 Unported License.',
             notes='The page label (MIT) contradicts the author\'s header; the header is followed. Accepted for the non-commercial store by the user on 2026-12-09. Embedded MIT snippets: GGX from Noby\'s Goo shader, integer hash © 2017 Inigo Quilez; "Shane\'s bumpmapping section" carries no licence.'),
    text=lambda: NCSA.format(title='Multiscale MIP Fluid', by='Created by Cornus Ammonis (cornusammonis), 2019\nhttps://www.shadertoy.com/view/tsKXR3',
        statement='Source header: "Created by Cornus Ammonis (2019) / Creative Commons Attribution-NonCommercial-ShareAlike 3.0 Unported License."',
        ver='3.0 Unported', ver_url='3.0',
        extra='\nThird-party parts inside common.glsl, with their own notices kept in the source:\n- GGX from Noby\'s Goo shader (https://www.shadertoy.com/view/lllBDM), MIT\n- integer hash, Copyright © 2017 Inigo Quilez, MIT (full text in common.glsl)\n- "Shane\'s bumpmapping section": no licence stated\n\nThe MIT text those parts are under:\n\n'
              + MIT.format(copyright='Copyright © 2017 Inigo Quilez   (common.glsl: integer hash)\nNoby   (common.glsl: GGX, from https://www.shadertoy.com/view/lllBDM)')),
    render=dict(width=256, height=144, upscale='linear'), tags=['shader', 'simulation', 'fluid'],
    watchdog=dict(frozen_s=0, reseed_s=3600, nan=True, slow_ms=0)),
}

def main():
    pin = [sys.executable, os.path.join(SDK, 'tools', 'pin.py'), 'shader']
    for slug, s in S.items():
        d = os.path.join(PROJ, 'shaders', slug)
        if os.path.isdir(d):
            shutil.rmtree(d)
        subprocess.run(pin + ['new', d, '--from-shadertoy', os.path.join(SRC, slug), '--id', s['id'], '--retrieved', DAY],
                       check=True, stdout=subprocess.DEVNULL)
        p = os.path.join(d, 'shader.json')
        sh = json.load(open(p, encoding='utf-8'))
        sh['title'] = s['title']
        if s.get('availability', 'release') == 'release':
            sh['version'] = 2      # the published version: 2 = store art tidied (logo cut to its edges, three cards without bands)
        src = sh['source']
        src['author_name'] = s['author_name']
        who = src['author'] if src['author'].lower() == s['author_name'].lower() else f'{src["author"]} ({s["author_name"]})'
        L = s['lic']
        sh['license'] = {'spdx': L['spdx'], 'class': L['cls'], 'status': L['status'], 'page_label': L['page_label'],
                         'source_header': L['source_header'],
                         'attribution': f'"{s["title"]}" by {who}, {src["url"]}', 'text': 'LICENSE.txt'}
        if L.get('notes'):
            sh['license']['notes'] = L['notes']
        sh['render'] = s['render']
        sh['tags'] = s['tags']
        if 'watchdog' in s:
            sh['watchdog'] = s['watchdog']
        if 'compat' in s:
            sh['compat'] = s['compat']
        if 'availability' in s:
            sh['availability'] = s['availability']
        if 'addendum' in s:
            open(os.path.join(d, 'ATTRIBUTION.md'), 'a', encoding='utf-8', newline='\n').write('\n' + s['addendum'])
        if 'mouse' in s:
            sh['mouse'] = s['mouse']
        for q in sh['passes']:
            if q['name'] in s.get('formats', {}):
                q['format'] = s['formats'][q['name']]
        json.dump(sh, open(p, 'w', encoding='utf-8', newline='\n'), indent=2, ensure_ascii=False)
        open(os.path.join(d, 'LICENSE.txt'), 'w', encoding='utf-8', newline='\n').write(s['text']())
        print('imported', slug)

if __name__ == '__main__':
    main()
