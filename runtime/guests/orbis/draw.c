/** @file draw.c
 * @brief Synchronous offscreen GFX10 draw on the core device. Load and
 * store active pixels without touching row or tile padding. No guest
 * memory pointer survives a completed submission.
 */
#include "draw.h"
#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
#include "pix1_vk.h"
#include "pix1_limits.h"
#endif
#include "checked_sampler_bind.h"
#include "fast_images.h"
#include "ps_spans_dcc.h"
#include "ps_spans_htile.h"
#include "pixel_vm.h"
#include "color_format.h"
#include "draw_input.h"
#include "pm4_pair.h"
#include "unchanged.h"
#include "draw_logexp.h"
#include "bulk_copy.h"
#include "compute.h"
#define RECT_INPUT_LOCATION 0u
#include "rectangle.geom.inc"
#undef RECT_INPUT_LOCATION
#define RECT_INPUT_LOCATION 1u
#define rect_geom offset_one_geom
#include "rectangle.geom.inc"
#undef rect_geom
#undef RECT_INPUT_LOCATION
#include "dual.geom.inc"
#include "graphics.h"
#include "pixel_rg.h"
#include "orbis_int.h"
#include "surface_copy.h"
#include "tile_transfer.h"
#include "vkdev.h"
#include "resident_budget.h"
#include <relift/hwprofile.h>
#include "vkg_types.h"
#include "draw_procs.h"
#include "draw_sampler.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

void rl_orbis_draw_load(rlvk_dev *v)
{
    _Static_assert(DRAW_PROC_COUNT <= sizeof v->extra.entries / sizeof *v->extra.entries, "draw dispatch capacity");
#define RESOLVE(name) v->extra.entries[DRAW_SLOT_##name] = rl_vkacct_native(v->vkGetDeviceProcAddr(v->device, "vk" #name));
    DRAW_PROCS(RESOLVE)
    RESOLVE(CmdClearColorImage)
    RESOLVE(CmdDrawIndexedIndirect)
#undef RESOLVE
    v->extra.device = v->device;
    v->extra.resolver = v->vkGetDeviceProcAddr;
    v->extra.load = rl_orbis_draw_load;
    v->extra.owner = v;
}

enum { MAX_COLORS = 8, STORE = MAX_COLORS + 1, MAX_STORES = 2, SAMPLED = STORE + MAX_STORES,
       MAX_SAMPLED = 4, SHADOW_WORDS = 128 };

typedef struct pixel_targets {
    unsigned count, binding[MAX_STORES];
    rl_orbis_attachment image[MAX_STORES];
    VkFormat format;
} pixel_targets;

enum { PIPELINES = 16, MAX_PROGRAM_BYTES = 1024 * 1024 };

typedef struct pipeline_key {
    uint32_t vertex_bytes, pixel_bytes, geometry, unorm8;
    uint32_t abi, packed, shadow, samplers, colors, logexp_abi;
    VkFormat formats[MAX_COLORS + 1];
    VkViewport viewport;
    VkRect2D scissor;
    uint32_t topology, restart, discard, polygon, provoking, clamp, front_face, cull;
    float bias_constant, bias_slope;
    VkPipelineColorBlendAttachmentState blend[MAX_COLORS];
    float constants[4];
    VkStencilOpState front, back;
    uint32_t stencil, bounds, depth, write, compare;
    float min_depth, max_depth;
} pipeline_key;

typedef struct saved_pipeline {
    VkPipeline pipeline, prepass;
    VkPipelineLayout layout;
    pipeline_key key;
    uint8_t code[];
} saved_pipeline;
enum { NGG_INDEX = 384 * 4, NGG_ARGS = 416 * 4, NGG_BYTES = NGG_ARGS + sizeof(VkDrawIndexedIndirectCommand) };

enum { RESIDENT_LIMIT = 64 * 1024 * 1024 };

typedef struct resident_color {
    rl_orbis_attachment surface, stencil;
    uint64_t input_version;
    VkFormat format;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    PFN_vkDestroyImageView destroy_view;
    uint8_t *tiles, *stencil_tiles;
    const rl_orbis_color_info *info;
    bool sampleable;
    size_t allocation, tile_bytes, stencil_bytes;
    VkRect2D damage;
    rl_orbis_tile_changes changes;
} resident_color;

enum { TARGETS = MAX_COLORS + 1, BUFFERS = 24, TEXTURES = RL_ORBIS_SNAPSHOT_IMAGES };

typedef struct draw_target {
    resident_color color;
    uint8_t *before, *after;
    size_t bytes, limit;
    bool loaded;
    VkRect2D damage;
} draw_target;

typedef struct draw_buffer {
    rlvk_buf buf;
    uint32_t usage;
} draw_buffer;

typedef struct texture_key {
    VkFormat format;
    VkExtent3D extent;
    VkImageType type;
    VkImageViewType view;
    uint32_t layers, levels, selectors, aspect;
} texture_key;

typedef struct draw_texture {
    texture_key key;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    PFN_vkDestroyImageView destroy_view;
    size_t allocation;
} draw_texture;

typedef struct texture_content {
    rl_orbis_texture texture;
    uint64_t version;
} texture_content;

typedef struct draw_sets {
    rlvk_handle sets[2], pool, bindings[2];
    uint32_t shape[7];
} draw_sets;

typedef struct rl_orbis_draw_spare {
    draw_sets idle_sets;
    texture_content *inputs;
    unsigned ninputs;
    bool remapped;
    uint64_t sample_map;
    rl_orbis_tile_workers workers;
    draw_target targets[TARGETS];
    draw_buffer buffers[BUFFERS];
    draw_texture textures[TEXTURES];
    unsigned ntargets, target_limit, nbuffers, ntextures;
    size_t target_bytes, target_images, buffer_bytes, texture_bytes;
    rl_orbis_target_budget budget;
    rlvk_handle completed_fence;
    saved_pipeline *recent[PIPELINES];
    unsigned count;
    const rlvk_dev *v;
} draw_spare;

typedef struct draw_job {
    rlvk_retired retired;
    const rlvk_dev *v;
#define FIELD(name) PFN_vk##name name;
    DRAW_PROCS(FIELD)
#undef FIELD
    VkDevice device;
    unsigned colors;
    draw_target outputs[TARGETS];
    bool kept_sample, reused_upload;
    uint64_t *versions;
    uint64_t sample_map;
    PFN_vkCmdClearColorImage clear;
    VkClearColorValue clear_value;
    draw_spare *spare;
    rl_orbis_target_budget budget;
    draw_target producer;
    uint8_t *dcc;
    struct { rlvk_buf *buf; uint32_t usage; } allocations[8];
    unsigned nallocations;
    pixel_targets stores;
    VkBufferImageCopy store_region[MAX_STORES];
    rl_pixel_vm pixel_vm;
    bool depth_only, resolved;
    size_t offsets[MAX_COLORS];
    VkImage image[SAMPLED + RL_ORBIS_SNAPSHOT_IMAGES];
    VkDeviceMemory memory[SAMPLED + RL_ORBIS_SNAPSHOT_IMAGES];
    VkImageView view[SAMPLED + RL_ORBIS_SNAPSHOT_IMAGES];
    VkSampler sampler[RL_ORBIS_SNAPSHOT_IMAGES];
    struct { VkExtent3D extent; uint32_t layers, levels, unit, bytes; size_t offset; VkImageAspectFlags aspect; } sampled[RL_ORBIS_SNAPSHOT_IMAGES];
    uint32_t sampler_count;
    size_t depth_offset, stencil_offset;
    VkImageAspectFlags depth_aspects;
    uint8_t *texels;
    size_t texture_bytes;
    VkFormat formats[MAX_COLORS + 1];
    saved_pipeline *saved;
    VkRenderPass pass;
    VkFramebuffer frame;
    VkShaderModule shader[3];
    VkPipeline prepass;
    uint32_t waves;
    PFN_vkCmdDrawIndexedIndirect indirect;
    rlvk_buf vertices;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkCommandPool pool;
    rlvk_handle fence;
    rlvk_buf staging, indices, storage[5];
    const rlvk_buf *rsq;
    logexp_bank *logexp;
    uint32_t logexp_bytes;
    bool vertex_trig;
    draw_sets stages;
    rl_pair_job *pair_job;
    draw_texture uploads[];
} draw_job;

static bool writable_stages, block_compression, perspective, independent_blend, depth_bounds, depth_clamp;

static bool sampler_anisotropy;
static bool rectangular_lines, provoking_vertex, geometry_shader;
static unsigned draw_features;
static bool denorm_preserve, denorm_flush, shader_int64, clip_distance, cull_distance;

static const char *vertex_capabilities(const uint32_t *spv, size_t words)
{
    for (size_t i = 5; i + 1 < words && spv[i] == 0x20011; i += 2) {
        switch (spv[i + 1]) {
        case 1: break;
        case 11: if (!shader_int64) return "VS requires shaderInt64"; break;
        case 32: if (!clip_distance) return "VS requires shaderClipDistance"; break;
        case 33: if (!cull_distance) return "VS requires shaderCullDistance"; break;
        case 4464: if (!denorm_preserve) return "VS requires shaderDenormPreserveFloat32"; break;
        case 4465: if (!denorm_flush) return "VS requires shaderDenormFlushToZeroFloat32"; break;
        case 4466: if (!(draw_features & RL_DRAW_PRESERVE)) return "VS requires shaderSignedZeroInfNanPreserveFloat32"; break;
        case 4467: if (!(draw_features & RL_DRAW_RTE)) return "VS requires shaderRoundingModeRTEFloat32"; break;
        default: return "unsupported VS capability";
        }
    }
    return NULL;
}

static bool has_extension(rl_vkdev_build *b, const char *name)
{
    PFN_vkEnumerateDeviceExtensionProperties list = (PFN_vkEnumerateDeviceExtensionProperties)
        b->gipa(b->instance, "vkEnumerateDeviceExtensionProperties");
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)b->phys;
    uint32_t n = 0;
    if (!list || list(phys, NULL, &n, NULL) != VK_SUCCESS || !n)
        return false;
    VkExtensionProperties *ext = calloc(n, sizeof *ext);
    if (!ext)
        return false;
    bool found = false;
    if (list(phys, NULL, &n, ext) == VK_SUCCESS)
        for (uint32_t i = 0; i < n && !found; i++)
            found = !strcmp(ext[i].extensionName, name);
    free(ext);
    return found;
}

/** @brief VK_EXT_line_rasterization, VkPhysicalDeviceLineRasterizationFeatures
 * from the Vulkan registry. Request only rectangular, not stippled lines. */
static bool enable_lines(rl_vkdev_build *b)
{
    static struct {
        VkStructureType type;
        void *next;
        VkBool32 rectangular, other[5];
    } feature;
    const char *name = "VK_EXT_line_rasterization";
    size_t fill = offsetof(VkPhysicalDeviceFeatures, fillModeNonSolid) / sizeof(uint32_t);
    if (!b->have[fill] || !has_extension(b, name))
        return false;
    PFN_vkGetPhysicalDeviceFeatures2 features = (PFN_vkGetPhysicalDeviceFeatures2)
        b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    if (!features)
        return false;
    memset(&feature, 0, sizeof feature);
    feature.type = (VkStructureType)1000259000;
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feature };
    features((VkPhysicalDevice)(uintptr_t)b->phys, &query);
    if (!feature.rectangular || !rl_vkdev_add_ext(b, name))
        return false;
    memset(feature.other, 0, sizeof feature.other);
    b->want[fill] = 1;
    rl_vkdev_chain(b, &feature);
    return true;
}

/** @brief VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR (vk.xml,
 * promoted from NV, structure type 1000203000) is outside vkg_types.h. */
static bool enable_perspective(rl_vkdev_build *b)
{
    static struct {
        VkStructureType type;
        void *next;
        VkBool32 barycentric;
    } feature;
    const char *name = "VK_KHR_fragment_shader_barycentric";
    if (b->instance_api < RLVK_API_VERSION_1_2)
        return false;
    PFN_vkGetPhysicalDeviceFeatures2 features = (PFN_vkGetPhysicalDeviceFeatures2)
        b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)
        b->gipa(b->instance, "vkGetPhysicalDeviceProperties2");
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)b->phys;
    if (!features || !props)
        return false;
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    props(phys, &info);
    if (info.properties.apiVersion < RLVK_API_VERSION_1_2)
        return false;
    VkPhysicalDeviceFloatControlsProperties fp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES };
    info.pNext = &fp;
    props(phys, &info);
    draw_features |= RL_DRAW_VK12;
    denorm_preserve = fp.shaderDenormPreserveFloat32;
    denorm_flush = fp.shaderDenormFlushToZeroFloat32;
    if (fp.shaderRoundingModeRTEFloat32)
        draw_features |= RL_DRAW_RTE;
    if (fp.shaderSignedZeroInfNanPreserveFloat32)
        draw_features |= RL_DRAW_PRESERVE;
    if (!has_extension(b, name))
        return false;
    feature.type = (VkStructureType)1000203000;
    feature.next = NULL;
    feature.barycentric = 0;
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feature };
    features(phys, &query);
    if (feature.barycentric)
        draw_features |= RL_DRAW_BARYCENTRIC;
    if (!feature.barycentric || !fp.shaderRoundingModeRTEFloat32 || !fp.shaderSignedZeroInfNanPreserveFloat32)
        return false;
    if (!rl_vkdev_add_ext(b, name)) {
        draw_features &= ~RL_DRAW_BARYCENTRIC;
        return false;
    }
    rl_vkdev_chain(b, &feature);
    return true;
}

/** @brief VkPhysicalDeviceProvokingVertexFeaturesEXT from vk.xml.
 * Only request provokingVertexLast; no transform feedback. */
static bool enable_provoking_vertex(rl_vkdev_build *b)
{
    static struct {
        VkStructureType type;
        void *next;
        VkBool32 last, feedback;
    } feature;
    const char *name = "VK_EXT_provoking_vertex";
    if (!has_extension(b, name))
        return false;
    PFN_vkGetPhysicalDeviceFeatures2 features = (PFN_vkGetPhysicalDeviceFeatures2)
        b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    if (!features)
        return false;
    memset(&feature, 0, sizeof feature);
    feature.type = (VkStructureType)1000254000;
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feature };
    features((VkPhysicalDevice)(uintptr_t)b->phys, &query);
    if (!feature.last || !rl_vkdev_add_ext(b, name))
        return false;
    feature.feedback = 0;
    rl_vkdev_chain(b, &feature);
    return true;
}

static bool quad_control, maximal_reconvergence, fragment_quad;

const char *rl_orbis_quad_stop(bool control, bool reconvergence, bool fragment)
{
    if (!reconvergence)
        return "quad requires VK_KHR_shader_maximal_reconvergence";
    if (!control)
        return "quad requires VK_KHR_shader_quad_control";
    if (!fragment)
        return "quad requires fragment subgroup QUAD operations";
    return NULL;
}

const char *rl_orbis_joined_quad_stop(unsigned available)
{
    if (!(available & RL_DRAW_VK12))
        return "joined quad requires Vulkan 1.2";
    if (!(available & RL_DRAW_BARYCENTRIC))
        return "joined quad requires VK_KHR_fragment_shader_barycentric";
    if (!(available & RL_DRAW_RTE))
        return "joined quad requires FP32 RTE";
    if (!(available & RL_DRAW_PRESERVE))
        return "joined quad requires FP32 signed zero/Inf/NaN preservation";
    if (!(available & RL_DRAW_VERTEX_STORES))
        return "joined quad requires vertexPipelineStoresAndAtomics";
    if (!(available & RL_DRAW_FRAGMENT_STORES))
        return "joined quad requires fragmentStoresAndAtomics";
    return rl_orbis_quad_stop(available & RL_DRAW_QUAD_CONTROL, available & RL_DRAW_RECONVERGENCE, available & RL_DRAW_FRAGMENT_QUAD);
}

/** @brief vk.xml KHR single-boolean feature structures outside vkg_types.h.
 * Quad control depends on maximal reconvergence and Vulkan 1.2 here.
 * Vulkan shaders-scope-quad defines TL,TR,BL,BR independent of subgroup width.
 * Mesa d31140da radv_nir_lower_opt_fs_frag_pos.c uses even GFX origins at 1x1;
 * the pixel module checks that additional property before guest publication. */
static void enable_quads(rl_vkdev_build *b)
{
    static struct {
        VkStructureType type;
        void *next;
        VkBool32 enabled;
    } control, reconvergence;
    const char *quad = "VK_KHR_shader_quad_control";
    const char *maximal = "VK_KHR_shader_maximal_reconvergence";
    quad_control = maximal_reconvergence = fragment_quad = false;
    if (!perspective)
        return;
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)
        b->gipa(b->instance, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFeatures2 features = (PFN_vkGetPhysicalDeviceFeatures2)
        b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)b->phys;
    VkPhysicalDeviceSubgroupProperties group = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &group };
    props(phys, &info);
    fragment_quad = (group.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) && (group.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT);
    if (!has_extension(b, maximal))
        return;
    reconvergence.type = (VkStructureType)1000434000;
    reconvergence.next = NULL;
    reconvergence.enabled = 0;
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &reconvergence };
    features(phys, &query);
    maximal_reconvergence = reconvergence.enabled != 0;
    if (!maximal_reconvergence || !has_extension(b, quad))
        return;
    control.type = (VkStructureType)1000235000;
    control.next = NULL;
    control.enabled = 0;
    query.pNext = &control;
    features(phys, &query);
    if (!control.enabled || !fragment_quad) {
        quad_control = control.enabled != 0;
        return;
    }
    uint32_t previous = b->nexts;
    if (!rl_vkdev_add_ext(b, maximal) || !rl_vkdev_add_ext(b, quad)) {
        b->nexts = previous;
        return;
    }
    control.next = &reconvergence;
    rl_vkdev_chain(b, &control);
    quad_control = true;
}

/** @brief Mesa 26.2.4 llvmpipe wrote D32 and S8 outside the scissor. Mesa d31140da
 * lp_bld_depth.c:1111 replaces coverage with the depth bounds mask. */
static bool broken_bounds_writes;

static bool check_bounds_writes(rl_vkdev_build *b)
{
    bool extension = has_extension(b, "VK_KHR_driver_properties");
    if (b->instance_api < RLVK_API_VERSION_1_2 && !extension)
        return false;
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)
        b->gipa(b->instance, "vkGetPhysicalDeviceProperties2");
    if (!props)
        return false;
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)b->phys;
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    props(phys, &info);
    if (info.properties.apiVersion < RLVK_API_VERSION_1_2 && !extension)
        return false;
    VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    info.pNext = &driver;
    props(phys, &info);
    return driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE && info.properties.driverVersion <= ((26u << 22) | (2u << 12) | 4u);
}

/** @brief Filled once under the core device creation lock before publication.
 * Interposed copies and other devices keep the original live query path. */
static struct {
    const rlvk_dev *owner;
    rlvk_handle instance, phys;
    rlvk_gipa_fn resolver;
    VkPhysicalDeviceProperties properties;
    PFN_vkGetPhysicalDeviceFormatProperties query;
    VkFormatProperties rgba, srgb;
} draw_caps;

static void load_draw_caps(rlvk_dev *v)
{
    rl_orbis_draw_load(v);
    draw_caps.owner = NULL;
    PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFormatProperties query = (PFN_vkGetPhysicalDeviceFormatProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties");
    if (!get || !query)
        return;
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)v->phys;
    get(phys, &draw_caps.properties);
    query(phys, VK_FORMAT_R8G8B8A8_UNORM, &draw_caps.rgba);
    query(phys, VK_FORMAT_R8G8B8A8_SRGB, &draw_caps.srgb);
    draw_caps.query = query;
    draw_caps.resolver = v->gipa;
    draw_caps.instance = v->instance;
    draw_caps.phys = v->phys;
    draw_caps.owner = v;
}

static bool cached_caps(const rlvk_dev *v)
{
    return draw_caps.owner == v && draw_procs_ready(v) && draw_caps.instance == v->instance &&
           draw_caps.phys == v->phys && draw_caps.resolver == v->gipa;
}

static void draw_format(const rlvk_dev *v, PFN_vkGetPhysicalDeviceFormatProperties query,
                        VkFormat fmt, VkFormatProperties *out)
{
    if (fmt == VK_FORMAT_R8G8B8A8_UNORM && cached_caps(v))
        *out = draw_caps.rgba;
    else if (fmt == VK_FORMAT_R8G8B8A8_SRGB && cached_caps(v))
        *out = draw_caps.srgb;
    else
        query((VkPhysicalDevice)(uintptr_t)v->phys, fmt, out);
}

static bool enable_draw_features(void *user, rl_vkdev_build *b)
{
    (void)user;
    if (!b->load_extra)
        b->load_extra = load_draw_caps;
    size_t geometry = offsetof(VkPhysicalDeviceFeatures, geometryShader) / sizeof(uint32_t);
    b->want[geometry] = b->have[geometry];
    geometry_shader = b->have[geometry] != 0;
    size_t full = offsetof(VkPhysicalDeviceFeatures, fullDrawIndexUint32) / sizeof(uint32_t);
    b->want[full] = b->have[full];
    size_t blend = offsetof(VkPhysicalDeviceFeatures, independentBlend) / sizeof(uint32_t);
    b->want[blend] = b->have[blend];
    independent_blend = b->have[blend] != 0;
    size_t bounds = offsetof(VkPhysicalDeviceFeatures, depthBounds) / sizeof(uint32_t);
    b->want[bounds] = b->have[bounds];
    depth_bounds = b->have[bounds] != 0;
    size_t clamp = offsetof(VkPhysicalDeviceFeatures, depthClamp) / sizeof(uint32_t);
    b->want[clamp] = b->have[clamp];
    depth_clamp = b->have[clamp] != 0;
    broken_bounds_writes = depth_bounds && check_bounds_writes(b);
    draw_features = 0;
    denorm_preserve = denorm_flush = false;
    size_t i64 = offsetof(VkPhysicalDeviceFeatures, shaderInt64) / sizeof(uint32_t);
    shader_int64 = b->have[i64] != 0;
    b->want[i64] = b->have[i64];
    size_t clip = offsetof(VkPhysicalDeviceFeatures, shaderClipDistance) / sizeof(uint32_t);
    size_t cull = offsetof(VkPhysicalDeviceFeatures, shaderCullDistance) / sizeof(uint32_t);
    clip_distance = b->have[clip] != 0;
    cull_distance = b->have[cull] != 0;
    b->want[clip] = b->have[clip];
    b->want[cull] = b->have[cull];
    perspective = enable_perspective(b);
    rectangular_lines = enable_lines(b);
    enable_quads(b);
    provoking_vertex = enable_provoking_vertex(b);
    size_t bc = offsetof(VkPhysicalDeviceFeatures, textureCompressionBC) / sizeof(uint32_t);
    block_compression = b->have[bc] != 0;
    b->want[bc] = b->have[bc];
    size_t aniso = offsetof(VkPhysicalDeviceFeatures, samplerAnisotropy) / sizeof(uint32_t);
    b->want[aniso] = b->have[aniso];
    sampler_anisotropy = b->have[aniso] != 0;
    size_t vs = offsetof(VkPhysicalDeviceFeatures, vertexPipelineStoresAndAtomics) / sizeof(uint32_t);
    size_t ps = offsetof(VkPhysicalDeviceFeatures, fragmentStoresAndAtomics) / sizeof(uint32_t);
    if (b->have[vs])
        draw_features |= RL_DRAW_VERTEX_STORES;
    if (b->have[ps])
        draw_features |= RL_DRAW_FRAGMENT_STORES;
    if (maximal_reconvergence)
        draw_features |= RL_DRAW_RECONVERGENCE;
    if (quad_control)
        draw_features |= RL_DRAW_QUAD_CONTROL;
    if (fragment_quad)
        draw_features |= RL_DRAW_FRAGMENT_QUAD;
    writable_stages = b->have[vs] && b->have[ps];
    if (writable_stages)
        b->want[vs] = b->want[ps] = 1;
    return true;
}

#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
const char *rl_pix1_draw_features(void)
{
    return pix1_enabled(draw_features, shader_int64, writable_stages);
}
#endif

bool rl_orbis_draw_require(void)
{
    static bool registered;
    if (!registered) {
        if (rl_vkdev_made())
            return false;
        rl_vkdev_require("Orbis GFX10 draw", RLVK_API_VERSION_1_1, RLVK_QUEUE_GRAPHICS_BIT, enable_draw_features, NULL);
        registered = true;
    }
    return true;
}

static void drop_pipeline(draw_spare *s, saved_pipeline *entry)
{
    const rlvk_dev *v = s->v;
    if (entry->prepass)
        v->vkDestroyPipeline(v->device, (rlvk_handle)entry->prepass, NULL);
    v->vkDestroyPipeline(v->device, (rlvk_handle)entry->pipeline, NULL);
    v->vkDestroyPipelineLayout(v->device, (rlvk_handle)entry->layout, NULL);
    free(entry);
}

static size_t target_cost(const draw_target *t)
{
    return t->bytes * 2 + t->color.tile_bytes + t->color.stencil_bytes;
}

static void drop_target(const rlvk_dev *v, draw_target *t)
{
    resident_color *c = &t->color;
    if (c->image) {
        c->destroy_view((VkDevice)(uintptr_t)v->device, c->view, NULL);
        v->vkDestroyImage(v->device, (rlvk_handle)c->image, NULL);
        v->vkFreeMemory(v->device, (rlvk_handle)c->memory, NULL);
    }
    free(c->tiles);
    free(c->stencil_tiles);
    free(t->before);
    free(t->after);
}

static draw_target remove_target(draw_spare *s, unsigned i)
{
    draw_target t = s->targets[i];
    s->target_bytes -= target_cost(&t);
    s->target_images -= t.color.allocation;
    s->ntargets--;
    memmove(s->targets + i, s->targets + i + 1, (s->ntargets - i) * sizeof t);
    return t;
}

static bool keep_target(draw_spare *s, draw_target t)
{
    size_t cost = target_cost(&t);
    if (cost > s->budget.host || t.color.allocation > s->budget.device) {
        drop_target(s->v, &t);
        return false;
    }
    while (s->ntargets == s->target_limit || cost > s->budget.host - s->target_bytes ||
           t.color.allocation > s->budget.device - s->target_images) {
        draw_target old = remove_target(s, s->ntargets - 1);
        drop_target(s->v, &old);
    }
    memmove(s->targets + 1, s->targets, s->ntargets * sizeof t);
    s->targets[0] = t;
    s->ntargets++;
    s->target_bytes += cost;
    s->target_images += t.color.allocation;
    return true;
}

static void drop_texture(draw_spare *s)
{
    draw_texture *t = &s->textures[--s->ntextures];
    if (s->ninputs > s->ntextures)
        s->ninputs = s->ntextures;
    t->destroy_view((VkDevice)(uintptr_t)s->v->device, t->view, NULL);
    s->v->vkDestroyImage(s->v->device, (rlvk_handle)t->image, NULL);
    s->v->vkFreeMemory(s->v->device, (rlvk_handle)t->memory, NULL);
    s->texture_bytes -= t->allocation;
}

static void drop_buffer(draw_spare *s)
{
    draw_buffer *b = &s->buffers[--s->nbuffers];
    s->buffer_bytes -= (size_t)b->buf.allocation;
    rl_vkdev_buf_free(s->v, &b->buf);
}

/** @brief Only completed draws return resources to the spare. Preparing a draw
 * removes its inputs and outputs before they can be referenced by commands. */
static bool reclaim_idle(void *context)
{
    draw_spare *s = context;
    if (!s || (!s->ntargets && !s->nbuffers && !s->ntextures))
        return false;
    while (s->ntargets) {
        draw_target old = remove_target(s, s->ntargets - 1);
        drop_target(s->v, &old);
    }
    while (s->nbuffers)
        drop_buffer(s);
    while (s->ntextures)
        drop_texture(s);
    return true;
}

static void drop_sets(const rlvk_dev *v, draw_sets *sets)
{
    if (sets->pool)
        v->vkDestroyDescriptorPool(v->device, sets->pool, NULL);
    for (unsigned i = 0; i < 2; i++)
        if (sets->bindings[i])
            v->vkDestroyDescriptorSetLayout(v->device, sets->bindings[i], NULL);
    *sets = (draw_sets){ 0 };
}

static void free_spare(draw_spare *s)
{
    drop_sets(s->v, &s->idle_sets);
    if (s->completed_fence)
        s->v->vkDestroyFence(s->v->device, s->completed_fence, NULL);
    rl_orbis_tile_workers_free(&s->workers);
    while (s->ntargets)
        drop_target(s->v, &s->targets[--s->ntargets]);
    while (s->nbuffers)
        drop_buffer(s);
    while (s->ntextures)
        drop_texture(s);
    while (s->count)
        drop_pipeline(s, s->recent[--s->count]);
    free(s->inputs);
    free(s);
}

/** @brief Queue zero is the only graphics queue. Move, never share, its completed
 * objects. Neither synchronous nor worker submits hold this lock during PM4,
 * Vulkan calls or worker joins. Reset also invalidates outstanding checkouts. */
static pthread_mutex_t spare_lock = PTHREAD_MUTEX_INITIALIZER;
static draw_spare *idle_draw;
static uint64_t draw_epoch;
static bool draw_cleanup;

void rl_orbis_draw_reset(void)
{
    logexp_clear();
    pthread_mutex_lock(&spare_lock);
    draw_spare *s = idle_draw;
    idle_draw = NULL;
    draw_epoch++;
    pthread_mutex_unlock(&spare_lock);
    if (s)
        free_spare(s);
}

typedef struct draw_commands {
    const rl_orbis_pm4 *owner;
    uint64_t begin, end;
} draw_commands;

static _Thread_local draw_commands active_commands;

static void submit_draw_commands(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    draw_commands previous = active_commands;
    active_commands = (draw_commands){ p, addr, dwords <= (UINT64_MAX - addr) / 4 ? addr + dwords * 4 : 0 };
    rl_orbis_pm4_submit(p, addr, dwords);
    active_commands = previous;
}

void rl_orbis_draw_submit(rl_orbis_pm4 *p, uint64_t addr, uint64_t dwords)
{
    if (p->acb || p->draw_spare || p->profile != &rl_orbis_pm4_gfx10) {
        submit_draw_commands(p, addr, dwords);
        return;
    }
    pthread_mutex_lock(&spare_lock);
    uint64_t epoch = draw_epoch;
    p->draw_spare = idle_draw;
    p->free_spare = free_spare;
    idle_draw = NULL;
    pthread_mutex_unlock(&spare_lock);

    if (p->draw_spare) {
        const rlvk_dev *v = rl_vkdev();
        const rlvk_dev *owner = p->draw_spare->v;
        if (!v || rl_vkdev_lost() || v->device != owner->device || v->guest_queue != owner->guest_queue) {
            free_spare(p->draw_spare);
            p->draw_spare = NULL;
        }
    }
    submit_draw_commands(p, addr, dwords);

    draw_spare *s = p->draw_spare;
    if (!s || p->error[0] || rl_vkdev_lost())
        return;
    pthread_mutex_lock(&spare_lock);
    if (!draw_cleanup)
        draw_cleanup = atexit(rl_orbis_draw_reset) == 0;
    if (draw_cleanup && epoch == draw_epoch && !idle_draw && !rl_vkdev_lost()) {
        idle_draw = s;
        p->draw_spare = NULL;
    }
    pthread_mutex_unlock(&spare_lock);
}

/** @brief The smallest compatible buffer keeps its original capacity and memory
 * charge. Only the requested prefix is uploaded, bound and read back. */
static bool draw_buf(draw_job *j, rlvk_buf *buf, size_t size, uint32_t usage)
{
    bool host = buf != &j->vertices;
    j->allocations[j->nallocations].buf = buf;
    j->allocations[j->nallocations++].usage = usage;
    draw_spare *s = j->spare;
    unsigned best = BUFFERS;
    for (unsigned i = 0; s && i < s->nbuffers; i++) {
        draw_buffer *b = &s->buffers[i];
        if (b->buf.capacity < size || b->usage != usage || !!b->buf.map != host)
            continue;
        if (best == BUFFERS || b->buf.capacity < s->buffers[best].buf.capacity)
            best = i;
        if (b->buf.capacity == size)
            break;
    }
    if (best == BUFFERS)
        return rl_vkdev_buf_make_reclaim(j->v, buf, size, usage, host, host, reclaim_idle, s);
    draw_buffer *b = &s->buffers[best];
    *buf = b->buf;
    buf->size = size;
    s->buffer_bytes -= (size_t)buf->allocation;
    s->nbuffers--;
    memmove(b, b + 1, (s->nbuffers - best) * sizeof *b);
    return true;
}

static void keep_buffer(draw_spare *s, rlvk_buf *buf, uint32_t usage)
{
    if (buf->allocation > RESIDENT_LIMIT)
        return;
    while (s->nbuffers == BUFFERS || s->buffer_bytes + buf->allocation > 2 * RESIDENT_LIMIT)
        drop_buffer(s);
    memmove(s->buffers + 1, s->buffers, s->nbuffers * sizeof *s->buffers);
    s->buffers[0] = (draw_buffer){ *buf, usage };
    s->nbuffers++;
    s->buffer_bytes += (size_t)buf->allocation;
    *buf = (rlvk_buf){ 0 };
}

static void keep_uploads(draw_spare *s, draw_job *j, const rl_orbis_texture *views)
{
    unsigned kept = 0;
    size_t bytes = 0;
    for (unsigned i = 0; i < j->sampler_count; i++) {
        draw_texture t = j->uploads[i];
        if (!t.allocation || t.allocation > RESIDENT_LIMIT - bytes)
            continue;
        bytes += t.allocation;
        t.image = j->image[SAMPLED + i];
        t.memory = j->memory[SAMPLED + i];
        t.view = j->view[SAMPLED + i];
        t.destroy_view = j->DestroyImageView;
        /** @brief Only the new prefix can carry witnesses. A same-slot hit
         * already has the exact view, even after the spare was detached. */
        if (j->versions && j->versions[i] && !s->inputs)
            s->inputs = calloc(TEXTURES, sizeof *s->inputs);
        if (s->inputs && j->versions) {
            texture_content *input = &s->inputs[kept];
            input->version = j->versions[i];
            if (!input->version)
                input->texture.image.address = views[i].image.address;
            else if (!j->uploads[i].image || kept != i)
                input->texture = views[i];
        }
        j->uploads[kept++] = t;
        j->image[SAMPLED + i] = 0;
        j->memory[SAMPLED + i] = 0;
        j->view[SAMPLED + i] = 0;
    }
    if (!kept)
        return;
    while (s->ntextures + kept > TEXTURES || s->texture_bytes + bytes > RESIDENT_LIMIT)
        drop_texture(s);
    memmove(s->textures + kept, s->textures, s->ntextures * sizeof *s->textures);
    memcpy(s->textures, j->uploads, kept * sizeof *s->textures);
    s->ninputs = s->inputs && j->versions ? kept : 0;
    s->ntextures += kept;
    s->texture_bytes += bytes;
}

/** @brief Transfer sole ownership back to the processor only after successful publication.
 * A failed fence leaves the entire job with the device retirement list. */
static void save_spare(rl_orbis_pm4 *p, draw_job *j, const rl_orbis_texture *views)
{
    if (!p->draw_spare)
        p->draw_spare = calloc(1, sizeof *p->draw_spare);
    if (!p->draw_spare)
        return;
    p->free_spare = free_spare;
    draw_spare *s = p->draw_spare;
    s->v = j->v;
    s->budget = j->budget;
    unsigned slots = j->colors + !!j->outputs[j->colors].bytes;
    if (s->target_limit < slots || !s->target_limit)
        s->target_limit = slots < 3 ? 3 : slots;
    s->completed_fence = j->fence;
    j->fence = 0;
    if (j->stages.pool && !j->stores.count) {
        s->idle_sets = j->stages;
        j->stages = (draw_sets){ 0 };
    }
    if (j->kept_sample) {
        if (j->view[SAMPLED] != j->producer.color.view)
            j->DestroyImageView(j->device, j->view[SAMPLED], NULL);
        j->view[SAMPLED] = 0;
        j->image[SAMPLED] = 0;
        keep_target(s, j->producer);
        j->producer = (draw_target){ 0 };
    }
    s->remapped = j->sample_map && s->sample_map && s->sample_map != j->sample_map;
    s->sample_map = j->sample_map;
    keep_uploads(s, j, views);
    p->published_color = false;
    while (slots) {
        unsigned i = --slots;
        draw_target *t = &j->outputs[i];
        if (t->bytes > j->budget.item)
            continue;
        resident_color *c = &t->color;
        if (c->allocation && c->format && (c->tiles || !c->surface.mode) && (!c->stencil.mode || c->stencil_tiles)) {
            c->image = j->image[i];
            c->memory = j->memory[i];
            c->view = j->view[i];
            c->destroy_view = j->DestroyImageView;
            j->image[i] = 0;
            j->memory[i] = 0;
            j->view[i] = 0;
            if (!i && j->colors)
                p->published_color = true;
        } else {
            free(c->tiles);
            free(c->stencil_tiles);
            *c = (resident_color){ 0 };
        }
        if (!keep_target(s, *t) && !i)
            p->published_color = false;
        *t = (draw_target){ 0 };
    }
    for (unsigned i = 0; i < j->nallocations; i++)
        keep_buffer(s, j->allocations[i].buf, j->allocations[i].usage);
    if (j->saved) {
        if (s->count == PIPELINES)
            drop_pipeline(s, s->recent[--s->count]);
        memmove(s->recent + 1, s->recent, s->count * sizeof *s->recent);
        s->recent[0] = j->saved;
        s->count++;
        j->saved->pipeline = j->pipeline;
        j->saved->prepass = j->prepass;
        j->prepass = 0;
        j->saved->layout = j->layout;
        j->saved = NULL;
        j->pipeline = 0;
        j->layout = 0;
    }
}

static void destroy(rlvk_retired *entry)
{
    draw_job *j = (draw_job *)entry;
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    if (j->fence)
        v->vkDestroyFence(dev, j->fence, NULL);
    if (j->pool)
        v->vkDestroyCommandPool(dev, (rlvk_handle)j->pool, NULL);
    if (j->prepass)
        v->vkDestroyPipeline(dev, (rlvk_handle)j->prepass, NULL);
    if (j->pipeline)
        v->vkDestroyPipeline(dev, (rlvk_handle)j->pipeline, NULL);
    if (j->layout)
        v->vkDestroyPipelineLayout(dev, (rlvk_handle)j->layout, NULL);
    for (unsigned i = 0; i < 3; i++)
        if (j->shader[i])
            v->vkDestroyShaderModule(dev, (rlvk_handle)j->shader[i], NULL);
    drop_sets(v, &j->stages);
    for (unsigned i = 0; i < 5; i++)
        rl_vkdev_buf_free(v, &j->storage[i]);
    if (j->frame)
        j->DestroyFramebuffer(j->device, j->frame, NULL);
    if (j->pass)
        j->DestroyRenderPass(j->device, j->pass, NULL);
    for (unsigned i = 0; i < RL_ORBIS_SNAPSHOT_IMAGES; i++)
        if (j->sampler[i])
            j->DestroySampler(j->device, j->sampler[i], NULL);
    if (j->producer.color.image) {
        j->image[SAMPLED] = 0;
        if (j->view[SAMPLED] != j->producer.color.view)
            j->DestroyImageView(j->device, j->view[SAMPLED], NULL);
        j->view[SAMPLED] = 0;
        drop_target(v, &j->producer);
    }
    for (unsigned i = 0; i < SAMPLED + RL_ORBIS_SNAPSHOT_IMAGES; i++) {
        if (j->view[i])
            (i >= SAMPLED && j->uploads[i - SAMPLED].image ? j->uploads[i - SAMPLED].destroy_view :
                j->DestroyImageView)(j->device, j->view[i], NULL);
        if (j->image[i])
            v->vkDestroyImage(dev, (rlvk_handle)j->image[i], NULL);
        if (j->memory[i])
            v->vkFreeMemory(dev, (rlvk_handle)j->memory[i], NULL);
    }
    rl_vkdev_buf_free(v, &j->vertices);
    rl_vkdev_buf_free(v, &j->indices);
    rl_vkdev_buf_free(v, &j->staging);
    for (unsigned i = 0; i < TARGETS; i++) {
        free(j->outputs[i].color.tiles);
        free(j->outputs[i].color.stencil_tiles);
        free(j->outputs[i].before);
        free(j->outputs[i].after);
    }
    free(j->saved);
    logexp_release(j->logexp);
    free(j->pair_job);
    free(j->texels);
    free(j);
}

typedef struct image_limit {
    VkDeviceSize maximum;
    bool exceeded;
} image_limit;

static VkImageCreateInfo attachment_info(const rl_orbis_attachment *a, VkFormat fmt, bool depth)
{
    return (VkImageCreateInfo){ .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt, .extent = { a->width, a->height, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
}

static bool create_image_limited(draw_job *j, const rl_orbis_attachment *a, unsigned i, VkFormat fmt,
                                 const rl_orbis_texture *texture, image_limit *limit)
{
    uint32_t volume_depth = texture && texture->volume ? texture->depth : 0;
    VkImageCreateInfo image = attachment_info(a, fmt, i == j->colors);

    if (i < j->colors && j->outputs[i].color.tiles && j->outputs[i].color.info->sample) {
        const rlvk_dev *v = j->v;
        PFN_vkGetPhysicalDeviceImageFormatProperties query = (PFN_vkGetPhysicalDeviceImageFormatProperties)(uintptr_t)
            v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
        VkImageFormatProperties props;
        VkImageUsageFlags usage = image.usage | VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImageCreateFlags flags = fmt == VK_FORMAT_R8G8B8A8_UNORM ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        if (query && query((VkPhysicalDevice)(uintptr_t)v->phys, fmt, image.imageType, image.tiling, usage,
                           flags, &props) == VK_SUCCESS &&
            a->width <= props.maxExtent.width && a->height <= props.maxExtent.height &&
            (props.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) {
            image.usage = usage;
            image.flags = flags;
            j->outputs[i].color.sampleable = true;
        }
    }
    if (texture && texture->line)
        image.imageType = VK_IMAGE_TYPE_1D;
    if (volume_depth) {
        image.imageType = VK_IMAGE_TYPE_3D;
        image.extent.depth = volume_depth;
    }
    if (i >= STORE && i < STORE + j->stores.count)
        image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (i >= SAMPLED) {
        unsigned slot = i - SAMPLED;
        image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (texture && texture->array)
            image.arrayLayers = texture->depth;
        image.mipLevels = texture && texture->mip_levels ? texture->mip_levels : 1;
        j->sampled[slot].layers = image.arrayLayers;
        j->sampled[slot].levels = image.mipLevels;
        j->sampled[slot].unit = texture && texture->block_format ? 4 : 1;
        j->sampled[slot].bytes = a->bytes_per_pixel;
        j->sampled[slot].extent = image.extent;
        j->sampled[slot].aspect = texture && texture->depth_compare ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    }
    if (i >= SAMPLED && i < SAMPLED + TEXTURES) {
        draw_texture *upload = &j->uploads[i - SAMPLED];
        upload->key = (texture_key){ fmt, image.extent, image.imageType,
            texture->line ? VK_IMAGE_VIEW_TYPE_1D : volume_depth ? VK_IMAGE_VIEW_TYPE_3D :
            texture->array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
            image.arrayLayers, image.mipLevels, texture->remap ? 0x1000u | (texture->selectors & 0xfffu) : 0,
            j->sampled[i - SAMPLED].aspect };
        draw_spare *s = j->spare;
        for (unsigned n = 0; s && n < s->ntextures; n++) {
            draw_texture *t = &s->textures[n];
            if (memcmp(&t->key, &upload->key, sizeof t->key))
                continue;
            j->image[i] = t->image;
            j->memory[i] = t->memory;
            j->view[i] = t->view;
            upload->allocation = t->allocation;
            s->ninputs = 0;
            s->texture_bytes -= t->allocation;
            *t = s->textures[--s->ntextures];
            return true;
        }
    }
    if (rl_vkdev_result(j->CreateImage(j->device, &image, NULL, &j->image[i])))
        return false;
    VkMemoryRequirements req;
    j->GetImageMemoryRequirements(j->device, j->image[i], &req);
    if (limit && req.size > limit->maximum) {
        limit->exceeded = true;
        return false;
    }
    if (i >= SAMPLED && i < SAMPLED + TEXTURES && req.size <= RESIDENT_LIMIT)
        j->uploads[i - SAMPLED].allocation = (size_t)req.size;
    if (i <= j->colors && req.size <= j->budget.item)
        j->outputs[i].color.allocation = (size_t)req.size;
    int type = rl_vkdev_memory_type(j->v, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0)
        return false;
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = (unsigned)type };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = j->image[i],
        .viewType = volume_depth ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = { i == j->colors ? j->depth_aspects : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (texture && texture->line)
        view.viewType = VK_IMAGE_VIEW_TYPE_1D;
    view.subresourceRange.levelCount = image.mipLevels;
    if (i >= SAMPLED)
        view.subresourceRange.aspectMask = j->sampled[i - SAMPLED].aspect;
    if (texture && texture->array) {
        view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.subresourceRange.layerCount = image.arrayLayers;
    }
    if (texture && texture->remap) {
        static const VkComponentSwizzle map[] = {
            VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
            VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A,
        };
        uint32_t sel = texture->selectors;
        view.components = (VkComponentMapping){ map[sel & 7], map[sel >> 3 & 7], map[sel >> 6 & 7], map[sel >> 9 & 7] };
    }
    VkDeviceMemory memory;
    VkResult result = j->AllocateMemory(j->device, &alloc, NULL, &memory);
    if ((result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) &&
        !rl_vkdev_lost() && reclaim_idle(j->spare))
        result = j->AllocateMemory(j->device, &alloc, NULL, &memory);
    if (rl_vkdev_result(result))
        return false;
    j->memory[i] = memory;
    if (rl_vkdev_result(j->BindImageMemory(j->device, j->image[i], j->memory[i], 0)) ||
        rl_vkdev_result(j->CreateImageView(j->device, &view, NULL, &j->view[i])))
        return false;
    return true;
}

static bool create_image(draw_job *j, const rl_orbis_attachment *a, unsigned i, VkFormat fmt,
                         const rl_orbis_texture *texture)
{
    return create_image_limited(j, a, i, fmt, texture, NULL);
}

static VkFormat color_format(const rl_orbis_color *c)
{
    const rl_orbis_color_info *info = rl_orbis_color_desc(c);
    return info->view[info->view[1] ? c->swap_rb * 2 + c->srgb : 0];
}

static VkFormat depth_format(const rl_orbis_depth *z)
{
    if (z->stencil_test)
        return VK_FORMAT_D32_SFLOAT_S8_UINT;
    return z->image.bytes_per_pixel == 2 ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT;
}

static bool target(draw_job *j, const rl_orbis_pm4_draw *d)
{
    const rl_orbis_attachment *a = j->colors ? &d->color[0].image : j->depth_only ? &d->depth.image : &j->stores.image[0];
    for (unsigned i = 0; i < j->stores.count; i++)
        if (!create_image(j, &j->stores.image[i], STORE + i, j->stores.format, NULL))
            return false;
    unsigned count = j->colors + d->depth.test;
    VkAttachmentDescription attachments[MAX_COLORS + 1];
    VkAttachmentReference ref[MAX_COLORS + 1];
    for (unsigned i = 0; i < count; i++) {
        bool depth = i == j->colors;
        const rl_orbis_attachment *image = depth ? &d->depth.image : &d->color[i].image;
        VkFormat fmt = depth ? depth_format(&d->depth) : color_format(&d->color[i]);
        j->formats[i] = fmt;
        if (!j->image[i] && !create_image(j, image, i, fmt, NULL))
            return false;
        VkImageLayout layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[i] = (VkAttachmentDescription){ .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
            .initialLayout = layout, .finalLayout = layout };
        ref[i] = (VkAttachmentReference){ i, layout };
    }
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = j->colors, .pColorAttachments = ref,
        .pDepthStencilAttachment = d->depth.test ? &ref[j->colors] : NULL };
    VkRenderPassCreateInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = count,
        .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &sub };
    if (rl_vkdev_result(j->CreateRenderPass(j->device, &pass, NULL, &j->pass)))
        return false;
    VkFramebufferCreateInfo frame = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = j->pass,
        .attachmentCount = count, .pAttachments = j->view, .width = a->width, .height = a->height, .layers = 1 };
    return !rl_vkdev_result(j->CreateFramebuffer(j->device, &frame, NULL, &j->frame));
}

static unsigned image_binding(unsigned slot)
{
    return 3 + slot + (slot >= 4);
}

/** @brief Without storage images these seven fields determine both layouts and
 * pool sizes. Move the completed pair out of the device's spare before updates;
 * every descriptor, including each sampler and range, is written again below. */
static bool stage_sets(draw_job *j, bool rectangle, bool shadow)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    if (!j->stores.count) {
        uint32_t shape[] = { j->sampler_count, rectangle, !!j->waves, !!j->rsq, shadow, !!j->logexp, j->vertex_trig };
        _Static_assert(sizeof shape == sizeof j->stages.shape, "descriptor layout key");
        if (j->spare && j->spare->idle_sets.pool) {
            draw_sets *idle = &j->spare->idle_sets;
            if (!memcmp(idle->shape, shape, sizeof shape)) {
                j->stages = *idle;
                *idle = (draw_sets){ 0 };
                return true;
            }
            drop_sets(v, idle);
        }
        memcpy(j->stages.shape, shape, sizeof shape);
    }
    for (unsigned i = 0; i < 2; i++) {
        rlvk_descriptor_set_layout_binding binds[4 + RL_ORBIS_SNAPSHOT_IMAGES + MAX_STORES];
        bool packed = !i && j->waves;
        for (unsigned b = 0; b < (packed ? 3u : 2u); b++)
            binds[b] = (rlvk_descriptor_set_layout_binding){ .binding = b, .descriptorCount = 1,
                .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .stageFlags = i ? VK_SHADER_STAGE_FRAGMENT_BIT : !packed ? VK_SHADER_STAGE_VERTEX_BIT :
                    VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT };
        if (!i && rectangle)
            binds[0].stageFlags |= VK_SHADER_STAGE_GEOMETRY_BIT;
        unsigned n = packed ? 3 : 2;
        if (!i && j->rsq)
            binds[n++] = (rlvk_descriptor_set_layout_binding){ .binding = 2, .descriptorCount = 1,
                .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .stageFlags = VK_SHADER_STAGE_VERTEX_BIT };
        if (i) {
            if (j->logexp)
                binds[n++] = (rlvk_descriptor_set_layout_binding){ .binding = LOGEXP_BINDING, .descriptorCount = 1,
                    .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                    .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | (j->vertex_trig ? VK_SHADER_STAGE_VERTEX_BIT : 0) };
            for (unsigned slot = 0; slot < j->sampler_count; slot++)
                binds[n++] = (rlvk_descriptor_set_layout_binding){ .binding = image_binding(slot), .descriptorCount = 1,
                    .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
            if (shadow)
                binds[n++] = (rlvk_descriptor_set_layout_binding){ .binding = 7, .descriptorCount = 1,
                    .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
            for (unsigned slot = 0; slot < j->stores.count; slot++)
                binds[n++] = (rlvk_descriptor_set_layout_binding){ .binding = j->stores.binding[slot], .descriptorCount = 1,
                    .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
        }
        rlvk_descriptor_set_layout_create_info sl = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = n, .pBindings = binds };
        if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &sl, NULL, &j->stages.bindings[i])))
            return false;
    }
    rlvk_descriptor_pool_size ps[3] = { { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u + !!j->waves + !!shadow + !!j->rsq + !!j->logexp } };
    unsigned sizes = 1;
    if (j->sampler_count)
        ps[sizes++] = (rlvk_descriptor_pool_size){ RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, j->sampler_count };
    if (j->stores.count)
        ps[sizes++] = (rlvk_descriptor_pool_size){ RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, j->stores.count };
    rlvk_descriptor_pool_create_info dp = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = sizes, .pPoolSizes = ps };
    if (rl_vkdev_result(v->vkCreateDescriptorPool(dev, &dp, NULL, &j->stages.pool)))
        return false;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = j->stages.pool, .descriptorSetCount = 2, .pSetLayouts = j->stages.bindings };
    if (rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &da, j->stages.sets)))
        return false;
    return true;
}

/** @brief Binding one is either the private texture snapshot or an unused placeholder. */
static bool bind_stages(draw_job *j, const uint32_t abi[2][36], bool rectangle, const uint32_t *shadow, uint32_t words)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device;
    const uint32_t empty = 0;
    for (unsigned i = 0; i < 3; i++) {
        size_t n = i == 2 ? (j->texels ? j->texture_bytes : sizeof empty) : sizeof abi[i];
        rlvk_buf *b = &j->storage[i];
        uint32_t usage = RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (i == 2 && j->sampler_count)
            usage |= RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (!draw_buf(j, b, n, usage))
            return false;
        if (i == 2 && j->texels)
            rl_bulk_copy(b->map, j->texels, n);
        else
            memcpy(b->map, i == 2 ? &empty : abi[i], n);
        if (!b->coherent) {
            rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory, .size = UINT64_MAX };
            if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(dev, 1, &range)))
                return false;
        }
    }
    if (shadow) {
        size_t bytes = (words ? words : SHADOW_WORDS) * sizeof(*shadow);
        rlvk_buf *buf = &j->storage[4];
        if (!draw_buf(j, buf, bytes, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return false;
        memcpy(buf->map, shadow, bytes);
        rl_vkdev_buf_flush(v, buf);
    }
    if (!stage_sets(j, rectangle, shadow != NULL))
        return false;
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned b = 0; b < (!i && (j->waves || j->rsq) ? 3u : 2u); b++) {
            unsigned window = !i && j->storage[3].buffer ? 3 : 2;
            const rlvk_buf *buf = b == 2 ? (j->rsq ? j->rsq : &j->vertices) : &j->storage[b ? window : i];
            rlvk_descriptor_buffer_info info = { .buffer = buf->buffer, .range = buf->size };
            rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[i],
                .dstBinding = b, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &info };
            v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
        }
    }
    for (unsigned slot = 0; slot < j->sampler_count; slot++) {
        rlvk_descriptor_image_info info = { .sampler = (rlvk_handle)j->sampler[slot],
            .imageView = (rlvk_handle)j->view[SAMPLED + slot], .imageLayout = RLVK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[1], .dstBinding = image_binding(slot),
            .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .pImageInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    if (j->logexp) {
        rlvk_descriptor_buffer_info info = { .buffer = j->logexp->buffer.buffer, .range = j->logexp_bytes };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[1], .dstBinding = LOGEXP_BINDING,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    if (shadow) {
        rlvk_descriptor_buffer_info info = { .buffer = j->storage[4].buffer, .range = j->storage[4].size };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[1], .dstBinding = 7,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    for (unsigned slot = 0; slot < j->stores.count; slot++) {
        rlvk_descriptor_image_info info = { .imageView = (rlvk_handle)j->view[STORE + slot], .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        rlvk_write_descriptor_set w = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->stages.sets[1], .dstBinding = j->stores.binding[slot],
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1, .pImageInfo = &info };
        v->vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    return true;
}

static VkStencilOpState stencil_state(rl_orbis_stencil_face f)
{
    static const VkStencilOp ops[] = {
        [0] = VK_STENCIL_OP_KEEP, [1] = VK_STENCIL_OP_ZERO, [3] = VK_STENCIL_OP_REPLACE,
        [5] = VK_STENCIL_OP_INCREMENT_AND_CLAMP, [6] = VK_STENCIL_OP_DECREMENT_AND_CLAMP,
        [7] = VK_STENCIL_OP_INVERT, [8] = VK_STENCIL_OP_INCREMENT_AND_WRAP, [9] = VK_STENCIL_OP_DECREMENT_AND_WRAP,
    };
    return (VkStencilOpState){ .failOp = ops[f.fail], .passOp = ops[f.pass], .depthFailOp = ops[f.zfail],
        .compareOp = (VkCompareOp)f.compare, .compareMask = f.mask, .writeMask = f.write_mask, .reference = f.reference };
}

/** @brief Remove a hit from the LRU until its fence and publication succeed. The job owns
 * the layout and both pipelines even on a failed wait. Shader bytes, not guest pointers or hashes, identify code. */
static void take_pipeline(draw_job *j, draw_spare *s, pipeline_key *key, const rl_orbis_draw_programs *programs)
{
    size_t vs = programs->vertex_bytes, ps = programs->pixel_bytes;
    if (!j->colors || vs > MAX_PROGRAM_BYTES || ps > MAX_PROGRAM_BYTES - vs)
        return;
    key->vertex_bytes = (uint32_t)vs;
    key->pixel_bytes = (uint32_t)ps;
    for (unsigned i = 0; s && i < s->count; i++) {
        saved_pipeline *entry = s->recent[i];
        if (memcmp(&entry->key, key, sizeof *key) || memcmp(entry->code, programs->vertex, vs) ||
            memcmp(entry->code + vs, programs->pixel, ps))
            continue;
        s->count--;
        memmove(s->recent + i, s->recent + i + 1, (s->count - i) * sizeof *s->recent);
        j->pipeline = entry->pipeline;
        j->prepass = entry->prepass;
        j->layout = entry->layout;
        j->saved = entry;
        return;
    }
    j->saved = malloc(sizeof *j->saved + vs + ps);
    if (j->saved) {
        memcpy(&j->saved->key, key, sizeof *key);
        memcpy(j->saved->code, programs->vertex, vs);
        memcpy(j->saved->code + vs, programs->pixel, ps);
    }
}

static bool pipeline(draw_job *j, const rl_orbis_pm4_draw *d, const rl_orbis_draw_programs *programs, draw_spare *s)
{
    if (!programs->vertex || !programs->pixel || programs->vertex_bytes < 20 || programs->vertex_bytes % 4 ||
        programs->pixel_bytes < 20 || programs->pixel_bytes % 4)
        return false;
    bool rectangle = d->primitive == RL_ORBIS_PRIM_RECTANGLES;
    if (j->waves && (programs->vertex[0] < 5 || programs->vertex[0] >= programs->vertex_bytes / 4 - 5))
        return false;
    size_t reader = j->waves ? 1 + (size_t)programs->vertex[0] : 0;
    size_t vertex_bytes = j->indirect ? NGG_BYTES : (size_t)d->count * 48;
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (j->indirect)
        usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (j->waves && !draw_buf(j, &j->vertices, vertex_bytes, usage))
        return false;
    /** @brief The fragment specialization is part of its identity.
     * VkSpecializationMapEntry ignores IDs absent from older modules. Never quantize before blending. */
    uint32_t unorm8 = 0;
    for (unsigned i = 0; i < j->colors; i++) {
        const rl_orbis_color *target = &d->color[i];
        bool normalized = target->format == RL_ORBIS_RGBA8 || target->format == RL_ORBIS_A8 ||
                          target->format == RL_ORBIS_R8 || target->format == RL_ORBIS_RG8;
        if (normalized && !target->srgb && !target->blend)
            unorm8 |= 1u << i;
    }
    if (programs->abi && !j->stages.pool && !bind_stages(j, programs->abi, rectangle, programs->fragment_shadow, programs->shadow_words))
        return false;
    const rl_orbis_raster *r = &d->raster;
    VkViewport vp = { r->x, r->y, r->width, r->height, r->min_depth, r->max_depth };
    VkRect2D sc = { { (int32_t)r->left, (int32_t)r->top }, { r->right - r->left, r->bottom - r->top } };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .primitiveRestartEnable = d->restart,
        .topology = d->primitive == RL_ORBIS_PRIM_TRIANGLE_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP :
                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    /** @brief VkPipelineRasterizationLineStateCreateInfoEXT, mode RECTANGULAR. */
    const struct {
        VkStructureType type;
        const void *next;
        uint32_t mode, stippled, factor;
        uint16_t pattern;
    } line = { (VkStructureType)1000259001, NULL, 1, 0, 1, 0 };
    /** @brief VkPipelineRasterizationProvokingVertexStateCreateInfoEXT, LAST_VERTEX_EXT. */
    const void *next = r->wireframe ? &line : NULL;
    const struct {
        VkStructureType type;
        const void *next;
        uint32_t mode;
    } provoking = { (VkStructureType)1000254001, next, 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = r->provoking_last ? &provoking : next, .rasterizerDiscardEnable = r->discard,
        .polygonMode = r->wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL,
        .depthBiasEnable = r->bias_constant != 0 || r->bias_slope != 0,
        .depthClampEnable = r->depth_clamp,
        .depthBiasConstantFactor = r->bias_constant, .depthBiasSlopeFactor = r->bias_slope,
        .lineWidth = 1, .frontFace = r->clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .cullMode = (r->cull_front ? VK_CULL_MODE_FRONT_BIT : 0) | (r->cull_back ? VK_CULL_MODE_BACK_BIT : 0) };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    static const VkBlendFactor factors[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
        [13] = VK_BLEND_FACTOR_CONSTANT_COLOR, [14] = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        [19] = VK_BLEND_FACTOR_CONSTANT_ALPHA, [20] = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
    };
    static const VkBlendOp ops[] = { VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_REVERSE_SUBTRACT };
    VkPipelineColorBlendAttachmentState state[MAX_COLORS];
    for (unsigned i = 0; i < j->colors; i++) {
        const rl_orbis_color *c = &d->color[i];
        unsigned mask = c->format == RL_ORBIS_A8 ? c->write_mask & 8u : c->write_mask;
        if (c->format == RL_ORBIS_RA32F)
            mask = (mask & 1) | ((mask & 8) >> 2);
        state[i] = (VkPipelineColorBlendAttachmentState){ .colorWriteMask = mask, .blendEnable = c->blend,
            .srcColorBlendFactor = factors[c->rgb.source], .dstColorBlendFactor = factors[c->rgb.destination], .colorBlendOp = ops[c->rgb.operation],
            .srcAlphaBlendFactor = factors[c->alpha.source], .dstAlphaBlendFactor = factors[c->alpha.destination], .alphaBlendOp = ops[c->alpha.operation] };
    }
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = j->colors, .pAttachments = state };
    for (unsigned i = 0; i < j->colors; i++)
        for (unsigned component = 0; component < 4; component++)
            if (d->color[i].constants[component] != 0)
                cb.blendConstants[component] = d->color[i].constants[component];
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .stencilTestEnable = d->depth.stencil_test, .front = stencil_state(d->depth.front), .back = stencil_state(d->depth.back),
        .depthBoundsTestEnable = d->depth.bounds, .minDepthBounds = d->depth.bounds_min, .maxDepthBounds = d->depth.bounds_max,
        .depthTestEnable = d->depth.test, .depthWriteEnable = d->depth.write, .depthCompareOp = (VkCompareOp)d->depth.compare };
    pipeline_key key = {
        .geometry = rectangle ? (programs->rectangle_offset_one ? 3u : 1u + programs->rectangle_param1) : 0, .unorm8 = unorm8,
        .abi = !!programs->abi, .packed = !!j->waves, .shadow = !!programs->fragment_shadow,
        .logexp_abi = programs->logexp_abi | (programs->vertex_trig ? 256u : 0u),
        .samplers = j->sampler_count, .colors = j->colors, .viewport = vp, .scissor = sc,
        .topology = ia.topology, .restart = ia.primitiveRestartEnable, .discard = rs.rasterizerDiscardEnable,
        .polygon = rs.polygonMode, .provoking = r->provoking_last, .clamp = rs.depthClampEnable,
        .front_face = rs.frontFace, .cull = rs.cullMode, .bias_constant = rs.depthBiasConstantFactor,
        .bias_slope = rs.depthBiasSlopeFactor, .front = ds.front, .back = ds.back, .stencil = ds.stencilTestEnable,
        .bounds = ds.depthBoundsTestEnable, .depth = ds.depthTestEnable, .write = ds.depthWriteEnable,
        .compare = ds.depthCompareOp, .min_depth = ds.minDepthBounds, .max_depth = ds.maxDepthBounds,
    };
    memcpy(key.formats, j->formats, sizeof key.formats);
    memcpy(key.constants, cb.blendConstants, sizeof key.constants);
    memcpy(key.blend, state, j->colors * sizeof *state);
    take_pipeline(j, s, &key, programs);
    if (j->pipeline)
        return true;
    VkPipelineShaderStageCreateInfo stages[3];
    for (unsigned i = 0; i < 2; i++) {
        VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = i ? programs->pixel_bytes : programs->vertex_bytes - reader * 4,
            .pCode = i ? programs->pixel : programs->vertex + reader };
        if (rl_vkdev_result(j->CreateShaderModule(j->device, &module, NULL, &j->shader[i])))
            return false;
        stages[i] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, .module = j->shader[i], .pName = "main" };
    }
    VkSpecializationMapEntry entry = { .constantID = 0x554E, .size = sizeof unorm8 };
    VkSpecializationInfo conversion = { .mapEntryCount = 1, .pMapEntries = &entry,
                                        .dataSize = sizeof unorm8, .pData = &unorm8 };
    stages[1].pSpecializationInfo = &conversion;
    if (rectangle) {
        VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = programs->rectangle_param1 ? sizeof dual_geom : sizeof rect_geom,
            .pCode = programs->rectangle_param1 ? dual_geom : programs->rectangle_offset_one ? offset_one_geom : rect_geom };
        if (rl_vkdev_result(j->CreateShaderModule(j->device, &module, NULL, &j->shader[2])))
            return false;
        stages[2] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_GEOMETRY_BIT, .module = j->shader[2], .pName = "main" };
    }
    VkDescriptorSetLayout layouts[2] = { (VkDescriptorSetLayout)j->stages.bindings[0], (VkDescriptorSetLayout)j->stages.bindings[1] };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = programs->abi ? 2 : 0, .pSetLayouts = layouts };
    if (rl_vkdev_result(j->CreatePipelineLayout(j->device, &layout, NULL, &j->layout)))
        return false;
    VkPipelineCache cache = (VkPipelineCache)j->v->pipeline_cache;
    if (j->waves) {
        VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = (reader - 1) * 4, .pCode = programs->vertex + 1 };
        if (rl_vkdev_result(j->CreateShaderModule(j->device, &module, NULL, &j->shader[2])))
            return false;
        VkComputePipelineCreateInfo compute = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .layout = j->layout, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = j->shader[2], .pName = "main" } };
        if (rl_vkdev_result(j->CreateComputePipelines(j->device, cache, 1, &compute, NULL, &j->prepass)))
            return false;
        if (cache)
            rl_vkdev_cache_updated();
    }
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = rectangle ? 3 : 2, .pStages = stages,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &viewport, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb, .layout = j->layout, .renderPass = j->pass };
    if (rl_vkdev_result(j->CreateGraphicsPipelines(j->device, cache, 1, &ci, NULL, &j->pipeline)))
        return false;
    if (cache)
        rl_vkdev_cache_updated();
    return true;
}

static void transition(draw_job *j, unsigned i, VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                       VkAccessFlags dst, VkPipelineStageFlags before, VkPipelineStageFlags after)
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = src, .dstAccessMask = dst,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = j->image[i], .subresourceRange = { i == j->colors ? j->depth_aspects : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    if (i >= SAMPLED) {
        barrier.subresourceRange.aspectMask = j->sampled[i - SAMPLED].aspect;
        barrier.subresourceRange.layerCount = j->sampled[i - SAMPLED].layers;
        barrier.subresourceRange.levelCount = j->sampled[i - SAMPLED].levels;
    }
    j->CmdPipelineBarrier(cmd, before, after, 0, 0, NULL, 0, NULL, 1, &barrier);
}

/** @brief Bound readback by complete storage tiles. Expanded alpha and active
 * metadata resolves need the full host representation. */
static VkRect2D color_damage(const resident_color *c, bool resolved, const rl_orbis_raster *r)
{
    const rl_orbis_attachment *a = &c->surface;
    VkRect2D full = { .extent = { a->width, a->height } };
    uint32_t right = r->right < a->width ? r->right : a->width;
    uint32_t bottom = r->bottom < a->height ? r->bottom : a->height;
    const rl_orbis_color_info *info = c->info;
    if (info->bytes != info->host_bytes || resolved || r->left >= right || r->top >= bottom ||
        !(r->x <= r->left && (double)r->x + r->width >= right &&
          (r->height > 0 ? r->y <= r->top && (double)r->y + r->height >= bottom :
                           r->y >= bottom && (double)r->y + r->height <= r->top)))
        return full;
    uint32_t dx = info->tile_width - 1, dy = info->tile_height - 1;
    uint32_t x = r->left & ~dx, y = r->top & ~dy;
    right = (right - 1) | dx;
    bottom = (bottom - 1) | dy;
    right = right < a->width ? right + 1 : a->width;
    bottom = bottom < a->height ? bottom + 1 : a->height;
    return (VkRect2D){ { (int32_t)x, (int32_t)y }, { right - x, bottom - y } };
}

static void copy_area(uint8_t *dst, const uint8_t *src, const rl_orbis_attachment *a, VkRect2D area)
{
    uint32_t width = a->width, bpp = a->bytes_per_pixel;
    size_t stride = (size_t)width * bpp;
    size_t offset = (size_t)area.offset.y * stride + (size_t)area.offset.x * bpp;
    if (area.extent.width == width) {
        rl_bulk_copy(dst + offset, src + offset, stride * area.extent.height);
        return;
    }
    for (unsigned y = 0; y < area.extent.height; y++, offset += stride)
        memcpy(dst + offset, src + offset, (size_t)area.extent.width * bpp);
}

/** @brief take_target swapped the old output and input. If every guest tile
 * still matched, repair their previous difference before overlaying the new
 * one. Otherwise staging already contains the full uploaded input. */
static void snapshot(draw_job *j, const rl_orbis_depth *z)
{
    for (unsigned i = 0; i <= j->colors; i++) {
        draw_target *t = &j->outputs[i];
        if (!t->bytes)
            continue;
        const uint8_t *src = (uint8_t *)j->staging.map + (i < j->colors ? j->offsets[i] : j->colors ? j->depth_offset : 0);
        const rl_orbis_attachment *a = &t->color.surface;
        VkRect2D area = t->damage;
        if (i < j->colors && t->loaded && !j->resolved && t->color.tiles && t->color.info->host_bytes == 4 &&
            area.extent.width == a->width && area.extent.height == a->height &&
            j->spare && j->spare->workers.pool &&
            rl_orbis_snapshot_tiles(j->spare->workers.pool, a, t->before, t->after, src, &t->color.changes)) {
            t->color.damage = area;
            continue;
        }
        t->color.changes.record = false;
        if (i == j->colors && t->loaded && !z->write && !z->stencil_write) {
            uint8_t *swap = t->after;
            t->after = t->before;
            t->before = swap;
        } else if (i == j->colors || !t->loaded || (area.extent.width == a->width && area.extent.height == a->height)) {
            rl_bulk_copy(t->after, src, t->bytes);
        } else {
            VkRect2D prev = t->color.damage;
            const rl_orbis_color_info *info = t->color.info;
            bool classify = !j->resolved && t->color.tiles && info && info->host_bytes == 4 &&
                info->tile_width == 128 && info->tile_height == 128 && a->mode == RL_ORBIS_64KB_R_X &&
                a->bytes_per_pixel == 4 && a->width <= 8192 && a->height <= 8192;
            if ((!classify || !t->color.changes.valid) &&
                (prev.offset.x != area.offset.x || prev.offset.y != area.offset.y ||
                 prev.extent.width != area.extent.width || prev.extent.height != area.extent.height))
                copy_area(t->after, t->before, a, prev);
            copy_area(t->after, src, a, area);
            if (classify) {
                unsigned x = area.offset.x, y = area.offset.y;
                rl_orbis_finish_clip(j->spare ? j->spare->workers.pool : NULL, a->width, a->height,
                                     t->before, t->after, &t->color.changes, x, y,
                                     x + area.extent.width, y + area.extent.height);
                t->color.damage = area;
                continue;
            }
        }
        t->color.changes.valid = false;
        t->color.damage = area;
    }
}

static bool record(draw_job *j, const rl_orbis_pm4_draw *d, VkCommandBuffer *out)
{
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = j->v->family };
    if (rl_vkdev_result(j->CreateCommandPool(j->device, &pool, NULL, &j->pool)))
        return false;
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = j->pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    if (rl_vkdev_result(j->AllocateCommandBuffers(j->device, &alloc, out)) || rl_vkdev_result(j->BeginCommandBuffer(*out, &begin)))
        return false;
    VkCommandBuffer cmd = *out;
    if (j->waves) {
        j->v->vkCmdFillBuffer((uintptr_t)cmd, j->vertices.buffer, 0, j->vertices.size, 0);
        VkMemoryBarrier clear = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
        j->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, 1, &clear, 0, NULL, 0, NULL);
        j->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, j->prepass);
        j->v->vkCmdBindDescriptorSets((uintptr_t)cmd, VK_PIPELINE_BIND_POINT_COMPUTE, (rlvk_handle)j->layout, 0, 1, j->stages.sets, 0, NULL);
        j->CmdDispatch(cmd, j->waves, 1, 1);
        VkMemoryBarrier exports = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
        VkPipelineStageFlags readers = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        if (j->indirect) {
            readers |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
            exports.dstAccessMask |= VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        }
        j->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, readers,
                              0, 1, &exports, 0, NULL, 0, NULL);
    }
    for (unsigned slot = 0; slot < j->sampler_count; slot++) {
        unsigned image = SAMPLED + slot;
        if (j->uploads[slot].image)
            continue;
        if (j->kept_sample) {
            transition(j, image, cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            continue;
        }
        VkBufferImageCopy copies[RL_ORBIS_MAX_MIPS];
        VkExtent3D extent = j->sampled[slot].extent;
        VkDeviceSize offset = j->sampled[slot].offset;
        for (uint32_t i = 0; i < j->sampled[slot].levels; i++) {
            copies[i] = (VkBufferImageCopy){ .bufferOffset = offset,
                .imageSubresource = { j->sampled[slot].aspect, i, 0, j->sampled[slot].layers }, .imageExtent = extent };
            uint32_t unit = j->sampled[slot].unit;
            uint32_t cols = (extent.width + unit - 1) / unit, rows = (extent.height + unit - 1) / unit;
            offset += (VkDeviceSize)cols * rows * j->sampled[slot].bytes * j->sampled[slot].layers;
            offset = (offset + 3) & ~UINT64_C(3);
            extent.width = extent.width > 1 ? extent.width >> 1 : 1;
            extent.height = extent.height > 1 ? extent.height >> 1 : 1;
        }
        transition(j, image, cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        j->CmdCopyBufferToImage(cmd, (VkBuffer)j->storage[2].buffer, j->image[image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, j->sampled[slot].levels, copies);
        transition(j, image, cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }
    const rl_orbis_attachment *a = j->colors ? &d->color[0].image : j->depth_only ? &d->depth.image : &j->stores.image[0];
    VkBufferImageCopy region = { .bufferRowLength = a->width, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { a->width, a->height, 1 } };
    for (unsigned i = 0; i < j->stores.count; i++) {
        unsigned image = STORE + i;
        transition(j, image, cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        j->CmdCopyBufferToImage(cmd, (VkBuffer)j->staging.buffer, j->image[image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &j->store_region[i]);
        transition(j, image, cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }
    for (unsigned i = 0; i < j->colors; i++) {
        region.bufferOffset = j->offsets[i];
        if (j->outputs[i].loaded && !j->clear) {
            transition(j, i, cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                       VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            continue;
        }
        transition(j, i, cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (!i && j->clear) {
            VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            j->clear(cmd, j->image[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &j->clear_value, 1, &range);
        } else {
            j->CmdCopyBufferToImage(cmd, (VkBuffer)j->staging.buffer, j->image[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        transition(j, i, cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
    VkBufferImageCopy depth[2] = { region, region };
    depth[0].bufferOffset = j->depth_offset;
    depth[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    depth[1].bufferOffset = j->stencil_offset;
    depth[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    if (d->depth.test && j->outputs[j->colors].loaded) {
        transition(j, j->colors, cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                   VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT | tests, tests);
    } else if (d->depth.test) {
        transition(j, j->colors, cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        j->CmdCopyBufferToImage(cmd, (VkBuffer)j->staging.buffer, j->image[j->colors], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1 + d->depth.stencil_test, depth);
        transition(j, j->colors, cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, tests);
    }
    VkRenderPassBeginInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = j->pass, .framebuffer = j->frame,
        .renderArea = { { 0, 0 }, { a->width, a->height } } };
    j->CmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
    j->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, j->pipeline);
    if (j->stages.pool)
        j->v->vkCmdBindDescriptorSets((uintptr_t)cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, (rlvk_handle)j->layout, 0, 2, j->stages.sets, 0, NULL);
    if (j->indirect) {
        VkBuffer output = (VkBuffer)j->vertices.buffer;
        j->CmdBindIndexBuffer(cmd, output, NGG_INDEX, VK_INDEX_TYPE_UINT32);
        j->indirect(cmd, output, NGG_ARGS, 1, sizeof(VkDrawIndexedIndirectCommand));
    } else if (d->index_stride) {
        j->CmdBindIndexBuffer(cmd, (VkBuffer)j->indices.buffer, 0, d->index_stride == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        j->CmdDrawIndexed(cmd, d->count, d->instances, 0, 0, 0);
    } else {
        j->CmdDraw(cmd, d->count, d->instances, 0, 0);
    }
    j->CmdEndRenderPass(cmd);
    for (unsigned i = 0; i < j->stores.count; i++) {
        unsigned image = STORE + i;
        transition(j, image, cmd, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        j->CmdCopyImageToBuffer(cmd, j->image[image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, (VkBuffer)j->staging.buffer, 1, &j->store_region[i]);
    }
    for (unsigned i = 0; i < j->colors; i++) {
        region.bufferOffset = j->offsets[i];
        transition(j, i, cmd, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        draw_target *t = &j->outputs[i];
        t->damage = t->color.info ? color_damage(&t->color, j->resolved, &d->raster) :
                    (VkRect2D){ .extent = { a->width, a->height } };
        region.imageOffset.x = t->damage.offset.x;
        region.imageOffset.y = t->damage.offset.y;
        region.imageExtent.width = t->damage.extent.width;
        region.imageExtent.height = t->damage.extent.height;
        region.bufferOffset += ((VkDeviceSize)region.imageOffset.y * a->width + region.imageOffset.x) *
                               rl_orbis_color_desc(&d->color[i])->host_bytes;
        j->CmdCopyImageToBuffer(cmd, j->image[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, (VkBuffer)j->staging.buffer, 1, &region);
    }
    if (d->depth.write || d->depth.stencil_write || j->outputs[j->colors].color.format)
        transition(j, j->colors, cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, tests, VK_PIPELINE_STAGE_TRANSFER_BIT);
    if (d->depth.write || d->depth.stencil_write) {
        j->CmdCopyImageToBuffer(cmd, j->image[j->colors], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, (VkBuffer)j->staging.buffer, 1 + d->depth.stencil_test, depth);
    }
    if (j->kept_sample)
        transition(j, SAMPLED, cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    j->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    return !rl_vkdev_result(j->EndCommandBuffer(cmd));
}

#include "draw_checked.inc"

static bool read_4kb_s_texture(const rl_orbis_pm4 *p, const rl_orbis_attachment *a, uint32_t layers, uint8_t *out,
                                 uint32_t origin_x, uint32_t origin_y)
{
    uint32_t bytes = a->bytes_per_pixel;
    if (!layers || !a->height || a->height % layers || (!bytes || bytes > 16 || (bytes & (bytes - 1))) || a->pitch % bytes ||
        a->pipe_bank_xor || a->address % 4096)
        return false;
    uint32_t height = rl_orbis_gfx10_4kb_s_rows(bytes), width = 4096 / height / bytes;
    uint32_t rows = a->height / layers, padded_rows = (rows + height - 1) & ~(height - 1);
    uint32_t pitch = a->pitch / bytes;
    uint64_t slice = (uint64_t)a->pitch * padded_rows;
    /** @brief A ceil-sized allocation can extend one tile row beyond the
     * visible floor-sized mip. No layer stride is inferred for this case. */
    bool extra_row = layers == 1 && rows == padded_rows && a->storage_rows == padded_rows + height;
    if (a->width > pitch || pitch % width || (!extra_row && a->storage_rows != (uint64_t)padded_rows * layers))
        return false;
    if ((origin_x || origin_y) && (origin_x >= width || origin_y >= height ||
                                   a->width > width - origin_x || rows > height - origin_y))
        return false;
    rl_gfx10_small s;
    if (!rl_gfx10_small_init(&s, bytes, width, height))
        return false;
    uint8_t tile[4096];
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t top = 0; top < rows; top += height) {
            for (uint32_t left = 0; left < a->width; left += width) {
                uint64_t off;
                if (!rl_orbis_gfx10_4kb_s_2d_offset(bytes, pitch, left, top, &off) ||
                    !rl_draw_read(p, SH_TEXTURE, a->address + layer * slice + off, tile, sizeof tile))
                    return false;
                uint32_t h = rows - top < height ? rows - top : height;
                uint32_t w = a->width - left < width ? a->width - left : width;
                size_t stride = (size_t)a->width * bytes;
                uint8_t *dst = out + ((size_t)layer * rows + top) * stride + left * bytes;
                rl_gfx10_small_copy(&s, dst, tile, stride, w, h, bytes, origin_x, origin_y, false);
            }
        }
    }
    return true;
}

/** @brief Each R_X row starts with four adjacent 32-bit elements.
 * BC rows have 16 contiguous bytes. Guest accesses are outside the Vulkan
 * read guard and omit unchanged bytes. */
static bool transfer_surface(const rl_orbis_pm4 *p, const rl_orbis_attachment *a, uint8_t *before, const uint8_t *after,
                             uint32_t origin_x, uint32_t origin_y, draw_target *job, rl_shadow_kind kind)
{
    uint32_t bpp = a->bytes_per_pixel;
    uint8_t **saved = job ? (kind == SH_STENCIL ? &job->color.stencil_tiles : &job->color.tiles) : NULL;
    rl_orbis_gfx10_layout layout;
    bool small = a->mode == RL_ORBIS_4KB_S;
    if (small && (!bpp || a->pitch % bpp || a->pipe_bank_xor || (a->address & 4095) || origin_x || origin_y))
        return false;
    if (!small && a->mode && a->mode != RL_ORBIS_CI_DEPTH_1D &&
        (!bpp || !rl_orbis_gfx10_layout_init(&layout, a->mode, bpp, a->pitch / bpp, a->pipe_bank_xor)))
        return false;
    bool rgba8 = a->mode == RL_ORBIS_64KB_R_X && bpp == 4;
    if (p->publish && (a->mode == RL_ORBIS_64KB_R_X || a->mode == RL_ORBIS_64KB_Z_X) &&
        !origin_x && !origin_y && a->width <= layout.pitch && a->height <= UINT32_MAX - layout.height &&
        (rgba8 || (!(a->pitch % bpp) && !(a->storage_rows % layout.height) && a->height <= a->storage_rows))) {
        uint8_t *tile = malloc(after ? 131072 : 65536);
        if (tile) {
            bool guarded = after && !rgba8;
            uint64_t span = (uint64_t)a->pitch * a->storage_rows;
            bool ready = !guarded || (p->write == rl_orbis_agc_write && span <= SIZE_MAX &&
                                      rl_orbis_draw_write_lock(a->address, (size_t)span));
            if (saved && !after && !*saved) {
                uint64_t count = ((uint64_t)a->width + layout.width - 1) / layout.width *
                                 (((uint64_t)a->height + layout.height - 1) / layout.height);
                if (count && count <= job->limit / 65536)
                    *saved = malloc((size_t)count * 65536);
                if (*saved) {
                    size_t *size = kind == SH_STENCIL ? &job->color.stencil_bytes : &job->color.tile_bytes;
                    *size = (size_t)count * 65536;
                }
            }
            rl_orbis_tile_io io = {
                .changes = after && job ? &job->color.changes : NULL,
                .kind = kind, .read = p->read, .publish = p->publish == rl_orbis_compute_publish ? rl_orbis_draw_publish : p->publish,
                .workers = p->draw_spare ? &p->draw_spare->workers : NULL, .locked = guarded,
                .saved = saved ? *saved : NULL, .reuse = job && job->loaded
            };
            if (job && kind == SH_TARGET) {
                bool player = p->versioned_input && !p->acb && !p->trace_samples && !p->wait_check.enabled &&
                              !p->observe && !p->observe_done && !p->launch_writers && rl_orbis_versions_allowed();
                if ((player || p->isolated_input_skips) && p->profile == &rl_orbis_pm4_gfx10 && p->ordered_memory &&
                    p->write == rl_orbis_agc_write && p->publish == rl_orbis_compute_publish &&
                    !rl_shadow_on() && !rl_pair_on())
                    io.version = &job->color.input_version;
                else
                    job->color.input_version = 0;
            }
            bool ok = ready && rl_orbis_transfer_tiles(&io, a, &layout, before, after, tile);
            if (io.skipped && p->isolated_input_skips)
                ++*p->isolated_input_skips;
            if (job && !after && !io.reuse)
                job->loaded = false;
            if (guarded && ready)
                rl_orbis_compute_view_unlock();
            free(tile);
            if (ok || (after && rgba8))
                return ok;
        }
    }
    if (job) {
        job->color.input_version = 0;
        free(*saved);
        *saved = NULL;
        job->loaded = false;
    }
    for (uint32_t y = 0; y < a->height; y++) {
        for (uint32_t x = 0; x < a->width;) {
            uint64_t offset = (uint64_t)y * a->pitch + x * bpp;
            uint32_t n = a->width - x;
            if (a->mode == RL_ORBIS_CI_DEPTH_1D) {
                /** @brief AMD AddrLib addrlib1.cpp, ADDR_DEPTH_SAMPLE_ORDER:
                 * each 8x8 tile interleaves x0 y0 x1 y1 x2 y2, low bit first.
                 */
                if (bpp != 4 || origin_x || origin_y || (a->pitch & 31))
                    return false;
                uint32_t tile = (y >> 3) * (a->pitch >> 5) + (x >> 3);
                uint32_t pixel = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
                                 ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
                offset = (uint64_t)tile * 256 + pixel * 4;
                if (n > 2)
                    n = 2;
            } else if (a->mode) {
                if (small ? !rl_orbis_gfx10_4kb_s_2d_offset(bpp, a->pitch / bpp, x, y, &offset) :
                            !rl_orbis_gfx10_address(&layout, x + origin_x, y + origin_y, &offset))
                    return false;
                uint32_t run = bpp >= 8 ? 16 / bpp : a->mode == RL_ORBIS_64KB_Z_X ? 2 : 4;
                if (n > run)
                    n = run;
            }
            size_t i = ((size_t)y * a->width + x) * bpp;
            uint32_t bytes = n * bpp;
            if (!after) {
                if (!rl_draw_read(p, kind, a->address + offset, before + i, bytes))
                    return false;
            } else {
                for (uint32_t start = 0; start < bytes;) {
                    if (before[i + start] == after[i + start]) {
                        start++;
                        continue;
                    }
                    uint32_t end = start + 1;
                    while (end < bytes && before[i + end] != after[i + end])
                        end++;
                    if (!rl_shadow_write(p, kind, a->address + offset + start, after + i + start, end - start))
                        return false;
                    start = end;
                }
            }
            x += n;
        }
    }
    return true;
}

static bool transfer(const rl_orbis_pm4 *p, const rl_orbis_attachment *a, uint8_t *before, const uint8_t *after,
                     uint32_t origin_x, uint32_t origin_y, rl_shadow_kind kind)
{
    return transfer_surface(p, a, before, after, origin_x, origin_y, NULL, kind);
}

static bool upload_raw(draw_job *j, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_draw_programs *pair,
                       uint32_t limit)
{
    rlvk_buf *b = &j->storage[3];
    if (!pair->abi)
        return rl_orbis_pm4_fail(p, k, "missing V# ABI");
    if (pair->raw_bytes > limit || pair->raw_appendix_bytes > limit - pair->raw_bytes)
        return rl_orbis_pm4_fail(p, k, "V# exceeds maxStorageBufferRange");
    if (pair->raw_appendix_bytes && !pair->raw_appendix && !pair->global_address)
        return rl_orbis_pm4_fail(p, k, "missing raw appendix");
    uint32_t total = pair->raw_bytes + pair->raw_appendix_bytes;
    if (!draw_buf(j, b, total, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
        return rl_orbis_pm4_fail(p, k, "V# allocation failed");
    uint64_t base = ((uint64_t)pair->abi[0][35] << 32) | pair->abi[0][34];
    if (!rl_draw_read(p, SH_VERTEX, base, b->map, pair->raw_bytes))
        return rl_orbis_pm4_fail(p, k, "V# read failed");
    uint8_t *tail = (uint8_t *)b->map + pair->raw_bytes;
    if (pair->global_address) {
        if (!rl_draw_read(p, SH_VERTEX, pair->global_address, tail, pair->raw_appendix_bytes))
            return rl_orbis_pm4_fail(p, k, "NGG GLOBAL unreadable snapshot");
    } else if (pair->raw_appendix_bytes)
        memcpy(tail, pair->raw_appendix, pair->raw_appendix_bytes);
    if (!b->coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory, .size = UINT64_MAX };
        if (rl_vkdev_result(j->v->vkFlushMappedMemoryRanges(j->v->device, 1, &range)))
            return rl_orbis_pm4_fail(p, k, "V# flush failed");
    }
    return true;
}

static bool upload_indices(draw_job *j, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                           uint32_t limit, const uint16_t *snapshot)
{
    size_t stride = d->index_stride == 4 ? 4 : 2;
    if (d->count > SIZE_MAX / stride || !draw_buf(j, &j->indices, d->count * stride, VK_BUFFER_USAGE_INDEX_BUFFER_BIT))
        return rl_orbis_pm4_fail(p, k, "index buffer allocation failed");
    if (snapshot)
        memcpy(j->indices.map, snapshot, (size_t)d->count * sizeof *snapshot);
    else if (!rl_draw_read(p, SH_INDEX, d->index_addr, j->indices.map, (size_t)d->count * d->index_stride))
        return rl_orbis_pm4_fail(p, k, "guest index buffer read failed");
    if (d->index_stride == 1) {
        uint8_t *bytes = j->indices.map;
        for (size_t i = d->count; i--;) {
            bytes[i * 2] = bytes[i];
            bytes[i * 2 + 1] = d->restart && bytes[i] == UINT8_MAX ? UINT8_MAX : 0;
        }
    } else if (d->index_stride == 4 && limit != UINT32_MAX) {
        const uint32_t *values = j->indices.map;
        for (size_t i = 0; i < d->count; i++)
            if (values[i] > limit && !(d->restart && values[i] == UINT32_MAX))
                return rl_orbis_pm4_fail(p, k, "index exceeds maxDrawIndexedIndexValue");
    }
    if (!j->indices.coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = j->indices.memory, .size = UINT64_MAX };
        if (rl_vkdev_result(j->v->vkFlushMappedMemoryRanges(j->v->device, 1, &range)))
            return rl_orbis_pm4_fail(p, k, "index buffer flush failed");
    }
    return true;
}

static bool resolve_dcc(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_attachment *a,
                        uint64_t address, const rl_orbis_color *view, uint8_t *pixels, draw_job *job);

/** @brief Mesa d31140da GFX10_HTILE_SW_PATTERN[4], nibble to byte,
 * then slice zero and pipe XOR zero. Each entry describes 8x8 pixels. */
static uint32_t htile_offset(unsigned width, unsigned x, unsigned y)
{
    unsigned block = (y / 512) * ((width + 1023) / 1024) + x / 1024;
    unsigned low = ((x >> 1) & 4) | ((y >> 1) & 8) | ((x >> 2) & 16) | ((y >> 1) & 32) |
                   ((x >> 1) & 64) | (y & 128);
    unsigned pipe = (((x ^ y) >> 3) & 3) | (((y >> 3) ^ (x >> 4)) & 4) | (((x >> 2) ^ (y >> 3)) & 8);
    return block * 32768 + (low | (pipe << 8) | ((x & 256) << 4) | ((y & 256) << 5) | ((x & 512) << 5));
}

/** @brief Mesa ac_descriptors.h HTILE_Z(S)_CLEAR_REG and PAL c5e80007
 * Gfx9Htile::GetInitialValue. Only endpoint clears with matching registers. */
static bool htile_load(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_depth *z,
                       const uint8_t *keys, uint8_t *depth, uint8_t *stencil, draw_target *target)
{
    uint32_t clear = rl_orbis_pm4_reg(p, 0xA00B), s = rl_orbis_pm4_reg(p, 0xA00A);
    uint32_t width = z->image.width, mask = z->htile_zs ? 0xFFFFF00Fu : UINT32_MAX;
    for (unsigned y = 0; y < z->image.height; y += 8) {
        for (unsigned x = 0; x < width; x += 8) {
            uint32_t key;
            memcpy(&key, keys + htile_offset(width, x, y), 4);
            uint32_t zm = key & 15, sm = z->htile_zs ? (key >> 8) & 3 : 3;
            if (zm && zm != 15)
                return rl_orbis_pm4_fail(p, k, "unsupported HTILE ZMASK=%u", zm);
            if (sm && sm != 3)
                return rl_orbis_pm4_fail(p, k, "unsupported HTILE SMEM=%u", sm);
            if (z->htile_zs && (key & 0xCF0) != 0xF0)
                return rl_orbis_pm4_fail(p, k, "unsupported HTILE stencil pretest or reserved bits");
            if (!zm) {
                if (!p->written[RL_PM4_CONTEXT][0xB] || (clear && clear != 0x3F800000) ||
                    (key & mask) != (clear ? (z->htile_zs ? 0xFFFC0000u : 0xFFFFFFF0u) : 0))
                    return rl_orbis_pm4_fail(p, k, "unsupported HTILE depth clear or DB_DEPTH_CLEAR mismatch");
            } else if ((key & mask) != (z->htile_zs ? 0xFFFFF00Fu : 0xFFFC000Fu)) {
                return rl_orbis_pm4_fail(p, k, "unsupported HTILE expanded depth range");
            }
            if (!sm && (!p->written[RL_PM4_CONTEXT][0xA] || s > 255 || (z->htile_tc && s)))
                return rl_orbis_pm4_fail(p, k, "unsupported HTILE DB_STENCIL_CLEAR");
            if (zm && sm)
                continue;
            if (target) {
                if (target->loaded) {
                    rl_bulk_copy(depth, target->before, target->bytes);
                    target->loaded = false;
                }
                target->color.format = VK_FORMAT_UNDEFINED;
            }
            for (unsigned row = 0; row < 8; row++) {
                size_t pixel = (size_t)(y + row) * width + x;
                if (!zm)
                    for (unsigned i = 0; i < 8; i++)
                        memcpy(depth + 4 * (pixel + i), &clear, 4);
                if (!sm && z->stencil_test)
                    memset(stencil + pixel, s, 8);
            }
        }
    }
    return true;
}

bool rl_ps_load_htile(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_depth *z,
                      const uint8_t *keys, uint8_t *depth, uint8_t *stencil)
{
    return htile_load(p, k, z, keys, depth, stencil, NULL);
}

/** @brief A changed clear tile needs all 64 samples, even outside the
 * scissor. An unchanged one keeps both its clear key and stale backing. */
static bool htile_changed(rl_htile_aspect a, unsigned width, unsigned x, unsigned y, unsigned bytes)
{
    for (unsigned row = 0; row < 8; row++) {
        size_t at = ((size_t)(y + row) * width + x) * bytes;
        for (unsigned i = 0; i < 8; i++)
            if (memcmp(a.after + at + i * bytes, &a.clear, bytes))
                return true;
    }
    for (unsigned row = 0; row < 8; row++) {
        size_t at = ((size_t)(y + row) * width + x) * bytes;
        memcpy(a.after + at, a.before + at, 8 * bytes);
    }
    return false;
}

void rl_htile_update(const rl_orbis_depth *z, uint8_t *keys, rl_htile_aspect depth, rl_htile_aspect stencil)
{
    uint32_t width = z->image.width;
    for (unsigned y = 0; y < z->image.height; y += 8) {
        for (unsigned x = 0; x < width; x += 8) {
            uint8_t *entry = keys + htile_offset(width, x, y);
            uint32_t key;
            memcpy(&key, entry, 4);
            if (z->write && !(key & 15) && htile_changed(depth, width, x, y, 4))
                key = z->htile_zs ? (key & 0xFF0) | 0xFFFFF00Fu : 0xFFFC000Fu;
            if (z->stencil_write && !(key & 0x300) && htile_changed(stencil, width, x, y, 1))
                key |= 0x300;
            memcpy(entry, &key, 4);
        }
    }
}

static bool htile_publish(rl_orbis_pm4 *p, const rl_orbis_attachment *meta, const uint8_t *keys)
{
    const uint8_t *before = keys + meta->pitch;
    for (uint32_t at = 0; at < meta->pitch;) {
        if (!memcmp(before + at, keys + at, 4)) {
            at += 4;
            continue;
        }
        uint32_t start = at;
        do {
            at += 4;
        } while (at % 4096 && memcmp(before + at, keys + at, 4));
        if (!rl_shadow_write(p, SH_METADATA, meta->address + start, keys + start, at - start))
            return false;
    }
    return true;
}

static bool same_surface(const rl_orbis_attachment *a, const rl_orbis_attachment *b)
{
    return a->address == b->address && a->width == b->width && a->height == b->height &&
           a->pitch == b->pitch && a->bytes_per_pixel == b->bytes_per_pixel && a->mode == b->mode &&
           a->pipe_bank_xor == b->pipe_bank_xor && a->storage_rows == b->storage_rows;
}

/** @brief The sampler is rebuilt even on a hit. Compare every input that
 * determines the uploaded bytes, the image shape or its view. */
static bool same_texture(const rl_orbis_texture *a, const rl_orbis_texture *b)
{
    if (!same_surface(&a->image, &b->image) || a->sampled_format != b->sampled_format ||
        a->block_format != b->block_format || a->array != b->array || a->depth != b->depth ||
        a->first_layer != b->first_layer || a->face_stride != b->face_stride || a->mip_levels != b->mip_levels ||
        a->tail_x != b->tail_x || a->tail_y != b->tail_y || a->remap != b->remap ||
        (a->remap && a->selectors != b->selectors))
        return false;
    for (unsigned i = 1; i < a->mip_levels; i++)
        if (!same_surface(&a->extra_mips[i - 1], &b->extra_mips[i - 1]) ||
            a->extra_x[i - 1] != b->extra_x[i - 1] || a->extra_y[i - 1] != b->extra_y[i - 1])
            return false;
    return true;
}

/** @brief Keep image copies in texels, but read and account for the guest
 * allocation in storage elements at every mip, including partial BC blocks. */
static rl_orbis_attachment texture_elements(const rl_orbis_texture *t, rl_orbis_attachment a)
{
    if (t->block_format) {
        a.width = (a.width + 3) / 4;
        a.height = (a.height + 3) / 4;
    }
    return a;
}

/** @brief Cover the entire padded rectangle, including all slices. For
 * strided cube faces the decoder already rounds the last face end up to
 * storage_rows; verify it against the actual 4KB_S reader geometry. */
static bool texture_span(const rl_orbis_texture *t, const rl_orbis_attachment *a, uint32_t layers,
                         uint32_t x, uint32_t y, uint64_t *low, uint64_t *high)
{
    uint32_t bpp = a->bytes_per_pixel;
    uint64_t bytes = (uint64_t)a->pitch * a->storage_rows;
    if (!bpp || !bytes || bytes > RESIDENT_LIMIT || a->address > UINT64_MAX - bytes || a->pitch % bpp ||
        !a->width || a->width > a->pitch / bpp || !a->height || a->height > a->storage_rows)
        return false;
    if (a->mode == RL_ORBIS_4KB_S) {
        if (a->pipe_bank_xor || a->address % 4096 || bpp > 16 || (bpp & (bpp - 1)) || a->height % layers)
            return false;
        uint32_t h = rl_orbis_gfx10_4kb_s_rows(bpp), w = 4096 / h / bpp;
        uint32_t rows = a->height / layers;
        uint64_t slice = (uint64_t)a->pitch * ((rows + h - 1) & ~(h - 1));
        if (a->pitch / bpp % w || x >= w || y >= h || ((x || y) && (a->width > w - x || rows > h - y)))
            return false;
        if (t->face_stride) {
            if (bpp != 4 || slice > bytes || (bytes - slice) / t->face_stride < t->depth - 1)
                return false;
        } else if (slice * layers != bytes && !(layers == 1 && !(rows % h) && a->storage_rows == rows + h)) {
            return false;
        }
    } else if (t->face_stride || (!a->mode && (x || y))) {
        return false;
    } else if (a->mode) {
        if ((x || y) && (a->mode != RL_ORBIS_64KB_R_X || layers != 1 || bytes != 65536 ||
                         x > a->pitch / bpp - a->width || y > a->storage_rows - a->height))
            return false;
        uint64_t origin;
        if (!rl_orbis_gfx10_offset(a->mode, bpp, a->pitch / bpp, 0, 0, a->pipe_bank_xor, &origin) ||
            a->storage_rows % layers || (a->storage_rows / layers) % rl_orbis_gfx10_tile_rows(bpp))
            return false;
    }
    if (*low > a->address)
        *low = a->address;
    if (*high < a->address + bytes)
        *high = a->address + bytes;
    return *high - *low <= RESIDENT_LIMIT;
}

/** @brief One VM observation covers all active levels including padding and
 * holes. Disjoint mappings, aliases or any unsupported view reload normally.
 * Borrow only until the texture loop succeeds; no Vulkan allocation occurs
 * during that loop, and an error leaves the spare owning every image. */
static void version_texture(draw_job *j, const rl_orbis_pm4 *p, const rl_orbis_texture *t,
                            const rl_orbis_attachment *source, unsigned slot)
{
    if (p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory || p->read != rl_orbis_agc_read ||
        p->write != rl_orbis_agc_write || p->publish != rl_orbis_compute_publish || p->acb || p->trace_samples ||
        p->wait_check.enabled || p->observe || p->observe_done || p->launch_writers || p->isolated_draw ||
        p->isolated_input_skips || t->internal_zero || t->volume || t->line || !t->depth ||
        (!t->array && (t->depth != 1 || t->first_layer || t->face_stride)) || t->dcc_base || t->depth_compare ||
        t->mip_levels > RL_ORBIS_MAX_MIPS || (t->array && t->mip_levels > 1 && !t->face_stride))
        return;
    /** @brief For a moving binding retain only its address and a zero
     * version. The first repeat must reload and record before any hit. */
    draw_spare *s = j->spare;
    if (j->sample_map && s && slot < s->ninputs && t->image.address != s->inputs[slot].texture.image.address)
        return;
    uint64_t low = UINT64_MAX, high = 0;
    const rl_orbis_attachment *base = t->face_stride ? &t->image : source;
    if (!texture_span(t, base, t->face_stride ? 1 : t->depth, t->tail_x, t->tail_y, &low, &high))
        return;
    for (unsigned i = 1; i < t->mip_levels; i++) {
        rl_orbis_attachment mip = texture_elements(t, t->extra_mips[i - 1]);
        if (!texture_span(t, &mip, 1, t->extra_x[i - 1], t->extra_y[i - 1], &low, &high))
            return;
    }
    uint64_t previous = 0;
    if (s && slot < s->ninputs && s->inputs[slot].version && same_texture(t, &s->inputs[slot].texture))
        previous = s->inputs[slot].version;
    j->versions[slot] = rl_orbis_texture_version(low, (size_t)(high - low), previous);
    if (previous && j->versions[slot] == previous) {
        j->uploads[slot] = s->textures[slot];
        j->reused_upload = true;
    }
}

/** @brief Detach in descending order: swapping in the last spare cannot
 * disturb any lower slot still to be consumed. The upload stays read-only. */
static void take_uploads(draw_job *j)
{
    draw_spare *s = j->spare;
    j->device = (VkDevice)(uintptr_t)j->v->device;
    for (unsigned i = j->sampler_count; i--;) {
        const draw_texture *t = &j->uploads[i];
        if (!t->image)
            continue;
        j->image[SAMPLED + i] = t->image;
        j->memory[SAMPLED + i] = t->memory;
        j->view[SAMPLED + i] = t->view;
        s->textures[i] = s->textures[--s->ntextures];
        s->texture_bytes -= t->allocation;
    }
    s->ninputs = 0;
}

static bool take_target(draw_job *j, draw_spare *s, unsigned slot, size_t bytes)
{
    draw_target *t = &j->outputs[slot];
    t->bytes = bytes;
    t->limit = j->budget.item;
    for (unsigned i = 0; s && i < s->ntargets; i++) {
        draw_target *entry = &s->targets[i];
        resident_color *c = &entry->color;
        if (entry->bytes != bytes || c->format != t->color.format ||
            (c->image && (!same_surface(&c->surface, &t->color.surface) || !same_surface(&c->stencil, &t->color.stencil))))
            continue;
        draw_target old = remove_target(s, i);
        t->before = old.after;
        t->after = old.before;
        if (old.color.image) {
            t->color = old.color;
            j->image[slot] = old.color.image;
            j->memory[slot] = old.color.memory;
            j->view[slot] = old.color.view;
            t->loaded = true;
        } else {
            memset(t->before, 0, bytes);
        }
        return true;
    }
    t->before = calloc(1, bytes);
    t->after = malloc(bytes);
    return t->before && t->after;
}

static bool read_target(rl_orbis_pm4 *p, draw_target *t, const rl_orbis_attachment *image, size_t offset, rl_shadow_kind kind)
{
    uint8_t *before = t->before + offset;
    uint8_t *input = !image->mode && t->loaded ? t->after + offset : before;
    if (!transfer_surface(p, image, input, NULL, 0, 0, image->mode && t->color.format ? t : NULL, kind))
        return false;
    if (input != before) {
        size_t n = (size_t)image->width * image->height * image->bytes_per_pixel;
        t->loaded = !memcmp(input, before, n);
        if (!t->loaded)
            rl_bulk_copy(before, input, n);
    }
    return true;
}

static void plan_dcc_clear(draw_job *j, const rl_orbis_color *c)
{
    if (!rl_orbis_color_desc(c)->dcc)
        return;
    const rl_orbis_attachment *a = &c->image;
    const uint8_t *page = j->dcc;
    unsigned key = page[rl_orbis_gfx10_key_offset(0, 0, a->pipe_bank_xor)];
    if (key & 63)
        return;
    for (unsigned top = 0; top < a->height; top += 512) {
        for (unsigned left = 0; left < a->width; left += 512, page += 4096) {
            for (unsigned y = top; y < top + 512 && y < a->height; y += 8)
                for (unsigned x = left; x < left + 512 && x < a->width; x += 8)
                    if (page[rl_orbis_gfx10_key_offset(x, y, a->pipe_bank_xor)] != key)
                        return;
        }
    }
    j->clear = (PFN_vkCmdClearColorImage)DRAW_PROC(j->v, CmdClearColorImage);
    float rgb = key & 128 ? 1.0f : 0.0f;
    j->clear_value = (VkClearColorValue){ .float32 = { rgb, rgb, rgb, key & 64 ? 1.0f : 0.0f } };
}

static bool preload_stores(draw_job *j, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, draw_target *aux)
{
    rl_pixel_output outputs[MAX_STORES];
    size_t offset = 0;
    for (unsigned i = 0; i < j->stores.count; i++) {
        const rl_orbis_attachment *a = &j->stores.image[i];
        uint32_t pitch = j->stores.format == VK_FORMAT_R32_UINT ? a->pitch : a->width * 4;
        j->store_region[i] = (VkBufferImageCopy){ .bufferOffset = offset, .bufferRowLength = pitch / 4,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { a->width, a->height, 1 } };
        if (j->stores.format != VK_FORMAT_R32_UINT)
            return transfer(p, a, aux->before, NULL, 0, 0, SH_STORE) ||
                   rl_orbis_pm4_fail(p, k, "guest fragment storage image read failed");
        outputs[i] = (rl_pixel_output){ .addr = a->address, .pitch = pitch, .width = a->width, .height = a->height,
            .before = aux->before + offset, .after = aux->after + offset };
        offset += (size_t)pitch * a->height;
    }
    const char *stop = rl_pixel_preload(&j->pixel_vm, outputs, j->stores.count);
    return !stop || rl_orbis_pm4_fail(p, k, "%s", stop);
}

static bool prepare(draw_job *j, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d, const rl_orbis_draw_programs *programs,
                    size_t bytes, VkCommandBuffer *cmd)
{
    const rlvk_dev *v = j->v;
    j->device = (VkDevice)(uintptr_t)v->device;
#define LOAD(name)                                                                                                  \
    if (!(j->name = (PFN_vk##name)DRAW_PROC(v, name)))                                                              \
        return false;
    DRAW_PROCS(LOAD)
#undef LOAD
    for (unsigned slot = 0; slot < j->sampler_count; slot++) {
        const rl_orbis_texture *sample = &programs->texture[slot];
        VkSamplerCreateInfo sampler = draw_sampler_info(sample);
        VkFormat fmt = sample->block_format ? (VkFormat)sample->block_format :
                       (VkFormat)sample->sampled_format;
        if ((!j->kept_sample && !j->uploads[slot].image && !create_image(j, &sample->image, SAMPLED + slot, fmt, sample)) ||
            rl_vkdev_result(j->CreateSampler(j->device, &sampler, NULL, &j->sampler[slot])))
            return rl_orbis_pm4_fail(p, k, "Vulkan sampled image or sampler creation failed");
    }
    draw_spare *s = p->draw_spare;
    const rl_orbis_color *c = &d->color[0];
    if (!draw_buf(j, &j->staging, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;
    for (unsigned i = 0; i < j->colors; i++) {
        const rl_orbis_color *cb = &d->color[i];
        const rl_orbis_attachment *image = &cb->image;
        const rl_orbis_color_info *info = rl_orbis_color_desc(cb);
        size_t size = (size_t)image->width * image->height * info->host_bytes;
        if (p->publish && size <= j->budget.item && image->width <= image->pitch / image->bytes_per_pixel &&
            image->height <= image->storage_rows && (!image->mode || image->mode == RL_ORBIS_64KB_R_X ||
            image->mode == RL_ORBIS_64KB_Z_X) && (!cb->dcc_bytes || info->dcc))
            j->outputs[i].color = (resident_color){ .surface = *image, .format = color_format(cb), .info = info };
        if (!take_target(j, s, i, size))
            return rl_orbis_pm4_fail(p, k, "out of memory staging color target");
    }
    draw_target *aux = &j->outputs[j->colors];
    size_t start = j->colors ? j->depth_offset : 0;
    const rl_orbis_depth *z = &d->depth;
    if (p->publish && z->test && bytes - start <= j->budget.item &&
        (!z->image.mode || (z->image.mode == RL_ORBIS_64KB_Z_X && p->write == rl_orbis_agc_write)) &&
        (!z->stencil_test || z->stencil.mode == z->image.mode)) {
        aux->color.surface = z->image;
        aux->color.format = depth_format(z);
        if (z->stencil_test)
            aux->color.stencil = z->stencil;
    }
    if (bytes > start && !take_target(j, s, j->colors, bytes - start))
        return rl_orbis_pm4_fail(p, k, "out of memory staging auxiliary target");
    if (j->stores.format != VK_FORMAT_R32_UINT && rl_shadow_on()) {
        rl_shadow_load(p, d, j->colors);
        if (rl_pair_on())
            j->pair_job = rl_pair_load(p, d, j->colors, j->dcc);
    }
    if (j->stores.count && !preload_stores(j, p, k, aux))
        return false;
    for (unsigned i = 0; i < j->colors; i++)
        if (!read_target(p, &j->outputs[i], &d->color[i].image, 0, SH_TARGET))
            return rl_orbis_pm4_fail(p, k, "guest color target read failed");
    if (d->depth.test && !read_target(p, aux, &d->depth.image, 0, SH_DEPTH))
        return rl_orbis_pm4_fail(p, k, "guest depth target read failed");
    if (d->depth.stencil_test && !read_target(p, aux, &d->depth.stencil, j->stencil_offset - start, SH_STENCIL))
        return rl_orbis_pm4_fail(p, k, "guest stencil target read failed");
    if (c->dcc_bytes)
        plan_dcc_clear(j, c);
    for (unsigned i = 0; i < j->colors; i++) {
        draw_target *t = &j->outputs[i];
        if (t->loaded || j->clear)
            continue;
        uint8_t *dst = (uint8_t *)j->staging.map + j->offsets[i];
        rl_bulk_copy(dst, t->before, t->bytes);
        if (d->color[i].format == RL_ORBIS_A8)
            for (size_t n = 0; n < t->bytes / 4; n++)
                dst[4 * n + 3] = t->before[n];
    }
    if (aux->bytes && !aux->loaded)
        rl_bulk_copy((uint8_t *)j->staging.map + start, aux->before, aux->bytes);
    if (d->depth.htile.pitch && !htile_load(p, k, &d->depth, j->dcc + d->color[0].dcc_bytes,
                                           (uint8_t *)j->staging.map + j->depth_offset,
                                           (uint8_t *)j->staging.map + j->stencil_offset, aux))
        return false;
    if (d->color[0].dcc_bytes && !resolve_dcc(p, k, &d->color[0].image, 0, c, j->staging.map, j))
        return false;
    if (!j->staging.coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = j->staging.memory, .size = UINT64_MAX };
        if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range)))
            return false;
    }
    if (!target(j, d) || !pipeline(j, d, programs, s) || !record(j, d, cmd))
        return false;
    if (s && s->completed_fence) {
        j->fence = s->completed_fence;
        s->completed_fence = 0;
        if (!rl_vkdev_result(v->vkResetFences(v->device, 1, &j->fence)))
            return true;
        if (rl_vkdev_lost())
            return false;
        v->vkDestroyFence(v->device, j->fence, NULL);
        j->fence = 0;
    }
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    return !rl_vkdev_result(v->vkCreateFence(v->device, &fi, NULL, &j->fence));
}

static bool read_tiled_array(const rl_orbis_pm4 *p, rl_orbis_attachment slice, uint32_t first,
                             uint32_t layers, uint8_t *out)
{
    if (!layers || slice.height % layers || slice.storage_rows % layers)
        return false;
    slice.height /= layers;
    slice.storage_rows /= layers;
    uint32_t base_xor = slice.pipe_bank_xor;
    for (uint32_t z = first; z < first + layers; z++) {
        uint32_t pipes = ((z & 1) << 3) | ((z & 2) << 1) | ((z & 4) >> 1) | ((z & 8) >> 3);
        slice.pipe_bank_xor = base_xor ^ pipes;
        if (!transfer(p, &slice, out, NULL, 0, 0, SH_TEXTURE))
            return false;
        slice.address += (uint64_t)slice.pitch * slice.storage_rows;
        out += (size_t)slice.width * slice.height * slice.bytes_per_pixel;
    }
    return true;
}

static bool overlaps(const rl_orbis_attachment *a, const rl_orbis_attachment *b)
{
    return a->address < b->address + (uint64_t)b->pitch * b->storage_rows &&
           b->address < a->address + (uint64_t)a->pitch * a->storage_rows;
}

const char *rl_htile_layout(const rl_orbis_depth *depth, const rl_orbis_color *colors, unsigned count)
{
    const rl_orbis_attachment *z = &depth->image, *ht = &depth->htile;
    if (!depth->test || z->mode != RL_ORBIS_64KB_Z_X || z->bytes_per_pixel != 4 ||
        !z->width || !z->height || z->width > 16384 || z->height > 16384 || ((z->width | z->height) & 7) ||
        ht->pitch != ((z->width + 1023) / 1024) * ((z->height + 511) / 512) * 32768 ||
        (depth->stencil_test && !depth->htile_zs))
        return "invalid HTILE layout";
    if (overlaps(ht, z) || (depth->stencil_test && overlaps(ht, &depth->stencil)))
        return "HTILE metadata overlaps depth or stencil";
    for (unsigned i = 0; i < count; i++)
        if (overlaps(ht, &colors[i].image))
            return "HTILE metadata overlaps color";
    return NULL;
}

static bool overlaps_depth(const rl_orbis_attachment *a, const rl_orbis_depth *z)
{
    return (z->test && overlaps(a, &z->image)) || (z->stencil_test && overlaps(a, &z->stencil)) ||
           (z->htile.pitch && overlaps(a, &z->htile));
}

/** @brief Mesa Gfx10Lib::HwlComputeSurfaceInfoTiled and Lib::GetMipTailDim,
 * thin 64 KiB R_X and 4 KiB S, single slice. Pack small levels in one tile before
 * full tiles in descending mip order. Coordinates are in storage elements. */
static uint64_t tiled_level(uint32_t unit, uint32_t tile, uint32_t w, uint32_t h, uint32_t bytes,
                            uint32_t level, uint32_t last, uint32_t *pitch, uint32_t *rows,
                            uint32_t *tail_x, uint32_t *tail_y)
{
    uint32_t limit = tile == 4096 ? 8 : 12;
    uint32_t scale = tile == 4096 ? 4 : 16;
    uint32_t height_align = tile == 4096 ? rl_orbis_gfx10_4kb_s_rows(bytes) : rl_orbis_gfx10_tile_rows(bytes);
    uint32_t width = tile / height_align / bytes, first = 0;
    *tail_x = *tail_y = 0;
    uint64_t offset = 0;
    for (; first <= last; first++) {
        uint32_t divisor = unit << first;
        uint32_t cols = (w + divisor - 1) / divisor, lines = (h + divisor - 1) / divisor;
        if (last && cols <= width / 2 && lines <= height_align && last - first < limit)
            break;
        uint32_t stride, height;
        rl_gfx10_pad(cols, lines, width, height_align, &stride, &height);
        if (first == level) {
            *pitch = stride;
            *rows = height;
        } else if (first > level)
            offset += (uint64_t)stride * height * bytes;
    }
    if (first > last)
        return offset;
    if (level < first)
        return offset + tile;
    uint32_t m = limit - 1 - (level - first);
    uint32_t slot = m > 6 ? 1u << (m - 4) : m;
    uint32_t x = 0, y = 0;
    for (unsigned i = 0; i < 4; i++) {
        x |= ((slot >> (2 * i + 1)) & 1) << i;
        y |= ((slot >> (2 * i)) & 1) << i;
    }
    *tail_x = x * (width / scale);
    *tail_y = y * (height_align / scale);
    *pitch = width;
    *rows = height_align;
    return 0;
}

static bool check_texture_overlap(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                  const rl_orbis_pm4_draw *d, const rl_orbis_attachment *image)
{
    for (unsigned i = 0; i < 8; i++)
        if ((i == 0 || d->color[i].image.bytes_per_pixel) && overlaps(image, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "unsupported texture overlaps active attachment");
    return !overlaps_depth(image, &d->depth) || rl_orbis_pm4_fail(p, k, "unsupported texture overlaps active attachment");
}

/** @brief Mesa GFX10 AddrLib lays out aligned linear mip storage in
 * descending order with ceil dimensions. Vulkan sees floor dimensions. */
static void linear_mips(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                        rl_orbis_texture *texture, uint64_t address, uint32_t w, uint32_t h,
                        uint32_t base, uint32_t last, uint32_t max_mip, uint32_t bytes)
{
    uint32_t unit = texture->block_format ? 4 : 1;
    texture->mip_levels = last - base + 1;
    for (uint32_t i = max_mip + 1; i-- > base;) {
        uint32_t divisor = unit << i;
        uint32_t pitch = (((w + divisor - 1) / divisor) * bytes + 255) & ~255u;
        uint32_t rows = (h + divisor - 1) / divisor;
        uint64_t size = (uint64_t)pitch * rows;
        if (address >= (UINT64_C(1) << 48) || size > (UINT64_C(1) << 48) - address) {
            rl_orbis_pm4_fail(p, k, "unsupported texture mip address overflow");
            return;
        }
        if (i <= last) {
            rl_orbis_attachment *level = i == base ? &texture->image : &texture->extra_mips[i - base - 1];
            *level = (rl_orbis_attachment){ address, w >> i ? w >> i : 1, h >> i ? h >> i : 1, pitch, bytes, 0, 0, rows };
            if (!check_texture_overlap(p, k, d, level))
                return;
            if (size > SIZE_MAX || !rl_orbis_agc_accessible(address, (size_t)size, RL_VM_R)) {
                rl_orbis_pm4_fail(p, k, "texture mip level %u outside readable mapped memory", i);
                return;
            }
        }
        address += size;
    }
}

/** @brief Recognize native implicit samples in trusted catalog modules. Ordinary
 * mip chains require exactly one; anisotropy also admits multiple. */
static bool texture_lod_implicit(const rl_orbis_graphics *stage, bool single)
{
    enum { SAMPLE_IMPLICIT_LOD = 87, SAMPLE_EXPLICIT_LOD = 88, SAMPLE_LAST = 94, QUERY_SIZE_LOD = 103 };
    const uint32_t *module = stage->spv;
    size_t words = stage->spv_bytes / sizeof(*module);
    if (!module || words < 5 || stage->spv_bytes % sizeof(*module) || module[0] != 0x07230203u)
        return false;
    bool implicit = false;
    for (size_t i = 5; i < words;) {
        uint32_t op = module[i] & 65535u, count = module[i] >> 16;
        if (!count || count > words - i || (op >= SAMPLE_EXPLICIT_LOD && op <= SAMPLE_LAST) || op == QUERY_SIZE_LOD)
            return false;
        if (op == SAMPLE_IMPLICIT_LOD) {
            if (count != 5 || (single && implicit))
                return false;
            implicit = true;
        }
        i += count;
    }
    return implicit;
}

static bool texture_lod_fixed(const rl_orbis_texture *texture)
{
    if (texture->mip_levels <= 1)
        return true;
    if (texture->mag_linear != texture->min_linear && !texture->min_lod && texture->max_lod > 0)
        return false;
    float last = (float)(texture->mip_levels - 1);
    float low = texture->min_lod < last ? texture->min_lod : last;
    float high = texture->max_lod < last ? texture->max_lod : last;
    if (texture->mip_linear)
        return low == high && (float)(uint32_t)low == low;
    low += 0.5f;
    high += 0.5f;
    return (uint32_t)low == (uint32_t)high && (float)(uint32_t)low != low;
}

/** @brief The LZ lowering emits OpConstant f32 +0 and a Lod-only sample.
 * A dynamic level, bias, gradients or another sample opcode is not LZ. */
static bool texture_lod_zero(const rl_orbis_graphics *stage)
{
    const uint32_t *m = stage->spv;
    size_t words = stage->spv_bytes / sizeof(*m);
    if (!m || words < 5 || stage->spv_bytes % sizeof(*m) || m[0] != 0x07230203u)
        return false;
    uint32_t f32 = 0, zero = 0;
    bool sampled = false;
    for (size_t i = 5; i < words;) {
        unsigned count = m[i] >> 16, op = m[i] & 65535u;
        if (!count || count > words - i)
            return false;
        if (op == 22 && count == 3 && m[i + 2] == 32)
            f32 = m[i + 1];
        if (op == 43 && count == 4 && f32 && m[i + 1] == f32 && !m[i + 3])
            zero = m[i + 2];
        if ((op >= 87 && op <= 99) || (op >= 101 && op <= 107)) {
            if (op != 88 || count != 7 || m[i + 5] != 2 || !zero || m[i + 6] != zero)
                return false;
            sampled = true;
        }
        i += count;
    }
    return sampled;
}

/** @brief Same PS5 RESOURCE_LEVEL convention as the indexed BC3 path:
 * 2D, identity, single-level 4KB_S, PERF_MOD 7 and no metadata. */
static bool level_zero_bc(const uint32_t *t, uint32_t format)
{
    uint32_t selectors = format == 175 ? 0x204u : format == 177 ? 0x22Cu : 0xFACu;
    return (t[1] & 0x3FFFFF00u) == (format << 20) && !(t[2] & 0x70003000u) &&
           t[3] == ((9u << 28) | (RL_ORBIS_4KB_S << 20) | selectors) && !t[4] && t[5] == 0x700000u && !t[6] && !t[7];
}

static bool level_zero_anisotropy(const uint32_t *t)
{
    return level_zero_bc(t, 173) && t[8] == (2u << 9) && t[9] == (4095u << 12) &&
           t[10] == ((15u << 20) | (2u << 24) | (2u << 26)) && !t[11];
}

static bool sampled_anisotropy(const uint32_t *t)
{
    return ((t[1] >> 20) & 511u) == 56 && t[3] == ((9u << 28) | (RL_ORBIS_64KB_R_X << 20) | 0xFACu) &&
           !t[4] && !(t[5] & 0xF0u) && !t[11] && (t[8] & ~63u) == (2u << 9) &&
           t[10] == ((15u << 20) | (2u << 24) | (2u << 26));
}

/** @brief GFX10.3 direct T# and S# in PS user data. See Mesa gfx10-rsrc.json,
 * ac_descriptors.c and gpus/amdgpu/src/lower/mimg.rs. Only the private ABI
 * copy receives the dense pitch; the guest descriptor stays unchanged. */
static void sampled_view(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t *t,
                         const rl_orbis_pm4_draw *d, rl_orbis_texture *texture, bool ordered, bool level_zero,
                         bool indexed_chain)
{
    rl_orbis_attachment *image = &texture->image;
    if ((t[3] >> 28) != (texture->line ? 8u : texture->array ? 13u : texture->volume ? 10u : 9u))
        rl_orbis_pm4_fail(p, k, "unsupported texture TYPE");
    if (t[6] & (3 << 20)) {
        uint32_t type = t[3] >> 28, last_level = (t[3] >> 16) & 15;
        bool msaa = type == 14 || type == 15;
        bool pitch = type == 8 || type == 9 || type == 14;
        rl_orbis_pm4_fail(p, k, "unsupported texture COMPRESSION_EN=%u WRITE_COMPRESS_ENABLE=%u layout=%u format=%u samples=%u "
                          "layers=%u..%u mips=%u..%u max_mip=%u type=%u", (t[6] >> 21) & 1, (t[6] >> 20) & 1,
                          (t[3] >> 20) & 31, (t[1] >> 20) & 511, msaa ? 1u << last_level : 1u,
                          (t[4] >> 16) & 8191, pitch ? 0 : t[4] & 8191, (t[3] >> 12) & 15,
                          msaa ? 0 : last_level, msaa ? 0 : (t[5] >> 4) & 15, type);
    }
    if (t[6] || t[7])
        rl_orbis_pm4_fail(p, k, "unsupported texture metadata or control");
    uint32_t level = (t[3] >> 12) & 15, last = (t[3] >> 16) & 15, max_mip = (t[5] >> 4) & 15;
    if (level > last || last > max_mip)
        rl_orbis_pm4_fail(p, k, "unsupported texture BASE_LEVEL, LAST_LEVEL or MAX_MIP");
    uint32_t format = (t[1] >> 20) & 511;
    if (texture->depth_compare && (format != 22 || t[3] != 0x90000804u || max_mip ||
                                  texture->array || texture->volume || !texture->combined)) {
        rl_orbis_pm4_fail(p, k, "IMAGE_SAMPLE_C_LZ requires a linear single-level D32 view");
        return;
    }
    switch (format) {
    case 1: texture->sampled_format = VK_FORMAT_R8_UNORM; break;
    case 7: texture->sampled_format = VK_FORMAT_R16_UNORM; break;
    case 14: texture->sampled_format = VK_FORMAT_R8G8_UNORM; break;
    case 22:
        if (texture->depth_compare)
            texture->sampled_format = VK_FORMAT_D32_SFLOAT;
        else
            rl_orbis_pm4_fail(p, k, "unsupported texture FORMAT %u", format);
        break;
    case 36: texture->sampled_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32; break;
    case 71: texture->sampled_format = VK_FORMAT_R16G16B16A16_SFLOAT; break;
    case 77: texture->sampled_format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
    case 56: texture->sampled_format = VK_FORMAT_R8G8B8A8_UNORM; break;
    case 130:
        if (!texture->combined)
            rl_orbis_pm4_fail(p, k, "sRGB texture requires combined sampler");
        texture->sampled_format = VK_FORMAT_R8G8B8A8_SRGB;
        break;
    case 169: texture->block_format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; break;
    case 170: texture->block_format = VK_FORMAT_BC1_RGBA_SRGB_BLOCK; break;
    case 171: texture->block_format = VK_FORMAT_BC2_UNORM_BLOCK; break;
    case 172: texture->block_format = VK_FORMAT_BC2_SRGB_BLOCK; break;
    case 173: texture->block_format = VK_FORMAT_BC3_UNORM_BLOCK; break;
    case 174: texture->block_format = VK_FORMAT_BC3_SRGB_BLOCK; break;
    case 175: texture->block_format = VK_FORMAT_BC4_UNORM_BLOCK; break;
    case 177: texture->block_format = VK_FORMAT_BC5_UNORM_BLOCK; break;
    case 181: texture->block_format = VK_FORMAT_BC7_UNORM_BLOCK; break;
    case 182: texture->block_format = VK_FORMAT_BC7_SRGB_BLOCK; break;
    default: rl_orbis_pm4_fail(p, k, "unsupported texture FORMAT %u", format); break;
    }
    if (t[1] & 0x200FFF00)
        rl_orbis_pm4_fail(p, k, "unsupported texture MIN_LOD or control");
    if (t[2] & 0x70003000u)
        rl_orbis_pm4_fail(p, k, "unsupported texture WORD2 reserved bits");
    /** @brief The indexed PS5 dimension-only WORD2 inference also applies to
     * 2D chains. All other image and sampler controls are validated below. */
    if (!(t[2] & (1u << 31)) && !indexed_chain)
        rl_orbis_pm4_fail(p, k, "unsupported texture RESOURCE_LEVEL");
    if (t[5] & 15)
        rl_orbis_pm4_fail(p, k, "unsupported texture ARRAY_PITCH");
    if (t[5] & (4095u << 8))
        rl_orbis_pm4_fail(p, k, "unsupported texture MIN_LOD_WARN");
    if (t[5] & (1u << 23))
        rl_orbis_pm4_fail(p, k, "unsupported texture CORNER_SAMPLES");
    if (t[5] & (1u << 25))
        rl_orbis_pm4_fail(p, k, "unsupported texture LOD_HDW_CNT_EN");
    if (t[5] & (1u << 26))
        rl_orbis_pm4_fail(p, k, "unsupported texture PRT_DEFAULT");
    if (t[5] & (1u << 31))
        rl_orbis_pm4_fail(p, k, "unsupported texture BIG_PAGE");
    if (t[5] & 0x79000000u)
        rl_orbis_pm4_fail(p, k, "unsupported texture WORD5 reserved bits");
    uint32_t channels = format == 175 || format == 1 || format == 7 || texture->depth_compare ? 1 :
                        format == 177 || format == 14 ? 2 : format == 36 ? 3 : 4;
    texture->selectors = t[3] & 4095;
    for (unsigned i = 0; i < 4; i++) {
        unsigned sel = (texture->selectors >> (3 * i)) & 7;
        unsigned identity = i < channels ? 4 + i : i == 3;
        if (sel == 2 || sel == 3 || sel >= 4 + channels)
            rl_orbis_pm4_fail(p, k, "unsupported texture DST_SEL%u %u", i, sel);
        texture->remap |= sel != identity;
    }
    if ((texture->remap && !texture->combined) || (t[3] & 0xE000000))
        rl_orbis_pm4_fail(p, k, "unsupported texture DST_SEL ABI or BC_SWIZZLE");
    uint32_t mode = (t[3] >> 20) & 31;
    uint32_t first_layer = texture->array ? (t[4] >> 16) & 8191 : 0;
    texture->first_layer = first_layer;
    if (texture->array) {
        if (first_layer > (t[4] & 8191))
            rl_orbis_pm4_fail(p, k, "texture BASE_ARRAY exceeds last slice");
        if (t[4] & 0xE000E000u)
            rl_orbis_pm4_fail(p, k, "unsupported array reserved bits");
        if (level || last || max_mip || (!mode && format != 56) || (mode && !texture->combined))
            rl_orbis_pm4_fail(p, k, "unsupported array slice stride: require one tiled combined level or linear RGBA8");
        if (p->error[0])
            return;
    }
    if (!texture->array && (t[4] >> 14))
        rl_orbis_pm4_fail(p, k, "unsupported texture BASE_ARRAY");
    if (!texture->block_format && format != 56 && format != 130 &&
        (!texture->combined || texture->volume || (mode && format == 36)))
        rl_orbis_pm4_fail(p, k, "unsupported sampled FORMAT %u ABI, TYPE or SW_MODE", format);
    if (texture->block_format && (!texture->combined || texture->volume || (!texture->array && t[4])))
        rl_orbis_pm4_fail(p, k, "unsupported BC sampler ABI, TYPE, or PITCH");
    if (texture->volume) {
        if (mode)
            rl_orbis_pm4_fail(p, k, "unsupported 3D texture SW_MODE");
        if (max_mip || (t[4] & (1u << 13)))
            rl_orbis_pm4_fail(p, k, "unsupported 3D texture MAX_MIP or PITCH_MSB");
        texture->clamp_z = (t[8] >> 6) & 7;
        if (texture->clamp_z > 2)
            rl_orbis_pm4_fail(p, k, "unsupported 3D sampler CLAMP_Z");
    }
    texture->depth = (texture->volume || texture->array) ? 1 + (t[4] & 8191) - first_layer : 1;
    bool small = mode == RL_ORBIS_4KB_S && texture->combined && !texture->volume;
    if (mode && mode != RL_ORBIS_64KB_R_X && !small)
        rl_orbis_pm4_fail(p, k, "unsupported texture SW_MODE");
    if (mode && !texture->array && t[4])
        rl_orbis_pm4_fail(p, k, "unsupported tiled texture DEPTH or PITCH");
    texture->clamp_x = t[8] & 7;
    texture->clamp_y = (t[8] >> 3) & 7;
    bool border_shape = texture->combined && ((t[8] >> 6) & 7) <= 2 && format == 56 &&
                        !texture->remap && !texture->volume && !texture->array;
    /** @brief Mesa radv_tex_bordercolor maps SQ_TEX_BORDER_COLOR_TRANS_BLACK
     * to Vulkan transparent black; descriptor type and pointer are both zero. */
    texture->transparent_border = border_shape && !t[11] && !mode && !level && !last && !max_mip &&
                                  !t[9] && !t[10] && (t[8] & (1u << 27));
    bool opaque = texture->combined && ((t[8] >> 6) & 7) <= 2 && (t[11] == (1u << 30) || t[11] == (2u << 30));
    bool border = (opaque && border_shape) || texture->transparent_border;
    texture->white_border = t[11] == (2u << 30);
    if ((texture->clamp_x > 2 && !(border && texture->clamp_x == 6)) ||
        (texture->clamp_y > 2 && !(border && texture->clamp_y == 6)) || (!texture->combined && (t[8] & 63) != 18))
        rl_orbis_pm4_fail(p, k, "unsupported sampler CLAMP_X or CLAMP_Y");
    /** @brief Mesa ac_descriptors.c uses unsigned fixed-point LOD with eight
     * fraction bits. radv_sampler.c maps POINT and LINEAR mip modes. */
    uint32_t mip_filter = (t[10] >> 26) & 3;
    uint32_t filters = t[10] & ~(3u << 26);
    uint32_t min_lod = t[9] & 4095, max_lod = (t[9] >> 12) & 4095;
    uint32_t w = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
    uint32_t h = 1 + ((t[2] >> 14) & 16383);
    /** @brief PAL c5e80007 SQ_TEX_Z_FILTER_LINEAR is 2. A 2D lookup has no Z
     * axis; for a 1x1x1 volume without border each Z tap is the same texel.
     * A single view level also makes both mip taps select that level. Keep
     * the guest LOD bounds and equal XY filters in the native sampler. */
    bool one_level_linear = texture->combined && !texture->array && (!texture->block_format || small) &&
                            !level && !last && !max_mip &&
                            (!texture->volume || (w == 1 && h == 1 && texture->depth == 1)) &&
                            (filters == 0x00500000u || filters == 0x02500000u);
    if (one_level_linear || (indexed_chain && ((filters >> 24) & 3) == 2))
        filters &= ~(3u << 24);
    bool linear_rgba = texture->combined && !texture->volume && !texture->array && !mode && format == 56;
    bool mip_chain = level < last && (indexed_chain || linear_rgba || (small && format == 56)) &&
                     (mip_filter == 1 || mip_filter == 2);
    bool linear_view = (linear_rgba && (mip_chain || (max_mip && level == last))) || (indexed_chain && !mode);
    if (indexed_chain && (t[8] & (1u << 15)))
        rl_orbis_pm4_fail(p, k, "indexed mip chain requires normalized sampler coordinates");
    if (indexed_chain && !mip_filter)
        rl_orbis_pm4_fail(p, k, "indexed mip chain requires point or linear MIP_FILTER");
    if (indexed_chain && ((t[8] >> 6) & 7) > 2)
        rl_orbis_pm4_fail(p, k, "unsupported indexed mip sampler CLAMP_Z");
    if ((t[9] || mip_filter) && level != last && !mip_chain)
        rl_orbis_pm4_fail(p, k, "unsupported multi-level sampler LOD or FILTER");
    texture->min_lod = min_lod / 256.0f;
    texture->max_lod = max_lod / 256.0f;
    texture->mip_linear = mip_filter == 2;
    bool mixed = texture->combined && (format == 56 || indexed_chain) && !texture->array && !texture->volume && (level == last || mip_chain) &&
                 (filters == (1u << 20) || filters == (4u << 20));
    /** @brief RDNA 2 ISA table 46: XY filter 3 is anisotropic bilinear,
     * MAX_ANISO_RATIO 2 selects 4x, and a 2D view has no Z filter axis. */
    bool aniso = ordered && texture->combined && !texture->array && !texture->volume &&
                 (sampled_anisotropy(t) || (level_zero && level_zero_anisotropy(t)));
    bool linear = aniso || mixed || (texture->combined && filters == (5u << 20));
    texture->mag_linear = linear && (filters & (1u << 20));
    texture->min_linear = linear && (filters & (4u << 20));
    texture->anisotropy = aniso ? 4.0f : 1.0f;
    uint32_t sampler_control = t[8];
    if (texture->depth_compare) {
        if (sampler_control & (1u << 15)) {
            rl_orbis_pm4_fail(p, k, "IMAGE_SAMPLE_C_LZ requires normalized sampler coordinates");
            return;
        }
        texture->depth_compare_op = (sampler_control >> 12) & 7;
        sampler_control &= ~(7u << 12);
    }
    if (!aniso && (sampler_control & (7u << 9)))
        rl_orbis_pm4_fail(p, k, "unsupported sampler MAX_ANISO_RATIO");
    if (sampler_control & (7u << 12))
        rl_orbis_pm4_fail(p, k, "unsupported sampler DEPTH_COMPARE_FUNC");
    if (sampler_control & (7u << 16))
        rl_orbis_pm4_fail(p, k, "unsupported sampler ANISO_THRESHOLD");
    if (sampler_control & (1u << 19))
        rl_orbis_pm4_fail(p, k, "unsupported sampler MC_COORD_TRUNC");
    if (sampler_control & (1u << 20))
        rl_orbis_pm4_fail(p, k, "unsupported sampler FORCE_DEGAMMA");
    if (sampler_control & (63u << 21))
        rl_orbis_pm4_fail(p, k, "unsupported sampler ANISO_BIAS");
    if (!!(sampler_control & (1u << 27)) == linear)
        rl_orbis_pm4_fail(p, k, "unsupported sampler TRUNC_COORD");
    if (sampler_control & (1u << 28))
        rl_orbis_pm4_fail(p, k, "unsupported sampler DISABLE_CUBE_WRAP");
    if (sampler_control & (3u << 29))
        rl_orbis_pm4_fail(p, k, "unsupported sampler FILTER_MODE");
    if (sampler_control & (1u << 31))
        rl_orbis_pm4_fail(p, k, "unsupported sampler SKIP_DEGAMMA");
    if (t[9] & (15u << 24))
        rl_orbis_pm4_fail(p, k, "unsupported sampler PERF_MIP");
    if (t[9] >> 28)
        rl_orbis_pm4_fail(p, k, "unsupported sampler PERF_Z");
    if (min_lod > max_lod)
        rl_orbis_pm4_fail(p, k, "unsupported sampler LOD MIN_LOD exceeds MAX_LOD");
    if (!aniso && !one_level_linear && !indexed_chain && max_lod > 15 * 256)
        rl_orbis_pm4_fail(p, k, "unsupported sampler LOD MAX_LOD");
    if (!texture->combined && t[9])
        rl_orbis_pm4_fail(p, k, "unsupported sampler LOD for separate sampler");
    if (mip_filter == 3 || (!texture->combined && mip_filter))
        rl_orbis_pm4_fail(p, k, "unsupported sampler MIP_FILTER");
    if (filters & 16383u)
        rl_orbis_pm4_fail(p, k, "unsupported sampler LOD_BIAS");
    if (filters & (63u << 14))
        rl_orbis_pm4_fail(p, k, "unsupported sampler LOD_BIAS_SEC");
    if (!linear && (filters & (3u << 20)))
        rl_orbis_pm4_fail(p, k, "unsupported sampler XY_MAG_FILTER");
    if (!linear && (filters & (3u << 22)))
        rl_orbis_pm4_fail(p, k, "unsupported sampler XY_MIN_FILTER");
    if (!aniso && (filters & (3u << 24)))
        rl_orbis_pm4_fail(p, k, "unsupported sampler Z_FILTER");
    if (filters & (1u << 28))
        rl_orbis_pm4_fail(p, k, "unsupported sampler MIP_POINT_PRECLAMP");
    if (filters & (1u << 29))
        rl_orbis_pm4_fail(p, k, "unsupported sampler ANISO_OVERRIDE");
    if (filters & (1u << 30))
        rl_orbis_pm4_fail(p, k, "unsupported sampler BLEND_ZERO_PRT");
    if (filters & (1u << 31))
        rl_orbis_pm4_fail(p, k, "unsupported sampler WORD2 reserved bits");
    if (t[11] & 4095u)
        rl_orbis_pm4_fail(p, k, "unsupported sampler border control BORDER_COLOR_PTR");
    if (t[11] & 0x3FFFF000u)
        rl_orbis_pm4_fail(p, k, "unsupported sampler border control WORD3 reserved bits");
    if ((t[11] >> 30) && !opaque)
        rl_orbis_pm4_fail(p, k, "unsupported sampler border control BORDER_COLOR_TYPE");
    uint32_t bytes = rl_gfx10_texel_bytes(format);
    if (texture->block_format)
        bytes = format == 169 || format == 170 || format == 175 ? 8 : 16;
    uint32_t align = 256 / bytes;
    uint32_t pitch = !texture->volume && !texture->array && t[4] ? t[4] + 1 : (w + align - 1) & ~(align - 1);
    if (pitch < w || pitch % align)
        rl_orbis_pm4_fail(p, k, "unsupported texture PITCH");
    uint64_t address = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    if (max_mip) {
        if (t[4])
            rl_orbis_pm4_fail(p, k, "unsupported linear texture mip PITCH");
        if (!linear_view && !indexed_chain && ((w & (w - 1)) || (h & (h - 1))))
            rl_orbis_pm4_fail(p, k, "unsupported non-power-of-two texture MAX_MIP");
        if (!((w | h) >> max_mip))
            rl_orbis_pm4_fail(p, k, "unsupported texture MAX_MIP exceeds dimensions");
        if (p->error[0])
            return;
    }
    if (linear_view) {
        linear_mips(p, k, d, texture, address, w, h, level, last, max_mip, bytes);
        if (p->error[0])
            return;
        t[4] = image->width - 1;
        t[34] = (uint32_t)image->address;
        t[35] = (uint32_t)(image->address >> 32);
        return;
    }
    if (max_mip && !mode) {
        for (uint32_t i = max_mip; i > level; i--) {
            uint32_t cols = (w >> i) ? w >> i : 1;
            uint32_t lines = (h >> i) ? h >> i : 1;
            if (texture->block_format) {
                cols = (cols + 3) / 4;
                lines = (lines + 3) / 4;
            }
            address += (uint64_t)((cols + align - 1) & ~(align - 1)) * lines * bytes;
        }
        if (address >= (UINT64_C(1) << 48))
            rl_orbis_pm4_fail(p, k, "unsupported texture mip address overflow");
        w = (w >> level) ? w >> level : 1;
        h = (h >> level) ? h >> level : 1;
        pitch = (w + align - 1) & ~(align - 1);
    }
    uint32_t rows = h, pipe_bank = 0;
    if (small) {
        if (address & 4095)
            rl_orbis_pm4_fail(p, k, "4KB_S texture base alignment");
    } else if (mode) {
        pipe_bank = t[0] & 255;
        if (pipe_bank & ~0xCFu)
            rl_orbis_pm4_fail(p, k, "unsupported texture pipe/bank XOR");
        address &= ~UINT64_C(65535);
        t[0] &= ~255u;
    }
    if (p->error[0])
        return;
    if (mode) {
        if (mip_chain) {
            texture->mip_levels = last - level + 1;
            for (uint32_t i = level + 1; i <= last; i++) {
                uint32_t stride = 0, height = 0, x, y, slot = i - level - 1;
                uint64_t start = address + tiled_level(texture->block_format ? 4 : 1, small ? 4096 : 65536,
                                                       w, h, bytes, i, max_mip, &stride, &height, &x, &y);
                uint64_t size = (uint64_t)stride * bytes * height;
                if (start >= (UINT64_C(1) << 48) || size > (UINT64_C(1) << 48) - start) {
                    rl_orbis_pm4_fail(p, k, "unsupported texture mip address overflow");
                    return;
                }
                rl_orbis_attachment *mip = &texture->extra_mips[slot];
                *mip = (rl_orbis_attachment){ start, w >> i ? w >> i : 1, h >> i ? h >> i : 1,
                                              stride * bytes, bytes, mode, pipe_bank, height };
                texture->extra_x[slot] = (uint8_t)x;
                texture->extra_y[slot] = (uint8_t)y;
                if (!check_texture_overlap(p, k, d, mip))
                    return;
            }
        }
        address += tiled_level(texture->block_format ? 4 : 1, small ? 4096 : 65536, w, h, bytes,
                               level, max_mip, &pitch, &rows, &texture->tail_x, &texture->tail_y);
        w = (w >> level) ? w >> level : 1;
        h = (h >> level) ? h >> level : 1;
        t[3] &= ~(31u << 20);
    } else if (texture->block_format) {
        pitch = ((w + 3) / 4 * bytes + 255) / 256 * (256 / bytes);
        rows = (h + 3) / 4;
    }
    address += (uint64_t)first_layer * pitch * bytes * rows;
    rows *= texture->depth;
    if (max_mip) {
        t[0] = (uint32_t)(address >> 8);
        t[1] = ((w - 1) << 30) | (format << 20) | (uint32_t)(address >> 40);
        t[2] = 0x80000000u | ((h - 1) << 14) | ((w - 1) >> 2);
        t[3] &= ~0xFF000u;
        t[5] &= ~0xF0u;
    }
    if (address >= (UINT64_C(1) << 48) || (uint64_t)pitch * rows * bytes > (UINT64_C(1) << 48) - address)
        rl_orbis_pm4_fail(p, k, "unsupported texture address overflow");
    *image = (rl_orbis_attachment){ address, w, h, pitch * bytes, bytes, mode, pipe_bank, rows };
    if (!check_texture_overlap(p, k, d, image))
        return;
    if (!texture->volume && !texture->array)
        t[4] = w - 1;
    t[34] = (uint32_t)address;
    t[35] = (uint32_t)(address >> 32);
}

static void sampled_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t *t,
                          const rl_orbis_pm4_draw *d, rl_orbis_texture *texture, bool ordered, bool level_zero)
{
    sampled_view(p, k, t, d, texture, ordered, level_zero, false);
}

static bool descriptor_read(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                            uint64_t address, uint32_t bytes, uint32_t *dst)
{
    if (!address || address % 4 || address > (UINT64_C(1) << 48) - bytes)
        return rl_orbis_pm4_fail(p, k, "indirect descriptor address or alignment");
    rl_orbis_attachment span = { .address = address, .pitch = bytes, .storage_rows = 1 };
    for (unsigned i = 0; i < 8; i++)
        if (d->color[i].image.bytes_per_pixel && overlaps(&span, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "indirect descriptor overlaps color");
    if (overlaps_depth(&span, &d->depth))
        return rl_orbis_pm4_fail(p, k, "indirect descriptor overlaps depth");
    return rl_draw_read(p, SH_DESCRIPTOR, address, dst, bytes) || rl_orbis_pm4_fail(p, k, "indirect descriptor unreadable");
}

static bool snapshot_span(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const char *name,
                          uint64_t base, uint32_t offset, uint32_t bytes, uint32_t alignment)
{
    if (!base || base >= (UINT64_C(1) << 48) || offset >= (1u << 20) || (offset & 3) ||
        (base + offset) % alignment || base + offset > (UINT64_C(1) << 48) - bytes)
        return rl_orbis_pm4_fail(p, k, "%s address or alignment", name);
    uint64_t addr = base + offset;
    rl_vm *vm = rl_orbis_vm();
    if (!vm || addr >= vm->size)
        return rl_orbis_pm4_fail(p, k, "%s outside VM", name);
    rl_vm_block b = rl_vm_query(vm, addr);
    if (addr + bytes > b.addr + b.size || !rl_orbis_agc_accessible(addr, bytes, RL_VM_R))
        return rl_orbis_pm4_fail(p, k, "%s requires one readable block", name);
    return true;
}

static bool snapshot_read(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const char *name, uint64_t base, uint32_t offset, uint32_t bytes, uint32_t *dst)
{
    return snapshot_span(p, k, name, base, offset, bytes, bytes) && descriptor_read(p, k, d, base + offset, bytes, dst);
}

static bool constant_read(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const char *name, uint64_t base, uint32_t offset, uint32_t bytes, uint32_t *dst)
{
    if (!snapshot_span(p, k, name, base, offset, bytes, 4))
        return false;
    uint64_t address = base + offset;
    rl_orbis_attachment span = { .address = address, .pitch = bytes, .storage_rows = 1 };
    for (unsigned i = 0; i < 8; i++)
        if (d->color[i].image.bytes_per_pixel && overlaps(&span, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "%s overlaps color", name);
    if (overlaps_depth(&span, &d->depth))
        return rl_orbis_pm4_fail(p, k, "%s overlaps depth", name);
    return rl_draw_read(p, SH_CONSTANT, address, dst, bytes) || rl_orbis_pm4_fail(p, k, "%s unreadable", name);
}

static unsigned indexed_constant_words(const rl_orbis_vertex_tables *table, unsigned slot)
{
    if (table->constant_count == 1)
        return table->indexed_constant_words == 16 ? 16 : 8;
    if (table->constant[slot].kind == 3)
        return 4;
    return (table->indexed_narrow_mask & (1u << slot)) ? 8 : 16;
}

static bool indexed_constants_valid(const rl_orbis_vertex_tables *table)
{
    unsigned count = table->constant_count;
    if (!count || count > 4)
        return false;
    if (count == 1)
        return !table->indexed_constant_dst && !table->indexed_narrow_mask &&
               (!table->indexed_constant_words || table->indexed_constant_words == 8 || table->indexed_constant_words == 16) &&
               table->constant[0].kind == 1 && table->constant[0].root_offset < (1u << 20) &&
               table->constant[0].offset < (1u << 20) && !((table->constant[0].root_offset | table->constant[0].offset) & 3);
    if (table->indexed_constant_words || (table->indexed_narrow_mask >> count))
        return false;
    uint32_t destinations = table->indexed_constant_dst;
    if (destinations && (!table->count || table->count > 4 || (count < 4 && destinations >> (8 * count))))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t root = table->constant[i].root_offset, offset = table->constant[i].offset;
        bool buffer = table->constant[i].kind == 2 && indexed_constant_words(table, i) == 16;
        bool small = table->constant[i].kind == 3 && !(table->indexed_narrow_mask & (1u << i));
        if ((!buffer && !small && table->constant[i].kind != 1) || root >= (1u << 20) ||
            offset >= (1u << 20) || ((root | offset) & 3))
            return false;
        if (!destinations)
            continue;
        unsigned dst = (destinations >> (8 * i)) & 255, words = indexed_constant_words(table, i);
        if ((dst & 3) || dst < 8 + 6 * table->count || dst + words > 104)
            return false;
        for (unsigned j = 0; j < i; ++j) {
            unsigned peer = (destinations >> (8 * j)) & 255;
            if (dst < peer + indexed_constant_words(table, j) && peer < dst + words)
                return false;
        }
    }
    return true;
}

static bool ngg_auto_quad_strip(const rl_orbis_pm4_draw *d);

static bool local_filled_ngg(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d)
{
    return p->profile == &rl_orbis_pm4_gfx10 && (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)) &&
           !d->raster.wireframe && (d->primitive == RL_ORBIS_PRIM_TRIANGLES || ngg_auto_quad_strip(d)) &&
           rl_orbis_local_control("AgcFilledNgg");
}

static bool strip_constants(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                            const rl_orbis_vertex_tables *t)
{
    if (!ngg_auto_quad_strip(d) || !local_filled_ngg(p, d))
        return rl_orbis_pm4_fail(p, k, "NGG strip constants require AgcFilledNgg and filled AUTO quad strip");
    if (t->constant_count != 3 || t->indexed || t->indexed_constant_words || t->indexed_narrow_mask ||
        t->indexed_constant_dst || t->constant_words[3])
        return rl_orbis_pm4_fail(p, k, "NGG strip constant layout");
    unsigned vectors = 0;
    for (unsigned i = 0; i < t->constant_count; ++i) {
        uint32_t kind = t->constant[i].kind, root = t->constant[i].root_offset, offset = t->constant[i].offset;
        if (kind > 3 || t->constant_words[i] != (kind == 3 ? 4u : 16u))
            return rl_orbis_pm4_fail(p, k, "NGG strip constant width");
        if ((!kind && root) || ((root | offset) & 3) || root >= (1u << 20) || offset >= (1u << 20))
            return rl_orbis_pm4_fail(p, k, "NGG strip constant offset");
        vectors += kind == 3;
    }
    return vectors == 1 || rl_orbis_pm4_fail(p, k, "NGG strip constant vector count");
}

static bool loop_work(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                      const rl_orbis_vertex_tables *t, const uint32_t values[64])
{
    if (!t->loop_count && !t->loop_nodes)
        return true;
    if (t->version != 2 || !t->loop_nodes || !t->loop_count || t->loop_count > 8)
        return rl_orbis_pm4_fail(p, k, "NGG loop work metadata");
    if (d->primitive != RL_ORBIS_PRIM_TRIANGLES || d->restart || !d->count || d->count % 3 || !d->instances)
        return rl_orbis_pm4_fail(p, k, "NGG loop work requires complete triangle lists");
    uint64_t nodes = t->loop_nodes;
    for (unsigned i = 0; i < t->loop_count; ++i) {
        uint32_t slot = t->loops[i].slot, start = t->loops[i].start, body = t->loops[i].body_nodes;
        if (slot >= t->constant_count || t->constant[slot].kind != 2)
            return rl_orbis_pm4_fail(p, k, "NGG loop full snapshot slot missing");
        if (!body || body > t->loop_nodes)
            return rl_orbis_pm4_fail(p, k, "NGG loop body metadata");
        uint32_t bound = values[16 * slot];
        uint64_t turns = bound > start ? bound - start : 0;
        if (turns > (UINT64_MAX - nodes) / body)
            return rl_orbis_pm4_fail(p, k, "NGG loop draw work overflow");
        nodes += turns * body;
    }
    uint64_t lanes = ((uint64_t)d->count + d->count / 3) * 64;
    if (lanes > UINT64_MAX / d->instances || nodes > UINT64_MAX / (lanes * d->instances))
        return rl_orbis_pm4_fail(p, k, "NGG loop draw work overflow");
    if (nodes * lanes * d->instances > (UINT64_C(1) << 26))
        return rl_orbis_pm4_fail(p, k, "NGG loop draw work exceeds budget");
    return true;
}

/** @brief Snapshot checked scalar-load inputs before submitting a draw.
 * RDNA 2 ISA section 7.2.1 uses only base, stride and Num_records for S_BUFFER_LOAD;
 * the entire fourth descriptor word is ignored. In word 1, bits 30 and 31 are
 * cache-bank and address swizzle, respectively (table 37); this path rejects both.
 */
bool rl_orbis_draw_constants(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const rl_orbis_vertex_tables *table, const uint32_t user[4], unsigned users,
                             uint32_t values[64])
{
    bool indexed_matrix = table->version == 4;
    bool strip = table->version == 5;
    if (!p->ordered_memory || !p->read || (table->version != 2 && !indexed_matrix && !strip) ||
        !table->constant_count || table->constant_count > 4)
        return rl_orbis_pm4_fail(p, k, "NGG constant metadata or memory order");
    if (!user || users > 32 || users < (indexed_matrix ? 8u : 6u))
        return rl_orbis_pm4_fail(p, k, "NGG constant user count");
    if (strip && !strip_constants(p, k, d, table))
        return false;
    if (indexed_matrix && !indexed_constants_valid(table))
        return rl_orbis_pm4_fail(p, k, "NGG indexed matrix constant metadata");
    for (unsigned i = 0; i < table->constant_count; i++) {
        const unsigned matrix_words = indexed_matrix ? indexed_constant_words(table, i) : 16;
        uint32_t kind = table->constant[i].kind, offset = table->constant[i].offset;
        uint32_t root_offset = table->constant[i].root_offset;
        uint32_t pair = table->constant_pair[i];
        if (pair && (pair != 2 || table->version != 2 || !table->loop_count || kind != 2))
            return rl_orbis_pm4_fail(p, k, "NGG constant user pair");
        if (indexed_matrix)
            pair = 2;
        uint64_t root = (uint64_t)user[pair + 1] << 32 | user[pair];
        uint64_t base = root;
        bool narrow_pointer = kind == 4 && table->version == 2 && table->constant_count == 1 &&
                              !table->indexed && !table->loop_count && !table->loop_nodes &&
                              root_offset < (1u << 20) && offset < (1u << 20) && !((root_offset | offset) & 3);
        unsigned length = strip ? 4 * table->constant_words[i] : narrow_pointer ? 32 : 4 * matrix_words;
        if (kind == 1 || kind == 2 || ((strip || indexed_matrix) && kind == 3) || narrow_pointer) {
            uint32_t words[4];
            const char *name = kind == 2 ? "NGG constant descriptor" : "NGG constant pointer";
            if (!constant_read(p, k, d, name, root, root_offset, kind == 2 ? 16 : 8, words))
                return false;
            if (kind == 2 && (words[1] >> 16 > 1 || (words[0] & 3) || offset > words[2] || words[2] - offset < length))
                return rl_orbis_pm4_fail(p, k, "NGG constant buffer bounds, stride or alignment");
            base = (uint64_t)(kind == 2 ? words[1] & 65535 : words[1]) << 32 | words[0];
        } else if (kind || root_offset) {
            return rl_orbis_pm4_fail(p, k, "NGG constant path metadata");
        }
        const char *name = table->loop_count ? "NGG loop limit" : "NGG constant values";
        if (!constant_read(p, k, d, name, base, offset, length, values + 16 * i))
            return false;
        if (length < 64)
            memset(values + 16 * i + length / 4, 0, 64 - length);
    }
    return loop_work(p, k, d, table, values);
}

static const uint32_t *pixel_source(const uint32_t *user, const uint32_t *flat, const bool *valid,
                                    uint32_t words, uint32_t id, uint32_t count)
{
    if (!id || id > 32 + words || (id <= 32 ? 32 : 32 + words) - id + 1 < count)
        return NULL;
    for (uint32_t i = 0; i < count; i++)
        if (!valid[id - 1 + i])
            return NULL;
    return id <= 32 ? user + (id - 1) : flat + (id - 33);
}

typedef struct pixel_words {
    const uint32_t *user, *flat;
    const bool *valid;
    uint32_t cursor;
} pixel_words;

static bool pixel_word(const void *data, uint32_t id, uint32_t *out)
{
    const pixel_words *w = data;
    const uint32_t *src = pixel_source(w->user, w->flat, w->valid, w->cursor, id, 1);
    if (!src)
        return false;
    *out = *src;
    return true;
}

static bool pixel_value(const rl_orbis_graphics *ps, const uint32_t *user, const uint32_t *flat,
                        const bool *valid, uint32_t cursor, uint32_t id, uint32_t *out)
{
    const pixel_words words = { user, flat, valid, cursor };
    if (id < 0x80000000u)
        return pixel_word(&words, id, out);
    return id != UINT32_MAX && ps->pixel_eval && ps->pixel_eval(id, &words, pixel_word, out);
}

static uint32_t pixel_compare_key(uint32_t bits)
{
    if ((bits & 0x7fffffffu) < 0x00800000u)
        return 0x80000000u;
    return bits >> 31 ? ~bits : bits | 0x80000000u;
}

static bool pixel_guard(const rl_orbis_graphics *ps, const uint32_t *user, const uint32_t *flat, const bool *valid,
                        uint32_t cursor, uint32_t source, uint32_t value, bool *match)
{
    if (source != UINT32_MAX) {
        uint32_t guard;
        if (!pixel_value(ps, user, flat, valid, cursor, source, &guard))
            return false;
        *match = guard == value;
        return true;
    }
    if (!ps->pixel_predicates || value >= ps->pixel_predicate_count || !(ps->requirements & RL_ORBIS_PS_DISCARD) ||
        ps->wave_size != 64 || (ps->rsrc1_mode & 0x8ff000u) != 0xc0000)
        return false;
    const rl_orbis_pixel_predicate *test = &ps->pixel_predicates[value];
    *match = true;
    for (unsigned i = 0; i < 2; ++i) {
        const rl_orbis_pixel_comparison *term = &test->terms[i];
        if (i && !term->op)
            break;
        if (!term->op || term->op > 15)
            return false;
        const uint32_t *a = term->left ? pixel_source(user, flat, valid, cursor, term->left, 1) : &term->left_bits;
        const uint32_t *b = term->right ? pixel_source(user, flat, valid, cursor, term->right, 1) : &term->right_bits;
        if (!a || !b)
            return false;
        uint32_t x = pixel_compare_key(*a), y = pixel_compare_key(*b);
        bool unordered = (*a & 0x7fffffffu) > 0x7f800000u || (*b & 0x7fffffffu) > 0x7f800000u;
        uint32_t relation = unordered ? 8u : x < y ? 1u : x == y ? 2u : 4u;
        *match &= (term->op & relation) != 0;
    }
    return true;
}

static bool pixel_path(const rl_orbis_graphics *ps, const uint32_t *user, const uint32_t *flat, const bool *valid,
                       uint32_t cursor, uint32_t id, bool *active)
{
    if (!id || id > ps->pixel_path_count || !ps->pixel_paths || (ps->requirements & RL_ORBIS_PS_DISCARD))
        return false;
    const rl_orbis_draw_path *path = ps->pixel_paths + (id - 1);
    if (!path->tests || !path->path_count)
        return false;
    *active = true;
    for (unsigned i = 0; i < path->path_count; ++i) {
        const rl_orbis_draw_test *test = path->tests + i;
        bool match;
        if (!test->source || test->source == UINT32_MAX || test->equal > 1 ||
            !pixel_guard(ps, user, flat, valid, cursor, test->source, test->value, &match))
            return false;
        if (match != (test->equal != 0)) {
            *active = false;
            break;
        }
    }
    return true;
}

static bool pixel_loads(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                        const rl_orbis_graphics *ps, const uint32_t *user, uint32_t *flat, bool *valid, uint32_t words)
{
    if (p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory || !p->read || ps->stage != 1 || ps->user_sgprs > 32 ||
        !ps->pixel_load_count || ps->pixel_load_count > words || !ps->pixel_loads)
        return rl_orbis_pm4_fail(p, k, "PS scalar memory order or metadata");
    memset(valid, 0, (32 + words) * sizeof(*valid));
    unsigned reg = 0x2C0C - p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < ps->user_sgprs; i++)
        valid[i] = p->written[RL_PM4_SH][reg + i];
    memset(flat, 0, sizeof(*flat) * words);
    uint32_t cursor = 0;
    for (unsigned i = 0; i < ps->pixel_load_count; i++) {
        const rl_orbis_pixel_load *l = ps->pixel_loads + i;
        if (!l->words || l->words > 16 || (l->words & (l->words - 1)) || l->words > words - cursor ||
            l->shift > 31 || (!l->index && l->shift) || l->equal > 1 || l->inner_equal > 1 ||
            (l->inner_guard && !l->guard))
            return rl_orbis_pm4_fail(p, k, "PS scalar load shape");
        if (l->guard) {
            bool match;
            if (l->guard == UINT32_MAX && !(ps->requirements & RL_ORBIS_PS_DISCARD)) {
                if (!l->equal || l->inner_guard || !pixel_path(ps, user, flat, valid, cursor, l->value, &match))
                    return rl_orbis_pm4_fail(p, k, "PS scalar draw path");
            } else if (!pixel_guard(ps, user, flat, valid, cursor, l->guard, l->value, &match))
                return rl_orbis_pm4_fail(p, k, "PS scalar guard");
            if (match != (l->equal != 0)) {
                cursor += l->words;
                continue;
            }
        }
        if (l->inner_guard) {
            bool match;
            if (!pixel_guard(ps, user, flat, valid, cursor, l->inner_guard, l->inner_value, &match))
                return rl_orbis_pm4_fail(p, k, "PS scalar inner guard");
            if (match != (l->inner_equal != 0)) {
                cursor += l->words;
                continue;
            }
        }
        const uint32_t *root = pixel_source(user, flat, valid, cursor, l->root, l->buffer ? 4 : 2);
        uint32_t index = 0;
        if (!root || (l->index && !pixel_value(ps, user, flat, valid, cursor, l->index, &index)))
            return rl_orbis_pm4_fail(p, k, "PS scalar missing root or index");
        uint64_t offset = l->byte_offset + ((uint64_t)index << l->shift);
        uint32_t bytes = 4 * l->words;
        if (offset >= (1u << 20) || (offset & 3))
            return rl_orbis_pm4_fail(p, k, "PS scalar offset");
        uint64_t base = (uint64_t)(l->buffer ? root[1] & 65535 : root[1]) << 32 | root[0];
        bool structured = l->buffer && (ps->requirements & RL_ORBIS_PS_ARITHMETIC) && ps->ps_input_addr == 0x302 &&
                          ps->color_format == 4 && root[1] >> 16 == 16 && !(root[3] >> 30) &&
                          bytes == 16 && !((base | offset) & 15);
        if (structured && offset + bytes > root[2])
            return rl_orbis_pm4_fail(p, k, "structured scalar read beyond the unscaled record limit");
        if (l->buffer && ((!structured && root[1] >> 16 > 1) || offset + bytes > root[2] || base > (UINT64_C(1) << 48) - root[2]))
            return rl_orbis_pm4_fail(p, k, "PS scalar buffer bounds or stride");
        const char *name = "PS scalar values";
        if (!snapshot_span(p, k, name, base, (uint32_t)offset, bytes, 4))
            return false;
        const rl_orbis_attachment span = { .address = base + offset, .pitch = bytes, .storage_rows = 1 };
        for (unsigned c = 0; c < sizeof d->color / sizeof *d->color; c++) {
            const rl_orbis_color *color = &d->color[c];
            const rl_orbis_attachment dcc = { .address = color->dcc_base, .pitch = color->dcc_bytes, .storage_rows = 1 };
            if (color->image.bytes_per_pixel && overlaps(&span, &color->image))
                return rl_orbis_pm4_fail(p, k, "%s overlaps color", name);
            if (color->dcc_bytes && overlaps(&span, &dcc))
                return rl_orbis_pm4_fail(p, k, "%s overlaps color DCC", name);
        }
        if (overlaps_depth(&span, &d->depth))
            return rl_orbis_pm4_fail(p, k, "%s overlaps depth", name);
        if (!rl_draw_read(p, SH_VERTEX, span.address, flat + cursor, bytes))
            return rl_orbis_pm4_fail(p, k, "%s unreadable", name);
        for (unsigned j = 0; j < l->words; j++)
            valid[32 + cursor + j] = true;
        cursor += l->words;
    }
    return true;
}

bool rl_orbis_pixel_loads(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const rl_orbis_graphics *ps, const uint32_t *user, uint32_t flat[128])
{
    bool valid[32 + SHADOW_WORDS];
    return pixel_loads(p, k, d, ps, user, flat, valid, SHADOW_WORDS);
}

static bool multiplier_snapshot(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                                const rl_orbis_graphics *ps, uint32_t *user)
{
    unsigned lo = ps->multiplier.user_pair;
    unsigned reg = 0x2C0C - p->profile->ranges[RL_PM4_SH].first;
    if (!p->ordered_memory || lo % 2 || lo >= 32 || lo + 1 >= ps->user_sgprs ||
        !p->written[RL_PM4_SH][reg + lo] || !p->written[RL_PM4_SH][reg + lo + 1])
        return rl_orbis_pm4_fail(p, k, "PS multiplier missing ordered user pair");
    uint64_t root = user[lo] | ((uint64_t)user[lo + 1] << 32);
    uint32_t pair[2];
    if (!snapshot_read(p, k, d, "PS multiplier", root, ps->multiplier.pointer_offset, 8, pair))
        return false;
    uint64_t base = pair[0] | ((uint64_t)pair[1] << 32);
    uint64_t first = root + ps->multiplier.pointer_offset, second = base + ps->multiplier.value_offset;
    if (first < second + 16 && second < first + 8)
        return rl_orbis_pm4_fail(p, k, "PS multiplier pointer overlaps values");
    return snapshot_read(p, k, d, "PS multiplier", base, ps->multiplier.value_offset, 16, user);
}

static bool descriptor_offset(const rl_orbis_descriptor_path *path, const uint32_t *user,
                              uint32_t users, uint64_t *offset)
{
    *offset = path->buffer_byte_offset;
    if (!path->offset_kind)
        return !(path->offset_user || path->offset_left || path->offset_right || path->offset_mask);
    if (path->offset_user >= users || path->offset_left >= 32 || path->offset_right >= 32)
        return false;
    uint32_t index = user[path->offset_user];
    if (path->offset_kind == 1 && !path->offset_right)
        index &= path->offset_mask;
    else if (path->offset_kind == 2 && !path->offset_mask)
        index >>= path->offset_right;
    else
        return false;
    if (index > (UINT32_MAX >> path->offset_left))
        return false;
    *offset += index << path->offset_left;
    return *offset % 4 == 0;
}

/** @brief Mesa d31140da ac_descriptors.h:29-38, ac_formats.c:752-767 and
 * radv_meta_clear.c:1420-1495. The most significant component has its own
 * clear bit. For one component the two bits must match. */
static bool dcc_constant(const rl_orbis_color *view, unsigned key, uint8_t *pixel)
{
    unsigned channels = 4, size = 1, one = 255;
    if (view) {
        const rl_orbis_color_info *info = rl_orbis_color_desc(view);
        if (view->format == RL_ORBIS_PACKED) {
            const rl_orbis_packed_color *packed = &rl_orbis_packed_views[view->packed_index];
            if (!packed->main_bits || (!packed->extra_bits && key && key != 0xc0))
                return false;
            uint32_t value = (key & 128 ? packed->main_bits : 0) | (key & 64 ? packed->extra_bits : 0);
            memcpy(pixel, &value, info->bytes);
            return true;
        }
        if (info->export16) {
            channels = info->bytes / 2;
            size = 2;
            one = info->endpoint16;
        } else switch (view->format) {
        case RL_ORBIS_RGBA8: break;
        case RL_ORBIS_R32F: channels = 1; size = 4; one = 0x3f800000; break;
        case RL_ORBIS_RG8: channels = 2; break;
        case RL_ORBIS_RG32F:
        case RL_ORBIS_RA32F: channels = 2; size = 4; one = 0x3f800000; break;
        case RL_ORBIS_RGBA32F: size = 4; one = 0x3f800000; break;
        case RL_ORBIS_RGBA16F: size = 2; one = 0x3c00; break;
        case RL_ORBIS_RGBA16_UNORM:
        case RL_ORBIS_RGBA16_UINT: size = 2; one = 0xffff; break;
        case RL_ORBIS_RGBA16_SNORM:
        case RL_ORBIS_RGBA16_SINT: size = 2; one = 0x7fff; break;
        default: return false;
        }
    }
    if (channels == 1 && key && key != 0xc0)
        return false;
    for (unsigned i = 0; i < channels; i++) {
        uint32_t value = key & (i + 1 == channels ? 64 : 128) ? one : 0;
        memcpy(pixel + i * size, &value, size);
    }
    return true;
}

/** @brief Mesa radv_meta_nir.c stores SINGLE at the block origin. */
static bool resolve_dcc(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_attachment *a,
                        uint64_t address, const rl_orbis_color *view, uint8_t *pixels, draw_job *job)
{
    uint32_t counts[256] = {0};
    uint8_t sampled[4096];
    uint8_t *target = job ? job->dcc : NULL;
    unsigned bytes = a->bytes_per_pixel, height = rl_orbis_gfx10_tile_rows(bytes) * 4;
    unsigned width = 1048576 / height / bytes, bw = width / 64, bh = height / 64;
    unsigned stride = view && view->format == RL_ORBIS_A8 ? 4 : bytes;
    if (job && job->outputs[0].loaded && stride != bytes)
        return rl_orbis_pm4_fail(p, k, "unsupported resident A8 DCC expansion");
    bool unsupported = false;
    for (unsigned top = 0; top < a->height; top += height) {
        for (unsigned left = 0; left < a->width; left += width) {
            uint8_t *keys = target ? target : sampled;
            if (target)
                target += sizeof sampled;
            else if (!rl_draw_read(p, SH_METADATA, address, sampled, sizeof sampled))
                return pixels && rl_orbis_pm4_fail(p, k, "sampled DCC metadata unreadable");
            address += sizeof sampled;
            /** @brief Mesa d31140da gfx10SwizzlePattern.h:5859 aliases (0,0)
             * and (16,16) for 8bpp. Only an entirely expanded page is unambiguous. */
            if (bytes == 1) {
                for (unsigned i = 0; i < sizeof sampled; i++)
                    if (keys[i] != 0xff)
                        return rl_orbis_pm4_fail(p, k, "unsupported 8bpp DCC key=0x%02x", keys[i]);
                continue;
            }
            if (keys[0] == 0xff && !memcmp(keys, keys + 1, sizeof sampled - 1)) {
                unsigned w = a->width - left < width ? a->width - left : width;
                unsigned h = a->height - top < height ? a->height - top : height;
                counts[0xff] += ((w + bw - 1) / bw) * ((h + bh - 1) / bh);
                continue;
            }
            for (unsigned y = top; y < top + height && y < a->height; y += bh) {
                for (unsigned x = left; x < left + width && x < a->width; x += bw) {
                    unsigned offset = rl_orbis_gfx10_color_key(x, y, a->pipe_bank_xor, bytes);
                    unsigned key = keys[offset];
                    if (job && key != 0xff)
                        job->resolved = true;
                    if (target)
                        keys[offset] = 0xff;
                    counts[key]++;
                    if (key == 0xff || (job && job->clear))
                        continue;
                    if (!pixels)
                        return false;
                    if (job && job->outputs[0].loaded) {
                        rl_bulk_copy(pixels, job->outputs[0].before, job->outputs[0].bytes);
                        job->outputs[0].loaded = false;
                    }
                    uint8_t *origin = pixels + (stride - bytes) + stride * ((size_t)y * a->width + x);
                    uint8_t color[16];
                    if (key == 0x10 && (!view || view->format == RL_ORBIS_RGBA8)) {
                        memcpy(color, origin, bytes);
                    } else if (key == 0x10) {
                        return rl_orbis_pm4_fail(p, k, "unsupported target DCC SINGLE key=0x10");
                    } else if (!(key & 63)) {
                        if (!dcc_constant(view, key, color))
                            return rl_orbis_pm4_fail(p, k, "unsupported target DCC constant key=0x%02x", key);
                    } else {
                        unsupported = true;
                        continue;
                    }
                    for (unsigned j = 0; j < bh && y + j < a->height; j++)
                        for (unsigned i = 0; i < bw && x + i < a->width; i++)
                            memcpy(origin + stride * (j * a->width + i), color, bytes);
                }
            }
        }
    }
    if (unsupported) {
        for (unsigned key = 0; key < 256; key++)
            if (counts[key] && key != 0xff && key != 0x10 && (key & 63))
                rl_orbis_pm4_fail(p, k, "unsupported %s DCC %s key=0x%02x blocks=%u",
                                  target ? "target" : "sampled", key == 0x20 ? "register clear" : "compressed", key, counts[key]);
        for (unsigned key = 0; key < 256; key++)
            if (counts[key] && (key == 0xff || key == 0x10 || !(key & 63)))
                rl_orbis_pm4_fail(p, k, "key=0x%02x blocks=%u", key, counts[key]);
    }
    return !unsupported;
}

const char *rl_ps_resolve_dcc(const rl_orbis_attachment *image, uint8_t *pixels, uint8_t *keys)
{
    draw_job *job = calloc(1, sizeof *job);
    rl_orbis_pm4 *p = calloc(1, sizeof *p);
    const char *reason = "PS spans storage";
    if (job && p) {
        job->dcc = keys;
        p->profile = &rl_orbis_pm4_gfx10;
        rl_orbis_color view = { .image = *image, .format = RL_ORBIS_RGBA8 };
        reason = resolve_dcc(p, NULL, image, 0, &view, pixels, job) ? NULL : "PS spans unsupported DCC key";
    }
    free(p);
    free(job);
    return reason;
}

/** @brief Publication leaves the full fenced image in TRANSFER_SRC, including pixels
 * outside the scissor. Verify the same tile reads as a reload, not a packet-based
 * assumption about CPU aliases, DMA, compute writes or intervening remaps. */
static const char *take_sample(draw_job *j, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                               const rl_orbis_texture *t, PFN_vkGetPhysicalDeviceFormatProperties query)
{
    draw_spare *s = p->draw_spare;
    if (!p->published_color || !s || !s->ntargets || !s->targets[0].color.image || s->v != j->v || !p->publish)
        return "producer";
    resident_color *c = &s->targets[0].color;
    const rl_orbis_attachment *a = &t->image;
    if (!same_surface(a, &c->surface))
        return "surface";
    if (!t->combined || t->line || t->array || t->volume || t->first_layer || t->depth != 1 || t->mip_levels > 1 ||
        t->tail_x || t->tail_y || t->depth_compare || t->internal_zero || t->remap || t->block_format)
        return "view";
    VkFormat fmt = (VkFormat)t->sampled_format;
    if (fmt != c->format && !(c->format == VK_FORMAT_R8G8B8A8_UNORM && fmt == VK_FORMAT_R8G8B8A8_SRGB))
        return "format";
    if (!c->sampleable || !c->tiles || (t->dcc_base && !c->info->dcc))
        return "usage";
    rl_orbis_gfx10_layout layout;
    if (!rl_orbis_gfx10_layout_init(&layout, a->mode, c->info->bytes, a->pitch / c->info->bytes, a->pipe_bank_xor))
        return "layout";
    rl_orbis_tile_io io = { .kind = SH_TEXTURE, .read = p->read, .workers = &s->workers, .saved = c->tiles, .reuse = true };
    uint8_t *tile = malloc(65536);
    bool equal = tile && rl_orbis_transfer_tiles(&io, a, &layout, NULL, NULL, tile) && io.reuse;
    free(tile);
    if (!equal)
        return "bytes";
    if (t->dcc_base && !resolve_dcc(p, k, a, t->dcc_base, NULL, NULL, NULL))
        return "dcc";
    VkImageView view = c->view;
    VkDevice device = (VkDevice)(uintptr_t)s->v->device;
    if (fmt != c->format) {
        VkFormatProperties props;
        draw_format(s->v, query, fmt, &props);
        if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
            return "usage";
        VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = c->image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        PFN_vkCreateImageView create = (PFN_vkCreateImageView)DRAW_PROC(s->v, CreateImageView);
        if (!create || rl_vkdev_result(create(device, &info, NULL, &view)))
            return "view";
    }
    j->device = device;
    j->DestroyImageView = c->destroy_view;
    j->view[SAMPLED] = view;
    j->image[SAMPLED] = c->image;
    j->producer = remove_target(s, 0);
    p->published_color = false;
    j->sampled[0].aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    j->sampled[0].layers = j->sampled[0].levels = 1;
    return NULL;
}

static bool validate_sampled_dcc(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                                 const rl_orbis_attachment *image, uint64_t packed)
{
    uint64_t address = packed & ~UINT64_C(4095);
    uint32_t bytes = rl_orbis_gfx10_dcc_bytes(image->width, image->height);
    if (!address || !bytes || (packed & 4095) != ((image->pipe_bank_xor & 15u) << 8))
        return rl_orbis_pm4_fail(p, k, "invalid sampled DCC base or pipe XOR");
    rl_orbis_attachment metadata = { .address = address, .pitch = bytes, .storage_rows = 1 };
    if (overlaps(&metadata, image))
        return rl_orbis_pm4_fail(p, k, "sampled DCC metadata overlaps texture");
    for (unsigned i = 0; i < 8; i++) {
        const rl_orbis_color *c = &d->color[i];
        rl_orbis_attachment target_meta = { .address = c->dcc_base, .pitch = c->dcc_bytes, .storage_rows = 1 };
        if ((c->image.bytes_per_pixel && overlaps(&metadata, &c->image)) ||
            (c->dcc_bytes && (overlaps(&metadata, &target_meta) || overlaps(image, &target_meta))))
            return rl_orbis_pm4_fail(p, k, "sampled DCC metadata or texture overlaps color or color DCC");
    }
    if (overlaps_depth(&metadata, &d->depth))
        return rl_orbis_pm4_fail(p, k, "sampled DCC metadata overlaps depth");
    if (address > (UINT64_C(1) << 48) - bytes || !rl_orbis_agc_accessible(address, bytes, RL_VM_R))
        return rl_orbis_pm4_fail(p, k, "sampled DCC metadata outside readable mapped memory");
    if (!rl_orbis_agc_accessible(image->address, (size_t)image->pitch * image->storage_rows, RL_VM_R))
        return rl_orbis_pm4_fail(p, k, "sampled DCC texture outside readable mapped memory");
    return true;
}

static bool ordered_sampled_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, uint32_t *t,
                                  const rl_orbis_pm4_draw *d, rl_orbis_texture *texture)
{
    const uint32_t rgba8_r_x = (9u << 28) | (RL_ORBIS_64KB_R_X << 20) | 0xFACu;
    uint32_t format = (t[1] >> 20) & 511u;
    bool dcc = texture->combined && !texture->array && !texture->volume && (format == 56 || format == 130) &&
               t[3] == rgba8_r_x && !t[4] && !(t[5] & ~0x700000u) && (t[6] & 0xFFFFFFu) == 0x6B0000u;
    uint64_t keys = 0;
    if (dcc) {
        keys = ((uint64_t)t[7] << 16) | ((t[6] >> 24) << 8);
        t[6] = t[7] = 0;
    }
    sampled_image(p, k, t, d, texture, true, false);
    if (p->error[0] || (dcc && !validate_sampled_dcc(p, k, d, &texture->image, keys)))
        return false;
    texture->dcc_base = keys & ~UINT64_C(4095);
    return true;
}

static inline bool multi_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                               uint32_t *t, rl_orbis_texture *sample)
{
    uint32_t w = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
    uint32_t h = 1 + ((t[2] >> 14) & 16383);
    if ((t[1] & 0x200FFF00u) || (t[2] & 0x70003000u) || t[4] || (t[5] & ~0x700000u) || t[6] || t[7])
        return rl_orbis_pm4_fail(p, k, "unsupported multi-image texture level, pitch, reserved or compression controls");
    const uint32_t format = (t[1] >> 20) & 511u;
    if (sample->volume) {
        if (format != 56 || t[3] != ((10u << 28) | (5u << 20) | 0xFACu) || w != 1 || h != 1)
            return rl_orbis_pm4_fail(p, k, "unsupported multi-image 3D texture; requires one RGBA8 tile-5 texel");
        t[3] &= ~(31u << 20);
    /** @brief Mesa MIT d31140da gfx10addrlib.cpp:5075–5077 aligns
     * LINEAR pitch to 256 / elementBytes; sampled_image uses one byte for R8. */
    } else if (format != 1 || t[3] != ((9u << 28) | 0x204u)) {
        return rl_orbis_pm4_fail(p, k, "unsupported multi-image 2D texture; requires linear R8 and DST_SEL 0x204");
    }
    t[2] |= 1u << 31;
    sampled_image(p, k, t, d, sample, true, false);
    if (p->error[0])
        return false;
    if (sample->volume)
        sample->image.pitch = 4;
    return true;
}

/** @brief Version three keeps loaded words in instruction order. Raw SGPR
 * state is tracked separately for the waited scalar roots and comparisons. */
static bool multi_sample(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                         const rl_orbis_indirect *record, const uint32_t *user, rl_orbis_texture *texture,
                         uint32_t flat[SHADOW_WORDS])
{
    uint32_t raw[SHADOW_WORDS] = { user[0], user[1] };
    bool valid[SHADOW_WORDS] = { true, true }, fetched[SHADOW_WORDS] = { false };
    const uint8_t *written = p->written[RL_PM4_SH] + (0x2C0C - p->profile->ranges[RL_PM4_SH].first);
    if (!written[0] || !written[1] || user[1] > 65535 || !record->load_count || record->load_count > 8 ||
        record->guard || record->guard_value)
        return rl_orbis_pm4_fail(p, k, "unsupported multi-image scalar root or load metadata");
    unsigned cursor = 0;
    for (unsigned i = 0; i < record->load_count; i++) {
        unsigned words = record->loads[i].words, dst = record->loads[i].dst_sgpr;
        unsigned guard = record->loads[i].guard_sgpr_plus1, root = record->loads[i].root_sgpr;
        uint32_t off = record->loads[i].byte_offset;
        if ((words != 2 && words != 8 && words != 16) || dst > SHADOW_WORDS - words || cursor > SHADOW_WORDS - words ||
            root >= SHADOW_WORDS - 1 || root % 2 || guard > SHADOW_WORDS || record->loads[i].guard_when_equal > 1)
            return rl_orbis_pm4_fail(p, k, "unsupported multi-image scalar load shape");
        if (guard && !valid[guard - 1])
            return rl_orbis_pm4_fail(p, k, "multi-image guard lacks a waited value");
        bool take = !guard || ((raw[guard - 1] == record->loads[i].guard_value) == !!record->loads[i].guard_when_equal);
        if (take) {
            if (!valid[root] || !valid[root + 1] || raw[root + 1] > 65535)
                return rl_orbis_pm4_fail(p, k, "multi-image load root lacks a valid pointer");
            uint64_t base = (uint64_t)raw[root + 1] << 32 | raw[root];
            if (!snapshot_span(p, k, "multi-image scalar load", base, off, words * 4, 4) ||
                !descriptor_read(p, k, d, base + off, words * 4, flat + cursor))
                return false;
            memcpy(raw + dst, flat + cursor, words * 4);
            for (unsigned j = 0; j < words; j++)
                valid[dst + j] = fetched[cursor + j] = true;
        }
        cursor += words;
    }
    unsigned volumes = 0;
    for (unsigned i = 0; i < MAX_SAMPLED; i++) {
        unsigned base = record->samples[i].image_sgpr, dim = record->samples[i].dimension;
        if ((dim != 1 && dim != 2) || cursor < 8 || base > cursor - 8 || record->samples[i].allow_skipped > 1)
            return rl_orbis_pm4_fail(p, k, "unsupported multi-image sample descriptor metadata");
        rl_orbis_texture *sample = &texture[i];
        sample->combined = true;
        sample->volume = dim == 2;
        volumes += sample->volume;
        unsigned readable = 0;
        for (unsigned j = 0; j < 8; j++)
            readable += fetched[base + j];
        if (!readable && sample->volume && record->samples[i].allow_skipped) {
            sample->image = (rl_orbis_attachment){ .width = 1, .height = 1, .bytes_per_pixel = 4 };
            sample->depth = 1;
            sample->selectors = 0xFAC;
            sample->sampled_format = VK_FORMAT_R8G8B8A8_UNORM;
            sample->internal_zero = true;
            continue;
        }
        if (readable != 8)
            return rl_orbis_pm4_fail(p, k, "multi-image sample descriptor was not fetched");
        uint32_t t[36] = { 0 };
        memcpy(t, flat + base, 32);
        memcpy(t + 8, record->samples[i].inline_sampler, 16);
        if (!multi_image(p, k, d, t, sample))
            return false;
    }
    return volumes == 1 || rl_orbis_pm4_fail(p, k, "multi-image draw requires three 2D textures and one 3D texture");
}

static void normalize_inline_image(uint32_t *t)
{
    /** @brief AnyPS5 ae8714c0a2f0 GuestTextureResource.cpp:533–540 builds
     * ordered PS5 R_X T# with bit 95 clear. Only normalize that layout. */
    if (((t[1] >> 20) & 511u) == 56 && !(t[1] & 0x200FFF00u) &&
        !(t[2] & 0x70003000u) && t[3] == ((9u << 28) | (RL_ORBIS_64KB_R_X << 20) | 0xFACu) &&
        !t[4] && !(t[5] & ~0x700000u))
        t[2] |= 1u << 31;
}

static bool layered_array(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const uint32_t *t, rl_orbis_texture *texture)
{
    if ((t[1] & ~255u) != ((3u << 30) | (7u << 20)) || t[2] != ((63u << 14) | 15) ||
        t[3] != ((13u << 28) | (RL_ORBIS_4KB_S << 20) | 0x204) || t[4] != 31 ||
        t[5] != 0x700000 || t[6] || t[7])
        return rl_orbis_pm4_fail(p, k, "layered array needs one 64x64x32 4KB_S R16_UNORM level");
    uint64_t address = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    if (!snapshot_span(p, k, "layered array", address, 0, 64 * 64 * 32 * 2, 4096))
        return false;
    texture[0] = (rl_orbis_texture){ .image = { address, 64, 64, 128, 2, RL_ORBIS_4KB_S, 0, 64 * 32 },
        .depth = 32, .array = true, .combined = true, .sampled_format = VK_FORMAT_R16_UNORM,
        .selectors = 0x204, .mip_levels = 1, .anisotropy = 1.0f };
    return check_texture_overlap(p, k, d, &texture[0].image);
}

static bool layered_color(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          uint32_t *resolved, rl_orbis_texture *texture)
{
    if ((resolved[1] & ~255u) != ((3u << 30) | (77u << 20)) || resolved[2] != 63 ||
        resolved[3] != ((9u << 28) | 0xFAC) || (resolved[4] && resolved[4] != 255) ||
        resolved[5] != 0x700000 || resolved[6] || resolved[7])
        return rl_orbis_pm4_fail(p, k, "layered sample needs one linear 256x1 RGBA32_FLOAT level");
    uint64_t address = ((uint64_t)(resolved[1] & 255) << 40) | ((uint64_t)resolved[0] << 8);
    if (!snapshot_span(p, k, "layered sample", address, 0, 256 * 16, 256))
        return false;
    if (resolved[8] != 0x92u || resolved[9] != (4095u << 12) ||
        resolved[10] != ((5u << 20) | (2u << 24) | (2u << 26)) || resolved[11])
        return rl_orbis_pm4_fail(p, k, "layered sampler requires clamp-to-edge, linear filters and full LOD range");
    resolved[2] |= 1u << 31;
    texture[0].combined = true;
    texture[0].sampled_format = VK_FORMAT_R32G32B32A32_SFLOAT;
    return ordered_sampled_image(p, k, resolved, d, &texture[0]);
}

/** @brief Version 5 uses a split array descriptor at +16 and a scalar
 * pointer at +8. The shader masks XY to six bits and layer to five.
 * Mesa gfx10-rsrc.json: formats 7 and 77 are R16_UNORM and RGBA32F.
 * Binding 7 holds only the captured scalar, never its guest pointer. */
static bool layered_images(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                           uint64_t root, uint32_t *resolved, rl_orbis_texture *texture, uint32_t *flat)
{
    uint32_t info[10];
    if (!snapshot_span(p, k, "layered table", root, 8, sizeof info, 4) ||
        !descriptor_read(p, k, d, root + 8, sizeof info, info))
        return false;
    uint64_t ptr = ((uint64_t)info[1] << 32) | info[0];
    if (!snapshot_span(p, k, "layered scalar", ptr, 0, 4, 16) || !descriptor_read(p, k, d, ptr, 4, flat))
        return false;
    uint32_t f = flat[0];
    if (f < 0x3F800000u || f >= 0x4F000000u || ((f >> 23) < 150 && (f & ((1u << (150 - (f >> 23))) - 1))))
        return rl_orbis_pm4_fail(p, k, "layered scalar value requires a positive integral F32 in I32 range");
    return layered_array(p, k, d, info + 2, texture) && layered_color(p, k, d, resolved, texture + 1);
}

static bool indexed_linear_sampler(const uint32_t *t)
{
    return t[8] == 0x92u && t[9] == (4095u << 12) && t[10] == ((5u << 20) | (2u << 24) | (2u << 26)) && !t[11];
}

static bool indexed_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          uint32_t *resolved, rl_orbis_texture *texture)
{
    if ((resolved[3] >> 28) != 9)
        return rl_orbis_pm4_fail(p, k, "indexed sampler requires a 2D texture");
    /** @brief AnyPS5 ae8714c0a2f0 GuestTextureResource.cpp:527–535 packs
     * dimensions without bit 95 for R64KBX too. Infer it per indexed R8 view. */
    bool r8 = (resolved[1] & 0x3FFFFF00u) == (1u << 20) && !(resolved[2] & 0x70003000u) &&
              !resolved[4] && resolved[5] == 0x700000u && !resolved[6] && !resolved[7];
    bool tiled = resolved[3] == ((9u << 28) | (RL_ORBIS_64KB_R_X << 20) | 0x800u) &&
                 !(resolved[0] & 255u) && indexed_linear_sampler(resolved);
    /** @brief Infer bit 95 independently per indexed view. AnyPS5 ae8714c0a2f0
     * GuestTextureResource.cpp:533 packs only dimensions in WORD2. */
    uint32_t format = (resolved[1] >> 20) & 511u;
    bool bc = (format >= 169 && format <= 175) || format == 177 || format == 181 || format == 182;
    if ((bc && level_zero_bc(resolved, format) && (format == 173 || indexed_linear_sampler(resolved))) ||
        (r8 && (resolved[3] == 0x90000800u || tiled)))
        resolved[2] |= 1u << 31;
    uint32_t first = (resolved[3] >> 12) & 15u, last = (resolved[3] >> 16) & 15u;
    if (last > first) {
        sampled_view(p, k, resolved, d, texture, true, false, true);
        if (p->error[0])
            return rl_orbis_pm4_fail(p, k, "indexed sampler unsupported multilevel texture: %u levels", last - first + 1);
        return true;
    }
    normalize_inline_image(resolved);
    return ordered_sampled_image(p, k, resolved, d, texture);
}

static bool indexed_scalar_sampler(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                                   const rl_orbis_indirect *entry, const uint32_t *user, rl_orbis_texture *texture, uint32_t *flat)
{
    const uint8_t *halves = entry->sampler_vsharp.image_halves;
    bool pair = entry->version == 6;
    if (entry->guard || entry->guard_value || entry->load_count || entry->sampler_vsharp.buffer_root_sgpr != 0 ||
        entry->sampler_vsharp.index_sgpr != 4 || entry->sampler_vsharp.image_root_sgpr != 2 ||
        entry->sampler_vsharp.image_byte_offset != (entry->version == 5 ? 48u : 8u) ||
        (pair ? halves[0] > 1 || halves[1] != 1u - halves[0] : halves[0] || halves[1]))
        return rl_orbis_pm4_fail(p, k, "unsupported indexed sampler metadata");
    const uint8_t *written = p->written[RL_PM4_SH] + (0x2C0C - p->profile->ranges[RL_PM4_SH].first);
    for (unsigned i = 0; i < 5; i++)
        if (!written[i])
            return rl_orbis_pm4_fail(p, k, "unwritten indexed sampler user register");
    if (user[1] > 65535 || user[3] > 65535)
        return rl_orbis_pm4_fail(p, k, "indexed sampler user address exceeds 48 bits");
    uint64_t descriptor = (uint64_t)user[1] << 32 | user[0];
    uint64_t image = (uint64_t)user[3] << 32 | user[2];
    uint32_t v[4], resolved[36] = { 0 };
    if (!snapshot_span(p, k, "sampler V#", descriptor, 0, 16, 4) || !descriptor_read(p, k, d, descriptor, 16, v))
        return false;
    /** @brief RDNA 2 ISA section 7.2.1: scalar loads use only base, stride
     * and NUM_RECORDS. Table 33 defines unswizzled NUM_RECORDS in bytes.
     * Refuse the region that only a stride-scaled bound would admit. */
    uint32_t stride = (v[1] >> 16) & 0x3FFFu, swizzle = v[1] >> 30;
    bool structured = stride == 16 && (v[3] >> 30) == 0;
    if (swizzle || (!structured && (stride > 1 || v[3] != 0x31014FACu)))
        return rl_orbis_pm4_fail(p, k, "unsupported sampler V# STRIDE=%u NUM_RECORDS=%u OOB_SELECT=%u SWIZZLE=%u WORD3=%#010x",
                                stride, v[2], (v[3] >> 28) & 3u, swizzle, v[3]);
    uint64_t index = (uint64_t)user[4] * 16;
    if (index + 16 > v[2]) {
        if (structured && index + 16 <= (uint64_t)stride * v[2])
            return rl_orbis_pm4_fail(p, k, "ambiguous STRIDE 16 sampler V# bound NUM_RECORDS=%u index=%u", v[2], user[4]);
        return rl_orbis_pm4_fail(p, k, "sampler V# index outside buffer");
    }
    uint64_t base = (uint64_t)(v[1] & 65535u) << 32 | v[0];
    if (!base || base % (structured ? 16u : 4u) || base > (UINT64_C(1) << 48) - v[2])
        return rl_orbis_pm4_fail(p, k, "sampler V# buffer address or alignment");
    unsigned image_offset = entry->sampler_vsharp.image_byte_offset;
    uint32_t images[16];
    unsigned bytes = pair ? sizeof images : sizeof images / 2;
    if (!snapshot_span(p, k, "indexed sampler", base + index, 0, 16, 4) ||
        !descriptor_read(p, k, d, base + index, 16, resolved + 8) ||
        !snapshot_span(p, k, "indexed sampler image", image, image_offset, bytes, 4) ||
        !descriptor_read(p, k, d, image + image_offset, bytes, images))
        return false;
    memcpy(resolved, images, 32);
    if (entry->version == 5)
        return layered_images(p, k, d, image, resolved, texture, flat);
    if (!pair)
        return indexed_image(p, k, d, resolved, texture);
    for (unsigned slot = 0; slot < 2; slot++) {
        memcpy(resolved, images + 8 * halves[slot], 32);
        texture[slot].combined = true;
        if (!indexed_image(p, k, d, resolved, &texture[slot]))
            return false;
    }
    return true;
}

static const rl_orbis_pixel_load *slot_load(const rl_orbis_graphics *ps, uint32_t start, uint32_t count)
{
    for (unsigned i = 0; i < ps->pixel_load_count; ++i) {
        const rl_orbis_pixel_load *l = ps->pixel_loads + i;
        if (start < l->words)
            return count <= l->words - start && l->guard && (!l->inner_guard || l->inner_guard == UINT32_MAX) ? l : NULL;
        start -= l->words;
    }
    return NULL;
}

static bool slot_guard(const rl_orbis_graphics *ps, const rl_orbis_sample *s, const bool *valid, bool *active)
{
    uint32_t image = s->image_sgpr, sampler = s->inline_sampler[0];
    const rl_orbis_pixel_load *load = slot_load(ps, image, 8);
    if (!load || s->allow_skipped != 1 || s->dimension != 1 || !(ps->requirements & RL_ORBIS_PS_DISCARD))
        return false;
    *active = valid[32 + image];
    for (unsigned j = 1; j < 8; ++j)
        if (valid[32 + image + j] != *active)
            return false;
    if (sampler == UINT32_MAX)
        return true;
    unsigned count = s->literal_word3 ? 3 : 4;
    if (s->literal_word3) {
        if (sampler < 33)
            return false;
        sampler -= 33;
    }
    const rl_orbis_pixel_load *other = slot_load(ps, sampler, count);
    if (!other || load->guard != other->guard || load->value != other->value || load->equal != other->equal ||
        load->inner_guard != other->inner_guard || load->inner_value != other->inner_value || load->inner_equal != other->inner_equal)
        return false;
    for (unsigned j = 0; j < count; ++j)
        if (valid[32 + sampler + j] != *active)
            return false;
    return true;
}

/** @brief RDNA 2 §§8.2.4, 8.2.6–7 and Mesa d31140da radv_image_view.c:
 * GFX10 DEPTH is the last physical layer. Nonseamless sampling of the
 * projected S,T pair needs a 2D array, not another cube projection. */
static bool cube_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                       const uint32_t *t, rl_orbis_texture *texture)
{
    if (t[3] >> 28 != 11)
        return rl_orbis_pm4_fail(p, k, "cube requires TYPE 11");
    uint32_t w = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
    uint32_t h = 1 + ((t[2] >> 14) & 16383);
    uint32_t first = t[4] >> 16, end = (t[4] & 8191) + 1;
    if (w != h || first >= end || first % 6 || end % 6 || (t[4] & 0xe000))
        return rl_orbis_pm4_fail(p, k, "cube requires square complete six-face groups");
    if ((t[1] & 0x3fffff00u) != (56u << 20) || (t[2] & 0xf0003000u) != 0x80000000u ||
        (t[3] & 0x0ff00fffu) != ((RL_ORBIS_4KB_S << 20) | 0xfac) || (t[5] & ~0x7000f0u) || t[6] || t[7] || (t[0] & 15))
        return rl_orbis_pm4_fail(p, k, "cube layout requires aligned uncompressed 4KB_S RGBA8 identity");
    uint32_t last = (t[3] >> 16) & 15;
    if ((t[3] & 0xf000u) || last != ((t[5] >> 4) & 15) || !(w >> last) || (w & (w - 1)))
        return rl_orbis_pm4_fail(p, k, "cube requires power-of-two full view from level zero");
    if ((t[8] & ~(7u << 6)) != ((3u << 27) | 18u) || ((t[8] >> 6) & 7) > 2 || t[11] ||
        (t[9] & 0xff000000u) || (t[9] & 4095) > (t[9] >> 12) || (t[9] >> 12) > 15 * 256 ||
        (t[10] != (1u << 26) && (last || t[10])))
        return rl_orbis_pm4_fail(p, k, "cube requires normalized nonseamless clamp-edge point sampling");
    texture->array = true;
    texture->first_layer = first;
    texture->depth = end - first;
    texture->selectors = 0xfac;
    texture->mip_levels = last + 1;
    texture->sampled_format = VK_FORMAT_R8G8B8A8_UNORM;
    texture->clamp_x = texture->clamp_y = 2;
    texture->min_lod = (t[9] & 4095) / 256.0f;
    texture->max_lod = (t[9] >> 12) / 256.0f;
    texture->anisotropy = 1.0f;
    uint64_t address = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    for (uint32_t i = 0; i <= last; i++) {
        uint32_t pitch = 0, rows = 0, x, y;
        uint64_t offset = tiled_level(1, 4096, w, h, 4, i, last, &pitch, &rows, &x, &y);
        uint64_t size = (uint64_t)pitch * 4 * rows;
        if (!i)
            texture->face_stride = offset + size;
        uint64_t stride = texture->face_stride;
        if (!pitch || !rows || offset + size > stride || address + end * stride > (UINT64_C(1) << 48))
            return rl_orbis_pm4_fail(p, k, "cube face or mip address overflow");
        uint64_t span = (texture->depth - 1) * stride + size;
        uint64_t storage_rows = (span + pitch * 4 - 1) / (pitch * 4);
        if (storage_rows > UINT32_MAX)
            return rl_orbis_pm4_fail(p, k, "cube layer span exceeds storage rows");
        rl_orbis_attachment *mip = i ? &texture->extra_mips[i - 1] : &texture->image;
        *mip = (rl_orbis_attachment){ address + first * stride + offset, w >> i, h >> i, pitch * 4, 4,
                                      RL_ORBIS_4KB_S, 0, (uint32_t)storage_rows };
        if (!check_texture_overlap(p, k, d, mip))
            return false;
        if (i) {
            texture->extra_x[i - 1] = (uint8_t)x;
            texture->extra_y[i - 1] = (uint8_t)y;
        } else {
            texture->tail_x = x;
            texture->tail_y = y;
        }
    }
    return true;
}

static bool read_cube_faces(const rl_orbis_pm4 *p, const rl_orbis_texture *texture, uint32_t level, uint8_t *out)
{
    rl_orbis_attachment face = level ? texture->extra_mips[level - 1] : texture->image;
    uint32_t x = level ? texture->extra_x[level - 1] : texture->tail_x;
    uint32_t y = level ? texture->extra_y[level - 1] : texture->tail_y;
    face.storage_rows = (face.height + 31) & ~31u;
    for (unsigned layer = 0; layer < texture->depth; layer++) {
        if (!read_4kb_s_texture(p, &face, 1, out, x, y))
            return false;
        face.address += texture->face_stride;
        out += (size_t)face.width * face.height * 4;
    }
    return true;
}

static inline bool line_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const uint32_t *t,
                              rl_orbis_texture *texture)
{
    if ((t[1] & 0x3fffff00u) != (56u << 20) || (t[2] & ~4095u) != 0x80000000u ||
        t[3] != 0x80000facu || t[4] || (t[5] & ~0x700000u) || t[6] || t[7])
        return rl_orbis_pm4_fail(p, k, "1D requires linear single-level TYPE 8 RGBA8 identity");
    if (t[8] != ((1u << 27) | 18) || t[9] || t[10] || t[11])
        return rl_orbis_pm4_fail(p, k, "1D requires normalized clamp-edge point sampling");
    texture->line = true;
    return true;
}

static bool descriptor_mimg(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                            rl_ps_desc_op op, uint32_t *t, rl_orbis_texture *texture)
{
    unsigned code = rl_ps_desc_code(op), dim = rl_ps_desc_dim(op);
    if ((t[3] >> 28) != 8 + dim)
        return rl_orbis_pm4_fail(p, k, "PS descriptor view dimension mismatch");
    if (dim == 3)
        return cube_image(p, k, d, t, texture);
    if (code != 96 && ((t[3] & 0xff000u) || (t[5] & 0xf0u)))
        return rl_orbis_pm4_fail(p, k, "PS descriptor single level required");

    texture->array = dim == 5;
    texture->volume = dim == 2;
    texture->depth_compare = code >= 32 && code < 96 && (code & 8u);
    if (rl_ps_desc_load(op)) {
        if (((t[1] >> 20) & 511u) != 56u || (t[3] & 0xfffu) != 0xfacu)
            return rl_orbis_pm4_fail(p, k, "PS descriptor fetch requires identity RGBA8");
        t[8] = (1u << 27) | 18;
    }
    if (dim == 0 && !line_image(p, k, t, texture))
        return false;
    if (code == 96 && ((t[3] & 0xf000u) || ((t[10] >> 26) & 3u) != 2u))
        return rl_orbis_pm4_fail(p, k, "PS descriptor query requires base zero and linear mip filtering");
    unsigned last = (t[3] >> 16) & 15u;
    normalize_inline_image(t);
    if (!ordered_sampled_image(p, k, t, d, texture))
        return false;
    if (texture->anisotropy > 1 || (last && texture->mip_levels != last + 1))
        return rl_orbis_pm4_fail(p, k, "PS descriptor unsupported anisotropy or mip chain");
    unsigned mode = code & 7u;
    bool clamp = code >= 32 && code < 96 && (code >= 64 || mode == 1 || mode == 3 || mode == 6);
    if (clamp && texture->min_linear != texture->mag_linear)
        return rl_orbis_pm4_fail(p, k, "PS descriptor clamp requires equal filters");
    return true;
}

static bool descriptor_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const rl_ps_desc_pin *source, rl_orbis_texture *texture)
{
    uint32_t t[36] = { 0 };
    memcpy(t, source->words, sizeof source->words);
    rl_ps_desc_op op = source->op;
    if (t[8] & (1u << 15))
        return rl_orbis_pm4_fail(p, k, "PS descriptor coordinates require normalized sampling");
    texture->combined = true;
    if (op & RL_PS_MIMG) {
        if (!descriptor_mimg(p, k, d, op, t, texture))
            return false;
        return rl_ps_desc_view_matches(op, texture) || rl_orbis_pm4_fail(p, k, "PS descriptor decoded view mismatch");
    }
    texture->array = op == RL_PS_SAMPLE_ARRAY;
    texture->volume = op == RL_PS_SAMPLE_3D || op == RL_PS_SAMPLE_VOLUME_TEXEL;
    texture->depth_compare = op == RL_PS_COMPARE_2D_LZ;
    if (op == RL_PS_SAMPLE_VOLUME_TEXEL || op == RL_PS_SAMPLE_MULTI_R8)
        return multi_image(p, k, d, t, texture);
    if (op == RL_PS_SAMPLE_CUBE)
        return cube_image(p, k, d, t, texture);
    if (op == RL_PS_SAMPLE_1D && !line_image(p, k, t, texture))
        return false;
    if (op == RL_PS_LOAD_ARRAY)
        return layered_array(p, k, d, t, texture);
    if (op == RL_PS_SAMPLE_LAYERED)
        return layered_color(p, k, d, t, texture);
    if (op == RL_PS_LOAD_2D) {
        if (((t[1] >> 20) & 511u) != 56u || (t[3] & 0xfffffu) != 0xfacu || (t[5] & 0xf0u))
            return rl_orbis_pm4_fail(p, k, "PS descriptor load requires identity single-level RGBA8");
        t[8] = (1u << 27) | 18;
    }
    if (op == RL_PS_QUERY_LOD && ((t[3] & 0xf000u) || ((t[10] >> 26) & 3u) != 2u))
        return rl_orbis_pm4_fail(p, k, "PS descriptor query requires base zero and linear mip filtering");
    unsigned base = (t[3] >> 12) & 15, last = (t[3] >> 16) & 15;
    if (op == RL_PS_SAMPLE_2D_LZ && level_zero_anisotropy(t)) {
        t[2] |= 1u << 31;
        sampled_image(p, k, t, d, texture, true, true);
        return !p->error[0];
    }
    if (op == RL_PS_SAMPLE_2D || op == RL_PS_SAMPLE_2D_LOD || op == RL_PS_SAMPLE_2D_LZ) {
        if (!indexed_image(p, k, d, t, texture))
            return false;
    } else {
        normalize_inline_image(t);
        if (!ordered_sampled_image(p, k, t, d, texture))
            return false;
    }
    if (last > base && texture->mip_levels != last - base + 1)
        return rl_orbis_pm4_fail(p, k, "PS descriptor mip chain");
    if (texture->anisotropy > 1 && op != RL_PS_SAMPLE_2D)
        return rl_orbis_pm4_fail(p, k, "PS descriptor anisotropy requires implicit sampling");
    return true;
}

static bool prepare_descriptor_image(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                                     rl_ps_desc_image image, rl_ps_desc_image *out)
{
    rl_orbis_texture *texture = &image.texture;
    if (!descriptor_image(p, k, d, &image.source, texture) || p->error[0])
        return false;
    for (unsigned level = 0; !level || level < texture->mip_levels; ++level) {
        const rl_orbis_attachment *a = level ? &texture->extra_mips[level - 1] : &texture->image;
        uint64_t size = (uint64_t)a->pitch * a->storage_rows;
        if (!a->address || !size || size > SIZE_MAX || !rl_orbis_agc_accessible(a->address, (size_t)size, RL_VM_R))
            return rl_orbis_pm4_fail(p, k, "PS descriptor backing unreadable at level %u", level);
        for (unsigned i = 0; i < 8; ++i) {
            const rl_orbis_color *c = &d->color[i];
            rl_orbis_attachment meta = { .address = c->dcc_base, .pitch = c->dcc_bytes, .storage_rows = 1 };
            if (c->dcc_bytes && overlaps(a, &meta))
                return rl_orbis_pm4_fail(p, k, "PS descriptor overlaps color metadata");
        }
    }
    *out = image;
    return true;
}

bool rl_fast_image_prepare(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                           const rl_fast_image_site *site, const rl_fast_image_witness *source,
                           uint64_t epoch, uint32_t version, uint64_t exec, rl_ps_desc_image *out)
{
    if (!out)
        return false;
    *out = (rl_ps_desc_image){ 0 };
    if (!p || !k || p->error[0])
        return false;
    if (!exec || !d || !site || !source || p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory)
        return rl_orbis_pm4_fail(p, k, "FAST image requires active ordered GFX10 demand");
    if (!epoch || !version || source->epoch != epoch || source->version != version ||
        source->producer != site->producer || source->node != site->node || source->base != site->base ||
        site->node == site->producer || site->base > 96 || (site->base & 3))
        return rl_orbis_pm4_fail(p, k, "FAST image descriptor witness mismatch");
    rl_ps_desc_op op = site->op;
    unsigned code = rl_ps_desc_code(op), dim = rl_ps_desc_dim(op), mask = op & 15u;
    if ((op & ~0x7fffu) != RL_PS_MIMG || !mask || dim > 1 || (code != 0 && code != 14) ||
        (code == 14 && (dim ? (mask & 4u) != 0 : mask != 1)))
        return rl_orbis_pm4_fail(p, k, "FAST image operation");
    rl_ps_desc_image image = { .source = { .op = op, .epoch = epoch, .version = version } };
    memcpy(image.source.words, source->words, sizeof source->words);
    return prepare_descriptor_image(p, k, d, image, out);
}

bool rl_ps_desc_prepare(const rl_ps_desc_plan *plan, unsigned request, rl_orbis_pm4 *p,
                        const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d, rl_ps_desc_image *out)
{
    if (!out)
        return false;
    *out = (rl_ps_desc_image){ 0 };
    if (!p || !p->profile || p->error[0])
        return false;
    if (!d || p->profile != &rl_orbis_pm4_gfx10 || !p->ordered_memory)
        return rl_orbis_pm4_fail(p, k, "PS descriptor requires ordered GFX10 targets");
    rl_ps_desc_image image = { 0 };
    const char *stop = rl_ps_desc_source(plan, request, &image.source);
    if (stop)
        return rl_orbis_pm4_fail(p, k, "%s", stop);
    return prepare_descriptor_image(p, k, d, image, out);
}

#include "checked_sampler_bind.inc"

bool rl_orbis_pixel_snapshot(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const rl_orbis_graphics_pair *pair, const uint32_t *user, rl_orbis_texture *texture,
                             uint32_t *flat, uint32_t *texture_count)
{
    bool valid[32 + RL_ORBIS_STRUCTURED_WORDS];
    const rl_orbis_indirect *record = pair->pixel_snapshot_images;
    bool extended = record && record->version == 8;
    uint32_t words = extended ? record->shadow_words : SHADOW_WORDS;
    if (!pixel_loads(p, k, d, pair->pixel, user, flat, valid, words))
        return false;
    if (!record)
        return true;
    const rl_orbis_sample *samples = extended ? record->extended_samples : record->samples;
    for (unsigned i = 0; i < record->load_count; i++) {
        bool literal = samples[i].literal_word3;
        bool computed = samples[i].computed_sampler;
        const uint32_t (*ids)[8] = samples[i].image_ids;
        if ((samples[i].image_sgpr == UINT32_MAX) != (ids != NULL) ||
            (ids && (samples[i].allow_skipped || samples[i].constant_sampler || literal)))
            return rl_orbis_pm4_fail(p, k, "PS snapshot computed image metadata");
        uint32_t image = samples[i].image_sgpr, sampler = samples[i].inline_sampler[0];
        bool discard = (pair->pixel->requirements & RL_ORBIS_PS_DISCARD) != 0;
        bool material = rl_orbis_material_view(pair->pixel, &samples[i]);
        bool center = material && (pair->pixel->ps_input_addr == 2 || samples[i].dimension != 1 ||
                       sampler == UINT32_MAX || samples[i].query_lod || samples[i].depth_compare || samples[i].lod_clamp);
        bool array = (center || (discard && sampler != UINT32_MAX)) && samples[i].dimension == 5;
        bool volume = center && samples[i].dimension == 2;
        bool projected = material && (samples[i].dimension == 0 || samples[i].dimension == 3);
        bool cube = projected && samples[i].dimension == 3;
        bool constant = samples[i].constant_sampler;
        bool layered = (pair->pixel->requirements & RL_ORBIS_PS_ARITHMETIC) && pair->pixel->ps_input_addr == 0x302 &&
                       pair->pixel->color_format == 4;
        bool fetch = layered && (pair->pixel->requirements & RL_ORBIS_PS_DECLARED_PARAMS) &&
                     i == 0 && samples[i].dimension == 5 && sampler == UINT32_MAX;
        if ((!array && !fetch && !volume && !projected && samples[i].dimension != 1) || (samples[i].lod_clamp && !center) ||
            (constant && (extended || (pair->pixel->requirements & RL_ORBIS_PS_DISCARD) ||
                          samples[i].query_lod || samples[i].depth_compare)) ||
            (computed && (!pair->pixel->pixel_eval || constant || literal || samples[i].allow_skipped || sampler == UINT32_MAX)) ||
            (!constant && !computed && (samples[i].inline_sampler[1] || samples[i].inline_sampler[2] ||
                           (literal ? !(pair->pixel->requirements & RL_ORBIS_PS_DISCARD) || sampler == UINT32_MAX ||
                                      (samples[i].inline_sampler[3] & 0x3FFFF000u) : samples[i].inline_sampler[3] != 0))))
            return rl_orbis_pm4_fail(p, k, "PS snapshot image slot metadata");
        bool query = samples[i].query_lod;
        bool compare = samples[i].depth_compare;
        if (compare && ((!discard && !center) || query || array || volume || sampler == UINT32_MAX))
            return rl_orbis_pm4_fail(p, k, "PS snapshot IMAGE_SAMPLE_C_LZ metadata");
        texture[i].depth_compare = compare;
        if (query && ((!discard && !center) || array || volume || sampler == UINT32_MAX || samples[i].lod_clamp))
            return rl_orbis_pm4_fail(p, k, "PS snapshot IMAGE_GET_LOD metadata");
        if (samples[i].allow_skipped || samples[i].path_id) {
            bool active;
            if (samples[i].path_id) {
                if (discard || samples[i].allow_skipped || constant || literal || query || compare ||
                    samples[i].dimension != 1 || sampler == UINT32_MAX || samples[i].lod_clamp ||
                    !pixel_path(pair->pixel, user, flat, valid, words, samples[i].path_id, &active))
                    return rl_orbis_pm4_fail(p, k, "PS snapshot image draw path");
            } else if (!slot_guard(pair->pixel, &samples[i], valid, &active))
                return rl_orbis_pm4_fail(p, k, "PS snapshot image and sampler guard mismatch");
            if (!active) {
                texture[i].combined = true;
                texture[i].internal_zero = true;
                texture[i].image = (rl_orbis_attachment){ .width = 1, .height = 1, .bytes_per_pixel = 4 };
                texture[i].depth = 1;
                texture[i].selectors = 0xFAC;
                texture[i].sampled_format = compare ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
                continue;
            }
        }
        uint32_t t[36] = { 0 };
        if (ids) {
            for (unsigned j = 0; j < 8; j++)
                if (!pixel_value(pair->pixel, user, flat, valid, words, (*ids)[j], &t[j]))
                    return rl_orbis_pm4_fail(p, k, "PS snapshot computed image source");
        } else {
            const uint32_t *image_words = image < words ? pixel_source(user, flat, valid, words, 33 + image, 8) : NULL;
            if (!image_words)
                return rl_orbis_pm4_fail(p, k, "PS snapshot image source");
            memcpy(t, image_words, 8 * sizeof(*t));
        }
        if (!query && !cube && ((t[3] & 0xFF000u) || (t[5] & 0xF0u)))
            return rl_orbis_pm4_fail(p, k, "PS snapshot requires a single image level");
        if (fetch) {
            if (!layered_array(p, k, d, t, &texture[i]))
                return false;
            continue;
        }
        if (computed) {
            for (unsigned j = 0; j < 4; j++)
                if (!pixel_value(pair->pixel, user, flat, valid, words, samples[i].inline_sampler[j], &t[8 + j]))
                    return rl_orbis_pm4_fail(p, k, "PS snapshot computed sampler source");
        } else if (constant) {
            memcpy(t + 8, samples[i].inline_sampler, sizeof samples[i].inline_sampler);
        } else if (sampler == UINT32_MAX) {
            if (center && (((t[1] >> 20) & 511u) != 56u || (t[3] & 0x000FFFFFu) != 0xFACu))
                return rl_orbis_pm4_fail(p, k, "PS center IMAGE_LOAD requires identity single-level RGBA8");
            if ((pair->pixel->requirements & RL_ORBIS_PS_DISCARD) &&
                (((t[1] >> 20) & 511u) != 56u || (t[3] & 0x000FFFFFu) != 0xFACu))
                return rl_orbis_pm4_fail(p, k, "pixel discard IMAGE_LOAD requires identity single-level RGBA8");
            t[8] = 18 | (1u << 27);
        } else if (literal) {
            const uint32_t *prefix = pixel_source(user, flat, valid, words, sampler, 3);
            if (!prefix)
                return rl_orbis_pm4_fail(p, k, "PS snapshot sampler prefix");
            memcpy(t + 8, prefix, 3 * sizeof(*t));
            t[11] = samples[i].inline_sampler[3];
        } else {
            const uint32_t *sampler_words = sampler < words ? pixel_source(user, flat, valid, words, 33 + sampler, 4) : NULL;
            if (!sampler_words)
                return rl_orbis_pm4_fail(p, k, "PS snapshot sampler source");
            memcpy(t + 8, sampler_words, 4 * sizeof(*t));
        }
        if (samples[i].lod_clamp && ((t[3] >> 12) & 15u) != ((t[3] >> 16) & 15u))
            return rl_orbis_pm4_fail(p, k, "PS snapshot LOD clamp requires a single view level");
        if ((center || (discard && (pair->pixel->requirements & RL_ORBIS_PS_ARITHMETIC))) && (t[8] & (1u << 15)))
            return rl_orbis_pm4_fail(p, k, "PS center snapshot requires normalized sampler coordinates");
        if (query && ((t[3] & 0xF000u) || (t[8] & (1u << 15)) || ((t[10] >> 26) & 3u) != 2u))
            return rl_orbis_pm4_fail(p, k, "pixel discard IMAGE_GET_LOD requires base-level-zero and linear mip filtering with normalized coordinates");
        texture[i].combined = true;
        if (projected && !cube && !line_image(p, k, t, &texture[i]))
            return false;
        if (cube) {
            if (!cube_image(p, k, d, t, &texture[i]))
                return false;
            continue;
        }
        texture[i].array = array;
        texture[i].volume = volume;
        if (layered && samples[i].dimension == 1 && ((t[1] >> 20) & 511u) == 77) {
            if (!layered_color(p, k, d, t, &texture[i]))
                return false;
            continue;
        }
        /** @brief On RDNA2 the same stretched BC3 lookup at 1x and 4x
         * differed for IMAGE_SAMPLE but not IMAGE_SAMPLE_LZ. Keep both
         * native linear filters and the ratio; require actual LZ operands. */
        if (constant && level_zero_anisotropy(t)) {
            if (!texture_lod_zero(pair->pixel))
                return rl_orbis_pm4_fail(p, k, "PS snapshot anisotropic sampler requires explicit LOD zero");
            t[2] |= 1u << 31;
            sampled_image(p, k, t, d, &texture[i], true, true);
            if (p->error[0])
                return false;
            continue;
        }
        normalize_inline_image(t);
        if (!ordered_sampled_image(p, k, t, d, &texture[i]))
            return false;
        if (texture[i].anisotropy > 1)
            return rl_orbis_pm4_fail(p, k, "PS snapshot anisotropic sampler is unsupported");
        if (samples[i].lod_clamp && texture[i].min_linear != texture[i].mag_linear)
            return rl_orbis_pm4_fail(p, k, "PS snapshot LOD clamp requires equal single-level filters");
    }
    if (pair->pixel->unit_depth_samples) {
        for (unsigned i = 0; i < record->load_count; i++) {
            const rl_orbis_texture *t = &texture[i];
            if (t->block_format || t->anisotropy > 1 || t->depth_compare ||
                (t->sampled_format != VK_FORMAT_R8_UNORM && t->sampled_format != VK_FORMAT_R16_UNORM &&
                 t->sampled_format != VK_FORMAT_R8G8_UNORM && t->sampled_format != VK_FORMAT_R8G8B8A8_UNORM))
                return rl_orbis_pm4_fail(p, k, "MRTZ sample requires nearest or linear UNORM views");
        }
    }
    *texture_count = record->load_count;
    return true;
}

bool rl_orbis_indirect_sample(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                              const rl_orbis_pm4_draw *d, const rl_orbis_graphics *ps, const uint32_t *user,
                              rl_orbis_texture *texture, uint32_t flat[SHADOW_WORDS], uint32_t *texture_count)
{
    if (!p->ordered_memory)
        return rl_orbis_pm4_fail(p, k, "unordered indirect descriptor reads");
    const rl_orbis_indirect *record = NULL;
    if (program->indirect_count && !program->indirect)
        return rl_orbis_pm4_fail(p, k, "missing indirect descriptor table");
    for (size_t i = 0; i < program->indirect_count; i++) {
        const rl_orbis_indirect *entry = &program->indirect[i];
        if (entry->row >= program->graphics_count)
            return rl_orbis_pm4_fail(p, k, "indirect descriptor row outside catalog");
        if (&program->graphics[entry->row] != ps)
            continue;
        if (record)
            return rl_orbis_pm4_fail(p, k, "duplicate indirect descriptor row");
        record = entry;
    }
    if (!record)
        return rl_orbis_pm4_fail(p, k, "missing indirect descriptor metadata");
    if (record->version == 3) {
        if (!(ps->requirements & RL_ORBIS_PS_INLINE_SAMPLER) || ps->user_sgprs != 2)
            return rl_orbis_pm4_fail(p, k, "unsupported multi-image pixel launch");
        if (!multi_sample(p, k, d, record, user, texture, flat))
            return false;
        if (d->primitive == RL_ORBIS_PRIM_RECTANGLES)
            return rl_orbis_pm4_fail(p, k, "multi-image draw lacks a PARAM1 XYZW rectangle module");
        *texture_count = MAX_SAMPLED;
        return true;
    }
    if (record->version == 4 || record->version == 5 || record->version == 6) {
        if (!(ps->requirements & RL_ORBIS_PS_INLINE_SAMPLER) || ps->user_sgprs != 5)
            return rl_orbis_pm4_fail(p, k, "unsupported indexed sampler launch");
        if (record->version == 5) {
            if (ps->ps_input_addr != 0x302 || ps->rsrc1_mode != 0x2C0000)
                return rl_orbis_pm4_fail(p, k, "unsupported layered sample launch");
        }
        if (record->version != 4)
            *texture_count = 2;
        return indexed_scalar_sampler(p, k, d, record, user, texture, flat);
    }
    if (ps->requirements & RL_ORBIS_PS_INLINE_SAMPLER) {
        const rl_orbis_descriptor_path *image = &record->image;
        uint32_t resolved[36] = { 0 };
        const uint8_t *written = p->written[RL_PM4_SH] + (0x2C0C - p->profile->ranges[RL_PM4_SH].first);
        uint32_t pair = image->user_pair;
        bool center = !(ps->requirements & RL_ORBIS_PS_PARAM1);
        if (record->version != 2 || record->guard || record->guard_value ||
            (ps->user_sgprs != 2 && !(center && ps->user_sgprs == 4)) ||
            (pair & 1) || pair > ps->user_sgprs - 2 || image->words != 8 || image->buffer_word || image->buffer_byte_offset ||
            image->offset_kind || image->offset_user || image->offset_mask || image->offset_right || image->offset_left)
            return rl_orbis_pm4_fail(p, k, "unsupported inline sampler image metadata");
        if (!written[pair] || !written[pair + 1] || user[pair + 1] > 65535)
            return rl_orbis_pm4_fail(p, k, "unwritten or invalid inline sampler image address");
        uint64_t root = (uint64_t)user[pair + 1] << 32 | user[pair];
        /** @brief RDNA 2 ISA section 7.2.1: S_LOAD_DWORDX8 reads eight consecutive
         * dwords; the scalar address is dword-aligned, not record-aligned. */
        if (!snapshot_span(p, k, "inline sampler image", root, image->scalar_byte_offset, 32, 4) ||
            !descriptor_read(p, k, d, root + image->scalar_byte_offset, 32, resolved))
            return false;
        memcpy(resolved + 8, record->inline_sampler, sizeof record->inline_sampler);
        normalize_inline_image(resolved);
        if (local_filled_ngg(p, d) && texture->combined && !texture->array && !texture->volume &&
            (resolved[3] >> 28) == 9 && !(resolved[3] & 0xFF000u) && !(resolved[5] & 0xF0u)) {
            resolved[2] |= 1u << 31;
            if (((resolved[10] >> 20) & 15u) == 15u && !resolved[11] &&
                (!sampled_anisotropy(resolved) || !texture_lod_implicit(ps, false))) {
                resolved[8] &= ~(7u << 9);
                resolved[10] = (resolved[10] & ~(63u << 20)) | (5u << 20);
                if (((resolved[9] >> 12) & 4095u) > 3840u)
                    resolved[9] = (resolved[9] & ~(4095u << 12)) | (3840u << 12);
            }
        }
        return ordered_sampled_image(p, k, resolved, d, texture);
    }
    if (record->version != 1 && (record->version < 9 || record->version > 11))
        return rl_orbis_pm4_fail(p, k, "unsupported indirect descriptor version");
    bool joined = (ps->requirements & RL_ORBIS_PS_GUARDED_JOIN) != 0;
    if (joined && !record->guard)
        return rl_orbis_pm4_fail(p, k, "missing perspective guard");
    const uint8_t *written = p->written[RL_PM4_SH] + (0x2C0C - p->profile->ranges[RL_PM4_SH].first);
    bool bypass;
    if (record->version >= 9) {
        if (!joined || !(ps->requirements & RL_ORBIS_PS_QUAD_CONTROL) || !ps->pixel_load_count ||
            (record->guard <= 32 && (record->version >= 10 || record->guard_value <= 32)))
            return rl_orbis_pm4_fail(p, k, "guarded quad snapshot launch");
        bool valid[32 + SHADOW_WORDS];
        if (!pixel_loads(p, k, d, ps, user, flat, valid, SHADOW_WORDS))
            return false;
        const uint32_t *left = pixel_source(user, flat, valid, SHADOW_WORDS, record->guard, 1);
        const uint32_t *right = record->version >= 10 ? &record->guard_value :
            pixel_source(user, flat, valid, SHADOW_WORDS, record->guard_value, 1);
        if (!left || !right)
            return rl_orbis_pm4_fail(p, k, "guarded quad snapshot comparison");
        uint32_t mask = record->version == 11 ? record->guard_mask : UINT32_MAX;
        bypass = ((*left & mask) == *right) == record->snapshot_equal;
    } else {
        if (record->guard > ps->user_sgprs || (!record->guard && record->guard_value))
            return rl_orbis_pm4_fail(p, k, "unsupported indirect guard");
        if (record->guard && !written[record->guard - 1])
            return rl_orbis_pm4_fail(p, k, "unwritten indirect guard");
        if (ps->pixel_load_count && !rl_orbis_pixel_loads(p, k, d, ps, user, flat))
            return false;
        bypass = record->guard && user[record->guard - 1] == record->guard_value;
    }
    if (bypass) {
        if (!joined)
            return rl_orbis_pm4_fail(p, k, "indirect guard bypass needs no-sample variant");
        texture->internal_zero = true;
        texture->image = (rl_orbis_attachment){ .width = 1, .height = 1, .bytes_per_pixel = 4 };
        texture->depth = 1;
        texture->selectors = 0xFAC;
        texture->sampled_format = VK_FORMAT_R8G8B8A8_UNORM;
        return true;
    }
    uint32_t resolved[36] = { 0 }, table[8];
    uint64_t previous = 0;
    for (unsigned i = 0; i < 2; i++) {
        const rl_orbis_descriptor_path *path = i ? &record->sampler : &record->image;
        uint32_t lo = path->user_pair;
        if (lo % 2 || lo >= ps->user_sgprs || lo + 1 >= ps->user_sgprs ||
            (path->buffer_word && path->buffer_word != 4) || path->words != (i ? 4u : 8u))
            return rl_orbis_pm4_fail(p, k, "indirect descriptor source or size");
        uint64_t offset;
        if (path->scalar_byte_offset > 0xFFFFF || path->buffer_byte_offset > 0xFFFFF ||
            (path->scalar_byte_offset | path->buffer_byte_offset) % 4 ||
            !descriptor_offset(path, user, ps->user_sgprs, &offset))
            return rl_orbis_pm4_fail(p, k, "indirect offset unsupported");
        if (!written[lo] || !written[lo + 1] || (path->offset_kind && !written[path->offset_user]))
            return rl_orbis_pm4_fail(p, k, "unwritten indirect descriptor source");
        if (user[lo + 1] > 65535)
            return rl_orbis_pm4_fail(p, k, "indirect descriptor user address");
        uint64_t address = ((uint64_t)user[lo + 1] << 32 | user[lo]) + path->scalar_byte_offset;
        if ((!i || address != previous) && !descriptor_read(p, k, d, address, sizeof table, table))
            return false;
        previous = address;
        const uint32_t *v = table + path->buffer_word;
        /** @brief RDNA 2 ISA section 7.2.1: S_BUFFER_LOAD uses stride only for
         * bounds, not addressing. Unswizzled stride 1 counts single bytes, so
         * NUM_RECORDS is a byte limit just as for raw stride 0 (see smem.rs). */
        if (v[1] >> 16 > 1 || v[3] != 0x31014FAC)
            return rl_orbis_pm4_fail(p, k, "indirect V# control, swizzle or stride");
        uint64_t base = (uint64_t)(v[1] & 65535) << 32 | v[0];
        uint32_t bytes = path->words * 4;
        if (!base || base > (UINT64_C(1) << 48) - v[2] || offset + bytes > v[2])
            return rl_orbis_pm4_fail(p, k, "indirect V# bounds");
        if (!descriptor_read(p, k, d, base + offset, bytes, resolved + i * 8))
            return false;
    }
    if (joined && ((resolved[3] & 0xFF000u) || (resolved[5] & 0xF0u)))
        return rl_orbis_pm4_fail(p, k, "perspective single-level view requires BASE_LEVEL, LAST_LEVEL and MAX_MIP zero");
    return ordered_sampled_image(p, k, resolved, d, texture);
}

/** @brief RDNA 2 ISA guide 70648 specifies RESOURCE_LEVEL=1. For ordered PS5 NGG tables only,
 * accept either value as an inferred compatibility rule: KytyPS5 and AnyPS5 fixtures and one observed
 * PS5 program use a clear bit. This is not a measurement on the console GPU. */
static bool formatted_span(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const uint32_t *v,
                           bool ordered_tables, uint32_t typed_end, uint32_t *bytes)
{
    uint32_t stride = (v[1] >> 16) & 0x3FFF;
    uint32_t format = (v[3] >> 12) & 127;
    uint32_t oob = (v[3] >> 28) & 3;
    uint32_t width;
    switch (format) {
    case 1: case 2: case 5: case 6:
    case 11: case 12: case 14: case 15: case 18: case 19:
    case 20: case 21: case 22: case 27: case 28:
    case 56: case 57: case 60: case 61:
        width = 4;
        break;
    case 62: case 63: case 64: case 69: case 70:
        width = 8;
        break;
    case 72: case 73: case 74:
        width = 12;
        break;
    case 75: case 76: case 77:
        width = 16;
        break;
    default:
        width = 0;
    }
    if (typed_end && !format)
        return rl_orbis_pm4_fail(p, k, "NGG MTBUF unbound descriptor");
    if (typed_end)
        width = typed_end;
    bool valid = width && !(v[1] >> 30) && !(v[3] & 0xEEF80000) &&
                 (ordered_tables || (v[3] & 0x01000000)) &&
                 stride >= width && !((stride | v[0]) & 3) && v[2];
    for (unsigned i = 0; !typed_end && i < 4; i++) {
        unsigned sel = (v[3] >> (3 * i)) & 7;
        valid = valid && sel != 2 && sel != 3;
    }
    uint64_t span = v[2] ? (uint64_t)stride * (v[2] - 1) + width : 0;
    uint64_t base = ((uint64_t)(v[1] & 65535) << 32) | v[0];
    if (!valid || span > UINT32_MAX || span > (UINT64_C(1) << 48) - base)
        return rl_orbis_pm4_fail(p, k, "NGG indexed V# format=%u oob=%u stride=%u dst_sel=0x%x control=0x%x flags=%u",
                                 format, oob, stride, v[3] & 4095, v[3] >> 19, v[1] >> 30);
    *bytes = (uint32_t)span;
    return true;
}

struct raw_span { uint64_t start, end; };

static bool join_raw_spans(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, struct raw_span *spans,
                           unsigned count, uint64_t *base, uint32_t *bytes)
{
    for (unsigned i = 1; i < count; i++) {
        struct raw_span span = spans[i];
        unsigned at = i;
        while (at && spans[at - 1].start > span.start) {
            spans[at] = spans[at - 1];
            at--;
        }
        spans[at] = span;
    }
    uint64_t end = spans[0].end;
    for (unsigned i = 1; i < count; i++) {
        if (spans[i].start > end)
            return rl_orbis_pm4_fail(p, k, "V# gap between raw windows");
        if (spans[i].end > end)
            end = spans[i].end;
    }
    if (end - spans[0].start > UINT32_MAX)
        return rl_orbis_pm4_fail(p, k, "V# union exceeds 32-bit storage range");
    *base = spans[0].start;
    *bytes = (uint32_t)(end - *base);
    return true;
}

static bool raw_union(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_graphics *s,
                      const uint32_t *abi, uint64_t *base, uint32_t *bytes, uint32_t max_vertex)
{
    uint32_t mask = s->raw_quads;
    if ((s->stage != 2 && s->stage != 3) || (mask >> (s->tables ? s->tables->count : s->user_sgprs / 4)) || (s->stage == 3 && !(mask & (mask - 1))))
        return rl_orbis_pm4_fail(p, k, "V# mask requires complete NGG or multiple legacy VS user quads");
    if (s->raw_base_lshift || s->raw_size_rshift || s->raw_size_lshift)
        return rl_orbis_pm4_fail(p, k, "V# shifts unsupported for multiple descriptors");
    struct raw_span spans[8];
    unsigned count = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (!(mask & (1u << i)))
            continue;
        unsigned lo = 4 * i;
        if (s->stage == 2 && !s->formatted_fetch && ((abi[lo + 1] & 0xFFFF0000) || (abi[lo + 3] & 0xFFF80000) != 0x30000000))
            return rl_orbis_pm4_fail(p, k, "NGG raw V# policy, swizzle or stride");
        if (!count && (s->raw_pair != lo + 1 || s->raw_size_word != lo + 3))
            return rl_orbis_pm4_fail(p, k, "V# first quad disagrees with address or size index");
        uint64_t address = ((uint64_t)(abi[lo + 1] & 0xFFFF) << 32) | abi[lo];
        uint32_t n = abi[lo + 2];
        if (s->formatted_fetch && !formatted_span(p, k, &abi[lo], s->tables != NULL, s->typed_end[i], &n))
            return false;
        if (s->tables) {
            unsigned nattrs = s->tables->count;
            uint32_t selector = abi[4 * nattrs + i], offset = abi[5 * nattrs + i];
            if (selector > 1)
                return rl_orbis_pm4_fail(p, k, "NGG table index selector");
            if (abi[lo + 2] <= (selector ? 0u : max_vertex))
                return rl_orbis_pm4_fail(p, k, "NGG table record count");
            if ((offset & 3) || offset > (UINT64_C(1) << 48) - address - n)
                return rl_orbis_pm4_fail(p, k, "NGG table scalar offset");
            address += offset;
        }
        if (!n || ((address | n) & 3) || n > (UINT64_C(1) << 48) - address)
            return rl_orbis_pm4_fail(p, k, "V# span %u empty, unaligned or wraps guest address", i);
        spans[count++] = (struct raw_span){ address, address + n };
    }
    return join_raw_spans(p, k, spans, count, base, bytes);
}

static bool raw_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                       const rl_orbis_graphics *s, uint32_t *abi, uint32_t *bytes, uint32_t max_vertex)
{
    for (unsigned i = 0; i < 8; i++) {
        unsigned end = s->typed_end[i];
        if (end && (s->stage != 2 || s->tables || s->formatted_fetch != 1 || !(s->raw_quads & (1u << i)) ||
                    (end & 3) || end > 4092 + 16))
            return rl_orbis_pm4_fail(p, k, "NGG typed fetch requires a bounded direct V#");
    }
    if (s->raw_extra[0][0] && (s->stage != 2 || !(s->requirements & RL_ORBIS_GS_RAW_BUFFER) ||
                              s->tables || s->formatted_fetch || s->raw_quads))
        return rl_orbis_pm4_fail(p, k, "unexpected constructed V# windows");
    if (!s->tables && s->formatted_fetch && (s->formatted_fetch != 1 || s->stage != 2 || !s->raw_quads))
        return rl_orbis_pm4_fail(p, k, "NGG formatted fetch requires direct V# proof");
    bool image = s->stage == 3 && (s->requirements & RL_ORBIS_VS_IMAGE);
    if (!image && (s->stage == 1 || !(s->requirements & RL_ORBIS_GS_RAW_BUFFER))) {
        if (s->raw_quads || s->raw_pair || s->raw_base_lshift || s->raw_size_word || s->raw_size_rshift || s->raw_size_lshift)
            return rl_orbis_pm4_fail(p, k, "unexpected V# metadata");
        return true;
    }
    uint64_t base;
    uint32_t n;
    if (image) {
        if (s->user_sgprs < 8 || !(s->requirements & RL_ORBIS_VS_PACKED) || (s->requirements & RL_ORBIS_GS_RAW_BUFFER) ||
            s->raw_quads || s->raw_pair || s->raw_size_word || s->raw_base_lshift || s->raw_size_rshift || s->raw_size_lshift)
            return rl_orbis_pm4_fail(p, k, "VS image binding requires a single packed T#");
        if ((abi[1] & 0x3FFFFF00) != (77u << 20) || (abi[2] & 0xF0003000) != 0x80000000 || abi[3] != 0x90000FAC ||
            abi[4] >> 14 || abi[5] || abi[6] || abi[7])
            return rl_orbis_pm4_fail(p, k, "VS image descriptor requires linear RGBA32_FLOAT 2D level zero");
        uint32_t width = ((abi[1] >> 30) | ((abi[2] & 4095) << 2)) + 1;
        uint32_t height = ((abi[2] >> 14) & 16383) + 1;
        uint32_t pitch = abi[4] + 1;
        if (pitch < width || pitch % 16)
            return rl_orbis_pm4_fail(p, k, "VS image pitch or dimensions");
        base = ((uint64_t)(abi[1] & 255) << 40) | ((uint64_t)abi[0] << 8);
        uint64_t span = ((uint64_t)(height - 1) * pitch + width) * 16;
        if (span > UINT32_MAX || base + span > (UINT64_C(1) << 48))
            return rl_orbis_pm4_fail(p, k, "VS image span exceeds 32-bit window or wraps guest address");
        n = (uint32_t)span;
    } else if (s->raw_quads) {
        if (!raw_union(p, k, s, abi, &base, &n, max_vertex))
            return false;
    } else {
        if (!s->raw_pair || !s->raw_size_word)
            return rl_orbis_pm4_fail(p, k, "GS_RAW_BUFFER missing AOT V# address, bounds and control proof");
        const uint32_t first[] = { s->raw_pair, s->raw_base_lshift, s->raw_size_word, s->raw_size_rshift, s->raw_size_lshift };
        struct raw_span spans[8];
        unsigned count = 0;
        for (unsigned i = 0; i < 8; i++) {
            const uint32_t *r = i ? s->raw_extra[i - 1] : first;
            if (!r[0])
                break;
            uint32_t lo = r[0] - 1;
            if ((lo & 1) || r[0] >= s->user_sgprs || !r[2] || r[2] > s->user_sgprs)
                return rl_orbis_pm4_fail(p, k, "V# user indices");
            if (r[1] >= 32 || r[3] >= 32 || r[4] >= 32)
                return rl_orbis_pm4_fail(p, k, "V# shift outside 32 bits");
            uint64_t end = UINT64_C(1) << 48;
            uint64_t pair = ((uint64_t)abi[lo + 1] << 32) | abi[lo];
            uint64_t address = (pair << r[1]) & (end - 1);
            uint32_t size = (abi[r[2] - 1] >> r[3]) << r[4];
            if (!size || ((address | size) & 3) || size > end - address)
                return rl_orbis_pm4_fail(p, k, "V# span empty, unaligned or wraps guest address");
            spans[count++] = (struct raw_span){ address, address + size };
        }
        if (!join_raw_spans(p, k, spans, count, &base, &n))
            return false;
    }
    rl_orbis_attachment window = { .address = base, .pitch = n, .storage_rows = 1 };
    for (unsigned i = 1; i < 8; i++)
        if (d->color[i].image.bytes_per_pixel && overlaps(&window, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "V# overlaps active attachment");
    if (overlaps(&window, &d->color[0].image) || (overlaps_depth(&window, &d->depth)))
        return rl_orbis_pm4_fail(p, k, "V# overlaps active attachment");
    abi[34] = (uint32_t)base;
    abi[35] = (uint32_t)(base >> 32);
    *bytes = n;
    return true;
}

enum { NGG_TABLE_INDEX_LIMIT = 8190 };

typedef struct table_indices {
    uint16_t values[NGG_TABLE_INDEX_LIMIT];
    uint16_t min, max;
} table_indices;

typedef struct table_global {
    uint64_t addr;
    uint32_t bytes;
} table_global;

bool rl_orbis_draw_global_span(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                               const rl_orbis_vertex_tables *t, const uint32_t *packed, const uint32_t *abi,
                               const uint16_t *indices, uint64_t *address, uint32_t *length)
{
    enum { NORMALIZED_ROWS = 4096, AFFINE_ROWS = 1024 };
    if (!p->ordered_memory)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot requires ordered memory");
    if (!t || t->version != 3 || t->indexed != 1)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot requires indexed version 3");
    if (!t->count || t->count > 4)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot table count");
    if (t->global_slot >= t->count)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot slot");
    if (t->global_channel > 3 || (t->global_stride && t->global_channel))
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot channel");
    if (!t->global_rows)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot empty");
    uint32_t limit = t->global_stride ? AFFINE_ROWS : NORMALIZED_ROWS;
    if (t->global_rows > limit)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot rows %u exceed %u", t->global_rows, limit);
    if (t->global_stride > 64)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot stride");
    if (t->global_index && (!t->global_stride || t->global_index > 2 || t->global_slot))
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot index source");
    if (t->global_index && d->instances != 1)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot instance count");
    if (t->global_stride && (!indices || !d->count || d->count > NGG_TABLE_INDEX_LIMIT))
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot index span");
    const uint32_t *descriptor = packed + 4 * t->global_slot;
    unsigned select = (descriptor[3] >> (3 * t->global_channel)) & 7;
    unsigned format = (descriptor[3] >> 12) & 127;
    uint32_t rows = t->global_rows;
    if (t->global_index) {
        unsigned last = 0;
        if (t->global_index == 1) {
            for (unsigned i = 0; i < d->count; i++)
                if (indices[i] > last)
                    last = indices[i];
        }
        rows += last * t->global_stride;
        if (rows > limit)
            return rl_orbis_pm4_fail(p, k, "NGG GLOBAL row outside snapshot");
    } else if (t->global_stride) {
        unsigned channels = format == 5 ? 1 : format == 18 ? 2 : format == 60 ? 4 : 0;
        if (select < 4 || select >= 4 + channels)
            return rl_orbis_pm4_fail(p, k, "NGG GLOBAL index attribute must be unsigned byte");
        uint32_t stride = (descriptor[1] >> 16) & 0x3FFF;
        uint64_t base = descriptor[0] | ((uint64_t)(descriptor[1] & 65535) << 32);
        uint32_t offset = packed[5 * t->count + t->global_slot];
        uint32_t instance = packed[4 * t->count + t->global_slot];
        if (!stride || (stride & 3) || offset > 4095 || instance > 1 || (descriptor[3] >> 28 & 3) == 3)
            return rl_orbis_pm4_fail(p, k, "NGG GLOBAL index layout");
        for (unsigned i = 0; i < (instance ? 1 : d->count); i++) {
            unsigned record = instance ? 0 : indices[i];
            if (record >= descriptor[2])
                return rl_orbis_pm4_fail(p, k, "NGG GLOBAL index record");
            uint32_t word;
            if (!snapshot_read(p, k, d, "NGG GLOBAL index", base + stride * record, offset, 4, &word))
                return false;
            unsigned index = (word >> (8 * (select - 4))) & 255;
            uint32_t needed = t->global_rows + index * t->global_stride;
            if (needed > limit)
                return rl_orbis_pm4_fail(p, k, "NGG GLOBAL row outside snapshot");
            if (needed > rows)
                rows = needed;
        }
    } else if (format != 56 || (select >= 2 && select < 4))
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL index attribute must be RGBA8 UNORM");
    uint64_t root = abi[2] | ((uint64_t)abi[3] << 32);
    uint32_t pointer[2];
    if (!snapshot_read(p, k, d, "NGG GLOBAL pointer", root, t->global_pointer_offset, 8, pointer))
        return false;
    uint64_t addr = pointer[0] | ((uint64_t)pointer[1] << 32);
    uint32_t bytes = rows * 16;
    if (!addr || (addr & 15) || addr > (UINT64_C(1) << 48) - bytes)
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot address or alignment");
    if (!rl_orbis_agc_accessible(addr, bytes, RL_VM_R))
        return rl_orbis_pm4_fail(p, k, "%s", rl_orbis_agc_accessible(addr, 1, RL_VM_R) ?
                                "NGG GLOBAL unreadable snapshot tail" : "NGG GLOBAL unreadable snapshot start");
    rl_orbis_attachment span = { .address = addr, .pitch = bytes, .storage_rows = 1 };
    for (unsigned i = 0; i < 8; i++)
        if (d->color[i].image.bytes_per_pixel && overlaps(&span, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot overlaps color");
    if (overlaps_depth(&span, &d->depth))
        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL snapshot overlaps depth");
    *address = addr;
    *length = bytes;
    return true;
}

static bool table_index_snapshot(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                                 bool indexed_matrix, table_indices *indices)
{
    if ((d->opcode != RL_PM4_DRAW_INDEX_2 && !(indexed_matrix && d->opcode == RL_PM4_DRAW_INDEX_OFFSET_2)) ||
        d->index_stride != 2 || d->instances != 1 ||
        d->primitive != RL_ORBIS_PRIM_TRIANGLES || d->restart || !d->count || d->count % 3 ||
        d->count > NGG_TABLE_INDEX_LIMIT || d->count > d->index_max)
        return rl_orbis_pm4_fail(p, k, "NGG table indexed draw shape");
    size_t n = d->count * sizeof indices->values[0];
    if (!d->index_addr || (d->index_addr & 1) || !rl_orbis_agc_accessible(d->index_addr, n, RL_VM_R) ||
        !rl_draw_read(p, SH_INDEX, d->index_addr, indices->values, n))
        return rl_orbis_pm4_fail(p, k, "NGG table unreadable index span");
    indices->min = indices->max = indices->values[0];
    for (unsigned i = 1; i < d->count; i++) {
        uint16_t value = indices->values[i];
        if (value < indices->min)
            indices->min = value;
        if (value > indices->max)
            indices->max = value;
    }
    return true;
}

/** @brief The X8 supplies two independent V#s. Table 35 index checks agree for
 * OOB_SELECT 0 and 1 when the whole dword fits the stride. Table 37 scalar reads
 * here use a raw byte span and must be wholly in bounds before any data read. */
static bool wide_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                        const rl_orbis_graphics *s, uint32_t *abi, uint32_t *bytes)
{
    const uint32_t *w = s->ngg_wide;
    uint32_t users = s->user_sgprs;
    if (p->error[0])
        return false;
    if (!p->ordered_memory || !p->read || p->profile != &rl_orbis_pm4_gfx10 || s->stage != 2 ||
        d->instances != 1 || !(s->requirements & RL_ORBIS_GS_RAW_BUFFER) || users > 17 || s->tables || s->formatted_fetch ||
        s->raw_pair || s->raw_quads || !w[2] || w[0] >= users || w[2] >= users || !(w[0] & 1) || !(w[2] & 1) ||
        w[6] > 4092 || (w[6] & 3))
        return rl_orbis_pm4_fail(p, k, "NGG X8 requires ordered memory and bounded user pairs");
    unsigned reg = 0x2C8C - p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < users; i++)
        if (!p->written[RL_PM4_SH][reg + i])
            return rl_orbis_pm4_fail(p, k, "NGG X8 missing user word");
    uint64_t root = abi[w[0] - 1] | ((uint64_t)abi[w[0]] << 32);
    uint64_t indirect = abi[w[2] - 1] | ((uint64_t)abi[w[2]] << 32);
    uint32_t data[15];
    if (!constant_read(p, k, d, "NGG X8 descriptors", root, w[1], 32, data))
        return false;
    const uint32_t *hi = data + 4;
    uint64_t high = hi[0] | ((uint64_t)(hi[1] & 65535) << 32);
    uint64_t low = data[0] | ((uint64_t)(data[1] & 65535) << 32);
    uint32_t stride = (data[1] >> 16) & 0x3FFF;
    uint32_t policy = (data[3] >> 28) & 3;
    if ((hi[1] >> 16) || (hi[3] & 0xFEF80000) != 0x30000000 || (high & 3) ||
        (uint64_t)w[4] + 16 > hi[2] || hi[2] > (UINT64_C(1) << 48) - high)
        return rl_orbis_pm4_fail(p, k, "NGG X8 high scalar V# bounds or controls");
    if ((data[1] >> 30) || (data[3] & 0xCEF80000) || !low || (low & 3) || !data[2] ||
        (stride & 3) || policy == 2 || (policy == 3 ? stride != 0 : stride < w[6] + 4))
        return rl_orbis_pm4_fail(p, k, "NGG X8 low indexed V# policy or stride");
    uint64_t n = policy == 3 ? data[2] : (uint64_t)(data[2] - 1) * stride + w[6] + 4;
    if ((n & 3) || n > UINT32_MAX || n > (UINT64_C(1) << 48) - low)
        return rl_orbis_pm4_fail(p, k, "NGG X8 low V# span");
    rl_orbis_attachment span = { .address = low, .pitch = (uint32_t)n, .storage_rows = 1 };
    for (unsigned i = 0; i < 8; i++)
        if (d->color[i].image.bytes_per_pixel && overlaps(&span, &d->color[i].image))
            return rl_orbis_pm4_fail(p, k, "NGG X8 overlaps color");
    if (overlaps_depth(&span, &d->depth))
        return rl_orbis_pm4_fail(p, k, "NGG X8 overlaps depth");
    if (!constant_read(p, k, d, "NGG X8 pointer", indirect, w[3], 8, data + 8) ||
        !constant_read(p, k, d, "NGG X8 scalar", high, w[4], 16, data + 10) ||
        !constant_read(p, k, d, "NGG X8 indirect", data[8] | ((uint64_t)data[9] << 32), w[5], 4, data + 14))
        return false;
    memcpy(abi + users, data, sizeof data);
    abi[34] = (uint32_t)low;
    abi[35] = (uint32_t)(low >> 32);
    *bytes = (uint32_t)n;
    return true;
}

static bool partition_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                             const rl_orbis_graphics *s, uint32_t *abi)
{
    if (p->error[0])
        return false;
    const uint32_t *w = s->ngg_wide;
    uint32_t root = w[1], flags = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0;
    if (!p->ordered_memory || !p->read || p->profile != &rl_orbis_pm4_gfx10 || s->stage != 2 || s->wave_size != 64 ||
        (s->requirements & ~RL_ORBIS_GS_PARAM0_ZW) != flags || s->user_sgprs > 24 || !(root & 1) || root >= s->user_sgprs || w[4] != 3 || w[5] || w[6] ||
        s->tables || s->formatted_fetch || s->raw_pair || s->raw_quads || s->raw_extra[0][0] ||
        d->opcode != RL_PM4_DRAW_INDEX_AUTO || d->index_stride || d->count != 3 || d->instances != 1 || d->restart ||
        d->primitive != RL_ORBIS_PRIM_TRIANGLES || rl_orbis_pm4_reg(p, 0xC24A) ||
        rl_orbis_pm4_reg(p, 0xA102) || rl_orbis_pm4_reg(p, 0xC25A))
        return rl_orbis_pm4_fail(p, k, "NGG partition requires one ordered automatic triangle");
    unsigned reg = 0x2C8C - p->profile->ranges[RL_PM4_SH].first + root - 1;
    if (!p->written[RL_PM4_SH][reg] || !p->written[RL_PM4_SH][reg + 1])
        return rl_orbis_pm4_fail(p, k, "NGG partition missing user pair");
    uint64_t base = abi[root - 1] | ((uint64_t)abi[root] << 32);
    uint32_t pointer[2], values[8];
    if (!constant_read(p, k, d, "NGG partition pointer", base, w[2], sizeof pointer, pointer) ||
        !constant_read(p, k, d, "NGG partition data", pointer[0] | ((uint64_t)pointer[1] << 32), w[3], sizeof values, values))
        return false;
    memcpy(abi + 24, values, sizeof values);
    return true;
}

static bool draw_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                        const rl_orbis_graphics *s, uint32_t *abi, uint32_t *bytes, const table_indices *indices,
                        table_global *global)
{
    const rl_orbis_vertex_tables *t = s->tables;
    if (s->ngg_wide[0] == UINT32_MAX)
        return partition_window(p, k, d, s, abi);
    if (s->ngg_wide[0])
        return wide_window(p, k, d, s, abi, bytes);
    if (s->formatted_fetch != 2) {
        if (t)
            return rl_orbis_pm4_fail(p, k, "NGG table metadata without table fetch");
        return raw_window(p, k, d, s, abi, bytes, 2);
    }
    if (p->error[0])
        return false;
    if (!p->ordered_memory)
        return rl_orbis_pm4_fail(p, k, "NGG table requires ordered memory");
    bool vector_strip = t && t->version == 5;
    if (vector_strip && !strip_constants(p, k, d, t))
        return false;
    if (vector_strip && (s->user_sgprs < 6 || s->user_sgprs > 32))
        return rl_orbis_pm4_fail(p, k, "NGG strip user register range");
    bool strip = vector_strip || (!indices && t && t->version == 2 && t->constant_count == 2 &&
                                  ngg_auto_quad_strip(d) && local_filled_ngg(p, d));
    if (!indices && (d->opcode != RL_PM4_DRAW_INDEX_AUTO || d->index_stride || d->instances != 1 ||
                     (d->count != 3 && !strip) || d->restart))
        return rl_orbis_pm4_fail(p, k, "NGG table draw shape requires three auto vertices and one instance");
    if (!t || t->version < 1 || t->version > 5 || (t->version == 2 && s->user_sgprs < 6))
        return rl_orbis_pm4_fail(p, k, "NGG table version");
    if ((t->loop_count || t->loop_nodes) && t->version != 2)
        return rl_orbis_pm4_fail(p, k, "NGG loop work requires version 2 snapshots");
    bool indexed_matrix = t->version == 4;
    bool constants = t->version == 2 || indexed_matrix || vector_strip, global_table = t->version == 3;
    if (constants ? !t->constant_count || t->constant_count > 4 : t->constant_count != 0)
        return rl_orbis_pm4_fail(p, k, "NGG constant count");
    if (t->indexed > 1 || (indices && !t->indexed))
        return rl_orbis_pm4_fail(p, k, "NGG table indexed metadata");
    unsigned n = t->count;
    if (!n || n > 4)
        return rl_orbis_pm4_fail(p, k, "NGG table metadata requires one to four attributes");
    uint32_t roots = indexed_matrix ? 3 : vector_strip ? 2 : t->version;
    if (indexed_matrix && (!indices || !indexed_constants_valid(t) ||
        (t->constant_count == 1 && !t->indexed_constant_words && n != 3) || t->global_slot || t->global_channel))
        return rl_orbis_pm4_fail(p, k, "NGG indexed matrix table metadata");
    if (s->user_sgprs < 2 * roots + 2 || s->user_sgprs > 32 ||
        ((t->attr_pair | t->desc_pair) & 1) || t->attr_pair == t->desc_pair ||
        t->attr_pair > s->user_sgprs - 2 || t->desc_pair > s->user_sgprs - 2 ||
        (t->version != 1 && (t->attr_pair != 2 * roots || t->desc_pair != 2 * roots - 2)) ||
        (global_table ? !indices || !global : t->global_rows != 0) || s->stage != 2 ||
        s->raw_quads != (1u << n) - 1 || s->raw_pair != 1 || s->raw_size_word != 3 ||
        !(s->requirements & RL_ORBIS_GS_RAW_BUFFER) || s->raw_base_lshift || s->raw_size_lshift || s->raw_size_rshift)
        return rl_orbis_pm4_fail(p, k, "NGG table metadata");
    unsigned seen = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned word = t->attr_word[i];
        if (word >= n || (seen & (1u << word)))
            return rl_orbis_pm4_fail(p, k, "NGG table metadata has an out-of-range or repeated attribute word");
        seen |= 1u << word;
    }
    unsigned reg = 0x2C8C - p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < 4; i++) {
        if (t->dst_sel[i] > 4095)
            return rl_orbis_pm4_fail(p, k, "NGG table literal");
    }
    for (unsigned i = 0; i < s->user_sgprs; i++) {
        unsigned pair = i & ~1u;
        if ((pair == t->attr_pair || pair == t->desc_pair || pair < 2 * roots - 2) &&
            !p->written[RL_PM4_SH][reg + i])
            return rl_orbis_pm4_fail(p, k, "NGG table missing user pair");
    }
    uint64_t attr = abi[t->attr_pair] | ((uint64_t)abi[t->attr_pair + 1] << 32);
    uint64_t desc = abi[t->desc_pair] | ((uint64_t)abi[t->desc_pair + 1] << 32);
    unsigned attr_bytes = 4 * n;
    if (attr > (UINT64_C(1) << 48) - attr_bytes || desc >= (UINT64_C(1) << 48))
        return rl_orbis_pm4_fail(p, k, "NGG table address");
    uint32_t words[4], quads[4][4], slot[4], packed[36];
    if (!snapshot_read(p, k, d, "NGG table", attr, 0, n == 3 ? 8 : attr_bytes, words) ||
        (n == 3 && !snapshot_read(p, k, d, "NGG table", attr, 8, 4, words + 2)))
        return false;
    memcpy(packed, abi, sizeof packed);
    for (unsigned i = 0; i < n; i++) {
        uint32_t a = words[t->attr_word[i]];
        slot[i] = a & 31;
        uint64_t address = desc + 16 * slot[i];
        if (address < attr + attr_bytes && attr < address + 16)
            return rl_orbis_pm4_fail(p, k, "NGG table descriptor overlaps attributes");
        unsigned j = 0;
        while (j < i && slot[j] != slot[i])
            j++;
        if (i == j && !snapshot_read(p, k, d, "NGG table", desc, 16 * slot[i], 16, quads[i]))
            return false;
        uint32_t *v = packed + 4 * i;
        memcpy(v, quads[j], sizeof quads[j]);
        uint32_t format = (a >> 7) & 127;
        if (format)
            v[3] = (v[3] & 0xFFF80000) | (format << 12) | t->dst_sel[(a >> 5) & 3];
        packed[4 * n + i] = (a >> 26) & 1;
        packed[5 * n + i] = (a >> 14) & 4095;
    }
    if (!raw_window(p, k, d, s, packed, bytes, indices ? indices->max : strip ? 3 : 2))
        return false;
    uint64_t base = packed[34] | ((uint64_t)packed[35] << 32);
    if (indices && !rl_orbis_agc_accessible(base, *bytes, RL_VM_R)) {
        *bytes = 0;
        return rl_orbis_pm4_fail(p, k, "NGG table unreadable vertex span for indices %u..%u", (unsigned)indices->min,
                                 (unsigned)indices->max);
    }
    if (global_table) {
        if (!rl_orbis_draw_global_span(p, k, d, t, packed, abi, indices->values, &global->addr, &global->bytes)) {
            *bytes = 0;
            return false;
        }
        packed[24] = *bytes;
        packed[25] = global->bytes;
    }
    memcpy(abi, packed, sizeof packed);
    return true;
}

bool rl_orbis_draw_window(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          const rl_orbis_graphics *s, uint32_t *abi, uint32_t *bytes)
{
    return draw_window(p, k, d, s, abi, bytes, NULL, NULL);
}

/** @brief Vulkan Drawing Commands, Triangle Strips: four vertices assemble (0,1,2)
 * and (1,3,2), provoking 0 and 1 in first-vertex mode. Forward the original stream. */
static bool ngg_auto_quad_strip(const rl_orbis_pm4_draw *d)
{
    return d->primitive == RL_ORBIS_PRIM_TRIANGLE_STRIP && d->opcode == RL_PM4_DRAW_INDEX_AUTO &&
           d->count == 4 && d->instances == 1 && !d->index_stride && !d->restart && !d->raster.provoking_last;
}

static bool fragment_store_features(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (!(draw_features & RL_DRAW_FRAGMENT_STORES))
        return rl_orbis_pm4_fail(p, k, "storage draw requires fragmentStoresAndAtomics");
    if (!writable_stages)
        return rl_orbis_pm4_fail(p, k, "storage draw requires vertexPipelineStoresAndAtomics");
    if (!shader_int64 || !(draw_features & RL_DRAW_VK12))
        return rl_orbis_pm4_fail(p, k, "storage draw requires shaderInt64 and Vulkan 1.2");
    return true;
}

static void check_targets(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d, unsigned colors)
{
    const rl_orbis_raster *r = &d->raster;
    const rl_orbis_attachment *a = colors ? &d->color[0].image : &d->depth.image;
    bool strip = d->primitive == RL_ORBIS_PRIM_TRIANGLE_STRIP;
    if (d->primitive != RL_ORBIS_PRIM_TRIANGLES && !strip && d->primitive != RL_ORBIS_PRIM_RECTANGLES)
        rl_orbis_pm4_fail(p, k, "unsupported primitive");
    if (strip && (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)) && !ngg_auto_quad_strip(d))
        rl_orbis_pm4_fail(p, k, "unsupported NGG triangle strip: requires four AUTO vertices, one instance, first provoking and no restart");
    if (colors == 1 && !d->color[0].write_mask)
        rl_orbis_pm4_fail(p, k, "missing color target 0");
    const rl_orbis_attachment *z = &d->depth.image;
    if (d->depth.test) {
        if (z->width != a->width || z->height != a->height)
            rl_orbis_pm4_fail(p, k, "unsupported depth target size mismatch");
        if (d->depth.stencil_test && overlaps(z, &d->depth.stencil))
            rl_orbis_pm4_fail(p, k, "overlapping depth and stencil targets");
        if (colors && overlaps(a, z))
            rl_orbis_pm4_fail(p, k, "unsupported overlapping color and depth targets");
    }
    if (!r->viewport_enabled || !r->dx_clip || !r->w0_format || r->width <= 0 || r->height == 0 ||
        r->min_depth < 0 || r->max_depth < 0 || r->min_depth > 1 || r->max_depth > 1)
        rl_orbis_pm4_fail(p, k, "unsupported viewport or clip transform");
    for (unsigned i = 0; i < colors; i++) {
        const rl_orbis_attachment *b = &d->color[i].image;
        if (!b->bytes_per_pixel)
            rl_orbis_pm4_fail(p, k, "export without CB_COLOR%u target", i);
        if (b->width != a->width || b->height != a->height)
            rl_orbis_pm4_fail(p, k, "CB_COLOR%u size mismatch", i);
        if (d->depth.stencil_test && overlaps(b, &d->depth.stencil))
            rl_orbis_pm4_fail(p, k, "overlapping color and stencil targets");
        if (i && d->depth.test && overlaps(b, z))
            rl_orbis_pm4_fail(p, k, "unsupported overlapping color and depth targets");
        for (unsigned other = 0; other < i; other++)
            if (overlaps(b, &d->color[other].image))
                rl_orbis_pm4_fail(p, k, "overlapping color targets %u and %u", other, i);
    }
    for (unsigned i = colors; i < 8; i++)
        if (d->color[i].write_mask)
            rl_orbis_pm4_fail(p, k, "unsupported extra color target %u", i);
}

static void shader_identity(rl_orbis_pm4 *p, const char *name, uint32_t reg,
                            const rl_orbis_graphics *stage)
{
    uint64_t hi = rl_orbis_pm4_reg(p, reg + 1);
    uint64_t pc = (hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, reg) << 8);
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t n = 0;
    if (stage) {
        const uint8_t *code = (const uint8_t *)stage->code;
        while (n < stage->code_bytes)
            hash = (hash ^ code[n++]) * UINT64_C(1099511628211);
    } else if (hi <= 255 && pc) {
        uint8_t word[4];
        while (n < 256 && rl_shadow_read(p, SH_SHADER, pc + n, word, sizeof word)) {
            for (unsigned i = 0; i < sizeof word; i++)
                hash = (hash ^ word[i]) * UINT64_C(1099511628211);
            n += sizeof word;
        }
    }
    if (n)
        rl_orbis_pm4_detail(p, "%s.fnv1a64=%016" PRIx64 " %s=%zu", name, hash, stage ? "bytes" : "prefix_bytes", n);
    else
        rl_orbis_pm4_detail(p, "%s.hash=unavailable", name);
}

static void resources(rl_orbis_pm4 *p, const rl_orbis_graphics_pair *pair)
{
    bool ngg = (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)) != 0;
    shader_identity(p, ngg ? "ngg" : "vertex", ngg ? 0x2CC8 : 0x2C48, pair->diagnostic_vertex);
    const rl_orbis_graphics *ps = pair->diagnostic_pixel;
    shader_identity(p, "pixel", 0x2C08, ps);
    if (ps && (ps->requirements & RL_ORBIS_PS_INDIRECT)) {
        rl_orbis_pm4_detail(p, "texture=indirect sampler=indirect");
        return;
    }
    if (!ps || !(ps->requirements & RL_ORBIS_PS_TEXTURE) || ps->user_sgprs < 12) {
        const char *state = ps && !(ps->requirements & RL_ORBIS_PS_TEXTURE) ? "none" : "unresolved";
        rl_orbis_pm4_detail(p, "texture=%s sampler=%s", state, state);
        return;
    }
    uint32_t t = rl_orbis_pm4_reg(p, 0x2C0F), type = t >> 28, base = (t >> 12) & 15, last = (t >> 16) & 15;
    uint32_t s = rl_orbis_pm4_reg(p, 0x2C14), filter = rl_orbis_pm4_reg(p, 0x2C16);
    rl_orbis_pm4_detail(p, "texture.type=%u format=%u tiling=%u mip_count=%u base=%u last=%u",
                      type, (rl_orbis_pm4_reg(p, 0x2C0D) >> 20) & 511, (t >> 20) & 31,
                      type >= 14 ? 1 : last < base ? 0 : last - base + 1, base, last);
    rl_orbis_pm4_detail(p, "sampler.clamp=%u,%u,%u mag=%u min=%u z=%u mip=%u",
                      s & 7, (s >> 3) & 7, (s >> 6) & 7, (filter >> 20) & 3, (filter >> 22) & 3,
                      (filter >> 24) & 3, (filter >> 26) & 3);
}

static bool pixel_store_target(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                               const rl_orbis_graphics *ps, const uint32_t *user, rl_orbis_attachment *image)
{
    unsigned lo = ps->store_pair, reg = 0x2C0C - p->profile->ranges[RL_PM4_SH].first;
    if (!p->ordered_memory || !p->read || lo >= 32 || lo % 2 || lo + 1 >= ps->user_sgprs ||
        !p->written[RL_PM4_SH][reg + lo] || !p->written[RL_PM4_SH][reg + lo + 1])
        return rl_orbis_pm4_fail(p, k, "pixel store descriptor requires ordered user pair");
    uint64_t root = user[lo] | ((uint64_t)user[lo + 1] << 32);
    uint32_t t[8];
    if (!snapshot_read(p, k, d, "pixel store descriptor", root, ps->store_offset, sizeof t, t))
        return false;
    if ((t[1] & 0x3FFFFF00u) != (56u << 20) || (t[2] & 0xF0003000u) != 0x80000000u ||
        t[3] != 0x90000FACu || t[4] > 16383 || t[5] || t[6] || t[7])
        return rl_orbis_pm4_fail(p, k, "pixel store descriptor requires linear identity single-level RGBA8");
    uint32_t width = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
    uint32_t height = 1 + ((t[2] >> 14) & 16383);
    uint32_t pitch = t[4] ? t[4] + 1 : (width + 63) & ~63u;
    uint64_t addr = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
    uint64_t size = (uint64_t)pitch * height * 4;
    rl_vm *vm = rl_orbis_vm();
    if (!addr || !vm || addr >= vm->size || pitch < width || pitch % 64 || addr > (UINT64_C(1) << 48) - size)
        return rl_orbis_pm4_fail(p, k, "pixel store descriptor address or pitch");
    rl_vm_block block = rl_vm_query(vm, addr);
    if ((block.perm & (RL_VM_R | RL_VM_W)) != (RL_VM_R | RL_VM_W) || addr + size > block.addr + block.size ||
        (root + ps->store_offset < addr + size && addr < root + ps->store_offset + sizeof t))
        return rl_orbis_pm4_fail(p, k, "pixel store requires independent readable writable image");
    *image = (rl_orbis_attachment){ addr, width, height, pitch * 4, 4, 0, 0, height };
    return true;
}

static bool atomic_targets(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                           const rl_orbis_graphics_pair *pair, const uint32_t *user, pixel_targets *out)
{
    const rl_orbis_graphics *ps = pair->pixel;
    const rl_orbis_raster *r = &d->raster;
    if (!p->ordered_memory || p->acb || p->mec_end || p->read != rl_orbis_agc_read ||
        p->write != rl_orbis_agc_write || p->publish != rl_orbis_compute_publish)
        return rl_orbis_pm4_fail(p, k, "pixel atomic requires ordered AGC memory");
    if (active_commands.owner != p || p->depth || p->hops || !k || k->addr < active_commands.begin ||
        k->addr >= active_commands.end || (uint64_t)k->count + 1 > (active_commands.end - k->addr) / 4)
        return rl_orbis_pm4_fail(p, k, "pixel atomic requires top-level command span");
    if (k->opcode != RL_PM4_DRAW_INDEX_AUTO || d->opcode != RL_PM4_DRAW_INDEX_AUTO || d->index_stride ||
        d->restart || !d->count || d->count % 3 || !d->instances || d->primitive != RL_ORBIS_PRIM_TRIANGLES ||
        r->wireframe || pair->vrs_start)
        return rl_orbis_pm4_fail(p, k, "pixel atomic requires unindexed single-rate triangles");
    unsigned context = p->profile->ranges[RL_PM4_CONTEXT].first;
    if (!p->written[RL_PM4_CONTEXT][0xA2F9 - context] || rl_orbis_pm4_reg(p, 0xA2F9) != 0x2D ||
        !p->written[RL_PM4_CONTEXT][0xA313 - context] || rl_orbis_pm4_reg(p, 0xA313))
        return rl_orbis_pm4_fail(p, k, "pixel atomic requires center-sampled nonconservative rasterization");
    if (ps->write_count > MAX_STORES || ps->pixel_store || ps->requirements != RL_ORBIS_PS_POSITION_XY ||
        ps->depth_format || ps->pixel_load_count || pair->pixel_snapshot_images || !pair->vertex ||
        pair->vertex->requirements || pair->vertex->tables || pair->vertex->ngg_wide[0] || pair->vertex->raw_pair)
        return rl_orbis_pm4_fail(p, k, "pixel atomic requires independent position-only stages");
    for (unsigned i = 0; i < MAX_COLORS; i++)
        if (d->color[i].dcc_bytes || d->color[i].write_mask)
            return rl_orbis_pm4_fail(p, k, "pixel atomic requires no color attachments");
    unsigned reg = 0x2C0C - p->profile->ranges[RL_PM4_SH].first;
    out->count = ps->write_count;
    out->format = VK_FORMAT_R32_UINT;
    for (unsigned i = 0; i < out->count; i++) {
        const rl_orbis_pixel_write *w = &ps->writes[i];
        if (w->sgpr > 24 || w->sgpr % 4 || w->sgpr + 8 > ps->user_sgprs || !w->op || w->op > 4 ||
            w->binding != image_binding(RL_ORBIS_SNAPSHOT_IMAGES + i) || w->width != 32 || w->dim != 1)
            return rl_orbis_pm4_fail(p, k, "pixel atomic unsupported write metadata");
        for (unsigned n = 0; n < 8; n++)
            if (!p->written[RL_PM4_SH][reg + w->sgpr + n])
                return rl_orbis_pm4_fail(p, k, "pixel atomic descriptor requires eight written user SGPRs");
        const uint32_t *t = user + w->sgpr;
        if ((t[1] & 0x3FFFFF00u) != (20u << 20) || (t[2] & 0xF0003000u) != 0x80000000u ||
            t[3] != 0x90000204u || t[4] > 16383 || t[5] || t[6] || t[7])
            return rl_orbis_pm4_fail(p, k, "pixel atomic descriptor requires linear single-level R32_UINT");
        uint32_t width = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2));
        uint32_t height = 1 + ((t[2] >> 14) & 16383);
        uint32_t pitch = t[4] ? t[4] + 1 : (width + 63) & ~63u;
        uint64_t addr = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8);
        uint64_t bytes = (uint64_t)pitch * height * 4;
        if (!addr || pitch < width || pitch % 64 || addr > (UINT64_C(1) << 48) - bytes)
            return rl_orbis_pm4_fail(p, k, "pixel atomic descriptor address or pitch");
        if (r->left > r->right || r->top > r->bottom || r->right > width || r->bottom > height)
            return rl_orbis_pm4_fail(p, k, "pixel atomic scissor exceeds output");
        out->binding[i] = w->binding;
        out->image[i] = (rl_orbis_attachment){ addr, width, height, pitch * 4, 4, 0, 0, height };
        if (i && overlaps(&out->image[0], &out->image[i]))
            return rl_orbis_pm4_fail(p, k, "pixel atomic output overlap");
        if (i && (width != out->image[0].width || height != out->image[0].height))
            return rl_orbis_pm4_fail(p, k, "pixel atomic output extent mismatch");
        for (unsigned stage = 0; stage < 2; stage++) {
            unsigned base = stage ? 0x2C08 : pair->vertex->stage == 2 ? 0x2CC8 : 0x2C48;
            uint64_t pc = ((uint64_t)rl_orbis_pm4_reg(p, base + 1) << 40) | ((uint64_t)rl_orbis_pm4_reg(p, base) << 8);
            size_t size = stage ? ps->code_bytes : pair->vertex->code_bytes;
            if (pc < addr + bytes && addr < pc + size)
                return rl_orbis_pm4_fail(p, k, "pixel atomic output overlaps shader code");
        }
        if (active_commands.begin < addr + bytes && addr < active_commands.end)
            return rl_orbis_pm4_fail(p, k, "pixel atomic output overlaps command buffer");
    }
    return true;
}

static bool execute_gfx10(const rl_orbis_draw_programs *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                          const rl_orbis_pm4_draw *d, const pixel_targets *atomics);

static bool catalog_draw(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                         const rl_orbis_pm4_draw *d, rl_orbis_graphics_pair *pair, rl_orbis_texture **allocated)
{
    const char *error = rl_orbis_graphics_select_draw(program, p, d->primitive, pair);
    if (error) {
        rl_orbis_pm4_fail(p, k, "%s", error);
        pair->vertex = pair->diagnostic_vertex;
        pair->pixel = pair->diagnostic_pixel;
    }
    bool ngg = (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)) != 0;
    rl_orbis_pm4_draw routed;
    if (!error && pair->vertex && (ngg ? !(pair->vertex->requirements & (RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_POS0_ONLY | RL_ORBIS_GS_CLIP_COUNT)) :
                                   (pair->vertex->requirements & RL_ORBIS_VS_CONSTANT_POS) != 0)) {
        uint32_t flags = pair->vertex->requirements;
        unsigned layer = (flags & RL_ORBIS_VS_LAYER) >> 19, vp = (flags & RL_ORBIS_VS_VIEWPORT) >> 27;
        if (flags & RL_ORBIS_VS_USER_ROUTE) {
            unsigned reg = (ngg ? 0x2C8C : 0x2C4C) + layer;
            if (layer >= pair->vertex->user_sgprs || !p->written[RL_PM4_SH][reg - p->profile->ranges[RL_PM4_SH].first])
                return rl_orbis_pm4_fail(p, k, "missing VS route user SGPR %u", layer);
            uint32_t route = rl_orbis_pm4_reg(p, reg), ctrl = rl_orbis_pm4_reg(p, 0xA207);
            uint32_t allowed = ((ctrl & (1u << 18)) ? 0x7FF : 0) | ((ctrl & (1u << 19)) ? 0xF0000 : 0);
            if (route & ~allowed)
                return rl_orbis_pm4_fail(p, k, "unsupported POS1.z route bits %#x", route & ~allowed);
            layer = route & 0x7FF;
            vp = route >> 16;
        }
        routed = *d;
        if (!rl_orbis_gfx10_route(p, k, &routed, layer, vp))
            return false;
        d = &routed;
    }
    bool packed = !ngg && pair->vertex && (pair->vertex->requirements & RL_ORBIS_VS_PACKED);
    if (packed && (d->opcode != RL_PM4_DRAW_INDEX_AUTO || d->index_stride || d->restart))
        return rl_orbis_pm4_fail(p, k, "packed VS requires non-indexed draw: vertex order is observable");
    if (packed && d->instances != 1)
        return rl_orbis_pm4_fail(p, k, "packed VS requires one instance: vertex order is observable");
    /** @brief Mesa d31140da radv_shader.c:1900, gfx103.json: GFX10 supplies InstanceID in v3. */
    if (!ngg && d->instances > 1 && ((rl_orbis_pm4_reg(p, 0x2C4A) >> 24) & 3) != 3)
        return rl_orbis_pm4_fail(p, k, "instanced VS requires VGPR_COMP_CNT=3");
    /** @brief PARAM0 passthrough has no layer export. Its lane-local inputs
     * can include v5, v8, immutable user bases and bounded V# reads.
     * Reuse and partitioning into nonempty single-wave groups cannot change
     * any output. PRIM forwards the hardware connectivity unchanged. */
    uint32_t pure = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0;
    bool independent = ngg && pair->vertex && (pair->vertex->requirements & pure) == pure;
    bool auto_strip = ngg && ngg_auto_quad_strip(d);
    if (auto_strip && !error && !independent)
        rl_orbis_pm4_fail(p, k, "NGG triangle strip requires lane-local vertex passthrough");
    bool ordered_strip = auto_strip && !error &&
        (pair->pixel->requirements & (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_INLINE_SAMPLER));
    if (auto_strip && !error && ((pair->pixel->requirements &
        (RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_GUARDED_JOIN | RL_ORBIS_PS_QUAD_CONTROL)) ||
        ((pair->pixel->requirements & RL_ORBIS_PS_PERSP_PARAM0) && !ordered_strip)))
        rl_orbis_pm4_fail(p, k, "NGG triangle strip per-vertex pixel parameter order is unproved");
    if (ngg && d->primitive == RL_ORBIS_PRIM_RECTANGLES && !error && (pair->vertex->requirements & RL_ORBIS_GS_CLIP_COUNT))
        return rl_orbis_pm4_fail(p, k, "NGG rectangle clip distance forwarding is unsupported");
    if (d->primitive == RL_ORBIS_PRIM_RECTANGLES && !error &&
        (!independent || !(pair->pixel->requirements & RL_ORBIS_PS_PERSP_PARAM0) ||
         (pair->pixel->requirements & (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_LAST_EXTRA_PARAM)) ||
         !!(pair->pixel->requirements & RL_ORBIS_PS_PARAM1) != pair->rectangle_param1))
        return rl_orbis_pm4_fail(p, k, "rectangle requires NGG perspective PARAM0: VS %#x PS %#x",
                                 pair->vertex->requirements, pair->pixel->requirements);
    if (ngg && d->instances != 1 && (!independent || !d->instances))
        rl_orbis_pm4_fail(p, k, "NGG layer export requires exactly one instance at base zero");
    if (ngg && pair->vertex) {
        uint32_t flags = pair->vertex->requirements;
        if (flags & RL_ORBIS_VS_USER_ROUTE)
            flags &= RL_ORBIS_GS_VERTEX_PASSTHROUGH;
        if ((flags & RL_ORBIS_GS_RAW_BUFFER) && !(flags & RL_ORBIS_GS_VERTEX_PASSTHROUGH))
            rl_orbis_pm4_fail(p, k, "GS_RAW_BUFFER needs passthrough");
        if (flags & ~(RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | RL_ORBIS_GS_RAW_BUFFER |
                      RL_ORBIS_GS_EXTRA_PARAMS | RL_ORBIS_GS_POS0_ONLY | RL_ORBIS_GS_CLIP_COUNT))
            rl_orbis_pm4_fail(p, k, "unsupported NGG requirements %#x", flags);
        if (!flags && d->count != 3)
            rl_orbis_pm4_fail(p, k, "NGG single triangle requires three vertices");
        if (!auto_strip && (!d->count || d->count % 3 || d->restart ||
            (d->primitive != RL_ORBIS_PRIM_TRIANGLES && d->primitive != RL_ORBIS_PRIM_RECTANGLES)))
            rl_orbis_pm4_fail(p, k, "NGG requires a complete triangle list without restart");
        if (!independent && d->opcode != RL_PM4_DRAW_INDEX_AUTO)
            rl_orbis_pm4_fail(p, k, "NGG indexed vertex reuse or grouping not proven unobservable");
        if (d->count > 3 || (flags & RL_ORBIS_GS_PARAM0)) {
            /** @brief Mesa ac_shader_util.c and radv_shader_graphics.c: GFX10.3
             * needs at least 29 ES slots. Bound each group to one wave. */
            uint32_t ge = rl_orbis_pm4_reg(p, 0xC25B);
            uint32_t prims = ge & 511, verts = (ge >> 9) & 511, wave = pair->vertex->wave_size;
            if (ge >> 18 || verts < 29 || verts > wave || !prims || prims > wave ||
                (auto_strip && (verts < d->count || prims < d->count - 2)) ||
                (!auto_strip && !independent && (verts < d->count || prims < d->count / 3)))
                rl_orbis_pm4_fail(p, k, "unsupported NGG GE_CNTL: single-wave grouping not proven");
            if (rl_orbis_pm4_reg(p, 0xA1FF) != verts)
                rl_orbis_pm4_fail(p, k, "NGG GE_MAX_OUTPUT_PER_SUBGROUP != VERT_GRP_SIZE");
            if (rl_orbis_pm4_reg(p, 0xA291) != (verts | (prims << 11) | (prims << 22)))
                rl_orbis_pm4_fail(p, k, "NGG VGT_GS_ONCHIP_CNTL inconsistent with GE_CNTL");
        }
    }
    if (ngg && rl_orbis_pm4_reg(p, 0xA2A5))
        rl_orbis_pm4_fail(p, k, "NGG unsupported VGT_MULTI_PRIM_IB_RESET_EN");
    bool store_only = pair->pixel && pair->pixel->pixel_store;
    bool atomic_only = pair->pixel && pair->pixel->write_count;
    if ((store_only || atomic_only) && pair->vertex && pair->vertex->ngg_wide[0] == UINT32_MAX)
        return rl_orbis_pm4_fail(p, k, "NGG partition cannot alias pixel writes");
    pixel_targets atomics = { 0 };
    if (p->isolated_draw && (atomic_only || store_only || p->isolated_draw->stop))
        return rl_orbis_pm4_fail(p, k, "PS inputs require ordinary attachments");
    if (atomic_only && (error || pair->pixel->user_sgprs > 32))
        return error ? false : rl_orbis_pm4_fail(p, k, "pixel atomic user register range");
    rl_orbis_attachment output_image = { 0 };
    uint32_t req = pair->pixel ? pair->pixel->requirements : 0;
    if (store_only) {
        if (d->opcode != RL_PM4_DRAW_INDEX_AUTO || d->index_stride)
            return rl_orbis_pm4_fail(p, k, "pixel store requires unindexed draw without resource aliases");
        req = RL_ORBIS_PS_NO_LIVE_INPUTS;
    }
    req &= ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM | RL_ORBIS_PS_ARITHMETIC);
    bool projected_sample = (req & (RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_TEXTURE)) ==
                            (RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_TEXTURE);
    if (req & RL_ORBIS_PS_PROJECTED)
        req &= ~(RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER);
    bool discard = (req & RL_ORBIS_PS_DISCARD) != 0;
    bool discard_grad = (req & ~RL_ORBIS_PS_2D_ARRAY) == RL_ORBIS_PS_DISCARD_GRAD;
    bool grad_array = discard_grad && (req & RL_ORBIS_PS_2D_ARRAY);
    uint32_t discard_base = req & ~RL_ORBIS_PS_MRT;
    bool discard_load = req == RL_ORBIS_PS_DISCARD_LOAD;
    bool compare = pair->pixel && pair->pixel->depth_compare_sample;
    if (compare && (!discard_load || pair->pixel->pixel_load_count || pair->pixel->user_sgprs < 12))
        return rl_orbis_pm4_fail(p, k, "unsupported IMAGE_SAMPLE_C_LZ descriptor linkage");
    bool discard_snapshot = discard && pair->pixel->pixel_load_count;
    bool discard_lod = req == RL_ORBIS_PS_DISCARD_LOD;
    if (discard_base == (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS) || discard_load || discard_grad || discard_lod)
        req = RL_ORBIS_PS_NO_LIVE_INPUTS | (req & RL_ORBIS_PS_MRT);
    if (discard_snapshot)
        req &= ~RL_ORBIS_PS_DISCARD;
    if (req == (RL_ORBIS_PS_QUAD_PERMUTE | RL_ORBIS_PS_PERSP_PARAM0))
        req = RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_PERSP_PARAM0;
    bool quad = (req & RL_ORBIS_PS_QUAD_CONTROL) != 0;
    req &= ~(RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_MULTIPLIER);
    bool position_quad = quad && req == RL_ORBIS_PS_POSITION_XY;
    bool indirect = (req & RL_ORBIS_PS_INDIRECT) != 0;
    bool inline_sampler = (req & RL_ORBIS_PS_INLINE_SAMPLER) != 0;
    if (inline_sampler)
        req &= ~(RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER);
    req &= ~RL_ORBIS_PS_INDIRECT;
    bool joined = (req & RL_ORBIS_PS_GUARDED_JOIN) != 0;
    if (joined)
        req = RL_ORBIS_PS_PERSP_PARAM0 | (req & RL_ORBIS_PS_MRT);
    if (indirect && !joined && !inline_sampler && req != (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER))
        rl_orbis_pm4_fail(p, k, "unsupported indirect descriptor requirements");
    bool position = req == RL_ORBIS_PS_POSITION_XY || req == (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_MRT) ||
                    req == (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_AR_TO_RG);
    bool position_kill = discard_snapshot && pair->pixel->requirements == RL_ORBIS_PS_POSITION_DISCARD_MRT;
    if (position_kill && (d->depth.test || d->depth.write || d->depth.bounds || d->depth.stencil_test || d->depth.stencil_write))
        return rl_orbis_pm4_fail(p, k, "position discard requires depth and stencil disabled");
    bool packed_z = rl_orbis_packed_z(pair->pixel);
    if (packed_z && (d->raster.min_depth != 0 || d->raster.max_depth != 1 || d->raster.depth_clamp ||
                     d->raster.bias_constant != 0 || d->raster.bias_slope != 0))
        return rl_orbis_pm4_fail(p, k, "packed position Z requires [0,1] viewport without clamp or bias");
    if (position && ((!packed_z && (pair->pixel->ps_input_addr & ~0xC00u) != 0x302u) ||
                     (pair->pixel->rsrc1_mode & ~(position_kill ? 1u << 21 : 0u)) != 0xC0000 ||
                     (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24))))
        rl_orbis_pm4_fail(p, k, "pixel position branch raster inputs");
    bool mrt = (req & RL_ORBIS_PS_MRT) != 0;
    bool shifted_mrt = mrt && inline_sampler && indirect && pair->pixel_snapshot_images &&
                       (pair->pixel->requirements & RL_ORBIS_PS_ARITHMETIC) &&
                       rl_orbis_shifted_mrt(pair->pixel->ps_input_addr, pair->pixel->color_format);
    bool scalar_material = rl_orbis_scalar_material(pair->pixel);
    bool center_export = (scalar_material || (inline_sampler && indirect)) && rl_orbis_center_export(pair);
    if (scalar_material && !(req & ~RL_ORBIS_PS_MRT))
        req |= RL_ORBIS_PS_NO_LIVE_INPUTS;
    bool unlinked_sample = inline_sampler && indirect && pair->pixel_snapshot_images && !(req & ~RL_ORBIS_PS_MRT) &&
                           (pair->pixel->requirements & RL_ORBIS_PS_ARITHMETIC);
    if (mrt) {
        req &= ~RL_ORBIS_PS_MRT;
        if (!(joined && req == RL_ORBIS_PS_PERSP_PARAM0) && !position && req != RL_ORBIS_PS_NO_LIVE_INPUTS && req != RL_ORBIS_PS_FLAT_PARAM0 &&
            !(unlinked_sample && center_export) &&
            !((discard_snapshot || shifted_mrt || center_export) && (req & RL_ORBIS_PS_PERSP_PARAM0)) &&
            req != (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PARAM0_ZW))
            rl_orbis_pm4_fail(p, k, "unsupported MRT input requirements");
    }
    bool param = (req & (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PERSP_PARAM0)) != 0;
    bool ar = req == (RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_AR_TO_RG) || (position && (req & RL_ORBIS_PS_AR_TO_RG));
    if (ar) {
        if (pair->pixel->color_format != 3)
            rl_orbis_pm4_fail(p, k, "32_AR requirements need SPI_SHADER_COL_FORMAT 3");
        req &= ~RL_ORBIS_PS_AR_TO_RG;
    }
    uint32_t point = RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE;
    uint32_t unknown = req & ~(point | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_3D | RL_ORBIS_PS_2D_ARRAY | RL_ORBIS_PS_NO_LIVE_INPUTS);
    if (unknown & ~(RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1))
        rl_orbis_pm4_fail(p, k, "unknown pixel requirement bits %#x", unknown);
    bool volume = req == (point | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_3D);
    if ((req & RL_ORBIS_PS_3D) && !volume)
        rl_orbis_pm4_fail(p, k, "unsupported RL_ORBIS_PS_3D combination");
    bool array = grad_array || req == (point | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_2D_ARRAY);
    if ((req & RL_ORBIS_PS_2D_ARRAY) && (!array || indirect))
        rl_orbis_pm4_fail(p, k, "unsupported RL_ORBIS_PS_2D_ARRAY combination");
    bool combined = discard_load || discard_grad || discard_lod || joined || inline_sampler || projected_sample || volume || array ||
                    req == (point | RL_ORBIS_PS_COMBINED_SAMPLER);
    bool sampled = !discard_load && !discard_lod && (req == point || combined);
    unsigned inputs = discard && !discard_snapshot ? 0x2002u : inline_sampler ? pair->pixel->ps_input_addr :
                      (joined || projected_sample) ? 2u : 0x302u;
    if (discard_grad)
        inputs = pair->pixel->ps_input_addr;
    if (joined && !discard && (quad || pair->pixel->ps_input_addr != 2))
        inputs = rl_orbis_pm4_reg(p, 0xA1B4);
    if (sampled && ((!indirect && pair->pixel->user_sgprs < 12) || pair->pixel->ps_input_addr != inputs ||
                    (!joined && !shifted_mrt && !center_export && !discard_snapshot && pair->pixel->color_format != (discard_grad ? 9u : 4u))))
        rl_orbis_pm4_fail(p, k, "unsupported texture USER_SGPR, SPI_PS_INPUT_ADDR or SPI_SHADER_COL_FORMAT");
    if (pair->pixel && !sampled && !param && !position && !position_quad &&
        ((req & ~RL_ORBIS_PS_NO_LIVE_INPUTS) || (pair->pixel->ps_input_addr && req != RL_ORBIS_PS_NO_LIVE_INPUTS)))
        rl_orbis_pm4_fail(p, k, "unsupported live pixel inputs or resources: SPI_PS_INPUT_ADDR %#x, requirements %#x",
                                 pair->pixel->ps_input_addr, pair->pixel->requirements);
    unsigned format = rl_orbis_pm4_reg(p, 0xA1C5);
    unsigned mask = rl_orbis_pm4_reg(p, 0xA08F);
    bool exports_z = pair->pixel && pair->pixel->depth_format == 1;
    bool depth_only = exports_z && !format;
    bool match = false;
    unsigned colors = depth_only || store_only || atomic_only ? 0 : rl_orbis_color_count(format);
    if (exports_z) {
        if (!d->depth.test || !d->depth.write || d->depth.image.bytes_per_pixel != 4)
            rl_orbis_pm4_fail(p, k, "MRTZ 32_R requires writable D32 depth target");
        if (d->raster.min_depth != 0 || d->raster.max_depth != 1 || d->raster.depth_clamp ||
            d->raster.bias_constant != 0 || d->raster.bias_slope != 0)
            rl_orbis_pm4_fail(p, k, "MRTZ 32_R requires [0,1] viewport depth without clamp or bias");
    }
    if (store_only || atomic_only)
        match = !mask && (!format || format == 4);
    else if (depth_only)
        match = !mask;
    else if (colors > 1 || mrt) {
        uint32_t channels = format == 0x74 ? 0x33u : UINT32_MAX >> (4 * (8 - colors));
        if (pair->pixel && pair->pixel->shader_mask)
            channels = pair->pixel->shader_mask;
        match = mrt && colors > 1 && mask == channels;
        for (unsigned i = 0; i < colors; i++) {
            const rl_orbis_color *c = &d->color[i];
            unsigned nibble = (format >> (4 * i)) & 15;
            bool valid = format == 0x74 ? (nibble == 7 ? c->format == RL_ORBIS_RG16_UINT : c->format == RL_ORBIS_RG16F)
                       : nibble == 1 ? (c->format == RL_ORBIS_R32F || (center_export && c->format == RL_ORBIS_R8)) && !c->blend
                       : nibble == 9 ? center_export && c->format == RL_ORBIS_RGBA8
                       : ((channels >> (4*i)) & 15) == 3 ? (c->format == RL_ORBIS_RG16F || c->format == RL_ORBIS_RG8) && !c->blend
                       : c->format == RL_ORBIS_RGBA16F || c->format == RL_ORBIS_RGBA8;
            if (center_export && (c->write_mask & ~((channels >> (4 * i)) & 15)))
                rl_orbis_pm4_fail(p, k, "MRT write mask exceeds CB_SHADER_MASK for target %u", i);
            if (!valid)
                rl_orbis_pm4_fail(p, k, "MRT export incompatible with CB_COLOR%u_INFO", i);
        }
    } else switch (d->color[0].format) {
    case RL_ORBIS_PACKED:
        match = format == rl_orbis_packed_views[d->color[0].packed_index].spi && mask == 15 && !d->color[0].blend;
        break;
    case RL_ORBIS_RG16F:
        if ((discard_snapshot || center_export) && format == 4 && mask == 3 && !d->color[0].blend) {
            match = true;
            break;
        }
        match = format == 4 && mask == 15 && !d->color[0].blend;
        break;
    default: {
        const rl_orbis_color_info *info = rl_orbis_color_desc(&d->color[0]);
        match = info->export16 && format == info->export16 && mask == 15 && !d->color[0].blend;
        break;
    }
    /** @brief Mesa d31140da ac_shader_util.c:896 selects FP16_ABGR for 8-bit
     * UNORM and permits 32_R for R8. Every stored component must be exported. */
    case RL_ORBIS_A8: match = format == 4 && (mask & 8) && mask <= 15; break;
    case RL_ORBIS_R8: match = (format == 1 && mask == 1) || (format == 4 && (mask & 1) && mask <= 15); break;
    case RL_ORBIS_RG8: match = format == 4 && mask <= 15 && !(d->color[0].write_mask & ~mask); break;
    case RL_ORBIS_RGBA8: match = (format == 4 || format == 9) && mask == 15; break;
    /** @brief Mesa ac_shader_util.c: COLOR_32 SWAP_STD can receive 32_AR.
     * CB_SHADER_MASK includes alpha, but only R is stored without blending. */
    case RL_ORBIS_R32F: match = (format == 1 && mask == 1) || (format == 3 && mask == 9); break;
    case RL_ORBIS_RG32F: match = format == 2 && mask == 3; break;
    /** @brief Mesa ac_shader_util.c and ac_nir_lower_ps_late.c: COLOR_32_32
     * SWAP_ALT stores RA, with alpha exported in Y on GFX10. */
    case RL_ORBIS_RA32F:
        if (!ar)
            rl_orbis_pm4_fail(p, k, "32_AR needs proven XY exports");
        match = format == 3 && mask == 9;
        break;
    /** @brief Mesa d31140da gfx103.json:165 and ac_shader_util.c:967-971:
     * COLOR_32_32_32_32 uses a full 32_ABGR export. */
    case RL_ORBIS_RGBA32F: match = format == 9 && mask == 15; break;
    case RL_ORBIS_RGBA16F: match = format == 4 && mask == 15; break;
    case RL_ORBIS_RGBA16_UNORM: match = format == 5 && mask == 15; break;
    case RL_ORBIS_RGBA16_SNORM: match = format == 6 && mask == 15; break;
    case RL_ORBIS_RGBA16_UINT: match = format == 7 && mask == 15; break;
    case RL_ORBIS_RGBA16_SINT: match = format == 8 && mask == 15; break;
    }
    if (!rl_orbis_rg_target(pair->pixel, &d->color[0], format, mask))
        match = false;
    if (center_export && !mrt && !depth_only) {
        const rl_orbis_color *c = &d->color[0];
        if (mask != pair->pixel->shader_mask || (mask != 15 && (c->blend || (c->write_mask & ~mask))) ||
            (mask == 3 && c->format != RL_ORBIS_RG8 && c->format != RL_ORBIS_RG16F))
            match = false;
    }
    if (discard_snapshot && !mrt && pair->pixel->shader_mask &&
        (mask != pair->pixel->shader_mask || (mask != 15 && d->color[0].blend)))
        match = false;
    if (!match)
        rl_orbis_pm4_fail(p, k, "unsupported SPI_SHADER_COL_FORMAT %#x or CB_SHADER_MASK %#x for target", format, mask);
    uint32_t abi[2][36] = { 0 };
    const rl_orbis_indirect *snapshot = pair->pixel_snapshot_images;
    rl_orbis_texture local[MAX_SAMPLED] = { { .combined = combined, .volume = volume, .array = array } };
    rl_orbis_texture *texture = local;
    if (snapshot && snapshot->load_count > MAX_SAMPLED && !p->error[0]) {
        *allocated = calloc(snapshot->load_count, sizeof **allocated);
        if (!*allocated)
            return rl_orbis_pm4_fail(p, k, "PS snapshot texture allocation");
        texture = *allocated;
    }
    uint32_t shadow[RL_ORBIS_STRUCTURED_WORDS] = { 0 }, texture_count = 0;
    if (pair->pixel) {
        for (unsigned i = 0; i < pair->pixel->user_sgprs; i++)
            abi[1][i] = rl_orbis_pm4_reg(p, 0x2C0C + i);
        if (atomic_only && (p->error[0] || !atomic_targets(p, k, d, pair, abi[1], &atomics)))
            return false;
        if (store_only && !p->error[0] && !pixel_store_target(p, k, d, pair->pixel, abi[1], &output_image))
            return false;
        if (!p->error[0] && (pair->pixel->requirements & RL_ORBIS_PS_MULTIPLIER))
            multiplier_snapshot(p, k, d, pair->pixel, abi[1]);
        if (projected_sample && ((abi[1][3] & 0xFF000u) || (abi[1][5] & 0xF0u)))
            return rl_orbis_pm4_fail(p, k, "PS projected sample requires one level");
        if (pair->pixel->pixel_load_count && !(joined && !discard) && !p->error[0])
            rl_orbis_pixel_snapshot(p, k, d, pair, abi[1], texture, shadow, &texture_count);
        else if (discard_lod && !p->error[0]) {
            uint32_t image[36];
            memcpy(image, abi[1], sizeof image);
            if ((image[3] & 0xF000u) || (image[8] & (1u << 15)) || ((image[10] >> 26) & 3u) != 2u)
                return rl_orbis_pm4_fail(p, k, "pixel discard IMAGE_GET_LOD requires base-level-zero and linear mip filtering with normalized coordinates");
            sampled_image(p, k, image, d, texture, false, false);
        }
        else if (compare && !p->error[0]) {
            const uint8_t *written = p->written[RL_PM4_SH] + (0x2C0C - p->profile->ranges[RL_PM4_SH].first);
            for (unsigned i = 0; i < 12; i++)
                if (!written[i])
                    return rl_orbis_pm4_fail(p, k, "unwritten IMAGE_SAMPLE_C_LZ descriptor word");
            texture->depth_compare = true;
            sampled_image(p, k, abi[1], d, texture, false, false);
        } else if (discard_load && !p->error[0]) {
            uint32_t image[36] = { [8] = 18 | (1u << 27) };
            memcpy(image, abi[1], 8 * sizeof(*image));
            if (((image[1] >> 20) & 511u) != 56u || (image[3] & 0x000FFFFFu) != 0xFACu ||
                (image[5] & 0xF0u))
                return rl_orbis_pm4_fail(p, k, "pixel discard IMAGE_LOAD requires identity single-level RGBA8");
            sampled_image(p, k, image, d, texture, false, false);
        } else if (indirect && !p->error[0])
            rl_orbis_indirect_sample(program, p, k, d, pair->pixel, abi[1], texture, shadow, &texture_count);
        else if (!indirect && sampled && pair->pixel->user_sgprs >= 12)
            sampled_image(p, k, abi[1], d, texture, false, false);
        if (!p->error[0] && indirect && inline_sampler && pair->pixel->user_sgprs == 5 &&
            (texture[0].mip_levels > 1 || (texture_count == 2 && texture[1].mip_levels > 1)) &&
            !texture_lod_implicit(pair->pixel, false))
            return rl_orbis_pm4_fail(p, k, "indexed mip chain requires native implicit sampling");
        if (!p->error[0] && texture[0].anisotropy > 1 && !texture_lod_implicit(pair->pixel, false) &&
            !(snapshot && snapshot->version == 7 && snapshot->samples[0].constant_sampler && texture_lod_zero(pair->pixel)))
            return rl_orbis_pm4_fail(p, k, "anisotropic sampler requires native implicit sampling");
        if (!p->error[0] && !discard_grad && !discard_lod && !inline_sampler && !pair->pixel->texture_explicit_lod && !texture_lod_fixed(texture) &&
            (indirect || projected_sample || !texture[0].combined || !texture_lod_implicit(pair->pixel, true)))
            return rl_orbis_pm4_fail(p, k, "unsupported mip-chain shader LOD: implicit derivatives not preserved");
    }
    uint32_t raw_bytes = 0, constant_values[64], constant_bytes = 0;
    table_indices indices;
    table_global global = { 0 };
    bool indexed_tables = false;
    if (pair->vertex) {
        if (pair->vertex->user_sgprs > 32)
            return rl_orbis_pm4_fail(p, k, "vertex user register range");
        for (unsigned i = 0; i < pair->vertex->user_sgprs; i++)
            abi[0][i] = rl_orbis_pm4_reg(p, (ngg ? 0x2C8C : 0x2C4C) + i);
        const rl_orbis_vertex_tables *table = pair->vertex->tables;
        indexed_tables = table && table->indexed && d->opcode != RL_PM4_DRAW_INDEX_AUTO;
        if (indexed_tables) {
            if (p->error[0])
                return false;
            if (!p->ordered_memory)
                return rl_orbis_pm4_fail(p, k, "NGG table requires ordered memory");
            if (!table_index_snapshot(p, k, d, table->version == 4, &indices))
                return false;
        }
        uint32_t constant_user[4];
        memcpy(constant_user, abi[0], sizeof constant_user);
        if (draw_window(p, k, d, pair->vertex, abi[0], &raw_bytes, indexed_tables ? &indices : NULL, &global) && table &&
            table->constant_count && rl_orbis_draw_constants(p, k, d, table, constant_user, pair->vertex->user_sgprs,
                                                        constant_values)) {
            uint64_t base = (uint64_t)abi[0][35] << 32 | abi[0][34];
            uint64_t appendix = base + raw_bytes;
            constant_bytes = 64 * table->constant_count;
            if (appendix > (UINT64_C(1) << 48) - constant_bytes)
                return rl_orbis_pm4_fail(p, k, "NGG constant upload range");
            abi[0][28] = (uint32_t)appendix;
            abi[0][29] = (uint32_t)(appendix >> 32);
        }
    }
    if (pair->pixel)
        rl_orbis_draw_window(p, k, d, pair->pixel, abi[1], &raw_bytes);
    if (p->error[0]) {
        check_targets(p, k, d, colors);
        return false;
    }
    if (packed)
        abi[0][32] = d->count;
    rl_orbis_draw_programs modules = { pair->vertex->spv, pair->pixel->spv, pair->vertex->spv_bytes, pair->pixel->spv_bytes,
                                       rl_vkdev(), abi, sampled || discard_load || discard_lod ? texture : NULL, raw_bytes,
                                       packed ? pair->vertex->wave_size : 0,
                                       .texture_count = texture_count, .texture_version = snapshot ? snapshot->version : 0,
                                       .shadow_words = snapshot ? snapshot->shadow_words : 0,
                                       .logexp_abi = pair->pixel->logexp_abi,
                                       .vertex_trig = pair->vertex->logexp_abi == LOGEXP_TRIG_ABI,
                                       .trig = pair->vertex->trig ? pair->vertex->trig : pair->pixel->trig,
                                       .fragment_shadow = texture_count || pair->pixel->pixel_load_count ? shadow : NULL,
                                       .index_snapshot = indexed_tables ? indices.values : NULL,
                                       .raw_appendix = constant_values, .raw_appendix_bytes = constant_bytes,
                                       .fragment_store = store_only ? &output_image : NULL,
                                       .depth_only = depth_only };
    if (pair->rectangle_param1) {
        modules.rectangle_param1 = true;
        modules.vertex = pair->vertex->rect_param_spv;
        modules.vertex_bytes = pair->vertex->rect_param_spv_bytes;
    } else if (pair->use_param_spv) {
        modules.rectangle_offset_one = pair->rectangle_offset_one;
        modules.vertex = pair->vertex->param_spv;
        modules.vertex_bytes = pair->vertex->param_spv_bytes;
    }
    bool rsq = ngg && !modules.vertex_trig && rl_orbis_math_binding(modules.vertex, modules.vertex_bytes);
    if (rsq && (pair->vertex->wave_size != 64 || pair->vertex->rsrc1_mode != 0xc0000))
        return rl_orbis_pm4_fail(p, k, "NGG V_RSQ_F32 launch mode");
    if ((!ngg && pair->vertex->requirements) || constant_bytes || global.bytes || rsq || modules.vertex_trig) {
        if (!(draw_features & RL_DRAW_VK12))
            return rl_orbis_pm4_fail(p, k, "VS requires Vulkan 1.2");
        const uint32_t *spv = modules.vertex;
        size_t words = modules.vertex_bytes / 4;
        const char *stop = NULL;
        if (packed) {
            size_t compute = spv[0];
            stop = vertex_capabilities(spv + 1, compute);
            spv += compute + 1;
            words -= compute + 1;
        }
        if (!stop)
            stop = vertex_capabilities(spv, words);
        if (stop)
            return rl_orbis_pm4_fail(p, k, "%s", stop);
    }
    if (joined && quad) {
        const char *stop = rl_orbis_joined_quad_stop(draw_features);
        if (stop)
            return rl_orbis_pm4_fail(p, k, "%s", stop);
    }
    const uint32_t sampled_fp = RL_DRAW_VK12 | RL_DRAW_RTE | RL_DRAW_PRESERVE;
    if (unlinked_sample && (!shader_int64 || (draw_features & sampled_fp) != sampled_fp))
        return rl_orbis_pm4_fail(p, k, "sampled position requires Vulkan 1.2, shaderInt64, FP32 RTE and signed zero/Inf/NaN preservation");
    if (((req & RL_ORBIS_PS_PERSP_PARAM0) || position_quad) && !perspective)
        return rl_orbis_pm4_fail(p, k, "perspective PARAM0 requires VK_KHR_fragment_shader_barycentric, Vulkan 1.2 and FP32 RTE and signed zero/Inf/NaN preservation");
    if (quad) {
        const char *stop = rl_orbis_quad_stop(quad_control, maximal_reconvergence, fragment_quad);
        if (stop)
            return rl_orbis_pm4_fail(p, k, "%s", stop);
    }
    if ((modules.fragment_store || atomic_only) && !fragment_store_features(p, k))
        return false;
    if (!writable_stages)
        return rl_orbis_pm4_fail(p, k, "graphics ABI requires Vulkan vertex and fragment stores");
    if (global.bytes) {
        modules.global_address = global.addr;
        modules.raw_appendix_bytes = global.bytes;
    }
    bool ok = execute_gfx10(&modules, p, k, d, atomic_only ? &atomics : NULL);
    static atomic_flag reported_strip = ATOMIC_FLAG_INIT;
    if (ok && ordered_strip && !atomic_flag_test_and_set_explicit(&reported_strip, memory_order_relaxed))
        rl_log(RL_LOG_INFO, "orbis", "partial ordered center strip: KHR barycentric slot rotation can change rounding");
    return ok;
}

bool rl_orbis_draw_catalog(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    rl_orbis_graphics_pair diagnostic;
    rl_orbis_texture *allocated = NULL;
    bool ok = catalog_draw(program, p, k, d, &diagnostic, &allocated);
    free(allocated);
    if (ok)
        return true;
    if (!p->isolated_draw)
        resources(p, &diagnostic);
    return false;
}

static bool execute(const rl_orbis_draw_programs *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                    const rl_orbis_pm4_draw *d, const pixel_targets *atomics);

static bool execute_gfx10(const rl_orbis_draw_programs *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                          const rl_orbis_pm4_draw *d, const pixel_targets *atomics)
{
    if (!programs || p->profile != &rl_orbis_pm4_gfx10)
        return rl_orbis_pm4_fail(p, k, "missing GFX10 draw programs or wrong profile");
    if (d->depth.extra_layers)
        return rl_orbis_pm4_fail(p, k, "unresolved DB_DEPTH_VIEW layer route");
    for (unsigned i = 0; i < 8; i++)
        if (d->color[i].extra_layers)
            return rl_orbis_pm4_fail(p, k, "unresolved CB_COLOR%u_VIEW layer route", i);
    return execute(programs, p, k, d, atomics);
}

bool rl_orbis_draw_execute(void *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    return execute_gfx10(programs, p, k, d, NULL);
}

bool rl_orbis_draw_linear_ci(const rl_orbis_draw_programs *pair, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    if (!pair || p->profile == &rl_orbis_pm4_gfx10 || d->color[0].image.mode ||
        !(d->opcode == RL_PM4_DRAW_INDEX_AUTO || (d->opcode == RL_PM4_DRAW_INDEX_2 && d->index_stride == 2)) ||
        !pair->device || pair->device->instance_api < RLVK_API_VERSION_1_2)
        return rl_orbis_pm4_fail(p, k, "expected linear CI automatic or 16-bit indexed draw and Vulkan 1.2");
    return execute(pair, p, k, d, NULL);
}

static bool dcc_state(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                      const rl_orbis_draw_programs *programs, unsigned textures, uint8_t *keys)
{
    const rl_orbis_color *c = &d->color[0];
    rl_orbis_attachment meta = { .address = c->dcc_base, .pitch = c->dcc_bytes, .storage_rows = 1 };
    if (!c->dcc_base || (c->dcc_base & 4095) || c->dcc_base > (UINT64_C(1) << 48) - c->dcc_bytes)
        return rl_orbis_pm4_fail(p, k, "invalid DCC metadata span");
    if (overlaps(&meta, &c->image) || overlaps_depth(&meta, &d->depth))
        return rl_orbis_pm4_fail(p, k, "DCC metadata overlaps attachment or texture");
    for (unsigned i = 0; i < textures; i++) {
        const rl_orbis_texture *sample = &programs->texture[i];
        if (sample->mip_levels > RL_ORBIS_MAX_MIPS)
            return rl_orbis_pm4_fail(p, k, "invalid DCC texture mip count");
        if (overlaps(&meta, &sample->image))
            return rl_orbis_pm4_fail(p, k, "DCC metadata overlaps attachment or texture");
        for (unsigned level = 1; level < sample->mip_levels; level++)
            if (overlaps(&meta, &sample->extra_mips[level - 1]))
                return rl_orbis_pm4_fail(p, k, "DCC metadata overlaps texture mip");
    }
    for (uint32_t off = 0; off < c->dcc_bytes; off += 4096)
        if (!(!p->isolated_draw && rl_pair_on() ? rl_pair_read_keys(p, c->dcc_base + off, keys + off) :
              rl_draw_read(p, SH_METADATA, c->dcc_base + off, keys + off, 4096)))
            return rl_orbis_pm4_fail(p, k, "DCC metadata unreadable");
    return true;
}

static bool dcc_publish(rl_orbis_pm4 *p, const rl_orbis_color *c, const uint8_t *keys)
{
    for (uint32_t off = 0; off < c->dcc_bytes; off += 4096)
        if (!rl_shadow_write(p, SH_METADATA, c->dcc_base + off, keys + off, 4096))
            return false;
    return true;
}

static bool depth_compare_format(const rlvk_dev *v, VkFormat fmt)
{
    PFN_vkGetPhysicalDeviceFormatProperties2 query = (PFN_vkGetPhysicalDeviceFormatProperties2)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties2");
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties2");
    if (!query || !props)
        return false;
    VkPhysicalDevice phys = (VkPhysicalDevice)(uintptr_t)v->phys;
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    props(phys, &info);
    const uint32_t api13 = (1u << 22) | (3u << 12);
    if ((v->instance_api < api13 || info.properties.apiVersion < api13) &&
        !has_extension(&(rl_vkdev_build){ .gipa = v->gipa, .instance = v->instance, .phys = v->phys },
                       "VK_KHR_format_feature_flags2"))
        return false;
    VkFormatProperties3 flags = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
    VkFormatProperties2 base = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &flags };
    query(phys, fmt, &base);
    return (flags.optimalTilingFeatures & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT) != 0;
}

const char *rl_orbis_ngg_clip_stop(unsigned count, bool feature, uint32_t limit)
{
    if (count && !feature)
        return "NGG POS1 requires shaderClipDistance";
    if (count > limit)
        return "NGG POS1 exceeds maxClipDistances";
    return NULL;
}

static bool execute(const rl_orbis_draw_programs *programs, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                    const rl_orbis_pm4_draw *d, const pixel_targets *atomics)
{
    const rl_orbis_raster *r = &d->raster;
    const rl_orbis_attachment *store = atomics ? &atomics->image[0] : programs->fragment_store;
    const rl_orbis_attachment *a = store ? store : programs->depth_only ? &d->depth.image : &d->color[0].image;
    if (!((d->opcode == RL_PM4_DRAW_INDEX_AUTO && !d->index_stride) ||
          ((d->opcode == RL_PM4_DRAW_INDEX_2 || d->opcode == RL_PM4_DRAW_INDEX_OFFSET_2) &&
           (d->index_stride == 1 || d->index_stride == 2 || d->index_stride == 4))))
        return rl_orbis_pm4_fail(p, k, "unsupported draw opcode %#x or index stride %u", d->opcode, d->index_stride);
    unsigned colors = store || programs->depth_only ? 0 : rl_orbis_color_count(rl_orbis_pm4_reg(p, 0xA1C5));
    check_targets(p, k, d, colors);
    if (p->error[0])
        return false;
    const rl_orbis_attachment *z = &d->depth.image;
    const rl_orbis_draw_programs *pair = programs;
    const rlvk_dev *v = pair->device;
    unsigned math_abi = pair->vertex_trig ? LOGEXP_TRIG_ABI : pair->logexp_abi;
    unsigned textures = pair->texture_count ? pair->texture_count : !!pair->texture;
    bool extended = pair->texture_version == 8;
    if (textures > (extended ? RL_ORBIS_SNAPSHOT_IMAGES : MAX_SAMPLED) || (textures && !pair->texture) ||
        (extended && (!pair->fragment_shadow || !pair->shadow_words || pair->shadow_words > RL_ORBIS_STRUCTURED_WORDS ||
                      textures != pair->texture_count || (textures <= MAX_SAMPLED && pair->shadow_words <= SHADOW_WORDS))) ||
        (!extended && pair->shadow_words) ||
        (pair->texture_count && ((!pair->texture_version && textures != MAX_SAMPLED && textures != 2) ||
                                (pair->texture_version && pair->texture_version != 7 && !extended) || !pair->abi || !pair->fragment_shadow)) ||
        (pair->fragment_shadow && !pair->abi))
        return rl_orbis_pm4_fail(p, k, "unsupported Vulkan multi-image draw metadata");
    if (store) {
        if (!fragment_store_features(p, k))
            return false;
        if (!pair->abi || p->profile != &rl_orbis_pm4_gfx10 || !p->read || !p->write)
            return rl_orbis_pm4_fail(p, k, "storage draw requires GFX10 graphics ABI and readable writable memory");
        if (atomics && (textures || pair->fragment_shadow || pair->raw_bytes || pair->raw_appendix_bytes ||
                        pair->global_address || pair->index_snapshot || math_abi || pair->packed_wave ||
                        pair->ngg_vertices || pair->depth_only || pair->fragment_store || d->depth.htile.pitch))
            return rl_orbis_pm4_fail(p, k, "pixel atomic has additional draw resources");
        uint32_t format = rl_orbis_pm4_reg(p, 0xA1C5);
        if (d->depth.test || d->depth.write || d->depth.bounds || d->depth.stencil_test || d->depth.stencil_write ||
            d->color[0].dcc_bytes || (format && format != 4) || rl_orbis_pm4_reg(p, 0xA08E) || rl_orbis_pm4_reg(p, 0xA08F))
            return rl_orbis_pm4_fail(p, k, "storage draw requires no color, depth or stencil attachments");
        if (a->mode || a->pipe_bank_xor || a->bytes_per_pixel != 4 || !a->width || !a->height ||
            a->pitch % 4 || a->width > a->pitch / 4 || a->height > a->storage_rows ||
            a->address >= (UINT64_C(1) << 48) || (uint64_t)a->pitch * a->storage_rows > (UINT64_C(1) << 48) - a->address)
            return rl_orbis_pm4_fail(p, k, "storage draw requires linear RGBA8 image");
        const rl_orbis_texture *t = pair->texture;
        if (t && (textures != 1 || !t->combined || t->array || t->volume || t->depth != 1 || t->mip_levels > 1 ||
                  t->block_format || t->sampled_format != VK_FORMAT_R8G8B8A8_UNORM || t->image.bytes_per_pixel != 4))
            return rl_orbis_pm4_fail(p, k, "storage draw requires single 2D RGBA8 sampled image");
        if (t && !t->internal_zero && overlaps(&t->image, a))
            return rl_orbis_pm4_fail(p, k, "sampled image overlaps fragment storage image");
    }
    if (d->primitive == RL_ORBIS_PRIM_RECTANGLES) {
        uint32_t out = rl_orbis_pm4_reg(p, 0xA29B), ena = rl_orbis_pm4_reg(p, 0xA1B3);
        uint32_t addr = rl_orbis_pm4_reg(p, 0xA1B4), attr = rl_orbis_pm4_reg(p, 0xA191);
        if (!(rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)) || !pair->abi || pair->packed_wave || out != 3 ||
            d->opcode != RL_PM4_DRAW_INDEX_AUTO || !d->count || d->count % 3 || !d->instances || d->restart)
            return rl_orbis_pm4_fail(p, k, "rectangle requires NGG AUTO 7/3: output %u opcode %#x count %u instances %u",
                                     out, d->opcode, d->count, d->instances);
        if (r->wireframe || r->provoking_last || attr != (uint32_t)pair->rectangle_offset_one ||
            (pair->rectangle_offset_one && pair->rectangle_param1) || ena != 2 || addr != 2)
            return rl_orbis_pm4_fail(p, k, "rectangle requires fill and perspective center: wire %u provoking %u attr %#x ena %#x addr %#x",
                                     r->wireframe, r->provoking_last, attr, ena, addr);
        if (!geometry_shader || !writable_stages)
            return rl_orbis_pm4_fail(p, k, "rectangle requires geometryShader and stage stores: %u/%u", geometry_shader, writable_stages);
    }
    if (d->raster.depth_clamp && !depth_clamp)
        return rl_orbis_pm4_fail(p, k, "PA_CL_CLIP_CNTL.ZCLIP_DISABLE requires depthClamp");
    if (d->depth.bounds && !depth_bounds)
        return rl_orbis_pm4_fail(p, k, "DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE requires depthBounds");

    if (r->provoking_last && !provoking_vertex)
        return rl_orbis_pm4_fail(p, k, "PA_SU_SC_MODE_CNTL.PROVOKING_VTX_LAST requires VK_EXT_provoking_vertex provokingVertexLast");
    if (r->wireframe && !rectangular_lines)
        return rl_orbis_pm4_fail(p, k, "wireframe requires fillModeNonSolid and rectangularLines");
    if (!v || rl_vkdev_lost())
        return rl_orbis_pm4_fail(p, k, "Vulkan device unavailable or lost");
    bool cached = cached_caps(v);
    VkPhysicalDeviceProperties props;
    const VkPhysicalDeviceLimits *l = &draw_caps.properties.limits;
    if (!cached) {
        PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
            v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
        if (!get)
            return rl_orbis_pm4_fail(p, k, "Vulkan missing vkGetPhysicalDeviceProperties");
        get((VkPhysicalDevice)(uintptr_t)v->phys, &props);
        l = &props.limits;
    }
    if (d->depth.bounds && (d->depth.write || d->depth.stencil_write) && broken_bounds_writes)
        return rl_orbis_pm4_fail(p, k, "unsupported llvmpipe depth bounds writes");
    if (pair->abi && (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13))) {
        uint32_t clip = rl_orbis_pm4_reg(p, 0xA207) & 0xFu;
        unsigned count = clip == 15 ? 4u : clip == 7 ? 3u : clip == 3 ? 2u : clip == 1 ? 1u : 0u;
        const char *stop = rl_orbis_ngg_clip_stop(count, clip_distance, l->maxClipDistances);
        if (stop)
            return rl_orbis_pm4_fail(p, k, "%s", stop);
    }
    for (unsigned i = 0; i < textures; i++) {
        float ratio = pair->texture[i].anisotropy;
        if (ratio > 1 && (!sampler_anisotropy || ratio > l->maxSamplerAnisotropy))
            return rl_orbis_pm4_fail(p, k, "sampled texture requires Vulkan samplerAnisotropy and maxSamplerAnisotropy >= 4");
    }
    if (!logexp_matches(pair->pixel, pair->pixel_bytes, pair->logexp_abi) ||
        (pair->vertex_trig && (pair->packed_wave || pair->ngg_vertices ||
         !logexp_matches(pair->vertex, pair->vertex_bytes, LOGEXP_TRIG_ABI))) ||
        (math_abi == LOGEXP_TRIG_ABI) != (pair->trig != NULL) ||
        (math_abi && (!pair->abi || p->profile != &rl_orbis_pm4_gfx10)))
        return rl_orbis_pm4_fail(p, k, "PS LOG/EXP table ABI mismatch");
    const rlvk_buf *rsq = NULL;
    if (pair->abi && !pair->vertex_trig && !pair->packed_wave && !pair->ngg_vertices && rl_orbis_math_binding(pair->vertex, pair->vertex_bytes)) {
        rsq = rl_orbis_rsq_table(v);
        if (!rsq || rsq->size > l->maxStorageBufferRange || l->maxPerStageDescriptorStorageBuffers < 3 ||
            l->maxDescriptorSetStorageBuffers < 5u + !!pair->fragment_shadow)
            return rl_orbis_pm4_fail(p, k, "NGG V_RSQ_F32 table unavailable or exceeds Vulkan limits");
    }
    uint32_t waves = 0;
    PFN_vkCmdDrawIndexedIndirect indirect = NULL;
    if (pair->ngg_vertices) {
        if (pair->packed_wave || d->restart || store || pair->fragment_shadow || textures ||
            d->count != pair->ngg_vertices || d->count > 32 || d->count % 3 ||
            d->primitive != RL_ORBIS_PRIM_TRIANGLES || d->index_stride || d->instances != 1 || r->provoking_last ||
            !pair->abi || !pair->vertex || pair->vertex_bytes % 4 || pair->vertex_bytes < 44 ||
            pair->vertex[0] < 5 || pair->vertex[0] > pair->vertex_bytes / 4 - 6)
            return rl_orbis_pm4_fail(p, k, "NGG group needs one wave32 AUTO triangle list and a packed reader");
        if (!(draw_features & RL_DRAW_VK12) || !shader_int64)
            return rl_orbis_pm4_fail(p, k, "NGG compute requires Vulkan 1.2 and shaderInt64");
        if (l->maxComputeSharedMemorySize < 512)
            return rl_orbis_pm4_fail(p, k, "NGG exceeds maxComputeSharedMemorySize");
        if (!l->maxComputeWorkGroupInvocations || !l->maxDrawIndirectCount || l->maxDrawIndexedIndexValue < d->count - 1)
            return rl_orbis_pm4_fail(p, k, "NGG compute invocation or indexed indirect limit");
        for (unsigned i = 0; i < 3; i++)
            if (!l->maxComputeWorkGroupCount[i] || !l->maxComputeWorkGroupSize[i])
                return rl_orbis_pm4_fail(p, k, "NGG compute workgroup limit");
        if (l->maxStorageBufferRange < NGG_BYTES || l->maxPerStageDescriptorStorageBuffers < 3 ||
            l->maxDescriptorSetStorageBuffers < 5)
            return rl_orbis_pm4_fail(p, k, "NGG storage buffer or descriptor limit");
        indirect = (PFN_vkCmdDrawIndexedIndirect)DRAW_PROC(v, CmdDrawIndexedIndirect);
        if (!indirect)
            return rl_orbis_pm4_fail(p, k, "NGG missing vkCmdDrawIndexedIndirect");
        waves = 1;
    } else if (pair->packed_wave) {
        if (!d->count || d->count > l->maxStorageBufferRange / 48)
            return rl_orbis_pm4_fail(p, k, "packed VS empty or exceeds maxStorageBufferRange");
        waves = 1 + (d->count - 1) / pair->packed_wave;
        if (waves > l->maxComputeWorkGroupCount[0])
            return rl_orbis_pm4_fail(p, k, "packed VS exceeds maxComputeWorkGroupCount");
    }
    if (a->width > l->maxFramebufferWidth || a->height > l->maxFramebufferHeight || a->width > l->maxImageDimension2D ||
        a->height > l->maxImageDimension2D || r->width > l->maxViewportDimensions[0] || r->height > l->maxViewportDimensions[1] ||
        -r->height > l->maxViewportDimensions[1] || r->x < l->viewportBoundsRange[0] || r->x + r->width > l->viewportBoundsRange[1] ||
        r->y < l->viewportBoundsRange[0] || r->y > l->viewportBoundsRange[1] || r->y + r->height < l->viewportBoundsRange[0] ||
        r->y + r->height > l->viewportBoundsRange[1])
        return rl_orbis_pm4_fail(p, k, "unsupported framebuffer or viewport exceeds Vulkan device limits");
    if (colors > 1 && !pair->abi)
        return rl_orbis_pm4_fail(p, k, "MRT requires a verified shader catalog");
    if (colors > l->maxColorAttachments)
        return rl_orbis_pm4_fail(p, k, "MRT exceeds maxColorAttachments");
    if (colors > l->maxFragmentOutputAttachments)
        return rl_orbis_pm4_fail(p, k, "MRT exceeds maxFragmentOutputAttachments");
    if (colors > 1 && !independent_blend)
        return rl_orbis_pm4_fail(p, k, "MRT requires independentBlend");
    PFN_vkGetPhysicalDeviceFormatProperties query = cached ? draw_caps.query :
        (PFN_vkGetPhysicalDeviceFormatProperties)(uintptr_t)v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties");
    if (!query)
        return rl_orbis_pm4_fail(p, k, "Vulkan missing vkGetPhysicalDeviceFormatProperties");
    if (math_abi) {
        unsigned buffers = 3u + !!pair->fragment_shadow;
        if (!(draw_features & RL_DRAW_VK12) || !shader_int64)
            return rl_orbis_pm4_fail(p, k, "PS LOG/EXP requires Vulkan 1.2 and shaderInt64");
        if (l->maxStorageBufferRange < logexp_size(math_abi) || l->maxPerStageDescriptorStorageBuffers < buffers ||
            l->maxDescriptorSetStorageBuffers < buffers + 2 + !!waves + !!rsq ||
            l->maxPerStageResources < buffers + textures + colors + !!store)
            return rl_orbis_pm4_fail(p, k, "PS LOG/EXP table exceeds Vulkan descriptor limits");
    }
    if (pair->fragment_shadow) {
        uint32_t words = extended ? pair->shadow_words : SHADOW_WORDS;
        if (words > l->maxStorageBufferRange / sizeof(uint32_t))
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxStorageBufferRange");
        if (textures > l->maxPerStageDescriptorSamplers)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxPerStageDescriptorSamplers");
        if (textures > l->maxDescriptorSetSamplers)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxDescriptorSetSamplers");
        if (textures > l->maxPerStageDescriptorSampledImages)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxPerStageDescriptorSampledImages");
        if (textures > l->maxDescriptorSetSampledImages)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxDescriptorSetSampledImages");
        if (l->maxPerStageDescriptorStorageBuffers < 3)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxPerStageDescriptorStorageBuffers");
        if (l->maxDescriptorSetStorageBuffers < 5u + !!waves)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxDescriptorSetStorageBuffers");
        if (textures + 3 + colors > l->maxPerStageResources)
            return rl_orbis_pm4_fail(p, k, "PS snapshot exceeds maxPerStageResources");
    }
    if (programs->depth_only || rl_orbis_pm4_reg(p, 0xA1C4) == 1) {
        VkFormatProperties ds;
        query((VkPhysicalDevice)(uintptr_t)v->phys, VK_FORMAT_D32_SFLOAT, &ds);
        uint32_t flags = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((ds.optimalTilingFeatures & flags) != flags)
            return rl_orbis_pm4_fail(p, k, "Vulkan lacks D32_SFLOAT target or transfers for MRTZ 32_R");
    }
    for (unsigned slot = 0; slot < textures; slot++) {
        const rl_orbis_texture *sample = &pair->texture[slot];
        if (sample->mip_levels > RL_ORBIS_MAX_MIPS)
            return rl_orbis_pm4_fail(p, k, "invalid sampled texture mip count");
        if (!sample->combined) {
            if (pair->texture_count)
                return rl_orbis_pm4_fail(p, k, "multi-image draw requires combined samplers");
            continue;
        }
        if (sample->remap)
            for (uint32_t i = 0; i < v->ndevice_exts; i++)
                if (!strcmp(v->device_exts[i], "VK_KHR_portability_subset"))
                    return rl_orbis_pm4_fail(p, k, "texture DST_SEL requires imageViewFormatSwizzle");
        VkFormat fmt = (VkFormat)(sample->block_format ? sample->block_format : sample->sampled_format);
        if (sample->depth_compare && (fmt != VK_FORMAT_D32_SFLOAT || !depth_compare_format(v, fmt)))
            return rl_orbis_pm4_fail(p, k, "IMAGE_SAMPLE_C_LZ lacks Vulkan sampled depth comparison format support");
        VkFormatProperties sample_props;
        draw_format(v, query, fmt, &sample_props);
        uint32_t required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (sample->mag_linear || sample->min_linear || sample->mip_linear)
            required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if (fmt == VK_FORMAT_R32G32B32A32_SFLOAT && (required & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) &&
            !(sample_props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            return rl_orbis_pm4_fail(p, k, "RGBA32_FLOAT requires VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT");
        if ((sample_props.optimalTilingFeatures & required) != required)
            return rl_orbis_pm4_fail(p, k, "missing Vulkan sampled texture format features for %u", (unsigned)fmt);
    }
    uint64_t total = 0;
    if (atomics) {
        unsigned n = atomics->count;
        if (l->subPixelPrecisionBits != 8)
            return rl_orbis_pm4_fail(p, k, "pixel atomic requires eight subpixel precision bits");
        if (l->maxBoundDescriptorSets < 2 || l->maxPerStageDescriptorStorageImages < n || l->maxDescriptorSetStorageImages < n ||
            l->maxStorageBufferRange < sizeof pair->abi[0] || l->maxPerStageDescriptorStorageBuffers < 2u + !!rsq ||
            l->maxDescriptorSetStorageBuffers < 4u + !!rsq || l->maxPerStageResources < 2 + n ||
            l->maxFragmentCombinedOutputResources < 2 + n)
            return rl_orbis_pm4_fail(p, k, "pixel atomic storage descriptor limits");
        VkFormatProperties fmt;
        query((VkPhysicalDevice)(uintptr_t)v->phys, atomics->format, &fmt);
        uint32_t flags = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT |
                         VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((fmt.optimalTilingFeatures & flags) != flags)
            return rl_orbis_pm4_fail(p, k, "Vulkan lacks R32_UINT fragment storage atomics or transfers");
        PFN_vkGetPhysicalDeviceImageFormatProperties image = (PFN_vkGetPhysicalDeviceImageFormatProperties)(uintptr_t)
            v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
        VkImageFormatProperties support;
        VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!image || image((VkPhysicalDevice)(uintptr_t)v->phys, atomics->format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                             usage, 0, &support) != VK_SUCCESS || !(support.sampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
            !(l->framebufferNoAttachmentsSampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
            a->width > support.maxExtent.width || a->height > support.maxExtent.height ||
            (uint64_t)a->width * a->height * 4 > support.maxResourceSize)
            return rl_orbis_pm4_fail(p, k, "pixel atomic R32_UINT image limits");
        for (unsigned i = 0; i < n; i++)
            total += (uint64_t)atomics->image[i].pitch * atomics->image[i].height;
        if (total > RESIDENT_LIMIT)
            return rl_orbis_pm4_fail(p, k, "pixel atomic staging exceeds 64 MiB");
    } else if (store) {
        VkFormatProperties rgba;
        draw_format(v, query, VK_FORMAT_R8G8B8A8_UNORM, &rgba);
        uint32_t flags = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((rgba.optimalTilingFeatures & flags) != flags || !l->maxPerStageDescriptorStorageImages)
            return rl_orbis_pm4_fail(p, k, "Vulkan lacks RGBA8 fragment storage image or transfers");
        total = (uint64_t)a->width * a->height * 4;
    }
    size_t offsets[MAX_COLORS];
    for (unsigned i = 0; i < colors; i++) {
        const rl_orbis_attachment *b = &d->color[i].image;
        VkFormatProperties props_i;
        draw_format(v, query, color_format(&d->color[i]), &props_i);
        uint32_t transfers = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((rl_orbis_color_desc(&d->color[i])->export16 || d->color[i].format == RL_ORBIS_PACKED) &&
            (props_i.optimalTilingFeatures & transfers) != transfers)
            return rl_orbis_pm4_fail(p, k, "CB_COLOR%u lacks Vulkan color transfer support", i);
        if (!(props_i.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
            return rl_orbis_pm4_fail(p, k, "CB_COLOR%u lacks Vulkan color attachment support", i);
        if (d->color[i].blend && !(props_i.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT))
            return rl_orbis_pm4_fail(p, k, "CB_COLOR%u lacks Vulkan color attachment blend support", i);
        total = (total + 7) & ~UINT64_C(7);
        offsets[i] = (size_t)total;
        unsigned host_bytes = rl_orbis_color_desc(&d->color[i])->host_bytes;
        if (rl_orbis_color_desc(&d->color[i])->bytes != b->bytes_per_pixel)
            return rl_orbis_pm4_fail(p, k, "CB_COLOR%u storage size mismatch", i);
        total += (uint64_t)b->width * b->height * host_bytes;
        for (unsigned slot = 0; slot < textures; slot++) {
            const rl_orbis_texture *sample = &pair->texture[slot];
            if (!sample->internal_zero && overlaps(&sample->image, b))
                return rl_orbis_pm4_fail(p, k, "unsupported texture overlaps active attachment");
        }
    }
    total = (total + 3) & ~UINT64_C(3);
    size_t depth_offset = (size_t)total;
    if (d->depth.test)
        total += (uint64_t)z->width * z->height * z->bytes_per_pixel;
    size_t stencil_offset = (size_t)total;
    if (d->depth.stencil_test) {
        VkFormatProperties ds;
        query((VkPhysicalDevice)(uintptr_t)v->phys, VK_FORMAT_D32_SFLOAT_S8_UINT, &ds);
        uint32_t flags = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((ds.optimalTilingFeatures & flags) != flags)
            return rl_orbis_pm4_fail(p, k, "Vulkan lacks D32_SFLOAT_S8_UINT target or transfers");
        total += (uint64_t)z->width * z->height;
    }
    if (total > SIZE_MAX)
        return rl_orbis_pm4_fail(p, k, "attachment staging exceeds host address space");
    if (p->isolated_draw) {
        if (!colors)
            return rl_orbis_pm4_fail(p, k, "PS inputs missing color target");
        if (total > RL_PS_INPUT_BYTES)
            return rl_orbis_pm4_fail(p, k, "PS inputs target exceeds byte limit");
        if (p->isolated_draw->bytes != (uint64_t)a->width * a->height * rl_orbis_color_desc(&d->color[0])->host_bytes)
            return rl_orbis_pm4_fail(p, k, "PS inputs private color length");
    }
    uint32_t metadata = d->color[0].dcc_bytes;
    if (metadata && (colors != 1 || a->mode != RL_ORBIS_64KB_R_X ||
                     metadata != rl_orbis_gfx10_color_keys(a->width, a->height, a->bytes_per_pixel)))
        return rl_orbis_pm4_fail(p, k, "invalid target DCC layout");
    const rl_orbis_attachment *ht = &d->depth.htile;
    if (ht->pitch) {
        const char *stop = rl_htile_layout(&d->depth, d->color, colors);
        if (stop)
            return rl_orbis_pm4_fail(p, k, "%s", stop);
        for (unsigned i = 0; i < textures; i++) {
            const rl_orbis_texture *sample = &pair->texture[i];
            if (sample->mip_levels > RL_ORBIS_MAX_MIPS || overlaps(ht, &sample->image))
                return rl_orbis_pm4_fail(p, k, "invalid HTILE texture span or overlap");
            for (unsigned level = 1; level < sample->mip_levels; level++)
                if (overlaps(ht, &sample->extra_mips[level - 1]))
                    return rl_orbis_pm4_fail(p, k, "HTILE metadata overlaps texture mip");
        }
    }
    /** @brief A remap revokes the entire observation index. After two in a
     * row, reload without rebuilding it until the map settles. A stable map
     * only admits a lookup, never a hit without the full locked proof. */
    uint64_t sample_map = 0;
    size_t versions = 0;
    if (p->versioned_input && textures && pair->texture[0].combined) {
        const draw_spare *s = p->draw_spare;
        if (textures > 1 || pair->texture[0].mip_levels > 1 || pair->texture[0].array)
            sample_map = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
        if (!sample_map || !s || !s->remapped || s->sample_map == sample_map)
            versions = textures * sizeof(uint64_t);
    }
    draw_job *j = calloc(1, sizeof *j + textures * sizeof *j->uploads + versions + metadata + 2 * ht->pitch);
    if (!j)
        return rl_orbis_pm4_fail(p, k, "out of memory allocating Vulkan draw");
    j->sample_map = sample_map;
    j->dcc = (uint8_t *)(j->uploads + textures);
    if (versions) {
        j->versions = (uint64_t *)(void *)j->dcc;
        j->dcc += versions;
    }
    uint8_t *keys = j->dcc + metadata;
    for (unsigned off = 0; off < ht->pitch; off += 4096) {
        if (!rl_draw_read(p, SH_METADATA, ht->address + off, keys + off, 4096)) {
            free(j);
            return rl_orbis_pm4_fail(p, k, "HTILE metadata unreadable");
        }
    }
    if (ht->pitch)
        rl_bulk_copy(keys + ht->pitch, keys, ht->pitch);
    if (metadata && !dcc_state(p, k, d, pair, textures, j->dcc)) {
        free(j);
        return false;
    }
    if (p->draw_spare && (atomics || p->draw_spare->v != v)) {
        free_spare(p->draw_spare);
        p->draw_spare = NULL;
        p->published_color = false;
    }
    if (atomics) {
        p->published_color = false;
        rl_shadow_stop(SH_STORE);
    }
    j->spare = p->draw_spare;
    if (j->spare) {
        j->budget = j->spare->budget;
    } else {
        rl_hw hw = { 0 };
        bool known = rl_hwprofile_get(&hw);
        j->budget = rl_orbis_target_limits(&v->mem, known ? hw.ram_mb : 0, !known || hw.shared_memory);
    }
    j->v = v;
    j->waves = waves;
    j->rsq = rsq;
    j->indirect = indirect;
    /** @brief Validate the original full batch even when staging only misses. */
    size_t requested = 0;
    j->sampler_count = textures && pair->texture[0].combined ? textures : 0;
    for (unsigned slot = 0; slot < textures; slot++) {
        const rl_orbis_texture *sample = &pair->texture[slot];
        const rl_orbis_attachment *tex = &sample->image;
        const char *sample_stop = NULL;
        if (sample->combined && (tex->width > l->maxImageDimension2D || tex->height > l->maxImageDimension2D))
            sample_stop = "texture exceeds maxImageDimension2D";
        uint32_t depth = sample->depth;
        if (sample->line && tex->width > l->maxImageDimension1D)
            sample_stop = "texture exceeds maxImageDimension1D";
        if (sample->array && depth > l->maxImageArrayLayers)
            sample_stop = "texture exceeds maxImageArrayLayers";
        if (sample->volume && (tex->width > l->maxImageDimension3D || tex->height > l->maxImageDimension3D ||
                               depth > l->maxImageDimension3D))
            sample_stop = "texture exceeds maxImageDimension3D";
        rl_orbis_attachment source = texture_elements(sample, *tex);
        if (sample->block_format && !block_compression)
            sample_stop = "missing textureCompressionBC";
        source.height *= depth;
        uint32_t faces = sample->face_stride ? depth : 1;
        uint64_t length = (uint64_t)source.width * source.height * source.bytes_per_pixel;
        for (uint32_t i = 1; i < sample->mip_levels; i++) {
            rl_orbis_attachment mip = texture_elements(sample, sample->extra_mips[i - 1]);
            length = (length + 3) & ~UINT64_C(3);
            length += (uint64_t)mip.width * mip.height * mip.bytes_per_pixel * faces;
        }
        size_t mask = source.bytes_per_pixel > 4 ? source.bytes_per_pixel - 1 : 3;
        size_t offset = (requested + mask) & ~mask;
        if (!sample_stop && (!length || length > l->maxStorageBufferRange || offset > l->maxStorageBufferRange - length))
            sample_stop = "texture allocation or maxStorageBufferRange";
        requested = offset + (size_t)length;
        if (!sample_stop && sample->combined && p->profile == &rl_orbis_pm4_gfx10) {
            const char *miss = textures != 1 || !colors ? "shape" : take_sample(j, p, k, sample, query);
            j->kept_sample = !miss;
            if (p->trace_samples) {
                p->sample_hits += !miss;
                p->sample_misses += !!miss;
                rl_log(RL_LOG_INFO, "orbis-pm4", "sample-kept taken=%u refused=%u reason=%s",
                       p->sample_hits, p->sample_misses, miss ? miss : "match");
            }
        }
        if (!sample_stop && p->isolated_draw && !sample->internal_zero && length > RL_PS_INPUT_BYTES)
            sample_stop = "PS inputs texture exceeds byte limit";
        if (!sample_stop && !j->kept_sample && j->versions)
            version_texture(j, p, sample, &source, slot);
        if (!sample_stop && !j->kept_sample && !j->uploads[slot].image) {
            offset = (j->texture_bytes + mask) & ~mask;
            uint8_t *bytes = realloc(j->texels, offset + (size_t)length);
            if (!bytes) {
                sample_stop = "texture allocation failed";
            } else {
                memset(bytes + j->texture_bytes, 0, offset - j->texture_bytes);
                j->texels = bytes;
                j->sampled[slot].offset = offset;
                j->texture_bytes = offset + (size_t)length;
                if (sample->internal_zero)
                    memset(bytes + offset, 0, (size_t)length);
                else if (sample->face_stride) {
                    if (!read_cube_faces(p, sample, 0, bytes + offset))
                        sample_stop = "guest cube face read failed";
                } else if (source.mode == RL_ORBIS_4KB_S) {
                    if (!read_4kb_s_texture(p, &source, depth, bytes + offset, sample->tail_x, sample->tail_y))
                        sample_stop = "guest 4KB_S texture read failed";
                } else if (sample->array && source.mode == RL_ORBIS_64KB_R_X) {
                    if (!read_tiled_array(p, source, sample->first_layer, depth, bytes + offset))
                        sample_stop = "guest tiled array texture read failed";
                } else if (!transfer(p, &source, bytes + offset, NULL, sample->tail_x, sample->tail_y, SH_TEXTURE)) {
                    sample_stop = "guest texture read failed";
                } else if (sample->dcc_base && !resolve_dcc(p, k, tex, sample->dcc_base, NULL, bytes + offset, NULL)) {
                    free(j->texels);
                    free(j);
                    return false;
                }
                size_t next = offset + (size_t)source.width * source.height * source.bytes_per_pixel;
                for (uint32_t i = 1; !sample_stop && i < sample->mip_levels; i++) {
                    rl_orbis_attachment mip = texture_elements(sample, sample->extra_mips[i - 1]);
                    uint32_t x = sample->extra_x[i - 1], y = sample->extra_y[i - 1];
                    while (next & 3)
                        bytes[next++] = 0;
                    bool ok = sample->face_stride ? read_cube_faces(p, sample, i, bytes + next) :
                              mip.mode == RL_ORBIS_4KB_S ? read_4kb_s_texture(p, &mip, 1, bytes + next, x, y) :
                              transfer(p, &mip, bytes + next, NULL, x, y, SH_TEXTURE);
                    if (!ok)
                        sample_stop = "guest texture mip read failed";
                    next += (size_t)mip.width * mip.height * mip.bytes_per_pixel * faces;
                }
            }
        }
        if (sample_stop) {
            free(j->texels);
            free(j);
            return rl_orbis_pm4_fail(p, k, "%s", sample_stop);
        }
        if (p->wait_check.enabled && !p->wait_check.warned && !sample->internal_zero) {
            for (unsigned i = 0; i < p->wait_check.count && !p->wait_check.warned; i++) {
                for (unsigned level = 0; !level || level < sample->mip_levels; level++) {
                    const rl_orbis_attachment *input = level ? &sample->extra_mips[level - 1] : tex;
                    if (overlaps(input, &p->wait_check.colors[i])) {
                        rl_log(RL_LOG_WARN, "orbis-pm4", "color-to-texture read without a matched completion wait");
                        p->wait_check.warned = true;
                        break;
                    }
                }
            }
        }
    }
    if (j->reused_upload)
        take_uploads(j);
    if (math_abi) {
        j->vertex_trig = pair->vertex_trig;
        j->logexp_bytes = logexp_size(math_abi);
        bool invalid;
        j->logexp = logexp_acquire(v, pair->trig, &invalid);
        if (!j->logexp) {
            destroy(&j->retired);
            if (invalid)
                return rl_orbis_pm4_fail(p, k, "SIN/COS table decode or checksum failed");
            if (pair->trig)
                return rl_orbis_pm4_fail(p, k, "SIN/COS table allocation or upload failed");
            return rl_orbis_pm4_fail(p, k, "PS LOG/EXP table allocation or upload failed");
        }
        if (!j->logexp->buffer.buffer || j->logexp->buffer.size < j->logexp_bytes) {
            destroy(&j->retired);
            return rl_orbis_pm4_fail(p, k, "PS LOG/EXP table missing or short");
        }
    }
    j->colors = colors;
    j->depth_only = pair->depth_only;
    if (atomics)
        j->stores = *atomics;
    else if (pair->fragment_store)
        j->stores = (pixel_targets){ .count = 1, .binding = { 8 }, .image = { *pair->fragment_store }, .format = VK_FORMAT_R8G8B8A8_UNORM };
    memcpy(j->offsets, offsets, colors * sizeof *offsets);
    j->depth_offset = depth_offset;
    j->stencil_offset = stencil_offset;
    j->depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT | (d->depth.stencil_test ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    size_t bytes = (size_t)total;
    VkCommandBuffer cmd;
    bool ok = false;
    const char *reason = "Vulkan draw preparation failed";
    if ((!pair->raw_bytes || upload_raw(j, p, k, pair, l->maxStorageBufferRange)) &&
        (!d->index_stride || upload_indices(j, p, k, d, l->maxDrawIndexedIndexValue, pair->index_snapshot)) &&
        prepare(j, p, k, d, programs, bytes, &cmd)) {
        rlvk_handle handle = (uintptr_t)cmd;
        rlvk_submit_info submit = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &handle };
        rl_vkdev_guest_queue_lock();
        rlvk_result result = rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &submit, j->fence));
        rl_vkdev_guest_queue_unlock();
        if (result) {
            rl_orbis_pm4_fail(p, k, "Vulkan vkQueueSubmit failed (%d)", (int)result);
        } else {
            if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
                rl_vkdev_retire(&j->retired, destroy);
                return rl_orbis_pm4_fail(p, k, "Vulkan vkWaitForFences failed");
            }
            reason = "Vulkan draw readback failed";
            for (unsigned i = 0; j->stages.pool && i < 2; i++) {
                if (rl_vkdev_read_begin(v, &j->storage[i])) {
                    destroy(&j->retired);
                    return rl_orbis_pm4_fail(p, k, "graphics ABI readback failed");
                }
                uint32_t fault = ((const uint32_t *)j->storage[i].map)[33];
                rl_vkdev_read_end();
                if (fault) {
                    destroy(&j->retired);
                    if (!i && pair->raw_appendix_bytes && (fault & 0x08000000u))
                        return rl_orbis_pm4_fail(p, k, "NGG GLOBAL row outside snapshot");
                    if (!i && d->primitive == RL_ORBIS_PRIM_RECTANGLES && (fault & 0x07000000u)) {
                        const char *why = fault & 0x01000000u ? "invalid input W or position" :
                                          fault & 0x02000000u ? "invalid fourth W or position" : "skewed or degenerate corners";
                        return rl_orbis_pm4_fail(p, k, "rectangle %s: fault %#x", why, fault);
                    }
                    if (i && (fault & 0x40000000u))
                        return rl_orbis_pm4_fail(p, k, "fragment quads are not at even origins or not in TL/TR/BL/BR order");
                    return rl_orbis_pm4_fail(p, k, "%s shader fault %#x", i ? "pixel" : "vertex", fault);
                }
            }
            if (!rl_vkdev_read_begin(v, &j->staging)) {
                snapshot(j, &d->depth);
                rl_vkdev_read_end();
                if (p->isolated_draw) {
                    rl_draw_capture *capture = p->isolated_draw;
                    bool ready = !capture->stop && !rl_vkdev_lost() && j->outputs[0].bytes == capture->bytes;
                    if (ready)
                        memcpy(capture->color, j->outputs[0].after, capture->bytes);
                    destroy(&j->retired);
                    return ready || rl_orbis_pm4_fail(p, k, "PS inputs private readback");
                }
                if (atomics) {
                    const char *stop = rl_vkdev_lost() ? "pixel atomic device lost" :
                        p->worker && rl_orbis_queue_cancelled() ? "pixel atomic queue cancelled" : rl_pixel_publish(&j->pixel_vm);
                    destroy(&j->retired);
                    return !stop || rl_orbis_pm4_fail(p, k, "%s", stop);
                }
                draw_target *aux = &j->outputs[j->colors];
                reason = j->colors ? "guest color target write failed" : "guest fragment storage image write failed";
                ok = !j->stores.count || transfer(p, &j->stores.image[0], aux->before, aux->after, 0, 0, SH_STORE);
                for (unsigned i = 0; ok && i < j->colors; i++) {
                    draw_target *t = &j->outputs[i];
                    if (d->color[i].format == RL_ORBIS_A8)
                        for (size_t n = 0; n < t->bytes / 4; n++)
                            t->after[n] = t->after[4 * n + 3];
                    ok = transfer_surface(p, &d->color[i].image, t->before, t->after, 0, 0, t->color.tiles ? t : NULL, SH_TARGET);
                }
                if (ok && d->color[0].dcc_bytes) {
                    reason = "DCC metadata write failed";
                    ok = dcc_publish(p, &d->color[0], j->dcc);
                }
                if (ok && ht->pitch && (d->depth.write || d->depth.stencil_write)) {
                    size_t off = j->stencil_offset - j->depth_offset;
                    rl_htile_update(&d->depth, keys,
                                    (rl_htile_aspect){ aux->before, aux->after, rl_orbis_pm4_reg(p, 0xA00B) },
                                    (rl_htile_aspect){ aux->before + off, aux->after + off, rl_orbis_pm4_reg(p, 0xA00A) });
                }
                if (ok && d->depth.write) {
                    reason = "guest depth target write failed";
                    ok = transfer_surface(p, z, aux->before, aux->after, 0, 0, aux->color.tiles ? aux : NULL, SH_DEPTH);
                }
                if (ok && d->depth.stencil_write) {
                    reason = "guest stencil target write failed";
                    size_t offset = j->stencil_offset - j->depth_offset;
                    ok = transfer_surface(p, &d->depth.stencil, aux->before + offset, aux->after + offset,
                                          0, 0, aux->color.stencil_tiles ? aux : NULL, SH_STENCIL);
                }
                if (ok && ht->pitch && (d->depth.write || d->depth.stencil_write)) {
                    reason = "HTILE metadata write failed";
                    ok = htile_publish(p, ht, keys);
                }
            }
        }
    }
    if (ok && rl_shadow_on()) {
        rl_shadow_produce(p, d, j->colors);
        if (j->pair_job)
            rl_pair_finish(j->pair_job, p, d, j->colors, j->dcc);
    }
    if (ok && !rl_vkdev_lost())
        save_spare(p, j, pair->texture);
    destroy(&j->retired);
    return ok || rl_orbis_pm4_fail(p, k, "%s", reason);
}
