# tools/shaders — V3D shader reference tooling

pgl draws with a small set of fixed QPU shader variants
(`runtime/v3d/pgl_shaders.h`). They are not hand-written: a known-good
driver (Mesa's `v3dv` Vulkan driver, run on Mesa's `v3d` drm-shim as a
V3D 4.2, the Pi 4/400 GPU) compiles GLSL versions of them, and these tools
capture what it would send to the hardware and turn it into a C header.

| Path | What |
|---|---|
| `pgl/*.vert`, `pgl/*.frag` | GLSL source of the pgl variants (TEX, TEX_ATEST, COLOR) |
| `pgl/*_vert.h`, `pgl/*_frag.h` | SPIR-V of those (`glslangValidator -V --vn <name> -o <name>.h <src>`, Vulkan SDK) |
| `pgl/pgl_capture.c`, `pgl/run_pgl_capture.sh`, `pgl/mesa_pgl_dump.patch` | drive v3dv on the drm-shim and dump QPU code, uniforms, shader records, texture/sampler state |
| `pgl/*_dump.txt` | the captured dumps the current header was made from |
| `pgl/v3d_packet.xml` | Mesa's packet description (MIT), used to decode the dumps |
| `pgl/gen_pgl_shaders.py` | dumps -> `pgl_shaders.h` (pure Python, runs anywhere) |
| `build_mesa_ref.sh`, `tri.*` | builds Mesa + the drm-shim (WSL/Linux, no sudo) and the one-triangle reference |

## Regenerate the header (any OS)

    pin shaders            # = python tools/shaders/pgl/gen_pgl_shaders.py -o runtime/v3d/pgl_shaders.h

then `pin sdk --force` to rebuild libpgl. The committed dumps reproduce the
committed header exactly.

## Capture new dumps (Linux or WSL)

1. `bash tools/shaders/build_mesa_ref.sh` (clones and builds libdrm + Mesa
   with the broadcom Vulkan driver and drm-shim into `~/v3dtool`).
2. Edit/add GLSL in `pgl/`, rebuild the SPIR-V headers, and add the pipeline
   to `pgl_capture.c`.
3. `bash tools/shaders/pgl/run_pgl_capture.sh` (applies the dump patch to
   Mesa once, runs the capture, writes the three `*_dump.txt`).
4. `pin shaders`, then extend pgl's back end (`runtime/pgl/pgl_v3d.c`) to
   use the new variant.

The effect programs of `<pgl/pgl_fx.h>` have their own folder and generator:
[fx/README.md](fx/README.md).

Nothing here runs on the console; games never need it. Copied from the
Pi400ConsoleProject's `tools/v3d-ref` (own code, MIT, relicensed by its
authors); Mesa and libdrm, which the scripts download and build, are MIT.

SPDX-License-Identifier: MIT
