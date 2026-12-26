/**
 * @file rsx_vk.c
 * @brief RSX draws on the host's Vulkan device (the core's, vkdev.h), the way gx2_vk.c runs Wii U draws.
 *
 * A draw runs from the NV4097 state the puller kept (rsx.c) when BEGIN_END closes the primitive: the vertex program
 * from its upload slots and TRANSFORM_PROGRAM_START, the fragment program at SHADER_PROGRAM's address with
 * SHADER_CONTROL, both translated by the NV40 translator (gpus/nv40c, rlnv40.h) in process and kept by key (vertex:
 * the slots and the start; fragment: the instruction slots without the constant slots, so constants the program patches
 * in memory are read from the microcode on every draw into the fragment constant block). Colour target 0 (linear
 * X8R8G8B8 or A8R8G8B8) and, with the depth test on, the depth target (linear Z16 or Z24S8) are read out of guest
 * memory, drawn into and written back after the draw, so the CPU-side clears and the flip keep working on the same
 * bytes. Vertex attributes (SET_VERTEX_DATA_ARRAY_FORMAT and OFFSET: float, half, signed normalized and unnormalized
 * short, unsigned normalized and unnormalized byte; the 4F immediate values for disabled ones) are converted to
 * vec4 floats on the CPU; vertex batches, index batches (16 and 32 bit) and inline arrays become a uint32 index list,
 * with quads, quad strips, polygons and fans turned into triangle lists in their vertex order.
 *
 * Raster state: VIEWPORT_SCALE and VIEWPORT_OFFSET give window = scale * ndc + offset with a [-1, 1] clip-space z
 * (VK_EXT_depth_clip_control), the scissor and the viewport rectangle are intersected with the target, culling from
 * CULL_FACE_ENABLE, CULL_FACE and FRONT_FACE, blending from BLEND_ENABLE, BLEND_FUNC_SFACTOR / DFACTOR, BLEND_EQUATION
 * and BLEND_COLOR (the GL enumerants PSL1GHT's gcm_sys.h names), COLOR_MASK, and the depth test from
 * DEPTH_TEST_ENABLE, DEPTH_FUNC and DEPTH_MASK. Facing: the RSX takes it in window coordinates as GL does (y up),
 * Vulkan in framebuffer coordinates (y down), and the framebuffer here is the window, so CCW maps to
 * VK_FRONT_FACE_CLOCKWISE (inferred from the GL rule, unconfirmed on hardware). Pixel coverage is the host's
 * (Vulkan's top-left rule); the blend unit's precision is the host's (approximate). State this file does not model
 * (MRT, swizzled targets, alpha test, stencil, logic ops, polygon offset, user clip planes, instancing frequencies,
 * line loops) stops the draw with its name. Each draw is one submit that the puller waits for.
 *
 * Textures: the units the fragment program samples (the translator reports them) are read with rl_ps3_tex_read
 * (rsx_tex.c), which names any state it does not model, and bound as combined image samplers at set 1, binding =
 * unit. Uncompressed texels are converted to RGBA8 on the CPU, DXT1/23/45 blocks are uploaded as BC1/2/3 (the device
 * must have textureCompressionBC, else the draw stops with that name), and CONTROL1's remap becomes the view's
 * component mapping. Images are kept by the hash of the unit's state and its texels, so a texture the program rewrites
 * is uploaded again on its next use; samplers by filter and wrap modes.
 */
#include "rsx.h"
#include "rsx_tex.h"

#include "vkdev.h"
#include "vkg_types.h"

#ifndef VK_NULL_HANDLE
#define VK_NULL_HANDLE NULL
#endif

#ifdef RL_PS3_NV40
#include "rlnv40.h"
#endif

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct depth_clip_control_features {
    VkStructureType sType;
    void *pNext;
    VkBool32 depthClipControl;
} depth_clip_control_features;
typedef struct viewport_depth_clip_control {
    VkStructureType sType;
    const void *pNext;
    VkBool32 negativeOneToOne;
} viewport_depth_clip_control;
#define STYPE_DEPTH_CLIP_CONTROL_FEATURES ((VkStructureType)1000355000)
#define STYPE_VIEWPORT_DEPTH_CLIP_CONTROL ((VkStructureType)1000355001)

static int fail(char *why, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static int fail(char *why, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
    return -1;
}

static depth_clip_control_features g_clip_feat = {STYPE_DEPTH_CLIP_CONTROL_FEATURES, NULL, VK_TRUE};
static VkPhysicalDeviceDynamicRenderingFeatures g_dyn_feat = {
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, NULL, VK_TRUE};

/** @brief textureCompressionBC's index in VkPhysicalDeviceFeatures. */
#define FEATURE_TEXTURE_COMPRESSION_BC 22

static int g_bc;

static bool device_hook(void *user, rl_vkdev_build *b)
{
    (void)user;
    if (b->have && b->want && b->have[FEATURE_TEXTURE_COMPRESSION_BC]) {
        b->want[FEATURE_TEXTURE_COMPRESSION_BC] = 1;
        g_bc = 1;
    }
    if (!rl_vkdev_add_ext(b, "VK_EXT_depth_clip_control"))
        return false;
    g_clip_feat.pNext = &g_dyn_feat;
    rl_vkdev_chain(b, &g_clip_feat);
    return true;
}

void rl_ps3_rsx_vk_require(void)
{
    static int once;
    if (once++)
        return;
    rl_vkdev_require("the PS3 RSX layer", (1u << 22) | (3u << 12), 1u, device_hook, NULL);
}

uint32_t rl_ps3_rsx_vk_depth_format(uint32_t fmt)
{
    switch ((fmt >> 5) & 7u) {
    case 1: return VK_FORMAT_D16_UNORM;
    case 2: return VK_FORMAT_X8_D24_UNORM_PACK32;
    default: return VK_FORMAT_UNDEFINED;
    }
}

#ifndef RL_PS3_NV40

int rl_ps3_rsx_vk_draw(const rl_ps3_draw *d, char *why, size_t n)
{
    (void)d;
    (void)g_bc;
    return fail(why, n, "RSX draw: the NV40 shader translator is not linked (build the runtime with NV40_LIB)");
}

#else

#define FNS(X)                                                                                                         \
    X(vkCreateImageView)                                                                                               \
    X(vkCreateGraphicsPipelines)                                                                                       \
    X(vkCmdBeginRendering)                                                                                             \
    X(vkCmdEndRendering)                                                                                               \
    X(vkCmdSetViewport)                                                                                                \
    X(vkCmdSetScissor)                                                                                                 \
    X(vkCmdSetBlendConstants)                                                                                          \
    X(vkCmdDrawIndexed)                                                                                                \
    X(vkCmdBindIndexBuffer)                                                                                            \
    X(vkCmdBindVertexBuffers)                                                                                          \
    X(vkCmdBindPipeline)                                                                                               \
    X(vkCmdBindDescriptorSets)                                                                                         \
    X(vkCmdPipelineBarrier)                                                                                            \
    X(vkCmdCopyBufferToImage)                                                                                          \
    X(vkCmdCopyImageToBuffer)                                                                                          \
    X(vkCreateShaderModule)                                                                                            \
    X(vkCreateDescriptorSetLayout)                                                                                     \
    X(vkCreatePipelineLayout)                                                                                          \
    X(vkCreateDescriptorPool)                                                                                          \
    X(vkResetDescriptorPool)                                                                                           \
    X(vkAllocateDescriptorSets)                                                                                        \
    X(vkUpdateDescriptorSets)                                                                                          \
    X(vkCreateCommandPool)                                                                                             \
    X(vkAllocateCommandBuffers)                                                                                        \
    X(vkBeginCommandBuffer)                                                                                            \
    X(vkEndCommandBuffer)                                                                                              \
    X(vkResetCommandBuffer)                                                                                            \
    X(vkQueueSubmit)                                                                                                   \
    X(vkCreateFence)                                                                                                   \
    X(vkWaitForFences)                                                                                                 \
    X(vkResetFences)                                                                                                   \
    X(vkCreateImage)                                                                                                   \
    X(vkGetImageMemoryRequirements)                                                                                    \
    X(vkAllocateMemory)                                                                                                \
    X(vkBindImageMemory)                                                                                               \
    X(vkCreateSampler)                                                                                                 \
    X(vkDestroyImage)                                                                                                  \
    X(vkDestroyImageView)                                                                                              \
    X(vkFreeMemory)

#define MAX_MODULES 64u
#define MAX_PIPES 64u
#define MAX_TARGETS 8u
#define ALIGN 256u
#define VP_CONSTS 468u
#define FP_SLOTS 512u
#define ATTRS 16u
#define UNITS 16u
#define MAX_TEXTURES 32u
#define MAX_SAMPLERS 16u

enum {
    M_RT_HORIZ = 0x0200,
    M_RT_VERT = 0x0204,
    M_RT_FORMAT = 0x0208,
    M_COLOR0_PITCH = 0x020c,
    M_COLOR0_OFFSET = 0x0210,
    M_ZETA_OFFSET = 0x0214,
    M_RT_ENABLE = 0x0220,
    M_ZETA_PITCH = 0x022c,
    M_DMA_COLOR0 = 0x0194,
    M_DMA_ZETA = 0x0198,
    M_WINDOW_OFFSET = 0x02b8,
    M_ALPHA_TEST_ENABLE = 0x0304,
    M_BLEND_ENABLE = 0x0310,
    M_BLEND_SFACTOR = 0x0314,
    M_BLEND_DFACTOR = 0x0318,
    M_BLEND_COLOR = 0x031c,
    M_BLEND_EQUATION = 0x0320,
    M_COLOR_MASK = 0x0324,
    M_STENCIL_TEST_ENABLE = 0x0328,
    M_BACK_STENCIL_TEST_ENABLE = 0x0348,
    M_BLEND_ENABLE_MRT = 0x036c,
    M_LOGIC_OP_ENABLE = 0x0374,
    M_SCISSOR_HORIZ = 0x08c0,
    M_SCISSOR_VERT = 0x08c4,
    M_FP_ADDRESS = 0x08e4,
    M_VIEWPORT_HORIZ = 0x0a00,
    M_VIEWPORT_VERT = 0x0a04,
    M_VIEWPORT_OFFSET = 0x0a20,
    M_VIEWPORT_SCALE = 0x0a30,
    M_POLY_OFFSET_FILL = 0x0a68,
    M_DEPTH_FUNC = 0x0a6c,
    M_DEPTH_MASK = 0x0a70,
    M_DEPTH_TEST_ENABLE = 0x0a74,
    M_CLIP_PLANE_ENABLE = 0x1478,
    M_VTXBUF = 0x1680,
    M_VTX_BASE_OFFSET = 0x1738,
    M_VTX_BASE_INDEX = 0x173c,
    M_VTXFMT = 0x1740,
    M_CULL_FACE = 0x1830,
    M_FRONT_FACE = 0x1834,
    M_CULL_FACE_ENABLE = 0x183c,
    M_SHADER_CONTROL = 0x1d60,
    M_RESTART_INDEX_ENABLE = 0x1dac,
    M_VP_START = 0x1ea0,
};

typedef struct module {
    uint64_t key;
    VkShaderModule m;
    uint32_t textures;
} module;

/** @brief An uploaded texture: the key of its unit state and texels, and its image. */
typedef struct texture {
    uint64_t key;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    uint64_t used;
} texture;

typedef struct sampler {
    uint32_t key;
    VkSampler s;
} sampler;

typedef struct pipe {
    uint64_t key;
    VkPipeline p;
} pipe;

typedef struct target {
    uint32_t w, h;
    VkFormat format;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
} target;

/** @brief Everything the pipeline is made from besides the two shader modules. */
typedef struct pipe_state {
    VkPrimitiveTopology topology;
    uint32_t cull_mode, front_face;
    uint32_t depth_test, depth_write, depth_op;
    VkFormat depth_format;
    uint32_t attr_stride[ATTRS];
    VkPipelineColorBlendAttachmentState blend;
} pipe_state;

static struct {
    int tried, ok;
    const rlvk_dev *d;
    VkDevice dev;
    VkQueue queue;
#define X(n) PFN_##n n;
    FNS(X)
#undef X
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    VkDescriptorSetLayout dsl, tsl;
    VkPipelineLayout layout;
    VkDescriptorPool dpool;
    rlvk_buf host;
    module mods[MAX_MODULES];
    uint32_t nmods;
    pipe pipes[MAX_PIPES];
    uint32_t npipes;
    target targets[MAX_TARGETS];
    uint32_t ntargets;
    texture textures[MAX_TEXTURES];
    uint32_t ntextures, next_texture;
    uint64_t draws;
    sampler samplers[MAX_SAMPLERS];
    uint32_t nsamplers;
} g;

static int bring_up(char *why, size_t n)
{
    if (g.tried)
        return g.ok ? 0 : fail(why, n, "the RSX layer has no Vulkan device (see the log)");
    g.tried = 1;
    if (rlnv40_abi() != RLNV40_ABI)
        return fail(why, n, "the NV40 translator's ABI is %u, the runtime's %u", rlnv40_abi(), RLNV40_ABI);
    g.d = rl_vkdev();
    if (!g.d)
        return fail(why, n, "no host Vulkan device");
    g.dev = (VkDevice)(uintptr_t)g.d->device;
    g.queue = (VkQueue)(uintptr_t)g.d->guest_queue;
#define X(name)                                                                                                        \
    g.name = (PFN_##name)(uintptr_t)g.d->vkGetDeviceProcAddr(g.d->device, #name);                                     \
    if (!g.name)                                                                                                       \
        return fail(why, n, "%s is missing", #name);
    FNS(X)
#undef X
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = g.d->family};
    if (g.vkCreateCommandPool(g.dev, &pci, NULL, &g.pool) != VK_SUCCESS)
        return fail(why, n, "vkCreateCommandPool failed");
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = g.pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                       .commandBufferCount = 1};
    if (g.vkAllocateCommandBuffers(g.dev, &cai, &g.cb) != VK_SUCCESS)
        return fail(why, n, "vkAllocateCommandBuffers failed");
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (g.vkCreateFence(g.dev, &fci, NULL, &g.fence) != VK_SUCCESS)
        return fail(why, n, "vkCreateFence failed");
    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, NULL}};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 2,
                                           .pBindings = b};
    if (g.vkCreateDescriptorSetLayout(g.dev, &dci, NULL, &g.dsl) != VK_SUCCESS)
        return fail(why, n, "vkCreateDescriptorSetLayout failed");
    VkDescriptorSetLayoutBinding tb[UNITS];
    for (uint32_t u = 0; u < UNITS; u++)
        tb[u] = (VkDescriptorSetLayoutBinding){u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                               VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo tci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = UNITS,
                                           .pBindings = tb};
    if (g.vkCreateDescriptorSetLayout(g.dev, &tci, NULL, &g.tsl) != VK_SUCCESS)
        return fail(why, n, "vkCreateDescriptorSetLayout failed");
    VkDescriptorSetLayout sets[2] = {g.dsl, g.tsl};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2,
                                      .pSetLayouts = sets};
    if (g.vkCreatePipelineLayout(g.dev, &lci, NULL, &g.layout) != VK_SUCCESS)
        return fail(why, n, "vkCreatePipelineLayout failed");
    VkDescriptorPoolSize size[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
                                    {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, UNITS}};
    VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2,
                                      .poolSizeCount = 2, .pPoolSizes = size};
    if (g.vkCreateDescriptorPool(g.dev, &dpi, NULL, &g.dpool) != VK_SUCCESS)
        return fail(why, n, "vkCreateDescriptorPool failed");
    g.ok = 1;
    rl_log(RL_LOG_INFO, "ps3", "rsx: draws run on %s", g.d->name);
    return 0;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

#define FNV0 0xCBF29CE484222325ull

static VkShaderModule module_of(uint64_t key, const rlnv40_in *in, uint32_t *textures, char *why, size_t n)
{
    for (uint32_t i = 0; i < g.nmods; i++)
        if (g.mods[i].key == key) {
            if (textures)
                *textures = g.mods[i].textures;
            return g.mods[i].m;
        }
    rlnv40_out out;
    char e[512];
    if (rlnv40_translate(in, &out, e, sizeof e) != 0) {
        fail(why, n, "RSX draw: the %s program: %s", in->stage == RLNV40_VERTEX ? "vertex" : "fragment", e);
        return VK_NULL_HANDLE;
    }
    if (textures)
        *textures = out.textures;
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                   .codeSize = 4ull * out.nwords,
                                   .pCode = out.words};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = g.vkCreateShaderModule(g.dev, &ci, NULL, &m);
    rlnv40_free(out.words, out.nwords);
    if (r != VK_SUCCESS) {
        fail(why, n, "vkCreateShaderModule failed (%d)", (int)r);
        return VK_NULL_HANDLE;
    }
    if (g.nmods < MAX_MODULES)
        g.mods[g.nmods++] = (module){key, m, out.textures};
    return m;
}

static int make_image(VkFormat fmt, uint32_t w, uint32_t h, int depth, target *t, char *why, size_t n)
{
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = {w, h, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (g.vkCreateImage(g.dev, &ci, NULL, &t->image) != VK_SUCCESS)
        return fail(why, n, "vkCreateImage %ux%u (format %d) failed", w, h, (int)fmt);
    VkMemoryRequirements req;
    g.vkGetImageMemoryRequirements(g.dev, t->image, &req);
    int type = rl_vkdev_memory_type(g.d, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)type};
    if (type < 0 || g.vkAllocateMemory(g.dev, &ai, NULL, &t->memory) != VK_SUCCESS ||
        g.vkBindImageMemory(g.dev, t->image, t->memory, 0) != VK_SUCCESS)
        return fail(why, n, "no memory for a %ux%u render target", w, h);
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = t->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (g.vkCreateImageView(g.dev, &vi, NULL, &t->view) != VK_SUCCESS)
        return fail(why, n, "vkCreateImageView failed");
    t->w = w;
    t->h = h;
    t->format = fmt;
    return 0;
}

static target *target_of(VkFormat fmt, uint32_t w, uint32_t h, char *why, size_t n)
{
    for (uint32_t i = 0; i < g.ntargets; i++)
        if (g.targets[i].w == w && g.targets[i].h == h && g.targets[i].format == fmt)
            return &g.targets[i];
    if (g.ntargets == MAX_TARGETS) {
        fail(why, n, "RSX draw: more than %u render target shapes", MAX_TARGETS);
        return NULL;
    }
    target *t = &g.targets[g.ntargets];
    if (make_image(fmt, w, h, fmt != VK_FORMAT_R8G8B8A8_UNORM, t, why, n) != 0)
        return NULL;
    g.ntargets++;
    return t;
}

static uint8_t *take(size_t *at, size_t size)
{
    size_t a = (*at + ALIGN - 1) / ALIGN * ALIGN;
    if (a + size > g.host.size)
        return NULL;
    *at = a + size;
    return (uint8_t *)g.host.map + a;
}

static void image_barrier(VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                          VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = src,
                              .dstAccessMask = dst,
                              .oldLayout = from,
                              .newLayout = to,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = img,
                              .subresourceRange = {aspect, 0, 1, 0, 1}};
    g.vkCmdPipelineBarrier(g.cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static float f32_of(uint32_t v)
{
    float f;
    memcpy(&f, &v, 4);
    return f;
}

static float half(uint16_t h)
{
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0x1Fu)
        return f32_of(s | 0x7F800000u | (m << 13));
    if (e == 0) {
        float v = ldexpf((float)m, -24);
        return s ? -v : v;
    }
    return f32_of(s | ((e + 112u) << 23) | (m << 13));
}

/** @brief The GL blend factor enumerant f (gcm_sys.h) as a VkBlendFactor; -1 when it has none. */
static int blend_factor(uint32_t f)
{
    switch (f) {
    case 0x0000: return VK_BLEND_FACTOR_ZERO;
    case 0x0001: return VK_BLEND_FACTOR_ONE;
    case 0x0300: return VK_BLEND_FACTOR_SRC_COLOR;
    case 0x0301: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x0302: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 0x0303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x0304: return VK_BLEND_FACTOR_DST_ALPHA;
    case 0x0305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 0x0306: return VK_BLEND_FACTOR_DST_COLOR;
    case 0x0307: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x0308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x8002: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x8003: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return -1;
    }
}

static int blend_op(uint32_t e)
{
    switch (e) {
    case 0x8006: return VK_BLEND_OP_ADD;
    case 0x8007: return VK_BLEND_OP_MIN;
    case 0x8008: return VK_BLEND_OP_MAX;
    case 0x800a: return VK_BLEND_OP_SUBTRACT;
    case 0x800b: return VK_BLEND_OP_REVERSE_SUBTRACT;
    default: return -1;
    }
}

static int raster_state(const rl_ps3_draw *d, pipe_state *ps, char *why, size_t n)
{
    const uint32_t *r = d->reg;
#define REG(m) r[(m) / 4]
    static const struct {
        uint32_t m;
        const char *name;
    } off[] = {{M_ALPHA_TEST_ENABLE, "alpha test"},          {M_STENCIL_TEST_ENABLE, "stencil test"},
               {M_BACK_STENCIL_TEST_ENABLE, "back stencil"}, {M_LOGIC_OP_ENABLE, "logic op"},
               {M_POLY_OFFSET_FILL, "polygon offset"},       {M_CLIP_PLANE_ENABLE, "user clip planes"},
               {M_BLEND_ENABLE_MRT, "per-target blending"},  {M_RESTART_INDEX_ENABLE, "primitive restart"},
               {M_WINDOW_OFFSET, "a window offset"},         {M_VTX_BASE_OFFSET, "a vertex base offset"},
               {M_VTX_BASE_INDEX, "a vertex base index"}};
    for (size_t i = 0; i < sizeof off / sizeof off[0]; i++)
        if (REG(off[i].m))
            return fail(why, n, "RSX draw: %s (method 0x%04x = 0x%08x) is not modelled", off[i].name, off[i].m,
                        REG(off[i].m));
    switch (d->prim) {
    case 1: ps->topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case 2: ps->topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case 4: ps->topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case 6: ps->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case 5:
    case 7:
    case 8:
    case 9:
    case 10: ps->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    default: return fail(why, n, "RSX draw: primitive %u is not modelled", d->prim);
    }
    if (REG(M_CULL_FACE_ENABLE)) {
        uint32_t cf = REG(M_CULL_FACE);
        ps->cull_mode = cf == 0x0404 ? VK_CULL_MODE_FRONT_BIT
                        : cf == 0x0405 ? VK_CULL_MODE_BACK_BIT
                        : cf == 0x0408 ? VK_CULL_MODE_FRONT_AND_BACK
                                       : 0xFFu;
        if (ps->cull_mode == 0xFFu)
            return fail(why, n, "RSX draw: CULL_FACE 0x%x", cf);
    }
    uint32_t ff = REG(M_FRONT_FACE);
    if (ff != 0 && ff != 0x0900 && ff != 0x0901)
        return fail(why, n, "RSX draw: FRONT_FACE 0x%x", ff);
    ps->front_face = ff == 0x0900 ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    if (REG(M_DEPTH_TEST_ENABLE)) {
        uint32_t f = REG(M_DEPTH_FUNC);
        if (f < 0x0200 || f > 0x0207)
            return fail(why, n, "RSX draw: DEPTH_FUNC 0x%x", f);
        ps->depth_test = 1;
        ps->depth_write = REG(M_DEPTH_MASK) != 0;
        ps->depth_op = f - 0x0200;
        ps->depth_format = (VkFormat)rl_ps3_rsx_vk_depth_format(REG(M_RT_FORMAT));
        if (ps->depth_format == VK_FORMAT_UNDEFINED)
            return fail(why, n, "RSX draw: depth format %u is not modelled (only Z16 1 and Z24S8 2)",
                        (REG(M_RT_FORMAT) >> 5) & 7u);
    }
    uint32_t cm = REG(M_COLOR_MASK);
    ps->blend.colorWriteMask = ((cm >> 16) & 0xFFu ? 1u : 0u) | ((cm >> 8) & 0xFFu ? 2u : 0u) |
                               (cm & 0xFFu ? 4u : 0u) | ((cm >> 24) & 0xFFu ? 8u : 0u);
    if (REG(M_BLEND_ENABLE)) {
        uint32_t s = REG(M_BLEND_SFACTOR), t = REG(M_BLEND_DFACTOR), e = REG(M_BLEND_EQUATION);
        int cs = blend_factor(s & 0xFFFFu), as = blend_factor(s >> 16), cd = blend_factor(t & 0xFFFFu),
            ad = blend_factor(t >> 16), co = blend_op(e & 0xFFFFu), ao = blend_op(e >> 16);
        if (cs < 0 || as < 0 || cd < 0 || ad < 0 || co < 0 || ao < 0)
            return fail(why, n, "RSX draw: blend factors 0x%08x/0x%08x, equation 0x%08x", s, t, e);
        ps->blend.blendEnable = VK_TRUE;
        ps->blend.srcColorBlendFactor = (VkBlendFactor)cs;
        ps->blend.dstColorBlendFactor = (VkBlendFactor)cd;
        ps->blend.colorBlendOp = (VkBlendOp)co;
        ps->blend.srcAlphaBlendFactor = (VkBlendFactor)as;
        ps->blend.dstAlphaBlendFactor = (VkBlendFactor)ad;
        ps->blend.alphaBlendOp = (VkBlendOp)ao;
    }
#undef REG
    return 0;
}

static VkPipeline pipeline(VkShaderModule vs, VkShaderModule fs, const pipe_state *ps, char *why, size_t n)
{
    uint64_t k = fnv(FNV0, &vs, sizeof vs);
    k = fnv(k, &fs, sizeof fs);
    k = fnv(k, ps, sizeof *ps);
    for (uint32_t i = 0; i < g.npipes; i++)
        if (g.pipes[i].key == k)
            return g.pipes[i].p;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs, .pName = "main"},
    };
    VkVertexInputBindingDescription vb[ATTRS];
    VkVertexInputAttributeDescription va[ATTRS];
    for (uint32_t i = 0; i < ATTRS; i++) {
        vb[i] = (VkVertexInputBindingDescription){i, ps->attr_stride[i], VK_VERTEX_INPUT_RATE_VERTEX};
        va[i] = (VkVertexInputAttributeDescription){i, i, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    }
    VkPipelineVertexInputStateCreateInfo vin = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                .vertexBindingDescriptionCount = ATTRS,
                                                .pVertexBindingDescriptions = vb,
                                                .vertexAttributeDescriptionCount = ATTRS,
                                                .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = ps->topology};
    viewport_depth_clip_control dcc = {STYPE_VIEWPORT_DEPTH_CLIP_CONTROL, NULL, VK_TRUE};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .pNext = &dcc,
                                            .viewportCount = 1,
                                            .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = (VkCullModeFlags)ps->cull_mode,
                                                 .frontFace = (VkFrontFace)ps->front_face,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                .depthTestEnable = ps->depth_test,
                                                .depthWriteEnable = ps->depth_write,
                                                .depthCompareOp = (VkCompareOp)ps->depth_op};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1,
                                              .pAttachments = &ps->blend};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 3,
                                           .pDynamicStates = dyn};
    VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &cfmt,
                                        .depthAttachmentFormat = ps->depth_test ? ps->depth_format
                                                                                : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &ri,
                                       .stageCount = 2,
                                       .pStages = st,
                                       .pVertexInputState = &vin,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vp,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb,
                                       .pDynamicState = &dy,
                                       .layout = g.layout};
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = g.vkCreateGraphicsPipelines(g.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    if (r != VK_SUCCESS) {
        fail(why, n, "vkCreateGraphicsPipelines failed (%d)", (int)r);
        return VK_NULL_HANDLE;
    }
    if (g.npipes < MAX_PIPES)
        g.pipes[g.npipes++] = (pipe){k, p};
    return p;
}

/** @brief One component of attribute type t at p (SET_VERTEX_DATA_ARRAY_FORMAT TYPE, gcm_sys.h numbering). */
static int attr_comp(uint32_t t, const uint8_t *p, float *out)
{
    switch (t) {
    case 1: {
        float v = (float)(int16_t)be16(p) / 32767.0f;
        *out = v < -1.0f ? -1.0f : v;
        return 2;
    }
    case 2: *out = f32_of(be32(p)); return 4;
    case 3: *out = half(be16(p)); return 2;
    case 4: *out = (float)p[0] / 255.0f; return 1;
    case 5: *out = (float)(int16_t)be16(p); return 2;
    case 7: *out = (float)p[0]; return 1;
    default: return 0;
    }
}

/** @brief The guest address of an RSX offset in location loc (0 local, 1 main); 0 when it has none. */
static uint8_t *guest_at(uint32_t loc, uint32_t offset, uint64_t bytes)
{
    uint32_t ea = 0;
    if (loc == 0) {
        if ((uint64_t)offset + bytes > RL_PS3_RSX_LOCAL_SIZE)
            return NULL;
        ea = RL_PS3_RSX_LOCAL_BASE + offset;
    } else {
        uint32_t last = 0;
        if (!rl_ps3_rsx_io_address(offset, &ea) ||
            (bytes && !rl_ps3_rsx_io_address(offset + (uint32_t)bytes - 1u, &last)))
            return NULL;
        if (bytes && last - ea != (uint32_t)bytes - 1u)
            return NULL;
    }
    return rl_ps3_mem() + ea;
}

/** @brief The indices of the draw as a triangle, line or point list or a strip (see raster_state). */
static uint32_t *index_list(const rl_ps3_draw *d, uint32_t *count, char *why, size_t n)
{
    const uint32_t *in = d->indices;
    uint32_t c = d->count, out_n = c;
    if (d->prim == 7 || d->prim == 10)
        out_n = c >= 3 ? 3 * (c - 2) : 0;
    else if (d->prim == 8)
        out_n = c / 4 * 6;
    else if (d->prim == 9)
        out_n = c >= 4 ? (c - 2) / 2 * 6 : 0;
    uint32_t *o = malloc(4ull * (out_n ? out_n : 1));
    if (!o) {
        fail(why, n, "RSX draw: no host memory for %u indices", out_n);
        return NULL;
    }
    uint32_t k = 0;
    if (d->prim == 7 || d->prim == 10) {
        for (uint32_t i = 2; i < c; i++) {
            o[k++] = in[0];
            o[k++] = in[i - 1];
            o[k++] = in[i];
        }
    } else if (d->prim == 8) {
        for (uint32_t i = 0; i + 3 < c; i += 4) {
            const uint32_t q[6] = {in[i], in[i + 1], in[i + 2], in[i], in[i + 2], in[i + 3]};
            memcpy(o + k, q, sizeof q);
            k += 6;
        }
    } else if (d->prim == 9) {
        for (uint32_t i = 0; i + 3 < c; i += 2) {
            const uint32_t q[6] = {in[i], in[i + 1], in[i + 3], in[i], in[i + 3], in[i + 2]};
            memcpy(o + k, q, sizeof q);
            k += 6;
        }
    } else {
        memcpy(o, in, 4ull * c);
        k = c;
    }
    *count = k;
    return o;
}

/** @brief A surface's guest bytes and the host image's, both ways (back: host to guest). */
static void copy_color(uint8_t *guest, uint32_t pitch, uint8_t *host, uint32_t w, uint32_t h, int back)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *gp = guest + (size_t)y * pitch + 4u * x, *hp = host + ((size_t)y * w + x) * 4u;
            if (back) {
                gp[0] = hp[3];
                gp[1] = hp[0];
                gp[2] = hp[1];
                gp[3] = hp[2];
            } else {
                hp[0] = gp[1];
                hp[1] = gp[2];
                hp[2] = gp[3];
                hp[3] = gp[0];
            }
        }
}

static void copy_depth(uint8_t *guest, uint32_t pitch, uint8_t *host, uint32_t w, uint32_t h, int z16, int back)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            if (z16) {
                uint8_t *gp = guest + (size_t)y * pitch + 2u * x;
                uint16_t *hp = (uint16_t *)(void *)(host + ((size_t)y * w + x) * 2u);
                if (back) {
                    gp[0] = (uint8_t)(*hp >> 8);
                    gp[1] = (uint8_t)*hp;
                } else
                    *hp = be16(gp);
            } else {
                uint8_t *gp = guest + (size_t)y * pitch + 4u * x;
                uint32_t *hp = (uint32_t *)(void *)(host + ((size_t)y * w + x) * 4u);
                if (back) {
                    uint32_t v = (*hp & 0xFFFFFFu) << 8 | gp[3];
                    gp[0] = (uint8_t)(v >> 24);
                    gp[1] = (uint8_t)(v >> 16);
                    gp[2] = (uint8_t)(v >> 8);
                } else
                    *hp = be32(gp) >> 8;
            }
        }
}

static VkComponentSwizzle swizzle_of(uint32_t s)
{
    static const VkComponentSwizzle map[6] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
                                              VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
    return map[s];
}

static VkFormat texture_format(uint32_t format)
{
    switch (format) {
    case RL_PS3_TEX_DXT1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case RL_PS3_TEX_DXT23: return VK_FORMAT_BC2_UNORM_BLOCK;
    case RL_PS3_TEX_DXT45: return VK_FORMAT_BC3_UNORM_BLOCK;
    default: return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

static void texture_free(texture *x)
{
    if (x->view)
        g.vkDestroyImageView(g.dev, x->view, NULL);
    if (x->image)
        g.vkDestroyImage(g.dev, x->image, NULL);
    if (x->memory)
        g.vkFreeMemory(g.dev, x->memory, NULL);
    memset(x, 0, sizeof *x);
}

/**
 * @brief The image kept for a unit's state and texels (key), made when none is: fresh is then set and the caller
 * uploads the texels. Every earlier draw has finished (each waits for its fence), so the slot a new image takes, round
 * robin among those this draw does not use, is free to destroy.
 */
static texture *texture_of(uint64_t key, const rl_ps3_tex *t, int *fresh, char *why, size_t n)
{
    for (uint32_t i = 0; i < g.ntextures; i++)
        if (g.textures[i].key == key) {
            g.textures[i].used = g.draws;
            return &g.textures[i];
        }
    uint32_t i = g.ntextures;
    if (i == MAX_TEXTURES) {
        do {
            i = g.next_texture;
            g.next_texture = (g.next_texture + 1) % MAX_TEXTURES;
        } while (g.textures[i].used == g.draws);
        texture_free(&g.textures[i]);
    } else
        g.ntextures++;
    texture *x = &g.textures[i];
    VkFormat fmt = texture_format(t->format);
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = {t->width, t->height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (g.vkCreateImage(g.dev, &ci, NULL, &x->image) != VK_SUCCESS) {
        fail(why, n, "vkCreateImage for a %ux%u texture (format %d) failed", t->width, t->height, (int)fmt);
        texture_free(x);
        return NULL;
    }
    VkMemoryRequirements req;
    g.vkGetImageMemoryRequirements(g.dev, x->image, &req);
    int type = rl_vkdev_memory_type(g.d, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)type};
    if (type < 0 || g.vkAllocateMemory(g.dev, &ai, NULL, &x->memory) != VK_SUCCESS ||
        g.vkBindImageMemory(g.dev, x->image, x->memory, 0) != VK_SUCCESS) {
        fail(why, n, "no memory for a %ux%u texture", t->width, t->height);
        texture_free(x);
        return NULL;
    }
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = x->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .components = {swizzle_of(rl_ps3_tex_remap(t->remap, 0)), swizzle_of(rl_ps3_tex_remap(t->remap, 1)),
                       swizzle_of(rl_ps3_tex_remap(t->remap, 2)), swizzle_of(rl_ps3_tex_remap(t->remap, 3))},
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (g.vkCreateImageView(g.dev, &vi, NULL, &x->view) != VK_SUCCESS) {
        fail(why, n, "vkCreateImageView for a texture failed");
        texture_free(x);
        return NULL;
    }
    x->key = key;
    x->used = g.draws;
    *fresh = 1;
    return x;
}

static VkSamplerAddressMode address_of(uint32_t w)
{
    return w == RL_PS3_TEX_REPEAT            ? VK_SAMPLER_ADDRESS_MODE_REPEAT
           : w == RL_PS3_TEX_MIRRORED_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                             : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

/** @brief The sampler of a unit's filters and wrap modes (one level: the LOD range only picks min or mag). */
static VkSampler sampler_of(const rl_ps3_tex *t, char *why, size_t n)
{
    uint32_t key = t->min | t->mag << 4 | t->wrap_s << 8 | t->wrap_t << 12;
    for (uint32_t i = 0; i < g.nsamplers; i++)
        if (g.samplers[i].key == key)
            return g.samplers[i].s;
    if (g.nsamplers == MAX_SAMPLERS) {
        fail(why, n, "RSX draw: more than %u sampler states", MAX_SAMPLERS);
        return VK_NULL_HANDLE;
    }
    VkSamplerCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = t->mag == RL_PS3_TEX_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = t->min == RL_PS3_TEX_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = address_of(t->wrap_s),
        .addressModeV = address_of(t->wrap_t),
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 1000.0f,
    };
    VkSampler s = VK_NULL_HANDLE;
    if (g.vkCreateSampler(g.dev, &ci, NULL, &s) != VK_SUCCESS) {
        fail(why, n, "vkCreateSampler failed");
        return VK_NULL_HANDLE;
    }
    g.samplers[g.nsamplers++] = (sampler){key, s};
    return s;
}

static int draw(const rl_ps3_draw *d, char *why, size_t n)
{
    const uint32_t *r = d->reg;
#define REG(m) r[(m) / 4]
    pipe_state ps;
    memset(&ps, 0, sizeof ps);
    if (raster_state(d, &ps, why, n) != 0)
        return -1;
    uint32_t fmt = REG(M_RT_FORMAT), color = fmt & 0x1Fu;
    if (((fmt >> 8) & 0xFu) != 1u)
        return fail(why, n, "RSX draw: surface type %u (only linear 1)", (fmt >> 8) & 0xFu);
    if ((fmt >> 12) & 0xFu)
        return fail(why, n, "RSX draw: antialiased surfaces (RT_FORMAT 0x%08x)", fmt);
    if (color != 5u && color != 8u)
        return fail(why, n, "RSX draw: colour format %u (only X8R8G8B8 5 and A8R8G8B8 8)", color);
    if ((REG(M_RT_ENABLE) & 0xFu) != 1u)
        return fail(why, n, "RSX draw: render targets 0x%x (only colour target 0)", REG(M_RT_ENABLE));
    uint32_t horiz = REG(M_RT_HORIZ), vert = REG(M_RT_VERT);
    uint32_t w = horiz >> 16, h = vert >> 16;
    if ((horiz & 0xFFFFu) || (vert & 0xFFFFu) || !w || !h)
        return fail(why, n, "RSX draw: a surface clip of %ux%u at %u,%u (only from 0,0)", w, h, horiz & 0xFFFFu,
                    vert & 0xFFFFu);
    uint32_t pitch = REG(M_COLOR0_PITCH);
    uint32_t cloc = REG(M_DMA_COLOR0) == 0xFEED0001u;
    uint8_t *cmem = guest_at(cloc, REG(M_COLOR0_OFFSET), (uint64_t)pitch * (h - 1) + 4ull * w);
    if (!cmem || pitch < 4 * w)
        return fail(why, n, "RSX draw: colour target 0 (offset 0x%08x, pitch %u, %ux%u) is outside its memory",
                    REG(M_COLOR0_OFFSET), pitch, w, h);
    uint32_t zpitch = REG(M_ZETA_PITCH), zbpp = ps.depth_format == VK_FORMAT_D16_UNORM ? 2u : 4u;
    uint8_t *zmem = NULL;
    if (ps.depth_test) {
        zmem = guest_at(REG(M_DMA_ZETA) == 0xFEED0001u, REG(M_ZETA_OFFSET), (uint64_t)zpitch * (h - 1) + zbpp * w);
        if (!zmem || zpitch < zbpp * w)
            return fail(why, n, "RSX draw: the depth target (offset 0x%08x, pitch %u) is outside its memory",
                        REG(M_ZETA_OFFSET), zpitch);
    }
    uint32_t start = REG(M_VP_START);
    uint64_t vkey = fnv(fnv(FNV0, &start, 4), d->vp_slots, 512 * 16);
    rlnv40_in vin = {.stage = RLNV40_VERTEX, .slots = d->vp_slots, .start = start};
    VkShaderModule vs = module_of(vkey, &vin, NULL, why, n);
    if (!vs)
        return -1;
    uint32_t fpa = REG(M_FP_ADDRESS), floc = (fpa & 3u) - 1u, foff = fpa & 0x1FFFFFFCu;
    if (floc > 1u)
        return fail(why, n, "RSX draw: SHADER_PROGRAM 0x%08x names no location", fpa);
    uint32_t favail = floc == 0 ? RL_PS3_RSX_LOCAL_SIZE - foff : 0x100000u - (foff & 0xFFFFFu);
    if (favail > 0x10000u)
        favail = 0x10000u;
    const uint8_t *fbytes = guest_at(floc, foff, favail);
    uint64_t fkey;
    uint32_t fspan;
    if (!fbytes || rlnv40_fp_key(fbytes, favail, &fkey, &fspan) != 0)
        return fail(why, n, "RSX draw: no fragment program ends within 0x%x bytes of SHADER_PROGRAM 0x%08x", favail,
                    fpa);
    uint32_t control = REG(M_SHADER_CONTROL);
    fkey = fnv(fnv(fkey, &control, 4), "fp", 2);
    rlnv40_in fin = {.stage = RLNV40_FRAGMENT, .bytes = fbytes, .nbytes = fspan, .control = control, .colors = 1};
    uint32_t tmask = 0;
    VkShaderModule fs = module_of(fkey, &fin, &tmask, why, n);
    if (!fs)
        return -1;
    rl_ps3_tex tex[UNITS];
    const uint8_t *tsrc[UNITS];
    uint64_t tkey[UNITS], tspan[UNITS];
    size_t tstage = 0;
    g.draws++;
    for (uint32_t u = 0; u < UNITS; u++) {
        if (!(tmask >> u & 1u))
            continue;
        if (rl_ps3_tex_read(r, u, &tex[u], why, n) != 0)
            return -1;
        tspan[u] = rl_ps3_tex_span(&tex[u]);
        tsrc[u] = guest_at(tex[u].loc, tex[u].offset, tspan[u]);
        if (!tsrc[u])
            return fail(why, n, "RSX texture unit %u (offset 0x%08x, %llu bytes) is outside its memory", u,
                        tex[u].offset, (unsigned long long)tspan[u]);
        if (rl_ps3_tex_block_bytes(tex[u].format) && !g_bc)
            return fail(why, n, "RSX texture unit %u: DXT textures need the host's BC texture compression", u);
        tkey[u] = fnv(fnv(FNV0, &tex[u], sizeof tex[u]), tsrc[u], tspan[u]);
        tstage += (rl_ps3_tex_block_bytes(tex[u].format) ? tspan[u] : 4ull * tex[u].width * tex[u].height) + ALIGN;
    }
    uint32_t nidx = 0;
    uint32_t *idx = index_list(d, &nidx, why, n);
    if (!idx)
        return -1;
    uint32_t nvert = 0;
    for (uint32_t i = 0; i < d->count; i++)
        if (d->indices[i] + 1u > nvert)
            nvert = d->indices[i] + 1u;
    uint32_t inline_stride = 0;
    for (uint32_t a = 0; a < ATTRS; a++) {
        uint32_t f = REG(M_VTXFMT + 4u * a), size = (f >> 4) & 0xFu, type = f & 0xFu;
        if (!size)
            continue;
        if (f >> 16) {
            free(idx);
            return fail(why, n, "RSX draw: attribute %u has frequency 0x%x (instancing is not modelled)", a, f >> 16);
        }
        if (type == 6 || type == 0 || type > 7) {
            free(idx);
            return fail(why, n, "RSX draw: attribute %u has type %u (only 1 to 5 and 7)", a, type);
        }
        if (d->inline_words && type != 2) {
            free(idx);
            return fail(why, n, "RSX draw: an inline array with attribute %u of type %u (only float)", a, type);
        }
        inline_stride += 4u * size;
        ps.attr_stride[a] = 16;
    }
    size_t need = 4ull * nidx + (size_t)ATTRS * (16ull * nvert + ALIGN) + 4ull * w * h + 4ull * w * h + 16ull * VP_CONSTS +
                  16ull * FP_SLOTS + 8 * ALIGN + tstage;
    if (g.host.size < need && !rl_vkdev_buf_make(g.d, &g.host, (need + 0xFFFFF) & ~(size_t)0xFFFFF,
                                                 0x1u | 0x2u | 0x10u | 0x40u | 0x80u, true, true)) {
        free(idx);
        return fail(why, n, "RSX draw: no host buffer of %zu bytes", need);
    }
    size_t at = 0;
    uint8_t *base = g.host.map;
    uint8_t *ip = take(&at, 4ull * nidx);
    memcpy(ip, idx, 4ull * nidx);
    free(idx);
    VkDeviceSize voff[ATTRS];
    uint32_t inline_at = 0;
    for (uint32_t a = 0; a < ATTRS; a++) {
        uint32_t f = REG(M_VTXFMT + 4u * a), size = (f >> 4) & 0xFu, type = f & 0xFu, stride = (f >> 8) & 0xFFu;
        if (!size) {
            float *v = (float *)(void *)take(&at, 16);
            memcpy(v, d->attr[a], 16);
            voff[a] = (VkDeviceSize)((uint8_t *)v - base);
            continue;
        }
        float *v = (float *)(void *)take(&at, 16ull * nvert);
        voff[a] = (VkDeviceSize)((uint8_t *)v - base);
        const uint8_t *src = NULL;
        uint32_t vb = REG(M_VTXBUF + 4u * a);
        if (!d->inline_words) {
            uint32_t csz = type == 2 ? 4u : type == 4 || type == 7 ? 1u : 2u;
            src = guest_at(vb >> 31, vb & 0x0FFFFFFFu, nvert ? (uint64_t)stride * (nvert - 1) + csz * size : 0);
            if (nvert && !src)
                return fail(why, n, "RSX draw: attribute %u's array (0x%08x, stride %u, %u vertices) is outside its memory",
                            a, vb, stride, nvert);
        }
        for (uint32_t i = 0; i < nvert; i++) {
            float c[4] = {0, 0, 0, 1};
            for (uint32_t k = 0; k < size && k < 4; k++) {
                if (d->inline_words) {
                    uint32_t word = (size_t)i * (inline_stride / 4) + inline_at + k;
                    c[k] = word < d->ninline ? f32_of(d->inline_words[word]) : 0.0f;
                } else {
                    uint32_t csz = type == 2 ? 4u : type == 4 || type == 7 ? 1u : 2u;
                    attr_comp(type, src + (size_t)i * stride + csz * k, &c[k]);
                }
            }
            memcpy(v + 4ull * i, c, 16);
        }
        inline_at += size;
    }
    uint8_t *vc = take(&at, 16ull * VP_CONSTS), *fc = take(&at, 16ull * FP_SLOTS);
    memcpy(vc, d->vp_consts, 16ull * VP_CONSTS);
    memset(fc, 0, 16ull * FP_SLOTS);
    for (uint32_t s = 0; s < fspan / 16 && s < FP_SLOTS; s++)
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t word = be32(fbytes + 16u * s + 4u * k);
            word = word << 16 | word >> 16;
            memcpy(fc + 16u * s + 4u * k, &word, 4);
        }
    uint8_t *cl = take(&at, 4ull * w * h);
    copy_color(cmem, pitch, cl, w, h, 0);
    uint8_t *zl = NULL;
    if (zmem) {
        zl = take(&at, (size_t)zbpp * w * h);
        copy_depth(zmem, zpitch, zl, w, h, zbpp == 2, 0);
    }
    pipe_state pkey = ps;
    VkPipeline pl = pipeline(vs, fs, &pkey, why, n);
    if (!pl)
        return -1;
    target *ct = target_of(VK_FORMAT_R8G8B8A8_UNORM, w, h, why, n), *zt = NULL;
    if (!ct)
        return -1;
    if (zmem && !(zt = target_of(ps.depth_format, w, h, why, n)))
        return -1;
    texture *tx[UNITS];
    VkSampler tsm[UNITS];
    uint8_t *tstg[UNITS];
    for (uint32_t u = 0; u < UNITS; u++) {
        tstg[u] = NULL;
        if (!(tmask >> u & 1u))
            continue;
        int fresh = 0;
        if (!(tx[u] = texture_of(tkey[u], &tex[u], &fresh, why, n)) || !(tsm[u] = sampler_of(&tex[u], why, n)))
            return -1;
        if (!fresh)
            continue;
        if (rl_ps3_tex_block_bytes(tex[u].format)) {
            tstg[u] = take(&at, tspan[u]);
            memcpy(tstg[u], tsrc[u], tspan[u]);
        } else {
            tstg[u] = take(&at, 4ull * tex[u].width * tex[u].height);
            rl_ps3_tex_to_rgba(&tex[u], tsrc[u], tstg[u]);
        }
    }
    rl_vkdev_buf_flush(g.d, &g.host);
    VkBuffer hb = (VkBuffer)(uintptr_t)g.host.buffer;
    g.vkResetDescriptorPool(g.dev, g.dpool, 0);
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = g.dpool,
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &g.dsl};
    if (g.vkAllocateDescriptorSets(g.dev, &dai, &set) != VK_SUCCESS)
        return fail(why, n, "vkAllocateDescriptorSets failed");
    VkDescriptorBufferInfo bi[2] = {{hb, (VkDeviceSize)(vc - base), 16ull * VP_CONSTS},
                                    {hb, (VkDeviceSize)(fc - base), 16ull * FP_SLOTS}};
    VkWriteDescriptorSet wr[2];
    for (uint32_t i = 0; i < 2; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
                                       .dstBinding = i, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[i]};
    g.vkUpdateDescriptorSets(g.dev, 2, wr, 0, NULL);
    VkDescriptorSet tset = VK_NULL_HANDLE;
    if (tmask) {
        VkDescriptorSetAllocateInfo tai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                           .descriptorPool = g.dpool,
                                           .descriptorSetCount = 1,
                                           .pSetLayouts = &g.tsl};
        if (g.vkAllocateDescriptorSets(g.dev, &tai, &tset) != VK_SUCCESS)
            return fail(why, n, "vkAllocateDescriptorSets failed");
        VkDescriptorImageInfo ii[UNITS];
        VkWriteDescriptorSet tw[UNITS];
        uint32_t k = 0;
        for (uint32_t u = 0; u < UNITS; u++) {
            if (!(tmask >> u & 1u))
                continue;
            ii[k] = (VkDescriptorImageInfo){tsm[u], tx[u]->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            tw[k] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = tset,
                                           .dstBinding = u, .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                           .pImageInfo = &ii[k]};
            k++;
        }
        g.vkUpdateDescriptorSets(g.dev, k, tw, 0, NULL);
    }
    float ox = f32_of(REG(M_VIEWPORT_OFFSET)), oy = f32_of(REG(M_VIEWPORT_OFFSET + 4)),
          oz = f32_of(REG(M_VIEWPORT_OFFSET + 8));
    float sx = f32_of(REG(M_VIEWPORT_SCALE)), sy = f32_of(REG(M_VIEWPORT_SCALE + 4)),
          sz = f32_of(REG(M_VIEWPORT_SCALE + 8));
    VkViewport vp = {ox - sx, oy - sy, 2 * sx, 2 * sy, oz - sz, oz + sz};
    if (!(sx > 0) || !(vp.minDepth >= 0 && vp.minDepth <= 1 && vp.maxDepth >= 0 && vp.maxDepth <= 1))
        return fail(why, n, "RSX draw: viewport scale %g,%g,%g offset %g,%g,%g is not modelled", sx, sy, sz, ox, oy,
                    oz);
    int32_t x0 = 0, y0 = 0, x1 = (int32_t)w, y1 = (int32_t)h;
    const uint32_t rects[2] = {M_SCISSOR_HORIZ, M_VIEWPORT_HORIZ};
    for (int i = 0; i < 2; i++) {
        if (!d->written[rects[i] / 4])
            continue;
        uint32_t hz = REG(rects[i]), vt = REG(rects[i] + 4);
        int32_t ax = (int32_t)(hz & 0xFFFFu), ay = (int32_t)(vt & 0xFFFFu);
        int32_t bx = ax + (int32_t)(hz >> 16), by = ay + (int32_t)(vt >> 16);
        x0 = ax > x0 ? ax : x0;
        y0 = ay > y0 ? ay : y0;
        x1 = bx < x1 ? bx : x1;
        y1 = by < y1 ? by : y1;
    }
    if (x1 < x0)
        x1 = x0;
    if (y1 < y0)
        y1 = y0;
    VkRect2D sc = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    g.vkResetCommandBuffer(g.cb, 0);
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    g.vkBeginCommandBuffer(g.cb, &cbi);
    for (uint32_t u = 0; u < UNITS; u++) {
        if (!tstg[u])
            continue;
        VkBufferImageCopy tc = {.bufferOffset = (VkDeviceSize)(tstg[u] - base),
                                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                .imageExtent = {tex[u].width, tex[u].height, 1}};
        image_barrier(tx[u]->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        g.vkCmdCopyBufferToImage(g.cb, hb, tx[u]->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &tc);
        image_barrier(tx[u]->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }
    VkBufferImageCopy cc = {.bufferOffset = (VkDeviceSize)(cl - base),
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {w, h, 1}};
    VkBufferImageCopy zc = {.bufferOffset = zl ? (VkDeviceSize)(zl - base) : 0,
                            .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                            .imageExtent = {w, h, 1}};
    image_barrier(ct->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    g.vkCmdCopyBufferToImage(g.cb, hb, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cc);
    image_barrier(ct->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (zt) {
        image_barrier(zt->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        g.vkCmdCopyBufferToImage(g.cb, hb, zt->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &zc);
        image_barrier(zt->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
    }
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = ct->view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo za = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = zt ? zt->view : VK_NULL_HANDLE,
                                    .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo rinfo = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = {{0, 0}, {w, h}},
                             .layerCount = 1,
                             .colorAttachmentCount = 1,
                             .pColorAttachments = &ca,
                             .pDepthAttachment = zt ? &za : NULL};
    g.vkCmdBeginRendering(g.cb, &rinfo);
    g.vkCmdBindPipeline(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    g.vkCmdSetViewport(g.cb, 0, 1, &vp);
    g.vkCmdSetScissor(g.cb, 0, 1, &sc);
    uint32_t bcol = REG(M_BLEND_COLOR);
    const float bc[4] = {(float)((bcol >> 16) & 0xFFu) / 255.0f, (float)((bcol >> 8) & 0xFFu) / 255.0f,
                         (float)(bcol & 0xFFu) / 255.0f, (float)(bcol >> 24) / 255.0f};
    g.vkCmdSetBlendConstants(g.cb, bc);
    g.vkCmdBindDescriptorSets(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &set, 0, NULL);
    if (tset)
        g.vkCmdBindDescriptorSets(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 1, 1, &tset, 0, NULL);
    VkBuffer hbs[ATTRS];
    for (uint32_t a = 0; a < ATTRS; a++)
        hbs[a] = hb;
    g.vkCmdBindVertexBuffers(g.cb, 0, ATTRS, hbs, voff);
    g.vkCmdBindIndexBuffer(g.cb, hb, (VkDeviceSize)(ip - base), VK_INDEX_TYPE_UINT32);
    if (nidx)
        g.vkCmdDrawIndexed(g.cb, nidx, 1, 0, 0, 0);
    g.vkCmdEndRendering(g.cb);
    image_barrier(ct->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    g.vkCmdCopyImageToBuffer(g.cb, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hb, 1, &cc);
    if (zt) {
        image_barrier(zt->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        g.vkCmdCopyImageToBuffer(g.cb, zt->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hb, 1, &zc);
    }
    VkMemoryBarrier hbar = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    g.vkCmdPipelineBarrier(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hbar, 0, NULL, 0,
                           NULL);
    g.vkEndCommandBuffer(g.cb);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g.cb};
    g.vkResetFences(g.dev, 1, &g.fence);
    rl_vkdev_guest_queue_lock();
    VkResult res = rl_vkdev_result(g.vkQueueSubmit(g.queue, 1, &si, g.fence));
    rl_vkdev_guest_queue_unlock();
    if (res != VK_SUCCESS)
        return fail(why, n, "vkQueueSubmit failed (%d)", (int)res);
    res = rl_vkdev_result(g.vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, ~0ull));
    if (res != VK_SUCCESS)
        return fail(why, n, "the draw's fence failed (%d)", (int)res);
    res = rl_vkdev_read_begin(g.d, &g.host);
    if (res != VK_SUCCESS)
        return fail(why, n, "draw readback failed (%d)", (int)res);
    copy_color(cmem, pitch, cl, w, h, 1);
    if (zt)
        copy_depth(zmem, zpitch, zl, w, h, zbpp == 2, 1);
    rl_vkdev_read_end();
#undef REG
    return 0;
}

int rl_ps3_rsx_vk_draw(const rl_ps3_draw *d, char *why, size_t n)
{
    if (bring_up(why, n) != 0)
        return -1;
    return draw(d, why, n);
}

#endif
