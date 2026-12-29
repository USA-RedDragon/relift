/**
 * @file pica.c
 * @brief The PICA200's draws on the host's Vulkan device (pica.h).
 *
 * Every render target is a colour image and a depth image the size of the guest's buffer, each in the first format of
 * rlpc_host_formats the device can use (colour: attachment, blending and transfers; depth: depth/stencil attachment
 * and transfers): RGBA4, RGB565 and RGBA5551 in the packed 16-bit format of the same channel widths, so blending
 * happens at the buffer's precision and a pixel moves between guest memory and the image unchanged; RGBA8 and RGB8 in
 * R8G8B8A8 (RGB8 with alpha writes masked); D16 in D16, D24 in X8_D24, D24S8 in D24S8, each falling back to a wider
 * format (D32, D32S8, and R8G8B8A8 for colour), which is quantized when it is written back. A widened packed colour
 * target is written back and reloaded before a later blend reads it, to preserve the guest precision. A target is made at the
 * first draw of a list that renders to it and loaded from guest memory each time a list starts using it. Draws record
 * into one command buffer; the list's end ends the pass, copies every target a draw wrote to a host buffer, submits,
 * waits and stores the pixels back in the guest's tiled format. Render passes are kept per pair of formats, pipelines
 * by the programs' keys, the fixed-function state and the formats; textures by their decoded id.
 *
 * Window coordinates are the guest buffer's: row y of the image is row y of the tiled buffer, and the viewport is
 * the guest's. Culling: GPUREG_FACECULLING_CONFIG 1 culls triangles counter-clockwise in those coordinates read
 * with y up, which is Vulkan's clockwise (assumed from libctru's GPU_CULL_FRONT_CCW).
 *
 * A draw with a geometry stage (rlpc_geometry) runs compute passes outside the render pass first: the vertex
 * program over the draw's vertices into records, then the geometry program over the records into a zeroed
 * triangle list in the device-local geometry buffer, which the draw binds as its vertex buffer. A geometry program
 * with no bound on what it emits runs a counting pass first (submitted and read back) that places each
 * invocation's triangles after those of the invocations before it; every triangle is drawn, in emission order,
 * in as many windows of the geometry buffer as they need. Compute pipelines are kept by program key.
 */
#include "pica.h"
#include "ctr.h"
#include "gsp.h"

#include "rlpc.h"
#include "vkdev.h"
#include "vkgfx.h"


#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TARGETS 8
#define MAX_PIPES 256
#define MAX_TEX 128
#define ARENA (8u << 20)
#define STAGE (16u << 20)
#define SETS 4096
#define ALIGN 256u
#define GEO (48u << 20)
#define GEO_TRI_BYTES (3u * RLPC_RECORD_WORDS * 4u)
#define MAX_COMPUTE 128
#define STAGE_VERTEX_INPUT 0x4u
#define ACCESS_VERTEX_ATTRIBUTE_READ 0x4u
#define ACCESS_UNIFORM_READ 0x8u

#define MAX_PASSES 16
#define MAX_HOST_FORMATS 8
#define FEATURE_COLOR_ATTACHMENT 0x80u
#define FEATURE_COLOR_BLEND 0x100u
#define FEATURE_DS_ATTACHMENT 0x200u
#define FEATURE_TRANSFER_SRC 0x4000u
#define FEATURE_TRANSFER_DST 0x8000u
#define FORMAT_D24S8 129
#define FORMAT_D32S8 130
#define ASPECT_STENCIL 0x4u
#define FILTER_LINEAR 1
#define MIPMAP_LINEAR 1
#define ADDRESS_CLAMP_TO_BORDER 3
#define BORDER_TRANSPARENT_BLACK 0
#define BORDER_OPAQUE_BLACK 2
#define BORDER_OPAQUE_WHITE 4
#define BORDER_CUSTOM 6
#define FRONT_FACE_CLOCKWISE 1
#define IMAGE_CREATE_CUBE_COMPATIBLE 0x10u
#define VIEW_TYPE_CUBE 3

typedef struct target {
    rlpc_target key;
    int32_t color_format, depth_format;
    uint32_t depth_aspect;
    rlvk_handle color, color_mem, color_view, depth, depth_mem, depth_view, fb, rp;
    bool loaded, color_dirty, depth_dirty;
} target;

typedef struct pass {
    int32_t color_format, depth_format;
    rlvk_handle rp;
} pass;

typedef struct pipe {
    uint64_t key;
    rlvk_handle p;
} pipe;

typedef struct tex {
    uint64_t id;
    uint32_t w, h, levels, faces;
    rlvk_handle img, mem, view;
} tex;

typedef struct pica {
    const rlvk_dev *d;
    struct {
#define PC_FIELD(name, ret, args) ret(RLVK_CALL *name) args;
        GXV_FNS(PC_FIELD)
#undef PC_FIELD
    } f;
    void(RLVK_CALL *format_props)(rlvk_handle phys, int32_t format, uint32_t *props);
    pass passes[MAX_PASSES];
    uint32_t npasses;
    rlvk_handle dsl, layout, dpool, cpool, cmd, fence;
    rlvk_handle samplers[1024];
    uint32_t sampler_keys[1024], nsamplers;
    rlvk_buf arena, stage, rb, geo;
    size_t arena_used, stage_used, geo_used;
    pipe computes[MAX_COMPUTE];
    uint32_t ncomputes;
    uint32_t sets_used;
    bool recording;
    target targets[MAX_TARGETS];
    uint32_t ntargets;
    target *bound;
    pipe pipes[MAX_PIPES];
    uint32_t npipes;
    tex texs[MAX_TEX];
    uint32_t ntex;
    tex dummy;
    struct rlpc *cp;
    ctr_pica_stats stats;
    bool broken;
} pica;

static const ctr_pica_api *g_api;
static pica *g;
static bool shader_clip_distance;

void ctr_pica_bind(const ctr_pica_api *api) { g_api = api && api->abi && api->abi() == RLPC_ABI ? api : NULL; }

bool ctr_pica_bound(void) { return g_api != NULL; }

static bool ok(rlvk_result r, const char *what)
{
    if (r == RLVK_SUCCESS)
        return true;
    rl_vkdev_result(r);
    rl_log(RL_LOG_ERROR, "3ds-gpu", "%s failed (VkResult %d)", what, (int)r);
    return false;
}

static bool pica_device_features(void *user, rl_vkdev_build *b)
{
    (void)user;
    enum { shader_clip_distance_index = 37 };
    b->want[shader_clip_distance_index] = b->have[shader_clip_distance_index];
    shader_clip_distance = b->want[shader_clip_distance_index] != 0;
    return true;
}

void ctr_pica_require(void)
{
    if (g_api)
        rl_vkdev_require("3ds pica renderer", RLVK_API_VERSION_1_1, RLVK_QUEUE_GRAPHICS_BIT, pica_device_features, NULL);
}

static const uint8_t *guest_read(void *user, uint32_t pa, uint32_t len)
{
    (void)user;
    uint32_t va = ctr_gsp_to_virt(pa);
    if (!va || !ctr_mem_ok(va, len, false))
        return NULL;
    return (const uint8_t *)ctr_p.vm.base + va;
}

static uint8_t *guest_write(uint32_t pa, uint32_t len)
{
    uint32_t va = ctr_gsp_to_virt(pa);
    if (!va || !ctr_mem_ok(va, len, true))
        return NULL;
    return (uint8_t *)ctr_p.vm.base + va;
}

static void barrier_layers(rlvk_handle img, uint32_t aspect, uint32_t src_stage, uint32_t src_access, uint32_t dst_stage,
                           uint32_t dst_access, int32_t from, int32_t to, uint32_t levels, uint32_t layers)
{
    rlvk_image_memory_barrier b = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                    .srcAccessMask = src_access,
                                    .dstAccessMask = dst_access,
                                    .oldLayout = from,
                                    .newLayout = to,
                                    .srcQueueFamilyIndex = ~0u,
                                    .dstQueueFamilyIndex = ~0u,
                                    .image = img,
                                    .subresourceRange = { aspect, 0, levels, 0, layers } };
    g->d->vkCmdPipelineBarrier(g->cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

static void barrier(rlvk_handle img, uint32_t aspect, uint32_t src_stage, uint32_t src_access, uint32_t dst_stage,
                    uint32_t dst_access, int32_t from, int32_t to, uint32_t levels)
{
    barrier_layers(img, aspect, src_stage, src_access, dst_stage, dst_access, from, to, levels, 1);
}

/** @brief Makes an image and its view: 2D, or a cube when @p layers is 6. */
static bool image_make_layers(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, int32_t format, uint32_t usage,
                              uint32_t aspect, rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    const rlvk_dev *d = g->d;
    rlvk_image_create_info ii = { .sType = RLVK_ST_IMAGE_CREATE_INFO,
                                  .flags = layers == 6 ? IMAGE_CREATE_CUBE_COMPATIBLE : 0,
                                  .imageType = RLVK_IMAGE_TYPE_2D,
                                  .format = format,
                                  .extent = { w, h, 1 },
                                  .mipLevels = levels,
                                  .arrayLayers = layers,
                                  .samples = 1,
                                  .tiling = RLVK_IMAGE_TILING_OPTIMAL,
                                  .usage = usage,
                                  .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED };
    if (!ok(d->vkCreateImage(d->device, &ii, NULL, img), "vkCreateImage"))
        return false;
    rlvk_memory_requirements req;
    d->vkGetImageMemoryRequirements(d->device, *img, &req);
    int type = rl_vkdev_memory_type(d, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0)
        type = rl_vkdev_memory_type(d, req.memoryTypeBits, 0, 0);
    rlvk_memory_allocate_info ai = { .sType = RLVK_ST_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = req.size,
                                     .memoryTypeIndex = (uint32_t)type };
    if (type < 0 || !ok(d->vkAllocateMemory(d->device, &ai, NULL, mem), "vkAllocateMemory") ||
        !ok(d->vkBindImageMemory(d->device, *img, *mem, 0), "vkBindImageMemory"))
        return false;
    rlvk_image_view_create_info vi = { .sType = RLVK_ST_IMAGE_VIEW_CREATE_INFO,
                                       .image = *img,
                                       .viewType = layers == 6 ? VIEW_TYPE_CUBE : RLVK_IMAGE_VIEW_TYPE_2D,
                                       .format = format,
                                       .subresourceRange = { aspect, 0, levels, 0, layers } };
    return ok(g->f.vkCreateImageView(d->device, &vi, NULL, view), "vkCreateImageView");
}

static bool image_make(uint32_t w, uint32_t h, uint32_t levels, int32_t format, uint32_t usage, uint32_t aspect,
                       rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    return image_make_layers(w, h, levels, 1, format, usage, aspect, img, mem, view);
}

static void image_free(rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    const rlvk_dev *d = g->d;
    if (*view)
        g->f.vkDestroyImageView(d->device, *view, NULL);
    if (*img)
        d->vkDestroyImage(d->device, *img, NULL);
    if (*mem)
        d->vkFreeMemory(d->device, *mem, NULL);
    *img = *mem = *view = 0;
}

static bool begin(void)
{
    if (g->broken)
        return false;
    if (g->recording)
        return true;
    rlvk_command_buffer_begin_info bi = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (!ok(g->d->vkBeginCommandBuffer(g->cmd, &bi), "vkBeginCommandBuffer")) {
        g->broken = true;
        return false;
    }
    g->recording = true;
    return true;
}

static void pass_end(void)
{
    if (g->bound) {
        g->f.vkCmdEndRenderPass(g->cmd);
        g->bound = NULL;
    }
}

static size_t stage_alloc(size_t n)
{
    size_t off = (g->stage_used + 15u) & ~(size_t)15u;
    if (off + n > g->stage.size)
        return SIZE_MAX;
    g->stage_used = off + n;
    return off;
}

static size_t arena_put(const void *p, size_t n)
{
    size_t off = (g->arena_used + ALIGN - 1u) & ~(size_t)(ALIGN - 1u);
    if (off + n > g->arena.size)
        return SIZE_MAX;
    if (p)
        memcpy((uint8_t *)g->arena.map + off, p, n);
    g->arena_used = off + n;
    return off;
}

/** @brief Submits what is recorded and waits for it, then stores the targets back. */
static bool submit(void)
{
    if (!g->recording)
        return true;
    const rlvk_dev *d = g->d;
    pass_end();
    size_t rb_used = 0;
    typedef struct back {
        target *t;
        size_t color_at, depth_at, stencil_at;
    } back;
    back backs[MAX_TARGETS];
    uint32_t nb = 0;
    for (uint32_t i = 0; i < g->ntargets; i++) {
        target *t = &g->targets[i];
        if (!t->color_dirty && !t->depth_dirty)
            continue;
        uint32_t w = t->key.width, h = t->key.height;
        back b = { t, SIZE_MAX, SIZE_MAX, SIZE_MAX };
        if (t->color_dirty) {
            barrier(t->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_COLOR_ATTACHMENT_OUTPUT,
                    GXV_ACCESS_COLOR_ATTACHMENT_WRITE, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ,
                    RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, 1);
            b.color_at = rb_used;
            rlvk_buffer_image_copy c = { .bufferOffset = rb_used,
                                         .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                         .imageExtent = { w, h, 1 } };
            d->vkCmdCopyImageToBuffer(g->cmd, t->color, RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
            rb_used += ((size_t)w * h * g_api->host_bytes((uint32_t)t->color_format) + 15u) & ~(size_t)15u;
        }
        if (t->depth_dirty) {
            barrier(t->depth, t->depth_aspect, GXV_STAGE_LATE_FRAGMENT_TESTS, GXV_ACCESS_DEPTH_STENCIL_WRITE,
                    GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, 1);
            b.depth_at = rb_used;
            rlvk_buffer_image_copy c = { .bufferOffset = rb_used,
                                         .imageSubresource = { RLVK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                         .imageExtent = { w, h, 1 } };
            d->vkCmdCopyImageToBuffer(g->cmd, t->depth, RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
            rb_used += ((size_t)w * h * g_api->host_bytes((uint32_t)t->depth_format) + 15u) & ~(size_t)15u;
            if (t->depth_aspect & ASPECT_STENCIL) {
                b.stencil_at = rb_used;
                c.bufferOffset = rb_used;
                c.imageSubresource.aspectMask = ASPECT_STENCIL;
                d->vkCmdCopyImageToBuffer(g->cmd, t->depth, RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
                rb_used += ((size_t)w * h + 15u) & ~(size_t)15u;
            }
        }
        backs[nb++] = b;
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GXV_ACCESS_TRANSFER_WRITE,
                               .dstAccessMask = GXV_ACCESS_HOST_READ };
    d->vkCmdPipelineBarrier(g->cmd, GXV_STAGE_TRANSFER, GXV_STAGE_HOST, 0, 1, &mb, 0, NULL, 0, NULL);
    rlvk_result r = d->vkEndCommandBuffer(g->cmd);
    g->recording = false;
    if (!ok(r, "vkEndCommandBuffer"))
        goto failed;
    rl_vkdev_buf_flush(d, &g->arena);
    rl_vkdev_buf_flush(d, &g->stage);
    rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g->cmd };
    rl_vkdev_guest_queue_lock();
    r = rl_vkdev_lost() ? RLVK_ERROR_DEVICE_LOST : rl_vkdev_result(d->checked_QueueSubmit(d->guest_queue, 1, &si, g->fence));
    rl_vkdev_guest_queue_unlock();
    if (!ok(r, "vkQueueSubmit"))
        goto failed;
    r = rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &g->fence, 1, UINT64_MAX));
    if (!ok(r, "vkWaitForFences"))
        goto failed;
    d->vkResetFences(d->device, 1, &g->fence);
    d->vkResetCommandBuffer(g->cmd, 0);
    g->f.vkResetDescriptorPool(d->device, g->dpool, 0);
    g->arena_used = g->stage_used = g->geo_used = 0;
    g->sets_used = 0;
    if (g->nsamplers > 512)
        while (g->nsamplers > 1)
            g->f.vkDestroySampler(d->device, g->samplers[--g->nsamplers], NULL);
    if (nb) {
        if (!ok(rl_vkdev_read_begin(d, &g->rb), "readback"))
            goto failed;
        for (uint32_t i = 0; i < nb; i++) {
            target *t = backs[i].t;
            uint32_t w = t->key.width, h = t->key.height;
            const uint8_t *base = g->rb.map;
            if (backs[i].color_at != SIZE_MAX) {
                uint32_t n = w * h * g_api->format_bytes(t->key.color_format, 0);
                uint8_t *dst = guest_write(t->key.color, n);
                if (dst)
                    g_api->host_to_color(t->key.color_format, (uint32_t)t->color_format, w, h, t->key.block32,
                                         base + backs[i].color_at, dst);
                g->stats.writebacks++;
            }
            if (backs[i].depth_at != SIZE_MAX && t->key.depth) {
                uint32_t n = w * h * g_api->format_bytes(t->key.depth_format, 1);
                uint8_t *dst = guest_write(t->key.depth, n);
                const uint8_t *st = backs[i].stencil_at != SIZE_MAX ? base + backs[i].stencil_at : NULL;
                if (dst)
                    g_api->host_to_depth(t->key.depth_format, (uint32_t)t->depth_format, w, h, t->key.block32,
                                         base + backs[i].depth_at, st, dst);
            }
            t->color_dirty = t->depth_dirty = false;
        }
        rl_vkdev_read_end();
    }
    for (uint32_t i = 0; i < g->ntargets; i++)
        g->targets[i].loaded = false;
    return true;

failed:
    g->broken = true;
    return false;
}

static void target_free(target *t)
{
    if (t->fb)
        g->f.vkDestroyFramebuffer(g->d->device, t->fb, NULL);
    image_free(&t->color, &t->color_mem, &t->color_view);
    image_free(&t->depth, &t->depth_mem, &t->depth_view);
    memset(t, 0, sizeof *t);
}

/** @brief The first of a PICA format's host formats whose optimal-tiling features hold all of @p need, or -1. */
static int32_t host_format(uint32_t fmt, uint32_t is_depth, uint32_t need)
{
    uint32_t list[MAX_HOST_FORMATS];
    uint32_t n = g_api->host_formats(fmt, is_depth, list, MAX_HOST_FORMATS);
    for (uint32_t i = 0; i < n && i < MAX_HOST_FORMATS; i++) {
        uint32_t props[3] = { 0 };
        if (g->format_props)
            g->format_props(g->d->phys, (int32_t)list[i], props);
        if ((props[1] & need) == need)
            return (int32_t)list[i];
    }
    return -1;
}

/** @brief The render pass of a colour and a depth format, made at first use. */
static rlvk_handle pass_get(int32_t cf, int32_t df)
{
    for (uint32_t i = 0; i < g->npasses; i++)
        if (g->passes[i].color_format == cf && g->passes[i].depth_format == df)
            return g->passes[i].rp;
    if (g->npasses == MAX_PASSES)
        return 0;
    bool stencil = df == FORMAT_D24S8 || df == FORMAT_D32S8;
    gxv_attachment_description at[2] = {
        { .format = cf, .samples = 1, .loadOp = GXV_LOAD_OP_LOAD, .storeOp = GXV_STORE_OP_STORE,
          .stencilLoadOp = GXV_LOAD_OP_DONT_CARE, .stencilStoreOp = GXV_STORE_OP_DONT_CARE,
          .initialLayout = RLVK_IMAGE_LAYOUT_GENERAL, .finalLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .format = df, .samples = 1, .loadOp = GXV_LOAD_OP_LOAD, .storeOp = GXV_STORE_OP_STORE,
          .stencilLoadOp = stencil ? GXV_LOAD_OP_LOAD : GXV_LOAD_OP_DONT_CARE,
          .stencilStoreOp = stencil ? GXV_STORE_OP_STORE : GXV_STORE_OP_DONT_CARE,
          .initialLayout = RLVK_IMAGE_LAYOUT_GENERAL, .finalLayout = RLVK_IMAGE_LAYOUT_GENERAL },
    };
    gxv_attachment_reference cr = { 0, RLVK_IMAGE_LAYOUT_GENERAL }, dref = { 1, RLVK_IMAGE_LAYOUT_GENERAL };
    gxv_subpass_description sp = { .pipelineBindPoint = GXV_PIPELINE_BIND_POINT_GRAPHICS,
                                   .colorAttachmentCount = 1,
                                   .pColorAttachments = &cr,
                                   .pDepthStencilAttachment = &dref };
    uint32_t stages = GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GXV_STAGE_EARLY_FRAGMENT_TESTS | GXV_STAGE_LATE_FRAGMENT_TESTS;
    uint32_t access = GXV_ACCESS_COLOR_ATTACHMENT_READ | GXV_ACCESS_COLOR_ATTACHMENT_WRITE |
                      GXV_ACCESS_DEPTH_STENCIL_READ | GXV_ACCESS_DEPTH_STENCIL_WRITE;
    gxv_subpass_dependency dep[2] = {
        { GXV_SUBPASS_EXTERNAL, 0, stages | GXV_STAGE_TRANSFER, stages, access | GXV_ACCESS_TRANSFER_WRITE, access, 0 },
        { 0, GXV_SUBPASS_EXTERNAL, stages, stages | GXV_STAGE_TRANSFER, access, access | GXV_ACCESS_TRANSFER_READ, 0 },
    };
    gxv_render_pass_create_info rpi = { .sType = GXV_ST_RENDER_PASS_CREATE_INFO,
                                        .attachmentCount = 2,
                                        .pAttachments = at,
                                        .subpassCount = 1,
                                        .pSubpasses = &sp,
                                        .dependencyCount = 2,
                                        .pDependencies = dep };
    rlvk_handle rp = 0;
    if (!ok(g->f.vkCreateRenderPass(g->d->device, &rpi, NULL, &rp), "vkCreateRenderPass"))
        return 0;
    g->passes[g->npasses++] = (pass){ cf, df, rp };
    rl_log(RL_LOG_INFO, "3ds-gpu", "render targets in VkFormat %d with depth VkFormat %d", (int)cf, (int)df);
    return rp;
}

static target *target_get(const rlpc_target *k)
{
    for (uint32_t i = 0; i < g->ntargets; i++)
        if (!memcmp(&g->targets[i].key, k, sizeof *k))
            return &g->targets[i];
    if (g->ntargets == MAX_TARGETS) {
        submit();
        for (uint32_t i = 0; i < g->ntargets; i++)
            target_free(&g->targets[i]);
        g->ntargets = 0;
    }
    target *t = &g->targets[g->ntargets];
    memset(t, 0, sizeof *t);
    t->key = *k;
    uint32_t xfer = FEATURE_TRANSFER_SRC | FEATURE_TRANSFER_DST;
    t->color_format = host_format(k->color_format, 0, FEATURE_COLOR_ATTACHMENT | FEATURE_COLOR_BLEND | xfer);
    t->depth_format = host_format(k->depth_format, 1, FEATURE_DS_ATTACHMENT | xfer);
    if (t->color_format < 0 || t->depth_format < 0) {
        rl_log(RL_LOG_ERROR, "3ds-gpu", "no host format for render target format %u / depth %u", k->color_format,
               k->depth_format);
        return NULL;
    }
    t->depth_aspect = RLVK_IMAGE_ASPECT_DEPTH_BIT |
                      (t->depth_format == FORMAT_D24S8 || t->depth_format == FORMAT_D32S8 ? ASPECT_STENCIL : 0u);
    t->rp = pass_get(t->color_format, t->depth_format);
    uint32_t cu = GXV_IMAGE_USAGE_COLOR_ATTACHMENT | GXV_IMAGE_USAGE_TRANSFER_SRC | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT;
    uint32_t du = GXV_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT | GXV_IMAGE_USAGE_TRANSFER_SRC | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!t->rp ||
        !image_make(k->width, k->height, 1, t->color_format, cu, RLVK_IMAGE_ASPECT_COLOR_BIT, &t->color,
                    &t->color_mem, &t->color_view) ||
        !image_make(k->width, k->height, 1, t->depth_format, du, t->depth_aspect, &t->depth, &t->depth_mem,
                    &t->depth_view)) {
        target_free(t);
        return NULL;
    }
    rlvk_handle views[2] = { t->color_view, t->depth_view };
    gxv_framebuffer_create_info fi = { .sType = GXV_ST_FRAMEBUFFER_CREATE_INFO,
                                       .renderPass = t->rp,
                                       .attachmentCount = 2,
                                       .pAttachments = views,
                                       .width = k->width,
                                       .height = k->height,
                                       .layers = 1 };
    if (!ok(g->f.vkCreateFramebuffer(g->d->device, &fi, NULL, &t->fb), "vkCreateFramebuffer")) {
        target_free(t);
        return NULL;
    }
    barrier(t->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER, 0,
            RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 1);
    barrier(t->depth, t->depth_aspect, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER, 0, RLVK_IMAGE_LAYOUT_UNDEFINED,
            RLVK_IMAGE_LAYOUT_GENERAL, 1);
    g->ntargets++;
    return t;
}

/** @brief Loads a target's colour and depth from guest memory (outside a pass). */
static bool target_load(target *t)
{
    const rlvk_dev *d = g->d;
    uint32_t w = t->key.width, h = t->key.height;
    size_t px = (size_t)w * h;
    uint32_t cn = (uint32_t)px * g_api->format_bytes(t->key.color_format, 0);
    const uint8_t *src = t->key.color ? guest_read(NULL, t->key.color, cn) : NULL;
    size_t cb = px * g_api->host_bytes((uint32_t)t->color_format);
    size_t at = stage_alloc(cb);
    if (at == SIZE_MAX)
        return false;
    uint8_t *host = (uint8_t *)g->stage.map + at;
    if (!src || g_api->color_to_host(t->key.color_format, (uint32_t)t->color_format, w, h, t->key.block32, src, host) != 0)
        memset(host, 0, cb);
    barrier(t->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GXV_STAGE_TRANSFER,
            GXV_ACCESS_COLOR_ATTACHMENT_WRITE | GXV_ACCESS_TRANSFER_READ, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE,
            RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, 1);
    rlvk_buffer_image_copy c = { .bufferOffset = at,
                                 .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { w, h, 1 } };
    d->vkCmdCopyBufferToImage(g->cmd, g->stage.buffer, t->color, RLVK_IMAGE_LAYOUT_GENERAL, 1, &c);
    barrier(t->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE,
            GXV_STAGE_COLOR_ATTACHMENT_OUTPUT, GXV_ACCESS_COLOR_ATTACHMENT_READ | GXV_ACCESS_COLOR_ATTACHMENT_WRITE,
            RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, 1);
    uint32_t dn = (uint32_t)px * g_api->format_bytes(t->key.depth_format, 1);
    const uint8_t *dsrc = t->key.depth && dn ? guest_read(NULL, t->key.depth, dn) : NULL;
    size_t zb = px * g_api->host_bytes((uint32_t)t->depth_format);
    size_t zat = stage_alloc(zb), sat = stage_alloc(px);
    if (zat == SIZE_MAX || sat == SIZE_MAX)
        return false;
    uint8_t *zw = (uint8_t *)g->stage.map + zat, *st = (uint8_t *)g->stage.map + sat;
    if (!dsrc ||
        g_api->depth_to_host(t->key.depth_format, (uint32_t)t->depth_format, w, h, t->key.block32, dsrc, zw, st) != 0) {
        memset(zw, 0, zb);
        memset(st, 0, px);
    }
    barrier(t->depth, t->depth_aspect, GXV_STAGE_LATE_FRAGMENT_TESTS | GXV_STAGE_TRANSFER,
            GXV_ACCESS_DEPTH_STENCIL_WRITE | GXV_ACCESS_TRANSFER_READ, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE,
            RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, 1);
    rlvk_buffer_image_copy dc[2] = {
        { .bufferOffset = zat, .imageSubresource = { RLVK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } },
        { .bufferOffset = sat, .imageSubresource = { ASPECT_STENCIL, 0, 0, 1 }, .imageExtent = { w, h, 1 } },
    };
    d->vkCmdCopyBufferToImage(g->cmd, g->stage.buffer, t->depth, RLVK_IMAGE_LAYOUT_GENERAL,
                              t->depth_aspect & ASPECT_STENCIL ? 2u : 1u, dc);
    barrier(t->depth, t->depth_aspect, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE,
            GXV_STAGE_EARLY_FRAGMENT_TESTS | GXV_STAGE_LATE_FRAGMENT_TESTS,
            GXV_ACCESS_DEPTH_STENCIL_READ | GXV_ACCESS_DEPTH_STENCIL_WRITE, RLVK_IMAGE_LAYOUT_GENERAL,
            RLVK_IMAGE_LAYOUT_GENERAL, 1);
    t->loaded = true;
    return true;
}

static rlvk_handle shader(const uint32_t *w, size_t n)
{
    rlvk_shader_module_create_info si = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4, .pCode = w };
    rlvk_handle m = 0;
    if (!ok(g->d->vkCreateShaderModule(g->d->device, &si, NULL, &m), "vkCreateShaderModule"))
        return 0;
    return m;
}

static uint64_t mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

static uint64_t pipe_key(const rlpc_draw *dr, const target *t)
{
    uint64_t h = mix(dr->vs_key, dr->fs_key);
    const uint32_t *w = (const uint32_t *)&dr->vk;
    for (size_t i = 0; i < sizeof dr->vk / 4; i++)
        h = mix(h, w[i]);
    h = mix(h, (uint32_t)t->color_format);
    h = mix(h, (uint32_t)t->depth_format);
    return mix(h, dr->cull);
}

static rlvk_handle pipe_get(const rlpc_draw *dr, const target *t)
{
    uint64_t key = pipe_key(dr, t);
    for (uint32_t i = 0; i < g->npipes; i++)
        if (g->pipes[i].key == key)
            return g->pipes[i].p;
    const rlvk_dev *d = g->d;
    rlvk_handle vs = shader(dr->vs, dr->vs_words), fs = shader(dr->fs, dr->fs_words), p = 0;
    if (vs && fs) {
        gxv_stage st[2] = {
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_VERTEX, .module = vs,
              .pName = "main" },
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_FRAGMENT, .module = fs,
              .pName = "main" },
        };
        gxv_vertex_binding vb = { 0, RLPC_VERTEX_FLOATS * 4, 0 };
        gxv_vertex_attribute va[16];
        for (uint32_t i = 0; i < 16; i++)
            va[i] = (gxv_vertex_attribute){ i, 0, GXV_FORMAT_R32G32B32A32_SFLOAT, 16 * i };
        gxv_vertex_input_state vi = { .sType = GXV_ST_PIPELINE_VERTEX_INPUT_STATE,
                                      .vertexBindingDescriptionCount = 1,
                                      .pVertexBindingDescriptions = &vb,
                                      .vertexAttributeDescriptionCount = 16,
                                      .pVertexAttributeDescriptions = va };
        gxv_input_assembly_state ia = { .sType = GXV_ST_PIPELINE_INPUT_ASSEMBLY_STATE,
                                        .topology = GXV_TOPOLOGY_TRIANGLE_LIST };
        gxv_viewport_state vps = { .sType = GXV_ST_PIPELINE_VIEWPORT_STATE, .viewportCount = 1, .scissorCount = 1 };
        gxv_rasterization_state rs = { .sType = GXV_ST_PIPELINE_RASTERIZATION_STATE,
                                       .cullMode = dr->cull == 1   ? GXV_CULL_FRONT
                                                   : dr->cull == 2 ? GXV_CULL_BACK
                                                                   : GXV_CULL_NONE,
                                       .frontFace = FRONT_FACE_CLOCKWISE,
                                       .lineWidth = 1.0f };
        gxv_multisample_state ms = { .sType = GXV_ST_PIPELINE_MULTISAMPLE_STATE, .rasterizationSamples = 1 };
        const rlpc_vk *v = &dr->vk;
        gxv_stencil_op_state so = { (int32_t)v->stencil_fail, (int32_t)v->stencil_pass, (int32_t)v->stencil_depth_fail,
                                    (int32_t)v->stencil_compare, v->stencil_compare_mask, v->stencil_write_mask,
                                    v->stencil_reference };
        gxv_depth_stencil_state ds = { .sType = GXV_ST_PIPELINE_DEPTH_STENCIL_STATE,
                                       .depthTestEnable = v->depth_test,
                                       .depthWriteEnable = v->depth_write,
                                       .depthCompareOp = (int32_t)v->depth_compare,
                                       .stencilTestEnable = v->stencil_test,
                                       .front = so,
                                       .back = so,
                                       .maxDepthBounds = 1.0f };
        gxv_blend_attachment ba = { .blendEnable = v->blend_enable,
                                    .srcColorBlendFactor = (int32_t)v->src_color,
                                    .dstColorBlendFactor = (int32_t)v->dst_color,
                                    .colorBlendOp = (int32_t)v->color_op,
                                    .srcAlphaBlendFactor = (int32_t)v->src_alpha,
                                    .dstAlphaBlendFactor = (int32_t)v->dst_alpha,
                                    .alphaBlendOp = (int32_t)v->alpha_op,
                                    .colorWriteMask = v->write_mask };
        gxv_color_blend_state cb = { .sType = GXV_ST_PIPELINE_COLOR_BLEND_STATE,
                                     .logicOpEnable = v->logic_op_enable,
                                     .logicOp = (int32_t)v->logic_op,
                                     .attachmentCount = 1,
                                     .pAttachments = &ba };
        memcpy(cb.blendConstants, v->blend_constants, sizeof cb.blendConstants);
        int32_t dyn[2] = { GXV_DYNAMIC_VIEWPORT, GXV_DYNAMIC_SCISSOR };
        gxv_dynamic_state dy = { .sType = GXV_ST_PIPELINE_DYNAMIC_STATE, .dynamicStateCount = 2, .pDynamicStates = dyn };
        gxv_graphics_pipeline_create_info pi = { .sType = GXV_ST_GRAPHICS_PIPELINE_CREATE_INFO,
                                                 .stageCount = 2,
                                                 .pStages = st,
                                                 .pVertexInputState = &vi,
                                                 .pInputAssemblyState = &ia,
                                                 .pViewportState = &vps,
                                                 .pRasterizationState = &rs,
                                                 .pMultisampleState = &ms,
                                                 .pDepthStencilState = &ds,
                                                 .pColorBlendState = &cb,
                                                 .pDynamicState = &dy,
                                                 .layout = g->layout,
                                                 .renderPass = t->rp,
                                                 .basePipelineIndex = -1 };
        if (!ok(g->f.vkCreateGraphicsPipelines(d->device, 0, 1, &pi, NULL, &p), "vkCreateGraphicsPipelines"))
            p = 0;
    }
    if (vs)
        d->vkDestroyShaderModule(d->device, vs, NULL);
    if (fs)
        d->vkDestroyShaderModule(d->device, fs, NULL);
    if (p) {
        if (g->npipes == MAX_PIPES) {
            submit();
            for (uint32_t i = 0; i < g->npipes; i++)
                d->vkDestroyPipeline(d->device, g->pipes[i].p, NULL);
            g->npipes = 0;
        }
        g->pipes[g->npipes++] = (pipe){ key, p };
        g->stats.pipelines++;
    }
    return p;
}

static unsigned border_for(const rlpc_texture *t)
{
    if (t->faces != 1 || (t->wrap_s != 1 && t->wrap_t != 1))
        return BORDER_TRANSPARENT_BLACK;
    const uint8_t *c = t->border;
    if (c[0] == 255 && c[1] == 255 && c[2] == 255 && c[3] == 255)
        return BORDER_OPAQUE_WHITE;
    if (!c[0] && !c[1] && !c[2]) {
        if (!c[3])
            return BORDER_TRANSPARENT_BLACK;
        if (c[3] == 255)
            return BORDER_OPAQUE_BLACK;
    }
    return BORDER_CUSTOM;
}

static rlvk_handle sampler(const rlpc_texture *t, unsigned border)
{
    static const int32_t wrap[4] = { GXV_ADDRESS_CLAMP_TO_EDGE, ADDRESS_CLAMP_TO_BORDER, GXV_ADDRESS_REPEAT,
                                     GXV_ADDRESS_MIRRORED_REPEAT };
    unsigned i = (t->wrap_s & 3u) * 16u + (t->wrap_t & 3u) * 4u + (t->mag_linear ? 2u : 0u) + (t->min_linear ? 1u : 0u);
    if (t->mip_linear)
        i += 64u;
    int16_t bias = t->lod_bias < -512 || t->lod_bias > 512 ? 0 : t->lod_bias;
    uint32_t key = i | border << 7 | (uint32_t)t->min_level << 10 | (uint32_t)(uint16_t)bias << 14;
    for (uint32_t j = 0; j < g->nsamplers; j++)
        if (g->sampler_keys[j] == key)
            return g->samplers[j];
    if (g->nsamplers == sizeof g->samplers / sizeof g->samplers[0]) {
        rl_log(RL_LOG_WARN, "3ds-gpu", "texture sampler cache full within one submission");
        return 0;
    }
    rlvk_sampler_create_info si = { .sType = RLVK_ST_SAMPLER_CREATE_INFO,
                                    .magFilter = t->mag_linear ? FILTER_LINEAR : GXV_FILTER_NEAREST,
                                    .minFilter = t->min_linear ? FILTER_LINEAR : GXV_FILTER_NEAREST,
                                    .mipmapMode = t->mip_linear ? MIPMAP_LINEAR : 0,
                                    .addressModeU = wrap[t->wrap_s & 3u],
                                    .addressModeV = wrap[t->wrap_t & 3u],
                                    .addressModeW = GXV_ADDRESS_CLAMP_TO_EDGE,
                                    .mipLodBias = (float)bias / 256.0f,
                                    .maxAnisotropy = 1.0f,
                                    .minLod = (float)t->min_level,
                                    .maxLod = 16.0f,
                                    .borderColor = (int32_t)border };
    rlvk_handle handle = 0;
    if (!ok(g->f.vkCreateSampler(g->d->device, &si, NULL, &handle), "vkCreateSampler"))
        return 0;
    g->sampler_keys[g->nsamplers] = key;
    g->samplers[g->nsamplers++] = handle;
    return handle;
}

static bool tex_upload(tex *t, const uint8_t *rgba)
{
    size_t n = 0;
    for (uint32_t l = 0; l < t->levels; l++)
        n += (size_t)(t->w >> l) * (t->h >> l) * 4u;
    n *= t->faces;
    size_t at = stage_alloc(n);
    if (at == SIZE_MAX)
        return false;
    memcpy((uint8_t *)g->stage.map + at, rgba, n);
    barrier_layers(t->img, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER,
                   GXV_ACCESS_TRANSFER_WRITE, RLVK_IMAGE_LAYOUT_UNDEFINED, GXV_LAYOUT_TRANSFER_DST, t->levels, t->faces);
    for (uint32_t f = 0; f < t->faces; f++)
        for (uint32_t l = 0; l < t->levels; l++) {
            uint32_t lw = t->w >> l, lh = t->h >> l;
            rlvk_buffer_image_copy c = { .bufferOffset = at,
                                         .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, l, f, 1 },
                                         .imageExtent = { lw, lh, 1 } };
            g->d->vkCmdCopyBufferToImage(g->cmd, g->stage.buffer, t->img, GXV_LAYOUT_TRANSFER_DST, 1, &c);
            at += (size_t)lw * lh * 4u;
        }
    barrier_layers(t->img, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE,
                   GXV_STAGE_FRAGMENT_SHADER, GXV_ACCESS_SHADER_READ, GXV_LAYOUT_TRANSFER_DST, GXV_LAYOUT_SHADER_READ_ONLY,
                   t->levels, t->faces);
    return true;
}

static tex *tex_get(const rlpc_texture *m)
{
    for (uint32_t i = 0; i < g->ntex; i++)
        if (g->texs[i].id == m->id && g->texs[i].w == m->width && g->texs[i].h == m->height &&
            g->texs[i].faces == (m->faces == 6 ? 6u : 1u))
            return &g->texs[i];
    if (g->ntex == MAX_TEX) {
        submit();
        for (uint32_t i = 0; i < g->ntex; i++)
            image_free(&g->texs[i].img, &g->texs[i].mem, &g->texs[i].view);
        g->ntex = 0;
        if (!begin())
            return NULL;
    }
    tex *t = &g->texs[g->ntex];
    *t = (tex){ .id = m->id,
                .w = m->width,
                .h = m->height,
                .levels = m->levels ? m->levels : 1,
                .faces = m->faces == 6 ? 6u : 1u };
    if (!image_make_layers(t->w, t->h, t->levels, t->faces, RLVK_FORMAT_R8G8B8A8_UNORM,
                           RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT, RLVK_IMAGE_ASPECT_COLOR_BIT,
                           &t->img, &t->mem, &t->view)) {
        image_free(&t->img, &t->mem, &t->view);
        return NULL;
    }
    pass_end();
    if (!tex_upload(t, m->rgba)) {
        image_free(&t->img, &t->mem, &t->view);
        return NULL;
    }
    g->ntex++;
    g->stats.textures++;
    return t;
}

static void pass_begin(target *t)
{
    if (g->bound == t)
        return;
    pass_end();
    gxv_render_pass_begin_info rb = { .sType = GXV_ST_RENDER_PASS_BEGIN_INFO,
                                      .renderPass = t->rp,
                                      .framebuffer = t->fb,
                                      .renderArea = { 0, 0, t->key.width, t->key.height } };
    g->f.vkCmdBeginRenderPass(g->cmd, &rb, GXV_SUBPASS_CONTENTS_INLINE);
    g->bound = t;
}

static rlvk_handle compute_get(uint64_t key, const uint32_t *w, size_t n)
{
    for (uint32_t i = 0; i < g->ncomputes; i++)
        if (g->computes[i].key == key)
            return g->computes[i].p;
    const rlvk_dev *d = g->d;
    rlvk_handle m = shader(w, n), p = 0;
    if (!m)
        return 0;
    rlvk_compute_pipeline_create_info cp = {
        .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
                   .module = m,
                   .pName = "main" },
        .layout = g->layout,
        .basePipelineIndex = -1,
    };
    if (!ok(d->vkCreateComputePipelines(d->device, 0, 1, &cp, NULL, &p), "vkCreateComputePipelines"))
        p = 0;
    d->vkDestroyShaderModule(d->device, m, NULL);
    if (!p)
        return 0;
    if (g->ncomputes == MAX_COMPUTE) {
        submit();
        for (uint32_t i = 0; i < g->ncomputes; i++)
            d->vkDestroyPipeline(d->device, g->computes[i].p, NULL);
        g->ncomputes = 0;
    }
    g->computes[g->ncomputes++] = (pipe){ key, p };
    g->stats.pipelines++;
    return p;
}

static size_t geo_alloc(size_t n)
{
    size_t off = (g->geo_used + ALIGN - 1u) & ~(size_t)(ALIGN - 1u);
    if (off + n > g->geo.size)
        return SIZE_MAX;
    g->geo_used = off + n;
    return off;
}

static void mem_barrier(uint32_t src_stage, uint32_t src_access, uint32_t dst_stage, uint32_t dst_access)
{
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = src_access, .dstAccessMask = dst_access };
    g->d->vkCmdPipelineBarrier(g->cmd, src_stage, dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}

static bool dispatch(rlvk_handle pipe, uint32_t n, const rlvk_descriptor_buffer_info b[4])
{
    rlvk_descriptor_set_allocate_info ai = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = g->dpool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &g->dsl };
    rlvk_handle set = 0;
    if (!ok(g->d->vkAllocateDescriptorSets(g->d->device, &ai, &set), "vkAllocateDescriptorSets"))
        return false;
    g->sets_used++;
    static const uint32_t bind[4] = { RLPC_BIND_VERT, RLPC_BIND_GS_IN, RLPC_BIND_GS_OUT, RLPC_BIND_GS_GATHER };
    rlvk_write_descriptor_set w[4];
    for (int k = 0; k < 4; k++)
        w[k] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                            .dstSet = set,
                                            .dstBinding = bind[k],
                                            .descriptorCount = 1,
                                            .descriptorType = k ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                                : RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                            .pBufferInfo = &b[k] };
    g->d->vkUpdateDescriptorSets(g->d->device, 4, w, 0, NULL);
    g->d->vkCmdBindPipeline(g->cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    g->d->vkCmdBindDescriptorSets(g->cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, g->layout, 0, 1, &set, 0, NULL);
    uint32_t x = n < RLPC_DISPATCH_ROW ? n : RLPC_DISPATCH_ROW;
    g->d->vkCmdDispatch(g->cmd, x, (n + RLPC_DISPATCH_ROW - 1u) / RLPC_DISPATCH_ROW, 1);
    return true;
}

typedef struct geo_put {
    size_t out, uo, fo, lo, tab;
} geo_put;

/**
 * @brief The vertex pass and one geometry pass of dr over the gather table tab, recorded outside the render pass,
 * into room for out_tris triangles (zeroed first) in g->geo, with the arena data the draw after it needs. Fills
 * *at with the offsets: the triangles' in g->geo, the draw's uniforms, fragment data and tables and the gather
 * table's in g->arena. Submits first when the buffers or descriptor sets are full.
 */
static bool geo_record(const rlpc_draw *dr, const uint32_t *tab, uint32_t out_tris, geo_put *at)
{
    const rlpc_geometry *ge = dr->geometry;
    size_t rec_bytes = (size_t)dr->vertex_count * RLPC_RECORD_WORDS * 4u;
    size_t out_bytes = (size_t)out_tris * GEO_TRI_BYTES;
    size_t vbytes = (size_t)dr->vertex_count * RLPC_VERTEX_FLOATS * 4u;
    size_t tbytes = (size_t)ge->gather_words * 4u;
    size_t lbytes = dr->lut_words ? (size_t)dr->lut_words * 4u : 16u;
    rlvk_handle vp = compute_get(ge->vs_key, ge->vs, ge->vs_words);
    rlvk_handle gp = compute_get(ge->gs_key, ge->gs, ge->gs_words);
    if (vp && gp && g->ncomputes == 1)
        vp = compute_get(ge->vs_key, ge->vs, ge->vs_words);
    if (!vp || !gp || !begin())
        return false;
    size_t ro, vo, go;
    for (int tries = 0;; tries++) {
        ro = geo_alloc(rec_bytes);
        at->out = geo_alloc(out_bytes);
        vo = arena_put(dr->vertices, vbytes);
        go = arena_put(ge->uniforms, (size_t)ge->uniform_words * 4u);
        at->tab = arena_put(tab, tbytes);
        at->uo = arena_put(dr->vert_uniforms, (size_t)dr->vert_uniform_words * 4u);
        at->fo = arena_put(dr->frag_data, (size_t)dr->frag_data_words * 4u);
        at->lo = arena_put(dr->luts, lbytes);
        if (ro != SIZE_MAX && at->out != SIZE_MAX && vo != SIZE_MAX && go != SIZE_MAX && at->tab != SIZE_MAX &&
            at->uo != SIZE_MAX && at->fo != SIZE_MAX && at->lo != SIZE_MAX && g->sets_used + 3 <= SETS)
            break;
        if (tries || !submit() || !begin())
            return false;
    }
    pass_end();
    const uint32_t cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    g->d->vkCmdFillBuffer(g->cmd, g->geo.buffer, at->out, out_bytes, 0);
    mem_barrier(RLVK_PIPELINE_STAGE_TRANSFER_BIT | STAGE_VERTEX_INPUT, GXV_ACCESS_TRANSFER_WRITE, cs,
                RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT);
    rlvk_descriptor_buffer_info b1[4] = {
        { g->arena.buffer, at->uo, (size_t)dr->vert_uniform_words * 4u },
        { g->arena.buffer, vo, vbytes },
        { g->geo.buffer, ro, rec_bytes },
        { g->arena.buffer, at->tab, tbytes },
    };
    if (!dispatch(vp, dr->vertex_count, b1))
        return false;
    mem_barrier(cs, RLVK_ACCESS_SHADER_WRITE_BIT, cs, RLVK_ACCESS_SHADER_READ_BIT);
    rlvk_descriptor_buffer_info b2[4] = {
        { g->arena.buffer, go, (size_t)ge->uniform_words * 4u },
        { g->geo.buffer, ro, rec_bytes },
        { g->geo.buffer, at->out, out_bytes },
        { g->arena.buffer, at->tab, tbytes },
    };
    if (!dispatch(gp, ge->invocations, b2))
        return false;
    g->stats.geometry++;
    return true;
}

/**
 * @brief Records dr's draw into t with pipeline p: vcount vertices from vbuf at voff, the uniforms, fragment data
 * and tables at uo, fo and lo in g->arena.
 */
static bool draw_record(const rlpc_draw *dr, target *t, rlvk_handle p, tex *const tx[3], rlvk_handle vbuf,
                        size_t voff, uint32_t vcount, const geo_put *at)
{
    const rlpc_target *k = &dr->target;
    rlvk_descriptor_set_allocate_info ai = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = g->dpool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &g->dsl };
    rlvk_handle set = 0;
    if (!ok(g->d->vkAllocateDescriptorSets(g->d->device, &ai, &set), "vkAllocateDescriptorSets"))
        return false;
    g->sets_used++;
    rlvk_descriptor_buffer_info bufs[3] = {
        { g->arena.buffer, at->fo, (size_t)dr->frag_data_words * 4u },
        { g->arena.buffer, at->lo, dr->lut_words ? (size_t)dr->lut_words * 4u : 16u },
        { g->arena.buffer, at->uo, (size_t)dr->vert_uniform_words * 4u },
    };
    rlvk_descriptor_image_info imgs[6];
    for (int n = 0; n < 3; n++) {
        tex *x = tx[n] ? tx[n] : &g->dummy;
        unsigned border = border_for(&dr->tex[n]);
        bool custom = tx[n] && border == BORDER_CUSTOM;
        rlvk_handle smp = tx[n] ? sampler(&dr->tex[n], custom ? BORDER_TRANSPARENT_BLACK : border) : g->samplers[0];
        rlvk_handle white = custom ? sampler(&dr->tex[n], BORDER_OPAQUE_WHITE) : g->samplers[0];
        if (!smp || !white)
            return false;
        imgs[n] = (rlvk_descriptor_image_info){ smp, x->view, GXV_LAYOUT_SHADER_READ_ONLY };
        imgs[3 + n] = (rlvk_descriptor_image_info){ white, custom ? x->view : g->dummy.view, GXV_LAYOUT_SHADER_READ_ONLY };
    }
    rlvk_write_descriptor_set w[9] = {
        { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RLPC_BIND_FRAG, .descriptorCount = 1,
          .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bufs[0] },
        { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RLPC_BIND_LUT, .descriptorCount = 1,
          .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bufs[1] },
        { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RLPC_BIND_VERT, .descriptorCount = 1,
          .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bufs[2] },
    };
    for (uint32_t n = 0; n < 6; n++)
        w[3 + n] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                                .dstSet = set,
                                                .dstBinding = n < 3 ? RLPC_BIND_TEX + n : RLPC_BIND_BORDER + n - 3,
                                                .descriptorCount = 1,
                                                .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                .pImageInfo = &imgs[n] };
    g->d->vkUpdateDescriptorSets(g->d->device, 9, w, 0, NULL);
    pass_begin(t);
    g->d->vkCmdBindPipeline(g->cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, p);
    g->d->vkCmdBindDescriptorSets(g->cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, g->layout, 0, 1, &set, 0, NULL);
    rlvk_size off = voff;
    g->f.vkCmdBindVertexBuffers(g->cmd, 0, 1, &vbuf, &off);
    gxv_viewport vp = { dr->viewport[0], dr->viewport[1], dr->viewport[2], dr->viewport[3], 0.0f, 1.0f };
    if (vp.width <= 0.0f || vp.height <= 0.0f)
        return true;
    g->f.vkCmdSetViewport(g->cmd, 0, 1, &vp);
    uint32_t x0 = dr->scissor[0] < k->width ? dr->scissor[0] : k->width;
    uint32_t y0 = dr->scissor[1] < k->height ? dr->scissor[1] : k->height;
    uint32_t x1 = dr->scissor[2] < k->width ? dr->scissor[2] : k->width;
    uint32_t y1 = dr->scissor[3] < k->height ? dr->scissor[3] : k->height;
    gxv_rect2d sc = { (int32_t)x0, (int32_t)y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
    g->f.vkCmdSetScissor(g->cmd, 0, 1, &sc);
    g->f.vkCmdDraw(g->cmd, vcount, 1, 0, 0);
    if (dr->vk.write_mask)
        t->color_dirty = true;
    if (dr->vk.depth_write || (dr->vk.stencil_test && dr->vk.stencil_write_mask))
        t->depth_dirty = true;
    g->stats.draws++;
    g->stats.triangles += vcount / 3u;
    return true;
}

/**
 * @brief The places of a counting pass's table: runs it, then sets each invocation's place to the primitives the
 * invocations before it emitted and the table to a placing pass. Returns the triangles in all, or UINT64_MAX.
 */
static uint64_t geo_count(const rlpc_draw *dr, uint32_t *tab)
{
    uint32_t n = dr->geometry->invocations;
    geo_put at;
    for (uint32_t i = 0; i < n; i++)
        tab[2u + n + i] = RLPC_GS_ABORTED;
    if (!geo_record(dr, tab, 1, &at))
        return UINT64_MAX;
    mem_barrier(RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_ACCESS_SHADER_WRITE_BIT, GXV_STAGE_HOST,
                GXV_ACCESS_HOST_READ);
    if (!submit() || !ok(rl_vkdev_read_begin(g->d, &g->arena), "readback"))
        return UINT64_MAX;
    uint32_t counts[256];
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i += 256) {
        uint32_t m = n - i < 256u ? n - i : 256u;
        memcpy(counts, (const uint8_t *)g->arena.map + at.tab + (2u + (size_t)n + i) * 4u, (size_t)m * 4u);
        for (uint32_t j = 0; j < m; j++) {
            if (counts[j] == RLPC_GS_ABORTED || counts[j] == RLPC_GS_STEP_LIMIT) {
                rl_vkdev_read_end();
                rl_log(RL_LOG_WARN, "3ds-gpu", "geometry shader %s at invocation %u",
                       counts[j] == RLPC_GS_STEP_LIMIT ? "step limit" : "aborted before END", i + j);
                return UINT64_MAX;
            }
            tab[2u + n + i + j] = (uint32_t)sum;
            sum += counts[j];
        }
    }
    rl_vkdev_read_end();
    tab[1] = RLPC_GS_PLACED_PASS;
    return sum > UINT32_MAX ? UINT64_MAX : sum;
}

/**
 * @brief dr's geometry stage and draw: counts first when the table asks, then runs the placing pass and draws once
 * per window of the triangles g->geo can hold, in emission order. False when it stopped.
 */
static bool geometry_draw(const rlpc_draw *dr, target *t, rlvk_handle p, tex *const tx[3])
{
    const rlpc_geometry *ge = dr->geometry;
    uint32_t n = ge->invocations;
    size_t rec_bytes = (size_t)dr->vertex_count * RLPC_RECORD_WORDS * 4u;
    if (!n || ge->gather_words < 3u + 2u * (size_t)n || rec_bytes + 3u * ALIGN + GEO_TRI_BYTES > g->geo.size)
        return false;
    uint64_t room = (g->geo.size - rec_bytes - 2u * ALIGN) / GEO_TRI_BYTES;
    uint32_t *tab = malloc((size_t)ge->gather_words * 4u);
    uint32_t *places = malloc((size_t)n * 4u);
    bool done = false;
    if (!tab || !places)
        goto out;
    memcpy(tab, ge->gather, (size_t)ge->gather_words * 4u);
    uint64_t total = tab[2u + 2u * n];
    if (tab[1] == RLPC_GS_COUNT_PASS && (total = geo_count(dr, tab)) == UINT64_MAX)
        goto out;
    memcpy(places, tab + 2u + n, (size_t)n * 4u);
    for (uint64_t s = 0; s < total; s += room) {
        uint32_t w = (uint32_t)(total - s < room ? total - s : room);
        for (uint32_t i = 0; i < n; i++)
            tab[2u + n + i] = places[i] - (uint32_t)s;
        tab[2u + 2u * n] = w;
        geo_put at;
        if (!geo_record(dr, tab, w, &at))
            goto out;
        mem_barrier(RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_ACCESS_SHADER_WRITE_BIT, STAGE_VERTEX_INPUT,
                    ACCESS_VERTEX_ATTRIBUTE_READ);
        if ((!t->loaded && !target_load(t)) || !draw_record(dr, t, p, tx, g->geo.buffer, at.out, 3u * w, &at))
            goto out;
    }
    done = true;
out:
    free(places);
    free(tab);
    return done;
}

static void on_draw(void *user, const rlpc_draw *dr)
{
    (void)user;
    if (!dr->vertex_count || !begin())
        return;
    if (!shader_clip_distance) {
        for (size_t i = 5; i + 1 < dr->vs_words && dr->vs[i] == 0x00020011u; i += 2) {
            if (dr->vs[i + 1] == 32u) {
                rl_log(RL_LOG_WARN, "3ds-gpu", "draw not made: the user clipping plane is not supported by this GPU");
                g->stats.stops++;
                return;
            }
        }
    }
    if (dr->vk.logic_op_enable && !g->d->has_logic_op) {
        rl_log(RL_LOG_WARN, "3ds-gpu", "draw not made: Vulkan logic op %u requires logicOp", dr->vk.logic_op);
        g->stats.stops++;
        return;
    }
    const rlpc_target *k = &dr->target;
    if (!k->width || !k->height || k->width % 8u || k->height % 8u || !g_api->format_bytes(k->color_format, 0)) {
        rl_log(RL_LOG_WARN, "3ds-gpu", "draw skipped: render target %ux%u format %u", k->width, k->height,
               k->color_format);
        g->stats.stops++;
        return;
    }
    rlpc_target key = *k;
    if (!g_api->format_bytes(key.depth_format, 1))
        key.depth_format = RLPC_D24S8;
    target *t = target_get(&key);
    if (!t)
        return;
    if (t->color_dirty && dr->vk.blend_enable && t->color_format == RLVK_FORMAT_R8G8B8A8_UNORM &&
        g_api->format_bytes(key.color_format, 0) == 2 && (!submit() || !begin())) {
        rl_log(RL_LOG_ERROR, "3ds-gpu", "cannot resolve packed colour before blending");
        g->stats.stops++;
        return;
    }
    tex *tx[3] = { NULL, NULL, NULL };
    for (int n = 0; n < 3; n++)
        if (dr->tex[n].used && !(tx[n] = tex_get(&dr->tex[n])))
            return;
    if (!t->loaded) {
        pass_end();
        if (!target_load(t))
            return;
    }
    rlvk_handle p = pipe_get(dr, t);
    if (!p)
        return;
    if (dr->geometry) {
        if (!geometry_draw(dr, t, p, tx)) {
            rl_log(RL_LOG_WARN, "3ds-gpu", "geometry stage stopped: %u invocations, %u records",
                   dr->geometry->invocations, dr->vertex_count);
            g->stats.stops++;
        }
        return;
    }
    size_t vbytes = (size_t)dr->vertex_count * RLPC_VERTEX_FLOATS * 4u;
    size_t lbytes = dr->lut_words ? (size_t)dr->lut_words * 4u : 16u;
    geo_put at;
    size_t vo = arena_put(dr->vertices, vbytes);
    at.uo = arena_put(dr->vert_uniforms, (size_t)dr->vert_uniform_words * 4u);
    at.fo = arena_put(dr->frag_data, (size_t)dr->frag_data_words * 4u);
    at.lo = arena_put(dr->luts, lbytes);
    if (vo == SIZE_MAX || at.uo == SIZE_MAX || at.fo == SIZE_MAX || at.lo == SIZE_MAX || g->sets_used == SETS) {
        submit();
        if (!begin() || !(t = target_get(&key)) || !target_load(t))
            return;
        vo = arena_put(dr->vertices, vbytes);
        at.uo = arena_put(dr->vert_uniforms, (size_t)dr->vert_uniform_words * 4u);
        at.fo = arena_put(dr->frag_data, (size_t)dr->frag_data_words * 4u);
        at.lo = arena_put(dr->luts, lbytes);
        if (vo == SIZE_MAX || at.uo == SIZE_MAX || at.fo == SIZE_MAX || at.lo == SIZE_MAX)
            return;
    }
    if (!draw_record(dr, t, p, tx, g->arena.buffer, vo, dr->vertex_count, &at))
        g->stats.stops++;
}

/** @brief Publish render targets before the command processor reads later texture or framebuffer data. */
static void on_flush(void *user)
{
    (void)user;
    if (!submit()) {
        rl_log(RL_LOG_ERROR, "3ds-gpu", "framebuffer flush failed");
        g->stats.stops++;
    }
}

static void on_stop(void *user, const char *why)
{
    (void)user;
    g->stats.stops++;
    static uint32_t logged;
    if (logged < 32) {
        logged++;
        rl_log(RL_LOG_WARN, "3ds-gpu", "draw not made: %s", why);
    }
}

static void on_unmodeled_writes(void *user, const char *summary)
{
    (void)user;
    rl_log(RL_LOG_WARN, "3ds-gpu", "PICA register writes had no modeled effect: %s.", summary);
}

static bool on_irq_request(void *user, uint16_t word, uint32_t value, uint32_t mask)
{
    (void)user;
    bool stop = false;
    if (ctr_gsp_pica_request(word, value, mask, &stop)) {
        if (!submit())
            g->stats.stops++;
        ctr_gsp_irq(CTR_IRQ_P3D);
    }
    return stop;
}

static void on_list(const ctr_gsp_cmdlist *l, void *user)
{
    (void)user;
    if (!g || g->broken || !l->size)
        return;
    uint32_t pa = ctr_gsp_to_phys(l->addr);
    const uint8_t *p = pa ? guest_read(NULL, pa, l->size) : NULL;
    if (!p) {
        rl_log(RL_LOG_WARN, "3ds-gpu", "command list 0x%08x of %u bytes is not mapped", l->addr, l->size);
        return;
    }
    size_t n = l->size / 4u;
    uint32_t *words = malloc(n * sizeof *words);
    if (!words)
        return;
    memcpy(words, p, n * sizeof *words);
    g->stats.lists++;
    g_api->run(g->cp, words, n);
    ctr_gsp_pica_list_executed();
    free(words);
    submit();
}

static bool setup(void)
{
    const rlvk_dev *d = g->d;
#define PC_LOAD(name, ret, args)                                                                                      \
    {                                                                                                                 \
        void *fp = d->vkGetDeviceProcAddr(d->device, #name);                                                          \
        if (!fp)                                                                                                      \
            return false;                                                                                             \
        memcpy(&g->f.name, &fp, sizeof fp);                                                                           \
    }
    GXV_FNS(PC_LOAD)
#undef PC_LOAD
    typedef void(RLVK_CALL * fmt_fn)(rlvk_handle, int32_t, uint32_t *);
    g->format_props = (fmt_fn)d->gipa(d->instance, "vkGetPhysicalDeviceFormatProperties");
    rlvk_descriptor_set_layout_binding b[] = {
        { RLPC_BIND_FRAG, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_TEX, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_TEX + 1, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_TEX + 2, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_LUT, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_VERT, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
          GXV_SHADER_STAGE_VERTEX | RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { RLPC_BIND_GS_IN, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { RLPC_BIND_GS_OUT, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { RLPC_BIND_GS_GATHER, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { RLPC_BIND_BORDER, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_BORDER + 1, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
        { RLPC_BIND_BORDER + 2, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, GXV_SHADER_STAGE_FRAGMENT, NULL },
    };
    rlvk_descriptor_set_layout_create_info li = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                  .bindingCount = sizeof b / sizeof b[0],
                                                  .pBindings = b };
    if (!ok(d->vkCreateDescriptorSetLayout(d->device, &li, NULL, &g->dsl), "vkCreateDescriptorSetLayout"))
        return false;
    rlvk_pipeline_layout_create_info pli = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                             .setLayoutCount = 1,
                                             .pSetLayouts = &g->dsl };
    if (!ok(d->vkCreatePipelineLayout(d->device, &pli, NULL, &g->layout), "vkCreatePipelineLayout"))
        return false;
    rlvk_descriptor_pool_size ps[3] = {
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * SETS },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * SETS },
        { RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6 * SETS },
    };
    rlvk_descriptor_pool_create_info dpi = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = SETS,
                                             .poolSizeCount = 3,
                                             .pPoolSizes = ps };
    if (!ok(d->vkCreateDescriptorPool(d->device, &dpi, NULL, &g->dpool), "vkCreateDescriptorPool"))
        return false;
    rlvk_command_pool_create_info cpi = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO,
                                          .flags = RLVK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = d->family };
    if (!ok(d->vkCreateCommandPool(d->device, &cpi, NULL, &g->cpool), "vkCreateCommandPool"))
        return false;
    rlvk_command_buffer_allocate_info cai = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
                                              .commandPool = g->cpool,
                                              .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                              .commandBufferCount = 1 };
    if (!ok(d->vkAllocateCommandBuffers(d->device, &cai, &g->cmd), "vkAllocateCommandBuffers"))
        return false;
    rlvk_fence_create_info fci = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (!ok(d->vkCreateFence(d->device, &fci, NULL, &g->fence), "vkCreateFence"))
        return false;
    if (!rl_vkdev_buf_make(d, &g->arena, ARENA,
                           GXV_BUFFER_USAGE_VERTEX_BUFFER | RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                               RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                           true, false) ||
        !rl_vkdev_buf_make(d, &g->stage, STAGE, RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false) ||
        !rl_vkdev_buf_make(d, &g->geo, GEO,
                           GXV_BUFFER_USAGE_VERTEX_BUFFER | RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                               RLVK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           false, false) ||
        !rl_vkdev_buf_make(d, &g->rb, STAGE, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        return false;
    g->dummy = (tex){ .w = 8, .h = 8, .levels = 1, .faces = 1 };
    if (!image_make(8, 8, 1, RLVK_FORMAT_R8G8B8A8_UNORM, RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT,
                    RLVK_IMAGE_ASPECT_COLOR_BIT, &g->dummy.img, &g->dummy.mem, &g->dummy.view))
        return false;
    rlpc_texture none = { 0 };
    if (!sampler(&none, BORDER_TRANSPARENT_BLACK) || !begin())
        return false;
    static const uint8_t zero[8 * 8 * 4];
    if (!tex_upload(&g->dummy, zero))
        return false;
    return submit();
}

void ctr_pica_start(void)
{
    if (!g_api || g)
        return;
    const rlvk_dev *d = rl_vkdev();
    if (!d || rl_vkdev_lost()) {
        rl_log(RL_LOG_WARN, "3ds-gpu", "no Vulkan device: command lists are recorded, not drawn");
        return;
    }
    g = calloc(1, sizeof *g);
    if (!g)
        return;
    g->d = d;
    rlpc_sink sink = { .user = g, .draw = on_draw, .flush = on_flush, .stop = on_stop,
                       .unmodeled_writes = on_unmodeled_writes, .irq_request = on_irq_request };
    if (!setup() || !(g->cp = g_api->create(guest_read, NULL, &sink))) {
        rl_log(RL_LOG_ERROR, "3ds-gpu", "the PICA200 renderer did not start on %s", d->name);
        ctr_pica_stop();
        return;
    }
    ctr_gsp_set_cmdlist_hook(on_list, NULL);
    rl_log(RL_LOG_INFO, "3ds-gpu", "PICA200 renderer up on %s", d->name);
}

void ctr_pica_get_stats(ctr_pica_stats *s)
{
    if (g)
        *s = g->stats;
    else
        memset(s, 0, sizeof *s);
}

void ctr_pica_stop(void)
{
    if (!g)
        return;
    ctr_gsp_set_cmdlist_hook(NULL, NULL);
    const rlvk_dev *d = g->d;
    rl_log(RL_LOG_INFO, "3ds-gpu", "%llu lists, %llu draws, %llu triangles, %llu not drawn, %llu pipelines",
           (unsigned long long)g->stats.lists, (unsigned long long)g->stats.draws,
           (unsigned long long)g->stats.triangles, (unsigned long long)g->stats.stops,
           (unsigned long long)g->stats.pipelines);
    if (!rl_vkdev_lost())
        rl_vkdev_wait_idle(d);
    if (g->cp)
        g_api->destroy(g->cp);
    for (uint32_t i = 0; i < g->ntargets; i++)
        target_free(&g->targets[i]);
    for (uint32_t i = 0; i < g->npipes; i++)
        d->vkDestroyPipeline(d->device, g->pipes[i].p, NULL);
    for (uint32_t i = 0; i < g->ncomputes; i++)
        d->vkDestroyPipeline(d->device, g->computes[i].p, NULL);
    for (uint32_t i = 0; i < g->ntex; i++)
        image_free(&g->texs[i].img, &g->texs[i].mem, &g->texs[i].view);
    image_free(&g->dummy.img, &g->dummy.mem, &g->dummy.view);
    for (uint32_t i = 0; i < g->nsamplers; i++)
        g->f.vkDestroySampler(d->device, g->samplers[i], NULL);
    rl_vkdev_buf_free(d, &g->arena);
    rl_vkdev_buf_free(d, &g->stage);
    rl_vkdev_buf_free(d, &g->rb);
    rl_vkdev_buf_free(d, &g->geo);
    if (g->fence)
        d->vkDestroyFence(d->device, g->fence, NULL);
    if (g->cpool)
        d->vkDestroyCommandPool(d->device, g->cpool, NULL);
    if (g->dpool)
        d->vkDestroyDescriptorPool(d->device, g->dpool, NULL);
    if (g->layout)
        d->vkDestroyPipelineLayout(d->device, g->layout, NULL);
    if (g->dsl)
        d->vkDestroyDescriptorSetLayout(d->device, g->dsl, NULL);
    for (uint32_t i = 0; i < g->npasses; i++)
        g->f.vkDestroyRenderPass(d->device, g->passes[i].rp, NULL);
    free(g);
    g = NULL;
}
