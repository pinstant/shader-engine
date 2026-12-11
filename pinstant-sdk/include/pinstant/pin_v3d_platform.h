/* SPDX-License-Identifier: MIT
 * Experimental native platform helpers for a Mesa/V3DV port.
 * This is not a Vulkan implementation. Unsupported sync is rejected explicitly.
 */
#ifndef PIN_V3D_PLATFORM_H
#define PIN_V3D_PLATFORM_H
#include <pinstant/pin_abi.h>
#ifdef __cplusplus
extern "C" {
#endif
struct pinv3d_context {
  const struct pin_abi *api;
  uint32_t tfu, csd, cache_flush, bin_overlap;
};
int pinv3d_open(struct pinv3d_context *, const struct pin_abi *);
int pinv3d_bo_create(const struct pinv3d_context *, uint64_t, uint32_t,
                     struct pin_bo *);
int pinv3d_bo_map(const struct pinv3d_context *, uint32_t, uint64_t, uint64_t,
                  void **);
int pinv3d_bo_free(const struct pinv3d_context *, uint32_t);
int pinv3d_flush(const struct pinv3d_context *, uint32_t, uint64_t, uint64_t);
int pinv3d_invalidate(const struct pinv3d_context *, uint32_t, uint64_t,
                      uint64_t);
int64_t pinv3d_submit_cl(const struct pinv3d_context *,
                         const struct pin_v3d_submit_cl *);
int64_t pinv3d_submit_tfu(const struct pinv3d_context *,
                          const struct pin_v3d_submit_tfu *);
int64_t pinv3d_submit_csd(const struct pinv3d_context *,
                          const struct pin_v3d_submit_csd *);
int pinv3d_wait(const struct pinv3d_context *, int64_t, uint64_t);
int pinv3d_wait_bo(const struct pinv3d_context *, uint32_t, uint64_t);
int pinv3d_present(const struct pinv3d_context *, uint32_t, uint32_t, uint32_t,
                   uint32_t);
#ifdef __cplusplus
}
#endif
#endif
