// pgl_gpu.h - the GPU and platform services pgl's V3D back-end needs, on top
// of the Pinstant kernel ABI (pin_abi.h). The back-end was written against
// the console kernel's "mini DRM v3d" (bo_create/free, submit_cl); these
// wrappers keep that shape so pgl_v3d.c stays close to its origin.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#ifndef PGL_GPU_H
#define PGL_GPU_H

#include <stdint.h>
#include <pinstant/pin_abi.h>

struct v3d_bo {
    void     *map;           // CPU mapping (non-cacheable unless granted PIN_BO_CACHED)
    uint32_t  offset;        // GPU virtual address
    uint32_t  size;
    uint32_t  handle;        // kernel BO handle (pin_abi)
};

struct v3d_submit_cl {
    uint32_t bcl_start, bcl_end;
    uint32_t rcl_start, rcl_end;
    uint32_t qma, qms;
    uint32_t qts;
    uint32_t flags;
};

int      v3d_up(void);
uint32_t v3d_pool_used(void);
uint32_t v3d_pool_size(void);
int      v3d_bo_create_flags(struct v3d_bo *bo, uint32_t size, uint32_t flags);
static inline int v3d_bo_create(struct v3d_bo *bo, uint32_t size) { return v3d_bo_create_flags(bo, size, 0); }
void     v3d_bo_free(struct v3d_bo *bo);
// submit + wait (synchronous, like the kernel driver pgl was born on)
int      v3d_submit_cl(const struct v3d_submit_cl *s, uint32_t timeout_ms);

// platform
void     pgl_log(const char *s);
double   pgl_time(void);
// show a finished frame (XRGB8888 in BO `bo`) scaled to the screen, vsynced
void     pgl_present_bo(const struct v3d_bo *bo, int w, int h, int pitch);

#endif
