#!/bin/bash
# run_capture.sh - dev PC only (WSL Ubuntu, no sudo). Compiles the pgl fx
# fragment shaders with Mesa's V3D 4.2 compiler and writes dump/fx_mesa_dump.txt
# and dump/fx_qpu_disasm.txt. gen_pgl_fx.py turns the first into
# runtime/v3d/pgl_fx_shaders.h (it needs only the dump, so it runs anywhere).
#
# Needs the Mesa reference tree that pgl_shaders.h was made with:
#   tools/shaders/build_mesa_ref.sh          builds ~/v3dtool/mesa + the v3d drm-shim
#   tools/shaders/pgl/run_pgl_capture.sh     applies pgl/mesa_pgl_dump.patch (once)
# and glslangValidator (apt: glslang-tools). Run from a copy inside WSL if this
# tree is on a Windows drive (see README.md).
set -e
export PATH=$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin
HERE=$(cd "$(dirname "$0")" && pwd)
W=${V3DTOOL:-$HOME/v3dtool}
grep -q pgl_dump_variant $W/mesa/src/broadcom/vulkan/v3dv_pipeline.c || { echo "Mesa tree is not instrumented (see header)"; exit 1; }
cd "$HERE"
mkdir -p build dump
PROGS="check_tex portal glass blur_down blur_up"
glslangValidator -V -o build/fx.vert.spv shaders/fx.vert >/dev/null
ARGS=""
for p in $PROGS; do
    glslangValidator -V -o build/$p.frag.spv shaders/$p.frag >/dev/null
    ARGS="$ARGS $p=build/$p.frag.spv"
done
gcc -O1 -g -Wall -I$W/mesa/include -o build/fx_capture fx_capture.c -ldl
export LD_LIBRARY_PATH=$HOME/.local/lib/x86_64-linux-gnu
export LD_PRELOAD=$W/mesa/build/src/broadcom/drm-shim/libv3d_noop_drm_shim.so
export V3D_GPU_ID=42                 # the shim defaults to 7.1 (Pi 5)
export MESA_SHADER_CACHE_DISABLE=true
ICD=$W/mesa/build/src/broadcom/vulkan/libvulkan_broadcom.so
clean() { sed 's/^MESA: info: //' | grep -v 'Opening  failed\|failed to stat DRM'; }
(echo "PGL MESA_REV $(git -C $W/mesa rev-parse --short=12 HEAD)"
 echo "PGL GLSLANG $(glslangValidator --version | head -1)"
 for p in fx.vert $(for q in $PROGS; do echo $q.frag; done); do echo "PGL SOURCE $p $(sha256sum shaders/$p | cut -c1-16)"; done
 PGL_DUMP=1 ./build/fx_capture $ICD build/fx.vert.spv $ARGS 2>&1 | grep '^PGL \|^device') > dump/fx_mesa_dump.txt
V3D_DEBUG=fs,qpu ./build/fx_capture $ICD build/fx.vert.spv $ARGS 2>&1 | clean | grep -v '^PGL QPU \|^PGL UNIF ' > dump/fx_qpu_disasm.txt
grep -c 'PGL PIPELINE_END' dump/fx_mesa_dump.txt
echo "dumps in $HERE/dump; now: python3 gen_pgl_fx.py"
