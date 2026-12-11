// gfx.c - libpin 2D helpers: CPU framebuffer in scanout BOs + simple drawing.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <pinstant/pin.h>

extern const uint8_t pin_font8x8[95][8];

void pin_screen_size(int *w, int *h)
{
    struct pin_display_info di;
    memset(&di, 0, sizeof di);
    di.size = sizeof di;
    if (__pin_abi->display_info(&di) < 0) { di.width = 1920; di.height = 1080; }
    if (w) *w = (int)di.width;
    if (h) *h = (int)di.height;
}

int pin_fb_init(struct pin_fb *fb, int w, int h)
{
    memset(fb, 0, sizeof *fb);
    if (w <= 0 || h <= 0) return PIN_E_INVAL;
    int pitch = (w + 3) & ~3;                     // 16-byte aligned lines
    for (int i = 0; i < 2; i++) {
        // Ask for a cached mapping (fast CPU drawing); the kernel may give
        // non-cacheable memory instead - pin_fb_present cleans either way.
        int r = __pin_abi->gpu_bo_create((uint64_t)pitch * h * 4, PIN_BO_SCANOUT | PIN_BO_CACHED, &fb->bo[i]);
        if (r < 0) { pin_fb_free(fb); return r; }
    }
    fb->width = w;
    fb->height = h;
    fb->pitch = pitch;
    fb->filter = PIN_FILTER_DEFAULT;
    fb->cur = 0;
    fb->pixels = fb->bo[0].map;
    return 0;
}

void pin_fb_free(struct pin_fb *fb)
{
    for (int i = 0; i < 2; i++)
        if (fb->bo[i].handle) __pin_abi->gpu_bo_free(fb->bo[i].handle);
    memset(fb, 0, sizeof *fb);
}

void pin_fb_present(struct pin_fb *fb)
{
    struct pin_bo *b = &fb->bo[fb->cur];
    if (b->flags & PIN_BO_CACHED) pin_cache_clean(b->map, (size_t)b->size);
    struct pin_plane p;
    memset(&p, 0, sizeof p);
    p.bo_handle = b->handle;
    p.format = PIN_FMT_XRGB8888;
    p.pitch = (uint32_t)fb->pitch * 4;
    p.src_w = (uint32_t)fb->width;
    p.src_h = (uint32_t)fb->height;
    p.alpha = 255;
    p.filter = (uint32_t)fb->filter;
    __pin_abi->display_commit(&p, 1, PIN_COMMIT_WAIT);
    fb->cur ^= 1;
    fb->pixels = fb->bo[fb->cur].map;
}

void pin_fb_clear(struct pin_fb *fb, uint32_t c)
{
    pin_fb_rect(fb, 0, 0, fb->width, fb->height, c);
}

void pin_fb_rect(struct pin_fb *fb, int x, int y, int w, int h, uint32_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > fb->width) w = fb->width - x;
    if (y + h > fb->height) h = fb->height - y;
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        uint32_t *row = fb->pixels + (size_t)(y + j) * fb->pitch + x;
        for (int i = 0; i < w; i++) row[i] = c;
    }
}

void pin_fb_pixel(struct pin_fb *fb, int x, int y, uint32_t c)
{
    if ((unsigned)x < (unsigned)fb->width && (unsigned)y < (unsigned)fb->height)
        fb->pixels[(size_t)y * fb->pitch + x] = c;
}

int pin_fb_text(struct pin_fb *fb, int x, int y, int scale, uint32_t c, const char *s)
{
    if (scale < 1) scale = 1;
    int x0 = x;
    for (; *s; s++) {
        unsigned ch = (unsigned char)*s;
        if (ch == '\n') { x = x0; y += 9 * scale; continue; }
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = pin_font8x8[ch - 32];
        for (int r = 0; r < 8; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (1u << b)) pin_fb_rect(fb, x + b * scale, y + r * scale, scale, scale, c);
        x += 8 * scale;
    }
    return x;
}

int pin_fb_printf(struct pin_fb *fb, int x, int y, int scale, uint32_t c, const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    return pin_fb_text(fb, x, y, scale, c, b);
}
