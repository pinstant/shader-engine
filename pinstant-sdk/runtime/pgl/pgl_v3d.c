// pgl_v3d.c - pgl back-end on the V3D 4.2 GPU, in the game, through the
// Pinstant kernel ABI (BOs + submit_cl + wait; see pgl_gpu.h).
//
// One frame = one bin + render job. Every pgl draw (a batch of triangles with
// one state) becomes a short run of binner packets: GL_SHADER_STATE (a fresh
// shader record pointing at one of the precompiled shader variants in
// pgl_shaders.h and at per-draw uniform streams), CFG_BITS (depth, cull,
// blend enable), BLEND_CFG, COLOR_WRITE_MASKS and VERTEX_ARRAY_PRIMS over
// this frame's vertex memory. The packet sequence, shader records and
// uniform formulas mirror what Mesa's v3dv emits for the same draws (see the
// notes in pgl_shaders.h; Mesa is MIT, Copyright Broadcom / Raspberry Pi
// Ltd / Igalia). The render CL clears colour + depth, renders every tile and
// stores colour (R/B swapped = XRGB) to the output buffer, which the HVS
// shows scaled to the screen.
//
// Textures: RGBA8, laid out exactly like Mesa's v3d_setup_plane_slices()
// (all mip levels, smallest first, level 0 last and 4 KB aligned), each level
// filled with Mesa's v3d_tiling.c pixel-offset functions (LINEARTILE,
// UBLINEAR 1/2 column, UIF with/without XOR).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors. Written for the
// Pi400ConsoleProject kernel and relicensed MIT by its authors for the SDK.
// The tiling/slice code and packet sequences follow Mesa (MIT, Copyright
// Broadcom / Raspberry Pi Ltd / Igalia; see THIRD_PARTY.md).

#include <GL/gl.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include "pgl_backend.h"
#include "pgl_gpu.h"
#include "v3d_cl.h"
#include "pgl_shaders.h"
#include "pgl_fx_shaders.h"
#include <pgl/pgl_fx.h>

extern int pgl_clip_vk;
char pgl_hud[160];                           // one line of per-frame GPU stats (pgl/pgl.h)
static int n_tex, n_tex_fail, n_upd, n_nobe;
extern int pgl_tex_overflow;

// BOs retired while the frame being built may still reference them; given
// back to the pool once that frame's GPU job has finished (submit is
// synchronous, so "after the next submit returns" is the fence).
#define MAX_RETIRE 1024
static struct v3d_bo retire_q[MAX_RETIRE];
static int n_retire, n_retire_drop;
static void bo_retire(struct v3d_bo *bo)
{
    if (n_retire < MAX_RETIRE) retire_q[n_retire++] = *bo;
    else n_retire_drop++;                       // (never seen) leak rather than risk reuse
    bo->map = 0; bo->size = 0;
}
static void retire_flush(void)
{
    for (int i = 0; i < n_retire; i++) v3d_bo_free(&retire_q[i]);
    n_retire = 0;
}
void (*pgl_present_override)(const void *buf, int w, int h, int pitch);
static float gpu_ms, cpu_ms;
static double frame_t0;

#define TILE 64

// per-frame resources (double buffered so a frame can be built while the
// previous one is on screen)
#define NFRAMES     2
#define VB_BYTES    (6u << 20)          // vertices: 150k per frame
#define BCL_BYTES   (1u << 20)
#define REC_BYTES   (3u << 20)          // shader records + uniform streams
#define TALLOC_BYTES (8u << 20)

struct frame_res {
    struct v3d_bo vb, bcl, rec, out;
};
static struct frame_res fr[NFRAMES];
static int cur;
static struct v3d_bo rcl_bo, gen_bo, talloc_bo, tsda_bo, code_bo, defattr_bo;
static int W, H, TX, TY;
static int ok;
static uint32_t code_va[PGL_V_COUNT][3];   // VS, CS, FS code addresses
static uint32_t fx_code_va[PGL_FX_PROGRAM_COUNT];   // effect fragment programs (pgl_fx_shaders.h)
static int fx_log_on;                       // the frame's draws are being kept (effects in use)
static int fx_layer_open;                   // 1 + slot of the layer draws are going to
static int fx_fault;                        // PGL_FX_FAULT / PGL_FX_NOMEM: no effects until the next init
static int fx_usable(void);
static void fx_frame_begin(void);
static void fx_frame_end(void);
static void fx_shutdown(void);
static int fx_run_passes(float *ms);

// One draw with everything looked up: what the binner packets are made from.
// The frame's draws are also kept in a log while effects are in use, so a
// range of them can be run again into an off-screen target (pgl_fx).
struct draw_rec {
    uint32_t vb_va, count, fs_u;
    int vp_x, vp_y, vp_w, vp_h;                 // GL viewport (origin bottom-left, frame pixels)
    float depth_n, depth_f;
    uint16_t blend_src, blend_dst, depth_func;
    uint8_t variant, fx, blend, depth_test, depth_write, cull, color_mask, layer;
};

// Where draws go: the frame, or an off-screen target showing the frame
// rectangle (ox, oy, w / sx, h / sy) (top-left origin).
struct target {
    int w, h;                                   // pixels
    float ox, oy, sx, sy;
    struct { int x, y, w, h; float n, f; int valid; } vp;
};
static struct target main_tgt;


// frame building state
static struct v3d_cl bcl;
static uint8_t *rec_p;                  // next free byte in fr[cur].rec
static uint32_t rec_used;
static uint32_t vb_used;                // bytes
static int frame_draws, frame_overflow;
static float clear_rgba[4];
static float clear_z = 1.0f;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    pgl_log(b);
}

// ------------------------------------------------------------------ textures
enum { T_RASTER, T_LT, T_UB1, T_UB2, T_UIF_NO_XOR, T_UIF_XOR };

struct vtex {
    struct v3d_bo bo;
    int nlevels;                        // full chain allocated
    uint32_t offset[PGL_MAX_LEVELS], padded_h[PGL_MAX_LEVELS];
    uint8_t tiling[PGL_MAX_LEVELS];
    uint32_t ub_pad0;
    uint32_t state_va;                  // TEXTURE_SHADER_STATE (+32: SAMPLER_STATE)
    uint8_t *state_cpu;
    uint32_t unif_va[2];                // FS uniform streams: TEX, TEX_ATEST
    int state_levels, state_min, state_mag, state_ws, state_wt;   // what is packed
    int w0, h0;
};

static uint32_t align_u(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
static uint32_t minify(uint32_t v, int l) { v >>= l; return v ? v : 1; }
static uint32_t npot(uint32_t v) { uint32_t p = 1; while (p < v) p <<= 1; return p; }

// v3dv_image.c v3d_get_ub_pad() for cpp 4 (utile 4x4, UIF block 8x8)
#define PAGE_UB_ROWS 4
#define PAGE_UB_ROWS_TIMES_1_5 6
#define PAGE_CACHE_UB_ROWS 32
#define PAGE_CACHE_MINUS_1_5_UB_ROWS 26
static uint32_t ub_pad(uint32_t height)
{
    uint32_t height_ub = height / 8;
    uint32_t off = height_ub % PAGE_CACHE_UB_ROWS;
    if (off == 0) return 0;
    if (off < PAGE_UB_ROWS_TIMES_1_5) {
        if (height_ub < PAGE_CACHE_UB_ROWS) return 0;
        return PAGE_UB_ROWS_TIMES_1_5 - off;
    }
    if (off > PAGE_CACHE_MINUS_1_5_UB_ROWS) return PAGE_CACHE_UB_ROWS - off;
    return 0;
}

// v3dv_image.c v3d_setup_plane_slices() for a 2D RGBA8 (cpp 4) image.
static uint32_t setup_slices(struct vtex *vt, uint32_t w, uint32_t h, int levels)
{
    const uint32_t utile_w = 4, utile_h = 4, ub_w = 8, ub_h = 8, cpp = 4;
    // v3d_get_dimension_mpad(dim, 1, 1) * 2
    uint32_t pot_w = 2 * npot(minify(w, 1)), pot_h = 2 * npot(minify(h, 1));
    uint32_t offset = 0;
    for (int i = levels - 1; i >= 0; i--) {
        uint32_t lw, lh;
        if (i < 2) { lw = minify(w, i); lh = minify(h, i); }
        else { lw = minify(pot_w, i); lh = minify(pot_h, i); }
        uint8_t tiling;
        uint32_t pad = 0;
        if (lw <= utile_w || lh <= utile_h) {
            tiling = T_LT; lw = align_u(lw, utile_w); lh = align_u(lh, utile_h);
        } else if (lw <= ub_w) {
            tiling = T_UB1; lw = align_u(lw, ub_w); lh = align_u(lh, ub_h);
        } else if (lw <= 2 * ub_w) {
            tiling = T_UB2; lw = align_u(lw, 2 * ub_w); lh = align_u(lh, ub_h);
        } else {
            lw = align_u(lw, 4 * ub_w); lh = align_u(lh, ub_h);
            pad = ub_pad(lh);
            lh += pad * ub_h;
            tiling = ((lh / ub_h) % (32768 / 1024)) == 0 ? T_UIF_XOR : T_UIF_NO_XOR;
        }
        if (i == 0) vt->ub_pad0 = pad;
        vt->tiling[i] = tiling;
        vt->offset[i] = offset;
        vt->padded_h[i] = lh;
        uint32_t size = lh * lw * cpp;
        if (i == 1 && lw > 4 * ub_w && lh > PAGE_CACHE_MINUS_1_5_UB_ROWS * ub_h)
            size = align_u(size, 4096);
        offset += size;
    }
    uint32_t total = offset;
    uint32_t align_off = align_u(vt->offset[0], 4096) - vt->offset[0];
    if (align_off) {
        total += align_off;
        for (int i = 0; i < levels; i++) vt->offset[i] += align_off;
    }
    return total;
}

// v3d_tiling.c pixel offsets, cpp = 4
static inline uint32_t utile_off(uint32_t x, uint32_t y) { return x * 4 + y * 16; }
static inline uint32_t lt_off(uint32_t x, uint32_t y)
{
    return 64 * ((x >> 2) + (y >> 2)) + utile_off(x & 3, y & 3);
}
static inline uint32_t ublinear_off(uint32_t x, uint32_t y, uint32_t ncol)
{
    return 256 * ((y >> 3) * ncol + (x >> 3)) + ((x & 4) ? 64 : 0) + ((y & 4) ? 128 : 0) +
           utile_off(x & 3, y & 3);
}
static inline uint32_t uif_off(uint32_t image_h, uint32_t x, uint32_t y, int do_xor)
{
    uint32_t mb_x = x >> 3, mb_y = y >> 3;
    uint32_t px = x & 7, py = y & 7;
    if (do_xor && ((mb_x / 4) & 1)) mb_y ^= 0x10;
    uint32_t mb_h = align_u(image_h, 8) >> 3;
    uint32_t mb_id = ((mb_x / 4) * ((mb_h - 1) * 4)) + mb_x + mb_y * 4;
    return mb_id * 256 + ((py >= 4) ? 128 : 0) + ((px >= 4) ? 64 : 0) + utile_off(px & 3, py & 3);
}

static void store_level(struct vtex *vt, int level, const uint32_t *src, int sw,
                        int x0, int y0, int w, int h)
{
    uint8_t *base = (uint8_t *)vt->bo.map + vt->offset[level];
    uint32_t ph = vt->padded_h[level];
    int t = vt->tiling[level];
    for (int y = y0; y < y0 + h; y++) {
        const uint32_t *s = src + (size_t)y * sw;
        for (int x = x0; x < x0 + w; x++) {
            uint32_t o;
            switch (t) {
            case T_LT:  o = lt_off((uint32_t)x, (uint32_t)y); break;
            case T_UB1: o = ublinear_off((uint32_t)x, (uint32_t)y, 1); break;
            case T_UB2: o = ublinear_off((uint32_t)x, (uint32_t)y, 2); break;
            case T_UIF_XOR: o = uif_off(ph, (uint32_t)x, (uint32_t)y, 1); break;
            default:    o = uif_off(ph, (uint32_t)x, (uint32_t)y, 0); break;
            }
            *(volatile uint32_t *)(base + o) = s[x];
        }
    }
}

static int full_levels(int w, int h)
{
    int n = 1;
    while ((w > 1 || h > 1) && n < PGL_MAX_LEVELS) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; n++; }
    return n;
}

static int is_mip_filter(int f)
{
    return f == GL_NEAREST_MIPMAP_NEAREST || f == GL_LINEAR_MIPMAP_NEAREST ||
           f == GL_NEAREST_MIPMAP_LINEAR || f == GL_LINEAR_MIPMAP_LINEAR;
}

// (Re)pack TEXTURE_SHADER_STATE + SAMPLER_STATE + the FS uniform streams
// when the level count or the GL parameters changed.
static void pack_state(struct pgl_tex *t, struct vtex *vt)
{
    int levels = t->levels;
    if (vt->state_levels == levels && vt->state_min == t->min_filter && vt->state_mag == t->mag_filter &&
        vt->state_ws == t->wrap_s && vt->state_wt == t->wrap_t)
        return;
#ifdef PGL_NO_MIPS
    int mip = 0;
#else
    int mip = is_mip_filter(t->min_filter) && levels > 1;
#endif
    struct V3D42_TEXTURE_SHADER_STATE ts = {
        .level_0_is_strictly_uif = vt->tiling[0] == T_UIF_XOR || vt->tiling[0] == T_UIF_NO_XOR,
        .level_0_xor_enable = vt->tiling[0] == T_UIF_XOR,
        .base_level = 0,
        .max_level = mip ? (uint32_t)(levels - 1) : 0,
        .swizzle_r = SWIZZLE_RED, .swizzle_g = SWIZZLE_GREEN,
        .swizzle_b = SWIZZLE_BLUE, .swizzle_a = SWIZZLE_ALPHA,
        .texture_type = 4,                           // TEXTURE_DATA_FORMAT_RGBA8
        .image_depth = 1,
        .image_height = (uint32_t)vt->h0,
        .image_width = (uint32_t)vt->w0,
        .array_stride_64_byte_aligned = align_u(vt->offset[0] + vt->padded_h[0] * align_u((uint32_t)vt->w0, 4) * 4, 64) / 64,
        .texture_base_pointer = vt->bo.offset + vt->offset[0],
    };
    if (ts.level_0_is_strictly_uif) { ts.level_0_ub_pad = vt->ub_pad0; ts.extended = 1; }
    V3D42_TEXTURE_SHADER_STATE_pack(0, vt->state_cpu, &ts);

    int minf = t->min_filter;
    struct V3D42_SAMPLER_STATE ss = {
        .mag_filter_nearest = t->mag_filter == GL_NEAREST,
        .min_filter_nearest = minf == GL_NEAREST || minf == GL_NEAREST_MIPMAP_NEAREST || minf == GL_NEAREST_MIPMAP_LINEAR,
        .mip_filter_nearest = !(minf == GL_NEAREST_MIPMAP_LINEAR || minf == GL_LINEAR_MIPMAP_LINEAR),
        .min_level_of_detail = 0,
        .max_level_of_detail = mip ? (float)(levels - 1) : 0,
        .wrap_s = t->wrap_s == GL_REPEAT ? V3D_WRAP_MODE_REPEAT : V3D_WRAP_MODE_CLAMP,
        .wrap_t = t->wrap_t == GL_REPEAT ? V3D_WRAP_MODE_REPEAT : V3D_WRAP_MODE_CLAMP,
        .wrap_r = V3D_WRAP_MODE_REPEAT,
        .depth_compare_function = V3D_COMPARE_FUNC_NEVER,
    };
    V3D42_SAMPLER_STATE_pack(0, vt->state_cpu + 32, &ss);

    // FS uniform streams for this texture (TEX at +64, TEX_ATEST at +96)
    for (int v = 0; v < 2; v++) {
        const struct pgl_shader_variant *sv = &pgl_variants[v];
        volatile uint32_t *u = (volatile uint32_t *)(vt->state_cpu + 64 + 32 * v);
        for (uint32_t i = 0; i < sv->fs_unif_count; i++) {
            uint32_t d = sv->fs_unif[i].data;
            switch (sv->fs_unif[i].type) {
            case PGL_U_TMU_P0: u[i] = vt->state_va + PGL_U_DATA_BITS(d); break;
            case PGL_U_TMU_P1: u[i] = vt->state_va + 32 + PGL_U_DATA_BITS(d); break;
            default:           u[i] = d; break;
            }
        }
        u[sv->fs_unif_count] = 0;                    // prefetch pad
        vt->unif_va[v] = vt->state_va + 64 + 32 * v;
    }
    vt->state_levels = levels;
    vt->state_min = t->min_filter;
    vt->state_mag = t->mag_filter;
    vt->state_ws = t->wrap_s;
    vt->state_wt = t->wrap_t;
}

void pglb_tex_delete(struct pgl_tex *t)
{
    struct vtex *vt = t->be;
    if (!vt) return;
    bo_retire(&vt->bo);
    free(vt);
    t->be = 0;
    n_tex--;
}

void pglb_tex_update(struct pgl_tex *t, int level, int x, int y, int w, int h)
{
    if (!ok) return;
    struct vtex *vt = t->be;
    if (level == 0 && vt && (vt->w0 != t->w[0] || vt->h0 != t->h[0])) {
        pglb_tex_delete(t);                      // size changed: new storage, old retired
        vt = 0;
    }
    if (!vt) {
        if (level != 0) return;
        vt = calloc(1, sizeof *vt);
        if (!vt) return;
        vt->w0 = t->w[0];
        vt->h0 = t->h[0];
        vt->nlevels = full_levels(vt->w0, vt->h0);
        uint32_t size = setup_slices(vt, (uint32_t)vt->w0, (uint32_t)vt->h0, vt->nlevels);
        // one BO: the mip chain, then texture + sampler state and the two
        // FS uniform streams (128 bytes, 64-byte aligned) after it
        uint32_t state_off = align_u(size, 64);
        if (v3d_bo_create(&vt->bo, state_off + 128)) {
            logf_("pgl: out of GPU memory for a %dx%d texture\n", vt->w0, vt->h0);
            free(vt);
            return;
        }
        vt->state_va = vt->bo.offset + state_off;
        vt->state_cpu = (uint8_t *)vt->bo.map + state_off;
        vt->state_levels = -1;
        t->be = vt;
        n_tex++;
    }
    if (level >= vt->nlevels || !t->data[level]) return;
    n_upd++;
    store_level(vt, level, t->data[level], t->w[level], x, y, w, h);
    vt->state_levels = -1;                       // repack (level count may change)
}

// ------------------------------------------------------------------ init
int pglb_init(int w, int h)
{
    W = w; H = h;
    TX = (w + TILE - 1) / TILE;
    TY = (h + TILE - 1) / TILE;
    pgl_clip_vk = 1;                             // front-end emits Vulkan clip space
    if (!v3d_up()) { logf_("pgl: V3D is not up\n"); return -1; }
    for (int i = 0; i < NFRAMES; i++) {
        if (v3d_bo_create(&fr[i].vb, VB_BYTES) || v3d_bo_create(&fr[i].bcl, BCL_BYTES) ||
            v3d_bo_create(&fr[i].rec, REC_BYTES) ||
            v3d_bo_create_flags(&fr[i].out, (uint32_t)(w * h * 4), PIN_BO_SCANOUT)) {
            logf_("pgl: out of GPU memory (frame buffers)\n");
            return -1;
        }
    }
    if (v3d_bo_create(&rcl_bo, 64 * 1024) || v3d_bo_create(&gen_bo, 4096) ||
        v3d_bo_create(&talloc_bo, TALLOC_BYTES) || v3d_bo_create(&tsda_bo, (uint32_t)(TX * TY * 256 + 4096)) ||
        v3d_bo_create(&code_bo, 64 * 1024) || v3d_bo_create(&defattr_bo, 4096)) {
        logf_("pgl: out of GPU memory\n");
        return -1;
    }
    // shader code: each stage 256-byte aligned, padded with the BO's zeros
    uint32_t off = 0;
    for (int v = 0; v < PGL_V_COUNT; v++) {
        const struct pgl_shader_variant *sv = &pgl_variants[v];
        const uint64_t *src[3] = { sv->vs_code, sv->cs_code, sv->fs_code };
        uint32_t len[3] = { sv->vs_len, sv->cs_len, sv->fs_len };
        for (int s = 0; s < 3; s++) {
            volatile uint64_t *d = (volatile uint64_t *)((uint8_t *)code_bo.map + off);
            for (uint32_t i = 0; i < len[s]; i++) d[i] = src[s][i];
            code_va[v][s] = code_bo.offset + off;
            off = align_u(off + len[s] * 8 + 64, 256);
        }
    }
    for (int i = 0; i < PGL_FX_PROGRAM_COUNT; i++) {   // effect fragment programs, same rules
        const struct pgl_fx_program *fp = &pgl_fx_programs[i];
        if (off + fp->fs_len * 8 + 64 > code_bo.size) { fx_fault = PGL_FX_NOMEM; break; }
        volatile uint64_t *c = (volatile uint64_t *)((uint8_t *)code_bo.map + off);
        for (uint32_t k = 0; k < fp->fs_len; k++) c[k] = fp->fs_code[k];
        fx_code_va[i] = code_bo.offset + off;
        off = align_u(off + fp->fs_len * 8 + 64, 256);
    }
    volatile uint32_t *d = defattr_bo.map;
    for (int i = 0; i < 16; i++) { d[i * 4] = 0; d[i * 4 + 1] = 0; d[i * 4 + 2] = 0; d[i * 4 + 3] = 0x3f800000u; }
    ok = 1;
    logf_("pgl: V3D back-end %dx%d, %dx%d tiles\n", w, h, TX, TY);
    return 0;
}

// ------------------------------------------------------------------ frame
static void bin_begin(struct v3d_cl *cl, int w, int h)
{
    cl_emit(cl, NUMBER_OF_LAYERS, l) { l.number_of_layers = 1; }
    cl_emit(cl, TILE_BINNING_MODE_CFG, c) {
        c.width_in_pixels = (uint32_t)w;
        c.height_in_pixels = (uint32_t)h;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
        c.tile_allocation_initial_block_size = TILE_ALLOCATION_INITIAL_BLOCK_SIZE_128B;
        c.tile_allocation_block_size = TILE_ALLOCATION_BLOCK_SIZE_64B;
    }
    cl_emit(cl, FLUSH_VCD_CACHE, fl);
    cl_emit(cl, START_TILE_BINNING, b);
}

void pglb_begin_frame(void)
{
    if (!ok) return;
    struct frame_res *f = &fr[cur];
    frame_t0 = pgl_time();
    cl_init(&bcl, f->bcl.map, f->bcl.offset, f->bcl.size);
    rec_p = f->rec.map;
    rec_used = 0;
    vb_used = 0;
    frame_draws = 0;
    frame_overflow = 0;
    main_tgt = (struct target){ .w = W, .h = H, .sx = 1, .sy = 1 };
    fx_frame_begin();

    bin_begin(&bcl, W, H);
}

struct pgl_vtx *pglb_alloc(int n)
{
    if (!ok) return 0;
    uint32_t bytes = (uint32_t)n * (uint32_t)sizeof(struct pgl_vtx);
    if (vb_used + bytes > VB_BYTES) { frame_overflow = 1; return 0; }
    struct pgl_vtx *p = (struct pgl_vtx *)((uint8_t *)fr[cur].vb.map + vb_used);
    vb_used += bytes;
    return p;
}

static uint8_t *rec_alloc(uint32_t bytes, uint32_t align, uint32_t *va)
{
    uint32_t o = align_u(rec_used, align);
    if (o + bytes > REC_BYTES) return 0;
    rec_used = o + bytes;
    *va = fr[cur].rec.offset + o;
    return (uint8_t *)fr[cur].rec.map + o;
}

static uint32_t f2u(float f) { union { float f; uint32_t u; } x = { f }; return x.u; }

// Viewport in V3D terms (top-left origin, pixels)
struct vpx { float x, y, w, h, n, f; };

static uint32_t write_unif(const struct pgl_uniform *un, uint32_t count, const struct vpx *v)
{
    uint32_t va;
    volatile uint32_t *u = (volatile uint32_t *)rec_alloc((count + 1) * 4, 16, &va);
    if (!u) return 0;
    for (uint32_t i = 0; i < count; i++) {
        switch (un[i].type) {
        case PGL_U_VP_X_SCALE:  u[i] = f2u(v->w * 0.5f * 256.0f); break;
        case PGL_U_VP_Y_SCALE:  u[i] = f2u(v->h * 0.5f * 256.0f); break;
        case PGL_U_VP_Z_SCALE:  u[i] = f2u(v->f - v->n); break;
        case PGL_U_VP_Z_OFFSET: u[i] = f2u(v->n); break;
        default:                u[i] = un[i].data; break;
        }
    }
    u[count] = 0;
    return va;
}

static const uint8_t blend_map(int gl)
{
    switch (gl) {
    case GL_ZERO: return V3D_BLEND_FACTOR_ZERO;
    case GL_ONE: return V3D_BLEND_FACTOR_ONE;
    case GL_SRC_COLOR: return V3D_BLEND_FACTOR_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return V3D_BLEND_FACTOR_INV_SRC_COLOR;
    case GL_DST_COLOR: return V3D_BLEND_FACTOR_DST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return V3D_BLEND_FACTOR_INV_DST_COLOR;
    case GL_SRC_ALPHA: return V3D_BLEND_FACTOR_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return V3D_BLEND_FACTOR_INV_SRC_ALPHA;
    case GL_DST_ALPHA: return V3D_BLEND_FACTOR_DST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return V3D_BLEND_FACTOR_INV_DST_ALPHA;
    case GL_SRC_ALPHA_SATURATE: return V3D_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    }
    return V3D_BLEND_FACTOR_ONE;
}

static void emit_draw(struct v3d_cl *cl, struct target *tg, const struct draw_rec *d)
{
    const struct pgl_shader_variant *sv = &pgl_variants[d->variant];
    // viewport (GL bottom-left -> V3D top-left), in the target's pixels
    struct vpx v = {
        ((float)d->vp_x - tg->ox) * tg->sx, ((float)(H - (d->vp_y + d->vp_h)) - tg->oy) * tg->sy,
        (float)d->vp_w * tg->sx, (float)d->vp_h * tg->sy,
        d->depth_n, d->depth_f,
    };
    if (v.w <= 0 || v.h <= 0) return;

    if (!tg->vp.valid || tg->vp.x != d->vp_x || tg->vp.y != d->vp_y ||
        tg->vp.w != d->vp_w || tg->vp.h != d->vp_h ||
        tg->vp.n != d->depth_n || tg->vp.f != d->depth_f) {
        int cx = (int)v.x, cy = (int)v.y, cw = (int)v.w, ch = (int)v.h;
        if (tg != &main_tgt) {                   // scaled: cover every pixel the viewport touches
            float x1 = v.x + v.w, y1 = v.y + v.h;
            cx = (int)(v.x < 0 ? v.x - 1 : v.x); cy = (int)(v.y < 0 ? v.y - 1 : v.y);
            cw = (int)(x1 + 0.999f) - cx; ch = (int)(y1 + 0.999f) - cy;
        }
        if (cx < 0) { cw += cx; cx = 0; }
        if (cy < 0) { ch += cy; cy = 0; }
        if (cx + cw > tg->w) cw = tg->w - cx;
        if (cy + ch > tg->h) ch = tg->h - cy;
        if (cw <= 0 || ch <= 0) return;
        cl_emit(cl, CLIP_WINDOW, c) {
            c.clip_window_left_pixel_coordinate = (uint32_t)cx;
            c.clip_window_bottom_pixel_coordinate = (uint32_t)cy;
            c.clip_window_width_in_pixels = (uint32_t)cw;
            c.clip_window_height_in_pixels = (uint32_t)ch;
        }
        cl_emit(cl, CLIPPER_XY_SCALING, c) {
            c.viewport_half_width_in_1_256th_of_pixel = v.w * 0.5f * 256.0f;
            c.viewport_half_height_in_1_256th_of_pixel = v.h * 0.5f * 256.0f;
        }
        cl_emit(cl, CLIPPER_Z_SCALE_AND_OFFSET, c) {
            c.viewport_z_scale_zc_to_zs = v.f - v.n;
            c.viewport_z_offset_zc_to_zs = v.n;
        }
        cl_emit(cl, CLIPPER_Z_MIN_MAX_CLIPPING_PLANES, c) {
            c.minimum_zw = v.n < v.f ? v.n : v.f;
            c.maximum_zw = v.n < v.f ? v.f : v.n;
        }
        // The fine offsets are unsigned (22 bits, 1/256 pixel): a centre left of or above the
        // target goes into the signed coarse part, in blocks of 64 pixels (as Mesa's v3dx_emit.c
        // does). An off-screen target that shows a part of the frame right of or below the
        // middle has such a centre; packed as it was, its draws landed far outside the target.
        float fine_x = v.x + v.w * 0.5f, fine_y = v.y + v.h * 0.5f;
        int coarse_x = 0, coarse_y = 0;
        if (fine_x < 0) { coarse_x = -(int)((-fine_x + 63.999f) / 64.0f); fine_x -= 64.0f * (float)coarse_x; }
        if (fine_y < 0) { coarse_y = -(int)((-fine_y + 63.999f) / 64.0f); fine_y -= 64.0f * (float)coarse_y; }
        cl_emit(cl, VIEWPORT_OFFSET, c) {
            c.fine_x = fine_x;
            c.coarse_x = coarse_x;
            c.fine_y = fine_y;
            c.coarse_y = coarse_y;
        }
        if (!tg->vp.valid) {
            cl_emit(cl, OCCLUSION_QUERY_COUNTER, q);
            cl_emit(cl, LINE_WIDTH, lw) { lw.line_width = 1.0f; }
        }
        tg->vp.x = d->vp_x; tg->vp.y = d->vp_y; tg->vp.w = d->vp_w; tg->vp.h = d->vp_h;
        tg->vp.n = d->depth_n; tg->vp.f = d->depth_f;
        tg->vp.valid = 1;
    }

    // uniform streams + shader record
    uint32_t vs_u = write_unif(sv->vs_unif, sv->vs_unif_count, &v);
    uint32_t cs_u = write_unif(sv->cs_unif, sv->cs_unif_count, &v);
    uint32_t fs_u = d->fs_u ? d->fs_u : write_unif(0, 0, &v);
    uint32_t rec_va;
    uint32_t rec_len = V3D42_GL_SHADER_STATE_RECORD_length + sv->num_attrs * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length;
    uint8_t *r = rec_alloc(rec_len, 64, &rec_va);
    if (!r || !vs_u || !cs_u || !fs_u) { frame_overflow = 1; return; }
    struct V3D42_GL_SHADER_STATE_RECORD rec = *sv->record;
    rec.address_of_default_attribute_values = defattr_bo.offset;
    rec.vertex_shader_code_address = code_va[d->variant][0];
    rec.vertex_shader_uniforms_address = vs_u;
    rec.coordinate_shader_code_address = code_va[d->variant][1];
    rec.coordinate_shader_uniforms_address = cs_u;
    rec.fragment_shader_code_address = code_va[d->variant][2];
    rec.fragment_shader_uniforms_address = fs_u;
    if (d->fx) {                                 // the TEX stages and record with another fragment program
        const struct pgl_fx_program *fp = &pgl_fx_programs[d->fx - 1];
        rec.fragment_shader_code_address = fx_code_va[d->fx - 1];
        rec.fragment_shader_4_way_threadable = fp->threads4;
        rec.fragment_shader_start_in_final_thread_section = fp->single_seg;
        rec.fragment_shader_uses_real_pixel_centre_w_in_addition_to_centroid_w2 = fp->uses_center_w;
    }
    uint8_t tmp[V3D42_GL_SHADER_STATE_RECORD_length + 4 * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length];
    V3D42_GL_SHADER_STATE_RECORD_pack(0, tmp, &rec);
    for (uint32_t i = 0; i < sv->num_attrs; i++) {
        struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD a = sv->attrs[i];
        a.address = d->vb_va + sv->attr_offset[i];
        a.maximum_index = d->count;
        V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_pack(0, tmp + V3D42_GL_SHADER_STATE_RECORD_length +
                                                    i * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length, &a);
    }
    for (uint32_t i = 0; i < rec_len; i++) ((volatile uint8_t *)r)[i] = tmp[i];

    // per-draw packets (v3dv order)
    cl_emit(cl, VCM_CACHE_SIZE, vc) {
        vc.number_of_16_vertex_batches_for_binning = 4;
        vc.number_of_16_vertex_batches_for_rendering = 4;
    }
    cl_emit(cl, GL_SHADER_STATE, g) { g.address = rec_va; g.number_of_attribute_arrays = sv->num_attrs; }
    cl_emit(cl, CFG_BITS, c) {
        // pgl culls in GL terms (front = counter-clockwise, y up). On hardware
        // the first version (clockwise_primitives = 0) culled the wrong side:
        // world invisible, models inside-out. So GL-front is "forward" with
        // clockwise_primitives = 1 here.
        c.enable_forward_facing_primitive = !(d->cull == 1 || d->cull == 3);
        c.enable_reverse_facing_primitive = !(d->cull == 2 || d->cull == 3);
        c.clockwise_primitives = 1;
        c.line_rasterization = 1;
        c.depth_test_function = d->depth_test ? (enum V3D42_Compare_Function)(d->depth_func - GL_NEVER)
                                              : V3D_COMPARE_FUNC_ALWAYS;
        c.z_updates_enable = d->depth_write;
        c.early_z_enable = 0;
        c.early_z_updates_enable = 0;
        c.blend_enable = d->blend;
        c.direct3d_provoking_vertex = 1;
    }
    cl_emit(cl, ZERO_ALL_FLAT_SHADE_FLAGS, z);
    cl_emit(cl, ZERO_ALL_NON_PERSPECTIVE_FLAGS, z);
    cl_emit(cl, ZERO_ALL_CENTROID_FLAGS, z);
    if (d->blend) {
        cl_emit(cl, BLEND_ENABLES, be) { be.mask = 1; }
        cl_emit(cl, BLEND_CFG, b) {
            b.color_blend_src_factor = blend_map(d->blend_src);
            b.color_blend_dst_factor = blend_map(d->blend_dst);
            b.color_blend_mode = 0;
            b.alpha_blend_src_factor = blend_map(d->blend_src);
            b.alpha_blend_dst_factor = blend_map(d->blend_dst);
            b.alpha_blend_mode = 0;
            b.render_target_mask = 1;
        }
    }
    cl_emit(cl, POINT_SIZE, p) { p.point_size = 1.0f; }
    cl_emit(cl, SAMPLE_STATE, s) { s.mask = 15; s.coverage = 1.0f; }
    cl_emit(cl, COLOR_WRITE_MASKS, m) { m.mask = 0xFFF0u | (~(uint32_t)d->color_mask & 0xFu); }
    cl_emit(cl, VERTEX_ARRAY_PRIMS, p) {
        p.mode = V3D_PRIM_TRIANGLES;
        p.length = d->count;
        p.index_of_first_vertex = 0;
    }
}

// The uniform stream of an effect program: constants, the caller's parameters
// and the addresses of the texture and sampler state of its one or two
// textures, in the order the code reads them (pgl_fx_shaders.h).
static uint32_t write_fx_unif(const struct pgl_fx_program *fp, const float *params,
                              const struct vtex *t0, const struct vtex *t1)
{
    uint32_t va;
    volatile uint32_t *u = (volatile uint32_t *)rec_alloc((fp->fs_unif_count + 1) * 4, 16, &va);
    if (!u) return 0;
    for (uint32_t i = 0; i < fp->fs_unif_count; i++) {
        const struct pgl_fx_uniform *un = &fp->fs_unif[i];
        const struct vtex *t = un->tex ? t1 : t0;
        switch (un->type) {
        case PGL_FXU_PARAM:  u[i] = f2u(params[un->data]); break;
        case PGL_FXU_TMU_P0: u[i] = t->state_va + un->data; break;
        case PGL_FXU_TMU_P1: u[i] = t->state_va + 32 + un->data; break;
        default:             u[i] = un->data; break;
        }
    }
    u[fp->fs_unif_count] = 0;                    // prefetch pad
    return va;
}

static void log_draw(const struct draw_rec *d);

void pglb_draw(const struct pgl_state *st, struct pgl_vtx *first, int count)
{
    if (!ok || count < 3) return;
    int variant = st->variant;
    struct vtex *vt = 0;
    if (variant != PGL_V_COLOR) {
        vt = st->tex ? st->tex->be : 0;
        if (!vt) { variant = PGL_V_COLOR; n_nobe++; }
        else pack_state(st->tex, vt);
    }
    struct draw_rec d = {
        .vb_va = fr[cur].vb.offset + (uint32_t)((uint8_t *)first - (uint8_t *)fr[cur].vb.map),
        .count = (uint32_t)count,
        .fs_u = vt ? vt->unif_va[variant == PGL_V_TEX_ATEST ? 1 : 0] : 0,
        .vp_x = st->vp_x, .vp_y = st->vp_y, .vp_w = st->vp_w, .vp_h = st->vp_h,
        .depth_n = st->depth_n, .depth_f = st->depth_f,
        .blend_src = st->blend_src, .blend_dst = st->blend_dst, .depth_func = st->depth_func,
        .variant = (uint8_t)variant, .blend = st->blend, .depth_test = st->depth_test,
        .depth_write = st->depth_write, .cull = st->cull, .color_mask = st->color_mask,
        .layer = st->layer,
    };
    if (st->fx) {
        // The vertices carry the program's own meaning of colour and texture
        // coordinates: if it cannot run, the draw is left out, not drawn plain.
        if (!vt || !fx_usable() || !st->fx_params || st->fx > PGL_FX_PROGRAM_COUNT) return;
        const struct pgl_fx_program *fp = &pgl_fx_programs[st->fx - 1];
        struct vtex *vt2 = 0;
        if (fp->num_tex > 1) {
            vt2 = st->tex2 ? st->tex2->be : 0;
            if (!vt2) return;
            pack_state(st->tex2, vt2);
        }
        d.fs_u = write_fx_unif(fp, st->fx_params, vt, vt2);
        if (!d.fs_u) { frame_overflow = 1; return; }
        d.fx = st->fx;
        d.variant = PGL_V_TEX;
    }
    if (fx_log_on) log_draw(&d);
    if (d.layer && fx_layer_open) return;        // drawn by the layer's own job
    d.layer = 0;
    emit_draw(&bcl, &main_tgt, &d);
    frame_draws++;
}

void pglb_clear(unsigned mask, const float rgba[4], float depth)
{
    // The render CL clears every tile at the start of the frame; a clear
    // after draws in the same frame is not supported (GLQuake doesn't).
    if (mask & GL_COLOR_BUFFER_BIT) memcpy(clear_rgba, rgba, sizeof clear_rgba);
    if (mask & GL_DEPTH_BUFFER_BIT) clear_z = depth;
}

static uint32_t pack_rgba8(const float *c)
{
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) {
        float v = c[i] < 0 ? 0 : c[i] > 1 ? 1 : c[i];
        r |= (uint32_t)(v * 255.0f + 0.5f) << (8 * i);
    }
    return r;
}

static unsigned fail_count;

// Build the render list for one job (clear, render every tile, store colour)
// and run bin + render. The frame stores raster XRGB for the HVS; an
// off-screen target stores RGBA in the texture's own tiling so the TMU can
// sample it.
struct store {
    uint32_t address;
    int memory_format, r_b_swap;
    uint32_t height_in_ub_or_stride;
};
static int run_job(struct v3d_cl *b, int w, int h, const struct store *so, const float *clear, float *ms)
{
    int tx = (w + TILE - 1) / TILE, ty = (h + TILE - 1) / TILE;
    struct v3d_cl rcl, gen;
    cl_init(&rcl, rcl_bo.map, rcl_bo.offset, rcl_bo.size);
    cl_init(&gen, gen_bo.map, gen_bo.offset, gen_bo.size);

    uint32_t gen_start = cl_addr(&gen);
    cl_emit(&gen, TILE_COORDINATES_IMPLICIT, t);
    cl_emit(&gen, END_OF_LOADS, e);
    cl_emit(&gen, PRIM_LIST_FORMAT, p) { p.primitive_type = LIST_TRIANGLES; }
    cl_emit(&gen, SET_INSTANCEID, si) { si.instance_id = 0; }
    cl_emit(&gen, BRANCH_TO_IMPLICIT_TILE_LIST, br);
    cl_emit(&gen, STORE_TILE_BUFFER_GENERAL, st) {
        st.buffer_to_store = RENDER_TARGET_0;
        st.address = so->address;
        st.output_image_format = V3D_OUTPUT_IMAGE_FORMAT_RGBA8;
        st.memory_format = (enum V3D42_Memory_Format)so->memory_format;
        st.clear_buffer_being_stored = 1;
        st.r_b_swap = so->r_b_swap;              // XRGB words for the HVS
        st.height_in_ub_or_stride = so->height_in_ub_or_stride;
        st.decimate_mode = V3D_DECIMATE_MODE_SAMPLE_0;
    }
    cl_emit(&gen, END_OF_TILE_MARKER, e);
    cl_emit(&gen, RETURN_FROM_SUB_LIST, r);
    uint32_t gen_end = cl_addr(&gen);

    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COMMON, c) {
        c.early_z_disable = 1;
        c.early_depth_stencil_clear = 1;
        c.internal_depth_type = V3D_INTERNAL_TYPE_DEPTH_24;
        c.image_width_pixels = (uint32_t)w;
        c.image_height_pixels = (uint32_t)h;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1, c) {
        c.clear_color_low_32_bits = pack_rgba8(clear);        // byte 0 = R
        c.render_target_number = 0;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COLOR, c) {
        c.render_target_0_internal_bpp = V3D_INTERNAL_BPP_32;
        c.render_target_0_internal_type = V3D_INTERNAL_TYPE_8;
        c.render_target_0_clamp = V3D_RENDER_TARGET_CLAMP_NONE;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES, c) { c.z_clear_value = clear_z; c.stencil_clear_value = 0; }
    cl_emit(&rcl, TILE_LIST_INITIAL_BLOCK_SIZE, c) {
        c.use_auto_chained_tile_lists = 1;
        c.size_of_first_block_in_chained_tile_lists = TILE_ALLOCATION_BLOCK_SIZE_128B;
    }
    cl_emit(&rcl, MULTICORE_RENDERING_SUPERTILE_CFG, c) {
        c.number_of_bin_tile_lists = 1;
        c.total_frame_width_in_tiles = (uint32_t)tx;
        c.total_frame_height_in_tiles = (uint32_t)ty;
        c.supertile_width_in_tiles = 1;
        c.supertile_height_in_tiles = 1;
        c.total_frame_width_in_supertiles = (uint32_t)tx;
        c.total_frame_height_in_supertiles = (uint32_t)ty;
    }
    for (int i = 0; i < 2; i++) {                // initial clear + GFXH-1742 dummy store
        cl_emit(&rcl, TILE_COORDINATES, t) { t.tile_column_number = 0; t.tile_row_number = 0; }
        cl_emit(&rcl, END_OF_LOADS, e);
        cl_emit(&rcl, STORE_TILE_BUFFER_GENERAL, st) { st.buffer_to_store = NONE; }
        if (i == 0)
            cl_emit(&rcl, CLEAR_TILE_BUFFERS, c) { c.clear_z_stencil_buffer = 0; c.clear_all_render_targets = 1; }
        cl_emit(&rcl, END_OF_TILE_MARKER, e);
    }
    cl_emit(&rcl, FLUSH_VCD_CACHE, fl2);
    cl_emit(&rcl, MULTICORE_RENDERING_TILE_LIST_SET_BASE, l) { l.address = talloc_bo.offset; }
    cl_emit(&rcl, START_ADDRESS_OF_GENERIC_TILE_LIST, g) { g.start = gen_start; g.end = gen_end; }
    for (int y = 0; y < ty; y++)
        for (int x = 0; x < tx; x++)
            cl_emit(&rcl, SUPERTILE_COORDINATES, c) {
                c.column_number_in_supertiles = (uint32_t)x;
                c.row_number_in_supertiles = (uint32_t)y;
            }
    cl_emit(&rcl, END_OF_RENDERING, e);

    if (b->overflow || rcl.overflow || gen.overflow) return -100;   // list did not fit: not submitted
    struct v3d_submit_cl s = {
        .bcl_start = b->va, .bcl_end = cl_addr(b),
        .rcl_start = rcl.va, .rcl_end = cl_addr(&rcl),
        .qma = talloc_bo.offset, .qms = talloc_bo.size,
        .qts = tsda_bo.offset,
    };
    double t0 = pgl_time();
    int r = v3d_submit_cl(&s, 2000);
    if (ms) *ms = (float)((pgl_time() - t0) * 1000.0);
    return r;
}

// ------------------------------------------------------------------ effects (pgl/pgl_fx.h)
// Off-screen passes. Each is one more bin + render job before the frame's
// own, storing to a texture: a backdrop runs the frame's draws so far again
// into a target 1/4 the size (positions are in clip space, so only the
// viewport changes) and blurs it down, down, up; a layer runs the draws made
// while it was open into a target 1/2 the size. Jobs are submitted one after
// the other (submit waits), so they share the tile memory and one list buffer.
struct rt { struct vtex vt; struct pgl_tex pt; int valid; };   // an off-screen target is a 1-level texture
static struct rt bd_rt[PGL_FX_BACKDROPS][4], ly_rt[PGL_FX_LAYERS];
enum { PASS_BACKDROP, PASS_LAYER };
struct pass { int kind, slot, a, b, x, y, w, h; };              // draws [a, b) of the log; frame rectangle
#define FX_PASSES 16
static struct pass passes[FX_PASSES];
static int n_pass;
static struct draw_rec *dlog;
static int dlog_n, dlog_cap;
static int fx_armed;
static struct v3d_bo aux_bo;                                    // binner list of the pass being run
static struct { int slot, a, reuse, x, y, w, h; } lay;          // the open layer

static int fx_usable(void) { return ok && !fx_fault; }
int pglb_fx_supported(void) { return 1; }
int pglb_fx_fault(void) { return fx_fault; }
void pglb_fx_arm(void) { fx_armed = 1; }

static void fx_frame_begin(void)
{
    fx_log_on = fx_armed && !fx_fault;           // from the start of a frame, or not at all
    dlog_n = 0;
    n_pass = 0;
    fx_layer_open = 0;
}
static void fx_frame_end(void) { fx_layer_open = 0; }

static void log_draw(const struct draw_rec *d)
{
    if (dlog_n == dlog_cap) {
        int cap = dlog_cap ? dlog_cap * 2 : 1024;
        struct draw_rec *n = realloc(dlog, (size_t)cap * sizeof *n);
        if (!n) { fx_log_on = 0; n_pass = 0; return; }       // this frame goes without its passes
        dlog = n; dlog_cap = cap;
    }
    dlog[dlog_n++] = *d;
}

static void rt_free(struct rt *r)
{
    if (r->vt.bo.size) v3d_bo_free(&r->vt.bo);
    memset(r, 0, sizeof *r);
}

static int rt_ensure(struct rt *r, int w, int h)
{
    if (r->vt.bo.size && r->vt.w0 == w && r->vt.h0 == h) return 1;
    if (r->vt.bo.size) bo_retire(&r->vt.bo);     // a draw of this frame may still read it
    memset(r, 0, sizeof *r);
    r->vt.w0 = w; r->vt.h0 = h; r->vt.nlevels = 1;
    uint32_t size = setup_slices(&r->vt, (uint32_t)w, (uint32_t)h, 1);
    uint32_t state_off = align_u(size, 64);
    if (v3d_bo_create(&r->vt.bo, state_off + 128)) {
        logf_("pgl: out of GPU memory for a %dx%d effect target\n", w, h);
        memset(r, 0, sizeof *r);
        fx_fault = PGL_FX_NOMEM;
        return 0;
    }
    r->vt.state_va = r->vt.bo.offset + state_off;
    r->vt.state_cpu = (uint8_t *)r->vt.bo.map + state_off;
    r->vt.state_levels = -1;
    r->pt.w[0] = w; r->pt.h[0] = h; r->pt.levels = 1;
    r->pt.min_filter = r->pt.mag_filter = GL_LINEAR;
    r->pt.wrap_s = r->pt.wrap_t = GL_CLAMP;
    r->pt.be = &r->vt;
    pack_state(&r->pt, &r->vt);
    logf_("pgl: effect target %dx%d, tiling %d, %u rows stored, pad %u\n", w, h, r->vt.tiling[0],
          (unsigned)r->vt.padded_h[0], (unsigned)r->vt.ub_pad0);
    return 1;
}

static struct store rt_store(const struct rt *r)
{
    int uif = r->vt.tiling[0] == T_UIF_XOR || r->vt.tiling[0] == T_UIF_NO_XOR;
    // Mesa v3dvx_meta_common.c / v3dvx_cmd_buffer.c store: memory_format = slice->tiling,
    // height = slice->padded_height_of_output_image_in_uif_blocks for the UIF formats
    return (struct store){ r->vt.bo.offset + r->vt.offset[0], r->vt.tiling[0], 0,
                           uif ? r->vt.padded_h[0] / 8 : 0 };
}

static int half_up(int v) { v = (v + 1) / 2; return v < 8 ? 8 : v; }

struct pgl_tex *pglb_fx_backdrop(int slot, int x, int y, int w, int h, int reuse)
{
    if (!fx_usable() || !fx_log_on || fx_layer_open) return 0;
    struct rt *r = bd_rt[slot];
    int w0 = half_up(half_up(w)), h0 = half_up(half_up(h));
    int w1 = half_up(w0), h1 = half_up(h0);
    if (!rt_ensure(&r[0], w0, h0) || !rt_ensure(&r[1], w1, h1) ||
        !rt_ensure(&r[2], half_up(w1), half_up(h1)) || !rt_ensure(&r[3], w1, h1)) return 0;
    if (!(reuse && r[3].valid)) {
        if (n_pass == FX_PASSES) return 0;
        passes[n_pass++] = (struct pass){ PASS_BACKDROP, slot, 0, dlog_n, x, y, w, h };
    }
    return &r[3].pt;
}

int pglb_fx_layer_begin(int slot, int x, int y, int w, int h, int reuse)
{
    if (!fx_usable() || !fx_log_on || fx_layer_open) return 0;
    struct rt *r = &ly_rt[slot];
    if (!rt_ensure(r, half_up(w), half_up(h))) return 0;
    lay.slot = slot; lay.a = dlog_n; lay.reuse = reuse && r->valid;
    lay.x = x; lay.y = y; lay.w = w; lay.h = h;
    if (!lay.reuse && n_pass == FX_PASSES) return 0;
    fx_layer_open = slot + 1;
    return 1;
}

struct pgl_tex *pglb_fx_layer_end(int slot)
{
    if (fx_layer_open != slot + 1) return 0;
    fx_layer_open = 0;
    if (!lay.reuse)
        passes[n_pass++] = (struct pass){ PASS_LAYER, slot, lay.a, dlog_n, lay.x, lay.y, lay.w, lay.h };
    return &ly_rt[slot].pt;
}

// Run draws [a, b) of the log again into `dst`, which shows the frame
// rectangle (x, y, w, h). layer = 0: the frame's own draws; else that layer's.
static int replay_job(const struct pass *ps, struct rt *dst, int layer, const float *clear, float *ms)
{
    struct v3d_cl c;
    cl_init(&c, aux_bo.map, aux_bo.offset, aux_bo.size);
    bin_begin(&c, dst->vt.w0, dst->vt.h0);
    struct target tg = { .w = dst->vt.w0, .h = dst->vt.h0, .ox = (float)ps->x, .oy = (float)ps->y,
                         .sx = (float)dst->vt.w0 / (float)ps->w, .sy = (float)dst->vt.h0 / (float)ps->h };
    for (int i = ps->a; i < ps->b && i < dlog_n; i++)
        if (dlog[i].layer == layer) emit_draw(&c, &tg, &dlog[i]);
    cl_emit(&c, FLUSH, fl);
    struct store so = rt_store(dst);
    return run_job(&c, dst->vt.w0, dst->vt.h0, &so, clear, ms);
}

// Fill `dst` from `src` with one of the blur programs (a quad over the target).
static int blur_job(struct rt *src, struct rt *dst, int prog, float ox, float oy, float *ms)
{
    struct pgl_vtx *v = pglb_alloc(6);
    if (!v) return -100;
    static const float q[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++)                  // Vulkan clip space: y down, so (0,0) is the top-left texel
        v[i] = (struct pgl_vtx){ q[i][0] * 2 - 1, q[i][1] * 2 - 1, 0, 1, q[i][0], q[i][1], 1, 1, 1, 1 };
    float params[2] = { ox, oy };
    struct draw_rec d = {
        .vb_va = fr[cur].vb.offset + (uint32_t)((uint8_t *)v - (uint8_t *)fr[cur].vb.map),
        .count = 6,
        .fs_u = write_fx_unif(&pgl_fx_programs[prog - 1], params, &src->vt, 0),
        .vp_x = 0, .vp_y = H - dst->vt.h0, .vp_w = dst->vt.w0, .vp_h = dst->vt.h0,
        .depth_n = 0, .depth_f = 1, .depth_func = GL_LESS,
        .variant = PGL_V_TEX, .fx = (uint8_t)prog, .color_mask = 15,
    };
    if (!d.fs_u) return -100;
    struct v3d_cl c;
    cl_init(&c, aux_bo.map, aux_bo.offset, aux_bo.size);
    bin_begin(&c, dst->vt.w0, dst->vt.h0);
    struct target tg = { .w = dst->vt.w0, .h = dst->vt.h0, .sx = 1, .sy = 1 };
    emit_draw(&c, &tg, &d);
    cl_emit(&c, FLUSH, fl);
    static const float zero[4];
    struct store so = rt_store(dst);
    return run_job(&c, dst->vt.w0, dst->vt.h0, &so, zero, ms);
}

// All the frame's passes, in the order they were asked for (a later one may
// read an earlier one's texture). 0 = fine; else the failing job's code and
// the rest is skipped.
static int fx_run_passes(float *ms)
{
    if (!n_pass || !fx_log_on) return 0;
    if (!aux_bo.size && v3d_bo_create(&aux_bo, BCL_BYTES)) {
        logf_("pgl: out of GPU memory (effect lists)\n");
        fx_fault = PGL_FX_NOMEM;
        return 0;                                // not a GPU fault: this frame goes without
    }
    static const float zero[4];
    for (int i = 0; i < n_pass; i++) {
        const struct pass *ps = &passes[i];
        float t = 0;
        int r;
        if (ps->kind == PASS_LAYER) {
            struct rt *d = &ly_rt[ps->slot];
            r = replay_job(ps, d, ps->slot + 1, zero, &t); *ms += t;
            if (r) return r;
            d->valid = 1;
            continue;
        }
        struct rt *b = bd_rt[ps->slot];
        b[3].valid = 0;
        r = replay_job(ps, &b[0], 0, clear_rgba, &t); *ms += t;
        // dual-filter blur: taps one source texel out going down, half a texel (x2 on the axes) going up
        if (!r) { r = blur_job(&b[0], &b[1], PGL_FX_BLUR_DOWN, 1.0f / b[0].vt.w0, 1.0f / b[0].vt.h0, &t); *ms += t; }
        if (!r) { r = blur_job(&b[1], &b[2], PGL_FX_BLUR_DOWN, 1.0f / b[1].vt.w0, 1.0f / b[1].vt.h0, &t); *ms += t; }
        if (!r) { r = blur_job(&b[2], &b[3], PGL_FX_BLUR_UP, 0.5f / b[2].vt.w0, 0.5f / b[2].vt.h0, &t); *ms += t; }
        if (r) return r;
        b[3].valid = 1;
    }
    return 0;
}

static void fx_shutdown(void)
{
    for (int i = 0; i < PGL_FX_BACKDROPS; i++) for (int k = 0; k < 4; k++) rt_free(&bd_rt[i][k]);
    for (int i = 0; i < PGL_FX_LAYERS; i++) rt_free(&ly_rt[i]);
    if (aux_bo.size) v3d_bo_free(&aux_bo);
    free(dlog);
    dlog = 0; dlog_n = dlog_cap = 0;
    n_pass = 0;
    fx_armed = fx_log_on = fx_layer_open = fx_fault = 0;
}

void pglb_end_frame(void)
{
    if (!ok) return;
    struct frame_res *f = &fr[cur];
    cl_emit(&bcl, FLUSH, fl);
    cpu_ms = (float)((pgl_time() - frame_t0) * 1000.0);

    if (bcl.overflow || frame_overflow) {
        static int warned;
        if (warned++ < 4) logf_("pgl: frame too big (bcl %d vb %d) - dropped draws\n", bcl.overflow, frame_overflow);
        if (bcl.overflow) { fx_frame_end(); retire_flush(); return; }
    }
    float aux_ms = 0;
    int aux = fx_run_passes(&aux_ms);            // off-screen passes of this frame, in order
    snprintf(pgl_hud, sizeof pgl_hud, "gpu %d.%dms cpu %d.%dms draws %d vb %uK rec %uK tex %d fail %d upd %d nobe %d pool %u/%uM",
             (int)gpu_ms, (int)(gpu_ms * 10) % 10, (int)cpu_ms, (int)(cpu_ms * 10) % 10,
             frame_draws, vb_used >> 10, rec_used >> 10, n_tex, n_tex_fail + pgl_tex_overflow + n_retire_drop,
             n_upd, n_nobe,
             v3d_pool_used() >> 20, v3d_pool_size() >> 20);
    n_nobe = 0;
    struct store so = { f->out.offset, V3D_MEMORY_FORMAT_RASTER, 1, (uint32_t)(W * 4) };
    float main_ms = 0;
    int r = run_job(&bcl, W, H, &so, clear_rgba, &main_ms);
    gpu_ms = main_ms + aux_ms;
    fx_frame_end();
    if (r || aux) {
        if (fx_log_on || aux) fx_fault = PGL_FX_FAULT;   // a frame with effects failed: no more effects
        if (r) {
            if (fail_count++ < 4) logf_("pgl: GPU job failed (%d), %d draws\n", r, frame_draws);
            if (r == -100) retire_flush();           // never submitted
            return;                                  // job may still run: keep retired BOs
        }
    }
    retire_flush();
    if (pgl_present_override) pgl_present_override(f->out.map, W, H, W * 4);
    else pgl_present_bo(&f->out, W, H, W * 4);
    cur = (cur + 1) % NFRAMES;
}

void pglb_finish(void) { }

// Free everything pglb_init() and the textures allocated (the GPU is idle:
// submits are synchronous). pglb_init() can then run again.
void pglb_shutdown(void)
{
    if (!ok) return;
    retire_flush();
    for (int i = 0; i < NFRAMES; i++) {
        v3d_bo_free(&fr[i].vb); v3d_bo_free(&fr[i].bcl);
        v3d_bo_free(&fr[i].rec); v3d_bo_free(&fr[i].out);
    }
    v3d_bo_free(&rcl_bo); v3d_bo_free(&gen_bo); v3d_bo_free(&talloc_bo);
    v3d_bo_free(&tsda_bo); v3d_bo_free(&code_bo); v3d_bo_free(&defattr_bo);
    ok = 0;
    cur = 0;
    fx_shutdown();
}
