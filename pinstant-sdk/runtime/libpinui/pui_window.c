// pui_window.c - libpinui: the window's scanout buffers and commits.
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include "pui_int.h"

int pui_window_open(struct pui_window *win, int w, int h)
{
    memset(win, 0, sizeof *win);
    if (w <= 0 || h <= 0) return PIN_E_INVAL;
    int stride = (w + 3) & ~3;                     // 16-byte lines
    uint32_t *px = calloc((size_t)stride * h, 4);  // cached RAM: drawing reads back while blending
    if (!px) return PIN_E_NOMEM;
    pui_canvas_init(&win->canvas, px, w, h, stride);
    win->w = w; win->h = h;
    win->bo_size = (uint64_t)stride * h * 4;
    for (int i = 0; i < 2; i++) {
        struct pin_bo bo;
        int r = __pin_abi->gpu_bo_create(win->bo_size, PIN_BO_SCANOUT, &bo);
        if (r < 0) { pui_window_close(win); return r; }
        win->bo_handle[i] = bo.handle;
        win->bo_map[i] = bo.map;
    }
    return 0;
}

static void commit(struct pui_window *win, int i)
{
    struct pin_plane p;
    memset(&p, 0, sizeof p);
    p.bo_handle = win->bo_handle[i];
    p.format = PIN_FMT_ARGB8888;
    p.pitch = (uint32_t)win->canvas.stride * 4;
    p.src_w = (uint32_t)win->w;
    p.src_h = (uint32_t)win->h;
    if (win->placed) { p.dst_x = win->x; p.dst_y = win->y; p.dst_w = (uint32_t)win->w; p.dst_h = (uint32_t)win->h; }
    p.alpha = 255;
    __pin_abi->display_commit(&p, 1, PIN_COMMIT_WAIT);
}

void pui_window_present(struct pui_window *win)
{
    win->cur ^= 1;                                 // draw into the one not on screen
    memcpy(win->bo_map[win->cur], win->canvas.px, (size_t)win->bo_size);
    pin_cache_clean(win->bo_map[win->cur], (size_t)win->bo_size);
    commit(win, win->cur);
}

void pui_window_idle(struct pui_window *win)
{
    (void)win;
    uint64_t n;
    __pin_abi->display_wait_vsync(&n);             // shows the same buffer again; a pause point
}

void pui_window_close(struct pui_window *win)
{
    for (int i = 0; i < 2; i++)
        if (win->bo_handle[i]) __pin_abi->gpu_bo_free(win->bo_handle[i]);
    free(win->canvas.px);
    memset(win, 0, sizeof *win);
}
