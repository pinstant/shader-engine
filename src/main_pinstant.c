/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 *
 * Shader engine for Pinstant: runs a shader screensaver package (format
 * "shadertoy") on the console's Vulkan preview. The package is data only; this
 * program is started for it by the kernel (docs/making-an-engine.md) with
 *
 *     game folder   (read-only)   the shader package: shader/shader.pshd, sources, licence
 *     save folder   (read-write)  the shader package's own data: .cache/pipeline-cache.bin (never cloud-synced)
 *     engine folder (read-only)   this package: assets/<name>.pstx
 *
 * argv[1] = "tz=<IANA zone> store=<url> [preview=1]" as for every screensaver.
 * The kernel ends a screensaver on the first key press: there is no input code here.
 *
 * NOT YET RUN ON HARDWARE. See ENGINE-DESIGN.md, "To test on the console".
 */
#define VK_NO_PROTOTYPES
#include <pinstant/pin.h>
#include <pinstant/pin_engine.h>
#include <pinstant/pin_vulkan.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "se_core.h"
#include "ss.h"

#define VK_FUNCS(X) \
    X(CreateDevice) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceSupportKHR) X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(GetDeviceQueue) X(CreateSwapchainKHR) X(GetSwapchainImagesKHR) X(CreateImageView) \
    X(CreateCommandPool) X(AllocateCommandBuffers) X(CreateSemaphore) X(CreateFence) X(WaitForFences) \
    X(ResetFences) X(AcquireNextImageKHR) X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(QueueSubmit) X(QueuePresentKHR) X(DeviceWaitIdle) X(DestroyFence) X(DestroySemaphore) \
    X(DestroyCommandPool) X(DestroyImageView) X(DestroySwapchainKHR) X(DestroyDevice) \
    X(DestroySurfaceKHR) X(DestroyInstance)
#define X(name) static PFN_vk##name vk##name;
VK_FUNCS(X)
#undef X

#define CACHE_FILE ".cache/pipeline-cache.bin"
#define OK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { pin_log("shader engine: %s failed: %d", #call, (int)r_); return 1; } } while (0)

static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkImage images[SE_MAX_OUTPUTS];
static VkImageView views[SE_MAX_OUTPUTS];
static uint32_t image_count, out_w, out_h;

static void *load_asset(void *ctx, const char *name, size_t *len)
{
    char path[96];
    (void)ctx;
    snprintf(path, sizeof path, "assets/%s.pstx", name);
    return pin_engine_data_load(path, len);
}
/* The cache lives in the shader package's own data folder: uninstalling the shader removes it. */
static void *cache_load(void *ctx, size_t *len) { (void)ctx; return pin_save_load(CACHE_FILE, len); }
static int cache_store(void *ctx, const void *data, size_t len) { (void)ctx; return pin_save_write(CACHE_FILE, data, len); }
static void log_line(void *ctx, const char *line) { (void)ctx; pin_log("%s", line); }

/* (Re)create the swapchain at w x h; the OS scales it to the display. */
static int make_swapchain(uint32_t w, uint32_t h, int resize)
{
    VkSwapchainKHR old = swapchain;
    if (resize) {
        vkDeviceWaitIdle(device);
        OK(pin_vk_resize_surface(instance, surface, w, h));
    }
    VkSurfaceCapabilitiesKHR caps;
    OK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
    if (!w || !h) { w = caps.currentExtent.width; h = caps.currentExtent.height; }
    VkSwapchainCreateInfoKHR sci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface, .minImageCount = 2,
        .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = {w, h}, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE, .oldSwapchain = old};
    OK(vkCreateSwapchainKHR(device, &sci, NULL, &swapchain));
    for (uint32_t i = 0; i < image_count; i++) vkDestroyImageView(device, views[i], NULL);
    if (old) vkDestroySwapchainKHR(device, old, NULL);
    image_count = SE_MAX_OUTPUTS;
    VkResult got = vkGetSwapchainImagesKHR(device, swapchain, &image_count, images);
    if (got != VK_SUCCESS && got != VK_INCOMPLETE) { pin_log("shader engine: no swapchain images: %d", (int)got); return 1; }
    for (uint32_t i = 0; i < image_count; i++) {
        VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        OK(vkCreateImageView(device, &vci, NULL, &views[i]));
    }
    out_w = w; out_h = h;
    return 0;
}

static int start_engine(struct se_engine **eng, const struct se_platform *plat, const void *pshd, size_t len, uint32_t w, uint32_t h)
{
    if (se_create(eng, plat, pshd, len, w, h)) return 1;
    struct se_output o = {.count = image_count, .width = out_w, .height = out_h, .format = VK_FORMAT_B8G8R8A8_UNORM,
                          .final_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    memcpy(o.image, images, sizeof o.image);
    memcpy(o.view, views, sizeof o.view);
    return se_set_output(*eng, &o) ? 1 : 0;
}

int pin_main(int argc, char **argv)
{
    struct ss_args args;
    ss_args_parse(argc, argv, &args);
    const struct pin_engine_launch *launch = pin_engine_launch();
    if (!launch || !launch->content_count) {
        pin_log("shader engine: started without a shader package; open a shader screensaver instead");
        return 0;
    }
    size_t len = 0;
    void *pshd = pin_game_load(launch->content[0], &len);
    if (!pshd || len < sizeof(struct pshd_header)) { pin_log("shader engine: cannot read %s of %s", launch->content[0], launch->game_id); return 1; }
    const struct pshd_header *hd = pshd;
    if (hd->magic != PSHD_MAGIC) { pin_log("shader engine: %s is not a shader bundle", launch->content[0]); return 1; }

    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    const char *instance_ext = VK_KHR_SURFACE_EXTENSION_NAME, *device_ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Pinstant shader engine",
                             .apiVersion = VK_API_VERSION_1_1};   /* 1.1: a volume pass renders into slices of a 3D image */
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 1, .ppEnabledExtensionNames = &instance_ext};
    OK(create_instance(&ici, NULL, &instance));
#define X(name) vk##name = (PFN_vk##name)vkGetInstanceProcAddr(instance, "vk" #name);
    VK_FUNCS(X)
#undef X
    uint32_t n = 1;
    VkResult found = vkEnumeratePhysicalDevices(instance, &n, &gpu);
    if ((found != VK_SUCCESS && found != VK_INCOMPLETE) || !n) { pin_log("shader engine: no GPU"); return 1; }
    VkQueueFamilyProperties families[8];
    uint32_t family_count = 8, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &family_count, families);
    while (family < family_count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    if (family == family_count) { pin_log("shader engine: no graphics queue"); return 1; }

    /* Linear upscale: the surface has the internal resolution and the display hardware scales it,
     * which costs the GPU nothing. Nearest (pixel art, cellular automata): the surface has the
     * display's size and the engine scales with a nearest-neighbour draw. */
    int native = hd->upscale == PSHD_UPSCALE_NEAREST;
    uint32_t iw = hd->width, ih = hd->height;
    OK(pin_vk_create_surface(instance, native ? 0 : iw, native ? 0 : ih, &surface));
    VkBool32 presentable = VK_FALSE;
    OK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface, &presentable));
    if (!presentable) { pin_log("shader engine: surface not presentable"); return 1; }
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = &device_ext};
    OK(vkCreateDevice(gpu, &dci, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    if (make_swapchain(native ? 0 : iw, native ? 0 : ih, 0)) return 1;

    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    VkCommandPool pool;
    OK(vkCreateCommandPool(device, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    OK(vkAllocateCommandBuffers(device, &cai, &cmd));
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquired, rendered;
    OK(vkCreateSemaphore(device, &semaphore_info, NULL, &acquired));
    OK(vkCreateSemaphore(device, &semaphore_info, NULL, &rendered));
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkFence fence;
    OK(vkCreateFence(device, &fence_info, NULL, &fence));

    struct se_platform plat = {.instance = instance, .gpu = gpu, .device = device, .queue_family = family,
        .get_proc = vkGetInstanceProcAddr, .load_asset = load_asset, .cache_load = cache_load, .cache_store = cache_store, .log = log_line};
    struct se_engine *eng = NULL;
    uint64_t t0 = pin_time_us();
    if (start_engine(&eng, &plat, pshd, len, iw, ih)) { se_destroy(eng); return 1; }
    pin_log("shader engine: %s ready in %u ms (pipelines compiled or loaded from the cache)", launch->game_id, (unsigned)((pin_time_us() - t0) / 1000));

    uint64_t last = pin_time_us(), report = last;
    uint32_t frames = 0;
    while (!pin_quit_requested()) {
        pin_input_update();
        OK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));    /* the previous frame, and its probe, are done */
        uint64_t now = pin_time_us();
        double dt = (double)(now - last) * 1e-6;
        last = now;

        float date[4] = {1970, 0, 1, 0};
        int64_t us = 0;
        pin_utc(&us);
        int64_t t = us / 1000000 + (int64_t)ss_tz_offset_min(args.tz, us / 1000000, NULL) * 60;
        struct ss_tm tm;
        ss_civil(t, &tm);
        date[0] = (float)tm.year; date[1] = (float)(tm.mon - 1); date[2] = (float)tm.mday;
        date[3] = (float)(tm.hour * 3600 + tm.min * 60 + tm.sec) + (float)(us % 1000000) * 1e-6f;
        se_begin_frame(eng, dt, date);

        uint32_t nw, nh;
        if (se_wants_resize(eng, &nw, &nh)) {       /* too slow: start again with fewer pixels */
            se_destroy(eng);
            eng = NULL;
            iw = nw; ih = nh;
            if (!native && make_swapchain(iw, ih, 1)) return 1;
            if (start_engine(&eng, &plat, pshd, len, iw, ih)) { se_destroy(eng); return 1; }
            last = pin_time_us();
            continue;
        }

        uint32_t index;
        OK(vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index));
        VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        OK(vkResetCommandBuffer(cmd, 0));
        OK(vkBeginCommandBuffer(cmd, &begin));
        if (se_record(eng, cmd, index)) return 1;
        OK(vkEndCommandBuffer(cmd));
        OK(vkResetFences(device, 1, &fence));
        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired,
            .pWaitDstStageMask = &wait_stage, .commandBufferCount = 1, .pCommandBuffers = &cmd,
            .signalSemaphoreCount = 1, .pSignalSemaphores = &rendered};
        OK(vkQueueSubmit(queue, 1, &submit, fence));
        VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &rendered,
            .swapchainCount = 1, .pSwapchains = &swapchain, .pImageIndices = &index};
        OK(vkQueuePresentKHR(queue, &present));
        se_end_frame(eng);

        frames++;
        if (now - report >= 10000000) {             /* a line every 10 s: what the hardware tests read */
            struct se_stats st;
            se_get_stats(eng, &st);
            pin_log("shader engine: %s %ux%u -> %ux%u, %.1f fps, %.1f ms, activity %.3f, restarts frozen %u nan %u timer %u",
                    launch->game_id, (unsigned)st.width, (unsigned)st.height, (unsigned)out_w, (unsigned)out_h,
                    (double)frames * 1e6 / (double)(now - report), (double)st.frame_ms, (double)st.activity,
                    (unsigned)st.reseeds[SE_RESEED_FROZEN], (unsigned)st.reseeds[SE_RESEED_NAN], (unsigned)st.reseeds[SE_RESEED_TIMER]);
            report = now;
            frames = 0;
        }
    }

    vkDeviceWaitIdle(device);
    se_destroy(eng);
    vkDestroyFence(device, fence, NULL);
    vkDestroySemaphore(device, rendered, NULL);
    vkDestroySemaphore(device, acquired, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    for (uint32_t i = 0; i < image_count; i++) vkDestroyImageView(device, views[i], NULL);
    vkDestroySwapchainKHR(device, swapchain, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroySurfaceKHR(instance, surface, NULL);
    vkDestroyInstance(instance, NULL);
    free(pshd);
    return 0;
}
