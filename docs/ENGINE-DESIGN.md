# Shader screensaver engine: design

Date: 2026-12-09. Status: verified on a PC, and run on the console on 2026-12-09/10: all nine packaged shaders
start, draw and wake (section 16). Not every point of section 11 was checked there.
Read with `SHORTLIST.md` (sections 1 and 5). Code: the engine is its own repository
(`madninjaskillz/shader-engine`, laid out like `projects/quake3e-engine`: vendored SDK,
`SDK-PIN.json`, CI workflow, `build.py`, `host/check.py`); the packer is on SDK branch
`shader-engine` (`pin shader`, Python and native); the launch path on kernel branch `shader-engine`.

## 1. Shape

- A shader is a **data-only package**: `"type": "app"`, `"category": "Screen savers"`,
  `"requires": {"format": "shadertoy", "format_api": 1}`, `"content": ["shader/shader.pshd"]`. No ELF.
- One **engine package** `org.pinstant.engine.shader` (`"type": "engine"`,
  `provides: [{format: "shadertoy", kind: "runtime"}]`) draws every shader. This is the existing
  engine mechanism (`requires.format` / `provides`), unchanged for games.
- The kernel only resolved engines for games. The patch (kernel `shader-engine`, 3 source files):
  `requires` / `content` are parsed for apps too; such an app is `playable` while an engine for its
  format is installed; `scrsave_run` calls `games_saver_engine()` to arm the same `engine_req` a
  game launch uses and starts the engine's ELF in the screensaver slot. Game folder and save folder
  are the shader package's; an engine with shader packages installed is not uninstalled.
- `pinpkg` accepts an engine-run `app` only in a screensaver category.

## 2. Package contents

```
manifest.json            requires / content / license / license_terms
shader/shader.pshd       the only file the engine reads: settings + pass graph + SPIR-V
shader/shader.json       the package's source description (passes, settings, licence block)
shader/src/*.glsl        the GLSL sources, byte-identical to the author's, headers kept
licenses/LICENSE.txt     licence text or, for CC BY-NC-SA, the notice with the licence URI
licenses/ATTRIBUTION.md  author, URL, retrieval date, both licence statements, findings
media/*.png              placeholder art for now
```

Packages are 35-66 KB. `manifest.license_terms` carries attribution, author, source URL, retrieval
date, the licence as the source header states it, the page label, evidence class, status,
`non_commercial`, `share_alike`, `attribution_required`, `price`. The attribution line and the
NC / SA terms are also appended to the description, so a store that knows nothing of
`license_terms` still shows them. A non-commercial licence forces `"price": "free-only"`; `pinpkg`
refuses an NC package without it or with a price. `pin shader package --release` refuses any
package whose licence status is not `confirmed`, and classes B / C / X without a recorded author
confirmation. Shader packages carry no marker of their own (Vulkan is no longer a preview): what
keeps an unsettled one out of a store is `--release`, `pinpub publish` refusing a package whose
`license_terms.status` is not `confirmed`, and the `engine-test` availability below.

`"availability": "engine-test"` in `shader.json` keeps a shader off the console: `pin shader check`
and `bundle` work (so it stays in the host tests), `pin shader package` refuses. Liquid Chrome and
Caustic LBM (too slow, user decision) and Flowmap Cyclone (debug arrows, licence) carry it.
`age_rating` defaults to PEGI 3: a default, not an assessment, and the packer says so.

## 3. Passes

All Shadertoy pass types: image, buffer A-D, common, cubemap, volume. Order per frame: Buffer A, B,
C, D, cubemap, volume, image.

- **Read rule.** Each target has two images. In frame `f` a pass writes image `f & 1`; it reads
  image `f & 1` of passes that already ran this frame and the other image (last frame) of itself
  and of later passes. Two descriptor sets per pass, chosen by frame parity; no copies.
- **Frame 0.** Every target is cleared to zero at start and at every restart. `iFrame` 0, `iTime` 0.
- **Cubemap pass.** `mainCubemap(out vec4, in vec2 fragCoord, in vec3 rayOri, in vec3 rayDir)`,
  six draws, one per face. `rayDir` is the direction that samples that texel back, so what a pass
  writes at a direction is what `texture(samplerCube, dir)` returns. `rayOri` is zero.
- **Volume pass.** `mainVolume(out vec4 voxel, in vec3 fragCoord)`, one draw per slice into a 2D
  view of a 3D image. Checked on 2026-12-09 against a shader on the site that uses the writable
  volume ("jitter sand via writeable volume", jt, `f3GXzy`): the entry point is
  `void mainVolume(out vec4 result, in vec3 fragCoord)`, the pass reads its own volume on
  `iChannel0` (last frame), the image pass reads it as a `sampler3D`, and the shader takes the size
  from `textureSize`. Confirmed: the signature and the read rule. **Not** confirmed (only part of
  that shader's source was read): the site's volume size (this engine: `size` in `shader.json`,
  4..128 per axis), whether `fragCoord` is the voxel centre (here: x+0.5, y+0.5, z+0.5; that
  shader truncates with `ivec3`, which works either way), and what `iResolution` holds in that pass
  (here: the volume's size).
- **Inputs.** A pass or an engine asset, per channel, with filter (nearest / linear / mipmap) and
  wrap (clamp / repeat). Sampler type follows the source (2D / cube / 3D). An unbound channel is
  1x1 black. The keyboard texture is 256x3 zeros. Audio / video / webcam do not exist.
- **Mips** only for targets some input reads with `mipmap`: rebuilt by a blit chain right after
  the pass that wrote them. Other samplers are clamped to level 0.
- **Orientation.** Row 0 of every target is Shadertoy's `y = 0`: no flips between buffers. Only
  the image pass is flipped, in its wrapper (`fragCoord.y`, `dFdy`), because it draws to the screen.
- **Common** is put in front of every pass at compile time.

## 4. Float formats on V3D 4.2 (from Mesa's tables, commit 6be233cc, `v3dvx_formats.c`)

| Format | Render | Sample | Linear filter | Blit |
|---|---|---|---|---|
| RGBA16F | yes | yes | **yes** | yes |
| RGBA32F | yes | yes | **no (nearest only)** | yes |

So targets are **RGBA16F** by default (Shadertoy on a desktop uses 32F), and a pass may ask for
`"format": "rgba32f"` only when every reader uses `nearest`; the packer enforces it. Caustic LBM's
state buffer is the one user. Multiscale MIP Fluid, which samples its buffers linearly through
eleven mip levels, runs correctly in RGBA16F on the PC. The host runner has `--reference-32f`
(all targets 32F, filtered) to compare. This table is from source reading; see section 11.

## 5. GLSL to SPIR-V

At packaging time: wrapper + Common + pass source, as `#version 320 es`, through
`glslangValidator -V --target-env vulkan1.0`, then `spirv-val`. Uniforms are one std140 block
(`iResolution, iTime, iMouse, iDate, iChannelResolution[4], iChannelTime[4], iTimeDelta,
iFrameRate, iFrame, iSampleRate`), samplers at bindings 1-4, a push constant for the face / slice.

Three things a browser does that SPIR-V does not, found the hard way with the two target shaders:

1. **Uninitialised locals are zero in WebGL.** Multiscale MIP Fluid writes
   `vec2 turb, confine, div, delta_v, offset, lapl = vec2(0);` and then `delta_v += ...`. Without
   help it is NaN within five frames on a desktop driver. The packer rewrites the SPIR-V: every
   function-local `OpVariable` gets an `OpConstantNull` initialiser. (A variable declared inside a
   loop is zeroed once per call, not per iteration.)
2. `pow(x, 2.0)` with negative `x` is undefined; web drivers multiply. The wrapper does the same
   for exponents exactly 2, 3, 4.
3. `M()` for a one-parameter macro (empty argument) is rejected by glslang; the packer passes an
   empty macro instead.

Anything else is a per-shader `compat` entry (find / replace / why), applied at compile time only.
None is needed for the twelve packages. One deviation: a pass output starts at 0, not Shadertoy's
huge sentinel (which would become +Inf in a half-float target).

## 6. Frame loop, time, mouse

`begin_frame(dt)` (watchdog, clock) -> record all passes into one command buffer -> submit ->
present. The image pass draws **directly into the swapchain image**:

- upscale `linear`: the surface is created at the internal resolution and the display hardware
  (HVS) scales it. No GPU cost.
- upscale `nearest`: the surface has the display's size; the image pass goes to an intermediate
  image and one nearest-neighbour draw scales it.

`iTimeDelta` is clamped to `max_delta_s` (default 1/15 s) and `iTime` advances by the clamped
value. `iTime` wraps at `wrap_s` (default 3600 s). `iDate` is local time from the `tz=` launch
argument. `iMouse` is zero by default; `fixed` and `orbit` modes emulate a pointer left where a
drag ended.

## 7. Watchdog

Every 30 frames (even, and a multiple of 2, 3, 5: blinkers and pulsars read as still) the picture
is squeezed to 32x18 and each buffer is halved step by step down to 32x18, copied to a small
host-visible buffer and read at the start of the next frame.

- **Frozen**: less than `activity` of the 576 cells changed for `frozen_s` seconds -> restart.
- **NaN / Inf**: any half in a buffer cell has exponent 31 -> restart. Halving keeps NaN and Inf,
  so a single bad texel is found (a 32F buffer is point-sampled on the first step: weaker). Cube
  maps: face +X only; volumes: slice 0 only. A value merely saturated at the largest half float is
  not detected.
- **Timer**: `reseed_s`.
- **Slow**: frames above `slow_ms` for 3 s -> internal resolution x 3/4, down to `min_height`.
  This restarts the shader (a new set of targets). Off in all twelve packages for now.

A restart is `iFrame = 0`, `iTime = 0`, all targets cleared.

**Varied seeds without source edits** (`watchdog.seed_frames: N`): a shader that seeds itself from
a hash of the pixel position starts identically every run. In the first N frames of each run the
buffer passes receive `fragCoord` plus a whole-pixel offset (0..2047 per axis) derived from the
wall clock and the run count; afterwards the offset is zero. Game of Life seeds in frames 0 and 1
(`iFrame < 2`) and uses `seed_frames: 2`: every restart gives a new pattern, and its source is
untouched. Only valid when those frames do nothing but seed (the offset also moves `texelFetch`
coordinates computed from `fragCoord`).

## 8. Pipeline cache

The engine keeps one `VkPipelineCache` per shader in **the shader package's own data folder**
(`/pinstant/saves/<shader id>/.cache/pipeline-cache.bin`), loaded at start, written after the
pipelines are built, not rewritten when unchanged. Uninstalling the shader removes that folder.
Not shipped in the package: the cache depends on the driver build.

Cloud sync: save folders are synced, and the sync skipped only certain file names. The SDK branch
adds one rule to `libpinsys` (`skip_name`): anything under a top-level `.cache/` folder of a save
folder is never synced (documented in `files-and-saves.md`). It takes effect in a dashboard built
with that SDK; an older dashboard would upload the file (about 100 KB per shader), harmlessly.
The other candidate, the per-program local folder (`PIN_ROOT_LOCAL`, `1:/system/local/<id>/`), was
not used: for an engine-run package `<id>` is the engine's, so a shader's cache would outlive the
shader.

## 9. Engine-owned assets

`tools/make_assets.py` generates everything from seeded random numbers and maths (17 MB, 9.3 MB in
the engine package): `noise-rgba-256` and `noise-rgba-64` (G and A are R and B shifted by 37, 17,
which value-noise code expects), `noise-grey-256`, `blue-noise-1024` (spectrally shaped, not
void-and-cluster), `texture-abstract`, `texture-organic`, `font-atlas` (Plus Jakarta Sans, OFL;
16x16 cells, coverage + distance field), `noise3d-rgba-32`, `noise3d-grey-32`, `cubemap-sky`.
The packer maps two known stock file names to them; which picture each stock file really is was
not verified.

## 10. Lua (later)

`runtime/libpinlua` (SDK branch `store-bridge`) could drive a shader without touching its GLSL:
the engine already has a spare uniform (`_pin_extra`, four floats) and all settings in one header.
Hooks that would make sense: a per-frame script returning `_pin_extra` and the synthetic mouse
(for shaders steered by `iMouse`), a script deciding when to restart or which seed to use, and a
playlist script choosing parameters per run. Nothing is implemented; the bundle version field is
there for that.

## 11. To test on the console (nothing below is verified)

1. The kernel patch: a shader package lists under Settings > Screensaver only with the engine
   installed; Preview starts the engine in the screensaver slot; a key wakes instantly; the
   background tick still runs. Kernel was compiled and linked (WSL clang), image not produced.
2. `pin_engine_launch()` is non-NULL in the screensaver slot and `content[0]` loads.
3. `vkCreateInstance` with `apiVersion` 1.1 on libpinvulkan (needed for item 6).
4. RGBA16F: render, linear sample, mip blit chain (blits run as draws: no TFU). Cost of mip
   generation per frame for three 256x144 targets.
5. RGBA32F: render + nearest sample (Caustic LBM Buffer A).
6. Volume pass: 3D image with `2D_ARRAY_COMPATIBLE`, one framebuffer per slice (48), sampled as
   `sampler3D` with linear filtering.
7. Cubemap pass: six face framebuffers, sampled as `samplerCube`; seams.
8. Surface at the internal resolution scaled by HVS: is it filtered, is the aspect right; a
   surface at 0x0 = native size for the nearest path; `pin_vk_resize_surface` for the slow guard.
9. Watchdog probe: BGRA8 -> RGBA16F blit, copy to a host buffer, readable after the fence
   (cache invalidation of the mapped buffer).
10. Pipeline creation time per shader, first run and with the cache; whether the V3D compiler
    accepts every pass at all (Liquid Chrome: 2034 SPIR-V instructions, six loops; MIP fluid: five
    passes, 9-23 texture reads each inside loops). No loading card is shown while compiling.
11. Frame rates against section 13, and the internal resolutions.
12. Memory: two RGBA16F images per target + mips; the 9 MB asset set is loaded lazily per shader.
13. Cache file appears in the shader's save folder under `.cache/` and goes on uninstall; a
    dashboard built with the new SDK does not upload it.
14. `iDate` with the real time zone; a 30-minute run for `iTime` wrap and reseed timers.
15. Visual comparison against shadertoy.com for each shader (not done even on the PC).
16. `seed_frames`: Game of Life starts differently after each restart (the clock must be set).
17. Optional, once: frame rate of Liquid Chrome and Caustic LBM (bundles built with `pin shader
    bundle`; they have no console package).

## 12. Decisions and what is still open

Settled on 2026-12-09: 16F targets with a per-pass 32F opt-in; `.cache/` excluded from sync;
varied seeds through the engine (above); art from rendered frames; PEGI 3 as a stated default;
CC licences by URI plus attribution, MIT / CC0 texts bundled; Liquid Chrome and Caustic LBM kept
off the console; the engine in its own repository.

- Liquid Chrome: found at https://www.shadertoy.com/view/7clyWX (user zhukovfx), page label
  CC-BY-NC-SA-4.0; the local copy is the published source plus one final newline.
- Flowmap Cyclone: its arrow helpers come from "2D Vector Field Quiver Plot" (reima, `ls2GWG`),
  whose page label is CC-BY-NC-SA-4.0 with no licence in the source. The MIT statement cannot
  cover that part: status is now needs-author-confirmation, engine test only.
- Caustic LBM: still label-only; needs davidar's (and ndel's) confirmation. Engine test only.
- Open: the three "not confirmed" points of the volume pass (section 3).
- Open: nobody has compared any render with the site side by side.

## 13. Cost estimates (estimates only: static SPIR-V counts x guessed loop trips, 3.3 G/s budget)

| Shader | Internal | Dynamic instr / pixel (guess) | Guessed fps on Pi 400 |
|---|---|---|---|
| Cheap 2d Starfield | 1280x720 (one 1-pixel star per row: sparse by design; a lower resolution makes bigger stars) | 70 | 50 |
| Deformation Feedback | 960x540 | 160 | 40 |
| GameOfLife | 480x270 nearest | 180 + upscale draw | 60 |
| Flowmap Cyclone | 640x360 | 430 | 30 |
| Cube Trails (own) | 640x360, cube 128 | 500 x 98k + 270 x 230k | 30 |
| Volume Smoke (own) | 320x180, 48^3 | 270 x 110k + 1300 x 58k | 30 |
| Glowing lines | 384x216 | 1900 | 20 |
| Falling Into Infinite Chocolate | 320x180 | 3200 | 18 |
| Multiscale MIP Fluid | 256x144 | 8200, ~400 texture reads | 5-10 |
| Very fast procedural ocean | 256x144 | 15000 (sky is cheap) | 6-10 |
| Caustic LBM | 640x360 (needs it) | 24000 in Buffer A | **under 1: not viable as is** |
| Iridescent Liquid Chrome | 256x144 | ~120000 | **under 1: not viable as is** |

Caustic LBM's image pass works in pixels (4-pixel stencils, a 100-pixel zoom, a 15-pixel white
border that the author draws on purpose): at 640x360 the border is 9% of the width and the ripples
are coarse; at 1280x720 on the PC it looks like water caustics. That is the shader, not an engine
fault (checked in 16F and in 32F reference mode). Its Buffer A evaluates 20 ten-octave noise calls
per pixel. Liquid Chrome marches up to 195 steps twice per pixel. Both are kept as PC engine tests
(`"availability": "engine-test"`); measuring each once on the console is optional.

Compared with the descriptions in SHORTLIST.md ("Seen: ..."), the only two of these with one:
Falling Into Infinite Chocolate ("glossy brown folded relief"): the host render matches. Very fast
procedural ocean ("sunlit ocean to the horizon"): matches.

## 14. Sizes

Engine package 4.35 MB compressed (19.7 MB unpacked):

| Part | Unpacked | In the package (zstd) |
|---|---|---|
| `game.elf` (static Vulkan driver `libpinvulkan` = Mesa V3DV; the engine's own objects are about 100 KB of it) | 7.4 MB | 1.8 MB |
| the two 512x512 pictures | 2.8 MB | 1.2 MB |
| RGBA noise 256 and 64, 3D noise, grey noise | 1.0 MB | 0.7 MB |
| font atlas 1024x1024, sky cubemap | 7.7 MB | 0.3 MB |
| the five store pictures (`media/`, palette PNG) | 0.3 MB | 0.3 MB |

The 1024x1024 blue noise (5.3 MB compressed, used by no shader) was dropped; one will be generated
at the size the first shader that needs it asks for. The SPIR-V is in the shader packages, not
here. Shader packages (version 2) are 76-942 KB each: 35-66 KB of SPIR-V, sources and licence,
the rest art.

Art: the packaging rules fix 8-bit PNG and exact sizes (hero 1920x620, card 1280x720, cover
600x900, icon 512x512), so `tools/make_art.py` writes each picture as a palette PNG within a byte
budget (about 360 KB per set), with a palette fitted to the picture, as many colours as fit and a
slight blur when even few do not. Five shaders keep 256 colours. Version 1 gave the three frames
of smooth gradients 450 KB and they banded badly (cards: Deformation Feedback 16 colours,
Infinite Chocolate 24, ocean 32). Version 2 gives those three up to about 950 KB and a treatment
before the palette is made: Deformation Feedback and Infinite Chocolate have their dark fine
detail softened (that is where the bytes went) and keep 96 and 128 colours on the card; the ocean
gets a faint 8x8 ordered dither, which hides the steps of the sky, at 128 colours. Error-diffusion
dithering stays rejected: it makes the PNG much larger for the same palette. The logo is the
title cut to its own edges (the store warns about an empty border). Lossless full-colour
versions were 2-5 MB. If that loss matters, the rule to change is "packaged art is PNG": opaque
art as JPEG would give full colour at the same size. Not changed here.

The repository: 11.5 MB of generated assets, 20 MB of vendored SDK (as in `quake3e-engine`) and
3 MB of store pictures are the bulk. The assets are
deterministic output of `tools/make_assets.py` (numpy, scipy, Pillow) and stay committed: the CI
runner has Python with Pillow but its documentation lists neither numpy nor scipy, and jobs may not
install packages.

## 15. What changed where

Kernel, branch `shader-engine` (one commit on top of the Vulkan work it was branched from):
`src/kernel/games.c`, `src/kernel/games.h` (an `app` with `requires.format` resolves its engine;
`games_saver_engine`), `src/kernel/scrsave.c` (starts the engine with the shader as content),
`docs/screensavers.md`, tests `test/scrsave_host/test_bgtick.c`, `test/storage_host/mkpkg.py`,
`test/storage_host/test_storage.c`. No ABI change.

SDK, branch `shader-engine` (two commits, a fast-forward of `main`): `tools/pinshader/`,
`tools/pin.py`, `tools/pinpkg/pinpkg.py`, `runtime/libpinsys/pinsys_account.c` (`.cache/`),
`rust/pin-cli/src/shadersaver.rs` with `package.rs`, `build.rs`, `project.rs` (the native `pin`
does the same, compared byte for byte by `rust/pin-cli/tests/parity_shader.py`),
`tests/tools/test_pinshader.py`, `docs/shader-savers.md`, `docs/files-and-saves.md`.

Store pictures: `tools/make_art.py` in the engine repository renders each releasable shader on the
host and cuts card (1280x720), cover (600x900), hero (1920x620), icon (512) and logo from the
frame; the engine's own pictures are a mosaic of the permissively licensed ones.

## 16. On the console (2026-12-09 23:19 to 2026-12-10 00:10 UTC)

Raspberry Pi 400, 1920x1080, ARM 1800 MHz, V3D 500 MHz. Kernel: branch `shader-engine` (`2630472`),
build `Dec  9 2026 23:14:51`, 30,655,872 bytes, SHA-256
`2d6e2f1430a605537755b1135b9d57fd6d1455b337d4aeb53cb83177be32090f`, deployed by tryboot and promoted.
Engine `game.elf` SHA-256 `81512d98...` (SDK `5c3ff45`, Vulkan driver 0.1.0). Each shader was
started twice by the idle screensaver (timeout 1 minute for the test), measured for about 35 s per
start, and woken with a key. Throttle flags 0, MMU faults 0, temperature 44-50 C throughout.

| Shader | Internal | fps | GPU busy | Ready, first start | Ready, later start |
|---|---|---|---|---|---|
| Cheap 2d Starfield | 1280x720 | 60 | 15% | 173 ms | 30-74 ms |
| Deformation Feedback | 960x540 | 60 | 61% | 265 ms | 160 ms |
| GameOfLife | 480x270 | 60 | 38% | 284 ms | 76 ms |
| Glowing lines | 512x288 (was 384x216: 60 fps at 34%) | 60 | 59% | 233 ms | 65-111 ms |
| Falling Into Infinite Chocolate | 320x180 | 60 | 70% | 353 ms | 34-78 ms |
| Multiscale MIP Fluid | 256x144 | 30 | 64% | 433 ms | 92 ms |
| Very fast procedural ocean | 192x108 (was 256x144: 20 fps at 88%) | 30 | 82% | 443 ms | 36-82 ms |
| Cube Trails (cubemap pass) | 640x360 | 60 | 28% | 291 ms | 83 ms |
| Volume Smoke (volume pass) | 320x180 | 60 | 34% | 218 ms | 84 ms |

"Ready" is the engine's own figure, bundle load to pipelines built; the engine itself loads in
about 310 ms before that. GPU memory in use was 96-115 MB of 454 MB with a shader running. The
static cost estimates of section 13 were far too pessimistic for everything but the ocean.

Seen working: the packages list under Settings > Screen saver with their art; selecting one and
Preview start it (`scrsave: previewing org.pinstant.shader.infinite-chocolate`); the idle timeout
starts it; a key wakes it and the dashboard is shown 11-17 ms later; the engine is torn down each
time; buffers, mip generation, 16F targets, a cubemap pass and a volume pass draw; the cache file
appears at `saves/<shader id>/.cache/pipeline-cache.bin`.

Found: the cache file was rewritten on most starts ("pipeline cache saved" again on a second
start) although the pipelines were the same: the driver writes the entries in an order that
differs from run to run, and the engine compared every byte. Fixed afterwards (2026-12-10): the
file is left alone when the driver's 32-byte header and the length are unchanged. Checked on the
PC only; not yet seen on the console.

Not checked on the console: pad and mouse wake, the watchdog cases, a missing engine, uninstall
removing the cache, cloud sync skipping `.cache/` (needs a dashboard built with the new SDK),
`seed_frames` (looked at only as "it runs"), a side-by-side comparison with the site, Liquid
Chrome and Caustic LBM frame rates.
