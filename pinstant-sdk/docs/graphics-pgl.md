# Graphics: pin_fb (2D) and pgl (3D)

The SDK has two ways to draw. Use one of them for the screen, not both in the
same frame.

| | `pin_fb` | pgl |
|---|---|---|
| Header | `<pinstant/pin.h>` (`pin_gfx.h`) | `<GL/gl.h>` + `<pgl/pgl.h>` |
| Library | libpin (always linked) | `"libs": ["pgl"]` in `pin.json` |
| Draws with | the CPU, into a framebuffer | the V3D GPU |
| Good for | 2D, pixel art, menus, software renderers | 3D, many textured triangles |

Both show the finished frame as one HVS plane scaled to the screen, and both
present at vsync (60 fps max on a 60 Hz screen).

## pin_fb: a 2D framebuffer

```c
#include <pinstant/pin.h>

int pin_main(int argc, char **argv)
{
    struct pin_fb fb;
    if (pin_fb_init(&fb, 640, 360) < 0) pin_panic("no framebuffer");
    fb.filter = PIN_FILTER_NEAREST;              /* sharp pixel art */
    while (!pin_quit_requested()) {
        pin_input_update();
        pin_fb_clear(&fb, PIN_RGB(0, 0, 40));
        pin_fb_text(&fb, 10, 10, 2, PIN_RGB(255, 255, 255), "Hello");
        pin_fb_present(&fb);                     /* show + swap, waits for vsync */
    }
    pin_fb_free(&fb);
    return 0;
}
```

| Function | Meaning |
|---|---|
| `int pin_fb_init(struct pin_fb *fb, int w, int h)` | Two scanout BOs of `w` x `h` XRGB8888 pixels. Any size; the HVS scales it to the screen keeping the aspect. Returns 0 or `PIN_E_*`. |
| `void pin_fb_free(struct pin_fb *fb)` | Free both buffers. |
| `void pin_fb_present(struct pin_fb *fb)` | Show the back buffer at the next vblank (waits), then swap. `fb->pixels` then points at the other buffer. |
| `void pin_fb_clear(fb, color)` | Fill the whole buffer. |
| `void pin_fb_rect(fb, x, y, w, h, color)` | Filled rectangle, clipped. |
| `void pin_fb_pixel(fb, x, y, color)` | One pixel, clipped. |
| `int pin_fb_text(fb, x, y, scale, color, s)` | 8x8 font, ASCII 32..126 (others draw `?`), `\n` starts a new line. Returns the x after the text. |
| `int pin_fb_printf(fb, x, y, scale, color, fmt, ...)` | `printf`-style text (up to 255 characters). |
| `void pin_screen_size(int *w, int *h)` | Screen mode, e.g. 1920x1080. |
| `PIN_RGB(r, g, b)` | Colour value (`0xFFRRGGBB`). |

`struct pin_fb` fields you may use: `pixels` (the back buffer, XRGB8888),
`width`, `height`, `pitch` (in pixels, a multiple of 4), `filter`
(`PIN_FILTER_DEFAULT`, `NEAREST` or `SMOOTH`).

Notes:

- `pin_fb_init` asks for a cached mapping. If the kernel grants it,
  `pin_fb_present` cleans the cache before showing the frame. If not, the
  pixels live in non-cacheable memory: writing is fine, **reading pixels back
  is slow**. Keep your own copy if you need to read.
- Draw every pixel each frame (or clear first). The two buffers alternate,
  so the back buffer holds the frame before last.

## pgl: OpenGL 1.1 subset on the GPU

pgl is the small OpenGL 1.1 subset that GLQuake needs, drawn by the V3D 4.2
GPU. The GL front-end (state, matrices, immediate mode, texture objects) runs
on the CPU. It batches consecutive primitives with the same state into one
draw. The back-end builds V3D control lists and runs one bin + render job per
frame.

```c
#include <pinstant/pin.h>
#include <GL/gl.h>
#include <pgl/pgl.h>

int pin_main(int argc, char **argv)
{
    pgl_init(1280, 720);                 /* render size; the HVS scales it */
    while (!pin_quit_requested()) {
        pin_input_update();
        glViewport(0, 0, 1280, 720);
        glClearColor(0.05f, 0.05f, 0.15f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION); glLoadIdentity();
        glFrustum(-0.1 * 16 / 9, 0.1 * 16 / 9, -0.1, 0.1, 0.1, 100);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        glTranslatef(0, 0, -3);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 0, 0); glVertex3f(-1, -1, 0);
        glColor3f(0, 1, 0); glVertex3f( 1, -1, 0);
        glColor3f(0, 0, 1); glVertex3f( 0,  1, 0);
        glEnd();
        pgl_swap();                      /* submit, wait, present at vsync */
    }
    pgl_shutdown();
    return 0;
}
```

### Control functions (`<pgl/pgl.h>`)

| Function / variable | Meaning |
|---|---|
| `void pgl_init(int w, int h)` | Allocate GPU buffers for a `w` x `h` render target. Logs on failure. |
| `void pgl_swap(void)` | End of frame: submit the GPU job, wait for it, present at vsync. |
| `void pgl_shutdown(void)` | Free every texture and all GPU memory. `pgl_init` can run again afterwards. |
| `int pgl_width(void)`, `int pgl_height(void)` | The render size. |
| `int pgl_filter` | Scaling filter for the frame plane: `PIN_FILTER_*`. |
| `int pgl_plane_alpha` | Nonzero: the frame plane is committed with per-pixel alpha (straight), so what lies under it shows where the frame's alpha is below 1. Default 0. Ordinary blending leaves the frame's alpha anywhere: write it with `glColorMask` before `pgl_swap`. For shells over the [live view](live-view.md); `PGL_HAS_PLANE_ALPHA` is defined when the SDK has it. |
| `void (*pgl_present_hook)(void *pixels, int w, int h, int pitch)` | Called with each finished frame (XRGB8888, non-cacheable GPU memory) just before it is shown. Draw an overlay such as an FPS counter here. Write only; do not read. |
| `struct pgl_stats pgl_stats` | Counters: `draws`, `verts`, `flushes_state` (batches split by a state change), `frames`, `dropped` (draws lost because the frame's vertex memory was full). |
| `char pgl_hud[160]` | One line of per-frame GPU stats: GPU and CPU ms, draws, memory use, texture counts, GPU pool use. |

### What is supported

| Area | Supported | Notes |
|---|---|---|
| Primitives | `GL_TRIANGLES`, `GL_TRIANGLE_STRIP`, `GL_TRIANGLE_FAN`, `GL_POLYGON`, `GL_QUADS`, `GL_QUAD_STRIP` | Only immediate mode: `glBegin`/`glEnd`. **`GL_POINTS` and `GL_LINES*` draw nothing.** |
| Vertex data | `glVertex2f`, `glVertex3f`, `glVertex3fv`, `glTexCoord2f(v)`, `glColor3f`, `glColor4f(v)`, `glColor3ubv`, `glColor4ub(v)` | No vertex arrays, no normals, no display lists. |
| Matrices | `glMatrixMode` (`MODELVIEW`, `PROJECTION`), `glLoadIdentity`, `glLoadMatrixf`, `glMultMatrixf`, `glPushMatrix`/`glPopMatrix` (modelview depth 32, projection depth 4), `glOrtho`, `glFrustum`, `glRotatef`, `glTranslatef`, `glScalef` | There is no texture matrix: in `GL_TEXTURE` mode, matrix calls change the modelview matrix. |
| Enables | `GL_TEXTURE_2D`, `GL_BLEND`, `GL_DEPTH_TEST`, `GL_ALPHA_TEST`, `GL_CULL_FACE` | Other caps are ignored. |
| Blending | `glBlendFunc` (standard factors) | |
| Depth | `glDepthFunc`, `glDepthMask`, `glDepthRange`, `glClearDepth` | |
| Culling | `glCullFace` | Front faces are counter-clockwise; `glFrontFace` is ignored. |
| Alpha test | `glAlphaFunc` with `GL_ALPHA_TEST` | Uses a separate shader variant. |
| Colour mask | `glColorMask` | |
| Viewport | `glViewport` | Origin bottom-left, as in GL. |
| Clear | `glClear` (colour and depth), `glClearColor`, `glClearDepth` | Clears the whole target. Stencil is ignored. |
| Textures | `glGenTextures`, `glDeleteTextures`, `glBindTexture`, `glTexImage2D`, `glTexSubImage2D`, `glTexParameterf/i` | `GL_MAX_TEXTURE_SIZE` reports 2048; stay within it. Mip levels supported. Stored as RGBA8 (a CPU copy plus the GPU copy). Texture names must be below 16384. |
| Texture formats | `GL_RGBA`, `GL_RGB`, `GL_LUMINANCE`, `GL_INTENSITY`, `GL_ALPHA`, `GL_LUMINANCE_ALPHA` (unsigned bytes) | The `internalformat` and `type` arguments are ignored. Other formats upload as white. |
| Filtering | `GL_NEAREST`, `GL_LINEAR`, the four `*_MIPMAP_*` modes | |
| Wrapping | `GL_REPEAT`; anything else clamps | |
| Texture env | `GL_MODULATE` (default), `GL_REPLACE` | Other modes behave like `GL_MODULATE`. |
| Queries | `glGetFloatv`/`glGetIntegerv` (modelview/projection matrix, viewport, `GL_MAX_TEXTURE_SIZE` = 2048), `glGetString`, `glIsEnabled` | `glGetError` always returns `GL_NO_ERROR`. |
| Sync | `glFinish`, `glFlush` | `glFlush` does nothing; frames run at `pgl_swap`. |

Accepted but **ignored** (no effect): `glFog*`, `glScissor`,
`glPolygonMode`, `glShadeModel` (always smooth), `glHint`, `glFrontFace`,
`glDrawBuffer`, `glReadBuffer`, `glPixelStorei`. `glReadPixels` returns
zeros. There is no GLU (`<GL/glu.h>` is empty).

If your code needs something missing, write it in your game (for example a
`gluPerspective` built on `glFrustum`), or request it for pgl.

### Limits per frame

The back-end has fixed per-frame buffers: about 150,000 vertices
(6 MB of vertex memory), 1 MB of binner commands and 3 MB of shader records.
When the vertex memory is full, further draws in that frame are dropped and
counted in `pgl_stats.dropped`.

## Performance tips

- **Batch.** Keep state changes (texture, blend, depth, cull, viewport) to a
  minimum and group draws by state. Each state change starts a new GPU draw.
  Watch `pgl_stats.flushes_state`.
- **Upload textures once.** `glTexImage2D` and `glTexSubImage2D` convert and
  re-tile on the CPU. Do it at load time, not per frame.
- **Never read GPU memory with the CPU.** BOs are mapped non-cacheable. The
  `pgl_present_hook` frame, `pin_fb` buffers without a cached mapping and
  any BO you create yourself are all slow to read.
- **Pick the render size.** 1280x720 scaled to 1080p is a good default
  (Quake uses it). Fill rate is the main cost of a bigger target.
- **Use the stats.** Show `pgl_hud` from the present hook while you tune
  (the Quake port does this with `-DQUAKE_HUD=1`).
- **`pgl_swap` waits for the GPU.** GPU and CPU do not overlap in v1
  (submits are synchronous). Keep CPU work per frame small.
- **Pause blocks.** While the system overlay is open, `pgl_swap` and
  `pin_fb_present` do not return until the game resumes. Do not measure
  frame times across a pause; use the `RESUMED` event (see
  [input.md](input.md)).

## pgl effects (`<pgl/pgl_fx.h>`)

Status: built and host-tested; **not yet run on a Pi** (see
"Before first use on hardware"). `PGL_FX_API` is 1.

pgl has no programmable shaders and still has none. For interface effects
there is a narrow addition: four fragment programs compiled for the V3D QPU
when the SDK was built (the same offline Mesa flow as pgl's fixed shaders,
[tools/shaders/fx](../tools/shaders/fx/README.md)), and small off-screen
passes to feed them. A program that never calls `pgl_fx_*` runs the code it
ran before and sends the GPU the same jobs (`tests/host/run_pgl_fx_tests.py`
compares them byte for byte).

| Program | Instructions, lookups | Draws | Inputs |
|---|---|---|---|
| `PGL_FX_PORTAL` | 115, 4 | a smoke ring round a rounded rectangle | noise texture; 32 parameters from `pgl_fx_portal_pack` |
| `PGL_FX_GLASS` | 25, 2 | a frosted shape: blurred backdrop, tint, light | mask texture, backdrop as second texture; 4 parameters |
| `PGL_FX_BLUR_DOWN` | 57, 5 | one halving blur step | source texture; 2 parameters |
| `PGL_FX_BLUR_UP` | 96, 8 | one doubling blur step | source texture; 2 parameters |

(pgl's own textured shader is 17 instructions and 1 lookup. These are sizes
of compiled code, not speeds.)

```c
unsigned bd = pgl_fx_backdrop(0, 0, 0, W, H, 0);          // blurred copy of the frame so far
if (bd && pgl_fx_begin(PGL_FX_GLASS, glass_params, 4)) {
    glBindTexture(GL_TEXTURE_2D, mask);  pgl_fx_tex2(bd);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);          // every program gives premultiplied colour
    /* glBegin ... glColor4f(backdrop u, v, opacity, light) glTexCoord2f(mask u, v) glVertex2f ... glEnd */
    pgl_fx_end();
} else {
    /* draw the plain version */
}
```

| Call | Meaning |
|---|---|
| `pgl_fx_begin(program, params, count)` / `pgl_fx_end()` | Draws between them use the program. `glTexCoord2f` and `glColor4f` (not clamped) carry what the program expects; parameters are copied. Returns 0 when effects are unavailable: draw your ordinary version. |
| `pgl_fx_tex2(texture)` | Second texture for the program (glass: the backdrop). |
| `pgl_fx_backdrop(slot, x, y, w, h, flags)` | A blurred copy of what the frame has drawn so far inside the rectangle (window pixels, top-left origin), as a texture name valid until `pgl_swap`. 4 slots. The frame's draws are run again at 1/4 size, then blurred down, down and up: 4 small GPU jobs. |
| `pgl_fx_layer_begin(slot, x, y, w, h, flags)` / `pgl_fx_layer_end()` | Draws between them go to an off-screen target at half size instead of the frame; `layer_end` returns it as a texture to draw. 2 slots, one extra GPU job each. For a large soft effect whose per-pixel cost is high. |
| `pgl_fx_portal_defaults`, `pgl_fx_portal_pack`, `pgl_fx_portal_ring`, `pgl_fx_rrect_perimeter`, `pgl_fx_noise_rgba` | The ring: parameters, the band of triangles round the outline, and its noise texture. |
| `pgl_fx_set_level`, `pgl_fx_level`, `pgl_fx_enable`, `pgl_fx_status`, `pgl_fx_version` | Quality level, switch, state. |

`PGL_FX_REUSE` in `flags` returns the slot's texture from the previous frame
without rendering (the caller decides when a backdrop is stale).
`PGL_FX_IF_SAME` lets pgl decide: the copy is kept while the draws made
before the call (vertices, state, effect parameters), the clear colour and
the rectangle are the same as when it was made, and no texture was uploaded,
re-parameterised or deleted since. A still screen then pays for its copies
once, whatever is animated in front of them (drawn after the call). pgl
hashes a frame's draws when the frame before it made a call with the flag,
so pass it every frame; a program that never passes it runs no extra code. The hash is 64 bits over everything that decides the picture: a
false match (a stale copy until the next change) needs two different frames
with the same 64-bit hash.

### Quality levels

| Level | Behaviour |
|---|---|
| `PGL_FX_HIGH` | Every off-screen pass every frame. |
| `PGL_FX_MEDIUM` | Each off-screen pass is rendered every second frame and reused in between (programs still run every frame). The passes take turns: backdrop slots 0, 2 and layer slots 1, 3 on even frames, the others on odd, so the worst frame carries half of them. |
| `PGL_FX_SIMPLE` | No effects: every call returns 0. The caller's ordinary drawing is the fallback, so it must always exist. |

### When effects switch themselves off, and what that cannot catch

`pgl_fx_status()` leaves `PGL_FX_OK` and every call returns 0 until the next
`pgl_init`, when

- a GPU job of a frame that used effects is refused by the kernel or does
  not finish within pgl's wait (`PGL_FX_FAULT`);
- an off-screen target cannot be allocated (`PGL_FX_NOMEM`);
- the back-end has no effects (`PGL_FX_UNSUPPORTED`: software back-ends
  without the reference implementation).

Frame time is the application's to watch: lower the level when frames are
late.

**This switch cannot catch a GPU fault.** Today the kernel answers a GPU
MMU violation, a memory-protection violation, binner memory running out
with no more to give, and a job passing its deadline by restarting the
console (`gpu_abort`: there is no validated in-place GPU reset). The program
never sees an error. Therefore:

- A program that turns effects on should keep a marker across restarts: set
  it before the first frames with effects, clear it after some seconds of
  good frames, and start at `PGL_FX_SIMPLE` when it finds the marker at
  start. That turns a restart loop into one restart.
- The effect programs have no loops and no branches, and their inputs cannot
  change which memory they read: a fault would come from a wrong address or
  record that pgl itself wrote, which is the same on every run and shows up
  in the first hardware session, not later in the field.
- Catching faults without a restart needs the kernel to fail one job and
  keep running, which needs a GPU reset it does not have.

### Host previews

`<pgl/pgl_fx_ref.h>` has each program in C, line for line with the GLSL, for
software back-ends. `tests/tools/test_pgl_fx.py` runs the GLSL on a PC GPU
and the C on the same inputs and compares (difference under 0.002). What a
host preview cannot show: the QPU's own rounding, its texture filter weights
and speed.

### Measured cost (Pi 400, 2026-12-10)

`samples/fillcost` has run once on a Pi 400 (1920x1080, V3D at 500 MHz), to
the end and without a GPU fault. Nothing else in this section has run on a
Pi: no application has used the effects on hardware yet.

| Program | QPU instructions | GPU ms per million pixels |
|---|---|---|
| flat colour | - | 0.65 |
| pgl texture x colour (blended or not) | 17 | 1.16 |
| `PGL_FX_GLASS` | 25 | 1.70 |
| `PGL_FX_BLUR_DOWN` | 57 | 3.68 |
| `PGL_FX_BLUR_UP` | 96 | 6.16 |
| `PGL_FX_PORTAL` | 115 | 7.17 |

Cost is linear in pixels (0.26 to 16.6 million tested) and close to 0.064 ms
per million pixels per instruction. An empty frame is 1.6 ms; an extra small
render job is 0.024 ms. One full-screen `pgl_fx_backdrop` over a frame of
two full-screen textured layers measured about 1.3 ms; in the dashboard,
whose frames carry more triangles, a full-screen copy measured about 2 ms
(two copies 4.1 ms on its Home screen), and keeping them with
`PGL_FX_IF_SAME` while the screen was still took that off for 0.1 to 0.4 ms
of CPU time per frame for the hash. Budget from these:
a ring round a 384x216 tile is 1.1 ms at full size, 0.7 ms through a
half-size layer.

### Measuring on hardware

`samples/fillcost` measures milliseconds per megapixel for each program, the
cost of an extra job, and a dashboard-shaped frame, and is also the first
functional test on a new kernel or board:

```
python tools/pin.py package samples/fillcost
python tools/pinctl/pinctl.py deploy-app samples/fillcost/dist/com.pinstant.sample.fillcost-1.tar.zst
python tools/pinctl/pinctl.py launch com.pinstant.sample.fillcost
python tools/pinctl/pinctl.py logs | findstr FILLCOST      (grep on Linux/macOS)
```

It runs for about two minutes and then shows bars until Esc (Enter runs it
again). Each sweep stops growing once a frame passes 33 ms. If the console
restarts during the run, that is a GPU fault: note the last `FILLCOST` line
in the log; it names the program and area that was being drawn.

## Your own renderer

You can bypass pgl and drive the GPU and display through the ABI:
`gpu_bo_create`, `gpu_submit_cl`, `gpu_wait`, `display_commit`. See
[abi-reference.md](abi-reference.md#gpu-v3d-42-shaped-like-drm-v3d) and
[architecture.md](architecture.md#gpu-model). `runtime/pgl/pgl_v3d.c` is a
working example of control list building, texture tiling and shader records.
