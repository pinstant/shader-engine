/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 *
 * shader.pshd: the one file the shader engine reads from a shader package.
 * Written by `pin shader package` (SDK tools/pinshader/pinshader.py, which
 * carries the same numbers; test/test_format.py compares the two).
 * Little-endian, every field naturally aligned, no padding.
 *
 *   struct pshd_header
 *   struct pshd_pass[n_passes]      in execution order: Buffer A-D, cubemap, volume, image
 *   SPIR-V fragment modules         at pshd_pass.spv_offset
 */
#ifndef SE_FORMAT_H
#define SE_FORMAT_H
#include <stdint.h>

#define PSHD_MAGIC   0x44485350u /* "PSHD" */
#define PSHD_VERSION 1u
#define PSHD_MAX_PASSES 7        /* 4 buffers + cubemap + volume + image */

enum { PSHD_PASS_IMAGE = 0, PSHD_PASS_BUFFER = 1, PSHD_PASS_CUBEMAP = 2, PSHD_PASS_VOLUME = 3 };
enum { PSHD_FMT_RGBA16F = 0, PSHD_FMT_RGBA32F = 1 };
enum { PSHD_FILTER_NEAREST = 0, PSHD_FILTER_LINEAR = 1, PSHD_FILTER_MIPMAP = 2 };
enum { PSHD_WRAP_CLAMP = 0, PSHD_WRAP_REPEAT = 1 };
enum { PSHD_IN_NONE = 0, PSHD_IN_PASS = 1, PSHD_IN_ASSET = 2 };
enum { PSHD_DIM_2D = 0, PSHD_DIM_CUBE = 1, PSHD_DIM_3D = 2 };
enum { PSHD_UPSCALE_LINEAR = 0, PSHD_UPSCALE_NEAREST = 1 };
enum { PSHD_MOUSE_NONE = 0, PSHD_MOUSE_FIXED = 1, PSHD_MOUSE_ORBIT = 2 };
enum { PSHD_PASS_LOAD = 1,       /* the pass can discard: keep what the target held */
       PSHD_PASS_MIPS = 2 };     /* some input samples this target with the mipmap filter */
enum { PSHD_WD_FROZEN = 1, PSHD_WD_NAN = 2, PSHD_WD_SLOW = 4 };

/* Engine-owned replacements for Shadertoy's stock inputs (assets/<name>.pstx). */
enum {
    PSHD_ASSET_BLACK = 0, PSHD_ASSET_NOISE_RGBA_256 = 1, PSHD_ASSET_NOISE_RGBA_64 = 2,
    PSHD_ASSET_NOISE_GREY_256 = 3, PSHD_ASSET_TEXTURE_ABSTRACT = 4,
    PSHD_ASSET_TEXTURE_ORGANIC = 5, PSHD_ASSET_FONT_ATLAS = 6, PSHD_ASSET_NOISE3D_RGBA_32 = 7,
    PSHD_ASSET_NOISE3D_GREY_32 = 8, PSHD_ASSET_CUBEMAP_SKY = 9, PSHD_ASSET_KEYBOARD = 10,
    PSHD_ASSET_COUNT = 11
};
/* No blue noise yet: no shader needs one. Add it at the size the first shader that does needs,
 * as a new id at the end. */
#define PSHD_ASSET_NAMES { "black", "noise-rgba-256", "noise-rgba-64", "noise-grey-256", \
    "texture-abstract", "texture-organic", "font-atlas", "noise3d-rgba-32", "noise3d-grey-32", "cubemap-sky", "keyboard" }

struct pshd_input {              /* 8 bytes */
    uint8_t kind;                /* PSHD_IN_* */
    uint8_t src;                 /* PSHD_IN_PASS: index into pshd_pass[] */
    uint8_t filter, wrap, vflip;
    uint8_t dim;                 /* PSHD_DIM_*: the sampler type the SPIR-V declares */
    uint8_t asset;               /* PSHD_IN_ASSET: PSHD_ASSET_* */
    uint8_t pad;
};

struct pshd_pass {               /* 88 bytes */
    char     name[24];
    uint8_t  type, slot, format, flags;
    uint16_t size[3];            /* cubemap: face size; volume: x, y, z; else 0 = the frame size */
    uint16_t pad;
    uint32_t spv_offset, spv_size;
    uint32_t stat_instructions, stat_loops, stat_tex;   /* static SPIR-V counts, for logs */
    struct pshd_input in[4];
};

struct pshd_header {             /* 220 bytes */
    uint32_t magic, version, total_size, n_passes;
    uint16_t width, height;      /* internal resolution = iResolution of buffers and image */
    uint16_t min_width, min_height;   /* the slow-frame guard never goes below this */
    uint8_t  upscale, mouse_mode, mouse_button, wd_flags;
    float    mouse[5];           /* x, y (0..1), orbit radius x, y, orbit period (s) */
    float    time_wrap_s, max_dt, time_scale;
    float    wd_frozen_s, wd_activity, wd_reseed_s, wd_slow_ms;
    uint32_t seed_frames;        /* > 0: buffer passes see fragCoord shifted by a per-run whole-pixel offset in
                                    the first seed_frames frames of every run, so position-hashed seeds differ */
    uint32_t reserved[3];
    char     id[64], title[64];
};

/* assets/<name>.pstx: RGBA8, every mip level stored (cube: six faces per level, +X -X +Y -Y +Z -Z).
 * Row 0 is the bottom row (Shadertoy's vflip = true). */
#define PSTX_MAGIC 0x58545350u   /* "PSTX" */
struct pstx_header { uint32_t magic, version, dim, width, height, depth, mips, reserved; };

/* The uniform block every pass sees (std140; the wrapper in pinshader.py declares the same). */
struct se_uniforms {
    float iResolution[3], iTime;
    float iMouse[4];
    float iDate[4];
    float iChannelResolution[4][4];
    float iChannelTime[4][4];
    float iTimeDelta, iFrameRate;
    int32_t iFrame;
    float iSampleRate;
    float extra[4];
};

_Static_assert(sizeof(struct pshd_input) == 8, "pshd_input");
_Static_assert(sizeof(struct pshd_pass) == 88, "pshd_pass");
_Static_assert(sizeof(struct pshd_header) == 220, "pshd_header");
_Static_assert(sizeof(struct pstx_header) == 32, "pstx_header");
_Static_assert(sizeof(struct se_uniforms) == 208, "se_uniforms");

#endif
