/**
 * @file gx2_vk.c
 * @brief GX2 draws on the host's Vulkan device (the core's, vkdev.h).
 *
 * A draw runs the way the R7xx 3D engine would run it from the register state GX2 left (AMD's R6xx/R7xx 3D
 * register guide, as gpus/latte tabulates it in latte_regs.h): the vertex program with GX2's fetch shader and the
 * pixel program are translated by the R700 translator (gpus/r700c, rlr7.h); the colour buffer CB_COLOR0_* and the
 * depth buffer DB_DEPTH_* are read out of guest memory in their tiled layouts (surface.c), drawn into, and written
 * back, so the CPU-side clears and scan-buffer copies keep working on the same bytes. Raster state comes from
 * PA_CL_VPORT_* (viewport), PA_SC_*_SCISSOR (scissors), PA_CL_CLIP_CNTL (clip space), PA_SU_SC_MODE_CNTL
 * (culling), DB_DEPTH_CONTROL (depth),
 * CB_COLOR_CONTROL / CB_BLEND* / CB_TARGET_MASK (colour) and VGT_PRIMITIVE_TYPE.
 *
 * A target without blending never passes through the host's float-to-UNORM conversion: the pixel program converts
 * each export by the colour block's rule for its CB_COLORn_INFO (gpus/r700/src/export.rs, from AMD's register guide;
 * unconfirmed on hardware) and writes the integer through an R8G8B8A8_UINT image. A target with blending on is drawn
 * through its UNORM view with the host's blender configured from CB_BLEND*_CONTROL and CB_BLEND_RED..ALPHA
 * (gpus/r700/src/blend.rs): the guide gives no blend-unit precision, so it is approximate, not proven exact. A state
 * Vulkan cannot express stops the draw with its name. RELIFT_WIIU_EXPORT_RAW=<dir> (diagnostic) also keeps each colour buffer's
 * exported floats, before the conversion, as <dir>/raw-<base>.bin (RGBA32 words per pixel, row-major at the buffer's
 * pitch, 0xffffffff where nothing was drawn), rewritten after each draw.
 *
 * Exact only: any state this file does not model (MSAA, stencil, alpha test, polygon offset, user clip
 * planes, logic ops other than copy, other colour or depth formats) stops the draw with its name rather than drawing
 * something close. Each draw is one submit that the CPU waits for; batching comes when a title needs it.
 */
#include "gx2.h"
#include "gx2_gpu.h"

#include "present.h"
#include "vkdev.h"
#include "vkg_types.h"

#ifndef VK_NULL_HANDLE
#define VK_NULL_HANDLE NULL
#endif

#ifdef RL_WIIU_R700
#include "rlr7.h"
#endif

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "GPU words in guest memory are read as host words");

/* VK_EXT_depth_clip_control (not in the generated header). */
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

/* R7xx PA_CL_CLIP_CNTL bits the R6xx guide does not list. */
#define CLIP_DX_RASTERIZATION_KILL (1u << 22)
#define CLIP_ZCLIP_NEAR_DISABLE (1u << 26)
#define CLIP_ZCLIP_FAR_DISABLE (1u << 27)

#define FIELD(reg, f, v) (((v) & LATTE_##reg##__##f##_MASK) >> LATTE_##reg##__##f##_SHIFT)

#define FNS(X)                                                                                                         \
    X(vkCreateImageView)                                                                                               \
    X(vkDestroyImageView)                                                                                              \
    X(vkCreateGraphicsPipelines)                                                                                       \
    X(vkCmdBeginRendering)                                                                                             \
    X(vkCmdEndRendering)                                                                                               \
    X(vkCmdSetViewport)                                                                                                \
    X(vkCmdSetScissor)                                                                                                 \
    X(vkCmdSetBlendConstants)                                                                                          \
    X(vkCmdDraw)                                                                                                       \
    X(vkCmdDrawIndexed)                                                                                                \
    X(vkCmdBindIndexBuffer)                                                                                            \
    X(vkCmdBindPipeline)                                                                                               \
    X(vkCmdBindDescriptorSets)                                                                                         \
    X(vkCmdPipelineBarrier)                                                                                            \
    X(vkCmdCopyImage)                                                                                                \
    X(vkCmdClearColorImage)                                                                                          \
    X(vkCmdBlitImage)                                                                                                \
    X(vkDestroyImage)                                                                                                \
    X(vkFreeMemory)                                                                                                  \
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
    X(vkBindImageMemory)

static depth_clip_control_features g_clip_feat = {STYPE_DEPTH_CLIP_CONTROL_FEATURES, NULL, VK_TRUE};
static VkPhysicalDeviceDynamicRenderingFeatures g_dyn_feat = {
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, NULL, VK_TRUE};

static bool device_hook(void *user, rl_vkdev_build *b)
{
    (void)user;
    if (!rl_vkdev_add_ext(b, "VK_EXT_depth_clip_control"))
        return false;
    g_clip_feat.pNext = &g_dyn_feat;
    rl_vkdev_chain(b, &g_clip_feat);
    return true;
}

void rl_wiiu_gpu_require(void)
{
    static int once;
    if (once++)
        return;
    rl_vkdev_require("the Wii U GX2 layer", (1u << 22) | (3u << 12), 1u /* VK_QUEUE_GRAPHICS_BIT */, device_hook, NULL);
}

static int fail(char *why, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
    return -1;
}

#ifdef RL_WIIU_R700

/* ---- the device ---- */

#define MAX_PIPES 64u
#define MAX_MODULES 64u
#define MAX_TARGETS 8u
/** @brief Descriptor bindings (gpus/r700 README): constants at 0, fetch constants at 30, attribute buffers 32.. */
#define B_CONSTS 0u
#define B_FETCH_CONSTS 30u
#define B_FETCH 32u
#define ALIGN 256u

typedef struct module {
    uint64_t key;
    VkShaderModule m;
} module;

typedef struct pipe {
    uint64_t key;
    VkPipeline p;
} pipe;

typedef struct target {
    uint32_t base, pitch, height, format, tile;
    bool scan_valid;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    /* RELIFT_WIIU_EXPORT_RAW: the exported floats (R32G32B32A32_UINT), and whether they were cleared yet. */
    VkImage raw;
    VkDeviceMemory raw_memory;
    VkImageView raw_view;
    int raw_ready;
} target;

typedef struct scan_image {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    uint32_t w, h;
} scan_image;

static struct {
    pthread_mutex_t lock;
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
    VkDescriptorSetLayout dsl[2];
    VkPipelineLayout layout;
    VkDescriptorPool dpool;
    rlvk_buf host, upload_buffer;
    scan_image scan[RL_SCREENS * 3], upload[RL_SCREENS], canvas;
    module mods[MAX_MODULES];
    uint32_t nmods;
    pipe pipes[MAX_PIPES];
    uint32_t npipes;
    target targets[MAX_TARGETS];
    uint32_t ntargets;
    uint32_t draws;
    const char *raw_dir;
} g = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int bring_up(char *why, size_t n)
{
    if (g.tried)
        return g.ok ? 0 : fail(why, n, "the GX2 layer has no Vulkan device (see the log)");
    g.tried = 1;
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
    /* Set 0: the vertex stage (constants, fetch constants, attribute buffers); set 1: the pixel stage's constants. */
    VkDescriptorSetLayoutBinding vb[2 + RL_GX2_ATTRIB_BUFFERS], pb[1];
    vb[0] = (VkDescriptorSetLayoutBinding){B_CONSTS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL};
    vb[1] = (VkDescriptorSetLayoutBinding){B_FETCH_CONSTS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT,
                                           NULL};
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++)
        vb[2 + i] = (VkDescriptorSetLayoutBinding){B_FETCH + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                   VK_SHADER_STAGE_VERTEX_BIT, NULL};
    pb[0] = (VkDescriptorSetLayoutBinding){B_CONSTS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                           NULL};
    VkDescriptorSetLayoutCreateInfo dci[2] = {
        {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2 + RL_GX2_ATTRIB_BUFFERS,
         .pBindings = vb},
        {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = pb},
    };
    for (int i = 0; i < 2; i++)
        if (g.vkCreateDescriptorSetLayout(g.dev, &dci[i], NULL, &g.dsl[i]) != VK_SUCCESS)
            return fail(why, n, "vkCreateDescriptorSetLayout failed");
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2,
                                      .pSetLayouts = g.dsl};
    if (g.vkCreatePipelineLayout(g.dev, &lci, NULL, &g.layout) != VK_SUCCESS)
        return fail(why, n, "vkCreatePipelineLayout failed");
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RL_GX2_ATTRIB_BUFFERS}};
    VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2,
                                      .poolSizeCount = 2, .pPoolSizes = sizes};
    if (g.vkCreateDescriptorPool(g.dev, &dpi, NULL, &g.dpool) != VK_SUCCESS)
        return fail(why, n, "vkCreateDescriptorPool failed");
    g.raw_dir = getenv("RELIFT_WIIU_EXPORT_RAW");
    if (g.raw_dir && !*g.raw_dir)
        g.raw_dir = NULL;
    g.ok = 1;
    rl_log(RL_LOG_INFO, "wiiu", "gx2: draws run on %s", g.d->name);
    if (g.raw_dir)
        rl_log(RL_LOG_INFO, "wiiu", "gx2: exported colours before conversion go to %s", g.raw_dir);
    return 0;
}

/* ---- shader modules ---- */

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

#define FNV0 0xCBF29CE484222325ull

/** @brief The program at a SQ_PGM_START register value (256-byte units) and size (8-byte units) in guest memory. */
static const uint32_t *program(uint8_t *mem, uint32_t start, uint32_t size, uint32_t *nwords)
{
    *nwords = size * 2;
    return (const uint32_t *)(const void *)(mem + ((uint64_t)start << 8));
}

static VkShaderModule shader(const rlr7_in *in, char *why, size_t n)
{
    uint64_t k = fnv(FNV0, &in->stage, sizeof in->stage);
    k = fnv(k, in->words, 4ull * in->nwords);
    k = fnv(k, in->fetch ? (const void *)in->fetch : (const void *)"", 4ull * in->nfetch);
    k = fnv(k, &in->num_gprs, 4);
    k = fnv(k, in->vtx_semantics, 4ull * in->nvtx);
    k = fnv(k, in->param_semantics, 4ull * in->nparams);
    k = fnv(k, in->ps_input_cntl, 4ull * in->ninputs);
    k = fnv(k, &in->set, 4);
    k = fnv(k, in->locations, 2 * 256);
    k = fnv(k, in->cb_color_info ? (const void *)in->cb_color_info : (const void *)"", 4ull * in->ncolor);
    k = fnv(k, &in->cb_color_control, 4);
    k = fnv(k, &in->raw_exports, 4);
    for (uint32_t i = 0; i < g.nmods; i++)
        if (g.mods[i].key == k)
            return g.mods[i].m;
    uint32_t *spv = NULL, nspv = 0;
    char e[512];
    if (rlr7_translate(in, &spv, &nspv, e, sizeof e) != 0) {
        snprintf(why, n, "the %s program: %s", in->stage == RLR7_VERTEX ? "vertex" : "pixel", e);
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = 4ull * nspv,
                                   .pCode = spv};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = g.vkCreateShaderModule(g.dev, &ci, NULL, &m);
    rlr7_free(spv, nspv);
    if (r != VK_SUCCESS) {
        snprintf(why, n, "vkCreateShaderModule failed (%d)", (int)r);
        return VK_NULL_HANDLE;
    }
    if (g.nmods < MAX_MODULES)
        g.mods[g.nmods++] = (module){k, m};
    return m;
}

/* ---- render targets ---- */

/** @brief A tiled surface as a render target: its layout and the Vulkan image kept for it. */
typedef struct surface {
    uint32_t base, pitch, height, tile, depth;
    rl_wiiu_surf_info info;
} surface;

static int surface_of(surface *s, uint32_t base256, uint32_t size_reg, uint32_t tile, int depth, char *why, size_t n)
{
    s->base = base256 << 8;
    s->pitch = ((size_reg & 0x3FFu) + 1) * 8;
    uint32_t tiles = (size_reg >> 10 & 0xFFFFFu) + 1;
    s->height = tiles * 64 / s->pitch;
    s->tile = tile;
    s->depth = depth;
    rl_wiiu_surf_in in = {.width = s->pitch, .height = s->height, .slices = 1, .bpp = 32, .samples = 1,
                          .tile_mode = tile, .depth = depth};
    if (rl_wiiu_surface_info(&in, &s->info) != 0 || s->info.pitch != s->pitch || s->info.height != s->height ||
        s->info.tile_mode != tile)
        return fail(why, n, "a %s buffer of pitch %u, height %u, tile mode %u has no layout of that size",
                    depth ? "depth" : "colour", s->pitch, s->height, tile);
    uint32_t ps, bs;
    rl_wiiu_surface_swizzles(s->base >> 8, &ps, &bs);
    if (ps || bs)
        return fail(why, n, "a %s buffer at 0x%08x with pipe/bank swizzle %u/%u", depth ? "depth" : "colour", s->base,
                    ps, bs);
    return 0;
}

/** @brief A device-local 2D image and its view; 0, or -1 with the reason. */
static int make_image(VkFormat fmt, uint32_t w, uint32_t h, int depth, VkImage *img, VkDeviceMemory *mem,
                      VkImageView *view, char *why, size_t n)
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
    if (g.vkCreateImage(g.dev, &ci, NULL, img) != VK_SUCCESS)
        return fail(why, n, "vkCreateImage %ux%u failed", w, h);
    VkMemoryRequirements req;
    g.vkGetImageMemoryRequirements(g.dev, *img, &req);
    int type = rl_vkdev_memory_type(g.d, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)type};
    if (type < 0 || g.vkAllocateMemory(g.dev, &ai, NULL, mem) != VK_SUCCESS ||
        g.vkBindImageMemory(g.dev, *img, *mem, 0) != VK_SUCCESS)
        return fail(why, n, "no memory for a %ux%u render target", w, h);
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = *img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (g.vkCreateImageView(g.dev, &vi, NULL, view) != VK_SUCCESS)
        return fail(why, n, "vkCreateImageView failed");
    return 0;
}

static target *target_of(const surface *s, VkFormat fmt, char *why, size_t n)
{
    for (uint32_t i = 0; i < g.ntargets; i++) {
        target *t = &g.targets[i];
        if (t->base == s->base && t->pitch == s->pitch && t->height == s->height && t->tile == s->tile && t->format == (uint32_t)fmt)
            return t;
    }
    if (g.ntargets == MAX_TARGETS) {
        fail(why, n, "more than %u render targets", MAX_TARGETS);
        return NULL;
    }
    target *t = &g.targets[g.ntargets];
    *t = (target){.base = s->base, .pitch = s->pitch, .height = s->height, .format = (uint32_t)fmt, .tile = s->tile};
    int depth = fmt == VK_FORMAT_D32_SFLOAT;
    if (make_image(fmt, s->pitch, s->height, depth, &t->image, &t->memory, &t->view, why, n) != 0)
        return NULL;
    if (g.raw_dir && !depth &&
        make_image(VK_FORMAT_R32G32B32A32_UINT, s->pitch, s->height, 0, &t->raw, &t->raw_memory, &t->raw_view, why,
                   n) != 0)
        return NULL;
    g.ntargets++;
    return t;
}

/** @brief Copies a tiled surface's 32-bit elements into (or, with back set, out of) a row-major buffer. */
static void detile(const surface *s, uint8_t *mem, uint8_t *lin, int back)
{
    for (uint32_t y = 0; y < s->height; y++)
        for (uint32_t x = 0; x < s->pitch; x++) {
            uint8_t *g_px = mem + s->base + rl_wiiu_surface_addr(x, y, 0, 0, &s->info, 1, s->depth, 0, 0);
            uint8_t *l_px = lin + ((size_t)y * s->pitch + x) * 4;
            if (back)
                memcpy(g_px, l_px, 4);
            else
                memcpy(l_px, g_px, 4);
        }
}

/* ---- state ---- */

static uint32_t R(const rl_wiiu_draw *d, uint32_t off) { return d->ctx[(off - 0x28000u) / 4]; }

static float F(const rl_wiiu_draw *d, uint32_t off)
{
    uint32_t v = R(d, off);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

/** @brief Everything the pipeline is made from, besides the two shader modules. */
typedef struct pipe_state {
    VkPrimitiveTopology topology;
    uint32_t negative_one_to_one, discard;
    uint32_t depth_test, depth_write, depth_op, has_depth;
    uint32_t cull_mode, front_face;
    VkPipelineColorBlendAttachmentState blend;
} pipe_state;

static int topology(uint32_t prim, VkPrimitiveTopology *t)
{
    switch (prim) {
    case 1: *t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; return 0;
    case 2: *t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; return 0;
    case 3: *t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; return 0;
    case 4: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; return 0;
    case 5: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; return 0;
    case 6: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; return 0;
    default: return -1;
    }
}

/** @brief Checks the state this file does not model and fills ps; 0, or -1 with what is not modelled. */
static int raster_state(const rl_wiiu_draw *d, pipe_state *ps, char *why, size_t n)
{
    memset(ps, 0, sizeof *ps);
    if (topology(d->prim, &ps->topology) != 0)
        return fail(why, n, "primitive type 0x%x", d->prim);
    uint32_t clip = R(d, LATTE_PA_CL_CLIP_CNTL);
    if (clip & (0x3Fu | LATTE_PA_CL_CLIP_CNTL__CLIP_DISABLE_MASK | CLIP_ZCLIP_NEAR_DISABLE | CLIP_ZCLIP_FAR_DISABLE))
        return fail(why, n, "PA_CL_CLIP_CNTL 0x%08x (user clip planes, clipping or z clipping off)", clip);
    ps->negative_one_to_one = !(clip & LATTE_PA_CL_CLIP_CNTL__DX_CLIP_SPACE_DEF_MASK);
    ps->discard = (clip & CLIP_DX_RASTERIZATION_KILL) != 0;
    uint32_t vte = R(d, LATTE_PA_CL_VTE_CNTL);
    const uint32_t vte_want = 0x3Fu | LATTE_PA_CL_VTE_CNTL__VTX_W0_FMT_MASK;
    if ((vte & (vte_want | LATTE_PA_CL_VTE_CNTL__VTX_XY_FMT_MASK | LATTE_PA_CL_VTE_CNTL__VTX_Z_FMT_MASK)) != vte_want)
        return fail(why, n, "PA_CL_VTE_CNTL 0x%08x (only the full viewport transform with a perspective divide)", vte);
    uint32_t vtx = R(d, LATTE_PA_SU_VTX_CNTL);
    if (!(vtx & LATTE_PA_SU_VTX_CNTL__PIX_CENTER_MASK))
        return fail(why, n, "PA_SU_VTX_CNTL 0x%08x (D3D pixel centres)", vtx);
    /* Culling (R6xx guide PA_SU_SC_MODE_CNTL: CULL_FRONT, CULL_BACK; FACE 0 "positive cross product is front
     * (CCW)", 1 CW). The Vulkan framebuffer here is Latte's window space (the viewport below is the guide's
     * SCALE * ndc + OFFSET, y growing down the surface), and Vulkan's facing is taken in framebuffer space, so
     * FACE maps to VK_FRONT_FACE_COUNTER_CLOCKWISE / CLOCKWISE as named: a triangle counter-clockwise in clip
     * space (y up) is front under FACE 0. Checked against Cemu by the gx2_cull frame test. */
    uint32_t mode = R(d, LATTE_PA_SU_SC_MODE_CNTL);
    ps->cull_mode = (mode & LATTE_PA_SU_SC_MODE_CNTL__CULL_FRONT_MASK ? VK_CULL_MODE_FRONT_BIT : 0) |
                    (mode & LATTE_PA_SU_SC_MODE_CNTL__CULL_BACK_MASK ? VK_CULL_MODE_BACK_BIT : 0);
    ps->front_face = mode & LATTE_PA_SU_SC_MODE_CNTL__FACE_MASK ? VK_FRONT_FACE_CLOCKWISE
                                                                 : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if (mode & (LATTE_PA_SU_SC_MODE_CNTL__POLY_MODE_MASK | LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_FRONT_ENABLE_MASK |
                LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_BACK_ENABLE_MASK |
                LATTE_PA_SU_SC_MODE_CNTL__POLY_OFFSET_PARA_ENABLE_MASK |
                LATTE_PA_SU_SC_MODE_CNTL__VTX_WINDOW_OFFSET_ENABLE_MASK))
        return fail(why, n, "PA_SU_SC_MODE_CNTL 0x%08x (polygon modes, offsets or window offset)", mode);
    if (R(d, LATTE_SX_ALPHA_TEST_CONTROL) & LATTE_SX_ALPHA_TEST_CONTROL__ALPHA_TEST_ENABLE_MASK)
        return fail(why, n, "alpha test");
    uint32_t dc = R(d, LATTE_DB_DEPTH_CONTROL);
    if (dc & (LATTE_DB_DEPTH_CONTROL__STENCIL_ENABLE_MASK | LATTE_DB_DEPTH_CONTROL__BACKFACE_ENABLE_MASK))
        return fail(why, n, "stencil (DB_DEPTH_CONTROL 0x%08x)", dc);
    ps->depth_test = FIELD(DB_DEPTH_CONTROL, Z_ENABLE, dc);
    ps->depth_write = FIELD(DB_DEPTH_CONTROL, Z_WRITE_ENABLE, dc);
    ps->depth_op = FIELD(DB_DEPTH_CONTROL, ZFUNC, dc); /* FRAG_NEVER..FRAG_ALWAYS = VK_COMPARE_OP_NEVER..ALWAYS */
    uint32_t cc = R(d, LATTE_CB_COLOR_CONTROL);
    /* Blending, fog, dither and degamma: blend.rs and the colour export rule decide (draw() asks rlr7_blend). */
    if (FIELD(CB_COLOR_CONTROL, ROP3, cc) != 0xCC || FIELD(CB_COLOR_CONTROL, SPECIAL_OP, cc) != 0 ||
        (cc & LATTE_CB_COLOR_CONTROL__MULTIWRITE_ENABLE_MASK))
        return fail(why, n, "CB_COLOR_CONTROL 0x%08x (only ROP3 copy, normal writes)", cc);
    uint32_t smask = R(d, LATTE_CB_SHADER_MASK) & 0xF, tmask = R(d, LATTE_CB_TARGET_MASK) & 0xF;
    if (smask != 0xF && smask != 0)
        return fail(why, n, "CB_SHADER_MASK 0x%x (components replaced with zero)", smask);
    if (R(d, LATTE_CB_SHADER_MASK) & ~0xFu)
        return fail(why, n, "more than one render target (CB_SHADER_MASK 0x%08x)", R(d, LATTE_CB_SHADER_MASK));
    ps->blend.colorWriteMask = smask ? tmask : 0;
    return 0;
}

static VkPipeline pipeline(VkShaderModule vs, VkShaderModule fs, const pipe_state *ps, VkFormat cfmt, char *why,
                           size_t n)
{
    uint64_t k = fnv(FNV0, &vs, sizeof vs);
    k = fnv(k, &fs, sizeof fs);
    k = fnv(k, ps, sizeof *ps);
    k = fnv(k, &cfmt, sizeof cfmt);
    for (uint32_t i = 0; i < g.npipes; i++)
        if (g.pipes[i].key == k)
            return g.pipes[i].p;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs, .pName = "main"},
    };
    VkPipelineVertexInputStateCreateInfo vin = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = ps->topology};
    viewport_depth_clip_control dcc = {STYPE_VIEWPORT_DEPTH_CLIP_CONTROL, NULL, VK_TRUE};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .pNext = ps->negative_one_to_one ? &dcc : NULL,
                                            .viewportCount = 1,
                                            .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .rasterizerDiscardEnable = ps->discard,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = (VkCullModeFlags)ps->cull_mode,
                                                 .frontFace = (VkFrontFace)ps->front_face,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                .depthTestEnable = ps->has_depth && ps->depth_test,
                                                .depthWriteEnable = ps->has_depth && ps->depth_write,
                                                .depthCompareOp = (VkCompareOp)ps->depth_op};
    /* Attachment 1 (RELIFT_WIIU_EXPORT_RAW): the exported floats, all four words (the program's location 1). */
    uint32_t natt = g.raw_dir ? 2 : 1;
    VkPipelineColorBlendAttachmentState att[2] = {ps->blend, {.colorWriteMask = 0xF}};
    VkFormat fmts[2] = {cfmt, VK_FORMAT_R32G32B32A32_UINT};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = natt,
                                              .pAttachments = att};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 3,
                                           .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = natt,
                                        .pColorAttachmentFormats = fmts,
                                        .depthAttachmentFormat = ps->has_depth ? VK_FORMAT_D32_SFLOAT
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
        snprintf(why, n, "vkCreateGraphicsPipelines failed (%d)", (int)r);
        return VK_NULL_HANDLE;
    }
    if (g.npipes < MAX_PIPES)
        g.pipes[g.npipes++] = (pipe){k, p};
    return p;
}

/** @brief The scissor rectangle: the screen, window and generic scissors intersected (no window offset). */
static int scissor(const rl_wiiu_draw *d, uint32_t w, uint32_t h, VkRect2D *out, char *why, size_t n)
{
    if (R(d, LATTE_PA_SC_WINDOW_OFFSET))
        return fail(why, n, "a window offset (PA_SC_WINDOW_OFFSET 0x%08x)", R(d, LATTE_PA_SC_WINDOW_OFFSET));
    int32_t x0 = 0, y0 = 0, x1 = (int32_t)w, y1 = (int32_t)h;
    const uint32_t tl[3] = {LATTE_PA_SC_SCREEN_SCISSOR_TL, LATTE_PA_SC_WINDOW_SCISSOR_TL, LATTE_PA_SC_GENERIC_SCISSOR_TL};
    for (int i = 0; i < 3; i++) {
        uint32_t a = R(d, tl[i]), b = R(d, tl[i] + 4);
        int32_t ax = (int32_t)(a & 0x7FFF), ay = (int32_t)(a >> 16 & 0x7FFF);
        int32_t bx = (int32_t)(b & 0x7FFF), by = (int32_t)(b >> 16 & 0x7FFF);
        x0 = ax > x0 ? ax : x0;
        y0 = ay > y0 ? ay : y0;
        x1 = bx < x1 ? bx : x1;
        y1 = by < y1 ? by : y1;
    }
    if (x1 < x0)
        x1 = x0;
    if (y1 < y0)
        y1 = y0;
    *out = (VkRect2D){{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return 0;
}

/** @brief Bytes reserved in the host buffer at *at, aligned; NULL when it does not fit. */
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

static void clear_scan_image(scan_image *im)
{
    if (im->view)
        g.vkDestroyImageView(g.dev, im->view, NULL);
    if (im->image)
        g.vkDestroyImage(g.dev, im->image, NULL);
    if (im->memory)
        g.vkFreeMemory(g.dev, im->memory, NULL);
    *im = (scan_image){0};
}

static bool scan_image_size(scan_image *im, uint32_t w, uint32_t h)
{
    if (im->image && im->w == w && im->h == h)
        return true;
    clear_scan_image(im);
    char why[160];
    if (make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 0, &im->image, &im->memory, &im->view, why, sizeof why)) {
        rl_log(RL_LOG_WARN, "wiiu", "gx2 scanout: %s", why);
        clear_scan_image(im);
        return false;
    }
    im->w = w;
    im->h = h;
    return true;
}

static bool scan_begin(void)
{
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    return g.vkResetCommandBuffer(g.cb, 0) == VK_SUCCESS && g.vkBeginCommandBuffer(g.cb, &bi) == VK_SUCCESS;
}

static bool scan_submit(void)
{
    if (g.vkEndCommandBuffer(g.cb) != VK_SUCCESS || g.vkResetFences(g.dev, 1, &g.fence) != VK_SUCCESS)
        return false;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g.cb};
    rl_vkdev_guest_queue_lock();
    VkResult r = g.vkQueueSubmit(g.queue, 1, &si, g.fence);
    rl_vkdev_guest_queue_unlock();
    return r == VK_SUCCESS && g.vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, ~0ull) == VK_SUCCESS;
}

static const VkImageSubresourceLayers scan_layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

static void scan_dst(VkImage image)
{
    image_barrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void scan_src(VkImage image)
{
    image_barrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void scan_copy(VkImage src, VkImage dst, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy)
{
    VkImageCopy region = {.srcSubresource = scan_layer, .dstSubresource = scan_layer,
                          .dstOffset = {(int32_t)dx, (int32_t)dy, 0}, .extent = {w, h, 1}};
    g.vkCmdCopyImage(g.cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &region);
}

static void scan_place(const scan_image *src, VkImage dst, const rl_screens_place *p)
{
    if (src->w == p->w && src->h == p->h) {
        scan_copy(src->image, dst, src->w, src->h, p->x, p->y);
        return;
    }
    VkImageBlit blit = {.srcSubresource = scan_layer, .dstSubresource = scan_layer,
                        .srcOffsets = {{0, 0, 0}, {(int32_t)src->w, (int32_t)src->h, 1}},
                        .dstOffsets = {{(int32_t)p->x, (int32_t)p->y, 0},
                                       {(int32_t)(p->x + p->w), (int32_t)(p->y + p->h), 1}}};
    g.vkCmdBlitImage(g.cb, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     1, &blit, VK_FILTER_NEAREST);
}

static void invalidate_targets(uint32_t addr, uint32_t bytes)
{
    for (unsigned i = 0; i < g.ntargets; i++) {
        target *t = &g.targets[i];
        if ((uint64_t)t->base + t->pitch * (uint64_t)t->height * 4 > addr &&
            (uint64_t)addr + bytes > t->base)
            t->scan_valid = false;
    }
}

/** @brief Reads the already-linear Vulkan image, never mapping or reading back a scan surface. */
static bool snapshot(unsigned slot, uint32_t addr, uint32_t pitch, uint32_t h, uint32_t tile, uint32_t w, uint32_t lines)
{
    if (!g.ok || slot >= RL_SCREENS * 3 || !w || !lines || w > pitch || lines > h)
        return false;
    target *t = NULL;
    for (unsigned i = 0; i < g.ntargets; i++) {
        target *candidate = &g.targets[i];
        if (candidate->scan_valid && candidate->base == addr && candidate->pitch == pitch && candidate->height == h &&
            candidate->tile == tile) {
            t = candidate;
            break;
        }
    }
    if (!t)
        return false;
    scan_image *dst = &g.scan[slot];
    if (!scan_image_size(dst, w, lines) || !scan_begin())
        return false;
    scan_dst(dst->image);
    scan_copy(t->image, dst->image, w, lines, 0, 0);
    scan_src(dst->image);
    return scan_submit();
}

static bool compose_scan(const rl_screens_picture *plan, VkImage dst, const int slots[RL_SCREENS],
                         const rl_screens_frame frames[RL_SCREENS])
{
    VkDeviceSize offsets[RL_SCREENS] = {0};
    size_t bytes = 0;
    for (unsigned i = 0; i < RL_SCREENS; i++) {
        if (!plan->place[i].shown || slots[i] >= 0 || !frames[i].rgb)
            continue;
        offsets[i] = bytes;
        bytes += (size_t)frames[i].width * frames[i].height * 4;
        if (!scan_image_size(&g.upload[i], frames[i].width, frames[i].height))
            return false;
    }
    if (bytes && g.upload_buffer.size < bytes &&
        !rl_vkdev_buf_make(g.d, &g.upload_buffer, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false))
        return false;
    if (!scan_image_size(&g.canvas, plan->width, plan->height) || !scan_begin())
        return false;
    const VkImage canvas = g.canvas.image;
    scan_dst(canvas);
    VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    g.vkCmdClearColorImage(g.cb, canvas, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    image_barrier(canvas, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    for (unsigned i = 0; i < RL_SCREENS; i++) {
        if (!plan->place[i].shown)
            continue;
        if (slots[i] >= 0) {
            scan_place(&g.scan[slots[i]], canvas, &plan->place[i]);
        } else if (frames[i].rgb) {
            const rl_screens_frame *f = &frames[i];
            scan_image *upload = &g.upload[i];
            uint8_t *out = (uint8_t *)g.upload_buffer.map + offsets[i];
            for (size_t j = 0, count = (size_t)f->height * f->width; j < count; j++, out += 4) {
                memcpy(out, f->rgb + j * 3, 3);
                out[3] = 255;
            }
            const VkBufferImageCopy copy = {.bufferOffset = offsets[i], .imageSubresource = scan_layer,
                                            .imageExtent = {f->width, f->height, 1}};
            scan_dst(upload->image);
            g.vkCmdCopyBufferToImage(g.cb, (VkBuffer)(uintptr_t)g.upload_buffer.buffer, upload->image,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            scan_src(upload->image);
            scan_place(upload, canvas, &plan->place[i]);
        }
    }
    if (bytes)
        rl_vkdev_buf_flush(g.d, &g.upload_buffer);
    scan_src(canvas);
    scan_dst(dst);

    scan_copy(canvas, dst, plan->width, plan->height, 0, 0);
    scan_src(dst);
    return scan_submit();
}

static int draw(const rl_wiiu_draw *d, uint8_t *mem, char *why, size_t n)
{
    /* Colour buffer 0. */
    uint32_t info = R(d, LATTE_CB_COLOR_n_INFO(0));
    uint32_t fmt = FIELD(CB_COLOR_n_INFO, FORMAT, info);
    /* The image holds the buffer's bytes; the pixel program writes the components the colour block makes. Which
     * number types and CB states have a defined conversion is the translator's call (it names the others). */
    if (fmt != 0x1A || FIELD(CB_COLOR_n_INFO, COMP_SWAP, info) != 0 || FIELD(CB_COLOR_n_INFO, ENDIAN, info) != 0)
        return fail(why, n, "colour buffer CB_COLOR0_INFO 0x%08x (only COLOR_8_8_8_8, SWAP_STD)", info);
    /* Blending on: the host converts and blends through the UNORM view (approximate); else the export rule's UINT view. */
    rlr7_blend_state bl;
    uint32_t cc0 = R(d, LATTE_CB_COLOR_CONTROL);
    /* GX2 writes CB_BLEND<n>_CONTROL only and never PER_MRT_BLEND (Cemu reads the per-target registers as well):
     * the target's own register, not the guide's CB_BLEND_CONTROL fallback. */
    uint32_t bctl = R(d, LATTE_CB_BLEND_n_CONTROL(0));
    char berr[256];
    if (rlr7_blend(cc0, info, bctl, 0, &bl, berr, sizeof berr) != 0)
        return fail(why, n, "%s", berr);
    VkFormat cfmt = bl.enable ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_UINT;
    surface cs, zs;
    if (surface_of(&cs, R(d, LATTE_CB_COLOR_n_BASE(0)), R(d, LATTE_CB_COLOR_n_SIZE(0)),
                   FIELD(CB_COLOR_n_INFO, ARRAY_MODE, info), 0, why, n) != 0)
        return -1;
    pipe_state ps;
    if (raster_state(d, &ps, why, n) != 0)
        return -1;
    if (bl.enable) {
        /* rlr7_blend gives VkBlendFactor / VkBlendOp numbers. */
        ps.blend.blendEnable = VK_TRUE;
        ps.blend.srcColorBlendFactor = (VkBlendFactor)bl.color_src;
        ps.blend.dstColorBlendFactor = (VkBlendFactor)bl.color_dst;
        ps.blend.colorBlendOp = (VkBlendOp)bl.color_op;
        ps.blend.srcAlphaBlendFactor = (VkBlendFactor)bl.alpha_src;
        ps.blend.dstAlphaBlendFactor = (VkBlendFactor)bl.alpha_dst;
        ps.blend.alphaBlendOp = (VkBlendOp)bl.alpha_op;
    }
    /* Depth buffer, when the depth test or depth writes are on. */
    if (ps.depth_test || ps.depth_write) {
        uint32_t dinfo = R(d, LATTE_DB_DEPTH_INFO);
        if (FIELD(DB_DEPTH_INFO, FORMAT, dinfo) != 6)
            return fail(why, n, "depth buffer DB_DEPTH_INFO 0x%08x (only DEPTH_32_FLOAT)", dinfo);
        if (surface_of(&zs, R(d, LATTE_DB_DEPTH_BASE), R(d, LATTE_DB_DEPTH_SIZE), FIELD(DB_DEPTH_INFO, ARRAY_MODE, dinfo),
                       1, why, n) != 0)
            return -1;
        ps.has_depth = 1;
    }
    /* Programs. */
    uint32_t nvs, nps, nfs = 0;
    const uint32_t *vsw = program(mem, R(d, LATTE_SQ_PGM_START_VS), R(d, LR_SQ_PGM_SIZE_VS), &nvs);
    const uint32_t *psw = program(mem, R(d, LATTE_SQ_PGM_START_PS), R(d, LR_SQ_PGM_SIZE_PS), &nps);
    const uint32_t *fsw = R(d, LR_SQ_PGM_SIZE_FS) ? program(mem, R(d, LATTE_SQ_PGM_START_FS), R(d, LR_SQ_PGM_SIZE_FS), &nfs)
                                                   : NULL;
    uint32_t vsem[32], params[40], cntl[32];
    for (uint32_t i = 0; i < 32; i++)
        vsem[i] = R(d, LATTE_SQ_VTX_SEMANTIC_n(i)) & 0xFF;
    for (uint32_t i = 0; i < 10; i++)
        for (uint32_t b = 0; b < 4; b++)
            params[4 * i + b] = R(d, LATTE_SPI_VS_OUT_ID_n(i)) >> (8 * b) & 0xFF;
    uint32_t nexp = FIELD(SPI_VS_OUT_CONFIG, VS_EXPORT_COUNT, R(d, LATTE_SPI_VS_OUT_CONFIG)) + 1;
    uint32_t in0 = R(d, LATTE_SPI_PS_IN_CONTROL_0);
    uint32_t nin = FIELD(SPI_PS_IN_CONTROL_0, NUM_INTERP, in0);
    if (in0 & (LATTE_SPI_PS_IN_CONTROL_0__POSITION_ENA_MASK | LATTE_SPI_PS_IN_CONTROL_0__PARAM_GEN_MASK) ||
        R(d, LATTE_SPI_PS_IN_CONTROL_1) & (LATTE_SPI_PS_IN_CONTROL_1__FRONT_FACE_ENA_MASK |
                                            LATTE_SPI_PS_IN_CONTROL_1__GEN_INDEX_PIX_MASK) ||
        R(d, LATTE_SPI_INTERP_CONTROL_0))
        return fail(why, n, "pixel inputs SPI_PS_IN_CONTROL 0x%08x/0x%08x (position, face, point sprites)", in0,
                    R(d, LATTE_SPI_PS_IN_CONTROL_1));
    int16_t loc[256];
    for (int i = 0; i < 256; i++)
        loc[i] = -1;
    for (uint32_t i = 0; i < nin; i++) {
        cntl[i] = R(d, LATTE_SPI_PS_INPUT_CNTL_n(i));
        uint32_t sem = cntl[i] & 0xFF;
        for (uint32_t p = 0; p < nexp && p < 40; p++)
            if (params[p] == sem && loc[sem] < 0)
                loc[sem] = (int16_t)i;
    }
    rlr7_in vin = {.stage = RLR7_VERTEX, .words = vsw, .nwords = nvs, .fetch = fsw, .nfetch = nfs,
                   .num_gprs = R(d, LATTE_SQ_PGM_RESOURCES_VS) & 0xFF, .vtx_semantics = vsem, .nvtx = 32,
                   .param_semantics = params, .nparams = 40, .set = 0, .locations = loc};
    rlr7_in pin = {.stage = RLR7_PIXEL, .words = psw, .nwords = nps, .num_gprs = R(d, LATTE_SQ_PGM_RESOURCES_PS) & 0xFF,
                   .ps_input_cntl = cntl, .ninputs = nin, .set = 1, .locations = loc, .cb_color_info = &info,
                   .ncolor = 1, .cb_color_control = R(d, LATTE_CB_COLOR_CONTROL), .raw_exports = g.raw_dir ? 1u : 0u};
    VkShaderModule vs = shader(&vin, why, n);
    if (!vs)
        return -1;
    VkShaderModule fs = shader(&pin, why, n);
    if (!fs)
        return -1;
    VkPipeline pl = pipeline(vs, fs, &ps, cfmt, why, n);
    if (!pl)
        return -1;
    target *ct = target_of(&cs, cfmt, why, n), *zt = NULL;
    if (!ct)
        return -1;
    if (ps.has_depth && !(zt = target_of(&zs, VK_FORMAT_D32_SFLOAT, why, n)))
        return -1;
    /* Host data: the colour (and depth) buffer, constants, attribute buffers, indices. */
    size_t csize = (size_t)cs.pitch * cs.height * 4, zsize = ps.has_depth ? (size_t)zs.pitch * zs.height * 4 : 0;
    size_t rsize = g.raw_dir ? (size_t)cs.pitch * cs.height * 16 : 0;
    size_t need = csize + zsize + rsize + 3 * 4096 + RL_GX2_ATTRIB_BUFFERS * ALIGN + (d->indices ? 4ull * d->count : 0) + 8 * ALIGN;
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++)
        if (FIELD(SQ_VTX_CONSTANT_WORD6_0, TYPE, d->attrib[i][6]) == 3)
            need += (size_t)d->attrib[i][1] + 1 + 4 + ALIGN;
    if (g.host.size < need && !rl_vkdev_buf_make(g.d, &g.host, (need + 0xFFFFF) & ~(size_t)0xFFFFF,
                                                 0x1u | 0x2u | 0x10u | 0x20u | 0x40u /* index */, true, true))
        return fail(why, n, "no host buffer of %zu bytes", need);
    size_t at = 0;
    uint8_t *cl = take(&at, csize);
    size_t c_off = (size_t)(cl - (uint8_t *)g.host.map);
    detile(&cs, mem, cl, 0);
    size_t z_off = 0;
    uint8_t *zl = NULL;
    if (zt) {
        zl = take(&at, zsize);
        z_off = (size_t)(zl - (uint8_t *)g.host.map);
        detile(&zs, mem, zl, 0);
    }
    uint8_t *rl = rsize ? take(&at, rsize) : NULL;
    size_t r_off = rl ? (size_t)(rl - (uint8_t *)g.host.map) : 0;
    uint8_t *vc = take(&at, 4096), *pc = take(&at, 4096), *fc = take(&at, 34 * 16);
    memcpy(vc, d->vs_consts, 4096);
    memcpy(pc, d->ps_consts, 4096);
    uint32_t fconst[34][4];
    memset(fconst, 0, sizeof fconst);
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++) {
        memcpy(fconst[2 * i], d->attrib[i], 16);
        memcpy(fconst[2 * i + 1], d->attrib[i] + 4, 12);
    }
    fconst[32][0] = d->base_vertex;
    fconst[32][1] = d->start_instance;
    memcpy(fc, fconst, sizeof fconst);
    VkDescriptorBufferInfo bi[3 + RL_GX2_ATTRIB_BUFFERS];
    VkBuffer hb = (VkBuffer)(uintptr_t)g.host.buffer;
    bi[0] = (VkDescriptorBufferInfo){hb, (VkDeviceSize)(vc - (uint8_t *)g.host.map), 4096};
    bi[1] = (VkDescriptorBufferInfo){hb, (VkDeviceSize)(fc - (uint8_t *)g.host.map), 34 * 16};
    bi[2] = (VkDescriptorBufferInfo){hb, (VkDeviceSize)(pc - (uint8_t *)g.host.map), 4096};
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++) {
        const uint32_t *res = d->attrib[i];
        size_t size = 4;
        uint8_t *p;
        if (FIELD(SQ_VTX_CONSTANT_WORD6_0, TYPE, res[6]) == 3) { /* SQ_TEX_VTX_VALID_BUFFER */
            size = (size_t)res[1] + 1;
            p = take(&at, size + 4);
            memcpy(p, mem + res[0], size);
            memset(p + size, 0, 4);
            size += 4;
        } else {
            p = take(&at, 4);
            memset(p, 0, 4);
        }
        bi[3 + i] = (VkDescriptorBufferInfo){hb, (VkDeviceSize)(p - (uint8_t *)g.host.map), (size + 3) & ~(size_t)3};
    }
    size_t i_off = 0;
    if (d->indices) {
        uint8_t *ip = take(&at, 4ull * d->count);
        memcpy(ip, d->indices, 4ull * d->count);
        i_off = (size_t)(ip - (uint8_t *)g.host.map);
    }
    rl_vkdev_buf_flush(g.d, &g.host);
    g.vkResetDescriptorPool(g.dev, g.dpool, 0);
    VkDescriptorSet sets[2];
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = g.dpool,
                                       .descriptorSetCount = 2,
                                       .pSetLayouts = g.dsl};
    if (g.vkAllocateDescriptorSets(g.dev, &dai, sets) != VK_SUCCESS)
        return fail(why, n, "vkAllocateDescriptorSets failed");
    VkWriteDescriptorSet w[3 + RL_GX2_ATTRIB_BUFFERS];
    w[0] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0],
                                  .dstBinding = B_CONSTS, .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[0]};
    w[1] = w[0];
    w[1].dstBinding = B_FETCH_CONSTS;
    w[1].pBufferInfo = &bi[1];
    w[2] = w[0];
    w[2].dstSet = sets[1];
    w[2].pBufferInfo = &bi[2];
    for (uint32_t i = 0; i < RL_GX2_ATTRIB_BUFFERS; i++) {
        w[3 + i] = w[0];
        w[3 + i].dstBinding = B_FETCH + i;
        w[3 + i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[3 + i].pBufferInfo = &bi[3 + i];
    }
    g.vkUpdateDescriptorSets(g.dev, 3 + RL_GX2_ATTRIB_BUFFERS, w, 0, NULL);
    /* Viewport (R6xx guide: window = SCALE * ndc + OFFSET) and scissor. */
    float xs = F(d, LATTE_PA_CL_VPORT_XSCALE_n(0)), xo = F(d, LATTE_PA_CL_VPORT_XOFFSET_n(0));
    float ys = F(d, LATTE_PA_CL_VPORT_YSCALE_n(0)), yo = F(d, LATTE_PA_CL_VPORT_YOFFSET_n(0));
    float zsc = F(d, LATTE_PA_CL_VPORT_ZSCALE_n(0)), zo = F(d, LATTE_PA_CL_VPORT_ZOFFSET_n(0));
    VkViewport vp = {xo - xs, yo - ys, 2 * xs, 2 * ys, 0, 0};
    if (ps.negative_one_to_one) {
        vp.minDepth = zo - zsc;
        vp.maxDepth = zo + zsc;
    } else {
        vp.minDepth = zo;
        vp.maxDepth = zo + zsc;
    }
    if (!(vp.minDepth >= 0 && vp.minDepth <= 1 && vp.maxDepth >= 0 && vp.maxDepth <= 1))
        return fail(why, n, "a depth range outside [0, 1] (ZSCALE %g, ZOFFSET %g)", zsc, zo);
    VkRect2D sc;
    if (scissor(d, cs.pitch, cs.height, &sc, why, n) != 0)
        return -1;
    /* Record. */
    g.vkResetCommandBuffer(g.cb, 0);
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    g.vkBeginCommandBuffer(g.cb, &cbi);
    VkBufferImageCopy cc = {.bufferOffset = c_off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {cs.pitch, cs.height, 1}};
    VkBufferImageCopy zc = {.bufferOffset = z_off, .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                            .imageExtent = {zs.pitch, zs.height, 1}};
    image_barrier(ct->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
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
    if (rl) {
        image_barrier(ct->raw, VK_IMAGE_ASPECT_COLOR_BIT,
                      ct->raw_ready ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
    VkRenderingAttachmentInfo cas[2] = {ca,
                                        {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                         .imageView = ct->raw_view,
                                         .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         .loadOp = ct->raw_ready ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                         .clearValue = {.color = {.uint32 = {~0u, ~0u, ~0u, ~0u}}}}};
    VkRenderingAttachmentInfo za = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = zt ? zt->view : VK_NULL_HANDLE,
                                    .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    uint32_t rw = cs.pitch, rh = cs.height;
    if (zt) {
        rw = zs.pitch < rw ? zs.pitch : rw;
        rh = zs.height < rh ? zs.height : rh;
    }
    VkRenderingInfo rinfo = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = {{0, 0}, {rw, rh}},
                             .layerCount = 1,
                             .colorAttachmentCount = rl ? 2 : 1,
                             .pColorAttachments = cas,
                             .pDepthAttachment = zt ? &za : NULL};
    g.vkCmdBeginRendering(g.cb, &rinfo);
    g.vkCmdBindPipeline(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    g.vkCmdSetViewport(g.cb, 0, 1, &vp);
    g.vkCmdSetScissor(g.cb, 0, 1, &sc);
    const float bc[4] = {F(d, LATTE_CB_BLEND_RED), F(d, LATTE_CB_BLEND_GREEN), F(d, LATTE_CB_BLEND_BLUE),
                         F(d, LATTE_CB_BLEND_ALPHA)};
    g.vkCmdSetBlendConstants(g.cb, bc);
    g.vkCmdBindDescriptorSets(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 2, sets, 0, NULL);
    if (d->indices) {
        g.vkCmdBindIndexBuffer(g.cb, hb, i_off, VK_INDEX_TYPE_UINT32);
        g.vkCmdDrawIndexed(g.cb, d->count, d->instances, 0, 0, 0);
    } else
        g.vkCmdDraw(g.cb, d->count, d->instances, 0, 0);
    g.vkCmdEndRendering(g.cb);
    image_barrier(ct->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    g.vkCmdCopyImageToBuffer(g.cb, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hb, 1, &cc);
    if (rl) {
        image_barrier(ct->raw, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy rc = cc;
        rc.bufferOffset = r_off;
        g.vkCmdCopyImageToBuffer(g.cb, ct->raw, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hb, 1, &rc);
        ct->raw_ready = 1;
    }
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
    VkResult r = rl_vkdev_result(g.vkQueueSubmit(g.queue, 1, &si, g.fence));
    rl_vkdev_guest_queue_unlock();
    if (r != VK_SUCCESS)
        return fail(why, n, "vkQueueSubmit failed (%d)", (int)r);
    r = rl_vkdev_result(g.vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, ~0ull));
    if (r != VK_SUCCESS)
        return fail(why, n, "the draw's fence failed (%d)", (int)r);
    /* Stage all planes as a unit. Guest stores and dump I/O must not block
     * publication of loss or see a partial read after invalidate fails. */
    uint8_t *pixels = malloc(csize + zsize + rsize);
    if (!pixels)
        return fail(why, n, "no draw readback staging buffer");
    r = rl_vkdev_read_begin(g.d, &g.host);
    if (r != VK_SUCCESS) {
        free(pixels);
        return fail(why, n, "draw readback failed (%d)", (int)r);
    }
    memcpy(pixels, cl, csize);
    if (zt)
        memcpy(pixels + csize, zl, zsize);
    if (rl)
        memcpy(pixels + csize + zsize, rl, rsize);
    rl_vkdev_read_end();
    detile(&cs, mem, pixels, 1);
    if (zt)
        detile(&zs, mem, pixels + csize, 1);
    if (rl) {
        char path[4096];
        snprintf(path, sizeof path, "%s/raw-%08x.bin", g.raw_dir, cs.base);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(pixels + csize + zsize, 1, rsize, f) != rsize)
            rl_log(RL_LOG_WARN, "wiiu", "gx2: cannot write %s", path);
        if (f)
            fclose(f);
    }
    free(pixels);
    invalidate_targets(cs.base, (uint32_t)csize);
    ct->scan_valid = true;
    g.draws++;
    return 0;
}

#endif

int rl_wiiu_gpu_draw(const rl_wiiu_draw *d, uint8_t *mem, char *why, size_t n)
{
#ifdef RL_WIIU_R700
    pthread_mutex_lock(&g.lock);
    int rc = bring_up(why, n);
    if (rc == 0)
        rc = draw(d, mem, why, n);
    pthread_mutex_unlock(&g.lock);
    return rc;
#else
    (void)d;
    (void)mem;
    return fail(why, n, "this build has no R700 shader translator (make R700_LIB=<librelift_gpu_r700c.a>)");
#endif
}
bool rl_wiiu_gpu_scan_copy(unsigned slot, uint32_t addr, uint32_t pitch, uint32_t h, uint32_t tile,
                            uint32_t width, uint32_t lines)
{
#ifdef RL_WIIU_R700
    pthread_mutex_lock(&g.lock);
    bool copied = snapshot(slot, addr, pitch, h, tile, width, lines);
    pthread_mutex_unlock(&g.lock);
    return copied;
#else
    (void)slot; (void)addr; (void)pitch; (void)h; (void)tile; (void)width; (void)lines;
    return false;
#endif
}

bool rl_wiiu_gpu_scan_rgb(unsigned slot, uint8_t *rgb, uint32_t width, uint32_t height)
{
#ifdef RL_WIIU_R700
    if (slot >= RL_SCREENS * 3)
        return false;
    pthread_mutex_lock(&g.lock);
    const scan_image *src = &g.scan[slot];
    const size_t pixels = (size_t)width * height;
    bool ok = false;

    if (g.ok && src->image && src->w == width && src->h == height && pixels <= g.host.size / 4 && scan_begin()) {
        VkBufferImageCopy region = {.imageSubresource = scan_layer, .imageExtent = {width, height, 1}};
        g.vkCmdCopyImageToBuffer(g.cb, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                 (VkBuffer)(uintptr_t)g.host.buffer, 1, &region);
        VkMemoryBarrier ready = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                 .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        g.vkCmdPipelineBarrier(g.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                               1, &ready, 0, NULL, 0, NULL);
        if (scan_submit() && rl_vkdev_read_begin(g.d, &g.host) == VK_SUCCESS) {
            const uint8_t *rgba = g.host.map;
            for (size_t i = 0; i < pixels; i++)
                memcpy(rgb + i * 3, rgba + i * 4, 3);
            rl_vkdev_read_end();
            ok = true;
        }
    }
    pthread_mutex_unlock(&g.lock);
    return ok;
#else
    (void)slot; (void)rgb; (void)width; (void)height;
    return false;
#endif
}

void rl_wiiu_gpu_written(uint32_t addr, uint32_t bytes)
{
#ifdef RL_WIIU_R700
    pthread_mutex_lock(&g.lock);
    invalidate_targets(addr, bytes);
    pthread_mutex_unlock(&g.lock);
#else
    (void)addr; (void)bytes;
#endif
}

void rl_wiiu_gpu_present(rl_present *p, const rl_screens_picture *plan, const int slots[RL_SCREENS],
                          const rl_screens_frame frames[RL_SCREENS])
{
#ifdef RL_WIIU_R700
    rl_present_slot slot;
    bool busy;
    if (!p || !rl_present_slot_try_begin(p, plan->width, plan->height, &slot, &busy))
        return;
    pthread_mutex_lock(&g.lock);
    bool composed = compose_scan(plan, (VkImage)(uintptr_t)slot.image, slots, frames);
    pthread_mutex_unlock(&g.lock);
    if (composed)
        rl_present_slot_end(p, &slot, plan->width, plan->height);
    else
        rl_present_slot_abort(p, &slot);
#else
    (void)p; (void)plan; (void)slots; (void)frames;
#endif
}

void rl_wiiu_gpu_scan_reset(void)
{
#ifdef RL_WIIU_R700
    pthread_mutex_lock(&g.lock);
    if (g.ok) {
        for (unsigned i = 0; i < RL_SCREENS * 3; i++)
            clear_scan_image(&g.scan[i]);
        for (unsigned i = 0; i < RL_SCREENS; i++)
            clear_scan_image(&g.upload[i]);
        clear_scan_image(&g.canvas);
        rl_vkdev_buf_free(g.d, &g.upload_buffer);
    }
    pthread_mutex_unlock(&g.lock);
#endif
}
