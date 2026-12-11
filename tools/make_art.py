#!/usr/bin/env python3
"""Store art for the shader packages and the engine, from frames rendered on the host runner.

    python tools/make_art.py --sdk <pinstant-sdk> [slug ...]

For every shader that is packaged for the console ("availability" is not "engine-test") this
renders one frame of the shader itself and cuts the five pictures the platform asks for
(PLATFORM_PLAN.md 4a, the sizes `pin art` makes): card 1280x720, cover 600x900, hero 1920x620,
icon 512x512, logo (the title, transparent, cut to its own edges: at most 1256x120). The pictures are the shader's own output, so
they carry the shader's licence; each package's ATTRIBUTION.md / LICENSE.txt covers them.
The engine's own art is a mosaic of the permissively licensed shaders only.

Size: a shader is some 60 KB, so its pictures may not weigh megabytes. The packaging rules
(pinstant-sdk/docs/packaging.md) fix the format (8-bit PNG) and the exact sizes, so the only
freedom is how the PNG is written: each picture is saved with a palette of as many colours as fit
its byte budget, softened slightly first if even few colours do not fit. A frame of fine noise ends
up visibly flatter than the shader; that is the price of PNG at these sizes. Three shaders whose
frames are smooth gradients showed bands that way, so they get a larger budget and a treatment
(TREAT below) before the palette is made: the dark fine detail is softened, which is where the
bytes went, or a faint ordered dither is added, which hides the steps of a sky.
SPDX-License-Identifier: MIT
"""
import argparse, io, json, os, subprocess, sys, tempfile
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter
PROJ = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST = os.path.join(PROJ, 'host', 'shader-host.exe' if os.name == 'nt' else 'shader-host')
# slug: (frame, internal resolution or None = the package's own). Simulations and pixel-sized
# effects keep the resolution they run at; the rest are resolution-independent and drawn at 1080p.
PICK = {
    'cheap-2d-starfield': (600, None), 'deformation-feedback': (900, '1920x1080'), 'game-of-life': (240, None),
    'glowing-lines': (600, '1920x1080'), 'infinite-chocolate': (600, '1920x1080'), 'multiscale-mip-fluid': (1500, '640x360'),
    'procedural-ocean': (600, '1920x1080'), 'cube-trails': (600, '1920x1080'), 'volume-smoke': (900, '960x540'),
}
ENGINE_MOSAIC = ['infinite-chocolate', 'procedural-ocean', 'deformation-feedback', 'glowing-lines', 'cube-trails', 'volume-smoke']


def cover_crop(im, w, h):
    s = max(w / im.width, h / im.height)
    r = im.resize((max(w, round(im.width * s)), max(h, round(im.height * s))), Image.LANCZOS)
    x, y = (r.width - w) // 2, (r.height - h) // 2
    return r.crop((x, y, x + w, y + h))


def logo(title, font_path):
    im = Image.new('RGBA', (1256, 120), (0, 0, 0, 0))
    size = 84
    while size > 20:
        f = ImageFont.truetype(font_path, size)
        box = ImageDraw.Draw(im).textbbox((0, 0), title, font=f)
        if box[2] - box[0] <= 1236:
            break
        size -= 4
    sh = Image.new('RGBA', im.size, (0, 0, 0, 0))
    ImageDraw.Draw(sh).text((10, (120 - (box[3] - box[1])) // 2 - box[1] + 3), title, font=f, fill=(0, 0, 0, 170))
    im = Image.alpha_composite(im, sh.filter(ImageFilter.GaussianBlur(4)))
    ImageDraw.Draw(im).text((8, (120 - (box[3] - box[1])) // 2 - box[1]), title, font=f, fill=(255, 255, 255, 255))
    return im.crop(im.getchannel('A').getbbox())      # no empty border: the store asks for a logo cut to its edges


# Byte budgets per picture: about 360 KB for the set with the logo.
BUDGET = {'hero': 130000, 'card': 100000, 'cover': 60000, 'icon': 40000}
# Frames of smooth gradients need more, or they band: up to about 950 KB for the set, and a treatment.
#   ('calm', radius, lo, hi): blur by radius where the picture is darker than lo, not at all above hi
#   ('bayer', amplitude): add an 8x8 ordered dither of that amplitude (in 8-bit steps) before the palette
TREAT = {'deformation-feedback': ('calm', 4, 50, 130), 'infinite-chocolate': ('calm', 3, 40, 110), 'procedural-ocean': ('bayer', 4)}
DETAILED = set(TREAT)
BUDGET_DETAILED = {'hero': 420000, 'card': 290000, 'cover': 150000, 'icon': 75000}
STEPS_DETAILED = [(0, 128), (0, 96), (0, 64), (0, 48), (0.6, 64), (0, 32), (1.0, 48), (1.0, 32), (2.0, 32), (2.0, 24), (4.0, 16)]
BAYER = np.array([[0, 32, 8, 40, 2, 34, 10, 42], [48, 16, 56, 24, 50, 18, 58, 26], [12, 44, 4, 36, 14, 46, 6, 38], [60, 28, 52, 20, 62, 30, 54, 22],
                  [3, 35, 11, 43, 1, 33, 9, 41], [51, 19, 59, 27, 49, 17, 57, 25], [15, 47, 7, 39, 13, 45, 5, 37], [63, 31, 55, 23, 61, 29, 53, 21]]) / 64.0 - 0.5


def calm(im, radius, lo, hi):
    lum = np.asarray(im.convert('L').filter(ImageFilter.GaussianBlur(3))).astype(np.float32)
    m = np.clip((lum - lo) / (hi - lo), 0, 1)[..., None]
    a, b = np.asarray(im).astype(np.float32), np.asarray(im.filter(ImageFilter.GaussianBlur(radius))).astype(np.float32)
    return Image.fromarray((a * m + b * (1 - m)).astype(np.uint8))


def bayer(im, amp):
    a = np.asarray(im).astype(np.float32)
    t = np.tile(BAYER, (a.shape[0] // 8 + 1, a.shape[1] // 8 + 1))[:a.shape[0], :a.shape[1], None] * amp
    return Image.fromarray(np.clip(a + t, 0, 255).astype(np.uint8))
STEPS = [(0, 256), (0, 128), (0, 96), (0, 64), (0.6, 96), (0, 48), (0.6, 64), (0, 32), (0.6, 48), (1.0, 48), (1.0, 32), (1.0, 24),
         (2.0, 32), (2.0, 24), (2.0, 16), (3.0, 16), (4.0, 16), (4.0, 12), (6.0, 12), (6.0, 8)]      # (blur radius, colours), best first


def save_small(im, path, budget, treat=None):
    """Write im as a palette PNG no larger than budget; returns (blur, colours, bytes) used."""
    if treat and treat[0] == 'calm':
        im = calm(im, *treat[1:])
    steps = STEPS_DETAILED if treat else STEPS
    for blur, colours in steps:
        src = im.filter(ImageFilter.GaussianBlur(blur)) if blur else im
        q = src.quantize(colours, kmeans=3, dither=Image.Dither.NONE)      # kmeans: a palette fitted to the picture
        if treat and treat[0] == 'bayer':
            q = bayer(src, treat[1]).quantize(colours, palette=q, dither=Image.Dither.NONE)
        b = io.BytesIO()
        # The rules ask for 8-bit PNG, and Pillow writes a 4-bit palette for 16 colours or fewer:
        # a palette padded to 17 entries keeps it at 8 bits per pixel.
        pal = q.getpalette()[:colours * 3]
        q.putpalette(pal + [0] * (max(17, colours) * 3 - len(pal)))
        q.save(b, 'PNG', optimize=True)
        if b.tell() <= budget or (blur, colours) == steps[-1]:
            open(path, 'wb').write(b.getvalue())
            return blur, colours, b.tell()


def art_set(frame, title, font_path, media, budget=BUDGET, treat=None):
    os.makedirs(media, exist_ok=True)
    frame = frame.convert('RGB')
    used = {}
    for key, (w, h) in (('card', (1280, 720)), ('cover', (600, 900)), ('hero', (1920, 620)), ('icon', (512, 512))):
        if key not in budget:
            if os.path.isfile(os.path.join(media, key + '.png')):
                os.remove(os.path.join(media, key + '.png'))
            continue
        used[key] = save_small(cover_crop(frame, w, h), os.path.join(media, key + '.png'), budget[key], treat)
    logo(title, font_path).save(os.path.join(media, 'logo.png'), optimize=True)
    total = sum(v[2] for v in used.values()) + os.path.getsize(os.path.join(media, 'logo.png'))
    return total, used


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sdk', required=True)
    ap.add_argument('slugs', nargs='*')
    a = ap.parse_args()
    font = os.path.join(PROJ, 'tools', 'fonts', 'PlusJakartaSans-Bold.ttf')
    frames = {}
    with tempfile.TemporaryDirectory() as tmp:
        for slug, (frame, internal) in PICK.items():
            d = os.path.join(PROJ, 'shaders', slug)
            sh = json.load(open(os.path.join(d, 'shader.json'), encoding='utf-8'))
            if sh.get('availability', 'release') != 'release':
                continue
            pshd = os.path.join(tmp, slug + '.pshd')
            subprocess.run([sys.executable, os.path.join(a.sdk, 'tools', 'pin.py'), 'shader', 'bundle', d, '-o', pshd], check=True)
            cmd = [HOST, pshd, '--assets', os.path.join(PROJ, 'assets'), '--out', os.path.join(tmp, slug), '--frames', str(frame), '--size', '1920x1080']
            subprocess.run(cmd + (['--internal', internal] if internal else []), check=True, capture_output=True)
            frames[slug] = Image.open(os.path.join(tmp, f'{slug}-{frame}.png')).convert('RGB')
            if not a.slugs or slug in a.slugs:
                total, used = art_set(frames[slug], sh['title'], font, os.path.join(d, 'media'), BUDGET_DETAILED if slug in DETAILED else BUDGET, TREAT.get(slug))
                print(f'art {slug}: {total // 1024} KB  ' + '  '.join(f'{k} {c} colours' + (f', blur {b:g}' if b else '') for k, (b, c, _) in used.items()))
    if not a.slugs or 'engine' in a.slugs:
        mos = Image.new('RGB', (1920, 1080))
        for i, slug in enumerate(ENGINE_MOSAIC):
            mos.paste(cover_crop(frames[slug], 640, 540), ((i % 3) * 640, (i // 3) * 540))
        total, _ = art_set(mos, 'Shader Engine', font, os.path.join(PROJ, 'media'))
        print(f'art engine: {total // 1024} KB')


if __name__ == '__main__':
    main()
