# tools/shaders/fx: the pgl effect programs

`runtime/v3d/pgl_fx_shaders.h` holds the fragment programs behind
`<pgl/pgl_fx.h>` (smoke ring, glass, two blur steps) as V3D 4.2 QPU code. Like
pgl's fixed shaders (`../pgl`), they are compiled on a PC by Mesa's V3D
compiler; nothing is compiled on the console.

| Path | What |
|---|---|
| `shaders/*.frag` | the programs, Vulkan GLSL (original work, MIT) |
| `shaders/fx.vert` | the vertex shader they are compiled with: pgl's TEX one, unchanged |
| `shaders/check_tex.frag` | pgl's TEX fragment shader, compiled in the same run as a self-check |
| `fx_capture.c`, `run_capture.sh` | make v3dv compile one pipeline per program and print code, uniforms, program data |
| `dump/fx_mesa_dump.txt` | that output: all the generator needs |
| `dump/fx_qpu_disasm.txt` | Mesa's disassembly of the same code, for reading |
| `gen_pgl_fx.py` | dump -> `pgl_fx_shaders.h` (pure Python, runs anywhere) |

## Regenerate the header (any OS)

    python tools/shaders/fx/gen_pgl_fx.py

The committed dump reproduces the committed header exactly. The generator
refuses to write unless Mesa produced, in the same run, exactly the TEX
vertex, coordinate and fragment code that is in `pgl_shaders.h`, and the same
vertex stages for every effect pipeline: effects are drawn with pgl's stock
TEX vertex stages and shader record, only the fragment program and its
uniform stream differ.

## Change or add a program (Linux or WSL)

1. Mesa reference tree as for `../pgl`: `bash tools/shaders/build_mesa_ref.sh`,
   then `bash tools/shaders/pgl/run_pgl_capture.sh` once (it applies
   `../pgl/mesa_pgl_dump.patch`). Also `glslangValidator` (apt `glslang-tools`).
   Mesa commit of the committed dump: first line of `dump/fx_mesa_dump.txt`
   (`2e34725b845a`, the commit `pgl_shaders.h` was made with).
2. Edit `shaders/<name>.frag`. Rules a program must keep:
   - inputs `v_uv` (vec2) and `v_col` (vec4), and it must read all six
     components (otherwise Mesa trims the vertex stages and the generator stops);
   - parameters in one `push_constant` block of at most 32 floats; no UBOs;
   - at most two samplers (`tex` at binding 0, `tex2` at binding 1); with two,
     each must read a different set of components (that is how the generator
     tells which is which; add the masks to `PROGRAMS` in `gen_pgl_fx.py`);
   - no `discard`, no depth write, no derivatives of your own, no loops.
3. `bash tools/shaders/fx/run_capture.sh` (from a copy inside WSL if the tree is
   on a Windows drive), copy `dump/` back, then `python tools/shaders/fx/gen_pgl_fx.py`.
4. Change the C twin in `include/pgl/pgl_fx_ref.h` the same way and run
   `python -m pytest tests/tools/test_pgl_fx.py` (compares twin and GLSL on a PC GPU)
   and `python tests/host/run_pgl_fx_tests.py`.
5. A new program gets the next number in `<pgl/pgl_fx.h>` (numbers are never
   reused), a row in `fx_nparams` (`runtime/pgl/pgl.c`), and `PGL_FX_API` goes up.

Instruction counts are printed by the generator and are in the header's
comments. They are counts of compiled code; nothing here measures speed.

SPDX-License-Identifier: MIT
