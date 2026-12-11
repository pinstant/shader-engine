// pui_draw.c - libpinui canvas: rectangles, anti-aliased rounded rectangles,
// outlines and text from the baked atlas. SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <math.h>
#include <string.h>
#include "pui_int.h"

void pui_canvas_init(struct pui_canvas *c, uint32_t *px, int w, int h, int stride)
{
    c->px = px; c->w = w; c->h = h; c->stride = stride;
    pui_unclip(c);
}
void pui_unclip(struct pui_canvas *c) { c->cx0 = 0; c->cy0 = 0; c->cx1 = c->w; c->cy1 = c->h; }
void pui_clip(struct pui_canvas *c, int x, int y, int w, int h)
{
    if (x > c->cx0) c->cx0 = x;
    if (y > c->cy0) c->cy0 = y;
    if (x + w < c->cx1) c->cx1 = x + w;
    if (y + h < c->cy1) c->cy1 = y + h;
    if (c->cx1 < c->cx0) c->cx1 = c->cx0;
    if (c->cy1 < c->cy0) c->cy1 = c->cy0;
}

void pui_clear(struct pui_canvas *c, uint32_t argb)
{
    for (int y = c->cy0; y < c->cy1; y++) {
        uint32_t *p = c->px + (size_t)y * c->stride;
        for (int x = c->cx0; x < c->cx1; x++) p[x] = argb;
    }
}

static void span(struct pui_canvas *c, int x0, int x1, int y, uint32_t argb, unsigned cov)
{
    if (y < c->cy0 || y >= c->cy1) return;
    if (x0 < c->cx0) x0 = c->cx0;
    if (x1 > c->cx1) x1 = c->cx1;
    uint32_t *p = c->px + (size_t)y * c->stride;
    if (cov >= 255 && (argb >> 24) == 255) { for (int x = x0; x < x1; x++) p[x] = argb; return; }
    for (int x = x0; x < x1; x++) p[x] = pui_over(p[x], argb, cov);
}

void pui_rect(struct pui_canvas *c, int x, int y, int w, int h, uint32_t argb)
{
    for (int j = y; j < y + h; j++) span(c, x, x + w, j, argb, 255);
}

// signed distance from the pixel centre to a rounded rect (centre cx,cy,
// half sizes hw,hh, corner radius r); < 0 inside
static float sd_rrect(float px, float py, float cx, float cy, float hw, float hh, float r)
{
    float qx = fabsf(px - cx) - (hw - r), qy = fabsf(py - cy) - (hh - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    if (in > 0) in = 0;
    return (ox > 0 && oy > 0 ? sqrtf(ox * ox + oy * oy) : ox + oy) + in - r;
}
static unsigned cov_of(float sd)                       // 1 px wide edge
{
    float a = 0.5f - sd;
    return a <= 0 ? 0 : a >= 1 ? 255 : (unsigned)(a * 255.0f + 0.5f);
}

static void shape(struct pui_canvas *c, int x, int y, int w, int h, int r, int thick, uint32_t argb)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 0) r = 0;
    float cx = x + w * 0.5f, cy = y + h * 0.5f, hw = w * 0.5f, hh = h * 0.5f;
    int band = r > thick ? r : thick;                  // rows that need per-pixel work
    for (int j = y; j < y + h; j++) {
        if (j < c->cy0 || j >= c->cy1) continue;
        int edge_row = j < y + band || j >= y + h - band;
        if (!thick && !edge_row) { span(c, x, x + w, j, argb, 255); continue; }
        int x0 = x, x1 = x + w;
        if (x0 < c->cx0) x0 = c->cx0;
        if (x1 > c->cx1) x1 = c->cx1;
        uint32_t *p = c->px + (size_t)j * c->stride;
        for (int i = x0; i < x1; i++) {
            int edge_col = i < x + band || i >= x + w - band;
            unsigned cv;
            if (!edge_row && !edge_col) {
                if (thick) { i = x + w - band - 1; continue; }   // hollow middle
                cv = 255;
            } else {
                float sd = sd_rrect(i + 0.5f, j + 0.5f, cx, cy, hw, hh, (float)r);
                cv = cov_of(sd);
                if (thick && cv) {
                    float ri = (float)(r > thick ? r - thick : 0);
                    float si = sd_rrect(i + 0.5f, j + 0.5f, cx, cy, hw - thick, hh - thick, ri);
                    unsigned ci = cov_of(si);
                    cv = cv * (255 - ci) / 255;
                }
            }
            if (cv) p[i] = pui_over(p[i], argb, cv);
        }
    }
}

void pui_rrect(struct pui_canvas *c, int x, int y, int w, int h, int r, uint32_t argb) { shape(c, x, y, w, h, r, 0, argb); }
void pui_ring(struct pui_canvas *c, int x, int y, int w, int h, int r, int thick, uint32_t argb)
{
    if (thick < 1) thick = 1;
    shape(c, x, y, w, h, r, thick, argb);
}

static const struct pui_glyph *glyph(int font, int ch)
{
    if (font < 0 || font >= PUI_FONT_COUNT) font = PUI_FONT_BODY;
    if (ch < 32 || ch > 127) ch = '?';
    const struct pui_glyph *g = &pui_faces[font].g[ch - 32];
    if (!g->adv64 && ch != ' ') g = &pui_faces[font].g['?' - 32];
    return g;
}

int pui_text_width(int font, const char *s)
{
    int32_t a = 0;
    for (; s && *s; s++) a += glyph(font, (unsigned char)*s)->adv64;
    return (a + 32) >> 6;
}
int pui_font_ascent(int font) { return pui_faces[font < 0 || font >= PUI_FONT_COUNT ? 1 : font].ascent; }
int pui_font_line(int font)
{
    const struct pui_face *f = &pui_faces[font < 0 || font >= PUI_FONT_COUNT ? 1 : font];
    return f->ascent + f->descent;
}

int pui_text(struct pui_canvas *c, int font, int x, int baseline, const char *s, uint32_t argb)
{
    int32_t pen = x << 6;
    for (; s && *s; s++) {
        const struct pui_glyph *g = glyph(font, (unsigned char)*s);
        int gx = (pen >> 6) + g->ox, gy = baseline + g->oy;
        for (int j = 0; j < g->h; j++) {
            int y = gy + j;
            if (y < c->cy0 || y >= c->cy1) continue;
            const unsigned char *a = pui_atlas + (size_t)(g->y + j) * pui_atlas_w + g->x;
            uint32_t *p = c->px + (size_t)y * c->stride;
            for (int i = 0; i < g->w; i++) {
                int xx = gx + i;
                if (xx < c->cx0 || xx >= c->cx1 || !a[i]) continue;
                p[xx] = pui_over(p[xx], argb, a[i]);
            }
        }
        pen += g->adv64;
    }
    return ((pen + 32) >> 6) - x;
}

void pui_text_center(struct pui_canvas *c, int font, int x, int y, int w, int h, const char *s, uint32_t argb)
{
    int tw = pui_text_width(font, s);
    // cap height ~ 0.72 of the ascent for this face: centre that
    int cap = pui_font_ascent(font) * 72 / 100;
    pui_text(c, font, x + (w - tw) / 2, y + (h + cap) / 2, s, argb);
}
