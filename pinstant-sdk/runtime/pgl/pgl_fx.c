// pgl_fx.c - the back-end independent part of pgl effects (pgl/pgl_fx.h):
// packing the smoke ring's parameters, its band mesh, and the noise texture
// it reads. Everything here is ordinary C on top of the GL calls, so a
// software back-end draws exactly the same geometry with the same numbers.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <GL/gl.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pgl/pgl_fx.h>

#define FX_PI 3.14159265358979323846

static float frac_f(double v) { return (float)(v - floor(v)); }

void pgl_fx_portal_defaults(struct pgl_fx_portal *p)
{
    memset(p, 0, sizeof *p);
    p->thick = 20.0f; p->wisp = 90.0f; p->speed = 1.0f; p->erosion = 0.06f;
    p->intensity = 1.15f; p->opacity = 0.50f; p->core = 1.0f; p->core_white = 0.60f;
    p->perimeter = 1200.0f;
    p->near_rgb[0] = 0.77f; p->near_rgb[1] = 0.35f; p->near_rgb[2] = 0.51f;
    p->far_rgb[0] = 0.58f; p->far_rgb[1] = 0.32f; p->far_rgb[2] = 0.75f;
}

// The order and meaning of out[] is the push-constant block of
// tools/shaders/fx/shaders/portal.frag (vec4 a..h).
void pgl_fx_portal_pack(const struct pgl_fx_portal *p, float out[32])
{
    double t = (double)p->time * (double)p->speed, sd = p->seed;
    float thick = p->thick > 1.0f ? p->thick : 1.0f, wisp = p->wisp > 4.0f ? p->wisp : 4.0f;
    float L = p->perimeter > 16.0f ? p->perimeter : 16.0f;
    float diss = p->dissolve < 0 ? 0 : p->dissolve > 1 ? 1 : p->dissolve;
    // whole numbers of noise periods round the outline: no seam
    float n1 = floorf(L / (wisp * 5.0f) + 0.5f), n2 = floorf(L / (wisp * 2.2f) + 0.5f), n3 = floorf(L / (wisp * 1.1f) + 0.5f);
    if (n1 < 1) n1 = 1;
    if (n2 < 2) n2 = 2;
    if (n3 < 3) n3 = 3;
    // slow flicker and a rare dip, the same all round the ring
    double tt = (double)p->time;
    float flick = 0.95f + 0.05f * (float)(sin(tt * 1.9 + sd * 6.0) * sin(tt * 0.83 + 1.3));
    if (frac_f(tt * 1.7 + sd) > 0.985f) flick -= 0.06f;
    float I = p->intensity * flick;

    out[0] = n1; out[1] = n2; out[2] = n3; out[3] = 1.0f / (thick * 5.0f);
    out[4] = frac_f(t * 0.021 + sd); out[5] = frac_f(t * 0.037 + sd * 0.7);
    out[6] = frac_f(-t * 0.050);     out[7] = frac_f(-t * 0.060 + sd);
    out[8] = frac_f(-t * 0.060);     out[9] = frac_f(-t * 0.085);
    out[10] = frac_f(t * 0.040);     out[11] = frac_f(-t * 0.150 + 0.37);
    out[12] = 1.0f / wisp; out[13] = 1.0f / (thick * 4.5f); out[14] = 1.0f / (thick * 2.6f);
    out[15] = frac_f(t * 0.085);
    out[16] = thick; out[17] = p->erosion + 0.55f * diss; out[18] = 3.0f * diss; out[19] = 1.0f / (thick * 0.42f);
    for (int c = 0; c < 3; c++) {
        out[20 + c] = p->near_rgb[c] * I;
        out[24 + c] = p->far_rgb[c] * I;
        out[28 + c] = (p->near_rgb[c] + (1.0f - p->near_rgb[c]) * p->core_white) * (0.85f + 0.15f * flick);
    }
    out[23] = p->opacity;
    out[27] = p->core * (1.0f - diss);
    out[31] = 0.40f * (1.0f - 0.6f * diss);
}

float pgl_fx_rrect_perimeter(float w, float h, float r)
{
    float m = (w < h ? w : h) * 0.5f;
    if (r > m) r = m;
    if (r < 0) r = 0;
    return 2.0f * (w - 2.0f * r) + 2.0f * (h - 2.0f * r) + (float)(2.0 * FX_PI) * r;
}

// One point of the outline: position, outward normal, distance along it.
struct ring_pt { float x, y, nx, ny, s; };

int pgl_fx_portal_ring(const struct pgl_fx_portal *p, float x, float y, float w, float h, float r,
                       float margin, float strength, float move_x, float move_y, float trail)
{
    if (w <= 0 || h <= 0 || strength <= 0) return 1;
    float m = (w < h ? w : h) * 0.5f;
    if (r > m) r = m;
    if (r < 0) r = 0;
    struct pgl_fx_portal q = *p;
    float L = pgl_fx_rrect_perimeter(w, h, r);
    q.perimeter = L;
    float packed[32];
    pgl_fx_portal_pack(&q, packed);
    if (!pgl_fx_begin(PGL_FX_PORTAL, packed, 32)) return 0;

    // Walk the outline clockwise from the top-left corner's end: top edge,
    // top-right corner, right edge, ... Corners in CORNER_STEPS pieces,
    // straight runs in pieces of at most EDGE_STEP pixels (the per-vertex
    // trail value is interpolated, so long edges need a few vertices).
    enum { CORNER_STEPS = 6, MAX_PTS = 4 * (CORNER_STEPS + 1) + 4 * 64 + 8 };
    const float EDGE_STEP = 96.0f;
    static struct ring_pt pt[MAX_PTS];
    int n = 0;
    float s = 0;
    // corner centres and the direction of the edge that follows each corner
    const float cx[4] = { x + w - r, x + w - r, x + r, x + r };
    const float cy[4] = { y + r, y + h - r, y + h - r, y + r };
    const float ex[4] = { 0, -1, 0, 1 }, ey[4] = { 1, 0, -1, 0 };          // edge after corner k
    const float elen[4] = { h - 2 * r, w - 2 * r, h - 2 * r, w - 2 * r };
    // top edge first
    {
        float len = w - 2 * r;
        int k = (int)(len / EDGE_STEP) + 1;
        if (k > 64) k = 64;
        for (int i = 0; i < k; i++)
            pt[n++] = (struct ring_pt){ x + r + len * (float)i / (float)k, y, 0, -1, s + len * (float)i / (float)k };
        s += len;
    }
    for (int c = 0; c < 4; c++) {
        float a0 = (float)(-FX_PI / 2 + c * FX_PI / 2);
        for (int i = 0; i <= CORNER_STEPS; i++) {
            float a = a0 + (float)(FX_PI / 2) * (float)i / CORNER_STEPS;
            float nx = cosf(a), ny = sinf(a);
            pt[n++] = (struct ring_pt){ cx[c] + nx * r, cy[c] + ny * r, nx, ny, s + r * (float)(FX_PI / 2) * (float)i / CORNER_STEPS };
        }
        s += r * (float)(FX_PI / 2);
        if (c == 3) break;                       // the top edge was the start
        float len = elen[c], nx = cosf(a0 + (float)(FX_PI / 2)), ny = sinf(a0 + (float)(FX_PI / 2));
        int k = (int)(len / EDGE_STEP) + 1;
        if (k > 64) k = 64;
        float bx = cx[c] + nx * r, by = cy[c] + ny * r;
        for (int i = 1; i < k; i++)
            pt[n++] = (struct ring_pt){ bx + ex[c] * len * (float)i / (float)k, by + ey[c] * len * (float)i / (float)k,
                                        nx, ny, s + len * (float)i / (float)k };
        s += len;
    }
    pt[n] = pt[0];                               // close: same place, arc position 1
    pt[n].s = L;
    n++;

    float din = r < 4.0f ? r : 4.0f;             // a few pixels inside, where the ring fades out
    float body = 1.0f - 0.7f * (q.dissolve < 0 ? 0 : q.dissolve > 1 ? 1 : q.dissolve);
    // Two strips: the band proper, then an outer part over which the smoke
    // fades to nothing (the body scale falls to 0 at the edge of the mesh).
    float mid = margin * 0.6f;
    for (int part = 0; part < 2; part++) {
        float d0 = part ? mid : -din, d1 = part ? margin : mid;
        glBegin(GL_TRIANGLE_STRIP);
        for (int i = 0; i < n; i++) {
            float tr = -(pt[i].nx * move_x + pt[i].ny * move_y);
            tr = tr > 0 ? tr * trail : 0;
            glColor4f(tr, strength, body, 1.0f);
            glTexCoord2f(pt[i].s / L, d0);
            glVertex2f(pt[i].x + pt[i].nx * d0, pt[i].y + pt[i].ny * d0);
            glColor4f(tr, strength, part ? 0.0f : body, 1.0f);
            glTexCoord2f(pt[i].s / L, d1);
            glVertex2f(pt[i].x + pt[i].nx * d1, pt[i].y + pt[i].ny * d1);
        }
        glEnd();
    }
    pgl_fx_end();
    return 1;
}

// ---- noise -----------------------------------------------------------------
// Tileable smoke noise: white noise shaped in the frequency domain (so it
// repeats exactly) to a 1/f^beta spectrum between a low and a high cut.
// R, G, B: soft and large; A: finer.
static uint32_t fx_rng;
static float rnd_unit(void)                      // -1..1, roughly Gaussian (sum of 4 uniforms)
{
    float s = 0;
    for (int i = 0; i < 4; i++) {
        fx_rng ^= fx_rng << 13; fx_rng ^= fx_rng >> 17; fx_rng ^= fx_rng << 5;
        s += (float)(fx_rng & 0xFFFFFF) * (1.0f / 16777216.0f);
    }
    return s * 0.5f - 1.0f;
}

// In-place radix-2 FFT of n complex values (n a power of two); dir = +1 or -1.
static void fft1(float *re, float *im, int n, int stride, int dir, const float *cs, const float *sn)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i * stride]; re[i * stride] = re[j * stride]; re[j * stride] = t;
            t = im[i * stride]; im[i * stride] = im[j * stride]; im[j * stride] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int step = n / len;
        for (int i = 0; i < n; i += len)
            for (int k = 0; k < len / 2; k++) {
                float wr = cs[k * step], wi = (float)dir * sn[k * step];
                int a = (i + k) * stride, b = (i + k + len / 2) * stride;
                float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
            }
    }
}
static void fft2(float *re, float *im, int n, int dir, const float *cs, const float *sn)
{
    for (int y = 0; y < n; y++) fft1(re + y * n, im + y * n, n, 1, dir, cs, sn);
    for (int x = 0; x < n; x++) fft1(re + x, im + x, n, n, dir, cs, sn);
}

void pgl_fx_noise_rgba(unsigned char *rgba, int size)
{
    int n = size;
    if (n < 8 || (n & (n - 1))) return;
    float *re = malloc((size_t)n * (size_t)n * 2 * sizeof(float) + (size_t)n * sizeof(float));
    if (!re) { memset(rgba, 128, (size_t)n * (size_t)n * 4); return; }
    float *im = re + n * n, *cs = im + n * n, *sn = cs + n / 2;
    for (int k = 0; k < n / 2; k++) {
        cs[k] = (float)cos(2.0 * FX_PI * k / n);
        sn[k] = (float)sin(2.0 * FX_PI * k / n);
    }
    static const float shape[4][3] = {           // beta, low cut, high cut (cycles per tile)
        { 1.8f, 1.5f, 20.0f }, { 1.8f, 1.5f, 14.0f }, { 1.8f, 1.5f, 14.0f }, { 1.3f, 3.0f, 28.0f } };
    fx_rng = 0x2545F491u;
    for (int c = 0; c < 4; c++) {
        for (int i = 0; i < n * n; i++) { re[i] = rnd_unit(); im[i] = 0; }
        fft2(re, im, n, -1, cs, sn);
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                float fx = (float)(x < n / 2 ? x : x - n), fy = (float)(y < n / 2 ? y : y - n);
                float f = sqrtf(fx * fx + fy * fy), g = 0;
                if (f >= shape[c][1]) {
                    float q = f / shape[c][2];
                    g = powf(f, -shape[c][0]) * expf(-q * q);
                }
                re[y * n + x] *= g; im[y * n + x] *= g;
            }
        fft2(re, im, n, 1, cs, sn);
        double mean = 0, var = 0;
        for (int i = 0; i < n * n; i++) mean += re[i];
        mean /= (double)n * n;
        for (int i = 0; i < n * n; i++) var += (re[i] - mean) * (re[i] - mean);
        float inv = (float)(1.0 / sqrt(var / ((double)n * n) + 1e-30));
        for (int i = 0; i < n * n; i++) {
            float v = 0.5f + (re[i] - (float)mean) * inv * 0.22f;
            v = v < 0 ? 0 : v > 1 ? 1 : v;
            rgba[i * 4 + c] = (unsigned char)(v * 255.0f + 0.5f);
        }
    }
    free(re);
}
