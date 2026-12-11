// pgl_gpu.c - pgl's GPU/display/platform glue on the Pinstant kernel ABI.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <string.h>
#include <pinstant/pin.h>
#include <pgl/pgl.h>
#include "pgl_gpu.h"

#define API (__pin_abi)

int v3d_up(void)
{
    uint64_t v = 0;
    return API && API->gpu_get_param(PIN_V3D_PARAM_UP, &v) == 0 && v;
}

uint32_t v3d_pool_used(void)
{
    uint64_t v = 0;
    API->gpu_get_param(PIN_V3D_PARAM_POOL_USED, &v);
    return (uint32_t)v;
}

uint32_t v3d_pool_size(void)
{
    uint64_t v = 0;
    API->gpu_get_param(PIN_V3D_PARAM_POOL_SIZE, &v);
    return (uint32_t)v;
}

int v3d_bo_create_flags(struct v3d_bo *bo, uint32_t size, uint32_t flags)
{
    struct pin_bo b;
    memset(bo, 0, sizeof *bo);
    if (API->gpu_bo_create(size, flags, &b) < 0) return -1;
    bo->map = b.map;
    bo->offset = b.offset;
    bo->size = (uint32_t)b.size;
    bo->handle = b.handle;
    return 0;
}

void v3d_bo_free(struct v3d_bo *bo)
{
    if (bo->handle) API->gpu_bo_free(bo->handle);
    memset(bo, 0, sizeof *bo);
}

int v3d_submit_cl(const struct v3d_submit_cl *s, uint32_t timeout_ms)
{
    struct pin_v3d_submit_cl k;
    memset(&k, 0, sizeof k);
    k.bcl_start = s->bcl_start; k.bcl_end = s->bcl_end;
    k.rcl_start = s->rcl_start; k.rcl_end = s->rcl_end;
    k.qma = s->qma; k.qms = s->qms; k.qts = s->qts;
    k.flags = s->flags;
    __asm__ volatile("dsb sy" ::: "memory");        // CLs written (NC memory) before the kick
    int64_t fence = API->gpu_submit_cl(&k);
    if (fence < 0) return (int)fence;
    return API->gpu_wait(fence, (uint64_t)timeout_ms * 1000u);
}

void pgl_log(const char *s) { pin_log_str(PIN_LOG_INFO, s); }
double pgl_time(void) { return (double)API->time_us() * 1e-6; }

void (*pgl_present_hook)(void *pixels, int w, int h, int pitch);
int pgl_filter = PIN_FILTER_DEFAULT;
int pgl_plane_alpha;

void pgl_present_bo(const struct v3d_bo *bo, int w, int h, int pitch)
{
    if (pgl_present_hook) pgl_present_hook(bo->map, w, h, pitch);
    struct pin_plane p;
    memset(&p, 0, sizeof p);
    p.bo_handle = bo->handle;
    p.format = pgl_plane_alpha ? PIN_FMT_ARGB8888 : PIN_FMT_XRGB8888;
    p.pitch = (uint32_t)pitch;
    p.src_w = (uint32_t)w;
    p.src_h = (uint32_t)h;
    p.alpha = 255;
    p.filter = (uint32_t)pgl_filter;
    API->display_commit(&p, 1, PIN_COMMIT_WAIT);
}
