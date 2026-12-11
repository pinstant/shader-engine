/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 *
 * Shader engine core. See se_core.h and ENGINE-DESIGN.md.
 *
 * Conventions:
 *  - Row 0 of every render target is Shadertoy's y = 0 (the bottom). Buffers,
 *    cubemap faces and volume slices are therefore consistent among themselves
 *    with no flips anywhere. Only the image pass is flipped (by its wrapper),
 *    because it draws to the screen, whose row 0 is the top.
 *  - Every target has two images. In frame f a pass writes image f & 1 and reads
 *    image f & 1 of passes that ran earlier in this frame, and the other image
 *    (the previous frame) of itself and of passes that run later: Shadertoy's
 *    read rule.
 *  - At rest every target image is SHADER_READ_ONLY_OPTIMAL.
 */
#include "se_core.h"
#include "se_builtin_spv.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_FUNCS(X) \
    X(GetPhysicalDeviceMemoryProperties) X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) X(QueueWaitIdle) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreatePipelineCache) X(DestroyPipelineCache) \
    X(GetPipelineCacheData) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateSampler) X(DestroySampler) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline) X(CmdBindDescriptorSets) \
    X(CmdPushConstants) X(CmdDraw) X(CmdPipelineBarrier) X(CmdBlitImage) X(CmdClearColorImage) \
    X(CmdCopyImageToBuffer) X(CmdCopyBufferToImage)

#define PROBE_W 32
#define PROBE_H 18
#define PROBE_INTERVAL 30          /* frames between probes: even, so period-2 flicker reads as still */
#define PROBE_SETTLE 90            /* frames after a (re)start before the watchdog judges anything */
#define MAX_ASSETS 12

struct se_image {
    VkImage image;
    VkDeviceMemory mem;
    VkImageView view;              /* for sampling: 2D, cube or 3D, every mip level */
    VkImageView *att;              /* level 0 of each face / slice, as a 2D view */
    VkFramebuffer *fb;
    uint32_t w, h, d, mips, layers /* draws per frame: 1, 6 or depth */;
    int dim;
    VkFormat format;
};

struct se_pass {
    const struct pshd_pass *desc;
    struct se_image img[2];        /* not for the image pass */
    uint32_t w, h, d;
    VkRenderPass rp;
    VkPipeline pipeline;
    VkDescriptorSet set[2];
    VkBuffer ubo;
    VkDeviceMemory ubo_mem;
    struct se_uniforms *ubo_map;
};

struct se_asset { int id, vflip; struct se_image img; };

struct se_engine {
    struct se_platform p;
#define X(n) PFN_vk##n n;
    VK_FUNCS(X)
#undef X
    VkPhysicalDeviceMemoryProperties memprops;
    VkQueue queue;
    VkCommandPool pool;
    void *pshd;
    const struct pshd_header *h;
    const struct pshd_pass *pd;
    uint32_t n, W, H;
    struct se_pass pass[PSHD_MAX_PASSES];
    struct se_asset asset[MAX_ASSETS];
    uint32_t n_assets;
    VkSampler sampler[3][2];
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkDescriptorPool dpool;
    VkPipelineCache cache;
    VkShaderModule vert;
    /* output */
    struct se_output out;
    VkRenderPass rp_out, rp_inter;
    VkFramebuffer out_fb[SE_MAX_OUTPUTS];
    int direct;
    struct se_image inter;
    VkPipeline present;
    VkDescriptorSet present_set;
    /* clock */
    uint32_t frame;
    uint64_t frames_total;
    double time, since_reset;
    float dt, fps, date[4];
    int reset_pending;
    uint32_t reseed_count, run_seed;
    /* watchdog */
    struct se_image probe, scratch;   /* scratch: a mip chain to squeeze a buffer through, so no texel is skipped */
    VkBuffer probe_buf;
    VkDeviceMemory probe_mem;
    uint16_t *probe_map;
    uint32_t probe_cells, probe_src[PSHD_MAX_PASSES + 1];
    int probe_pending, probe_have_prev;
    float probe_prev[PROBE_W * PROBE_H];
    double probe_time, static_time;
    float activity;
    uint32_t probes, reseeds[4];
    double frame_ms, slow_time;
    int want_w, want_h, slow_logged;
};

static void se_log(struct se_engine *e, const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (e->p.log) e->p.log(e->p.ctx, b);
}

#define TRY(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { se_log(e, "shader engine: %s failed: %d", #call, (int)r_); return -1; } } while (0)

static int mem_type(struct se_engine *e, uint32_t bits, VkMemoryPropertyFlags flags)
{
    for (uint32_t i = 0; i < e->memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (e->memprops.memoryTypes[i].propertyFlags & flags) == flags) return (int)i;
    return -1;
}

static uint32_t mip_count(uint32_t w, uint32_t h, uint32_t d)
{
    uint32_t m = w > h ? w : h, n = 1;
    if (d > m) m = d;
    while (m > 1) { m >>= 1; n++; }
    return n;
}

static uint32_t lv(uint32_t v, uint32_t l) { v >>= l; return v ? v : 1; }

/* ------------------------------------------------------------------ images */

static void img_destroy(struct se_engine *e, struct se_image *im)
{
    for (uint32_t i = 0; i < im->layers && im->fb; i++) if (im->fb[i]) e->DestroyFramebuffer(e->p.device, im->fb[i], NULL);
    for (uint32_t i = 0; i < im->layers && im->att; i++) if (im->att[i]) e->DestroyImageView(e->p.device, im->att[i], NULL);
    free(im->fb);
    free(im->att);
    if (im->view) e->DestroyImageView(e->p.device, im->view, NULL);
    if (im->image) e->DestroyImage(e->p.device, im->image, NULL);
    if (im->mem) e->FreeMemory(e->p.device, im->mem, NULL);
    memset(im, 0, sizeof *im);
}

/* attach: also make one 2D view per face / slice to render into. */
static int img_create(struct se_engine *e, struct se_image *im, int dim, VkFormat format,
                      uint32_t w, uint32_t h, uint32_t d, uint32_t mips, VkImageUsageFlags usage, int attach)
{
    memset(im, 0, sizeof *im);
    im->w = w; im->h = h; im->d = dim == PSHD_DIM_3D ? d : 1; im->mips = mips; im->dim = dim; im->format = format;
    im->layers = dim == PSHD_DIM_CUBE ? 6 : dim == PSHD_DIM_3D ? d : 1;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = dim == PSHD_DIM_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT :
                 (dim == PSHD_DIM_3D && attach) ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0,
        .imageType = dim == PSHD_DIM_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = format,
        .extent = {w, h, im->d}, .mipLevels = mips, .arrayLayers = dim == PSHD_DIM_CUBE ? 6 : 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    TRY(e->CreateImage(e->p.device, &ci, NULL, &im->image));
    VkMemoryRequirements mr;
    e->GetImageMemoryRequirements(e->p.device, im->image, &mr);
    int mt = mem_type(e, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt < 0) mt = mem_type(e, mr.memoryTypeBits, 0);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)mt};
    TRY(e->AllocateMemory(e->p.device, &ai, NULL, &im->mem));
    TRY(e->BindImageMemory(e->p.device, im->image, im->mem, 0));
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->image,
        .viewType = dim == PSHD_DIM_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE : dim == PSHD_DIM_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D,
        .format = format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, dim == PSHD_DIM_CUBE ? 6 : 1}};
    TRY(e->CreateImageView(e->p.device, &vi, NULL, &im->view));
    if (attach) {
        im->att = calloc(im->layers, sizeof *im->att);
        im->fb = calloc(im->layers, sizeof *im->fb);
        if (!im->att || !im->fb) return -1;
        for (uint32_t i = 0; i < im->layers; i++) {
            VkImageViewCreateInfo ai2 = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, i, 1}};
            TRY(e->CreateImageView(e->p.device, &ai2, NULL, &im->att[i]));
        }
    }
    return 0;
}

static VkAccessFlags layout_access(VkImageLayout l)
{
    switch (l) {
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    default: return 0;
    }
}

static void barrier(struct se_engine *e, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                    uint32_t mip, uint32_t mips, uint32_t layers)
{
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = layout_access(from),
        .dstAccessMask = layout_access(to), .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, mips, 0, VK_REMAINING_ARRAY_LAYERS}};
    (void)layers;
    e->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static uint32_t img_array_layers(const struct se_image *im) { return im->dim == PSHD_DIM_CUBE ? 6 : 1; }

/* Level 0 holds the new picture; build the rest of the chain by halving. */
static void gen_mips(struct se_engine *e, VkCommandBuffer cmd, struct se_image *im)
{
    uint32_t al = img_array_layers(im);
    if (im->mips < 2) return;
    barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, al);
    for (uint32_t l = 1; l < im->mips; l++) {
        barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, l, 1, al);
        VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, al},
            .srcOffsets = {{0, 0, 0}, {(int32_t)lv(im->w, l - 1), (int32_t)lv(im->h, l - 1), (int32_t)lv(im->d, l - 1)}},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, al},
            .dstOffsets = {{0, 0, 0}, {(int32_t)lv(im->w, l), (int32_t)lv(im->h, l), (int32_t)lv(im->d, l)}}};
        e->CmdBlitImage(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        1, &b, VK_FILTER_LINEAR);
        barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l, 1, al);
    }
    barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, im->mips, al);
}

static void clear_image(struct se_engine *e, VkCommandBuffer cmd, struct se_image *im, VkImageLayout from)
{
    uint32_t al = img_array_layers(im);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->mips, 0, al};
    barrier(e, cmd, im->image, from, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, im->mips, al);
    e->CmdClearColorImage(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &r);
    barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, im->mips, al);
}

/* A command buffer for set-up work, run to completion. */
static int once_begin(struct se_engine *e, VkCommandBuffer *cmd)
{
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = e->pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    TRY(e->AllocateCommandBuffers(e->p.device, &ai, cmd));
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    TRY(e->BeginCommandBuffer(*cmd, &bi));
    return 0;
}

static int once_end(struct se_engine *e, VkCommandBuffer cmd)
{
    TRY(e->EndCommandBuffer(cmd));
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    TRY(e->QueueSubmit(e->queue, 1, &si, VK_NULL_HANDLE));
    TRY(e->QueueWaitIdle(e->queue));
    return 0;
}

static int buf_create(struct se_engine *e, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf, VkDeviceMemory *mem, void **map)
{
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    TRY(e->CreateBuffer(e->p.device, &bi, NULL, buf));
    VkMemoryRequirements mr;
    e->GetBufferMemoryRequirements(e->p.device, *buf, &mr);
    int mt = mem_type(e, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt < 0) { se_log(e, "shader engine: no host-visible memory"); return -1; }
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)mt};
    TRY(e->AllocateMemory(e->p.device, &ai, NULL, mem));
    TRY(e->BindBufferMemory(e->p.device, *buf, *mem, 0));
    TRY(e->MapMemory(e->p.device, *mem, 0, VK_WHOLE_SIZE, 0, map));
    return 0;
}

/* ------------------------------------------------------------------ assets */

static const char *const asset_names[PSHD_ASSET_COUNT] = PSHD_ASSET_NAMES;

/* An engine-owned texture, loaded on first use. vflip 0 = the consumer wants row 0 at the top. */
static struct se_image *asset_get(struct se_engine *e, int id, int vflip)
{
    for (uint32_t i = 0; i < e->n_assets; i++)
        if (e->asset[i].id == id && e->asset[i].vflip == vflip) return &e->asset[i].img;
    if (e->n_assets == MAX_ASSETS || id < 0 || id >= PSHD_ASSET_COUNT) return NULL;
    struct se_asset *a = &e->asset[e->n_assets];
    struct pstx_header hd = {PSTX_MAGIC, 1, PSHD_DIM_2D, 1, 1, 1, 1, 0};
    uint8_t *file = NULL;
    const uint8_t *px;
    size_t len = 0, need = 0;
    if (id == PSHD_ASSET_BLACK || id == PSHD_ASSET_KEYBOARD) {      /* made here: nothing to load */
        if (id == PSHD_ASSET_KEYBOARD) { hd.width = 256; hd.height = 3; }
        need = (size_t)hd.width * hd.height * 4;
        file = calloc(1, need);
        px = file;
    } else {
        file = e->p.load_asset ? e->p.load_asset(e->p.ctx, asset_names[id], &len) : NULL;
        if (!file || len < sizeof hd) { se_log(e, "shader engine: asset %s is missing", asset_names[id]); free(file); return NULL; }
        memcpy(&hd, file, sizeof hd);
        px = file + sizeof hd;
        uint32_t faces = hd.dim == PSHD_DIM_CUBE ? 6 : 1;
        for (uint32_t l = 0; l < hd.mips; l++)
            need += (size_t)lv(hd.width, l) * lv(hd.height, l) * (hd.dim == PSHD_DIM_3D ? lv(hd.depth, l) : 1) * faces * 4;
        if (hd.magic != PSTX_MAGIC || hd.dim > PSHD_DIM_3D || !hd.mips || hd.mips > 12 || !hd.width || hd.width > 2048 ||
            !hd.height || hd.height > 2048 || hd.depth > 256 || len - sizeof hd < need) {
            se_log(e, "shader engine: asset %s is damaged", asset_names[id]);
            free(file);
            return NULL;
        }
    }
    if (!file) return NULL;
    VkBuffer sb = VK_NULL_HANDLE;
    VkDeviceMemory sm = VK_NULL_HANDLE;
    void *map = NULL;
    VkCommandBuffer cmd;
    struct se_image *im = &a->img;
    int ok = buf_create(e, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &sb, &sm, &map) == 0 &&
             img_create(e, im, (int)hd.dim, VK_FORMAT_R8G8B8A8_UNORM, hd.width, hd.height, hd.depth ? hd.depth : 1, hd.mips,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0) == 0 &&
             once_begin(e, &cmd) == 0;
    if (ok) {
        uint32_t faces = hd.dim == PSHD_DIM_CUBE ? 6 : 1;
        size_t off = 0;
        barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, hd.mips, faces);
        for (uint32_t l = 0; l < hd.mips; l++) {
            uint32_t w = lv(hd.width, l), h = lv(hd.height, l), d = hd.dim == PSHD_DIM_3D ? lv(hd.depth, l) : 1;
            size_t n = (size_t)w * h * d * faces * 4;
            if (!vflip && hd.dim == PSHD_DIM_2D)
                for (uint32_t y = 0; y < h; y++) memcpy((uint8_t *)map + off + (size_t)y * w * 4, px + off + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
            else
                memcpy((uint8_t *)map + off, px + off, n);
            VkBufferImageCopy c = {.bufferOffset = off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, faces}, .imageExtent = {w, h, d}};
            e->CmdCopyBufferToImage(cmd, sb, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            off += n;
        }
        barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, hd.mips, faces);
        ok = once_end(e, cmd) == 0;
    }
    if (sb) e->DestroyBuffer(e->p.device, sb, NULL);
    if (sm) e->FreeMemory(e->p.device, sm, NULL);
    free(file);
    if (!ok) return NULL;
    a->id = id; a->vflip = vflip;
    e->n_assets++;
    return im;
}

/* ------------------------------------------------------------------ creation */

static int valid_package(struct se_engine *e, const void *data, size_t len)
{
    const struct pshd_header *h = data;
    if (len < sizeof *h || h->magic != PSHD_MAGIC) { se_log(e, "shader engine: not a shader bundle"); return 0; }
    if (h->version != PSHD_VERSION) { se_log(e, "shader engine: bundle version %u, this engine reads %u", (unsigned)h->version, PSHD_VERSION); return 0; }
    if (h->total_size > len || !h->n_passes || h->n_passes > PSHD_MAX_PASSES ||
        sizeof *h + (size_t)h->n_passes * sizeof(struct pshd_pass) > h->total_size || h->width < 16 || h->height < 16 ||
        h->width > 4096 || h->height > 4096) { se_log(e, "shader engine: damaged bundle header"); return 0; }
    const struct pshd_pass *pd = (const void *)(h + 1);
    for (uint32_t i = 0; i < h->n_passes; i++) {
        const struct pshd_pass *p = &pd[i];
        int last = i == h->n_passes - 1;
        if ((p->type == PSHD_PASS_IMAGE) != last || p->type > PSHD_PASS_VOLUME || p->format > PSHD_FMT_RGBA32F ||
            (p->spv_offset & 3) || (p->spv_size & 3) || p->spv_size < 20 ||
            (uint64_t)p->spv_offset + p->spv_size > h->total_size) { se_log(e, "shader engine: damaged pass %u", (unsigned)i); return 0; }
        if (p->type == PSHD_PASS_CUBEMAP && (p->size[0] < 16 || p->size[0] > 2048)) return 0;
        if (p->type == PSHD_PASS_VOLUME && (!p->size[0] || !p->size[1] || !p->size[2] || p->size[0] > 256 || p->size[1] > 256 || p->size[2] > 256)) return 0;
        for (int c = 0; c < 4; c++) {
            const struct pshd_input *in = &p->in[c];
            if (in->kind > PSHD_IN_ASSET || in->filter > PSHD_FILTER_MIPMAP || in->wrap > PSHD_WRAP_REPEAT || in->dim > PSHD_DIM_3D) return 0;
            if (in->kind == PSHD_IN_PASS && (in->src >= h->n_passes - 1)) return 0;
            if (in->kind == PSHD_IN_ASSET && in->asset >= PSHD_ASSET_COUNT) return 0;
        }
    }
    return 1;
}

static int pass_dim(const struct pshd_pass *p)
{
    return p->type == PSHD_PASS_CUBEMAP ? PSHD_DIM_CUBE : p->type == PSHD_PASS_VOLUME ? PSHD_DIM_3D : PSHD_DIM_2D;
}

static struct se_image *input_image(struct se_engine *e, uint32_t k, int c, uint32_t parity)
{
    const struct pshd_input *in = &e->pd[k].in[c];
    if (in->kind == PSHD_IN_PASS)     /* an earlier pass: this frame's image; itself or a later one: last frame's */
        return &e->pass[in->src].img[in->src < k ? parity : 1 - parity];
    if (in->kind == PSHD_IN_ASSET) {
        struct se_image *im = asset_get(e, in->asset, in->vflip);
        if (im && im->dim == in->dim) return im;
    }
    return asset_get(e, PSHD_ASSET_BLACK, 1);
}

static int write_set(struct se_engine *e, VkDescriptorSet set, VkBuffer ubo, struct se_image *img[4], VkSampler smp[4])
{
    VkDescriptorBufferInfo bi = {ubo, 0, sizeof(struct se_uniforms)};
    VkDescriptorImageInfo ii[4];
    VkWriteDescriptorSet w[5] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi}};
    for (int c = 0; c < 4; c++) {
        if (!img[c]) return -1;
        ii[c] = (VkDescriptorImageInfo){smp[c], img[c]->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w[1 + c] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1 + (uint32_t)c,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[c]};
    }
    e->UpdateDescriptorSets(e->p.device, 5, w, 0, NULL);
    return 0;
}

static int make_render_pass(struct se_engine *e, VkFormat format, int load, VkImageLayout final, VkRenderPass *rp)
{
    VkAttachmentDescription a = {.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = load ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = final};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    /* The target may have been sampled, blitted or copied just before, and is sampled right after. */
    VkSubpassDependency dep[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0}};
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &a,
        .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 2, .pDependencies = dep};
    TRY(e->CreateRenderPass(e->p.device, &ci, NULL, rp));
    return 0;
}

static int make_fb(struct se_engine *e, VkRenderPass rp, VkImageView view, uint32_t w, uint32_t h, VkFramebuffer *fb)
{
    VkFramebufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1,
        .pAttachments = &view, .width = w, .height = h, .layers = 1};
    TRY(e->CreateFramebuffer(e->p.device, &ci, NULL, fb));
    return 0;
}

static int make_pipeline(struct se_engine *e, VkRenderPass rp, const uint32_t *spv, size_t bytes, uint32_t w, uint32_t h, VkPipeline *out)
{
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = spv};
    VkShaderModule frag;
    TRY(e->CreateShaderModule(e->p.device, &mi, NULL, &frag));
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = e->vert, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = e->layout, .renderPass = rp};
    VkResult r = e->CreateGraphicsPipelines(e->p.device, e->cache, 1, &pi, NULL, out);
    e->DestroyShaderModule(e->p.device, frag, NULL);
    if (r != VK_SUCCESS) { se_log(e, "shader engine: pipeline creation failed: %d", (int)r); return -1; }
    return 0;
}

static VkFormat target_format(const struct se_engine *e, const struct pshd_pass *p) { return e->p.reference_32f || p->format == PSHD_FMT_RGBA32F ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT; }

int se_create(struct se_engine **out, const struct se_platform *p, const void *pshd, size_t len, uint32_t width, uint32_t height)
{
    struct se_engine *e = calloc(1, sizeof *e);
    *out = NULL;
    if (!e) return -1;
    e->p = *p;
#define X(n) e->n = (PFN_vk##n)p->get_proc(p->instance, "vk" #n); if (!e->n) { se_log(e, "shader engine: vk" #n " is missing"); free(e); return -1; }
    VK_FUNCS(X)
#undef X
    if (!valid_package(e, pshd, len)) { free(e); return -1; }
    *out = e;                       /* from here se_destroy cleans up */
    e->pshd = malloc(len);
    if (!e->pshd) return -1;
    memcpy(e->pshd, pshd, len);
    e->h = e->pshd;
    e->pd = (const void *)(e->h + 1);
    e->n = e->h->n_passes;
    e->W = width ? width : e->h->width;
    e->H = height ? height : e->h->height;
    e->fps = 60;
    e->GetPhysicalDeviceMemoryProperties(p->gpu, &e->memprops);
    e->GetDeviceQueue(p->device, p->queue_family, 0, &e->queue);
    VkCommandPoolCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = p->queue_family};
    TRY(e->CreateCommandPool(p->device, &cp, NULL, &e->pool));

    for (int f = 0; f < 3; f++)
        for (int w = 0; w < 2; w++) {
            VkSamplerAddressMode am = w ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter = f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, .minFilter = f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                .mipmapMode = f == PSHD_FILTER_MIPMAP ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU = am, .addressModeV = am, .addressModeW = am, .maxAnisotropy = 1,
                /* nearest and linear never leave level 0, as on Shadertoy, where such a texture has no mips */
                .minLod = 0, .maxLod = f == PSHD_FILTER_MIPMAP ? VK_LOD_CLAMP_NONE : 0.25f};
            TRY(e->CreateSampler(p->device, &si, NULL, &e->sampler[f][w]));
        }

    VkDescriptorSetLayoutBinding b[5] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    for (uint32_t c = 0; c < 4; c++) b[1 + c] = (VkDescriptorSetLayoutBinding){1 + c, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = b};
    TRY(e->CreateDescriptorSetLayout(p->device, &li, NULL, &e->set_layout));
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &e->set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    TRY(e->CreatePipelineLayout(p->device, &pl, NULL, &e->layout));
    uint32_t sets = e->n * 2 + 1;
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * 4}};
    VkDescriptorPoolCreateInfo dp = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = sets, .poolSizeCount = 2, .pPoolSizes = ps};
    TRY(e->CreateDescriptorPool(p->device, &dp, NULL, &e->dpool));
    VkShaderModuleCreateInfo vm = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof se_fullscreen_vert_spv, .pCode = se_fullscreen_vert_spv};
    TRY(e->CreateShaderModule(p->device, &vm, NULL, &e->vert));

    /* the shader's own pipeline cache: a first run compiles, later runs load */
    size_t clen = 0;
    void *cdata = p->cache_load ? p->cache_load(p->ctx, &clen) : NULL;
    VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = cdata ? clen : 0, .pInitialData = cdata};
    VkResult cr = e->CreatePipelineCache(p->device, &ci, NULL, &e->cache);
    if (cr != VK_SUCCESS && cdata) {             /* a stale or damaged cache is not an error */
        ci.initialDataSize = 0; ci.pInitialData = NULL;
        cr = e->CreatePipelineCache(p->device, &ci, NULL, &e->cache);
    }
    free(cdata);
    if (cr != VK_SUCCESS) e->cache = VK_NULL_HANDLE;

    /* targets, cleared to zero: frame 0 reads zeros, as on Shadertoy */
    VkCommandBuffer cmd;
    if (once_begin(e, &cmd)) return -1;
    e->probe_cells = 1;
    for (uint32_t k = 0; k < e->n; k++) {
        struct se_pass *ps2 = &e->pass[k];
        const struct pshd_pass *d = &e->pd[k];
        ps2->desc = d;
        ps2->w = e->W; ps2->h = e->H; ps2->d = 1;
        if (d->type == PSHD_PASS_CUBEMAP) ps2->w = ps2->h = d->size[0];
        if (d->type == PSHD_PASS_VOLUME) { ps2->w = d->size[0]; ps2->h = d->size[1]; ps2->d = d->size[2]; }
        void *map;
        if (buf_create(e, sizeof(struct se_uniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ps2->ubo, &ps2->ubo_mem, &map)) return -1;
        ps2->ubo_map = map;
        if (d->type == PSHD_PASS_IMAGE) continue;
        uint32_t mips = (d->flags & PSHD_PASS_MIPS) ? mip_count(ps2->w, ps2->h, ps2->d) : 1;
        for (int i = 0; i < 2; i++) {
            if (img_create(e, &ps2->img[i], pass_dim(d), target_format(e, d), ps2->w, ps2->h, ps2->d, mips,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1)) return -1;
            clear_image(e, cmd, &ps2->img[i], VK_IMAGE_LAYOUT_UNDEFINED);
        }
        e->probe_src[e->probe_cells++] = k;
    }
    uint32_t sw = 1, shh = 1;
    for (uint32_t k = 0; k + 1 < e->n; k++) {
        if (e->pass[k].w / 2 > sw) sw = e->pass[k].w / 2;
        if (e->pass[k].h / 2 > shh) shh = e->pass[k].h / 2;
    }
    if (e->probe_cells > 1 && img_create(e, &e->scratch, PSHD_DIM_2D, VK_FORMAT_R16G16B16A16_SFLOAT, sw, shh, 1, mip_count(sw, shh, 1),
                                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0)) return -1;
    if (img_create(e, &e->probe, PSHD_DIM_2D, VK_FORMAT_R16G16B16A16_SFLOAT, PROBE_W, PROBE_H * e->probe_cells, 1, 1,
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0)) return -1;
    barrier(e, cmd, e->probe.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 1, 1);
    if (once_end(e, cmd)) return -1;
    void *pm;
    if (buf_create(e, (VkDeviceSize)PROBE_W * PROBE_H * e->probe_cells * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &e->probe_buf, &e->probe_mem, &pm)) return -1;
    e->probe_map = pm;

    /* descriptor sets: one per pass and frame parity */
    for (uint32_t k = 0; k < e->n; k++) {
        VkDescriptorSetLayout l2[2] = {e->set_layout, e->set_layout};
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = e->dpool, .descriptorSetCount = 2, .pSetLayouts = l2};
        TRY(e->AllocateDescriptorSets(p->device, &ai, e->pass[k].set));
        for (uint32_t par = 0; par < 2; par++) {
            struct se_image *img[4];
            VkSampler smp[4];
            for (int c = 0; c < 4; c++) {
                const struct pshd_input *in = &e->pd[k].in[c];
                if (in->kind == PSHD_IN_ASSET && !asset_get(e, in->asset, in->vflip)) return -1;   /* logged */
                img[c] = input_image(e, k, c, par);
                smp[c] = e->sampler[in->kind ? in->filter : 0][in->kind ? in->wrap : 0];
                if (img[c] && img[c]->format == VK_FORMAT_R32G32B32A32_SFLOAT && !e->p.reference_32f) smp[c] = e->sampler[0][in->wrap];   /* V3D cannot filter 32F */
            }
            if (write_set(e, e->pass[k].set[par], e->pass[k].ubo, img, smp)) { se_log(e, "shader engine: an input texture is missing"); return -1; }
        }
    }
    se_log(e, "shader engine: \"%s\" (%s), %u passes, internal %ux%u", e->h->title, e->h->id, (unsigned)e->n, (unsigned)e->W, (unsigned)e->H);
    return 0;
}

int se_set_output(struct se_engine *e, const struct se_output *o)
{
    VkDevice dev = e->p.device;
    if (e->rp_out || !o->count || o->count > SE_MAX_OUTPUTS) return -1;
    e->out = *o;
    e->direct = o->width == e->W && o->height == e->H;
    if (make_render_pass(e, o->format, 0, o->final_layout, &e->rp_out)) return -1;
    for (uint32_t i = 0; i < o->count; i++)
        if (make_fb(e, e->rp_out, o->view[i], o->width, o->height, &e->out_fb[i])) return -1;
    /* The intermediate picture: every frame when the output is larger than the internal
     * resolution, and on watchdog probe frames otherwise (a swapchain image cannot be read). */
    {
        if (make_render_pass(e, o->format, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &e->rp_inter)) return -1;
        if (img_create(e, &e->inter, PSHD_DIM_2D, o->format, e->W, e->H, 1, 1,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1)) return -1;
        if (make_fb(e, e->rp_inter, e->inter.att[0], e->W, e->H, &e->inter.fb[0])) return -1;
        if (make_pipeline(e, e->rp_out, se_present_frag_spv, sizeof se_present_frag_spv, o->width, o->height, &e->present)) return -1;
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = e->dpool, .descriptorSetCount = 1, .pSetLayouts = &e->set_layout};
        TRY(e->AllocateDescriptorSets(dev, &ai, &e->present_set));
        struct se_image *black = asset_get(e, PSHD_ASSET_BLACK, 1);
        struct se_image *img[4] = {&e->inter, black, black, black};
        VkSampler up = e->sampler[e->direct || e->h->upscale == PSHD_UPSCALE_NEAREST ? 0 : 1][0];
        VkSampler smp[4] = {up, e->sampler[0][0], e->sampler[0][0], e->sampler[0][0]};
        if (write_set(e, e->present_set, e->pass[e->n - 1].ubo, img, smp)) return -1;
    }
    for (uint32_t k = 0; k < e->n; k++) {
        struct se_pass *ps = &e->pass[k];
        const struct pshd_pass *d = ps->desc;
        const uint32_t *spv = (const uint32_t *)((const uint8_t *)e->pshd + d->spv_offset);
        if (d->type == PSHD_PASS_IMAGE) {
            if (make_pipeline(e, e->rp_out, spv, d->spv_size, e->W, e->H, &ps->pipeline)) return -1;
            continue;
        }
        if (make_render_pass(e, target_format(e, d), d->flags & PSHD_PASS_LOAD, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &ps->rp)) return -1;
        for (int i = 0; i < 2; i++)
            for (uint32_t l = 0; l < ps->img[i].layers; l++)
                if (make_fb(e, ps->rp, ps->img[i].att[l], ps->w, ps->h, &ps->img[i].fb[l])) return -1;
        if (make_pipeline(e, ps->rp, spv, d->spv_size, ps->w, ps->h, &ps->pipeline)) return -1;
    }
    /* keep what the driver compiled, in the shader's own folder */
    if (e->cache && e->p.cache_store) {
        size_t n = 0;
        if (e->GetPipelineCacheData(dev, e->cache, &n, NULL) == VK_SUCCESS && n > 32 && n < (64u << 20)) {
            void *d = malloc(n);
            size_t had = 0;
            void *old = e->p.cache_load ? e->p.cache_load(e->p.ctx, &had) : NULL;
            /* Unchanged = the same driver header (32 bytes: sizes, vendor, device, cache UUID) and the
             * same length. The entries are not compared: the driver writes them in hash-table order,
             * which differs from run to run, so the same cache rarely comes back byte for byte. */
            if (d && e->GetPipelineCacheData(dev, e->cache, &n, d) == VK_SUCCESS && !(old && had == n && !memcmp(old, d, 32))) {
                int r = e->p.cache_store(e->p.ctx, d, n);
                se_log(e, "shader engine: pipeline cache %s (%u bytes)", r ? "not saved" : "saved", (unsigned)n);
            }
            free(old);
            free(d);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ frame */

static float half_float(uint16_t h, int *bad)
{
    uint32_t s = (uint32_t)(h >> 15) << 31, ex = (h >> 10) & 31, m = h & 1023, bits;
    if (ex == 31) { *bad = 1; return 0; }                      /* Inf or NaN */
    if (ex == 0) {
        if (!m) bits = s;
        else { ex = 1; while (!(m & 1024)) { m <<= 1; ex--; } bits = s | ((ex + 112) << 23) | ((m & 1023) << 13); }
    } else bits = s | ((ex + 112) << 23) | (m << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static void reseed(struct se_engine *e, int why)
{
    static const char *const names[] = {"", "the picture stopped changing", "a buffer holds NaN or Inf", "the reseed timer"};
    e->reseeds[why]++;
    e->reseed_count++;
    e->reset_pending = 1;
    se_log(e, "shader engine: restarting \"%s\" at frame %u: %s", e->h->title, (unsigned)e->frame, names[why]);
}

static void watchdog(struct se_engine *e, double dt_real)
{
    const struct pshd_header *h = e->h;
    if (e->probe_pending) {
        e->probe_pending = 0;
        e->probes++;
        int bad_final = 0, bad = 0;
        uint32_t changed = 0;
        float lum[PROBE_W * PROBE_H];
        for (uint32_t i = 0; i < PROBE_W * PROBE_H; i++) {
            const uint16_t *t = &e->probe_map[i * 4];
            lum[i] = 0.3f * half_float(t[0], &bad_final) + 0.6f * half_float(t[1], &bad_final) + 0.1f * half_float(t[2], &bad_final);
            float dl = lum[i] - e->probe_prev[i];
            if (dl > 0.02f || dl < -0.02f) changed++;
        }
        for (uint32_t i = PROBE_W * PROBE_H * 4; i < PROBE_W * PROBE_H * 4 * e->probe_cells; i++) half_float(e->probe_map[i], &bad);
        int judge = e->frame >= PROBE_SETTLE && !e->reset_pending;
        if (e->probe_have_prev) {
            e->activity = (float)changed / (PROBE_W * PROBE_H);
            if (e->activity < h->wd_activity) e->static_time += e->since_reset - e->probe_time;
            else e->static_time = 0;
        }
        memcpy(e->probe_prev, lum, sizeof lum);
        e->probe_have_prev = 1;
        e->probe_time = e->since_reset;
        if (judge && (h->wd_flags & PSHD_WD_NAN) && bad) reseed(e, SE_RESEED_NAN);
        else if (judge && (h->wd_flags & PSHD_WD_FROZEN) && e->static_time >= h->wd_frozen_s) reseed(e, SE_RESEED_FROZEN);
    }
    if (!e->reset_pending && h->wd_reseed_s > 0 && e->since_reset >= h->wd_reseed_s) reseed(e, SE_RESEED_TIMER);
    /* slow frames: ask for a smaller internal resolution */
    e->frame_ms = e->frames_total < 2 ? dt_real * 1000 : e->frame_ms * 0.95 + dt_real * 1000 * 0.05;
    if ((h->wd_flags & PSHD_WD_SLOW) && e->frames_total > 30 && e->frame_ms > h->wd_slow_ms) {
        e->slow_time += dt_real;
        if (e->slow_time > 3 && !e->want_w) {
            uint32_t hh = (e->H * 3 / 4) & ~1u, w;
            if (hh < h->min_height) hh = h->min_height;
            w = hh == h->min_height ? h->min_width : (hh * h->width / h->height) & ~1u;
            if (hh < e->H) {
                e->want_w = (int)w; e->want_h = (int)hh;
                se_log(e, "shader engine: frames take %.1f ms (limit %.1f): dropping to %ux%u", e->frame_ms, (double)h->wd_slow_ms, (unsigned)w, (unsigned)hh);
            } else if (!e->slow_logged) {
                e->slow_logged = 1;
                se_log(e, "shader engine: frames take %.1f ms at the smallest size %ux%u; staying there", e->frame_ms, (unsigned)e->W, (unsigned)e->H);
            }
        }
    } else e->slow_time = 0;
}

void se_begin_frame(struct se_engine *e, double dt_real, const float date[4])
{
    const struct pshd_header *h = e->h;
    watchdog(e, dt_real);
    /* A hitch must not reach simulations that multiply by iTimeDelta. */
    double dt = dt_real < 0 ? 0 : dt_real > h->max_dt ? h->max_dt : dt_real;
    if (e->frame > 0 && !e->reset_pending) {
        e->time += dt * h->time_scale;
        e->since_reset += dt;
    }
    /* A float iTime loses precision after hours: start again on the package's period. */
    if (h->time_wrap_s > 0 && e->time >= h->time_wrap_s) e->time -= h->time_wrap_s;
    e->dt = (float)(dt * h->time_scale);
    if (dt_real > 1e-4) e->fps = e->fps * 0.9f + (float)(1.0 / dt_real) * 0.1f;
    if (date) memcpy(e->date, date, sizeof e->date);
    if (e->frame == 0 || e->reset_pending) {
        /* a new run: a seed from the wall clock and the run number (see pshd_header.seed_frames) */
        uint32_t s = (uint32_t)e->date[3] * 2654435761u + (uint32_t)(e->date[2] + e->date[1] * 31) * 40503u + e->reseed_count * 2246822519u;
        s ^= s >> 15; s *= 2246822519u; s ^= s >> 13;
        e->run_seed = s;
    }
}

static void fill_uniforms(struct se_engine *e, uint32_t k, uint32_t parity)
{
    struct se_pass *ps = &e->pass[k];
    const struct pshd_header *h = e->h;
    struct se_uniforms u;
    memset(&u, 0, sizeof u);
    u.iResolution[0] = (float)ps->w; u.iResolution[1] = (float)ps->h; u.iResolution[2] = ps->desc->type == PSHD_PASS_VOLUME ? (float)ps->d : 1;
    u.iTime = (float)e->time;
    u.iTimeDelta = e->dt;
    u.iFrameRate = e->fps;
    u.iFrame = (int32_t)e->frame;
    u.iSampleRate = 44100;
    memcpy(u.iDate, e->date, sizeof u.iDate);
    if (h->mouse_mode != PSHD_MOUSE_NONE) {
        float x = h->mouse[0], y = h->mouse[1];
        if (h->mouse_mode == PSHD_MOUSE_ORBIT && h->mouse[4] > 0) {
            /* a slow ellipse; sine and cosine by a parabola so the core needs no libm */
            double ph = e->time / h->mouse[4];
            ph -= (double)(long long)ph;
            double a = ph < 0.5 ? ph * 4 - 1 : 3 - ph * 4, b = ph * 2 - (ph < 0.5 ? 0.5 : 1.5);
            double cs = a * (2 - (a < 0 ? -a : a)), sn = (ph < 0.5 ? 1 : -1) * (1 - 4 * b * b);
            x += h->mouse[2] * (float)(-cs);
            y += h->mouse[3] * (float)sn;
        }
        x = (x < 0 ? 0 : x > 1 ? 1 : x) * (float)ps->w;
        y = (y < 0 ? 0 : y > 1 ? 1 : y) * (float)ps->h;
        u.iMouse[0] = x; u.iMouse[1] = y;
        /* button held: z > 0 (w > 0 only on the click frame); released after a drag: both negative */
        u.iMouse[2] = h->mouse_button ? x : -x;
        u.iMouse[3] = -y;
    }
    for (int c = 0; c < 4; c++) {
        struct se_image *im = input_image(e, k, c, parity);
        if (ps->desc->in[c].kind != PSHD_IN_NONE && im) {
            u.iChannelResolution[c][0] = (float)im->w; u.iChannelResolution[c][1] = (float)im->h; u.iChannelResolution[c][2] = (float)im->d;
        }
        u.iChannelTime[c][0] = u.iTime;
    }
    u.extra[0] = (float)e->reseed_count;
    if (ps->desc->type == PSHD_PASS_BUFFER && e->frame < h->seed_frames) {
        u.extra[1] = (float)(e->run_seed & 2047);
        u.extra[2] = (float)((e->run_seed >> 11) & 2047);
    }
    *ps->ubo_map = u;
}

static void draw(struct se_engine *e, VkCommandBuffer cmd, VkRenderPass rp, VkFramebuffer fb, uint32_t w, uint32_t h,
                 VkPipeline pipe, VkDescriptorSet set, const float pc[4])
{
    VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = {{0, 0}, {w, h}}};
    e->CmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    e->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    e->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->layout, 0, 1, &set, 0, NULL);
    e->CmdPushConstants(cmd, e->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
    e->CmdDraw(cmd, 3, 1, 0, 0);
    e->CmdEndRenderPass(cmd);
}

static void blit(struct se_engine *e, VkCommandBuffer cmd, VkImage src, uint32_t sl, uint32_t sw, uint32_t sh,
                 VkImage dst, uint32_t dl, int32_t dy, uint32_t dw, uint32_t dh, VkFilter f)
{
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, sl, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)sw, (int32_t)sh, 1}},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dl, 0, 1}, .dstOffsets = {{0, dy, 0}, {(int32_t)dw, dy + (int32_t)dh, 1}}};
    e->CmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, f);
}

/* A buffer's cell of the probe atlas, for the NaN scan: halve it step by step (every texel takes
 * part, and NaN and Inf survive averaging), then copy the small result. Face +X of a cube map and
 * slice 0 of a volume only. */
static void probe_chain(struct se_engine *e, VkCommandBuffer cmd, struct se_image *im, uint32_t cell)
{
    uint32_t w = im->w / 2 ? im->w / 2 : 1, h = im->h / 2 ? im->h / 2 : 1, l = 0;
    VkFilter first = im->format == VK_FORMAT_R32G32B32A32_SFLOAT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;   /* V3D cannot filter 32F */
    barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, 1);
    barrier(e, cmd, e->scratch.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, e->scratch.mips, 1);
    blit(e, cmd, im->image, 0, im->w, im->h, e->scratch.image, 0, 0, w, h, first);
    barrier(e, cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, 1);
    barrier(e, cmd, e->scratch.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, 1);
    while ((w > PROBE_W || h > PROBE_H) && l + 1 < e->scratch.mips) {
        uint32_t nw = w / 2 ? w / 2 : 1, nh = h / 2 ? h / 2 : 1;
        blit(e, cmd, e->scratch.image, l, w, h, e->scratch.image, l + 1, 0, nw, nh, VK_FILTER_LINEAR);
        barrier(e, cmd, e->scratch.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l + 1, 1, 1);
        w = nw; h = nh; l++;
    }
    blit(e, cmd, e->scratch.image, l, w, h, e->probe.image, 0, (int32_t)(cell * PROBE_H), PROBE_W, PROBE_H, VK_FILTER_LINEAR);
}

/* The picture's cell of the probe atlas: the whole source squeezed to 32x18. */
static void probe_blit(struct se_engine *e, VkCommandBuffer cmd, VkImage src, VkImageLayout rest, uint32_t w, uint32_t h,
                       uint32_t layers, VkFormat fmt, uint32_t cell)
{
    barrier(e, cmd, src, rest, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, layers);
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .dstOffsets = {{0, (int32_t)(cell * PROBE_H), 0}, {PROBE_W, (int32_t)((cell + 1) * PROBE_H), 1}}};
    e->CmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->probe.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                    fmt == VK_FORMAT_R32G32B32A32_SFLOAT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    barrier(e, cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rest, 0, 1, layers);
}

int se_record(struct se_engine *e, VkCommandBuffer cmd, uint32_t out_index)
{
    if (!e->rp_out || out_index >= e->out.count) return -1;
    if (e->reset_pending) {        /* restart: iFrame 0, iTime 0, every buffer zero */
        for (uint32_t k = 0; k + 1 < e->n; k++)
            for (int i = 0; i < 2; i++) clear_image(e, cmd, &e->pass[k].img[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        e->reset_pending = 0;
        e->frame = 0;
        e->time = 0;
        e->since_reset = 0;
        e->static_time = 0;
        e->probe_have_prev = 0;
        e->probe_time = 0;
    }
    uint32_t par = e->frame & 1;
    int probe = (e->h->wd_flags & (PSHD_WD_FROZEN | PSHD_WD_NAN)) && e->frame % PROBE_INTERVAL == PROBE_INTERVAL - 1;
    for (uint32_t k = 0; k < e->n; k++) {
        struct se_pass *ps = &e->pass[k];
        fill_uniforms(e, k, par);
        if (ps->desc->type == PSHD_PASS_IMAGE) {
            float pc[4] = {0, 0, 0, 0};
            if (e->direct && !probe) {
                draw(e, cmd, e->rp_out, e->out_fb[out_index], e->W, e->H, ps->pipeline, ps->set[par], pc);
            } else {
                draw(e, cmd, e->rp_inter, e->inter.fb[0], e->W, e->H, ps->pipeline, ps->set[par], pc);
                float up[4] = {1.0f / (float)e->out.width, 1.0f / (float)e->out.height, 0, 0};
                draw(e, cmd, e->rp_out, e->out_fb[out_index], e->out.width, e->out.height, e->present, e->present_set, up);
            }
            continue;
        }
        struct se_image *im = &ps->img[par];
        for (uint32_t l = 0; l < im->layers; l++) {
            float pc[4] = {(float)l, (float)im->layers, 0, 0};
            draw(e, cmd, ps->rp, im->fb[l], ps->w, ps->h, ps->pipeline, ps->set[par], pc);
        }
        gen_mips(e, cmd, im);
    }
    if (probe) {
        probe_blit(e, cmd, e->inter.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, e->W, e->H, 1, e->out.format, 0);
        for (uint32_t c = 1; c < e->probe_cells; c++) {
            struct se_image *im = &e->pass[e->probe_src[c]].img[par];
            probe_chain(e, cmd, im, c);
        }
        barrier(e, cmd, e->probe.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, 1);
        VkBufferImageCopy cp = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {PROBE_W, PROBE_H * e->probe_cells, 1}};
        e->CmdCopyImageToBuffer(cmd, e->probe.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->probe_buf, 1, &cp);
        barrier(e, cmd, e->probe.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 1, 1);
        e->probe_pending = 1;
    }
    return 0;
}

void se_end_frame(struct se_engine *e)
{
    e->frame++;
    e->frames_total++;
}

int se_wants_resize(struct se_engine *e, uint32_t *w, uint32_t *h)
{
    if (!e->want_w) return 0;
    *w = (uint32_t)e->want_w; *h = (uint32_t)e->want_h;
    return 1;
}

void se_get_stats(const struct se_engine *e, struct se_stats *s)
{
    memset(s, 0, sizeof *s);
    s->width = e->W; s->height = e->H; s->frame = e->frame; s->frames_total = e->frames_total;
    s->time = (float)e->time; s->activity = e->activity; s->probes = e->probes; s->frame_ms = (float)e->frame_ms;
    memcpy(s->reseeds, e->reseeds, sizeof s->reseeds);
}

const struct pshd_header *se_header(const struct se_engine *e) { return e->h; }

void se_destroy(struct se_engine *e)
{
    if (!e) return;
    VkDevice dev = e->p.device;
    if (e->DeviceWaitIdle) e->DeviceWaitIdle(dev);
    for (uint32_t k = 0; k < PSHD_MAX_PASSES; k++) {
        struct se_pass *ps = &e->pass[k];
        if (ps->pipeline) e->DestroyPipeline(dev, ps->pipeline, NULL);
        for (int i = 0; i < 2; i++) img_destroy(e, &ps->img[i]);
        if (ps->rp) e->DestroyRenderPass(dev, ps->rp, NULL);
        if (ps->ubo) e->DestroyBuffer(dev, ps->ubo, NULL);
        if (ps->ubo_mem) e->FreeMemory(dev, ps->ubo_mem, NULL);
    }
    for (uint32_t i = 0; i < e->n_assets; i++) img_destroy(e, &e->asset[i].img);
    for (uint32_t i = 0; i < SE_MAX_OUTPUTS; i++) if (e->out_fb[i]) e->DestroyFramebuffer(dev, e->out_fb[i], NULL);
    if (e->present) e->DestroyPipeline(dev, e->present, NULL);
    img_destroy(e, &e->inter);
    img_destroy(e, &e->probe);
    img_destroy(e, &e->scratch);
    if (e->probe_buf) e->DestroyBuffer(dev, e->probe_buf, NULL);
    if (e->probe_mem) e->FreeMemory(dev, e->probe_mem, NULL);
    if (e->rp_out) e->DestroyRenderPass(dev, e->rp_out, NULL);
    if (e->rp_inter) e->DestroyRenderPass(dev, e->rp_inter, NULL);
    for (int f = 0; f < 3; f++) for (int w = 0; w < 2; w++) if (e->sampler[f][w]) e->DestroySampler(dev, e->sampler[f][w], NULL);
    if (e->vert) e->DestroyShaderModule(dev, e->vert, NULL);
    if (e->cache) e->DestroyPipelineCache(dev, e->cache, NULL);
    if (e->dpool) e->DestroyDescriptorPool(dev, e->dpool, NULL);
    if (e->layout) e->DestroyPipelineLayout(dev, e->layout, NULL);
    if (e->set_layout) e->DestroyDescriptorSetLayout(dev, e->set_layout, NULL);
    if (e->pool) e->DestroyCommandPool(dev, e->pool, NULL);
    free(e->pshd);
    free(e);
}
