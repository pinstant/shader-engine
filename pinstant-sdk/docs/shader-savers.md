# Shader screensavers

A shader screensaver is a **data-only package**: Shadertoy-style GLSL sources, a pass graph, a few
settings, a licence block, and the SPIR-V compiled when the package is made. It has no program of
its own. One shared **shader engine** (`org.pinstant.engine.shader`, format `shadertoy`) draws it,
through the same engine mechanism that runs ROMs (`making-an-engine.md`).

Status: **not yet run on a console**. The engine is built on the SDK's Vulkan API (`vulkan.md`).
A shader package is an ordinary package. What keeps an unsettled one out of a store: `--release`
refuses a licence that is not `confirmed`, `pinpub publish` refuses a package whose
`license_terms.status` is not `confirmed`, and `"availability": "engine-test"` is never packaged.

## Make one

```sh
pin shader new my-shader --from-shadertoy unpacked/   # from an unpacked definition (passes.json + .glsl)
# fill in the licence block in my-shader/shader.json, add my-shader/LICENSE.txt
pin shader check my-shader                            # graph + licence rules, compile, spirv-val
pin shader package my-shader                          # dist/<id>-<version>.tar.zst
pin shader package my-shader --release                # also needs a confirmed licence
```

Needs `glslangValidator` and `spirv-val` on PATH (or `VULKAN_SDK` set): the LunarG Vulkan SDK, or
the `glslang-tools` and `spirv-tools` packages.

## shader.json

```json
{
  "format": 1,
  "id": "org.example.shader.thing", "title": "Thing", "version": 1, "description": "...",
  "source":  { "author": "name", "url": "https://www.shadertoy.com/view/XXXXXX", "retrieved": "2026-12-09" },
  "license": { "spdx": "MIT", "class": "A", "status": "confirmed",
               "source_header": "The MIT License / Copyright (c) 2020 name",
               "page_label": "MIT", "attribution": "\"Thing\" by name, https://...", "text": "LICENSE.txt" },
  "render":   { "width": 640, "height": 360, "upscale": "linear" },
  "time":     { "wrap_s": 3600, "max_delta_s": 0.0667, "scale": 1 },
  "mouse":    { "mode": "none" },
  "watchdog": { "frozen_s": 0, "activity": 0.002, "reseed_s": 0, "nan": true, "slow_ms": 0, "min_height": 90 },
  "passes": [
    { "name": "Common",   "type": "common", "file": "src/common.glsl" },
    { "name": "Buffer A", "type": "buffer", "slot": "A", "file": "src/buffer-a.glsl", "format": "rgba16f",
      "inputs": [ { "channel": 0, "pass": "Buffer A", "filter": "linear", "wrap": "repeat" } ] },
    { "name": "Cube A",   "type": "cubemap", "size": 256, "file": "src/cube.glsl", "inputs": [] },
    { "name": "Volume A", "type": "volume", "size": [32, 32, 32], "file": "src/volume.glsl", "inputs": [] },
    { "name": "Image",    "type": "image", "file": "src/image.glsl",
      "inputs": [ { "channel": 0, "pass": "Buffer A", "filter": "mipmap", "wrap": "clamp" },
                  { "channel": 1, "asset": "noise-rgba-256", "filter": "linear", "wrap": "repeat" } ] }
  ],
  "compat": [ { "file": "src/image.glsl", "find": "old text", "replace": "new text", "why": "..." } ]
}
```

### Licence block (mandatory)

Every shader carries: the author, the source URL, the date it was retrieved, the licence as the
**source header** states it, the licence label the **page** shows, an attribution line and the
licence text (a file that ships in the package). `class` is the evidence class
(A header and label agree, A- header only, B label and a matching header fragment, C label only,
X label contradicted by the header, `own` your own work); `status` is `confirmed`,
`needs-author-confirmation` or `incomplete`.

- Accepted licences: MIT, CC0-1.0, WTFPL, CC-BY-3.0/4.0, CC-BY-SA-3.0/4.0, CC-BY-NC-SA-3.0/4.0.
- `--release` refuses a package whose status is not `confirmed`, and classes B, C and X unless
  `license.author_confirmation` records who confirmed, when and where.
- The package manifest gets a `license_terms` object (attribution, author, source URL, date, both
  licence statements, class, `non_commercial`, `share_alike`, `attribution_required`, `price`) and
  the attribution line with the NC / SA terms at the end of the description.
- A non-commercial licence locks the package to `"price": "free-only"`: `pinpkg` refuses
  `license_terms` that say otherwise, and refuses a non-commercial package that carries a price.
- `age_rating` defaults to PEGI 3. That is a default, not an assessment: `pin shader package` says
  so when it applies it. Set `"age_rating"` in `shader.json` once someone has looked.
- `"availability": "engine-test"` keeps a shader as a PC test of the engine: `check` and `bundle`
  work, `package` refuses. Use it for shaders that are too slow for the console or whose licence
  is not settled.
- The GLSL sources ship in the package unchanged, headers included (`shader/src/`).

### Passes

`image` (exactly one), `buffer` (slots A-D), `common` (prepended to every pass), `cubemap`
(one, `mainCubemap(out vec4, in vec2 fragCoord, in vec3 rayOri, in vec3 rayDir)`, six faces of
`size`), `volume` (one, `mainVolume(out vec4 voxel, in vec3 voxelCoord)`, a writable 3D texture of
`size`; the coordinate is the voxel's centre, x + 0.5 and so on. The entry point is the one
shadertoy.com uses. Take the volume's size from `textureSize(iChannelN, 0)` on the volume itself,
as shaders on the site do; this engine also sets `iResolution` to it in that pass, which the site
was not checked for).

Order per frame is Shadertoy's: Buffer A, B, C, D, cubemap, volume, image. A pass reads **this
frame's** output of passes that ran before it and **last frame's** output of itself and of later
passes. In frame 0 every target is zero.

Inputs: `pass` (a buffer, cubemap or volume pass) or `asset` (an engine texture), with `filter`
`nearest` / `linear` / `mipmap` and `wrap` `clamp` / `repeat`. A target gets a mip chain, rebuilt
every frame, only if some input reads it with `mipmap`. Targets are RGBA16F; `"format": "rgba32f"`
is allowed when every reader uses `nearest` (the console's GPU cannot filter 32-bit floats).

Engine assets (Shadertoy's stock inputs are not redistributed; these are the engine's own):
`noise-rgba-256`, `noise-rgba-64`, `noise-grey-256`, `texture-abstract`,
`texture-organic`, `font-atlas`, `noise3d-rgba-32`, `noise3d-grey-32` (3D), `cubemap-sky` (cube),
`keyboard` (always all zero), `black`. Audio, video, webcam and microphone inputs do not exist.

### Settings

- `render`: the internal resolution (`iResolution` of buffers and image) and how it is scaled to
  the screen: `linear` (the display hardware scales; free) or `nearest` (pixel art, automata).
- `time`: `iTime` starts again at `wrap_s`; `iTimeDelta` never exceeds `max_delta_s`.
- `mouse`: `none` (`iMouse` is zero), `fixed` (`x`, `y` in 0..1) or `orbit` (a slow ellipse:
  `x`, `y`, `rx`, `ry`, `period_s`). `"button": true` holds the button down.
- `watchdog`: restart the shader (frame 0, time 0, buffers cleared) when the picture has changed
  on less than `activity` of the screen for `frozen_s` seconds, when a buffer holds NaN or Inf
  (`nan`), or every `reseed_s` seconds; `slow_ms` drops the internal resolution in steps of 3/4
  down to `min_height` when frames take longer than that. `seed_frames: N` makes every run start
  differently without touching the source: in the first N frames of a run the buffer passes get
  `fragCoord` shifted by a whole number of pixels chosen from the clock and the run count, so a
  shader that seeds itself from a hash of the pixel position (Game of Life: frames 0 and 1) gets
  a new pattern each time. Use it only when those frames do nothing but seed.

### What the compiler does for web-written source

Shadertoy source is GLSL ES 3.00 for a browser. It is compiled as GLSL ES 3.20 to Vulkan SPIR-V,
with three accommodations, all made at compile time (the shipped source is not touched):

- every function-local variable is zero-initialised (browsers guarantee that; SPIR-V does not, and
  real shaders depend on it);
- `pow(x, y)` with `y` exactly 2, 3 or 4 multiplies, so a negative `x` is defined;
- a call `M()` of a one-parameter macro is accepted.

Anything else goes in `compat`: a list of exact find / replace edits with a reason each.

## How it runs

The shader package's manifest has `"type": "app"`, `"category": "Screen savers"`,
`"requires": {"format": "shadertoy", "format_api": 1}` and `"content": ["shader/shader.pshd"]`.
It shows up in Settings > Screensaver once the engine is installed. The kernel starts the engine in
the screensaver slot with the shader package as its game folder and the shader package's own data
folder as its save folder: the pipeline cache the driver builds on first run is kept there
(`.cache/pipeline-cache.bin`; `.cache/` is never cloud-synced, see `files-and-saves.md`), so
uninstalling a shader frees everything it used.

Needs an OS with the engine-run screensaver change (kernel branch `shader-engine`).
