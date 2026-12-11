/* SPDX-License-Identifier: MIT */
#include <pinstant/pin.h>
#include <pinstant/pin_thread_libc.h>
#include <pinstant/pin_vulkan.h>
#include <string.h>
#include <stddef.h>
extern int pinstant_runtime_init(const struct pin_abi *,const struct pin_threads_api *);
extern int pinstant_v3d_init_threaded(const struct pin_abi *,const struct pin_threads_api *);
extern PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance,const char *);
extern int pinstant_vk_scanout(VkDevice,VkFence,VkDeviceMemory,uint32_t *);
extern VkResult pinstant_vk_surface_create(VkInstance,uint32_t,uint32_t,VkSurfaceKHR *);
extern VkResult pinstant_vk_surface_resize(VkInstance,VkSurfaceKHR,uint32_t,uint32_t);
extern int pinstant_runtime_setup(const struct pin_loading_api *,const struct pin_loading_desc *,int (*)(const struct pin_vk_setup *,void *),void *);
static const struct pin_threads_api *threads;
int pin_vk_run_setup(const struct pin_loading_desc *d,int (*work)(const struct pin_vk_setup *,void *),void *arg) {
    if(!threads || threads->context_index()!=0)return PIN_E_ACCES;
    if(!d || !work)return PIN_E_INVAL;
    const struct pin_loading_api *jobs=(const void *)pin_boot_info()->get_abi(PIN_LOADING_ABI,sizeof(*jobs));
    if(!jobs || jobs->abi_major!=PIN_LOADING_ABI || jobs->size<sizeof(*jobs) ||
       !jobs->begin || !jobs->attach || !jobs->update || !jobs->status || !jobs->finish)return PIN_E_NOSYS;
    return pinstant_runtime_setup(jobs,d,work,arg);
}
int pin_vk_setup_progress(const struct pin_vk_setup *s,const char *stage,int progress) {
    if(!s || !stage)return PIN_E_INVAL;
    struct pin_loading_update u={.size=sizeof(u),.progress=progress};
    size_t n=strlen(stage);if(n>=sizeof(u.stage))return PIN_E_NAMETOOLONG;
    memcpy(u.stage,stage,n+1);return s->jobs->update(s->handle,&u);
}
int pin_vk_setup_cancelled(const struct pin_vk_setup *s) {
    if(!s)return 1;
    struct pin_loading_status status={.size=sizeof(status)};
    return s->jobs->status(s->handle,&status)?1:(int)status.cancel_requested;
}
void __pin_platform_init(void) {
    threads=(const void *)pin_boot_info()->get_abi(PIN_THREADS_ABI,sizeof(*threads));
    if(!threads)threads=(const void *)pin_boot_info()->get_abi(PIN_THREADS_ABI,offsetof(struct pin_threads_api,gpu_submit_csd));
    if(!threads)threads=(const void *)pin_boot_info()->get_abi(PIN_THREADS_ABI,offsetof(struct pin_threads_api,gpu_wait));
    /* Vulkan preview: say plainly why the app stops; pin_panic logs the line and exits with status 1. */
    if (!threads || threads->abi_minor<4 || !threads->gpu_submit_cl || !threads->gpu_poll)
        pin_panic("This app uses Vulkan (preview) but this Pinstant OS has no Vulkan GPU interface (needs threads ABI PTH1 minor 4). Update the OS.");
    if (threads->context_index()!=0)
        pin_panic("Vulkan (preview) is only available to the foreground app");
    int r=pin_thread_libc_init(threads);
    if (!r) r=pinstant_runtime_init(pin_abi(),threads);
    if (!r) r=pinstant_v3d_init_threaded(pin_abi(),threads);
    if (r) pin_panic("Vulkan (preview) could not start on this Pinstant OS: GPU setup failed (%d)",r);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance,const char *name) {
    if (!name) return NULL;
    if (!strcmp(name,"vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    return vk_icdGetInstanceProcAddr(instance,name);
}
VkResult pin_vk_create_surface(VkInstance i,uint32_t w,uint32_t h,VkSurfaceKHR *s) {
    if(!threads || threads->context_index()!=0)return VK_ERROR_INITIALIZATION_FAILED;
    return pinstant_vk_surface_create(i,w,h,s);
}
VkResult pin_vk_resize_surface(VkInstance i,VkSurfaceKHR s,uint32_t w,uint32_t h) {
    if(!threads || threads->context_index()!=0)return VK_ERROR_INITIALIZATION_FAILED;
    return pinstant_vk_surface_resize(i,s,w,h);
}
int pin_vk_present(VkDevice device,VkFence fence,VkDeviceMemory memory,
                   VkDeviceSize offset,uint32_t width,uint32_t height,uint32_t pitch) {
    if (!threads || threads->context_index()!=0) return PIN_E_ACCES;
    if (!width || !height || width>UINT32_MAX/4 || pitch<width*4 || offset>UINT32_MAX)
        return PIN_E_INVAL;
    uint32_t handle=0;
    int r=pinstant_vk_scanout(device,fence,memory,&handle);
    if (r) return r;
    struct pin_bo bo;
    r=pin_abi()->gpu_bo_info(handle,&bo);
    if (r) return r;
    if (offset>bo.size || (uint64_t)pitch*height>bo.size-offset) return PIN_E_INVAL;
    struct pin_plane p={.bo_handle=handle,.bo_offset=(uint32_t)offset,.format=PIN_FMT_XRGB8888,
        .pitch=pitch,.src_w=width,.src_h=height,.alpha=255};
    return pin_abi()->display_commit(&p,1,PIN_COMMIT_WAIT);
}
