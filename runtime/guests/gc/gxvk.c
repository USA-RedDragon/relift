/**
 * @file gxvk.c
 * @brief The GameCube GPU's host renderer (gxvk.h).
 *
 * One batch is two command buffers submitted together: uploads (new textures) first, then the draws. Draws record
 * into an open render pass over the EFB; vertices and register buffers go to host-visible arenas, one descriptor
 * set per draw. A copy to the XFB ends the pass, copies the rectangle to a readback buffer, clears what the copy
 * asks, submits and waits. A full arena or pool submits and waits the same way and carries on.
 *
 * GX facts used (YAGCD, libogc): BP 0x40 PE_ZMODE, 0x41 PE_CMODE0, 0x00 GEN_MODE (cull bits 14-15: 1 culls back
 * faces, 2 front faces, 3 everything, as libogc's GX_SetCullMode writes them); front faces wind clockwise on the
 * screen; the compare functions are numbered as Vulkan's; the vertex program's clip y points up, so the viewport is
 * flipped (negative height) to put EFB row 0 at the top.
 */
#include "gxvk.h"
#include "gxvk_vk.h"

#include "core.h"
#include "png.h"
#include "vkdev.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Arena sizes per batch. */
#define VTX_BYTES (8u << 20)
#define REGS_BYTES (8u << 20)
#define STAGE_BYTES (16u << 20)
#define SETS 1024u
/** @brief Storage buffer offsets are aligned to this (the largest minStorageBufferOffsetAlignment allowed). */
#define REGS_ALIGN 256u
/** @brief Texture bytes kept past which unused ones are dropped at a frame's end. */
#define TEX_KEEP_BYTES (256u << 20)
#define MAX_DUMPS 64
/** @brief Bytes of a vertex. */
#define VTX_STRIDE (RLFL_VERTEX_FLOATS * 4u)

typedef struct gx_tex {
    uint64_t id;
    uint32_t w, h, levels;
    rlvk_handle img, mem, view;
    uint64_t used;
} gx_tex;

typedef struct gx_pipe {
    uint64_t key;
    uint32_t state;
    rlvk_handle pipe;
} gx_pipe;

struct rl_gxvk {
    pthread_mutex_t lock;
    const rlvk_dev *d;
    struct {
#define GXV_FIELD(name, ret, args) ret(RLVK_CALL *name) args;
        GXV_FNS(GXV_FIELD)
#undef GXV_FIELD
    } f;
    rlvk_handle color, color_mem, color_view, depth, depth_mem, depth_view, rp, fb;
    rlvk_handle dsl, layout, dpool, cpool, cmd_up, cmd_draw, fence;
    rlvk_handle samplers[36];
    rlvk_buf vtx, regs, stage, rb;
    size_t vtx_used, regs_used, stage_used;
    /** @brief Offset of the last register buffer copied this batch, and its words (for reuse). */
    size_t last_regs_off;
    uint32_t last_regs_words;
    bool have_last_regs;
    uint32_t sets_used;
    bool recording, pass_open, up_used;
    gx_tex dummy;
    gx_tex *texs;
    size_t ntex, captex;
    size_t tex_bytes;
    gx_pipe *pipes;
    size_t npipe, cappipe;
    uint64_t batch;
    uint8_t *frame;
    uint32_t fw, fh;
    uint64_t fno;
    char dump_dir[512];
    uint64_t dumps[MAX_DUMPS];
    int ndumps;
    rl_gxvk_stats stats;
    bool warned_logic, warned_partial_clear, warned_pipe;
};

static bool ok(rlvk_result r, const char *what)
{
    if (r == RLVK_SUCCESS)
        return true;
    rl_log(RL_LOG_ERROR, "gc-gx", "%s failed (VkResult %d)", what, (int)r);
    return false;
}

static void gxvk_require_once(void) { rl_vkdev_require("gc gx renderer", RLVK_API_VERSION_1_1, RLVK_QUEUE_GRAPHICS_BIT, NULL, NULL); }

void rl_gxvk_require(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, gxvk_require_once);
}

/* ---- images ---- */

static bool image_make_levels(rl_gxvk *g, uint32_t w, uint32_t h, uint32_t levels, int32_t format, uint32_t usage,
                              uint32_t aspect, rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    const rlvk_dev *d = g->d;
    rlvk_image_create_info ii = { .sType = RLVK_ST_IMAGE_CREATE_INFO,
                                  .imageType = RLVK_IMAGE_TYPE_2D,
                                  .format = format,
                                  .extent = { w, h, 1 },
                                  .mipLevels = levels,
                                  .arrayLayers = 1,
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
    if (type < 0 || !ok(d->vkAllocateMemory(d->device, &ai, NULL, mem), "vkAllocateMemory (image)"))
        return false;
    if (!ok(d->vkBindImageMemory(d->device, *img, *mem, 0), "vkBindImageMemory"))
        return false;
    rlvk_image_view_create_info vi = { .sType = RLVK_ST_IMAGE_VIEW_CREATE_INFO,
                                       .image = *img,
                                       .viewType = RLVK_IMAGE_VIEW_TYPE_2D,
                                       .format = format,
                                       .subresourceRange = { aspect, 0, levels, 0, 1 } };
    return ok(g->f.vkCreateImageView(d->device, &vi, NULL, view), "vkCreateImageView");
}

static bool image_make(rl_gxvk *g, uint32_t w, uint32_t h, int32_t format, uint32_t usage, uint32_t aspect,
                       rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    return image_make_levels(g, w, h, 1, format, usage, aspect, img, mem, view);
}

static void image_free(rl_gxvk *g, rlvk_handle *img, rlvk_handle *mem, rlvk_handle *view)
{
    const rlvk_dev *d = g->d;
    if (*view)
        g->f.vkDestroyImageView(d->device, *view, NULL);
    if (*img)
        d->vkDestroyImage(d->device, *img, NULL);
    if (*mem)
        d->vkFreeMemory(d->device, *mem, NULL);
    *view = *img = *mem = 0;
}

static void barrier_levels(rl_gxvk *g, rlvk_handle cmd, rlvk_handle img, uint32_t aspect, uint32_t levels, int32_t from,
                           int32_t to, uint32_t src_stage, uint32_t src_access, uint32_t dst_stage, uint32_t dst_access)
{
    rlvk_image_memory_barrier b = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                    .srcAccessMask = src_access,
                                    .dstAccessMask = dst_access,
                                    .oldLayout = from,
                                    .newLayout = to,
                                    .srcQueueFamilyIndex = ~0u,
                                    .dstQueueFamilyIndex = ~0u,
                                    .image = img,
                                    .subresourceRange = { aspect, 0, levels, 0, 1 } };
    g->d->vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

static void barrier(rl_gxvk *g, rlvk_handle cmd, rlvk_handle img, uint32_t aspect, int32_t from, int32_t to,
                    uint32_t src_stage, uint32_t src_access, uint32_t dst_stage, uint32_t dst_access)
{
    barrier_levels(g, cmd, img, aspect, 1, from, to, src_stage, src_access, dst_stage, dst_access);
}

/* ---- batches ---- */

static bool begin(rl_gxvk *g)
{
    if (g->recording)
        return true;
    rlvk_command_buffer_begin_info bi = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (!ok(g->d->vkBeginCommandBuffer(g->cmd_up, &bi), "vkBeginCommandBuffer") ||
        !ok(g->d->vkBeginCommandBuffer(g->cmd_draw, &bi), "vkBeginCommandBuffer"))
        return false;
    g->recording = true;
    return true;
}

static void pass_begin(rl_gxvk *g)
{
    if (g->pass_open)
        return;
    gxv_render_pass_begin_info rb = { .sType = GXV_ST_RENDER_PASS_BEGIN_INFO,
                                      .renderPass = g->rp,
                                      .framebuffer = g->fb,
                                      .renderArea = { 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H } };
    g->f.vkCmdBeginRenderPass(g->cmd_draw, &rb, GXV_SUBPASS_CONTENTS_INLINE);
    g->pass_open = true;
}

static void pass_end(rl_gxvk *g)
{
    if (!g->pass_open)
        return;
    g->f.vkCmdEndRenderPass(g->cmd_draw);
    g->pass_open = false;
}

/** @brief Submits the batch and waits for it; the arenas and pools are free again. */
static bool flush(rl_gxvk *g)
{
    if (!g->recording)
        return true;
    const rlvk_dev *d = g->d;
    pass_end(g);
    bool good = ok(d->vkEndCommandBuffer(g->cmd_up), "vkEndCommandBuffer") &&
                ok(d->vkEndCommandBuffer(g->cmd_draw), "vkEndCommandBuffer");
    if (good) {
        rl_vkdev_buf_flush(d, &g->vtx);
        rl_vkdev_buf_flush(d, &g->regs);
        rl_vkdev_buf_flush(d, &g->stage);
        rlvk_handle cmds[2] = { g->cmd_up, g->cmd_draw };
        rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO,
                                .commandBufferCount = g->up_used ? 2 : 1,
                                .pCommandBuffers = g->up_used ? cmds : cmds + 1 };
        rl_vkdev_guest_queue_lock();
        good = ok(d->vkQueueSubmit(d->guest_queue, 1, &si, g->fence), "vkQueueSubmit");
        rl_vkdev_guest_queue_unlock();
        if (good)
            good = ok(d->vkWaitForFences(d->device, 1, &g->fence, 1, UINT64_MAX), "vkWaitForFences");
        d->vkResetFences(d->device, 1, &g->fence);
        g->stats.submits++;
    }
    d->vkResetCommandBuffer(g->cmd_up, 0);
    d->vkResetCommandBuffer(g->cmd_draw, 0);
    g->f.vkResetDescriptorPool(d->device, g->dpool, 0);
    g->recording = g->up_used = g->have_last_regs = false;
    g->vtx_used = g->regs_used = g->stage_used = 0;
    g->sets_used = 0;
    g->batch++;
    return good;
}

/* ---- textures ---- */

static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}

/** @brief Bytes of a chain of n levels of w x h RGBA8 texels, each level halved (at least 1). */
static size_t chain_bytes(uint32_t w, uint32_t h, uint32_t n)
{
    size_t b = 0;
    for (uint32_t l = 0; l < n; l++)
        b += (size_t)(w >> l ? w >> l : 1) * (h >> l ? h >> l : 1) * 4;
    return b;
}

/** @brief Uploads t's levels of RGBA8 texels (back to back) into its image through the staging arena (room checked by the caller). */
static void tex_upload(rl_gxvk *g, gx_tex *t, const uint8_t *rgba)
{
    size_t n = chain_bytes(t->w, t->h, t->levels);
    size_t off = (g->stage_used + 15) & ~(size_t)15;
    memcpy((uint8_t *)g->stage.map + off, rgba, n);
    g->stage_used = off + n;
    barrier_levels(g, g->cmd_up, t->img, RLVK_IMAGE_ASPECT_COLOR_BIT, t->levels, RLVK_IMAGE_LAYOUT_UNDEFINED,
                   GXV_LAYOUT_TRANSFER_DST, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE);
    size_t at = off;
    for (uint32_t l = 0; l < t->levels; l++) {
        uint32_t lw = t->w >> l ? t->w >> l : 1, lh = t->h >> l ? t->h >> l : 1;
        rlvk_buffer_image_copy c = { .bufferOffset = at,
                                     .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 },
                                     .imageExtent = { lw, lh, 1 } };
        g->d->vkCmdCopyBufferToImage(g->cmd_up, g->stage.buffer, t->img, GXV_LAYOUT_TRANSFER_DST, 1, &c);
        at += (size_t)lw * lh * 4;
    }
    barrier_levels(g, g->cmd_up, t->img, RLVK_IMAGE_ASPECT_COLOR_BIT, t->levels, GXV_LAYOUT_TRANSFER_DST,
                   GXV_LAYOUT_SHADER_READ_ONLY, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE, GXV_STAGE_FRAGMENT_SHADER,
                   GXV_ACCESS_SHADER_READ);
    g->up_used = true;
}

static bool tex_table_grow(rl_gxvk *g)
{
    size_t cap = g->captex ? g->captex * 2 : 256;
    gx_tex *n = calloc(cap, sizeof *n);
    if (!n)
        return false;
    for (size_t i = 0; i < g->captex; i++) {
        if (!g->texs[i].img)
            continue;
        size_t j = mix64(g->texs[i].id) & (cap - 1);
        while (n[j].img)
            j = (j + 1) & (cap - 1);
        n[j] = g->texs[i];
    }
    free(g->texs);
    g->texs = n;
    g->captex = cap;
    return true;
}

/** @brief The image of map m: cached by its id, else made and its upload recorded. NULL on failure. */
static gx_tex *tex_get(rl_gxvk *g, const rlfl_map *m)
{
    if (!m->width || !m->height || !m->rgba || m->width > 4096 || m->height > 4096)
        return &g->dummy;
    if (g->captex) {
        for (size_t j = mix64(m->id) & (g->captex - 1); g->texs[j].img; j = (j + 1) & (g->captex - 1))
            if (g->texs[j].id == m->id && g->texs[j].w == m->width && g->texs[j].h == m->height) {
                g->texs[j].used = g->batch;
                return &g->texs[j];
            }
    }
    uint32_t lv = m->levels ? m->levels : 1;
    size_t bytes = chain_bytes(m->width, m->height, lv);
    if (bytes + 16 > STAGE_BYTES)
        return &g->dummy;
    if (g->stage_used + bytes + 16 > STAGE_BYTES && !flush(g))
        return NULL;
    if (!begin(g))
        return NULL;
    if ((g->ntex + 1) * 2 > g->captex && !tex_table_grow(g))
        return NULL;
    gx_tex t = { .id = m->id, .w = m->width, .h = m->height, .levels = lv, .used = g->batch };
    if (!image_make_levels(g, t.w, t.h, lv, RLVK_FORMAT_R8G8B8A8_UNORM, RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT,
                    RLVK_IMAGE_ASPECT_COLOR_BIT, &t.img, &t.mem, &t.view)) {
        image_free(g, &t.img, &t.mem, &t.view);
        return NULL;
    }
    size_t j = mix64(m->id) & (g->captex - 1);
    while (g->texs[j].img)
        j = (j + 1) & (g->captex - 1);
    g->texs[j] = t;
    g->ntex++;
    g->tex_bytes += bytes;
    g->stats.textures++;
    tex_upload(g, &g->texs[j], m->rgba);
    return &g->texs[j];
}

/** @brief After a frame's submit: drops the textures the last batch did not use when too many bytes are kept. */
static void tex_trim(rl_gxvk *g)
{
    if (g->tex_bytes <= TEX_KEEP_BYTES)
        return;
    gx_tex *old = g->texs;
    size_t cap = g->captex;
    g->texs = NULL;
    g->captex = g->ntex = g->tex_bytes = 0;
    if (!tex_table_grow(g))
        return;
    for (size_t i = 0; i < cap; i++) {
        gx_tex *t = &old[i];
        if (!t->img)
            continue;
        if (t->used + 1 < g->batch) {
            image_free(g, &t->img, &t->mem, &t->view);
            continue;
        }
        if ((g->ntex + 1) * 2 > g->captex)
            tex_table_grow(g);
        size_t j = mix64(t->id) & (g->captex - 1);
        while (g->texs[j].img)
            j = (j + 1) & (g->captex - 1);
        g->texs[j] = *t;
        g->ntex++;
        g->tex_bytes += chain_bytes(t->w, t->h, t->levels);
    }
    free(old);
}

static rlvk_handle sampler(rl_gxvk *g, const rlfl_map *m)
{
    static const int32_t wrap[3] = { GXV_ADDRESS_CLAMP_TO_EDGE, GXV_ADDRESS_REPEAT, GXV_ADDRESS_MIRRORED_REPEAT };
    unsigned s = m->wrap_s < 3 ? m->wrap_s : 0, t = m->wrap_t < 3 ? m->wrap_t : 0;
    unsigned i = s * 12 + t * 4 + (m->mag_linear ? 2u : 0u) + (m->min_linear ? 1u : 0u);
    if (g->samplers[i])
        return g->samplers[i];
    rlvk_sampler_create_info si = { .sType = RLVK_ST_SAMPLER_CREATE_INFO,
                                    .magFilter = m->mag_linear ? GXV_FILTER_LINEAR : GXV_FILTER_NEAREST,
                                    .minFilter = m->min_linear ? GXV_FILTER_LINEAR : GXV_FILTER_NEAREST,
                                    .addressModeU = wrap[s],
                                    .addressModeV = wrap[t],
                                    .addressModeW = GXV_ADDRESS_CLAMP_TO_EDGE,
                                    .maxAnisotropy = 1.0f,
                                    .maxLod = 0.25f };
    if (!ok(g->f.vkCreateSampler(g->d->device, &si, NULL, &g->samplers[i]), "vkCreateSampler"))
        g->samplers[i] = 0;
    return g->samplers[i];
}

/* ---- pipelines ---- */

/** @brief The BP word n of a draw's register buffer (0 when the buffer is short). */
static uint32_t bp(const rlfl_draw *d, uint32_t n)
{
    uint32_t w = 0x1100 + n;
    return d->regs && w < d->regs_words ? d->regs[w] : 0;
}

/** @brief The fixed-function state a pipeline bakes, from the BP words. */
static uint32_t draw_state(const rlfl_draw *d)
{
    uint32_t z = bp(d, 0x40) & 0x1F;
    uint32_t cm = bp(d, 0x41) & 0xFFFF;
    uint32_t cull = d->prim == RLFL_TRIANGLES ? (bp(d, 0x00) >> 14) & 3 : 0;
    uint32_t has_alpha = (bp(d, 0x43) & 7) == 1; /* RGBA6_Z24: the only format with destination alpha */
    return z | cm << 5 | cull << 21 | ((uint32_t)d->prim & 3) << 23 | has_alpha << 25;
}

static int32_t blend_src(uint32_t f, bool alpha)
{
    static const int32_t c[8] = { GXV_BLEND_ZERO, GXV_BLEND_ONE, GXV_BLEND_DST_COLOR, GXV_BLEND_ONE_MINUS_DST_COLOR,
                                  GXV_BLEND_SRC_ALPHA, GXV_BLEND_ONE_MINUS_SRC_ALPHA, GXV_BLEND_DST_ALPHA,
                                  GXV_BLEND_ONE_MINUS_DST_ALPHA };
    static const int32_t a[8] = { GXV_BLEND_ZERO, GXV_BLEND_ONE, GXV_BLEND_DST_ALPHA, GXV_BLEND_ONE_MINUS_DST_ALPHA,
                                  GXV_BLEND_SRC_ALPHA, GXV_BLEND_ONE_MINUS_SRC_ALPHA, GXV_BLEND_DST_ALPHA,
                                  GXV_BLEND_ONE_MINUS_DST_ALPHA };
    return (alpha ? a : c)[f & 7];
}

static int32_t blend_dst(uint32_t f, bool alpha)
{
    static const int32_t c[8] = { GXV_BLEND_ZERO, GXV_BLEND_ONE, GXV_BLEND_SRC_COLOR, GXV_BLEND_ONE_MINUS_SRC_COLOR,
                                  GXV_BLEND_SRC_ALPHA, GXV_BLEND_ONE_MINUS_SRC_ALPHA, GXV_BLEND_DST_ALPHA,
                                  GXV_BLEND_ONE_MINUS_DST_ALPHA };
    static const int32_t a[8] = { GXV_BLEND_ZERO, GXV_BLEND_ONE, GXV_BLEND_SRC_ALPHA, GXV_BLEND_ONE_MINUS_SRC_ALPHA,
                                  GXV_BLEND_SRC_ALPHA, GXV_BLEND_ONE_MINUS_SRC_ALPHA, GXV_BLEND_DST_ALPHA,
                                  GXV_BLEND_ONE_MINUS_DST_ALPHA };
    return (alpha ? a : c)[f & 7];
}

static rlvk_handle shader(rl_gxvk *g, const uint32_t *words, size_t n)
{
    rlvk_shader_module_create_info si = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4, .pCode = words };
    rlvk_handle m = 0;
    if (!words || !n || !ok(g->d->vkCreateShaderModule(g->d->device, &si, NULL, &m), "vkCreateShaderModule"))
        return 0;
    return m;
}

static rlvk_handle pipe_make(rl_gxvk *g, const rlfl_draw *dr, uint32_t state)
{
    static const uint32_t loc_off[13] = { 0, 3, 6, 10, 14, 16, 18, 20, 22, 24, 26, 28, 30 };
    static const uint32_t loc_size[13] = { 3, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1 };
    static const int32_t fmt[5] = { 0, GXV_FORMAT_R32_SFLOAT, GXV_FORMAT_R32G32_SFLOAT, GXV_FORMAT_R32G32B32_SFLOAT,
                                    GXV_FORMAT_R32G32B32A32_SFLOAT };
    static const int32_t topo[3] = { GXV_TOPOLOGY_TRIANGLE_LIST, GXV_TOPOLOGY_LINE_LIST, GXV_TOPOLOGY_POINT_LIST };
    static const uint32_t cull[4] = { GXV_CULL_NONE, GXV_CULL_BACK, GXV_CULL_FRONT, GXV_CULL_FRONT_AND_BACK };
    const rlvk_dev *d = g->d;
    rlvk_handle vs = shader(g, dr->vert, dr->vert_words), fs = shader(g, dr->frag, dr->frag_words), p = 0;
    if (vs && fs) {
        gxv_stage st[2] = {
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_VERTEX, .module = vs,
              .pName = "main" },
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_FRAGMENT, .module = fs,
              .pName = "main" },
        };
        gxv_vertex_binding vb = { 0, VTX_STRIDE, 0 };
        gxv_vertex_attribute va[13];
        for (uint32_t i = 0; i < 13; i++)
            va[i] = (gxv_vertex_attribute){ i, 0, fmt[loc_size[i]], loc_off[i] * 4 };
        gxv_vertex_input_state vi = { .sType = GXV_ST_PIPELINE_VERTEX_INPUT_STATE,
                                      .vertexBindingDescriptionCount = 1,
                                      .pVertexBindingDescriptions = &vb,
                                      .vertexAttributeDescriptionCount = 13,
                                      .pVertexAttributeDescriptions = va };
        uint32_t prim = (state >> 23) & 3;
        gxv_input_assembly_state ia = { .sType = GXV_ST_PIPELINE_INPUT_ASSEMBLY_STATE, .topology = topo[prim < 3 ? prim : 0] };
        gxv_viewport_state vps = { .sType = GXV_ST_PIPELINE_VIEWPORT_STATE, .viewportCount = 1, .scissorCount = 1 };
        gxv_rasterization_state rs = { .sType = GXV_ST_PIPELINE_RASTERIZATION_STATE,
                                       .cullMode = cull[(state >> 21) & 3],
                                       .frontFace = GXV_FRONT_FACE_CLOCKWISE,
                                       .lineWidth = 1.0f };
        gxv_multisample_state ms = { .sType = GXV_ST_PIPELINE_MULTISAMPLE_STATE, .rasterizationSamples = 1 };
        uint32_t z = state & 0x1F;
        gxv_depth_stencil_state ds = { .sType = GXV_ST_PIPELINE_DEPTH_STENCIL_STATE,
                                       .depthTestEnable = z & 1,
                                       .depthWriteEnable = (z & 1) && (z >> 4 & 1),
                                       .depthCompareOp = (int32_t)(z >> 1 & 7),
                                       .maxDepthBounds = 1.0f };
        uint32_t cm = state >> 5 & 0xFFFF;
        bool sub = cm >> 11 & 1;
        gxv_blend_attachment ba = { .blendEnable = (cm & 1) || sub,
                                    .colorWriteMask = ((cm >> 3 & 1) ? 7u : 0u) | ((cm >> 4 & 1) ? 8u : 0u) };
        if (sub) {
            ba.srcColorBlendFactor = ba.dstColorBlendFactor = GXV_BLEND_ONE;
            ba.srcAlphaBlendFactor = ba.dstAlphaBlendFactor = GXV_BLEND_ONE;
            ba.colorBlendOp = ba.alphaBlendOp = GXV_BLEND_OP_REVERSE_SUBTRACT;
        } else {
            uint32_t sf = cm >> 8 & 7, df = cm >> 5 & 7;
            ba.srcColorBlendFactor = blend_src(sf, false);
            ba.dstColorBlendFactor = blend_dst(df, false);
            ba.srcAlphaBlendFactor = blend_src(sf, true);
            ba.dstAlphaBlendFactor = blend_dst(df, true);
            ba.colorBlendOp = ba.alphaBlendOp = GXV_BLEND_OP_ADD;
            if (!(state >> 25 & 1)) {
                /* No destination alpha in RGB8_Z24: the framebuffer's alpha reads as 1. */
                int32_t *f[4] = { &ba.srcColorBlendFactor, &ba.dstColorBlendFactor, &ba.srcAlphaBlendFactor,
                                  &ba.dstAlphaBlendFactor };
                for (int k = 0; k < 4; k++) {
                    if (*f[k] == GXV_BLEND_DST_ALPHA)
                        *f[k] = GXV_BLEND_ONE;
                    else if (*f[k] == GXV_BLEND_ONE_MINUS_DST_ALPHA)
                        *f[k] = GXV_BLEND_ZERO;
                }
            }
        }
        bool logic = (cm >> 1 & 1) && !ba.blendEnable;
        if (logic && !d->has_logic_op && !g->warned_logic) {
            g->warned_logic = true;
            rl_log(RL_LOG_WARN, "gc-gx", "PE logic op %u needs the logicOp feature, which the device lacks; drawing as copy", cm >> 12 & 15);
        }
        /* GX's logic op numbers (BP 0x41 bits 12-15) are Vulkan's VkLogicOp order. */
        gxv_color_blend_state cb = { .sType = GXV_ST_PIPELINE_COLOR_BLEND_STATE,
                                     .logicOpEnable = logic && d->has_logic_op,
                                     .logicOp = (int32_t)(cm >> 12 & 15),
                                     .attachmentCount = 1,
                                     .pAttachments = &ba };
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
                                                 .renderPass = g->rp,
                                                 .basePipelineIndex = -1 };
        if (!ok(g->f.vkCreateGraphicsPipelines(d->device, 0, 1, &pi, NULL, &p), "vkCreateGraphicsPipelines"))
            p = 0;
    }
    if (vs)
        d->vkDestroyShaderModule(d->device, vs, NULL);
    if (fs)
        d->vkDestroyShaderModule(d->device, fs, NULL);
    return p;
}

static rlvk_handle pipe_get(rl_gxvk *g, const rlfl_draw *dr)
{
    uint32_t state = draw_state(dr);
    uint64_t h = mix64(dr->key ^ (uint64_t)state * 0x9e3779b97f4a7c15ull);
    if (g->cappipe)
        for (size_t j = h & (g->cappipe - 1); g->pipes[j].pipe; j = (j + 1) & (g->cappipe - 1))
            if (g->pipes[j].key == dr->key && g->pipes[j].state == state)
                return g->pipes[j].pipe;
    if ((g->npipe + 1) * 2 > g->cappipe) {
        size_t cap = g->cappipe ? g->cappipe * 2 : 256;
        gx_pipe *n = calloc(cap, sizeof *n);
        if (!n)
            return 0;
        for (size_t i = 0; i < g->cappipe; i++) {
            if (!g->pipes[i].pipe)
                continue;
            size_t j = mix64(g->pipes[i].key ^ (uint64_t)g->pipes[i].state * 0x9e3779b97f4a7c15ull) & (cap - 1);
            while (n[j].pipe)
                j = (j + 1) & (cap - 1);
            n[j] = g->pipes[i];
        }
        free(g->pipes);
        g->pipes = n;
        g->cappipe = cap;
    }
    rlvk_handle p = pipe_make(g, dr, state);
    if (!p)
        return 0;
    size_t j = h & (g->cappipe - 1);
    while (g->pipes[j].pipe)
        j = (j + 1) & (g->cappipe - 1);
    g->pipes[j] = (gx_pipe){ dr->key, state, p };
    g->npipe++;
    g->stats.pipelines++;
    return p;
}

/* ---- draws ---- */

static void draw_locked(rl_gxvk *g, const rlfl_draw *dr)
{
    const rlvk_dev *d = g->d;
    if (!dr->vertex_count || !dr->vertices || !dr->regs || !dr->regs_words)
        return;
    int32_t sx0 = (int32_t)(dr->scissor[0] < RL_GXVK_EFB_W ? dr->scissor[0] : RL_GXVK_EFB_W);
    int32_t sy0 = (int32_t)(dr->scissor[1] < RL_GXVK_EFB_H ? dr->scissor[1] : RL_GXVK_EFB_H);
    int32_t sx1 = (int32_t)(dr->scissor[2] < RL_GXVK_EFB_W ? dr->scissor[2] : RL_GXVK_EFB_W);
    int32_t sy1 = (int32_t)(dr->scissor[3] < RL_GXVK_EFB_H ? dr->scissor[3] : RL_GXVK_EFB_H);
    if (sx1 <= sx0 || sy1 <= sy0 || dr->vp_w == 0.0f || dr->vp_h == 0.0f)
        return;
    size_t vbytes = (size_t)dr->vertex_count * VTX_STRIDE;
    size_t rbytes = (size_t)dr->regs_words * 4;
    if (vbytes > VTX_BYTES || rbytes + REGS_ALIGN > REGS_BYTES) {
        g->stats.dropped++;
        return;
    }
    /* Textures first: an upload may submit the batch, which the draw then starts afresh. */
    rlvk_descriptor_image_info img[RLFL_MAPS];
    for (int i = 0; i < RLFL_MAPS; i++) {
        const rlfl_map *m = &dr->maps[i];
        gx_tex *t = m->used ? tex_get(g, m) : &g->dummy;
        rlvk_handle s = m->used ? sampler(g, m) : g->samplers[0];
        if (!t || !s) {
            g->stats.dropped++;
            return;
        }
        img[i] = (rlvk_descriptor_image_info){ s, t->view, GXV_LAYOUT_SHADER_READ_ONLY };
    }
    rlvk_handle p = pipe_get(g, dr);
    if (!p) {
        if (!g->warned_pipe) {
            g->warned_pipe = true;
            rl_log(RL_LOG_ERROR, "gc-gx", "no pipeline for program key %016" PRIx64 "; its draws are dropped", dr->key);
        }
        g->stats.dropped++;
        return;
    }
    bool reuse = g->have_last_regs && g->last_regs_words == dr->regs_words &&
                 !memcmp((uint8_t *)g->regs.map + g->last_regs_off, dr->regs, rbytes);
    size_t roff = (g->regs_used + REGS_ALIGN - 1) & ~(size_t)(REGS_ALIGN - 1);
    if (g->vtx_used + vbytes > VTX_BYTES || (!reuse && roff + rbytes > REGS_BYTES) || g->sets_used == SETS) {
        if (!flush(g))
            return;
        reuse = false;
        roff = 0;
    }
    if (!begin(g))
        return;
    if (!reuse) {
        memcpy((uint8_t *)g->regs.map + roff, dr->regs, rbytes);
        g->regs_used = roff + rbytes;
        g->last_regs_off = roff;
        g->last_regs_words = dr->regs_words;
        g->have_last_regs = true;
    }
    size_t voff = g->vtx_used;
    memcpy((uint8_t *)g->vtx.map + voff, dr->vertices, vbytes);
    g->vtx_used += vbytes;

    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info ai = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = g->dpool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &g->dsl };
    if (!ok(d->vkAllocateDescriptorSets(d->device, &ai, &set), "vkAllocateDescriptorSets"))
        return;
    g->sets_used++;
    rlvk_descriptor_buffer_info bi = { g->regs.buffer, g->last_regs_off, rbytes };
    rlvk_write_descriptor_set w[1 + RLFL_MAPS];
    w[0] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                                        .descriptorCount = 1, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        .pBufferInfo = &bi };
    for (uint32_t i = 0; i < RLFL_MAPS; i++)
        w[1 + i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set,
                                                .dstBinding = 1 + i, .descriptorCount = 1,
                                                .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                .pImageInfo = &img[i] };
    d->vkUpdateDescriptorSets(d->device, 1 + RLFL_MAPS, w, 0, NULL);

    pass_begin(g);
    rlvk_handle cmd = g->cmd_draw;
    /* Clip y points up: a negative height puts the viewport's top (clip y = 1) at EFB row vp_y. */
    gxv_viewport vp = { dr->vp_x, dr->vp_y + dr->vp_h, dr->vp_w, -dr->vp_h, 0.0f, 1.0f };
    gxv_rect2d sc = { sx0, sy0, (uint32_t)(sx1 - sx0), (uint32_t)(sy1 - sy0) };
    g->f.vkCmdSetViewport(cmd, 0, 1, &vp);
    g->f.vkCmdSetScissor(cmd, 0, 1, &sc);
    d->vkCmdBindPipeline(cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, p);
    d->vkCmdBindDescriptorSets(cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, g->layout, 0, 1, &set, 0, NULL);
    rlvk_size vo = voff;
    g->f.vkCmdBindVertexBuffers(cmd, 0, 1, &g->vtx.buffer, &vo);
    g->f.vkCmdDraw(cmd, dr->vertex_count, 1, 0, 0);
    g->stats.draws++;
}

void rl_gxvk_draw(void *user, const rlfl_draw *dr)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    draw_locked(g, dr);
    pthread_mutex_unlock(&g->lock);
}

/* ---- copies ---- */

/** @brief Records the copy of EFB rectangle r (color, and depth when want_depth) into the readback buffer. */
static void record_readback(rl_gxvk *g, const gxv_rect2d *r, bool want_depth)
{
    const rlvk_dev *d = g->d;
    rlvk_handle cmd = g->cmd_draw;
    pass_end(g);
    barrier(g, cmd, g->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_LAYOUT_COLOR_ATTACHMENT, GXV_LAYOUT_TRANSFER_SRC,
            GXV_STAGE_COLOR_ATTACHMENT_OUTPUT, GXV_ACCESS_COLOR_ATTACHMENT_WRITE, GXV_STAGE_TRANSFER,
            GXV_ACCESS_TRANSFER_READ);
    rlvk_buffer_image_copy c = { .bufferOffset = 0,
                                 .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageOffset = { r->x, r->y, 0 },
                                 .imageExtent = { r->width, r->height, 1 } };
    d->vkCmdCopyImageToBuffer(cmd, g->color, GXV_LAYOUT_TRANSFER_SRC, g->rb.buffer, 1, &c);
    barrier(g, cmd, g->color, RLVK_IMAGE_ASPECT_COLOR_BIT, GXV_LAYOUT_TRANSFER_SRC, GXV_LAYOUT_COLOR_ATTACHMENT,
            GXV_STAGE_TRANSFER, 0, GXV_STAGE_COLOR_ATTACHMENT_OUTPUT,
            GXV_ACCESS_COLOR_ATTACHMENT_READ | GXV_ACCESS_COLOR_ATTACHMENT_WRITE);
    if (want_depth) {
        barrier(g, cmd, g->depth, RLVK_IMAGE_ASPECT_DEPTH_BIT, GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT,
                GXV_LAYOUT_TRANSFER_SRC, GXV_STAGE_LATE_FRAGMENT_TESTS, GXV_ACCESS_DEPTH_STENCIL_WRITE,
                GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ);
        c.bufferOffset = (rlvk_size)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4;
        c.imageSubresource.aspectMask = RLVK_IMAGE_ASPECT_DEPTH_BIT;
        d->vkCmdCopyImageToBuffer(cmd, g->depth, GXV_LAYOUT_TRANSFER_SRC, g->rb.buffer, 1, &c);
        barrier(g, cmd, g->depth, RLVK_IMAGE_ASPECT_DEPTH_BIT, GXV_LAYOUT_TRANSFER_SRC,
                GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT, GXV_STAGE_TRANSFER, 0,
                GXV_STAGE_EARLY_FRAGMENT_TESTS | GXV_STAGE_LATE_FRAGMENT_TESTS,
                GXV_ACCESS_DEPTH_STENCIL_READ | GXV_ACCESS_DEPTH_STENCIL_WRITE);
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GXV_ACCESS_TRANSFER_WRITE,
                               .dstAccessMask = GXV_ACCESS_HOST_READ };
    d->vkCmdPipelineBarrier(cmd, GXV_STAGE_TRANSFER, GXV_STAGE_HOST, 0, 1, &mb, 0, NULL, 0, NULL);
}

static void clamp_rect(gxv_rect2d *r, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x > RL_GXVK_EFB_W)
        x = RL_GXVK_EFB_W;
    if (y > RL_GXVK_EFB_H)
        y = RL_GXVK_EFB_H;
    if (w > RL_GXVK_EFB_W - x)
        w = RL_GXVK_EFB_W - x;
    if (h > RL_GXVK_EFB_H - y)
        h = RL_GXVK_EFB_H - y;
    *r = (gxv_rect2d){ (int32_t)x, (int32_t)y, w, h };
}

static void record_clear(rl_gxvk *g, const gxv_rect2d *r, bool color, bool z, uint32_t rgba, uint32_t zval)
{
    gxv_clear_attachment ca[2];
    uint32_t n = 0;
    if (color) {
        ca[n] = (gxv_clear_attachment){ .aspectMask = RLVK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0 };
        for (int k = 0; k < 4; k++)
            ca[n].clearValue.color.float32[k] = (float)((rgba >> (24 - 8 * k)) & 0xFF) / 255.0f;
        n++;
    }
    if (z) {
        ca[n] = (gxv_clear_attachment){ .aspectMask = RLVK_IMAGE_ASPECT_DEPTH_BIT };
        ca[n].clearValue.depth.depth = (float)(zval & 0xFFFFFF) / 16777215.0f;
        n++;
    }
    if (!n || !r->width || !r->height)
        return;
    pass_begin(g);
    gxv_clear_rect cr = { *r, 0, 1 };
    g->f.vkCmdClearAttachments(g->cmd_draw, n, ca, 1, &cr);
}

static void dump_frame(rl_gxvk *g, uint64_t n)
{
    for (int i = 0; i < g->ndumps; i++) {
        if (g->dumps[i] != n)
            continue;
        char path[600];
        snprintf(path, sizeof path, "%s/gc-frame-%" PRIu64 ".png", g->dump_dir, n);
        if (rl_png_write_rgb(path, g->fw, g->fh, g->frame, (size_t)g->fw * 4, false))
            rl_log(RL_LOG_INFO, "gc-gx", "frame %" PRIu64 " written to %s", n, path);
        else
            rl_log(RL_LOG_ERROR, "gc-gx", "frame %" PRIu64 " could not be written to %s", n, path);
    }
}

void rl_gxvk_copy(void *user, const rlfl_copy *c)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    gxv_rect2d r;
    clamp_rect(&r, c->src[0], c->src[1], c->src[2], c->src[3]);
    bool clear_c = c->clear_color || c->clear_alpha;
    if (clear_c && c->clear_color != c->clear_alpha && !g->warned_partial_clear) {
        g->warned_partial_clear = true;
        rl_log(RL_LOG_WARN, "gc-gx", "an EFB copy clears only %s; clearing both", c->clear_color ? "colour" : "alpha");
    }
    if (!begin(g))
        goto out;
    bool xfb = !c->to_texture && r.width && r.height;
    if (xfb)
        record_readback(g, &r, false);
    record_clear(g, &r, clear_c, c->clear_z, c->clear_rgba, c->clear_zvalue);
    if (!xfb)
        goto out; /* EFB-to-texture copies to main memory are not made yet; the clear rides the batch. */
    if (!flush(g))
        goto out;
    rl_vkdev_buf_invalidate(g->d, &g->rb);
    size_t n = (size_t)r.width * r.height * 4;
    if (r.width != g->fw || r.height != g->fh) {
        uint8_t *f = realloc(g->frame, n);
        if (!f)
            goto out;
        g->frame = f;
        g->fw = r.width;
        g->fh = r.height;
    }
    memcpy(g->frame, g->rb.map, n);
    g->fno = c->frame ? c->frame : g->fno + 1;
    dump_frame(g, g->fno);
    tex_trim(g);
out:
    pthread_mutex_unlock(&g->lock);
}

bool rl_gxvk_read_efb(rl_gxvk *g, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out, float *depth)
{
    pthread_mutex_lock(&g->lock);
    gxv_rect2d r;
    clamp_rect(&r, x, y, w, h);
    bool good = r.width && r.height && begin(g);
    if (good) {
        record_readback(g, &r, depth != NULL);
        good = flush(g);
    }
    if (good) {
        rl_vkdev_buf_invalidate(g->d, &g->rb);
        memcpy(out, g->rb.map, (size_t)r.width * r.height * 4);
        if (depth)
            memcpy(depth, (uint8_t *)g->rb.map + (size_t)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4,
                   (size_t)r.width * r.height * 4);
    }
    pthread_mutex_unlock(&g->lock);
    return good;
}

uint64_t rl_gxvk_frame(rl_gxvk *g, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h)
{
    pthread_mutex_lock(&g->lock);
    uint64_t n = g->fno;
    *w = g->fw;
    *h = g->fh;
    size_t need = (size_t)g->fw * g->fh * 4;
    if (!g->frame || cap < need || !out)
        n = 0;
    else
        memcpy(out, g->frame, need);
    pthread_mutex_unlock(&g->lock);
    return n;
}

bool rl_gxvk_frame_png(rl_gxvk *g, const char *path)
{
    pthread_mutex_lock(&g->lock);
    bool good = g->frame && rl_png_write_rgb(path, g->fw, g->fh, g->frame, (size_t)g->fw * 4, false);
    pthread_mutex_unlock(&g->lock);
    return good;
}

void rl_gxvk_get_stats(rl_gxvk *g, rl_gxvk_stats *s)
{
    pthread_mutex_lock(&g->lock);
    *s = g->stats;
    pthread_mutex_unlock(&g->lock);
}

void rl_gxvk_sink(rl_gxvk *g, rlfl_sink *s)
{
    s->user = g;
    s->draw = rl_gxvk_draw;
    s->copy = rl_gxvk_copy;
    s->finish = NULL;
}

/* ---- create and destroy ---- */

/** @brief Reads RELIFT_GC_DUMP=<dir>:<N>[,<N>...]; the last ':' splits, so a Windows drive letter is kept. */
static void dump_env(rl_gxvk *g)
{
    const char *e = getenv("RELIFT_GC_DUMP");
    const char *colon = e ? strrchr(e, ':') : NULL;
    if (!colon || colon == e || (size_t)(colon - e) >= sizeof g->dump_dir) {
        if (e && *e)
            rl_log(RL_LOG_WARN, "gc-gx", "RELIFT_GC_DUMP=%s is not <dir>:<N>[,<N>...]", e);
        return;
    }
    memcpy(g->dump_dir, e, (size_t)(colon - e));
    g->dump_dir[colon - e] = 0;
    for (const char *p = colon + 1; *p && g->ndumps < MAX_DUMPS;) {
        char *end;
        unsigned long long v = strtoull(p, &end, 10);
        if (end == p)
            break;
        g->dumps[g->ndumps++] = v;
        p = *end == ',' ? end + 1 : end;
    }
}

static bool setup(rl_gxvk *g)
{
    const rlvk_dev *d = g->d;
#define GXV_LOAD(name, ret, args)                                                                                     \
    {                                                                                                                 \
        void *fp = d->vkGetDeviceProcAddr(d->device, #name);                                                          \
        if (!fp) {                                                                                                    \
            rl_log(RL_LOG_ERROR, "gc-gx", "the device has no %s", #name);                                             \
            return false;                                                                                             \
        }                                                                                                             \
        memcpy(&g->f.name, &fp, sizeof fp);                                                                           \
    }
    GXV_FNS(GXV_LOAD)
#undef GXV_LOAD
    if (d->instance_api < RLVK_API_VERSION_1_1) {
        rl_log(RL_LOG_ERROR, "gc-gx", "the renderer needs Vulkan 1.1 (rl_gxvk_require at startup)");
        return false;
    }
    if (!image_make(g, RL_GXVK_EFB_W, RL_GXVK_EFB_H, RLVK_FORMAT_R8G8B8A8_UNORM,
                    GXV_IMAGE_USAGE_COLOR_ATTACHMENT | GXV_IMAGE_USAGE_TRANSFER_SRC, RLVK_IMAGE_ASPECT_COLOR_BIT,
                    &g->color, &g->color_mem, &g->color_view) ||
        !image_make(g, RL_GXVK_EFB_W, RL_GXVK_EFB_H, GXV_FORMAT_D32_SFLOAT,
                    GXV_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT | GXV_IMAGE_USAGE_TRANSFER_SRC, RLVK_IMAGE_ASPECT_DEPTH_BIT,
                    &g->depth, &g->depth_mem, &g->depth_view) ||
        !image_make(g, 1, 1, RLVK_FORMAT_R8G8B8A8_UNORM, RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT,
                    RLVK_IMAGE_ASPECT_COLOR_BIT, &g->dummy.img, &g->dummy.mem, &g->dummy.view))
        return false;
    g->dummy.w = g->dummy.h = 1;

    gxv_attachment_description at[2] = {
        { .format = RLVK_FORMAT_R8G8B8A8_UNORM, .samples = 1, .loadOp = GXV_LOAD_OP_LOAD, .storeOp = GXV_STORE_OP_STORE,
          .stencilLoadOp = GXV_LOAD_OP_DONT_CARE, .stencilStoreOp = GXV_STORE_OP_DONT_CARE,
          .initialLayout = GXV_LAYOUT_COLOR_ATTACHMENT, .finalLayout = GXV_LAYOUT_COLOR_ATTACHMENT },
        { .format = GXV_FORMAT_D32_SFLOAT, .samples = 1, .loadOp = GXV_LOAD_OP_LOAD, .storeOp = GXV_STORE_OP_STORE,
          .stencilLoadOp = GXV_LOAD_OP_DONT_CARE, .stencilStoreOp = GXV_STORE_OP_DONT_CARE,
          .initialLayout = GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT, .finalLayout = GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT },
    };
    gxv_attachment_reference cref = { 0, GXV_LAYOUT_COLOR_ATTACHMENT }, dref = { 1, GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT };
    gxv_subpass_description sp = { .pipelineBindPoint = GXV_PIPELINE_BIND_POINT_GRAPHICS,
                                   .colorAttachmentCount = 1,
                                   .pColorAttachments = &cref,
                                   .pDepthStencilAttachment = &dref };
    uint32_t att_stages = GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GXV_STAGE_EARLY_FRAGMENT_TESTS | GXV_STAGE_LATE_FRAGMENT_TESTS;
    uint32_t att_access = GXV_ACCESS_COLOR_ATTACHMENT_READ | GXV_ACCESS_COLOR_ATTACHMENT_WRITE |
                          GXV_ACCESS_DEPTH_STENCIL_READ | GXV_ACCESS_DEPTH_STENCIL_WRITE;
    gxv_subpass_dependency dep[2] = {
        { GXV_SUBPASS_EXTERNAL, 0, att_stages | GXV_STAGE_TRANSFER, att_stages,
          GXV_ACCESS_COLOR_ATTACHMENT_WRITE | GXV_ACCESS_DEPTH_STENCIL_WRITE | GXV_ACCESS_TRANSFER_WRITE, att_access, 0 },
        { 0, GXV_SUBPASS_EXTERNAL, att_stages, att_stages | GXV_STAGE_TRANSFER,
          GXV_ACCESS_COLOR_ATTACHMENT_WRITE | GXV_ACCESS_DEPTH_STENCIL_WRITE, att_access | GXV_ACCESS_TRANSFER_READ, 0 },
    };
    gxv_render_pass_create_info rpi = { .sType = GXV_ST_RENDER_PASS_CREATE_INFO,
                                        .attachmentCount = 2,
                                        .pAttachments = at,
                                        .subpassCount = 1,
                                        .pSubpasses = &sp,
                                        .dependencyCount = 2,
                                        .pDependencies = dep };
    if (!ok(g->f.vkCreateRenderPass(d->device, &rpi, NULL, &g->rp), "vkCreateRenderPass"))
        return false;
    rlvk_handle views[2] = { g->color_view, g->depth_view };
    gxv_framebuffer_create_info fi = { .sType = GXV_ST_FRAMEBUFFER_CREATE_INFO,
                                       .renderPass = g->rp,
                                       .attachmentCount = 2,
                                       .pAttachments = views,
                                       .width = RL_GXVK_EFB_W,
                                       .height = RL_GXVK_EFB_H,
                                       .layers = 1 };
    if (!ok(g->f.vkCreateFramebuffer(d->device, &fi, NULL, &g->fb), "vkCreateFramebuffer"))
        return false;

    /* Binding 0 the register buffer; map n is its own binding 1 + n, as the programs declare them. */
    rlvk_descriptor_set_layout_binding b[1 + RLFL_MAPS];
    b[0] = (rlvk_descriptor_set_layout_binding){ 0, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                 GXV_SHADER_STAGE_VERTEX | GXV_SHADER_STAGE_FRAGMENT, NULL };
    for (uint32_t i = 0; i < RLFL_MAPS; i++)
        b[1 + i] = (rlvk_descriptor_set_layout_binding){ 1 + i, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                         GXV_SHADER_STAGE_FRAGMENT, NULL };
    rlvk_descriptor_set_layout_create_info li = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                  .bindingCount = 1 + RLFL_MAPS,
                                                  .pBindings = b };
    if (!ok(d->vkCreateDescriptorSetLayout(d->device, &li, NULL, &g->dsl), "vkCreateDescriptorSetLayout"))
        return false;
    rlvk_pipeline_layout_create_info pli = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                             .setLayoutCount = 1,
                                             .pSetLayouts = &g->dsl };
    if (!ok(d->vkCreatePipelineLayout(d->device, &pli, NULL, &g->layout), "vkCreatePipelineLayout"))
        return false;
    rlvk_descriptor_pool_size ps[2] = { { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS },
                                        { RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS * RLFL_MAPS } };
    rlvk_descriptor_pool_create_info dpi = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = SETS,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = ps };
    if (!ok(d->vkCreateDescriptorPool(d->device, &dpi, NULL, &g->dpool), "vkCreateDescriptorPool"))
        return false;
    rlvk_command_pool_create_info cpi = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO,
                                          .flags = RLVK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = d->family };
    if (!ok(d->vkCreateCommandPool(d->device, &cpi, NULL, &g->cpool), "vkCreateCommandPool"))
        return false;
    rlvk_handle cmds[2];
    rlvk_command_buffer_allocate_info cai = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
                                              .commandPool = g->cpool,
                                              .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                              .commandBufferCount = 2 };
    if (!ok(d->vkAllocateCommandBuffers(d->device, &cai, cmds), "vkAllocateCommandBuffers"))
        return false;
    g->cmd_up = cmds[0];
    g->cmd_draw = cmds[1];
    rlvk_fence_create_info fci = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (!ok(d->vkCreateFence(d->device, &fci, NULL, &g->fence), "vkCreateFence"))
        return false;
    if (!rl_vkdev_buf_make(d, &g->vtx, VTX_BYTES, GXV_BUFFER_USAGE_VERTEX_BUFFER, true, false) ||
        !rl_vkdev_buf_make(d, &g->regs, REGS_BYTES, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, false) ||
        !rl_vkdev_buf_make(d, &g->stage, STAGE_BYTES, RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false) ||
        !rl_vkdev_buf_make(d, &g->rb, (rlvk_size)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 8, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           true, true))
        return false;
    rlfl_map m0 = { 0 };
    if (!sampler(g, &m0))
        return false;

    /* The EFB's layouts, a zeroed EFB (colour 0, depth 0: the power-on contents are undefined on the console; Dolphin's
 * software renderer, the oracle, starts from zeros, SWEfbInterface.cpp:24, and a copy clears depth only with z update
 * on, so a program that never does reads them) and the placeholder texture, in the first batch. */
    if (!begin(g))
        return false;
    barrier(g, g->cmd_draw, g->color, RLVK_IMAGE_ASPECT_COLOR_BIT, RLVK_IMAGE_LAYOUT_UNDEFINED,
            GXV_LAYOUT_COLOR_ATTACHMENT, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_COLOR_ATTACHMENT_OUTPUT,
            GXV_ACCESS_COLOR_ATTACHMENT_WRITE);
    barrier(g, g->cmd_draw, g->depth, RLVK_IMAGE_ASPECT_DEPTH_BIT, RLVK_IMAGE_LAYOUT_UNDEFINED,
            GXV_LAYOUT_DEPTH_STENCIL_ATTACHMENT, GXV_STAGE_TOP_OF_PIPE, 0,
            GXV_STAGE_EARLY_FRAGMENT_TESTS | GXV_STAGE_LATE_FRAGMENT_TESTS, GXV_ACCESS_DEPTH_STENCIL_WRITE);
    gxv_rect2d all = { 0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H };
    record_clear(g, &all, true, true, 0, 0);
    static const uint8_t zero[4] = { 0, 0, 0, 0 };
    tex_upload(g, &g->dummy, zero);
    return flush(g);
}

rl_gxvk *rl_gxvk_create(void)
{
    const rlvk_dev *d = rl_vkdev();
    if (!d)
        return NULL;
    rl_gxvk *g = calloc(1, sizeof *g);
    if (!g)
        return NULL;
    pthread_mutex_init(&g->lock, NULL);
    g->d = d;
    dump_env(g);
    if (!setup(g)) {
        rl_gxvk_destroy(g);
        return NULL;
    }
    rl_log(RL_LOG_INFO, "gc-gx", "renderer up on %s", d->name);
    return g;
}

void rl_gxvk_destroy(rl_gxvk *g)
{
    if (!g)
        return;
    const rlvk_dev *d = g->d;
    if (g->recording)
        flush(g);
    rl_vkdev_wait_idle(d);
    for (size_t i = 0; i < g->cappipe; i++)
        if (g->pipes[i].pipe)
            d->vkDestroyPipeline(d->device, g->pipes[i].pipe, NULL);
    free(g->pipes);
    for (size_t i = 0; i < g->captex; i++)
        if (g->texs[i].img)
            image_free(g, &g->texs[i].img, &g->texs[i].mem, &g->texs[i].view);
    free(g->texs);
    if (g->f.vkDestroySampler)
        for (int i = 0; i < 36; i++)
            if (g->samplers[i])
                g->f.vkDestroySampler(d->device, g->samplers[i], NULL);
    rl_vkdev_buf_free(d, &g->vtx);
    rl_vkdev_buf_free(d, &g->regs);
    rl_vkdev_buf_free(d, &g->stage);
    rl_vkdev_buf_free(d, &g->rb);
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
    if (g->fb)
        g->f.vkDestroyFramebuffer(d->device, g->fb, NULL);
    if (g->rp)
        g->f.vkDestroyRenderPass(d->device, g->rp, NULL);
    if (g->f.vkDestroyImageView) {
        image_free(g, &g->dummy.img, &g->dummy.mem, &g->dummy.view);
        image_free(g, &g->depth, &g->depth_mem, &g->depth_view);
        image_free(g, &g->color, &g->color_mem, &g->color_view);
    }
    free(g->frame);
    pthread_mutex_destroy(&g->lock);
    free(g);
}
