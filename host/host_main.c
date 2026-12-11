/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 *
 * Host reference runner: the same engine core (src/se_core.c) on a PC's Vulkan
 * driver, with no window. Runs a shader bundle with a fixed time step and writes
 * chosen frames as PNG. Used by test/run_tests.py and to make screenshots.
 *
 *   shader-host BUNDLE.pshd --assets DIR --out PREFIX [--frames 0,60,600] [--size WxH]
 *       [--internal WxH] [--dt SECONDS] [--hitch FRAME:SECONDS] [--cache FILE]
 *       [--validate] [--gpu N] [--run N] [--reference-32f]
 *
 * PREFIX-<frame>.png is written for every frame in --frames; one JSON line per
 * captured frame and a final one go to stdout.
 */
#include "../src/se_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char *);

#define HOST_FUNCS(X) \
    X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) X(DestroyDevice) X(DestroyInstance) X(GetDeviceQueue) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(BindBufferMemory) X(MapMemory) X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) \
    X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) X(QueueWaitIdle) \
    X(CmdCopyImageToBuffer) X(DeviceWaitIdle)
#define X(n) static PFN_vk##n vk##n;
HOST_FUNCS(X)
#undef X

static const char *assets_dir = ".", *cache_file;
static unsigned validation_messages;

static void *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *d = malloc(n > 0 ? (size_t)n : 1);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (d) *len = (size_t)n;
    return d;
}

static void *host_asset(void *ctx, const char *name, size_t *len)
{
    char p[512];
    (void)ctx;
    snprintf(p, sizeof p, "%s/%s.pstx", assets_dir, name);
    return read_file(p, len);
}
static void *host_cache_load(void *ctx, size_t *len) { (void)ctx; return cache_file ? read_file(cache_file, len) : NULL; }
static int host_cache_store(void *ctx, const void *d, size_t n)
{
    (void)ctx;
    FILE *f = cache_file ? fopen(cache_file, "wb") : NULL;
    if (!f) return -1;
    int ok = fwrite(d, 1, n, f) == n;
    fclose(f);
    return ok ? 0 : -1;
}
static void host_log(void *ctx, const char *l) { (void)ctx; fprintf(stderr, "%s\n", l); }

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user)
{
    (void)type; (void)user;
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        validation_messages++;
        if (validation_messages <= 20) fprintf(stderr, "VALIDATION: %s\n", d->pMessage);
    }
    return VK_FALSE;
}

/* ---- a PNG writer with stored (uncompressed) deflate blocks ---- */
static uint32_t crc_table[256];
static uint32_t crc32_run(uint32_t c, const uint8_t *p, size_t n)
{
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) { uint32_t k = i; for (int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1; crc_table[i] = k; }
    while (n--) c = crc_table[(c ^ *p++) & 255] ^ (c >> 8);
    return c;
}
static void chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n)
{
    uint8_t h[8] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n, (uint8_t)type[0], (uint8_t)type[1], (uint8_t)type[2], (uint8_t)type[3]};
    uint32_t c = crc32_run(crc32_run(0xFFFFFFFFu, h + 4, 4), d, n) ^ 0xFFFFFFFFu;
    uint8_t t[4] = {(uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
    fwrite(h, 1, 8, f);
    fwrite(d, 1, n, f);
    fwrite(t, 1, 4, f);
}
static int write_png(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h)
{
    size_t row = (size_t)w * 3 + 1, raw = row * h, blocks = (raw + 65534) / 65535, zn = 2 + raw + blocks * 5 + 4;
    uint8_t *z = malloc(zn), *r = malloc(raw);
    FILE *f = fopen(path, "wb");
    if (!z || !r || !f) { free(z); free(r); if (f) fclose(f); return -1; }
    for (uint32_t y = 0; y < h; y++) {
        r[y * row] = 0;
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *s = &bgra[((size_t)y * w + x) * 4];
            uint8_t *d = &r[y * row + 1 + x * 3];
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
        }
    }
    size_t o = 0, pos = 0;
    uint32_t a = 1, b = 0;
    z[o++] = 0x78; z[o++] = 0x01;
    while (pos < raw) {
        size_t n = raw - pos > 65535 ? 65535 : raw - pos;
        z[o++] = pos + n == raw;
        z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8); z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, r + pos, n);
        o += n; pos += n;
    }
    for (size_t i = 0; i < raw; i++) { a = (a + r[i]) % 65521; b = (b + a) % 65521; }
    z[o++] = (uint8_t)(b >> 8); z[o++] = (uint8_t)b; z[o++] = (uint8_t)(a >> 8); z[o++] = (uint8_t)a;
    uint8_t ih[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 2, 0, 0, 0};
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ih, 13);
    chunk(f, "IDAT", z, (uint32_t)o);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(z);
    free(r);
    return 0;
}

#define OK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { fprintf(stderr, "shader-host: %s failed: %d\n", #call, (int)r_); return 2; } } while (0)

static int mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags f)
{
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & f) == f) return (int)i;
    return 0;
}

int main(int argc, char **argv)
{
    const char *bundle = NULL, *out = "frame";
    uint32_t frames[64], n_frames = 0, ow = 0, oh = 0, iw = 0, ih = 0, run = 0;
    int validate = 0, gpu_pick = -1, ref32 = 0;
    double dt = 1.0 / 60, hitch_s = 0;
    long hitch_frame = -1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--assets")) { assets_dir = v; i++; }
        else if (!strcmp(a, "--out")) { out = v; i++; }
        else if (!strcmp(a, "--cache")) { cache_file = v; i++; }
        else if (!strcmp(a, "--size")) { sscanf(v, "%ux%u", &ow, &oh); i++; }
        else if (!strcmp(a, "--internal")) { sscanf(v, "%ux%u", &iw, &ih); i++; }
        else if (!strcmp(a, "--dt")) { dt = atof(v); i++; }
        else if (!strcmp(a, "--run")) { run = (uint32_t)atol(v); i++; }
        else if (!strcmp(a, "--gpu")) { gpu_pick = atoi(v); i++; }
        else if (!strcmp(a, "--hitch")) { sscanf(v, "%ld:%lf", &hitch_frame, &hitch_s); i++; }
        else if (!strcmp(a, "--validate")) validate = 1;
        else if (!strcmp(a, "--reference-32f")) ref32 = 1;
        else if (!strcmp(a, "--frames")) {
            for (const char *s = v; *s && n_frames < 64;) { frames[n_frames++] = (uint32_t)strtoul(s, (char **)&s, 10); if (*s == ',') s++; }
            i++;
        } else if (a[0] != '-') bundle = a;
        else { fprintf(stderr, "shader-host: unknown option %s\n", a); return 2; }
    }
    size_t blen = 0;
    void *bdata = bundle ? read_file(bundle, &blen) : NULL;
    if (!bdata) { fprintf(stderr, "usage: shader-host BUNDLE.pshd --assets DIR --out PREFIX [--frames 0,60,600] ...\n"); return 2; }
    uint32_t last = run;
    for (uint32_t i = 0; i < n_frames; i++) if (frames[i] + 1 > last) last = frames[i] + 1;

    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    const char *layer = "VK_LAYER_KHRONOS_validation", *iext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT dbg = {.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, .pfnUserCallback = debug_cb};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "shader-host", .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (validate) { ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &iext; ici.pNext = &dbg; }
    VkInstance instance;
    OK(create_instance(&ici, NULL, &instance));
#define X(n) vk##n = (PFN_vk##n)vkGetInstanceProcAddr(instance, "vk" #n);
    HOST_FUNCS(X)
#undef X
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
        if (mk) mk(instance, &dbg, NULL, &messenger);
    }
    VkPhysicalDevice gpus[8], gpu;
    uint32_t ng = 8, pick = 0;
    vkEnumeratePhysicalDevices(instance, &ng, gpus);
    if (!ng) { fprintf(stderr, "shader-host: no Vulkan device\n"); return 2; }
    VkPhysicalDeviceProperties props;
    for (uint32_t i = 0; i < ng; i++) {
        vkGetPhysicalDeviceProperties(gpus[i], &props);
        if (gpu_pick < 0 && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { pick = i; break; }
    }
    if (gpu_pick >= 0 && (uint32_t)gpu_pick < ng) pick = (uint32_t)gpu_pick;
    gpu = gpus[pick];
    vkGetPhysicalDeviceProperties(gpu, &props);
    VkQueueFamilyProperties fam[16];
    uint32_t nf = 16, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nf, fam);
    while (family < nf && !(fam[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    VkDevice dev;
    OK(vkCreateDevice(gpu, &dci, NULL, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, family, 0, &queue);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);

    struct se_platform plat = {.instance = instance, .gpu = gpu, .device = dev, .queue_family = family, .get_proc = vkGetInstanceProcAddr,
        .load_asset = host_asset, .cache_load = cache_file ? host_cache_load : NULL, .cache_store = cache_file ? host_cache_store : NULL, .log = host_log, .reference_32f = ref32};
    struct se_engine *eng = NULL;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory imem = VK_NULL_HANDLE, bmem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer rb = VK_NULL_HANDLE;
    void *rb_map = NULL;
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    VkCommandPool pool;
    OK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    OK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    unsigned resizes = 0;

restart:
    if (se_create(&eng, &plat, bdata, blen, iw, ih)) { se_destroy(eng); fprintf(stderr, "shader-host: the engine could not start\n"); return 3; }
    struct se_stats st;
    se_get_stats(eng, &st);
    uint32_t W = ow ? ow : st.width, H = oh ? oh : st.height;
    if (!image) {
        /* the same kind of image a swapchain hands out: BGRA8, colour attachment (+ transfer source to read it back here) */
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
            .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        OK(vkCreateImage(dev, &ii, NULL, &image));
        VkMemoryRequirements mr;
        vkGetImageMemoryRequirements(dev, image, &mr);
        VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)mem_type(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        OK(vkAllocateMemory(dev, &ai, NULL, &imem));
        OK(vkBindImageMemory(dev, image, imem, 0));
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        OK(vkCreateImageView(dev, &vi, NULL, &view));
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        OK(vkCreateBuffer(dev, &bi, NULL, &rb));
        vkGetBufferMemoryRequirements(dev, rb, &mr);
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = (uint32_t)mem_type(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        OK(vkAllocateMemory(dev, &ai, NULL, &bmem));
        OK(vkBindBufferMemory(dev, rb, bmem, 0));
        OK(vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, &rb_map));
    }
    struct se_output o = {.count = 1, .width = W, .height = H, .format = VK_FORMAT_B8G8R8A8_UNORM,
        .final_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .image = {image}, .view = {view}};
    if (se_set_output(eng, &o)) { fprintf(stderr, "shader-host: the engine could not set up its output\n"); return 3; }

    static uint32_t f;        /* counts every frame, across restarts */
    for (; f < last; f++) {
        float date[4] = {2026, 11, 9, 43200.0f + (float)f * (float)dt};
        double step = (long)f == hitch_frame ? hitch_s : dt;
        se_begin_frame(eng, step, date);
        uint32_t nw, nh;
        if (se_wants_resize(eng, &nw, &nh)) {      /* the slow-frame guard: start again, smaller */
            se_destroy(eng);
            eng = NULL;
            iw = nw; ih = nh;
            resizes++;
            if (!ow) { fprintf(stderr, "shader-host: --size is needed to follow a resolution drop\n"); return 3; }
            goto restart;
        }
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        OK(vkResetCommandBuffer(cmd, 0));
        OK(vkBeginCommandBuffer(cmd, &bi));
        se_get_stats(eng, &st);
        if (se_record(eng, cmd, 0)) return 3;
        int cap = 0;
        for (uint32_t i = 0; i < n_frames; i++) cap |= frames[i] == f;
        if (cap) {
            VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &c);
        }
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        OK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        se_end_frame(eng);
        if (cap) {
            char p[600];
            struct se_stats s2;
            se_get_stats(eng, &s2);
            snprintf(p, sizeof p, "%s-%u.png", out, (unsigned)f);
            if (write_png(p, rb_map, W, H)) { fprintf(stderr, "shader-host: cannot write %s\n", p); return 3; }
            for (char *q = p; *q; q++) if (*q == '\\') *q = '/';       /* the line below is JSON */
            printf("{\"frame\": %u, \"iFrame\": %u, \"iTime\": %.6f, \"png\": \"%s\"}\n", (unsigned)f, (unsigned)s2.frame - 1, (double)s2.time, p);
        }
    }
    se_get_stats(eng, &st);
    printf("{\"done\": true, \"gpu\": \"%s\", \"frames\": %u, \"iFrame\": %u, \"iTime\": %.6f, \"internal\": [%u, %u], \"output\": [%u, %u], "
           "\"activity\": %.5f, \"probes\": %u, \"reseed_frozen\": %u, \"reseed_nan\": %u, \"reseed_timer\": %u, \"resizes\": %u, "
           "\"validation_messages\": %u}\n", props.deviceName, (unsigned)f, (unsigned)st.frame, (double)st.time, (unsigned)st.width, (unsigned)st.height,
           (unsigned)W, (unsigned)H, (double)st.activity, (unsigned)st.probes, (unsigned)st.reseeds[SE_RESEED_FROZEN],
           (unsigned)st.reseeds[SE_RESEED_NAN], (unsigned)st.reseeds[SE_RESEED_TIMER], resizes, validation_messages);
    se_destroy(eng);
    vkDeviceWaitIdle(dev);
    vkDestroyBuffer(dev, rb, NULL);
    vkFreeMemory(dev, bmem, NULL);
    vkDestroyImageView(dev, view, NULL);
    vkDestroyImage(dev, image, NULL);
    vkFreeMemory(dev, imem, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
    if (messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT rm = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
        if (rm) rm(instance, messenger, NULL);
    }
    vkDestroyInstance(instance, NULL);
    free(bdata);
    return validation_messages ? 4 : 0;
}
