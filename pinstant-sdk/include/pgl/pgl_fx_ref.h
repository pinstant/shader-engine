/*
 * pgl/pgl_fx_ref.h - the pgl effect programs in plain C: what each fragment
 * program of <pgl/pgl_fx.h> computes for one pixel. For software back-ends
 * (host previews) and tests. Not used on the console.
 *
 * Each function is a line-by-line twin of tools/shaders/fx/shaders/<name>.frag:
 * same inputs (v_uv, v_col, the parameter floats, the textures), same
 * arithmetic, same order. Change one, change the other;
 * tests/tools/test_pgl_fx.py runs both on the same inputs and compares.
 * What differs from the GPU: texture filtering here is exact bilinear in
 * float (the GPU filters with 8-bit weights), and there is no mip selection
 * (the effect textures have one level).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PGL_PGL_FX_REF_H
#define PGL_PGL_FX_REF_H

#include <math.h>
#include <stdint.h>

struct pgl_fx_ref_tex {
    const uint8_t *rgba;        /* row-major, 4 bytes per texel, R first */
    int w, h;
    int repeat;                 /* 1 = GL_REPEAT, 0 = clamp to edge */
};

static inline float pgl_fx_ref_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Bilinear lookup; out = r, g, b, a in 0..1. Texel centres at (i + 0.5) / size. */
static inline void pgl_fx_ref_sample(const struct pgl_fx_ref_tex *t, float u, float v, float out[4])
{
    float x = u * (float)t->w - 0.5f, y = v * (float)t->h - 0.5f;
    float fx0 = floorf(x), fy0 = floorf(y);
    float ax = x - fx0, ay = y - fy0;
    int x0 = (int)fx0, y0 = (int)fy0, x1 = x0 + 1, y1 = y0 + 1;
    if (t->repeat) {
        x0 %= t->w; if (x0 < 0) x0 += t->w;
        x1 %= t->w; if (x1 < 0) x1 += t->w;
        y0 %= t->h; if (y0 < 0) y0 += t->h;
        y1 %= t->h; if (y1 < 0) y1 += t->h;
    } else {
        x0 = x0 < 0 ? 0 : x0 >= t->w ? t->w - 1 : x0;
        x1 = x1 < 0 ? 0 : x1 >= t->w ? t->w - 1 : x1;
        y0 = y0 < 0 ? 0 : y0 >= t->h ? t->h - 1 : y0;
        y1 = y1 < 0 ? 0 : y1 >= t->h ? t->h - 1 : y1;
    }
    const uint8_t *p00 = t->rgba + 4 * ((size_t)y0 * (size_t)t->w + (size_t)x0);
    const uint8_t *p10 = t->rgba + 4 * ((size_t)y0 * (size_t)t->w + (size_t)x1);
    const uint8_t *p01 = t->rgba + 4 * ((size_t)y1 * (size_t)t->w + (size_t)x0);
    const uint8_t *p11 = t->rgba + 4 * ((size_t)y1 * (size_t)t->w + (size_t)x1);
    for (int c = 0; c < 4; c++) {
        float a = (float)p00[c] + ((float)p10[c] - (float)p00[c]) * ax;
        float b = (float)p01[c] + ((float)p11[c] - (float)p01[c]) * ax;
        out[c] = (a + (b - a) * ay) * (1.0f / 255.0f);
    }
}

/* PGL_FX_PORTAL (portal.frag). p: 32 floats from pgl_fx_portal_pack. */
static inline void pgl_fx_ref_portal(const float *p, const struct pgl_fx_ref_tex *tex,
                                     const float uv[2], const float col[4], float o[4])
{
    const float *pa = p, *pb = p + 4, *pc = p + 8, *pd = p + 12, *pe = p + 16, *pf = p + 20, *pg = p + 24, *ph = p + 28;
    float u = uv[0], d = uv[1];
    float dd = d > 0.0f ? d : 0.0f;
    float s[4];

    pgl_fx_ref_sample(tex, u * pa[0] + pb[0], pb[1], s);
    float reachN = s[0];
    pgl_fx_ref_sample(tex, u * pa[1] + pb[2], dd * pa[3] + pb[3], s);
    float warpx = s[1] - 0.5f, warpy = s[2] - 0.5f;
    float shear = dd * pd[0];
    pgl_fx_ref_sample(tex, u * pa[1] + shear * 0.55f + warpx * 0.30f + pc[0],
                      dd * pd[1] + warpy * 0.35f + pc[1], s);
    float f1 = s[0];
    pgl_fx_ref_sample(tex, u * pa[2] - shear * 0.35f + warpy * 0.40f + pc[2],
                      dd * pd[2] - warpx * 0.30f + pc[3], s);
    float f2 = s[3];
    float smoke = f1 * 0.60f + f2 * 0.40f;
    float strand = pgl_fx_ref_clamp(1.0f - fabsf(f1 - f2) * 3.2f, 0.0f, 1.0f);
    strand *= strand;

    float pulse = 0.5f + 0.5f * cosf(6.2831853f * (u - pd[3]));
    pulse = pulse * pulse * pulse;

    float reach = pe[0] * (0.30f + 2.1f * reachN * reachN + 0.45f * pulse + 2.5f * col[0] + pe[2]);
    float env = expf(-dd / reach);
    float x = (env - (1.0f - smoke) * (0.62f + pe[1]) * (1.0f - env * 0.5f)) * (1.0f / 0.55f);
    x = pgl_fx_ref_clamp(x, 0.0f, 1.0f);
    float dens = x * x * (3.0f - 2.0f * x);
    dens *= (0.62f + 0.55f * strand * (1.0f - env * 0.6f) + 0.20f * pulse) * col[2];

    float core = expf(-fabsf(d - 1.2f) * (1.0f / 0.9f)) * pg[3];
    float halo = expf(-dd * pe[3]) * ph[3];

    float body = dens + halo;
    float m = pgl_fx_ref_clamp(env * 1.3f - 0.05f, 0.0f, 1.0f);
    float alpha = body * pf[3] + core * 0.9f;
    if (alpha > 0.92f) alpha = 0.92f;
    float edge = expf((d < 0.0f ? d : 0.0f) * 0.625f) * col[1] * col[3];
    for (int c = 0; c < 3; c++)
        o[c] = ((pg[c] + (pf[c] - pg[c]) * m) * body + ph[c] * core) * edge;
    o[3] = alpha * edge;
}

/* PGL_FX_GLASS (glass.frag). p: rgb added, share of the backdrop kept. */
static inline void pgl_fx_ref_glass(const float *p, const struct pgl_fx_ref_tex *mask,
                                    const struct pgl_fx_ref_tex *backdrop,
                                    const float uv[2], const float col[4], float o[4])
{
    float b[4], m[4];
    pgl_fx_ref_sample(backdrop, col[0], col[1], b);
    pgl_fx_ref_sample(mask, uv[0], uv[1], m);
    float k = m[3] * col[2];
    for (int c = 0; c < 3; c++) o[c] = (b[c] * p[3] + p[c] + col[3]) * k;
    o[3] = k;
}

/* PGL_FX_BLUR_DOWN (blur_down.frag). p: tap offset x, y. */
static inline void pgl_fx_ref_blur_down(const float *p, const struct pgl_fx_ref_tex *tex,
                                        const float uv[2], const float col[4], float o[4])
{
    float s[4], t[4];
    pgl_fx_ref_sample(tex, uv[0], uv[1], s);
    for (int c = 0; c < 4; c++) s[c] *= 4.0f;
    pgl_fx_ref_sample(tex, uv[0] + p[0], uv[1] + p[1], t); for (int c = 0; c < 4; c++) s[c] += t[c];
    pgl_fx_ref_sample(tex, uv[0] - p[0], uv[1] - p[1], t); for (int c = 0; c < 4; c++) s[c] += t[c];
    pgl_fx_ref_sample(tex, uv[0] + p[0], uv[1] - p[1], t); for (int c = 0; c < 4; c++) s[c] += t[c];
    pgl_fx_ref_sample(tex, uv[0] - p[0], uv[1] + p[1], t); for (int c = 0; c < 4; c++) s[c] += t[c];
    for (int c = 0; c < 4; c++) o[c] = s[c] * 0.125f * col[c];
}

/* PGL_FX_BLUR_UP (blur_up.frag). p: tap offset x, y. */
static inline void pgl_fx_ref_blur_up(const float *p, const struct pgl_fx_ref_tex *tex,
                                      const float uv[2], const float col[4], float o[4])
{
    static const float ax[4][2] = { { -2, 0 }, { 2, 0 }, { 0, -2 }, { 0, 2 } };
    static const float dg[4][2] = { { -1, 1 }, { 1, 1 }, { -1, -1 }, { 1, -1 } };
    float s[4] = { 0, 0, 0, 0 }, t[4] = { 0, 0, 0, 0 }, q[4];
    for (int i = 0; i < 4; i++) {
        pgl_fx_ref_sample(tex, uv[0] + ax[i][0] * p[0], uv[1] + ax[i][1] * p[1], q);
        for (int c = 0; c < 4; c++) s[c] += q[c];
        pgl_fx_ref_sample(tex, uv[0] + dg[i][0] * p[0], uv[1] + dg[i][1] * p[1], q);
        for (int c = 0; c < 4; c++) t[c] += q[c];
    }
    for (int c = 0; c < 4; c++) o[c] = (s[c] + t[c] * 2.0f) * (1.0f / 12.0f) * col[c];
}

#endif
