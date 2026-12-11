/* SPDX-License-Identifier: MIT */
#include <pinstant/pin_v3d_platform.h>
#include <string.h>
static int valid(const struct pinv3d_context *c) { return c && c->api; }
static int64_t fence_result(int64_t fence) {
  return fence == 0 ? PIN_E_IO : fence;
}
static void publish_writes(void) {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
static uint32_t capability(const struct pin_abi *a, uint32_t id) {
  uint64_t value = 0;
  return a->gpu_get_param(id, &value) == 0 && value != 0;
}
int pinv3d_open(struct pinv3d_context *c, const struct pin_abi *a) {
  if (!c)
    return PIN_E_INVAL;
  memset(c, 0, sizeof(*c));
  if (!a || a->abi_major != PIN_ABI_MAJOR || !PIN_ABI_HAS(a, gpu_wait_bo) ||
      !a->gpu_get_param || !a->gpu_bo_create || !a->gpu_bo_info ||
      !a->gpu_bo_free || !a->gpu_submit_cl || !a->gpu_wait)
    return PIN_E_NOSYS;
  uint64_t up = 0;
  int result = a->gpu_get_param(PIN_V3D_PARAM_UP, &up);
  if (result < 0)
    return result;
  if (!up)
    return PIN_E_GONE;
  c->api = a;
  c->tfu = a->gpu_submit_tfu && capability(a, PIN_V3D_PARAM_SUPPORTS_TFU);
  c->csd = a->gpu_submit_csd && capability(a, PIN_V3D_PARAM_SUPPORTS_CSD);
  c->cache_flush = capability(a, PIN_V3D_PARAM_SUPPORTS_CACHE_FLUSH);
  c->bin_overlap = capability(a, PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP);
  return 0;
}
int pinv3d_bo_create(const struct pinv3d_context *c, uint64_t size,
                     uint32_t flags, struct pin_bo *out) {
  if (!valid(c) || !out || !size)
    return PIN_E_INVAL;
  if (flags & ~(PIN_BO_CACHED | PIN_BO_SCANOUT | PIN_BO_VOLATILE))
    return PIN_E_INVAL;
  memset(out, 0, sizeof(*out));
  return c->api->gpu_bo_create(size, flags, out);
}
static int range(const struct pinv3d_context *c, uint32_t handle,
                 uint64_t offset, uint64_t len, struct pin_bo *out) {
  if (!valid(c) || !handle)
    return PIN_E_INVAL;
  int result = c->api->gpu_bo_info(handle, out);
  if (result < 0)
    return result;
  if (!out->map || offset > out->size || len > out->size - offset)
    return PIN_E_INVAL;
  return 0;
}
int pinv3d_bo_map(const struct pinv3d_context *c, uint32_t handle,
                  uint64_t offset, uint64_t len, void **out) {
  if (!out)
    return PIN_E_INVAL;
  *out = NULL;
  struct pin_bo bo;
  int result = range(c, handle, offset, len, &bo);
  if (result < 0)
    return result;
  *out = (uint8_t *)bo.map + offset;
  return 0;
}
int pinv3d_bo_free(const struct pinv3d_context *c, uint32_t handle) {
  return valid(c) && handle ? c->api->gpu_bo_free(handle) : PIN_E_INVAL;
}
static int cache(const struct pinv3d_context *c, uint32_t handle,
                 uint64_t offset, uint64_t len, int invalidate) {
  struct pin_bo bo;
  int result = range(c, handle, offset, len, &bo);
  if (result < 0)
    return result;
  if (!(bo.flags & PIN_BO_CACHED) || !len)
    return 0;
  void (*fn)(void *, size_t) = c->api->mem_cache_invalidate;
  if (invalidate) {
    if (!fn)
      return PIN_E_NOSYS;
    fn((uint8_t *)bo.map + offset, (size_t)len);
  } else {
    if (!c->api->mem_cache_clean)
      return PIN_E_NOSYS;
    c->api->mem_cache_clean((uint8_t *)bo.map + offset, (size_t)len);
  }
  return 0;
}
int pinv3d_flush(const struct pinv3d_context *c, uint32_t handle,
                 uint64_t offset, uint64_t len) {
  return cache(c, handle, offset, len, 0);
}
int pinv3d_invalidate(const struct pinv3d_context *c, uint32_t handle,
                      uint64_t offset, uint64_t len) {
  return cache(c, handle, offset, len, 1);
}
int64_t pinv3d_submit_cl(const struct pinv3d_context *c,
                         const struct pin_v3d_submit_cl *s) {
  if (!valid(c) || !s)
    return PIN_E_INVAL;
  /* Syncobj IDs are not fence seqnos. Never silently discard these fields. */
  if (s->in_sync_bcl || s->in_sync_rcl || s->out_sync || s->extensions ||
      s->perfmon_id)
    return PIN_E_NOSYS;
  if (s->flags & ~(PIN_V3D_SUBMIT_CL_FLUSH_CACHE|PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT))
    return PIN_E_NOSYS; /* DRM bit 0 = cache flush, not syncobj output. */
  if ((s->flags & PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT) && !c->bin_overlap)
    return PIN_E_NOSYS;
  if ((s->flags & PIN_V3D_SUBMIT_CL_FLUSH_CACHE) && !c->cache_flush)
    return PIN_E_NOSYS;
  publish_writes();
  return fence_result(c->api->gpu_submit_cl(s));
}
int64_t pinv3d_submit_tfu(const struct pinv3d_context *c,
                          const struct pin_v3d_submit_tfu *s) {
  if (!valid(c) || !s)
    return PIN_E_INVAL;
  if (!c->tfu || s->in_sync || s->out_sync || s->flags || s->extensions)
    return PIN_E_NOSYS;
  publish_writes();
  return fence_result(c->api->gpu_submit_tfu(s));
}
int64_t pinv3d_submit_csd(const struct pinv3d_context *c,
                          const struct pin_v3d_submit_csd *s) {
  if (!valid(c) || !s)
    return PIN_E_INVAL;
  if (!c->csd || s->in_sync || s->out_sync || s->flags || s->extensions ||
      s->perfmon_id)
    return PIN_E_NOSYS;
  publish_writes();
  return fence_result(c->api->gpu_submit_csd(s));
}
int pinv3d_wait(const struct pinv3d_context *c, int64_t fence,
                uint64_t timeout_us) {
  return valid(c) && fence > 0 ? c->api->gpu_wait(fence, timeout_us)
                               : PIN_E_INVAL;
}
int pinv3d_wait_bo(const struct pinv3d_context *c, uint32_t handle,
                   uint64_t timeout_us) {
  if (!valid(c) || !handle)
    return PIN_E_INVAL;
  if (!c->api->gpu_wait_bo)
    return PIN_E_NOSYS;
  return c->api->gpu_wait_bo(handle, timeout_us);
}
int pinv3d_present(const struct pinv3d_context *c, uint32_t handle,
                   uint32_t width, uint32_t height, uint32_t pitch) {
  if (!valid(c) || !width || !height || width > UINT32_MAX / 4 ||
      pitch < width * 4)
    return PIN_E_INVAL;
  if (!PIN_ABI_HAS(c->api, display_commit) || !c->api->display_commit)
    return PIN_E_NOSYS;
  struct pin_bo bo;
  int result = range(c, handle, 0, (uint64_t)pitch * height, &bo);
  if (result < 0)
    return result;
  if (!(bo.flags & PIN_BO_SCANOUT))
    return PIN_E_INVAL;
  struct pin_plane p;
  memset(&p, 0, sizeof(p));
  p.bo_handle = handle;
  p.format = PIN_FMT_XRGB8888;
  p.pitch = pitch;
  p.src_w = width;
  p.src_h = height;
  p.alpha = 255;
  return c->api->display_commit(&p, 1, PIN_COMMIT_WAIT);
}
