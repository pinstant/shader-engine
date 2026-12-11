/*
 * pin_gfx.h - 2D helpers (libpin): a double-buffered CPU framebuffer shown
 * as a scaled HVS plane, plus simple drawing (clear, rectangles, 8x8 text).
 * For 3D use pgl (<GL/gl.h> + <pgl/pgl.h>) instead; don't use both for the
 * same screen in one frame.
 *
 *     struct pin_fb fb;
 *     pin_fb_init(&fb, 640, 360);             // any size; scaled to the screen
 *     for (;;) {
 *         pin_fb_clear(&fb, PIN_RGB(0, 0, 40));
 *         pin_fb_text(&fb, 10, 10, 2, PIN_RGB(255, 255, 255), "Hello");
 *         pin_fb_present(&fb);                 // vsynced: 60 fps max
 *     }
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_GFX_H
#define PINSTANT_PIN_GFX_H

#include <stdint.h>
#include <pinstant/pin_abi.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIN_RGB(r, g, b) (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

struct pin_fb {
    uint32_t *pixels;         /* the back buffer to draw into (XRGB8888) */
    int width, height;
    int pitch;                /* in pixels */
    int filter;               /* PIN_FILTER_* used when presenting */
    struct pin_bo bo[2];
    int cur;
};

int  pin_fb_init(struct pin_fb *fb, int width, int height);    /* 0 or PIN_E_* */
void pin_fb_free(struct pin_fb *fb);
void pin_fb_present(struct pin_fb *fb);                         /* show + swap (waits for vsync) */

void pin_fb_clear(struct pin_fb *fb, uint32_t color);
void pin_fb_rect(struct pin_fb *fb, int x, int y, int w, int h, uint32_t color);
void pin_fb_pixel(struct pin_fb *fb, int x, int y, uint32_t color);
/* 8x8 font (ASCII 32..126), `scale` >= 1. Returns the x after the text. */
int  pin_fb_text(struct pin_fb *fb, int x, int y, int scale, uint32_t color, const char *s);
int  pin_fb_printf(struct pin_fb *fb, int x, int y, int scale, uint32_t color, const char *fmt, ...)
     __attribute__((format(printf, 6, 7)));

/* Screen size (e.g. 1920x1080). */
void pin_screen_size(int *w, int *h);

#ifdef __cplusplus
}
#endif
#endif
