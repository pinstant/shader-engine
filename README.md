# Pinstant shader engine

Runs **shader screensavers** on Pinstant: Shadertoy-style GLSL shaders published as small
data-only packages (sources, pass graph, SPIR-V compiled at packaging time, licence block). This
project is the engine (`org.pinstant.engine.shader`, format `shadertoy`), its own substitute
textures, the shader packages, and a host reference runner with tests.

## Status: private, unpublished; runs on the console

- All nine packaged shaders ran on a Raspberry Pi 400 on 2026-12-09/10: seven at 60 fps, two at
  30 fps. Figures and what was not checked: `docs/ENGINE-DESIGN.md`, section 16.
- It needs an OS with engine-run screensavers (kernel branch `shader-engine`) and an SDK with
  `pin shader` (branch `shader-engine`; the copy in `pinstant-sdk/` has it, `SDK-PIN.json` says
  which commit).
- Nothing is published. Three of the shaders must not be: see `shaders/README.md`.
- Design, the hardware test list and the open points: `docs/ENGINE-DESIGN.md`.

| Folder | What |
|---|---|
| `src/se_core.c`, `se_core.h` | the engine: pass graph, targets, mips, watchdog. Platform-neutral Vulkan 1.0 |
| `src/se_format.h` | the bundle format (`shader.pshd`) and the asset format (`.pstx`) |
| `src/main_pinstant.c` | the console program (SDK Vulkan, swapchain, engine launch info) |
| `host/` | headless reference runner for a PC GPU: PNG frames, validation layers |
| `test/run_tests.py` | 32 behaviour tests on the host runner |
| `tools/make_assets.py` | generates `assets/*.pstx` (original noise, textures, cubemap, font atlas) |
| `tools/import_shaders.py` | rebuilds `shaders/<slug>/` from unpacked Shadertoy definitions |
| `tools/render_all.py` | renders every shader package to PNG on the host |
| `shaders/` | **content**: the shader packages, each with its own author and licence, two of them non-commercial share-alike. Not part of the engine package, not MIT: read `shaders/README.md` |
| `tools/make_art.py` | store pictures for each shader and the engine, cut from frames rendered on the host |
| `build.py` | builds the engine package and every releasable shader package |
| `host/check.py` | checks that need no GPU: formats, licences, attribution, source hashes, compilation |
| `pinstant-sdk/` | the SDK this project builds with (`SDK-PIN.json`) |
| `shaders-builtin/` | the engine's two own shaders, compiled into `src/se_builtin_spv.h` |

## Build

Needs Python 3.8+, LLVM 15+ and zstd (`pip install zstandard`) for the engine; the shader packages
also need `glslangValidator` and `spirv-val` (LunarG Vulkan SDK, or glslang-tools and spirv-tools).

```sh
python pinstant-sdk/tools/pin.py doctor
python host/check.py                # no GPU needed
python build.py                     # dist/org.pinstant.engine.shader-<v>.tar.zst, dist/shaders/*.tar.zst
python pinstant-sdk/tools/pin.py shader package shaders/game-of-life     # one shader
```

With a Vulkan GPU on the PC (needs `VULKAN_SDK`, clang, Pillow, numpy):

```sh
python host/build.py                                   # the host reference runner
python test/run_tests.py --sdk pinstant-sdk            # 32 behaviour tests, validation layers on
python tools/render_all.py --sdk pinstant-sdk --out out/frames
python tools/make_art.py --sdk pinstant-sdk            # store pictures from rendered frames
python tools/make_assets.py                            # regenerates assets/*.pstx (also needs scipy)
```

The native `pin` does not build Vulkan projects yet: use `pin.py` for the engine itself.
`assets/*.pstx` (11.5 MB) are the deterministic output of `tools/make_assets.py`, committed so the
build needs no numpy or scipy.

## Licences

The engine and its assets: MIT (`LICENSE`, `NOTICE`). The font atlas is drawn from Plus Jakarta
Sans (SIL OFL 1.1). Each shader in `shaders/` belongs to its author under the licence in its own
`LICENSE.txt` / `ATTRIBUTION.md`: `shaders/README.md` has the table. Two are non-commercial
share-alike and two are not confirmed; the packer refuses to package anything that is not settled.
