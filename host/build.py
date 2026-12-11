#!/usr/bin/env python3
"""Build the host reference runner (host/shader-host[.exe]) with clang or cc.
Needs the Vulkan headers and loader: the LunarG Vulkan SDK (VULKAN_SDK set) on Windows,
libvulkan-dev on Linux."""
import os, shutil, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); PROJ = os.path.dirname(HERE)
cc = shutil.which('clang') or shutil.which('cc') or sys.exit('host/build.py: no C compiler (clang or cc)')
out = os.path.join(HERE, 'shader-host' + ('.exe' if os.name == 'nt' else ''))
cmd = [cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-D_CRT_SECURE_NO_WARNINGS',
       os.path.join(HERE, 'host_main.c'), os.path.join(PROJ, 'src', 'se_core.c'), '-o', out]
sdk = os.environ.get('VULKAN_SDK')
if os.name == 'nt':
    if not sdk:
        sys.exit('host/build.py: set VULKAN_SDK (LunarG Vulkan SDK)')
    cmd += ['-I' + os.path.join(sdk, 'Include'), '-L' + os.path.join(sdk, 'Lib'), '-lvulkan-1']
else:
    cmd += ['-lvulkan', '-lm']
subprocess.run(cmd, check=True)
print(out)
