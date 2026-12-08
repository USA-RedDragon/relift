/**
 * @file nvn_objmotion.c
 * @brief Per-object motion vectors for frame generation and upscalers (any game): each depth-tested triangle draw
 * whose vertex program has a position capture variant (gpus/nv io::poscap) is drawn a second time with that variant
 * and rasterizer discard, which stores each vertex's clip position into a relift-owned record buffer and nothing
 * the game can see (no guest store, no page mark, no read back). The draw is paired with the frame before's
 * (core/drawpair: same buffers, program, count and base), whose records hold where its vertices were then, computed
 * by the same program from the inputs of that frame. After the camera motion pass (cammotion.comp) a relift draw on
 * the game's index buffer reads both records by vertex index and writes the clip-space difference as screen motion
 * where its depth matches the scene's (scenein's motion hook). Draws with no variant or no pair keep camera motion.
 * Replay thread only.
 */
#include "nvn_vk.h"
#include "nvn_module.h"
#include "nvn_objmotion_spv.h"

#include <relift/drawpair.h>
#include <relift/framegen.h>
#include <relift/upscale.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* io::poscap's scratch layout */
#define PC_FIRST 64u
#define PC_PER_INSTANCE 68u
#define PC_REMAPS 72u
#define PC_CAPACITY 76u
#define PC_RECORDS 4096u
#define PC_RECORD_BYTES 16u

#define RING 3u
#define ARENA_BYTES (96u << 20)
#define MAX_DRAWS 4096u

typedef struct om_draw {
    uint64_t at, depth;
    uint32_t capacity, count, ivk;
    int32_t first, base;
    bool indexed;
    uint32_t topology, restart;
    VkBuffer ibuf;
    VkDeviceSize ioff;
} om_draw;

typedef struct om_frame {
    staging arena, dump;
    uint32_t dump_w, dump_h;
    uint64_t dump_frame;
    uint64_t gpu, used;
    om_draw draws[MAX_DRAWS];
    uint32_t n;
    VkDescriptorPool pool;
} om_frame;

static struct {
    int on;
    rl_drawpair *pairs;
    om_frame f[RING];
    uint32_t cur;
    bool failed;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipes[3][2];
    VkShaderModule vs, fs;
    uint64_t captured, skipped, full, drawn, unpaired, frames, other_target;
    char dump_dir[400];
    uint32_t dump_every;
    bool dump_read;
} O;

/**
 * @brief RELIFT_OBJECT_MOTION_DUMP=<dir>[:<every>]: every <every> frames (default 60) the motion image after the
 * object draw is copied to a relift buffer and written, three frames later, to <dir>/motion-<frame>.rg16f (u32 width,
 * u32 height, then RG16F texels, rows from the top); runtime/tools/motion_png.py makes a picture of it.
 */
static void dump_setup(void)
{
    if (O.dump_read)
        return;
    O.dump_read = true;
    const char *e = getenv("RELIFT_OBJECT_MOTION_DUMP");
    if (!e || !*e)
        return;
    snprintf(O.dump_dir, sizeof O.dump_dir, "%s", e);
    char *c = strrchr(O.dump_dir, ':');
    O.dump_every = 60;
    if (c) {
        *c = 0;
        O.dump_every = (uint32_t)strtoul(c + 1, NULL, 10);
    }
    if (!O.dump_every)
        O.dump_every = 60;
}

/** @brief A host-visible buffer the device copies into (for the dump). */
static bool dump_buffer_new(staging *s, uint64_t size)
{
    memset(s, 0, sizeof *s);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &s->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, s->buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *p = NULL;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &s->memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, s->buf, s->memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, s->memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        nvn_vk_staging_free(s);
        return false;
    }
    s->map = p;
    s->size = size;
    return true;
}

static void dump_write(om_frame *f)
{
    if (!f->dump_frame || !f->dump.map)
        return;
    char path[480];
    snprintf(path, sizeof path, "%s/motion-%06llu.rg16f", O.dump_dir, (unsigned long long)f->dump_frame);
    FILE *o = fopen(path, "wb");
    if (o) {
        uint32_t hd[2] = { f->dump_w, f->dump_h };
        fwrite(hd, sizeof hd, 1, o);
        fwrite(f->dump.map, 4, (size_t)f->dump_w * f->dump_h, o);
        fclose(o);
    }
    f->dump_frame = 0;
}

static void hook(void *user, uint64_t cmd, uint64_t image, uint64_t view, uint32_t w, uint32_t h,
                 const rl_upscale_inputs *in);

uint32_t nvn_objmotion_span(const uint8_t *p, uint32_t itype, uint32_t count, bool restart)
{
    uint32_t hi = 0, cut = itype == 0 ? 0xffu : itype == 1 ? 0xffffu : 0xffffffffu;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v = itype == 0   ? p[i]
                     : itype == 1 ? (uint32_t)p[2 * i] | (uint32_t)p[2 * i + 1] << 8
                                  : (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 |
                                        (uint32_t)p[4 * i + 3] << 24;
        if (restart && v == cut)
            continue;
        if (v > hi)
            hi = v;
    }
    return hi + 1;
}

void nvn_objmotion_header(uint8_t *h, int32_t first, uint32_t capacity)
{
    memset(h, 0, PC_RECORDS);
    memcpy(h + PC_FIRST, &first, 4);
    memcpy(h + PC_PER_INSTANCE, &capacity, 4);
    memcpy(h + PC_CAPACITY, &capacity, 4);
}

bool nvn_objmotion_pixel(const float now[4], const float then[4], uint32_t w, uint32_t h, bool y_up, float out[2])
{
    /* objmotion.frag's math, for the tests: keep the two alike */
    if (now[3] <= 1e-6f || then[3] <= 1e-6f)
        return false;
    float dx = (then[0] / then[3] - now[0] / now[3]) * 0.5f * (float)w;
    float dy = (then[1] / then[3] - now[1] / now[3]) * 0.5f * (float)h;
    if (y_up)
        dy = -dy;
    if (dx > 16384.0f || dx < -16384.0f || dy > 16384.0f || dy < -16384.0f)
        return false;
    out[0] = dx;
    out[1] = dy;
    return true;
}

bool nvn_objmotion_on(void)
{
    if (!O.on) {
        const char *e = getenv("RELIFT_OBJECT_MOTION");
        O.on = e && !strcmp(e, "0") ? -1 : 1;
        if (O.on > 0)
            rl_scenein_set_motion_hook(hook, NULL);
    }
    return O.on > 0 && !O.failed && rl_fg_wanted();
}

/** @brief The frame's arena, made on first use. */
static om_frame *frame_now(void)
{
    om_frame *f = &O.f[O.cur];
    if (!f->arena.buf && !nvn_vk_xfb_scratch_new(&f->arena, ARENA_BYTES, &f->gpu)) {
        O.failed = true;
        return NULL;
    }
    return f;
}

uint64_t nvn_objmotion_slot(replay *r, uint64_t vbuf, uint64_t iaddr, uint64_t program, bool indexed, uint32_t itype,
                            uint32_t count, int32_t first, int32_t base, uint32_t topology, uint32_t restart,
                            VkBuffer ibuf, VkDeviceSize ioff, uint32_t ivk, uint64_t depth_image)
{
    if (!O.pairs) {
        O.pairs = rl_drawpair_new(1.0f);
        if (!O.pairs) {
            O.failed = true;
            return 0;
        }
        rl_drawpair_begin(O.pairs);
    }
    om_frame *f = frame_now();
    if (!f)
        return 0;
    /* the records a draw holds: its vertex span (indices scanned) */
    uint32_t capacity = count;
    if (indexed) {
        static const uint32_t isize[3] = { 1, 2, 4 };
        if (itype > 2 || !nvn_gpu_mapped(iaddr, (uint64_t)count * isize[itype]))
            return 0;
        capacity = nvn_objmotion_span(r->mem + nvn_gpu_guest(iaddr), itype, count, restart != 0);
    }
    uint64_t need = PC_RECORDS + (uint64_t)capacity * PC_RECORD_BYTES;
    need = (need + 255) & ~255ull;
    if (f->n >= MAX_DRAWS || f->used + need > ARENA_BYTES) {
        O.full++;
        return 0;
    }
    rl_drawkey k = { .vbuf = vbuf, .ibuf = iaddr, .program = program, .count = count, .base_vertex = indexed ? base : first };
    const float place[3] = { 0, 0, 0 };
    uint32_t i = rl_drawpair_add(O.pairs, &k, place);
    if (i == RL_DRAWPAIR_NONE || i != f->n)
        return 0;
    if (indexed && (!ibuf || ibuf == g.arena.buf)) /* indices in the upload arena are gone by the motion draw */
        ibuf = NULL;
    om_draw *d = &f->draws[f->n++];
    *d = (om_draw){ .at = f->used, .capacity = capacity, .count = count, .first = first, .base = base,
                    .indexed = indexed, .topology = topology, .restart = restart, .ibuf = ibuf, .ioff = ioff,
                    .ivk = ivk, .depth = depth_image };
    nvn_objmotion_header(f->arena.map + f->used, indexed ? base : first, capacity);
    f->used += need;
    O.captured++;
    return f->gpu + d->at;
}

static uint64_t g_why[8];
void nvn_objmotion_skip(int why)
{
    O.skipped++;
    g_why[why & 7]++;
}

/** @brief The motion draw's pipeline for triangle topology t (list, strip, fan) with primitive restart or not. */
static bool make_layout(void);

static VkPipeline make_pipe(uint32_t t, uint32_t restart)
{
    if (t < VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || t > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN)
        return NULL;
    VkPipeline *slot = &O.pipes[t - VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST][restart ? 1 : 0];
    if (*slot)
        return *slot;
    if (!O.layout && !make_layout())
        return NULL;
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = O.vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = O.fs, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = (VkPrimitiveTopology)t,
                                                  .primitiveRestartEnable = restart ? VK_TRUE : VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL,
                                                  .cullMode = VK_CULL_MODE_NONE,
                                                  .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkFormat fmt = VK_FORMAT_R16G16_SFLOAT;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vp,
                                        .pRasterizationState = &rs, .pMultisampleState = &ms,
                                        .pColorBlendState = &cb, .pDynamicState = &ds, .layout = O.layout };
    if (VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, slot) != VK_SUCCESS)
        *slot = NULL;
    return *slot;
}

static bool make_layout(void)
{
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dl = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 1, .pBindings = &b };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &dl, NULL, &O.set_layout) != VK_SUCCESS)
        return false;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48 };
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &O.set_layout, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pl, NULL, &O.layout) != VK_SUCCESS)
        return false;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof objmotion_vert, .pCode = objmotion_vert };
    VkShaderModuleCreateInfo mf = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof objmotion_frag, .pCode = objmotion_frag };
    return VK(vkCreateShaderModule)(g.dev, &mv, NULL, &O.vs) == VK_SUCCESS &&
           VK(vkCreateShaderModule)(g.dev, &mf, NULL, &O.fs) == VK_SUCCESS;
}

typedef struct om_push {
    uint64_t cur, prev;
    int32_t first;
    uint32_t capacity;
    int32_t origin[2], size[2];
    int32_t flags, pad;
} om_push;
_Static_assert(sizeof(om_push) == 48, "objmotion push");

/** @brief scenein's motion hook: draws the paired draws' own motion over the camera's (see the file comment). */
static void hook(void *user, uint64_t cmd, uint64_t image, uint64_t view, uint32_t w, uint32_t h,
                 const rl_upscale_inputs *in)
{
    (void)user;
    if (!nvn_objmotion_on() || !O.pairs)
        return;
    om_frame *f = &O.f[O.cur], *fb = &O.f[(O.cur + RING - 1) % RING];
    uint32_t n = rl_drawpair_count(O.pairs);
    if (n != f->n || !n || !fb->n || in->reset)
        return;
    uint32_t *before = malloc(n * sizeof *before);
    if (!before)
        return;
    rl_drawpair_pair(O.pairs, before);
    if (!O.layout && !make_layout()) {
        O.failed = true;
        free(before);
        return;
    }
    if (!f->pool) {
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4 };
        VkDescriptorPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4,
                                          .poolSizeCount = 1, .pPoolSizes = &ps };
        if (VK(vkCreateDescriptorPool)(g.dev, &pi, NULL, &f->pool) != VK_SUCCESS) {
            free(before);
            return;
        }
    }
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = f->pool, .descriptorSetCount = 1,
                                       .pSetLayouts = &O.set_layout };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &set) != VK_SUCCESS) {
        free(before);
        return;
    }
    VkDescriptorImageInfo di = { .imageView = (VkImageView)(uintptr_t)in->depth.handle,
                                 .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wr, 0, NULL);
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)cmd;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                           .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 1, &mb, 0, NULL, 0, NULL);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                     .imageView = (VkImageView)(uintptr_t)view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRect2D area = { { 0, 0 }, { w, h } };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1,
                           .colorAttachmentCount = 1, .pColorAttachments = &ca };
    bool y_up = in->clip_y_up;
    VkViewport vp = { 0, y_up ? (float)h : 0, (float)w, y_up ? -(float)h : (float)h, 0, 1 };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdSetViewport)(cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(cb, 0, 1, &area);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, O.layout, 0, 1, &set, 0, NULL);
    for (uint32_t i = 0; i < n; i++) {
        if (before[i] == RL_DRAWPAIR_NONE || before[i] >= fb->n) {
            O.unpaired++;
            continue;
        }
        const om_draw *d = &f->draws[i], *e = &fb->draws[before[i]];
        /* only the scene's own draws: a shadow map's positions are in the light's clip space */
        if (d->capacity != e->capacity || (d->indexed && !d->ibuf) || d->depth != in->depth.image) {
            O.other_target++;
            continue;
        }
        om_push p = { .cur = f->gpu + d->at + PC_RECORDS, .prev = fb->gpu + e->at + PC_RECORDS,
                      .first = d->indexed ? d->base : d->first, .capacity = d->capacity,
                      .origin = { (int32_t)in->in.x, (int32_t)in->in.y }, .size = { (int32_t)w, (int32_t)h },
                      .flags = (y_up ? 2 : 0) };
        VK(vkCmdPushConstants)(cb, O.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        VkPipeline pipe = make_pipe(d->topology, d->indexed && d->restart);
        if (!pipe)
            continue;
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        if (d->indexed) {
            VK(vkCmdBindIndexBuffer)(cb, d->ibuf, d->ioff, (VkIndexType)d->ivk);
            VK(vkCmdDrawIndexed)(cb, d->count, 1, 0, d->base, 0);
        } else {
            VK(vkCmdDraw)(cb, d->count, 1, (uint32_t)d->first, 0);
        }
        O.drawn++;
    }
    VK(vkCmdEndRendering)(cb);
    dump_setup();
    if (O.dump_dir[0] && O.frames % O.dump_every == 0) {
        uint64_t bytes = (uint64_t)w * h * 4;
        if (f->dump.size < bytes) {
            if (f->dump.buf)
                nvn_vk_staging_free(&f->dump);
            if (!dump_buffer_new(&f->dump, bytes))
                memset(&f->dump, 0, sizeof f->dump);
        }
        if (f->dump.buf) {
            VkMemoryBarrier tb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
            VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &tb, 0, NULL, 0, NULL);
            VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                     .imageExtent = { w, h, 1 } };
            VK(vkCmdCopyImageToBuffer)(cb, (VkImage)(uintptr_t)image, VK_IMAGE_LAYOUT_GENERAL, f->dump.buf, 1, &bc);
            f->dump_w = w;
            f->dump_h = h;
            f->dump_frame = O.frames + 1;
        }
    }
    VkMemoryBarrier mb2 = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                             VK_ACCESS_TRANSFER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb2, 0,
                             NULL, 0, NULL);
    free(before);
}

void nvn_objmotion_frame_end(void)
{
    if (!O.pairs)
        return;
    O.frames++;
    if (O.frames % 300 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "object motion: %.1f draws captured a frame, %.1f drawn with a pair, %.1f with no pair, %.1f without a "
               "variant or not capturable, %.1f over the arena, %.1f on another depth target",
               O.captured / 300.0, O.drawn / 300.0, O.unpaired / 300.0, O.skipped / 300.0, O.full / 300.0,
               O.other_target / 300.0);
    if (O.frames % 300 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "object motion: not captured for: other stages %llu, xfb %llu, counters %llu, instanced %llu, not "
               "triangles %llu, no variant %llu, no slot %llu",
               (unsigned long long)g_why[0], (unsigned long long)g_why[1], (unsigned long long)g_why[2],
               (unsigned long long)g_why[3], (unsigned long long)g_why[4], (unsigned long long)g_why[5],
               (unsigned long long)g_why[6]);
    if (O.frames % 300 == 0)
        memset(g_why, 0, sizeof g_why);
    if (O.frames % 300 == 0)
        O.captured = O.drawn = O.unpaired = O.skipped = O.full = O.other_target = 0;
    O.cur = (O.cur + 1) % RING;
    om_frame *f = &O.f[O.cur];
    dump_write(f);
    f->n = 0;
    f->used = 0;
    if (f->pool)
        VK(vkResetDescriptorPool)(g.dev, f->pool, 0);
    rl_drawpair_begin(O.pairs);
}
