# Experimental native V3D platform helpers

This feature branch adds `"libs": ["pinv3d"]` and
`#include <pinstant/pin_v3d_platform.h>` for a Mesa/V3DV port. It is a small
native buffer/submission adapter, not a Vulkan driver or a DRM implementation.
No kernel ABI entries, layouts or existing library behavior change.

Initialize `struct pinv3d_context` with `pinv3d_open(&context, pin_abi())`.
Initialization verifies the ABI table prefix, GPU availability and optional
TFU/CSD/cache-flush capability reports. An advertised capability still needs
hardware validation before an upper-layer Vulkan feature can be enabled.

- `pinv3d_bo_create/map/free`: delegate allocation/lifetime to the kernel. Mapping
  returns the existing BO CPU mapping after validating the requested byte range.
  Kernel-side deferred destruction remains responsible for in-flight jobs.
- `pinv3d_flush/invalidate`: operate on validated BO ranges only. Cached mappings
  require the corresponding cache callback; absent callbacks return NOSYS.
  The caller must wait for GPU writes before invalidating and reading them.
  These functions do not promise Vulkan HOST_COHERENT memory semantics.
- `pinv3d_submit_cl/tfu/csd`: publish CPU writes and forward a supported submission.
  Return a positive 64-bit fence or a native error. A zero fence is a protocol
  error. Syncobj IDs, extensions and perfmon requests are rejected until their
  semantics are implemented; IDs are never confused with fence sequence numbers.
- `pinv3d_wait`: preserves timeout and GPU-hung results. Timeouts are microseconds.
- `pinv3d_wait_bo`: forwards BO-idle waits with native timeout/error semantics;
  missing callbacks return NOSYS. Neither wait reports an unfinished job as done.
- `pinv3d_present`: validates an XRGB8888 scanout BO's dimensions/pitch/range and
  performs a WAIT display commit. The caller remains responsible for image
  ownership and for not modifying displayed buffers.

The context contains only immutable API/capability data after initialization.
This does not assert that the current kernel permits arbitrary concurrent GPU
calls: thread-safety is part of the upcoming OS/driver contract. Do not use
successful no-op locks or synchronization to pretend that support exists.

Portable host validation (standard host headers, assertions enabled):

```
clang -std=c11 -O2 -Wall -Wextra -Werror -Iinclude runtime/libpinv3d/platform.c tests/host/test_pinv3d.c -o test_pinv3d
./test_pinv3d
```

This checks ABI truncation, capability rejection, range/overflow handling, cache
callbacks, 64-bit fences, error/timeout propagation and presentation forwarding.
It is not GPU execution evidence. The same implementation cross-compiles with
the SDK's freestanding AArch64 headers and is linked by a diagnostic package.

The ABI header now names submit-CL bit 0 correctly as
`PIN_V3D_SUBMIT_CL_FLUSH_CACHE`, matching DRM V3D. Its old misnamed macro remains
with the same literal value for source compatibility; the table/layout is unchanged.

### Independent binning capability

`PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP` (`0x1003`) reports whether the OS accepts
`PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT` (CL flag bit 1). Probe it before use; old
kernels reject the parameter and callers retain serial submission. The optional
`pinv3d_context.bin_overlap` caches that result. The ordinary v1 table, PTH table
and CL descriptor layout do not change.

The flag declares that this CL's binning/vertex work does not depend on an
earlier render result. It permits one binner to run ahead of the previous
renderer; it does not remove rendering order, compute barriers or required
cache cleaning. A Mesa integration must apply pending command-buffer barriers
and respect `needs_bcl_sync` before setting it. Do not infer independence merely
because jobs have different types. The OS retains overflow pages through render
completion and keeps BO-free drains; a larger admitted queue alone is not
hardware overlap.

### Worker compute admission (PTH1 minor 6)

The optional thread table appends `gpu_submit_csd` and advertises
`PIN_THREAD_GPU_CSD`. It validates/copies the compute descriptor under the same
owner resource lock as CL admission and shares the ordered local fence ring.
A full queue returns `PIN_E_AGAIN`; the caller retries cooperatively without
blocking the OS core. Submitted BOs remain live through fence completion.
Ordinary v1 `gpu_submit_csd` remains main-only and keeps its blocking admission.

The table is 152 bytes on AArch64, with the original 144-byte minor-5 and
136-byte minor-4 prefixes unchanged. Native Vulkan discovery requests 152,
then 144, then 136 bytes, preserving completion wakeups on minor-5 kernels.
Callers must check minor, size and pointer before using the appended function.
The ordinary v1 table remains unchanged.
