/*
 * pgl/pgl_fx.h - pgl effects: a few extra fragment programs, compiled for the
 * GPU when the SDK was built, and small off-screen passes to feed them.
 * pgl stays a fixed-function OpenGL 1.1 subset; this is a narrow addition for
 * interface effects (a smoke ring, frosted glass). See docs/graphics-pgl.md.
 *
 *     if (pgl_fx_begin(PGL_FX_PORTAL, params, 32)) {   // 0: not available, draw your plain version
 *         glBindTexture(GL_TEXTURE_2D, noise);
 *         ...glBegin / glTexCoord2f / glColor4f / glVertex2f / glEnd...
 *         pgl_fx_end();
 *     }
 *
 * Rules:
 * - Every call is safe when effects are not available: pgl_fx_begin and
 *   pgl_fx_backdrop return 0 and the caller draws its ordinary version.
 *   Effects are unavailable on a back-end without them, at level
 *   PGL_FX_SIMPLE, after pgl_fx_enable(0), and for the rest of the run after
 *   a GPU job of a frame that used effects failed (pgl_fx_status()).
 * - A program that never calls pgl_fx_* runs exactly the code it ran before.
 * - Programs are numbered; numbers are never reused. PGL_FX_API grows when
 *   programs or calls are added. pgl_fx_version() is the number the linked
 *   library was built with.
 * - Vertex inputs are the ordinary ones with a new meaning per program:
 *   glTexCoord2f gives v_uv, glColor4f gives v_col (not clamped).
 * - Blending, viewport and depth state apply as usual. All programs produce
 *   premultiplied colour: use glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PGL_PGL_FX_H
#define PGL_PGL_FX_H

#ifdef __cplusplus
extern "C" {
#endif

#define PGL_FX_API 1

/* Programs. v_uv / v_col say what glTexCoord2f / glColor4f mean. */
enum {
    PGL_FX_NONE = 0,
    /* Smoke ring round a rounded rectangle. Texture: tileable RGBA noise,
     * GL_REPEAT, GL_LINEAR. v_uv = (position round the outline 0..1, distance
     * outside it in pixels); v_col = (trail 0..1, strength, body scale, 1).
     * 32 parameters from pgl_fx_portal_pack(). pgl_fx_portal_ring() draws it. */
    PGL_FX_PORTAL = 1,
    /* Frosted panel. Texture: the shape mask (alpha), e.g. the caller's
     * rounded-rectangle atlas. Second texture (pgl_fx_tex2): a backdrop from
     * pgl_fx_backdrop(). v_uv = mask coordinates; v_col = (backdrop u,
     * backdrop v, opacity, extra light). 4 parameters: rgb added, share of
     * the backdrop kept. */
    PGL_FX_GLASS = 2,
    /* Blur steps (used by pgl_fx_backdrop; also usable directly). Texture:
     * the source. v_uv = source coordinates, v_col = multiplier.
     * 2 parameters: the tap offset in texture coordinates, x and y
     * (pgl uses one source texel going down, half going up). */
    PGL_FX_BLUR_DOWN = 3,
    PGL_FX_BLUR_UP = 4,
    PGL_FX_PROGRAMS
};

/* pgl_fx_status() */
enum {
    PGL_FX_OK = 0,
    PGL_FX_UNSUPPORTED,     /* this back-end has no effects */
    PGL_FX_OFF,             /* pgl_fx_enable(0) or level PGL_FX_SIMPLE */
    PGL_FX_FAULT,           /* a GPU job failed in a frame that used effects: off until pgl_init */
    PGL_FX_NOMEM            /* no GPU memory for an off-screen target: off until pgl_init */
};

/* Levels. HIGH: every pass every frame. MEDIUM: each off-screen pass (backdrop,
 * layer) is refreshed every second frame and reused in between; they take
 * turns (backdrop slots 0, 2 and layer slots 1, 3 on even frames, the others
 * on odd), so two backdrops never fall in the same frame. SIMPLE:
 * no effects (begin/backdrop/layer return 0). */
enum { PGL_FX_HIGH = 0, PGL_FX_MEDIUM = 1, PGL_FX_SIMPLE = 2 };

int  pgl_fx_version(void);
int  pgl_fx_status(void);
void pgl_fx_enable(int on);             /* default on */
void pgl_fx_set_level(int level);       /* default PGL_FX_HIGH */
int  pgl_fx_level(void);

/* Draws from here to pgl_fx_end() use `program` with `count` float
 * parameters (copied). Returns 1, or 0 if effects are unavailable or the
 * arguments are wrong (then nothing changed and pgl_fx_end is not needed). */
int  pgl_fx_begin(int program, const float *params, int count);
void pgl_fx_end(void);
/* The second texture of the current program (a GL texture name). */
void pgl_fx_tex2(unsigned texture);

/* A blurred copy of what has been drawn so far in this frame inside the
 * rectangle (x, y, w, h: pixels, origin top-left), for PGL_FX_GLASS.
 * `slot` 0..PGL_FX_BACKDROPS-1 names it: one result per slot per frame; use
 * the same rectangle size for a slot from frame to frame. Returns a GL
 * texture name, valid until the next pgl_swap (bind it or pass it to
 * pgl_fx_tex2), or 0 if unavailable. Texture coordinates 0..1 span the
 * rectangle; sample it GL_LINEAR.
 * How it is made (V3D): the draws so far are run again into a target 1/4 the
 * size, then blurred down twice and up once. With PGL_FX_REUSE the result of
 * the previous frame is kept (the caller knows nothing behind changed).
 * With PGL_FX_IF_SAME pgl decides: the copy is kept while the draws before
 * the call (vertices, state, effect parameters), the clear colour and the
 * rectangle are the same as when it was made and no texture was uploaded or
 * deleted since - a still screen then pays for its copies once. Pass it on
 * every frame: pgl hashes the draws of a frame when the frame before it
 * made a call with the flag. */
#define PGL_FX_BACKDROPS 4
#define PGL_FX_REUSE 1u
#define PGL_FX_IF_SAME 2u
unsigned pgl_fx_backdrop(int slot, int x, int y, int w, int h, unsigned flags);

/* An off-screen layer at half resolution. Draws between layer_begin and
 * layer_end go to the layer instead of the frame (clear = transparent
 * black; blend premultiplied). layer_end returns a GL texture name valid
 * until pgl_swap: draw it over the same rectangle with texture coordinates
 * 0..1 and glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA). Returns 0 from
 * layer_begin if unavailable (then draw directly). Slots as for backdrops. */
#define PGL_FX_LAYERS 2
int      pgl_fx_layer_begin(int slot, int x, int y, int w, int h, unsigned flags);
unsigned pgl_fx_layer_end(void);

/* ---- PORTAL helpers (same code on every back-end) ---- */
struct pgl_fx_portal {
    float time;             /* seconds */
    float seed;             /* 0..1: a different ring */
    float perimeter;        /* of the outline, pixels */
    float thick;            /* body thickness, pixels (13 subtle, 20 portal, 30 dramatic) */
    float wisp;             /* wisp length, pixels (70 / 90 / 120) */
    float speed;            /* 1 = normal */
    float erosion;          /* 0..1: how broken the far smoke is */
    float intensity;        /* brightness */
    float opacity;          /* how much the smoke covers what is under it */
    float core;             /* strength of the thin bright line on the outline */
    float core_white;       /* 0 = core in the near colour, 1 = white */
    float dissolve;         /* 0 = formed, 1 = blown away */
    float near_rgb[3];      /* colour at the outline */
    float far_rgb[3];       /* colour of the far wisps */
};
void pgl_fx_portal_defaults(struct pgl_fx_portal *p);     /* the "portal" look */
void pgl_fx_portal_pack(const struct pgl_fx_portal *p, float out[32]);
/* Draw the ring's band mesh round the rounded rectangle (x, y, w, h, radius
 * r) in the current matrix, reaching `margin` pixels out; the smoke fades
 * to nothing over the outer 40% of that reach, so a short margin cuts no
 * wisp off with a hard edge. Cost is per pixel of the band: keep the margin
 * as short as the look allows. (move_x, move_y):
 * unit direction the ring is travelling in, or 0, 0; `trail` 0..1 how long
 * the smoke trails behind it. Calls pgl_fx_begin/end itself; the noise
 * texture must be bound. Returns 0 if effects are unavailable. */
int  pgl_fx_portal_ring(const struct pgl_fx_portal *p, float x, float y, float w, float h, float r,
                        float margin, float strength, float move_x, float move_y, float trail);
float pgl_fx_rrect_perimeter(float w, float h, float r);
/* Fill a size x size RGBA8 tileable noise texture for PGL_FX_PORTAL
 * (size a power of two, 256 is right). Deterministic. */
void pgl_fx_noise_rgba(unsigned char *rgba, int size);

#ifdef __cplusplus
}
#endif
#endif
