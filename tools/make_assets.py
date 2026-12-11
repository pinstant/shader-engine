#!/usr/bin/env python3
"""Generate the engine's own textures into assets/*.pstx (committed).

Shadertoy's stock inputs are not redistributed. Every picture here is made from
scratch by this script from seeded random numbers and maths, so the result is
reproducible and belongs to this project (MIT, like the rest of the engine).
The font atlas is drawn from Plus Jakarta Sans (SIL OFL 1.1, licenses/
PlusJakartaSans-OFL.txt), the SDK's UI font.

    python tools/make_assets.py [--font PATH/PlusJakartaSans-Bold.ttf] [--preview DIR]

Needs numpy and Pillow. File format: src/se_format.h (struct pstx_header).

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse, os, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE)
OUT = os.path.join(PROJ, 'assets')
DIM_2D, DIM_CUBE, DIM_3D = 0, 1, 2
PREVIEW = None


def u8(a):
    return np.clip(np.rint(a * 255.0), 0, 255).astype(np.uint8)


def mips_2d(img):                       # img: (h, w, 4) float
    out = [img]
    while out[-1].shape[0] > 1 or out[-1].shape[1] > 1:
        a = out[-1]
        h, w = max(1, a.shape[0] // 2), max(1, a.shape[1] // 2)
        a = a[:h * 2 if a.shape[0] > 1 else 1, :w * 2 if a.shape[1] > 1 else 1]
        if a.shape[0] > 1:
            a = (a[0::2] + a[1::2]) / 2
        if a.shape[1] > 1:
            a = (a[:, 0::2] + a[:, 1::2]) / 2
        out.append(a)
    return out


def write(name, dim, w, h, d, levels):
    """levels: list of uint8 arrays, each already in file order."""
    blob = struct.pack('<8I', 0x58545350, 1, dim, w, h, d, len(levels), 0) + b''.join(l.tobytes() for l in levels)
    with open(os.path.join(OUT, name + '.pstx'), 'wb') as f:
        f.write(blob)
    print(f'{name}.pstx  {len(blob)} bytes  {w}x{h}' + (f'x{d}' if dim == DIM_3D else ' cube' if dim == DIM_CUBE else '') + f', {len(levels)} levels')


def write_2d(name, img_top_first):
    """img: (h, w, 4) float 0..1, row 0 = the top of the picture. The file stores the bottom row first."""
    if PREVIEW:
        from PIL import Image
        Image.fromarray(u8(img_top_first)[..., :3]).save(os.path.join(PREVIEW, name + '.png'))
    img = img_top_first[::-1]
    write(name, DIM_2D, img.shape[1], img.shape[0], 1, [u8(m) for m in mips_2d(img)])


def spectral(rng, n, power, channels=1):
    """Tileable noise with a 1/f^power spectrum, each channel scaled to 0..1."""
    fy = np.fft.fftfreq(n)[:, None]; fx = np.fft.fftfreq(n)[None, :]
    f = np.sqrt(fx * fx + fy * fy); f[0, 0] = 1
    out = []
    for _ in range(channels):
        spec = np.fft.fft2(rng.standard_normal((n, n))) / f ** power
        spec[0, 0] = 0
        a = np.real(np.fft.ifft2(spec))
        out.append((a - a.min()) / (a.max() - a.min()))
    return np.stack(out, -1)


def white_rgba(rng, n):
    """Uniform noise. G and A are R and B moved by (37, 17) texels: value-noise code written for
    Shadertoy's RGBA noise reads two lattice layers with one fetch and expects that relation."""
    r, b = rng.random((n, n)), rng.random((n, n))
    g = np.roll(r, (-17, 37), (0, 1)); a = np.roll(b, (-17, 37), (0, 1))      # rows are stored bottom first
    return np.stack([r, g, b, a], -1)


def blue_noise(rng, n, channels=4, rounds=6):
    """White noise pushed towards a blue spectrum: high-pass, then put the uniform histogram back, a few times."""
    fy = np.fft.fftfreq(n)[:, None]; fx = np.fft.fftfreq(n)[None, :]
    hp = 1 - np.exp(-(fx * fx + fy * fy) / (2 * 0.12 ** 2))
    out = []
    for _ in range(channels):
        a = rng.random((n, n))
        for _ in range(rounds):
            a = np.real(np.fft.ifft2(np.fft.fft2(a) * hp))
            rank = np.empty(n * n); rank[np.argsort(a, axis=None)] = np.arange(n * n)
            a = (rank / (n * n - 1)).reshape(n, n)
        out.append(a)
    return np.stack(out, -1)


def palette(t, a, b, c, d):
    return np.clip(np.array(a) + np.array(b) * np.cos(6.28318 * (np.array(c) * t[..., None] + np.array(d))), 0, 1)


def abstract(rng, n=512):
    """Colourful, soft, tileable: warped low-frequency noise through a cosine palette."""
    base = spectral(rng, n, 2.2, 3)
    yy, xx = np.mgrid[0:n, 0:n]
    sx = (xx + (base[..., 0] - 0.5) * n * 0.35).astype(int) % n
    sy = (yy + (base[..., 1] - 0.5) * n * 0.35).astype(int) % n
    t = spectral(rng, n, 1.8)[..., 0][sy, sx] * 2.0 + base[..., 2]
    rgb = palette(t, (0.5, 0.5, 0.5), (0.5, 0.5, 0.5), (1.0, 0.9, 0.8), (0.00, 0.18, 0.42))
    rgb = rgb * (0.75 + 0.25 * spectral(rng, n, 1.2))
    return np.concatenate([np.clip(rgb, 0, 1), np.ones((n, n, 1))], -1)


def organic(rng, n=512):
    """Earthy, veined, tileable: ridged noise, like stone or bark."""
    a = spectral(rng, n, 1.7)[..., 0]; b = spectral(rng, n, 1.3)[..., 0]
    ridge = 1 - np.abs(np.sin((a * 9 + b * 2.5) * 3.14159))
    v = np.clip(0.25 + 0.55 * ridge ** 1.5 + 0.2 * b, 0, 1)
    rgb = v[..., None] * np.array([0.62, 0.50, 0.38]) + (1 - v[..., None]) * np.array([0.20, 0.15, 0.11])
    rgb += (spectral(rng, n, 0.6) - 0.5) * 0.08
    return np.concatenate([np.clip(rgb, 0, 1), np.ones((n, n, 1))], -1)


def font_atlas(path, n=1024):
    """16 x 16 cells of 64 px; character c sits in column c % 16, row c // 16 counted from the top.
    R = coverage, A = signed distance (0.5 at the edge, more inside), G and B = the distance's gradient."""
    from PIL import Image, ImageDraw, ImageFont
    cell = n // 16
    img = Image.new('L', (n, n), 0)
    dr = ImageDraw.Draw(img)
    font = ImageFont.truetype(path, int(cell * 0.72))
    for c in range(32, 127):
        dr.text(((c % 16) * cell + cell / 2, (c // 16) * cell + cell * 0.47), chr(c), font=font, fill=255, anchor='mm')
    cov = np.asarray(img, dtype=np.float64) / 255
    inside = cov > 0.5
    try:
        from scipy.ndimage import distance_transform_edt as edt
        dist = edt(inside) - edt(~inside)
    except ImportError:                 # limited-radius search: slower, same picture within the radius
        R = 10
        dist = np.full(inside.shape, float(R)); dout = np.full(inside.shape, float(R))
        for dy in range(-R, R + 1):
            for dx in range(-R, R + 1):
                l = (dx * dx + dy * dy) ** 0.5
                sh = np.roll(inside, (dy, dx), (0, 1))
                dout = np.where(sh, np.minimum(dout, l), dout)
                dist = np.where(~sh, np.minimum(dist, l), dist)
        dist = np.where(inside, dist, -dout)
    sd = np.clip(0.5 + dist / 16.0, 0, 1)
    gy, gx = np.gradient(sd)
    return np.stack([cov, np.clip(0.5 + gx * 4, 0, 1), np.clip(0.5 - gy * 4, 0, 1), sd], -1)


def sky_dir(d):
    """An original procedural sky: horizon haze, zenith blue, a sun, soft cloud bands, dark ground. d: (..., 3) unit."""
    y = d[..., 1]
    sun = np.array([0.45, 0.42, -0.79]); sun = sun / np.linalg.norm(sun)
    mu = np.clip(d @ sun, -1, 1)
    up = np.clip(y, 0, 1)[..., None]
    sky = np.array([0.72, 0.80, 0.90]) * (1 - up) ** 3 + np.array([0.16, 0.36, 0.72]) * (1 - (1 - up) ** 3)
    bands = 0.5 + 0.5 * np.sin(d[..., 0] * 7 + np.sin(d[..., 2] * 5) * 2 + y * 11)
    sky = sky + (np.clip(bands - 0.55, 0, 1) * np.clip(y * 3, 0, 1) * 0.35)[..., None]
    sky = sky + (np.clip(mu, 0, 1) ** 350)[..., None] * np.array([1.0, 0.95, 0.8]) * 4 + (np.clip(mu, 0, 1) ** 8)[..., None] * np.array([0.35, 0.25, 0.12])
    ground = np.array([0.19, 0.17, 0.15]) * (0.6 + 0.4 * np.clip(-y, 0, 1))[..., None]
    k = np.clip(y * 40 + 0.5, 0, 1)[..., None]
    return np.clip(sky * k + ground * (1 - k), 0, 1)


def cubemap(n=256):
    levels, size = [], n
    while size >= 1:
        t = (np.arange(size) + 0.5) / size * 2 - 1
        s, tt = np.meshgrid(t, t)        # s across, t down the stored rows (Vulkan's face layout)
        one = np.ones_like(s)
        faces = [np.stack(v, -1) for v in ((one, -tt, -s), (-one, -tt, s), (s, one, tt), (s, -one, -tt), (s, -tt, one), (-s, -tt, -one))]
        lvl = []
        for f in faces:
            d = f / np.linalg.norm(f, axis=-1, keepdims=True)
            lvl.append(np.concatenate([sky_dir(d), np.ones(d.shape[:-1] + (1,))], -1))
        levels.append(u8(np.stack(lvl)))
        size //= 2
    if PREVIEW:
        from PIL import Image
        Image.fromarray(np.concatenate(list(levels[0][..., :3]), 1)).save(os.path.join(PREVIEW, 'cubemap-sky.png'))
    write('cubemap-sky', DIM_CUBE, n, n, 1, levels)


def volume(name, vol):                  # vol: (d, h, w, 4) float
    levels = [vol]
    while levels[-1].shape[0] > 1:
        a = levels[-1]
        levels.append((a[0::2, 0::2, 0::2] + a[1::2, 0::2, 0::2] + a[0::2, 1::2, 0::2] + a[1::2, 1::2, 0::2] +
                       a[0::2, 0::2, 1::2] + a[1::2, 0::2, 1::2] + a[0::2, 1::2, 1::2] + a[1::2, 1::2, 1::2]) / 8)
    n = vol.shape[0]
    write(name, DIM_3D, n, n, n, [u8(l) for l in levels])


def main():
    global PREVIEW
    ap = argparse.ArgumentParser()
    ap.add_argument('--font', default=os.path.join(PROJ, 'tools', 'fonts', 'PlusJakartaSans-Bold.ttf'))
    ap.add_argument('--preview', help='also write PNG previews of the 2D pictures here')
    a = ap.parse_args()
    PREVIEW = a.preview
    if PREVIEW:
        os.makedirs(PREVIEW, exist_ok=True)
    os.makedirs(OUT, exist_ok=True)
    rng = np.random.default_rng(0x50494E53)      # one seed: the files are reproducible
    write_2d('noise-rgba-256', white_rgba(rng, 256))
    write_2d('noise-rgba-64', white_rgba(rng, 64))
    g = rng.random((256, 256))
    write_2d('noise-grey-256', np.stack([g, g, g, np.ones_like(g)], -1))
    # A 1024x1024 blue noise was made here and never used by a shader (5.6 MB). blue_noise() stays
    # for the day one is needed, at the size that shader needs. The draw keeps the files below
    # byte for byte what they were.
    rng.random((4, 1024, 1024))
    write_2d('texture-abstract', abstract(rng))
    write_2d('texture-organic', organic(rng))
    write_2d('font-atlas', font_atlas(a.font))
    volume('noise3d-rgba-32', rng.random((32, 32, 32, 4)))
    g = rng.random((32, 32, 32))
    volume('noise3d-grey-32', np.stack([g, g, g, np.ones_like(g)], -1))
    cubemap()


if __name__ == '__main__':
    main()
