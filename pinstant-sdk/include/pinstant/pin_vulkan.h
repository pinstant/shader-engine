/* SPDX-License-Identifier: MIT
 * Experimental static Vulkan runtime and native HVS presentation.
 * Requires the OS PTH1 minor-4 provider. This incomplete profile is not a
 * Vulkan conformance claim; see runtime/libpinvulkan/README.md.
 */
#ifndef PIN_VULKAN_H
#define PIN_VULKAN_H
#include <vulkan/vulkan_core.h>
#include <pinstant/pin_loading_job.h>
#include <pinstant/pin_threads.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Standard Vulkan entrypoint lookup is provided by libpinvulkan. */
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance,const char *);
struct pin_vk_setup {const struct pin_loading_api *jobs;uint64_t handle;const struct pin_threads_api *threads;};
/* Main-only setup worker with native TLS, OS pumping, progress card and joined
 * retirement. Cancellation is observed at safe task boundaries; a Vulkan call
 * already in progress is allowed to finish. Returns work's result, an OS error,
 * PIN_LOADING_CANCELLED, or PIN_E_NOSYS on firmware without loading jobs. */
int pin_vk_run_setup(const struct pin_loading_desc *,int (*work)(const struct pin_vk_setup *,void *),void *);
int pin_vk_setup_progress(const struct pin_vk_setup *,const char *stage,int progress);
int pin_vk_setup_cancelled(const struct pin_vk_setup *);
/* One native fullscreen surface per application. Enable VK_KHR_surface when
 * creating the instance and VK_KHR_swapchain on the device. width/height are
 * the logical rendering extent (0/0 selects the display's native extent).
 * KHR capabilities, swapchain, acquire and present commands then operate on
 * this surface. Native WSI currently supports FIFO, 2-3 images, BGRA8 UNORM or
 * SRGB, identity transform, opaque alpha and COLOR_ATTACHMENT usage. Platform
 * operations run on main; queue rendering may run on workers. */
VkResult pin_vk_create_surface(VkInstance,uint32_t width,uint32_t height,VkSurfaceKHR *);
/* Makes existing chains out-of-date. Recreate using oldSwapchain, then destroy
 * old framebuffers/views/chain after their work finishes. Main only. */
VkResult pin_vk_resize_surface(VkInstance,VkSurfaceKHR,uint32_t width,uint32_t height);
/* Waits for fence completion before presenting a live LINEAR
 * VK_FORMAT_B8G8R8A8_UNORM image bound to memory. offset/row_pitch come from
 * vkGetImageSubresourceLayout. Returns a PIN_E_* error or zero.
 * Keep the memory/image alive while displayed. Use at least two targets and
 * wait for each display latch before reusing the previous target. Main only.
 * This native interop is separate from Vulkan WSI/swapchains.
 */
int pin_vk_present(VkDevice device,VkFence fence,VkDeviceMemory memory,
                   VkDeviceSize offset,uint32_t width,uint32_t height,uint32_t row_pitch);
#ifdef __cplusplus
}
#endif
#endif
