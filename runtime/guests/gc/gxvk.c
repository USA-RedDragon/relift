/**
 * @file gxvk.c
 * @brief The GameCube GPU's host renderer (gxvk.h).
 *
 * One batch is two command buffers submitted together: uploads (new textures) first, then the draws. Draws record
 * into an open render pass over the EFB; vertices and register buffers go to host-visible arenas, one descriptor
 * set per draw. A copy to the XFB ends the pass, copies the rectangle to a readback buffer, clears what the copy
 * asks, submits and waits. Tracked texture copies can retain a pre-clear GPU snapshot instead, submitting only when
 * needed. Full arenas chain another block without submitting. The batch fence retires all blocks together.
 *
 * The EFB is two R32_UINT images, the colour (the pixel format's packed word, 24 bits) and the depth (24 bits). The
 * fragment programs run the whole pixel engine on them themselves (z test, blend, logic op, dither, the format's store:
 * gpus/flipper's shader::pixel_engine), exactly; no fixed-function blending or depth test is used. They reach the
 * images one of three ways, all exact, chosen when the device is made (rlfl_pe): framebuffer fetch (colour attachments
 * read as input attachments in rasterization order, VK_EXT/ARM rasterization_order_attachment_access), a fragment
 * shader pixel interlock on storage images (VK_EXT_fragment_shader_interlock), or plain storage images with this file
 * ordering the work: a draw's triangles whose pixels may overlap earlier unsynchronized ones get a barrier in between
 * (a by-region self-dependency; on Apple GPUs under MoltenVK, where one orders nothing, a new render pass).
 * RELIFT_GC_PE=fetch|interlock|ordered picks one the device has. Culling and clipping happened in the front end; the
 * vertex program's clip y points up, so the viewport is flipped (negative height) to put EFB row 0 at the top.
 */
#include "gxvk.h"
#include <relift/finish.h>
#include "gxcopy.h"
#include "gxvk_data.h"
#include "gxvk_vk.h"

#include "core.h"
#include "png.h"
#include "gc.h"
#include "vkdev.h"
#include <relift/post.h>
#include <relift/settings.h>

#include <assert.h>
#include <inttypes.h>
#if defined(__linux__)
#include "fault_exit.h"
#include <errno.h>
#include <sys/eventfd.h>
#include <unistd.h>
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Block sizes, not batch limits. */
#define VTX_BYTES (8u << 20)
#define REGS_BYTES (8u << 20)
#define STAGE_BYTES (16u << 20)
/** @brief Keep deferred-copy backing within one staging arena's requested-byte budget, even for full EFB copies. */
#define SNAPSHOT_SLOTS (STAGE_BYTES / (RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4u))
#define SETS 1024u
/** @brief Storage buffer offsets are aligned to this (the largest minStorageBufferOffsetAlignment allowed). */
#define REGS_ALIGN 256u
/** @brief Texture bytes kept past which unused ones are dropped at a frame's end. */
#define TEX_KEEP_BYTES (256u << 20)
#define MAX_DUMPS 64
/** @brief The EFB's first descriptor binding (relift_gpu_flipper::shader::EFB_BINDING). */
#define EFB_BINDING 9u
#define FEEDBACK_BINDING (EFB_BINDING + 2)
#define FEEDBACK_BYTES (RL_GXVK_FEEDBACK_WORDS * 4u)
/** @brief Bytes of a vertex. */
#define VTX_STRIDE (RLFL_VERTEX_FLOATS * 4u)
/** @brief rlfl_draw's fixed register prefix and the triangle index at vertex location 12. */
#define REG_PREFIX 0x1208u
#define TRI_INDEX 30u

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

/** @brief Each stream grows independently to its high-water mark. Earlier blocks stay bound until the batch fence. */
typedef struct gx_block {
    rlvk_buf buf;
    rlvk_handle pool;
    struct gx_block *next;
} gx_block;

typedef struct gx_arena {
    gx_block *first, *current;
    size_t used;
} gx_arena;

#if defined(__linux__)
typedef struct gx_snapshot {
    struct gx_snapshot *next;
    rl_gxvk *owner;
    rlfl_copy copy;
    gx_source src;
    rlvk_buf buf;
    size_t span;
    uint64_t batch;
    bool pending;
} gx_snapshot;
#endif

struct rl_gxvk {
    rlvk_retired retired; /* First member: lets the device reaper recover its owner. */
#if defined(__linux__)
    gx_snapshot *snapshots, *job;
    pthread_t worker;
    int request, reply;
    bool worker_live, discard_copies;
    rlfl_texture_views_v1 views;
    bool deferred_only;
    struct {
        bool collecting, unknown;
        uint32_t first, end;
    } retry;
#endif
    gx_memory mem;
    rl_gxvk *ms;
    uint32_t samples;
    bool veto, ms_failed, publishes_samples;
    rlvk_handle resolve_pipe;
    /* Replay can fault and wake the worker before the caller finishes
     * its rows. Keep each producer's safety scratch independent. */
    gx_rows sync_rows, worker_rows;
    bool raw_capture, disable_copy_filter;
    pthread_mutex_t lock;
    const rlvk_dev *d;
    struct {
#define GXV_FIELD(name, ret, args) ret(RLVK_CALL *name) args;
        GXV_FNS(GXV_FIELD)
#undef GXV_FIELD
    } f;
    /** @brief The EFB: [0] colour words, [1] depth words (R32_UINT, always in the GENERAL layout). */
    rlvk_handle efb[2], efb_mem[2], efb_view[2], rp, fb;
    rlvk_handle dsl, layout, cpool, cmd_up, cmd_draw, fence;
    /** @brief The EFB clear program (shaders/efb_clear.comp) and its set. */
    rlvk_handle clear_dsl, clear_layout, clear_pipe, clear_pool, clear_set;
    /** @brief The EFB access (rlfl_pe) and the pixel format the last draw or copy named. */
    uint32_t pe, fmt, zfmt;
    bool aa;
    /** @brief RLFL_PE_ORDERED: 8x8 tiles touched by triangles since the last barrier (one bit each). */
    uint8_t touched[(RL_GXVK_EFB_W / 8) * (RL_GXVK_EFB_H / 8 + 1) / 8 + 1];
    rlvk_handle samplers[36];
    gx_arena vtx, regs, stage, sets;
    rlvk_buf rb;
    rlvk_buf feedback, feedback_host;
    uint32_t feedback_cache[RL_GXVK_FEEDBACK_WORDS];
    bool feedback_dirty, bbox_active;
    /** @brief Offset of the last register buffer copied this batch, and its words (for reuse). */
    size_t last_regs_off;
    uint32_t last_regs_words;
    bool have_last_regs;
    /* The last draw's register words in host memory: the reuse check compares with these, never with the mapped
     * buffer, which is write-combined and slow to read (18 KiB a draw made lesson11 spend 70% of its time there). */
    uint32_t *last_regs;
    size_t last_regs_cap;
    bool recording, pass_open, up_used;
    /* An unreliable batch permanently stops recording. An accepted submit
     * keeps its fence and all referenced allocations until proven idle. */
    rlvk_result batch_error;
    bool fence_pending;
    gx_tex dummy, plane;
    rlfl_view_key_v1 view_key;
    uint64_t view_serial;
    bool view_live, plane_retired;
    uint64_t copy_epoch;
    rlvk_handle copy_pipe, copy_set;
    gx_tex *texs;
    size_t ntex, captex;
    size_t tex_bytes;
    gx_pipe *pipes;
    size_t npipe, cappipe;
    uint64_t batch;
    uint8_t *frame;
    uint32_t fw, fh, aspect_num, aspect_den;
    const rl_gc *display_machine;
    uint64_t fno;
    char dump_dir[512];
    uint64_t dumps[MAX_DUMPS];
    int ndumps;
    rl_gxvk_stats stats;
    bool warned_pipe;
};

static void veto_msaa(rl_gxvk *g)
{
    if (g->ms)
        g->veto = true;
}

static bool batch_ok(const rl_gxvk *g)
{
    return g->batch_error == RLVK_SUCCESS && !rl_vkdev_lost();
}

static bool ok(rlvk_result r, const char *what)
{
    if (r == RLVK_SUCCESS)
        return true;
    rl_vkdev_result(r);
    rl_log(RL_LOG_ERROR, "gc-gx", "%s failed (VkResult %d)", what, (int)r);
    return false;
}

/* ---- the EFB access, chosen when the device is made ---- */

/** @brief VkPhysicalDeviceFeatures2 with the two feature structs the EFB access asks about. */
typedef struct gx_features2 {
    int32_t sType;
    void *pNext;
    uint32_t features[55];
} gx_features2;

/** @brief VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT. */
typedef struct gx_interlock_features {
    int32_t sType;
    void *pNext;
    uint32_t sample, pixel, shading_rate;
} gx_interlock_features;

/** @brief VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT (the ARM extension's struct is the same). */
typedef struct gx_order_features {
    int32_t sType;
    void *pNext;
    uint32_t color, depth, stencil;
} gx_order_features;

#define GX_ST_FEATURES2 1000059000
#define GX_ST_INTERLOCK_FEATURES 1000251000
#define GX_ST_ORDER_FEATURES 1000342000
/** @brief VkPhysicalDeviceFeatures' fragmentStoresAndAtomics. */
#define GX_FEATURE_FRAGMENT_STORES 26
/** @brief VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT (and the ARM one). */
#define GX_SUBPASS_ORDER_COLOR 0x10u
/** @brief
 * VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT.
 */
#define GX_BLEND_ORDER 0x1u
#define GX_IMAGE_USAGE_STORAGE 0x8u
#define GX_IMAGE_USAGE_INPUT_ATTACHMENT 0x80u
#define GX_DESCRIPTOR_INPUT_ATTACHMENT 10
#define GX_ACCESS_SHADER_WRITE 0x40u
#define GX_STAGE_COMPUTE 0x800u
#define GX_BY_REGION 0x1u

/** @brief VkPhysicalDeviceDriverProperties (VK_KHR_driver_properties, core in Vulkan 1.2). */
typedef struct gx_driver_properties {
    int32_t sType;
    void *pNext;
    int32_t driver_id;
    char name[256], info[256];
    uint8_t conformance[4];
} gx_driver_properties;

#define GX_ST_DRIVER_PROPERTIES 1000196000
/** @brief VK_DRIVER_ID_MOLTENVK. */
#define GX_DRIVER_MOLTENVK 14

static uint32_t g_pe;
/**
 * @brief Whether a pipeline barrier inside the render pass orders nothing on this device, so RLFL_PE_ORDERED ends the
 * pass and begins it again instead (the pass's external dependencies order the halves). MoltenVK on Apple GPUs encodes
 * no Metal barrier inside a render pass (its Metal feature memoryBarriers is off for the Apple GPU families) and
 * restarts the Metal pass only for attachment feedback, which the storage-image access has none of.
 */
static bool g_restart_for_barriers;
static gx_interlock_features g_interlock_on = { .sType = GX_ST_INTERLOCK_FEATURES, .pixel = 1 };
static gx_order_features g_order_on = { .sType = GX_ST_ORDER_FEATURES, .color = 1 };

static bool has_ext(rl_vkdev_build *b, const char *name)
{
    typedef rlvk_result(RLVK_CALL * enum_fn)(rlvk_handle, const char *, uint32_t *, void *);
    enum_fn en = (enum_fn)b->gipa(b->instance, "vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!en || en(b->phys, NULL, &n, NULL) != RLVK_SUCCESS || !n)
        return false;
    /* VkExtensionProperties: a 256-byte name and a version. */
    struct ext {
        char name[256];
        uint32_t version;
    } *e = calloc(n, sizeof *e);
    bool found = false;
    if (e && en(b->phys, NULL, &n, e) == RLVK_SUCCESS)
        for (uint32_t i = 0; i < n && !found; i++)
            found = !strcmp(e[i].name, name);
    free(e);
    return found;
}

/** @brief Whether the device is an Apple GPU under MoltenVK (PCI vendor 0x106b; VkPhysicalDeviceDriverProperties, asked
 * only where the device has them: Vulkan 1.2, or VK_KHR_driver_properties). */
static bool moltenvk_apple_gpu(rl_vkdev_build *b)
{
    typedef void(RLVK_CALL * props_fn)(rlvk_handle, void *);
    props_fn props = (props_fn)b->gipa(b->instance, "vkGetPhysicalDeviceProperties");
    props_fn props2 = (props_fn)b->gipa(b->instance, "vkGetPhysicalDeviceProperties2");
    if (!props || !props2)
        return false;
    /* VkPhysicalDeviceProperties, which begins with apiVersion, driverVersion and vendorID. */
    uint32_t head[256] = { 0 };
    props(b->phys, head);
    if (head[2] != 0x106b || (head[0] < RLVK_API_VERSION_1_2 && !has_ext(b, "VK_KHR_driver_properties")))
        return false;
    gx_driver_properties drv = { .sType = GX_ST_DRIVER_PROPERTIES };
    struct {
        int32_t sType;
        void *pNext;
        uint8_t properties[1024];
    } p2 = { .sType = RLVK_ST_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv };
    props2(b->phys, &p2);
    return drv.driver_id == GX_DRIVER_MOLTENVK;
}

/** @brief The requirement hook: picks the EFB access (framebuffer fetch, else the interlock, else ordering) and enables
 * what it needs. RELIFT_GC_PE names one; a named access the device lacks stops the device. */
static bool gxvk_hook(void *user, rl_vkdev_build *b)
{
    (void)user;
    typedef void(RLVK_CALL * features2_fn)(rlvk_handle, void *);
    features2_fn getf = (features2_fn)b->gipa(b->instance, "vkGetPhysicalDeviceFeatures2");
    gx_order_features order = { .sType = GX_ST_ORDER_FEATURES };
    gx_interlock_features il = { .sType = GX_ST_INTERLOCK_FEATURES };
    const char *order_ext =
        has_ext(b, "VK_EXT_rasterization_order_attachment_access")   ? "VK_EXT_rasterization_order_attachment_access"
        : has_ext(b, "VK_ARM_rasterization_order_attachment_access") ? "VK_ARM_rasterization_order_attachment_access"
                                                                     : NULL;
    bool il_ext = has_ext(b, "VK_EXT_fragment_shader_interlock");
    if (getf) {
        gx_features2 f2 = { .sType = GX_ST_FEATURES2 };
        void **tail = &f2.pNext;
        if (order_ext) {
            *tail = &order;
            tail = &order.pNext;
        }
        if (il_ext)
            *tail = &il;
        getf(b->phys, &f2);
    }
    bool stores = b->have[GX_FEATURE_FRAGMENT_STORES] != 0;
    bool fetch = order_ext && order.color && stores, interlock = il_ext && il.pixel && stores;
    const char *e = getenv("RELIFT_GC_PE");
    uint32_t want = !e || !*e                 ? 0
                    : !strcmp(e, "fetch")     ? RLFL_PE_FETCH
                    : !strcmp(e, "interlock") ? RLFL_PE_INTERLOCK
                    : !strcmp(e, "ordered")   ? RLFL_PE_ORDERED
                                              : 99;
    if (want == 99) {
        rl_log(RL_LOG_ERROR, "gc-gx", "RELIFT_GC_PE=%s is not fetch, interlock or ordered", e);
        return false;
    }
    if (!want)
        want = fetch ? RLFL_PE_FETCH : interlock ? RLFL_PE_INTERLOCK : RLFL_PE_ORDERED;
    if ((want == RLFL_PE_FETCH && !fetch) || (want == RLFL_PE_INTERLOCK && !interlock) ||
        (want == RLFL_PE_ORDERED && !stores)) {
        rl_log(RL_LOG_ERROR, "gc-gx", "the device cannot reach the EFB by %s",
               want == RLFL_PE_FETCH       ? "framebuffer fetch"
               : want == RLFL_PE_INTERLOCK ? "a pixel interlock"
                                           : "storage images");
        return false;
    }
    b->want[GX_FEATURE_FRAGMENT_STORES] = 1;
    if (want == RLFL_PE_FETCH) {
        if (!rl_vkdev_add_ext(b, order_ext))
            return false;
        rl_vkdev_chain(b, &g_order_on);
    } else {
        if (want == RLFL_PE_INTERLOCK) {
            if (!rl_vkdev_add_ext(b, "VK_EXT_fragment_shader_interlock"))
                return false;
            rl_vkdev_chain(b, &g_interlock_on);
        }
    }
    g_pe = want;
    g_restart_for_barriers = want == RLFL_PE_ORDERED && moltenvk_apple_gpu(b);
    return true;
}

static uint32_t chosen_samples(void)
{
    rl_settings_declare_runtime();
    uint32_t aa = rl_setting_enum("picture.aa");
    return aa >= RL_POST_AA_MSAA2X && aa <= RL_POST_AA_MSAA8X ? 2u << (aa - RL_POST_AA_MSAA2X) : 1;
}

static void require_target(bool gamecube)
{
    /* The opt-in Flipper programs are SPIR-V 1.5. Preserve the legacy device floor otherwise. */
    bool api12 = rl_setting_bool("gpu.gc_resident") || (gamecube && chosen_samples() > 1);
    uint32_t api = api12 ? RLVK_API_VERSION_1_2 : RLVK_API_VERSION_1_1;
    rl_vkdev_require("gc gx renderer", api, RLVK_QUEUE_GRAPHICS_BIT, gxvk_hook, NULL);
}

static void require_gc(void) { require_target(true); }
static void require_wii(void) { require_target(false); }

void rl_gxvk_require_for(bool gamecube)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, gamecube ? require_gc : require_wii);
}

uint32_t rl_gxvk_pe(const rl_gxvk *g)
{
    if (!g->ms)
        return g->pe;
    return g->pe == RLFL_PE_INTERLOCK ? RLFL_PE_COVERED_INTERLOCK : RLFL_PE_COVERED_ORDERED;
}

void rl_gxvk_require(void)
{
    rl_gxvk_require_for(true);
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
    if (!batch_ok(g))
        return false;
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
                                      .renderArea = { 0, 0, RL_GXVK_EFB_W, 3 * RL_GXVK_EFB_H } };
    g->f.vkCmdBeginRenderPass(g->cmd_draw, &rb, GXV_SUBPASS_CONTENTS_INLINE);
    g->pass_open = true;
    memset(g->touched, 0, sizeof g->touched);
}

static void pass_end(rl_gxvk *g)
{
    if (!g->pass_open)
        return;
    g->f.vkCmdEndRenderPass(g->cmd_draw);
    g->pass_open = false;
}

/* Fragment atomics stay in device-local memory. Snapshot the small block as part of a submit we already need,
 * so reading several halfwords never submits a second command buffer just to get the data. */
static void feedback_barrier(rl_gxvk *g, uint32_t stage, uint32_t access)
{
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GX_ACCESS_SHADER_WRITE | GXV_ACCESS_TRANSFER_WRITE,
                               .dstAccessMask = access };
    g->d->vkCmdPipelineBarrier(g->cmd_draw, GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_TRANSFER, stage, 0, 1, &mb, 0,
                               NULL, 0, NULL);
}

void rl_gxvk_feedback_write(rl_gxvk *g, uint32_t first, const uint32_t *words, uint32_t count)
{
    if (!words || !count || first >= RL_GXVK_FEEDBACK_WORDS || count > RL_GXVK_FEEDBACK_WORDS - first)
        return;
    pthread_mutex_lock(&g->lock);
    if (begin(g)) {
        pass_end(g);
        feedback_barrier(g, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE);
        g->f.vkCmdUpdateBuffer(g->cmd_draw, g->feedback.buffer, first * 4u, count * 4u, words);
        if (first < 4 && count == 2) {
            g->bbox_active = true;
            g->have_last_regs = false;
        }
        feedback_barrier(g, GXV_STAGE_FRAGMENT_SHADER, GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE);
        g->feedback_dirty = true;
    }
    pthread_mutex_unlock(&g->lock);
}

/** @brief Advance just the exhausted stream. An arena has either mapped buffers or descriptor pools. */
static bool arena_next(rl_gxvk *g, gx_arena *a)
{
    gx_block **slot = a->current ? &a->current->next : &a->first;
    if (!*slot) {
        gx_block *block = calloc(1, sizeof *block);
        if (!block)
            return false;
        const rlvk_dev *d = g->d;
        bool good;
        if (a == &g->sets) {
            int32_t efb_type =
                g->pe == RLFL_PE_FETCH ? GX_DESCRIPTOR_INPUT_ATTACHMENT : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            rlvk_descriptor_pool_size ps[3] = { { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * SETS },
                                                { RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS * RLFL_MAPS },
                                                { efb_type, SETS * 2 } };
            rlvk_descriptor_pool_create_info dpi = {
                .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS, .poolSizeCount = 3, .pPoolSizes = ps
            };
            good = ok(d->vkCreateDescriptorPool(d->device, &dpi, NULL, &block->pool), "vkCreateDescriptorPool");
        } else if (a == &g->vtx) {
            good = rl_vkdev_buf_make(d, &block->buf, VTX_BYTES, GXV_BUFFER_USAGE_VERTEX_BUFFER, true, false);
        } else if (a == &g->regs) {
            good = rl_vkdev_buf_make(d, &block->buf, REGS_BYTES, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, false);
        } else {
            good = rl_vkdev_buf_make(d, &block->buf, STAGE_BYTES, RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false);
        }
        if (!good) {
            rl_vkdev_buf_free(d, &block->buf);
            free(block);
            return false;
        }
        *slot = block;
    }
    a->current = *slot;
    a->used = 0;
    return true;
}

static void arena_flush(const rlvk_dev *d, const gx_arena *a)
{
    for (gx_block *b = a->first; b; b = b->next) {
        rl_vkdev_buf_flush(d, &b->buf);
        if (b == a->current)
            break;
    }
}

static void arena_free(const rlvk_dev *d, gx_arena *a)
{
    while (a->first) {
        gx_block *b = a->first;
        a->first = b->next;
        if (b->pool)
            d->vkDestroyDescriptorPool(d->device, b->pool, NULL);
        else
            rl_vkdev_buf_free(d, &b->buf);
        free(b);
    }
}

/* An unpublished plane may still be in use by its producer. Only an
 * explicitly retired plane can be reaped, never just any !view_live plane. */
static void reap_plane(rl_gxvk *g)
{
    if (!g->plane_retired || g->recording || !batch_ok(g))
        return;
    image_free(g, &g->plane.img, &g->plane.mem, &g->plane.view);
    g->plane_retired = false;
}

static void retire_plane(rl_gxvk *g)
{
    g->view_live = false;
    g->plane_retired = g->plane.img != 0;
    reap_plane(g);
}

static void refresh_plane_stamp(rl_gxvk *g)
{
    const rlfl_view_key_v1 *k = &g->view_key;
    if (g->view_live && (!g->mem.stamps ||
        rl_wstamp_arm(g->mem.stamps, RL_GC_MEM1_CACHED + k->address, k->byte_len) != k->generation))
        retire_plane(g);
}

/** @brief Submits the batch and waits for it; the arenas and pools are free again. */
static bool flush(rl_gxvk *g)
{
    if (!batch_ok(g))
        return false;
    if (!g->recording) {
        if (g->plane.img) {
            refresh_plane_stamp(g);
            reap_plane(g);
        }
        return true;
    }
    const rlvk_dev *d = g->d;
    pass_end(g);
    if (g->feedback_dirty) {
        feedback_barrier(g, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ);
        rlvk_buffer_copy copy = { .size = FEEDBACK_BYTES };
        d->vkCmdCopyBuffer(g->cmd_draw, g->feedback.buffer, g->feedback_host.buffer, 1, &copy);
        feedback_barrier(g, GXV_STAGE_HOST, GXV_ACCESS_HOST_READ);
    }
    rlvk_result result = d->vkEndCommandBuffer(g->cmd_up);
    if (result == RLVK_SUCCESS)
        result = d->vkEndCommandBuffer(g->cmd_draw);
    if (!ok(result, "vkEndCommandBuffer"))
        goto failed;
    arena_flush(d, &g->vtx);
    arena_flush(d, &g->regs);
    arena_flush(d, &g->stage);
    rlvk_handle cmds[2] = { g->cmd_up, g->cmd_draw };
    rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO,
                            .commandBufferCount = g->up_used ? 2 : 1,
                            .pCommandBuffers = g->up_used ? cmds : cmds + 1 };
    rl_vkdev_guest_queue_lock();
    result = rl_vkdev_lost() ? RLVK_ERROR_DEVICE_LOST :
             rl_vkdev_result(d->checked_QueueSubmit(d->guest_queue, 1, &si, g->fence));
    rl_vkdev_guest_queue_unlock();
    if (!ok(result, "vkQueueSubmit"))
        goto failed;
    g->stats.submits++;
    g->fence_pending = true;
    result = rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &g->fence, 1, UINT64_MAX));
    if (!ok(result, "vkWaitForFences"))
        goto failed;
    g->fence_pending = false;
    if (g->feedback_dirty) {
        result = rl_vkdev_read_begin(d, &g->feedback_host);
        if (!ok(result, "feedback readback"))
            goto failed;
        memcpy(g->feedback_cache, g->feedback_host.map, sizeof g->feedback_cache);
        rl_vkdev_read_end();
        g->feedback_dirty = false;
    }
    result = rl_vkdev_lost() ? RLVK_ERROR_DEVICE_LOST : d->vkResetFences(d->device, 1, &g->fence);
    if (!ok(result, "vkResetFences"))
        goto failed;
    result = d->vkResetCommandBuffer(g->cmd_up, 0);
    if (result == RLVK_SUCCESS)
        result = d->vkResetCommandBuffer(g->cmd_draw, 0);
    if (!ok(result, "vkResetCommandBuffer"))
        goto failed;
    for (gx_block *b = g->sets.first; b; b = b->next) {
        result = g->f.vkResetDescriptorPool(d->device, b->pool, 0);
        if (!ok(result, "vkResetDescriptorPool"))
            goto failed;
        if (b == g->sets.current)
            break;
    }
    g->sets.current = g->sets.first;
    g->vtx.current = g->vtx.first;
    g->regs.current = g->regs.first;
    g->stage.current = g->stage.first;
    g->recording = g->up_used = g->have_last_regs = false;
    g->vtx.used = g->regs.used = g->stage.used = 0;
    g->sets.used = 0;
    g->batch++;
    if (g->plane.img) {
        refresh_plane_stamp(g);
        reap_plane(g);
    }
    return true;

failed:
    /* Same-batch draws may have used the provisional token. Neither its
     * contents nor other recorded layout/state changes can be relied on.
     * Do not advance the batch, reset its objects, or reuse any storage. */
    g->batch_error = result;
    g->recording = false;
    retire_plane(g);
    return false;
}

/* Cached reads never borrow a mapping, even when no flush is necessary. */
static const uint32_t *feedback_words(rl_gxvk *g, bool sync)
{
    if (sync && g->feedback_dirty && !flush(g))
        return NULL;
    return batch_ok(g) ? g->feedback_cache : NULL;
}

uint32_t rl_gxvk_feedback_read(rl_gxvk *g, uint32_t index)
{
    pthread_mutex_lock(&g->lock);
    const uint32_t *words = index < RL_GXVK_FEEDBACK_WORDS ? feedback_words(g, true) : NULL;
    uint32_t value = words ? words[index] : 0;
    pthread_mutex_unlock(&g->lock);
    return value;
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
    size_t off = (g->stage.used + 15) & ~(size_t)15;
    memcpy((uint8_t *)g->stage.current->buf.map + off, rgba, n);
    g->stage.used = off + n;
    barrier_levels(g, g->cmd_up, t->img, RLVK_IMAGE_ASPECT_COLOR_BIT, t->levels, RLVK_IMAGE_LAYOUT_UNDEFINED,
                   GXV_LAYOUT_TRANSFER_DST, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE);
    size_t at = off;
    for (uint32_t l = 0; l < t->levels; l++) {
        uint32_t lw = t->w >> l ? t->w >> l : 1, lh = t->h >> l ? t->h >> l : 1;
        rlvk_buffer_image_copy c = { .bufferOffset = at,
                                     .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 },
                                     .imageExtent = { lw, lh, 1 } };
        g->d->vkCmdCopyBufferToImage(g->cmd_up, g->stage.current->buf.buffer, t->img, GXV_LAYOUT_TRANSFER_DST, 1, &c);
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
    if (g->stage.used + bytes + 16 > STAGE_BYTES && !arena_next(g, &g->stage))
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

/** @brief The state a pipeline bakes: the primitive only (the pixel engine runs in the fragment program). */
static uint32_t draw_state(const rlfl_draw *d) { return ((uint32_t)d->prim & 3) << 23; }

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
    static const uint32_t loc_off[13] = { 0, 3, 6, 10, 14, 16, 18, 20, 22, 24, 26, 28, TRI_INDEX };
    static const uint32_t loc_size[13] = { 3, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1 };
    static const int32_t fmt[5] = { 0, GXV_FORMAT_R32_SFLOAT, GXV_FORMAT_R32G32_SFLOAT, GXV_FORMAT_R32G32B32_SFLOAT,
                                    GXV_FORMAT_R32G32B32A32_SFLOAT };
    static const int32_t topo[3] = { GXV_TOPOLOGY_TRIANGLE_LIST, GXV_TOPOLOGY_LINE_LIST, GXV_TOPOLOGY_POINT_LIST };
    const rlvk_dev *d = g->d;
    rlvk_handle vs = shader(g, dr->vert, dr->vert_words), fs = shader(g, dr->frag, dr->frag_words), p = 0;
    if (vs && fs) {
        gxv_stage st[2] = {
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_VERTEX, .module = vs,
              .pName = "main" },
            { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = GXV_SHADER_STAGE_FRAGMENT, .module = fs,
              .pName = "main" },
        };
        typedef struct { uint32_t id, offset; size_t size; } spec_entry;
        const spec_entry entries[] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 } };
        static const uint32_t locations[][2] = { { 0x4c, 0x4c }, { 0xa2e6, 0xea62 }, { 0xfb135d79, 0x1f7d39b5 } };
        uint32_t values[3];
        struct { uint32_t count; const spec_entry *entries; size_t size; const void *data; } spec = {
            3, entries, sizeof values, values,
        };
        if (g->samples > 1) {
            unsigned i = g->samples == 2 ? 0 : g->samples == 4 ? 1 : 2;
            values[0] = locations[i][0];
            values[1] = locations[i][1];
            values[2] = g->samples;
            st[1].pSpecializationInfo = &spec;
        }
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
        /* The front end culled and clipped; every triangle it hands over is drawn. / */
        gxv_rasterization_state rs = { .sType = GXV_ST_PIPELINE_RASTERIZATION_STATE,
                                       .cullMode = GXV_CULL_NONE,
                                       .frontFace = GXV_FRONT_FACE_CLOCKWISE,
                                       .lineWidth = 1.0f };
        gxv_multisample_state ms = { .sType = GXV_ST_PIPELINE_MULTISAMPLE_STATE, .rasterizationSamples = g->samples };
        /* Framebuffer fetch writes the EFB's two words as colour attachments, unblended, in rasterization order. */
        gxv_blend_attachment ba[2] = { { .colorWriteMask = 0xF }, { .colorWriteMask = 0xF } };
        bool fetch = g->pe == RLFL_PE_FETCH;
        gxv_color_blend_state cb = { .sType = GXV_ST_PIPELINE_COLOR_BLEND_STATE,
                                     .flags = fetch ? GX_BLEND_ORDER : 0,
                                     .attachmentCount = fetch ? 2 : 0,
                                     .pAttachments = ba };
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

/** @brief The 8x8 tiles triangle v (three vertices of RLFL_VERTEX_FLOATS floats, clip positions with w 1) may cover
 * under the draw's viewport, one pixel of margin: true when one is marked already; marks them all unless only asked
 * (test). Setup's draws put EFB pixels over 2048 under a viewport of -2048..2048 on both axes, y negated. */
static bool ordered_mark(rl_gxvk *g, const rlfl_draw *dr, const float *v, bool test)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int k = 0; k < 3; k++) {
        /* Clip y points up: the viewport's top edge is vp_y + vp_h. */
        float x = dr->vp_x + (v[k * RLFL_VERTEX_FLOATS] + 1.0f) * 0.5f * dr->vp_w;
        float y = dr->vp_y + (1.0f - v[k * RLFL_VERTEX_FLOATS + 1]) * 0.5f * dr->vp_h;
        x0 = x < x0 ? x : x0;
        x1 = x > x1 ? x : x1;
        y0 = y < y0 ? y : y0;
        y1 = y > y1 ? y : y1;
    }
    /* Whole pixels with the margin, kept to the EFB before any conversion; NaN bounds fail every comparison. */
    if (!(x1 + 2.0f >= 0.0f && y1 + 2.0f >= 0.0f && x0 - 1.0f < (float)RL_GXVK_EFB_W &&
          y0 - 1.0f < (float)RL_GXVK_EFB_H))
        return false;
    int tx0 = x0 - 1.0f <= 0.0f ? 0 : (int)(x0 - 1.0f) / 8;
    int ty0 = y0 - 1.0f <= 0.0f ? 0 : (int)(y0 - 1.0f) / 8;
    int tx1 = (x1 + 2.0f >= (float)(RL_GXVK_EFB_W - 1) ? RL_GXVK_EFB_W - 1 : (int)(x1 + 2.0f)) / 8;
    int ty1 = (y1 + 2.0f >= (float)(RL_GXVK_EFB_H - 1) ? RL_GXVK_EFB_H - 1 : (int)(y1 + 2.0f)) / 8;
    bool hit = false;
    for (int ty = ty0; ty <= ty1; ty++)
        for (int tx = tx0; tx <= tx1; tx++) {
            int bitno = ty * (RL_GXVK_EFB_W / 8) + tx;
            uint8_t m = (uint8_t)(1u << (bitno & 7));
            hit |= (g->touched[bitno >> 3] & m) != 0;
            if (!test)
                g->touched[bitno >> 3] |= m;
        }
    return hit;
}

/** @brief Waits for the fragment work recorded so far before the next: a by-region self-dependency, or where that
 * orders nothing (g_restart_for_barriers), the end of the render pass and a new one. */
static void ordered_barrier(rl_gxvk *g)
{
    g->stats.barriers++;
    if (g_restart_for_barriers) {
        pass_end(g);
        pass_begin(g);
        return;
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GX_ACCESS_SHADER_WRITE,
                               .dstAccessMask = GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE };
    g->d->vkCmdPipelineBarrier(g->cmd_draw, GXV_STAGE_FRAGMENT_SHADER, GXV_STAGE_FRAGMENT_SHADER, GX_BY_REGION, 1, &mb,
                               0, NULL, 0, NULL);
    memset(g->touched, 0, sizeof g->touched);
}

static void dropped(rl_gxvk *g, const rlfl_draw *dr, const char *reason)
{
    g->stats.dropped++;
    rl_log(RL_LOG_ERROR, "gc-gx", "draw %016" PRIx64 " dropped: %s", dr->key, reason);
}

static void draw_format(rl_gxvk *g, uint32_t gen_mode, uint32_t pe_control)
{
    g->fmt = pe_control & 7;
    g->zfmt = (pe_control >> 3) & 7;
    g->aa = g->fmt == 2 && (gen_mode & (1u << 9));
}

void rl_gxvk_empty(void *user, uint32_t gen_mode, uint32_t pe_control)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    draw_format(g, gen_mode, pe_control);
    if ((gen_mode & (1u << 9)) || g->fmt > 1)
        veto_msaa(g);
    pthread_mutex_unlock(&g->lock);
}

/** @brief Upload a consecutive range of set-up triangles. Only the fixed register prefix is shared. */
static void draw_part(rl_gxvk *g, const rlfl_draw *dr, size_t record_offset, unsigned resident)
{
    const rlvk_dev *d = g->d;
    draw_format(g, bp(dr, 0), bp(dr, 0x43));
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
    rlvk_descriptor_image_info img[RLFL_MAPS];
    for (int i = 0; i < RLFL_MAPS; i++) {
        const rlfl_map *m = &dr->maps[i];
        gx_tex *t = (resident & (1u << i)) ? &g->plane : m->used ? tex_get(g, m) : &g->dummy;
        rlvk_handle s = m->used ? sampler(g, m) : g->samplers[0];
        if (!t || !s) {
            dropped(g, dr, !t ? "texture upload" : "sampler creation");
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
    /* CPU vertex setup already consumed XF matrix memory. Keep descriptor
     * offsets stable but compare and upload only the shader-visible suffix.
     * Short synthetic buffers have no such layout. */
    size_t skip = dr->regs_words >= REG_PREFIX ? 0x1000u : 0;
    size_t live = rbytes - skip * 4;
    bool reuse = !record_offset && g->have_last_regs && g->last_regs_words == dr->regs_words &&
                 !memcmp(g->last_regs, dr->regs + skip, live);
    size_t roff = (g->regs.used + REGS_ALIGN - 1) & ~(size_t)(REGS_ALIGN - 1);
    if ((g->vtx.used + vbytes > VTX_BYTES && !arena_next(g, &g->vtx)) ||
        (g->sets.used == SETS && !arena_next(g, &g->sets))) {
        dropped(g, dr, "draw arena growth");
        return;
    }
    if (!reuse && roff + rbytes > REGS_BYTES) {
        if (!arena_next(g, &g->regs)) {
            dropped(g, dr, "register arena growth");
            return;
        }
        g->have_last_regs = false;
        roff = 0;
    }
    if (!begin(g)) {
        dropped(g, dr, "batch start");
        return;
    }
    if (!reuse) {
        if (g->last_regs_cap < live) {
            uint32_t *n = realloc(g->last_regs, live);
            if (!n) {
                dropped(g, dr, "register allocation");
                return;
            }
            g->last_regs = n;
            g->last_regs_cap = live;
        }
        if (record_offset) {
            size_t prefix = REG_PREFIX - skip;
            memcpy(g->last_regs, dr->regs + skip, prefix * 4);
            memcpy(g->last_regs + prefix, dr->regs + REG_PREFIX + record_offset, live - prefix * 4);
        } else {
            memcpy(g->last_regs, dr->regs + skip, live);
        }
        memcpy((uint8_t *)g->regs.current->buf.map + roff + skip * 4, g->last_regs, live);
        /* BP payloads are 24 bits. Carry the host tracking latch in the unused high byte
         * of the uploaded copy only, never in the cache compared against the next draw. */
        if (g->bbox_active && dr->regs_words > 0x1155)
            ((uint32_t *)((uint8_t *)g->regs.current->buf.map + roff))[0x1155] = dr->regs[0x1155] | (1u << 24);
        g->stats.regs_uploads++;
        g->regs.used = roff + rbytes;
        g->last_regs_off = roff;
        g->last_regs_words = dr->regs_words;
        g->have_last_regs = true;
    }
    size_t voff = g->vtx.used;
    float *vertices = (float *)((uint8_t *)g->vtx.current->buf.map + voff);
    memcpy(vertices, dr->vertices, vbytes);
    if (record_offset) {
        for (uint32_t i = 0; i < dr->vertex_count; i++)
            vertices[i * RLFL_VERTEX_FLOATS + TRI_INDEX] = (float)(i / 3);
    }
    g->vtx.used += vbytes;

    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info ai = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = g->sets.current->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &g->dsl };
    if (!ok(d->vkAllocateDescriptorSets(d->device, &ai, &set), "vkAllocateDescriptorSets")) {
        dropped(g, dr, "descriptor allocation");
        return;
    }
    g->sets.used++;
    rlvk_descriptor_buffer_info bi = { g->regs.current->buf.buffer, g->last_regs_off, rbytes };
    rlvk_descriptor_image_info efb[2] = { { 0, g->efb_view[0], RLVK_IMAGE_LAYOUT_GENERAL },
                                          { 0, g->efb_view[1], RLVK_IMAGE_LAYOUT_GENERAL } };
    int32_t efb_type = g->pe == RLFL_PE_FETCH ? GX_DESCRIPTOR_INPUT_ATTACHMENT : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    rlvk_write_descriptor_set w[4 + RLFL_MAPS];
    w[0] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                                        .descriptorCount = 1, .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        .pBufferInfo = &bi };
    for (uint32_t i = 0; i < RLFL_MAPS; i++)
        w[1 + i] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set,
                                                .dstBinding = 1 + i, .descriptorCount = 1,
                                                .descriptorType = RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                .pImageInfo = &img[i] };
    for (uint32_t k = 0; k < 2; k++)
        w[1 + RLFL_MAPS + k] = (rlvk_write_descriptor_set) { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                                             .dstSet = set,
                                                             .dstBinding = EFB_BINDING + k,
                                                             .descriptorCount = 1,
                                                             .descriptorType = efb_type,
                                                             .pImageInfo = &efb[k] };
    rlvk_descriptor_buffer_info feedback = { g->feedback.buffer, 0, FEEDBACK_BYTES };
    w[FEEDBACK_BINDING] = (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = set,
                                                       .dstBinding = FEEDBACK_BINDING, .descriptorCount = 1,
                                                       .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                       .pBufferInfo = &feedback };
    g->feedback_dirty = true;
    d->vkUpdateDescriptorSets(d->device, 4 + RLFL_MAPS, w, 0, NULL);

    pass_begin(g);
    rlvk_handle cmd = g->cmd_draw;
    d->vkCmdBindPipeline(cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, p);
    d->vkCmdBindDescriptorSets(cmd, GXV_PIPELINE_BIND_POINT_GRAPHICS, g->layout, 0, 1, &set, 0, NULL);
    rlvk_size vo = voff;
    g->f.vkCmdBindVertexBuffers(cmd, 0, 1, &g->vtx.current->buf.buffer, &vo);
    /* Clip y points up: the viewport has negative height.
     * Each of the three planes uses a separate viewport. Four passes per plane let every pixel of a 2x2
     * quad use its own sample pattern. The fragment program rejects the other three parities. */
    for (uint32_t k = 0; k < (g->aa ? 12u : 1u); k++) {
        uint32_t pass = g->aa ? k + 1 : 0;
        gxv_viewport vp = { dr->vp_x, dr->vp_y + dr->vp_h, dr->vp_w, -dr->vp_h, 0.0f, 1.0f };
        gxv_rect2d sc = { sx0, sy0, (uint32_t)(sx1 - sx0), (uint32_t)(sy1 - sy0) };
        if (g->aa) {
            uint32_t sample = k / 4;
            uint32_t pos = bp(dr, 1 + (k & 3)) >> (sample * 8);
            /* Undo setup's 1/16 offset, then move the twelfths-of-a-pixel sample to the host centre. */
            vp.x += 0.5625f - (float)(pos & 15) / 12.0f;
            vp.y += 0.5625f - (float)((pos >> 4) & 15) / 12.0f + (float)(sample * RL_GXVK_EFB_H);
            sc.y += (int32_t)(sample * RL_GXVK_EFB_H);
        }
        g->f.vkCmdSetViewport(cmd, 0, 1, &vp);
        g->f.vkCmdSetScissor(cmd, 0, 1, &sc);
        if (g->pe != RLFL_PE_ORDERED) {
            g->f.vkCmdDraw(cmd, dr->vertex_count, 1, 0, pass);
        } else {
            /* Storage images without an interlock: a triangle whose pixels may meet those of one drawn since the last
             * barrier waits for it behind a by-region barrier; triangles apart from each other share a draw. */
            uint32_t first = 0, n = dr->vertex_count / 3;
            for (uint32_t t = 0; t < n; t++) {
                if (!ordered_mark(g, dr, dr->vertices + (size_t)t * 3 * RLFL_VERTEX_FLOATS, false))
                    continue;
                if (t > first)
                    g->f.vkCmdDraw(cmd, (t - first) * 3, 1, first * 3, pass);
                ordered_barrier(g);
                ordered_mark(g, dr, dr->vertices + (size_t)t * 3 * RLFL_VERTEX_FLOATS, false);
                first = t;
            }
            if (n > first)
                g->f.vkCmdDraw(cmd, (n - first) * 3, 1, first * 3, pass);
        }
    }
    g->stats.draws++;
}

/** @brief Split only after clipping and primitive expansion. Each part fits a fresh block; the texture pointers
 * remain borrowed for this entire call. */
static void draw_locked(rl_gxvk *g, const rlfl_draw *dr, unsigned resident)
{
    if (!batch_ok(g))
        return;
    if (dr->vertex_count <= VTX_BYTES / VTX_STRIDE && dr->regs_words <= REGS_BYTES / 4) {
        draw_part(g, dr, 0, resident);
        return;
    }
    uint32_t triangles = dr->vertex_count / 3;
    if (!triangles || dr->vertex_count % 3 || !dr->vertices || !dr->regs || dr->regs_words < REG_PREFIX ||
        (dr->regs_words - REG_PREFIX) % triangles) {
        dropped(g, dr, "invalid triangle records");
        return;
    }
    uint32_t words = (dr->regs_words - REG_PREFIX) / triangles;
    uint32_t limit = VTX_BYTES / (3 * VTX_STRIDE);
    if (words && (REGS_BYTES / 4 - REG_PREFIX) / words < limit)
        limit = (REGS_BYTES / 4 - REG_PREFIX) / words;
    if (!limit) {
        dropped(g, dr, "one triangle exceeds the register arena");
        return;
    }
    rlfl_draw part = *dr;
    for (uint32_t first = 0; first < triangles;) {
        uint32_t n = triangles - first < limit ? triangles - first : limit;
        part.vertices = dr->vertices + (size_t)first * 3 * RLFL_VERTEX_FLOATS;
        part.vertex_count = 3 * n;
        part.regs_words = REG_PREFIX + n * words;
        uint64_t before = g->stats.dropped;
        draw_part(g, &part, (size_t)first * words, resident);
        if (g->stats.dropped != before)
            break;
        first += n;
    }
}

static void draw_with_msaa(rl_gxvk *g, const rlfl_draw *dr, unsigned resident)
{
    uint64_t dropped_before = g->stats.dropped;
    draw_locked(g, dr, resident);
    if (!g->ms || g->ms_failed || g->veto)
        return;
    if (resident || (bp(dr, 0) & (1u << 9)) || (bp(dr, 0x43) & 7) > 1 ||
        g->stats.dropped != dropped_before || !batch_ok(g)) {
        veto_msaa(g);
        return;
    }
    rl_gxvk *ms = g->ms;
    dropped_before = ms->stats.dropped;
    draw_locked(ms, dr, 0);
    if (ms->stats.dropped != dropped_before || !batch_ok(ms))
        veto_msaa(g);
}

void rl_gxvk_draw(void *user, const rlfl_draw *dr)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    draw_with_msaa(g, dr, 0);
    pthread_mutex_unlock(&g->lock);
}

/* One independently owned, preconverted RGBA8 plane. Publication, queries,
 * preflight and binding revocation serialize with ordinary renderer work. */
static bool recycle_plane(rl_gxvk *g)
{
    retire_plane(g);
    /* Replacement must not rewrite a descriptor still in the batch. */
    return batch_ok(g) && (!g->plane_retired || flush(g));
}

bool rl_gxvk_publish(rl_gxvk *g, const rlfl_view_key_v1 *k, const uint8_t *rgba)
{
    pthread_mutex_lock(&g->lock);
    retire_plane(g);
    bool good = false;
    if (!k || !rgba || !g->mem.bytes || !g->mem.stamps || g->view_serial == UINT64_MAX ||
        k->format != 4 || !k->width || !k->height || k->width > RL_GXVK_EFB_W || k->height > RL_GXVK_EFB_H ||
        ((k->width | k->height) & 3) || k->stride != 8 * k->width || k->byte_len != 2 * k->width * k->height ||
        (k->address & 31) || k->address > RL_GC_MEM1_SIZE - k->byte_len ||
        k->address > g->mem.size || k->byte_len > g->mem.size - k->address ||
        rl_wstamp_arm(g->mem.stamps, RL_GC_MEM1_CACHED + k->address, k->byte_len) != k->generation)
        goto out;
    gx_tex *t = &g->plane;
    if (!recycle_plane(g))
        goto out;
    *t = (gx_tex){ .w = k->width, .h = k->height, .levels = 1 };
    if ((g->stage.used + 2 * k->byte_len + 16 > STAGE_BYTES && !arena_next(g, &g->stage)) || !begin(g) ||
        !image_make(g, t->w, t->h, RLVK_FORMAT_R8G8B8A8_UNORM,
                    RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT,
                    RLVK_IMAGE_ASPECT_COLOR_BIT, &t->img, &t->mem, &t->view)) {
        image_free(g, &t->img, &t->mem, &t->view);
        goto out;
    }
    tex_upload(g, t, rgba);
    g->view_key = *k;
    ++g->view_serial;
    g->view_live = good = true;
out:
    pthread_mutex_unlock(&g->lock);
    return good;
}

static uint64_t view_query(void *user, const rlfl_view_key_v1 *k)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    /* Observe retirement even when the frontend already supplied a newer
     * generation (or is now asking about a different texture). */
    refresh_plane_stamp(g);
    const rlfl_view_key_v1 *s = &g->view_key;
    bool hit = g->view_live && k->binding_epoch == s->binding_epoch && k->address == s->address && k->byte_len == s->byte_len && k->stride == s->stride &&
               k->width == s->width && k->height == s->height && k->format == s->format &&
               k->generation == s->generation;
    uint64_t token = hit ? g->view_serial : 0;
    pthread_mutex_unlock(&g->lock);
    return token;
}

static int view_draw(void *user, const rlfl_draw_v1 *d)
{
    rl_gxvk *g = user;
    rlfl_draw r = { .key = d->key, .vert = d->vert, .vert_words = d->vert_words, .frag = d->frag,
                    .frag_words = d->frag_words, .prim = d->prim, .vertices = d->vertices,
                    .vertex_count = d->vertex_count, .regs = d->regs, .regs_words = d->regs_words,
                    .vp_x = d->viewport[0], .vp_y = d->viewport[1], .vp_w = d->viewport[2],
                    .vp_h = d->viewport[3], .vp_near = d->viewport[4], .vp_far = d->viewport[5] };
    memcpy(r.scissor, d->scissor, sizeof r.scissor);
    unsigned resident = 0;
    pthread_mutex_lock(&g->lock);
    refresh_plane_stamp(g);
    for (unsigned i = 0; i < RLFL_MAPS; ++i) {
        const rlfl_map_v1 *m = &d->maps[i];
        if (!m->kind && !m->token)
            continue;
        if (m->kind == RLFL_MAP_RESIDENT_IMAGE && m->token && m->token == g->view_serial &&
            !m->id && !m->rgba && m->levels == 1 && m->width == g->view_key.width &&
            m->height == g->view_key.height && g->view_live && d->binding_epoch == g->view_key.binding_epoch) {
            resident |= 1u << i;
        } else if (m->kind != RLFL_MAP_CPU_RGBA || !m->rgba || m->token) {
            pthread_mutex_unlock(&g->lock);
            return RLFL_DRAW_NEED_CPU;
        }
        r.maps[i] = (rlfl_map){ .used = 1, .id = m->id, .width = m->width, .height = m->height,
                                .rgba = m->rgba, .wrap_s = m->wrap_s, .wrap_t = m->wrap_t,
                                .mag_linear = m->mag_linear, .min_linear = m->min_linear, .levels = m->levels };
    }
    draw_with_msaa(g, &r, resident);
    pthread_mutex_unlock(&g->lock);
    return RLFL_DRAW_OK;
}

rlfl_texture_views_v1 rl_gxvk_views(rl_gxvk *g)
{
    return (rlfl_texture_views_v1){ RLFL_TEXTURE_VIEWS_V1, sizeof(rlfl_texture_views_v1), g, view_query, view_draw };
}

void rl_gxvk_copy_epoch(rl_gxvk *g, uint64_t epoch)
{
    pthread_mutex_lock(&g->lock);
    retire_plane(g);
    g->copy_epoch = epoch;
    pthread_mutex_unlock(&g->lock);
}

/* ---- copies ---- */

/* Guest stores may fault, resolve an older snapshot and enter Vulkan. Never
 * perform them under a device reader. Replay even overlapping rows in order. */
static bool stage_copy(rl_gxvk *g, const rlvk_buf *buf, const gx_source *src, gx_memory mem, gx_rows *rows)
{
    if (rl_vkdev_read_begin(g->d, buf) != RLVK_SUCCESS)
        return false;
    rows->used = 0;
    rows->failed = false;
    mem.stage = rows;
    if (src->copy->to_texture)
        gx_texture_copy(mem, src);
    else
        gx_display_copy(mem, src);
    rl_vkdev_read_end();
    mem.stage = NULL;
    if (rows->failed)
        return false;
    uint64_t addr = src->copy->dest;
    for (size_t i = 0; i < rows->used; i += rows->width, addr += src->copy->stride) {
        bool stored = gx_store(mem, addr, rows->data + i, rows->width);
#if defined(__linux__)
        if (stored && g->retry.collecting) {
            if (addr >= RL_GC_MEM1_SIZE || rows->width > RL_GC_MEM1_SIZE - addr) {
                g->retry.unknown = true;
            } else {
                if (!g->retry.end || addr < g->retry.first)
                    g->retry.first = (uint32_t)addr;
                if (addr + rows->width > g->retry.end)
                    g->retry.end = (uint32_t)(addr + rows->width);
            }
        }
#else
        (void)stored;
#endif
    }
    return true;
}

#if defined(__linux__)
/* The single MEM1 owner lends the renderer to this thread while blocked
 * in a fault. Never enter Vulkan or reacquire the renderer lock from the
 * fault handler. Eventfd read/write and pointer handoff are signal safe. */
static void rendezvous(int fd, bool send)
{
    uint64_t word = 1;
    ssize_t n;
    do {
        n = send ? write(fd, &word, sizeof word) : read(fd, &word, sizeof word);
    } while (n < 0 && errno == EINTR);
    if (n != sizeof word) {
        static const char failure[] = "relift: GameCube copy rendezvous failed\n";
        /* land_copy also calls here from a synchronous memory fault. */
        rl_fault_fatal(RL_EXIT_SOFTWARE, failure, sizeof failure - 1);
    }
}

extern int rlfl_set_texture_views_v1(rlfl *, const rlfl_texture_views_v1 *) __attribute__((weak));
extern int rlfl_set_retry_landing_v1(rlfl *, rlfl_retry_landing_v1) __attribute__((weak));

static uint64_t retry_query(void *user, const rlfl_view_key_v1 *key)
{
    rl_gxvk *g = user;
    return g->views.query(g->views.user, key);
}

static int retry_draw(void *user, const rlfl_draw_v1 *draw)
{
    rl_gxvk *g = user;
    memset(&g->retry, 0, sizeof g->retry);
    g->retry.collecting = g->deferred_only;
    int status = g->views.draw(g->views.user, draw);
    g->retry.collecting = false;
    if (status != RLFL_DRAW_NEED_CPU)
        g->retry.end = 0;
    return status;
}

static uint32_t retry_landing(void *user, uint32_t *address)
{
    rl_gxvk *g = user;
    uint32_t end = g->retry.end;
    g->retry.end = 0;
    if (g->retry.unknown || !end)
        return 0;
    *address = g->retry.first;
    return end - g->retry.first;
}

int rl_gxvk_bind_views(rl_gxvk *g, rlfl *fl, const rlfl_texture_views_v1 *v, bool deferred_only)
{
    if (!g || !fl || !v || v->version != RLFL_TEXTURE_VIEWS_V1 || v->size != sizeof *v ||
        !v->draw || !v->query || !rlfl_set_texture_views_v1)
        return -1;
    rlfl_texture_views_v1 cfg = {RLFL_TEXTURE_VIEWS_V1, sizeof cfg, g, retry_query, retry_draw};
    if (rlfl_set_texture_views_v1(fl, &cfg))
        return -1;
    g->views = *v;
    g->deferred_only = rlfl_set_retry_landing_v1 && !rlfl_set_retry_landing_v1(fl, retry_landing) && deferred_only;
    return 0;
}

static void *copy_worker(void *arg)
{
    rl_gxvk *g = arg;
    for (;;) {
        rendezvous(g->request, false);
        gx_snapshot *s = __atomic_load_n(&g->job, __ATOMIC_ACQUIRE);
        if (!s)
            return NULL;
        if (!g->discard_copies) {
            gx_memory mem = g->mem;
            mem.stamps = NULL; /* Already resolving this stamped range. */
            if ((s->batch == g->batch && !flush(g)) || !stage_copy(g, &s->buf, &s->src, mem, &g->worker_rows)) {
                rl_stop("gc-gx", "Cannot resolve a deferred EFB copy into guest RAM");
            }
        }
        s->pending = false;
        __atomic_store_n(&g->job, NULL, __ATOMIC_RELEASE);
        rendezvous(g->reply, true);
    }
}

static void land_copy(void *arg)
{
    int saved = errno;
    gx_snapshot *s = arg;
    rl_gxvk *g = s->owner;
    __atomic_store_n(&g->job, s, __ATOMIC_RELEASE);
    rendezvous(g->request, true);
    rendezvous(g->reply, false);
    if (__atomic_load_n(&g->job, __ATOMIC_ACQUIRE)) {
        static const char msg[] = "relift: GameCube copy worker did not publish the copy\n";
        rl_signal_stop(msg, sizeof msg - 1);
    }
    errno = saved;
}

static bool start_copies(rl_gxvk *g)
{
    if (g->worker_live)
        return true;
    g->request = eventfd(0, EFD_CLOEXEC);
    if (g->request < 0)
        return false;
    g->reply = eventfd(0, EFD_CLOEXEC);
    if (g->reply >= 0 && !pthread_create(&g->worker, NULL, copy_worker, g)) {
        g->worker_live = true;
        return true;
    }
    if (g->reply >= 0)
        close(g->reply);
    close(g->request);
    return false;
}

static void finish_copies(rl_gxvk *g)
{
    if (g->worker_live) {
        /* At teardown/rebind remove the tracker callbacks even for a failed
         * batch, without touching readback memory whose contents are unknown. */
        g->discard_copies = !batch_ok(g);
        rl_wstamp_resolve(g->mem.stamps, RL_GC_MEM1_CACHED, g->mem.size);
        rendezvous(g->request, true);
        pthread_join(g->worker, NULL);
        close(g->request);
        close(g->reply);
        g->worker_live = false;
    }
    if (g->fence_pending)
        return;
    while (g->snapshots) {
        gx_snapshot *s = g->snapshots;
        g->snapshots = s->next;
        rl_vkdev_buf_free(g->d, &s->buf);
        free(s);
    }
}

/* A tight copy occupies a single interval. Keep stride gaps, clipped
 * destinations and multisampling on the synchronous path. */
static gx_snapshot *reserve_copy(rl_gxvk *g, const rlfl_copy *c, const gxv_rect2d *r, unsigned top, unsigned bottom)
{
    if (!g->mem.stamps || !c->to_texture || c->format > 12 || g->aa)
        return NULL;
    unsigned f = c->format, scale = c->half_scale ? 2 : 1;
    unsigned tw = (f < 3 || (f >= 7 && f <= 10) ? 8 : 4) * scale;
    unsigned th = (f == 0 ? 8 : 4) * scale;
    unsigned row = ((r->width - 1) / tw + 1) * (f == 6 ? 64 : 32);
    size_t span = (size_t)row * ((r->height - 1) / th + 1);
    if (row != c->stride || c->dest > g->mem.size || span > g->mem.size - c->dest || !start_copies(g))
        return NULL;
    /* An overlapping predecessor may submit/reset the current batch. */
    rl_wstamp_resolve(g->mem.stamps, RL_GC_MEM1_CACHED + c->dest, span);
    size_t bytes = (size_t)r->width * (r->height + top + bottom) * 4;
    gx_snapshot *s = g->snapshots;
    unsigned count = 0;
    while (s && s->pending) {
        ++count;
        s = s->next;
    }
    if (!s) {
        if (count >= SNAPSHOT_SLOTS)
            return NULL;
        s = calloc(1, sizeof *s);
        if (!s)
            return NULL;
        s->next = g->snapshots;
        g->snapshots = s;
        s->owner = g;
    }
    if (s->buf.size < bytes) {
        /* This slot is no longer pending; its GPU copy has retired. */
        rl_vkdev_buf_free(g->d, &s->buf);
        if (!rl_vkdev_buf_make(g->d, &s->buf, bytes, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true)) {
            rl_vkdev_buf_free(g->d, &s->buf);
            return NULL;
        }
    }
    s->copy = *c;
    s->src = (gx_source){s->buf.map, r->width, r->height, top, bottom, &s->copy};
    s->span = span;
    s->batch = g->batch;
    return s;
}
#endif



void rl_gxvk_set_mem1(rl_gxvk *g, uint8_t *bytes, size_t size, rl_wstamp *stamps)
{
    pthread_mutex_lock(&g->lock);
#if defined(__linux__)
    finish_copies(g);
#endif
    retire_plane(g);
    g->copy_epoch = 0;
    g->mem = (gx_memory){ bytes, size, stamps, g->mem.mem2, g->mem.mem2_size, NULL };
    pthread_mutex_unlock(&g->lock);
}

void rl_gxvk_set_mem2(rl_gxvk *g, uint8_t *bytes, size_t size)
{
    pthread_mutex_lock(&g->lock);
#if defined(__linux__)
    finish_copies(g);
#endif
    retire_plane(g);
    g->copy_epoch = 0;
    g->mem.mem2 = bytes;
    g->mem.mem2_size = bytes ? size : 0;
    pthread_mutex_unlock(&g->lock);
}

/** @brief Every EFB write so far (fragment programs, colour attachments, clears) before what the stages in dst do. */
static void efb_barrier(rl_gxvk *g, uint32_t dst_stage, uint32_t dst_access)
{
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GX_ACCESS_SHADER_WRITE | GXV_ACCESS_COLOR_ATTACHMENT_WRITE |
                                                GXV_ACCESS_TRANSFER_WRITE,
                               .dstAccessMask = dst_access };
    g->d->vkCmdPipelineBarrier(g->cmd_draw,
                               GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GX_STAGE_COMPUTE |
                                   GXV_STAGE_TRANSFER,
                               dst_stage, 0, 1, &mb, 0, NULL, 0, NULL);
}

/** @brief Records the copy of EFB rectangle r's colour words, and depth words when want_depth, into the readback buffer
 * (colour from offset 0, depth after a whole EFB of colour). */
static void record_readback_from(rl_gxvk *g, const gxv_rect2d *r, bool want_depth,
                                 rlvk_handle color, uint32_t color_x)
{
    const rlvk_dev *d = g->d;
    rlvk_handle cmd = g->cmd_draw;
    pass_end(g);
    efb_barrier(g, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ);
    rlvk_buffer_image_copy c = { .bufferOffset = 0,
                                 .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageOffset = { r->x, r->y, 0 },
                                 .imageExtent = { r->width, r->height, 1 } };
    c.imageOffset.x += (int32_t)color_x;
    d->vkCmdCopyImageToBuffer(cmd, color, RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
    c.imageOffset.x = r->x;
    if (g->aa) {
        for (uint32_t sample = 1; sample < 3; sample++) {
            c.bufferOffset = (rlvk_size)(sample + 1) * RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4;
            c.imageOffset.y = r->y + (int32_t)(sample * RL_GXVK_EFB_H);
            d->vkCmdCopyImageToBuffer(cmd, g->efb[0], RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
        }
        c.imageOffset.y = r->y;
    }
    if (want_depth) {
        c.bufferOffset = (rlvk_size)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4;
        d->vkCmdCopyImageToBuffer(cmd, g->efb[1], RLVK_IMAGE_LAYOUT_GENERAL, g->rb.buffer, 1, &c);
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GXV_ACCESS_TRANSFER_WRITE,
                               .dstAccessMask = GXV_ACCESS_HOST_READ };
    d->vkCmdPipelineBarrier(cmd, GXV_STAGE_TRANSFER, GXV_STAGE_HOST, 0, 1, &mb, 0, NULL, 0, NULL);
    /* The next draws read the EFB again; the copy only read it, so an execution dependency suffices. */
    d->vkCmdPipelineBarrier(cmd, GXV_STAGE_TRANSFER, GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GX_STAGE_COMPUTE, 0,
                            0, NULL, 0, NULL, 0, NULL);
}

static void record_readback(rl_gxvk *g, const gxv_rect2d *r, bool depth)
{
    record_readback_from(g, r, depth, g->efb[0], 0);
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

/** @brief Z16 encodes a leading run of ones and the bits after the first zero.
 * At saturation the zero is not implicit. See VideoCommon.h, CompressZ16. */
static uint32_t pack_z16(uint32_t z, uint32_t mode)
{
    if (!mode || mode > 3)
        return z >> 8;
    uint32_t bits = 15 - mode, max = mode == 3 ? 12 : (1u << (mode + 1)) - 1;
    uint32_t exp = 0;
    while (exp < max && (z & (0x800000u >> exp)))
        exp++;
    uint32_t shift = 24 - bits - exp - (exp < max);
    return exp << bits | ((z >> shift) & ((1u << bits) - 1));
}

/** @brief Expand the mantissa by repeating its leading bits like the linear Z16 path. */
static uint32_t unpack_z16(uint32_t word, uint32_t mode)
{
    uint32_t z = word & 0xFFFF;
    if (!mode || mode > 3)
        return z << 8 | z >> 8;
    uint32_t bits = 15 - mode, max = mode == 3 ? 12 : (1u << (mode + 1)) - 1;
    uint32_t exp = z >> bits, mantissa = z & ((1u << bits) - 1);
    if (exp > max)
        return 0xFFFFFF;
    uint32_t shift = 24 - bits - exp - (exp < max);
    uint32_t prefix = 0xFFFFFFu ^ (0xFFFFFFu >> exp);
    return prefix | mantissa << shift | mantissa >> (bits - shift);
}

/**
 * @brief Records the clear an EFB copy asks: in rectangle r, the colour words
 * take rgba (0xRRGGBBAA) in pixel format fmt's packing where color (R, G, B)
 * and alpha say, the depth words zval where z says (the oracle's ClearEfb
 * through SetColor and SetDepth: EfbCopy.cpp:16-35, SWEfbInterface.cpp:40-145).
 * RGB8 keeps no alpha.
 */
static void record_clear(rl_gxvk *g, const gxv_rect2d *r, uint32_t fmt, bool color, bool alpha, bool z, uint32_t rgba,
                         uint32_t zval)
{
    uint32_t R = rgba >> 24, G = (rgba >> 16) & 0xFF, B = (rgba >> 8) & 0xFF, A = rgba & 0xFF;
    uint32_t p[8] = { (uint32_t)r->x, (uint32_t)r->y, r->width, r->height, 0, 0, zval & 0xFFFFFF, z ? 0xFFFFFFu : 0 };
    if (fmt == 1) {
        p[4] = (R >> 2) << 18 | (G >> 2) << 12 | (B >> 2) << 6 | A >> 2;
        p[5] = (color ? 0xFFFFC0u : 0) | (alpha ? 0x3Fu : 0);
    } else if (fmt == 2) {
        p[4] = (R >> 3) << 11 | (G >> 2) << 5 | B >> 3;
        p[5] = color ? 0xFFFFu : 0;
        p[6] = pack_z16(p[6], g->zfmt);
        p[7] = z ? 0xFFFFu : 0;
    } else {
        p[4] = R << 16 | G << 8 | B;
        p[5] = color ? 0xFFFFFFu : 0;
    }
    if ((!p[5] && !p[7]) || !r->width || !r->height)
        return;
    const rlvk_dev *d = g->d;
    rlvk_handle cmd = g->cmd_draw;
    pass_end(g);
    efb_barrier(g, GX_STAGE_COMPUTE, GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE);
    d->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, g->clear_pipe);
    d->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, g->clear_layout, 0, 1, &g->clear_set, 0, NULL);
    for (uint32_t sample = 0; sample < (g->aa ? 3u : 1u); sample++) {
        p[1] = (uint32_t)r->y + sample * RL_GXVK_EFB_H;
        for (uint32_t x = 0; x < g->samples; x++) {
            p[0] = (uint32_t)r->x + x * RL_GXVK_EFB_W;
            d->vkCmdPushConstants(cmd, g->clear_layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, p);
            d->vkCmdDispatch(cmd, (r->width + 7) / 8, (r->height + 7) / 8, 1);
        }
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = GX_ACCESS_SHADER_WRITE,
                               .dstAccessMask = GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE |
                                                GXV_ACCESS_INPUT_ATTACHMENT_READ | GXV_ACCESS_COLOR_ATTACHMENT_READ |
                                                GXV_ACCESS_COLOR_ATTACHMENT_WRITE | GXV_ACCESS_TRANSFER_READ };
    d->vkCmdPipelineBarrier(cmd, GX_STAGE_COMPUTE,
                            GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GXV_STAGE_TRANSFER, 0, 1,
                            &mb, 0, NULL, 0, NULL);
}

/* One word from the draw images, before PE_ALPHA_READ or depth compression. Only peeks and
 * destination-dependent pokes need the round trip; other pokes stay in the current batch. */
static bool efb_word_read(rl_gxvk *g, const gxv_rect2d *r, bool depth, uint32_t *word)
{
    record_readback(g, r, depth);
    if (!flush(g) || rl_vkdev_read_begin(g->d, &g->rb) != RLVK_SUCCESS)
        return false;
    size_t off = depth ? (size_t)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4 : 0;
    memcpy(word, (const uint8_t *)g->rb.map + off, sizeof *word);
    rl_vkdev_read_end();
    *word &= 0xFFFFFF;
    return true;
}

static uint32_t rgb565_expand(uint32_t rgb)
{
    uint32_t rb = rgb & 0xF800F8u, green = rgb & 0x00FC00u;
    return rb | green | ((rb >> 5) & 0x070007u) | ((green >> 6) & 0x300u);
}

static uint32_t efb_argb(uint32_t word, uint32_t fmt)
{
    uint8_t p[4];
    gx_efb_rgba(word, fmt, p);
    return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static bool poke_pass(unsigned fn, uint32_t src, uint32_t dst)
{
    /* Compare codes are a mask of less, equal and greater. */
    unsigned relation = src < dst ? 1 : src == dst ? 2 : 4;
    return (fn & relation) != 0;
}

static unsigned poke_factor(unsigned code, unsigned other, unsigned sa, unsigned da)
{
    unsigned factors[] = { 0, 255, other, 255 - other, sa, 255 - sa, da, 255 - da };
    unsigned f = factors[code & 7];
    return f + (f >> 7);
}

/* The same channel math as shader::pixel_engine, using the CPU's PE registers instead of BP. */
static uint32_t poke_argb(const rl_gc_efb *op, uint32_t fmt, uint32_t dst)
{
    uint32_t src = op->value, result = src;
    unsigned cm = op->blend;
    if (cm & 1) {
        result = 0;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            unsigned s = src >> shift & 255, d = dst >> shift & 255;
            unsigned sf = poke_factor(cm >> 8, d, src >> 24, dst >> 24);
            unsigned df = poke_factor(cm >> 5, s, src >> 24, dst >> 24);
            unsigned v = cm & 0x800 ? (d > s ? d - s : 0) : (s * sf + d * df) >> 8;
            result |= (v > 255 ? 255 : v) << shift;
        }
    } else if (cm & 2) {
        /* Each logic opcode is its truth table, from (1,1) in bit 0 to (0,0) in bit 3. */
        result = (cm & 0x1000 ? src & dst : 0) | (cm & 0x2000 ? src & ~dst : 0) |
                 (cm & 0x4000 ? ~src & dst : 0) | (cm & 0x8000 ? ~src & ~dst : 0);
    }
    if (op->dst_alpha & 0x100)
        result = (result & 0xFFFFFF) | (uint32_t)op->dst_alpha << 24;
    if (fmt == 2)
        return rgb565_expand(result);
    if (fmt == 1 && (cm & 4)) {
        static const unsigned bayer[2][2] = { { 0, 2 }, { 3, 1 } };
        unsigned add = bayer[op->y & 1][op->x & 1];
        for (unsigned shift = 0; shift < 24; shift += 8) {
            unsigned v = result >> shift & 255;
            result = (result & ~(255u << shift)) | ((v - (v >> 6) + add) << shift);
        }
    }
    return result;
}

uint32_t rl_gxvk_efb(rl_gxvk *g, uint32_t zcontrol, const rl_gc_efb *op)
{
    if (op->x >= RL_GXVK_EFB_W || op->y >= RL_GXVK_EFB_H)
        return 0;
    gxv_rect2d r = { (int32_t)op->x, (int32_t)op->y, 1, 1 };
    uint32_t result = 0, old = 0;
    pthread_mutex_lock(&g->lock);
    veto_msaa(g);
    g->fmt = zcontrol & 7;
    g->zfmt = (zcontrol >> 3) & 7;
    unsigned zfunc = op->zmode & 1 ? op->zmode >> 1 & 7 : 7;
    bool needs_dst = op->depth ? zfunc != 7 : (op->blend & 3) != 0;
    if (!begin(g) || ((!op->write || needs_dst) && !efb_word_read(g, &r, op->depth, &old)))
        goto out;
    if (!op->write) {
        if (op->depth) {
            /* A Z16 EFB stores the compressed value (pack_z16) in its low 16 bits. */
            result = (zcontrol & 7) == 2 ? old & 0xFFFF : old;
        } else {
            result = efb_argb(old, g->fmt);
            unsigned mode = op->alpha_read & 3;
            if (mode != 2)
                result = (result & 0xFFFFFF) | (mode == 1 ? 0xFF000000u : 0);
        }
    } else if (op->depth) {
        uint32_t z = op->value & 0xFFFFFF;
        /* The stored depth is Z16 when the EFB is RGB565. */
        uint32_t cmp = g->fmt == 2 ? pack_z16(z, g->zfmt) : z;
        if ((op->zmode & 16) && poke_pass(zfunc, cmp, old) && begin(g))
            record_clear(g, &r, g->fmt, false, false, true, 0, z);
    } else if (poke_pass(op->alpha_test >> 8, op->value >> 24, op->alpha_test & 255) && begin(g)) {
        uint32_t argb = poke_argb(op, g->fmt, efb_argb(old, g->fmt));
        record_clear(g, &r, g->fmt, op->blend & 8, op->blend & 16, false, argb << 8 | argb >> 24, 0);
    }
out:
    pthread_mutex_unlock(&g->lock);
    return result;
}

/** @brief Resolve expanded samples; leave the packed storage intact for later draws and format changes. */
static void resolve_rgba(const rl_gxvk *g, size_t i, uint8_t *out)
{
    const uint8_t *m = g->rb.map;
    uint32_t word;
    memcpy(&word, m + i * 4, 4);
    gx_efb_rgba(word, g->fmt, out);
    if (!g->aa)
        return;
    uint32_t sum[3] = { out[0], out[1], out[2] };
    for (size_t plane = 2; plane <= 3; plane++) {
        uint8_t pixel[4];
        memcpy(&word, m + (plane * RL_GXVK_EFB_W * RL_GXVK_EFB_H + i) * 4, 4);
        gx_efb_rgba(word, g->fmt, pixel);
        for (int k = 0; k < 3; k++)
            sum[k] += pixel[k];
    }
    for (int k = 0; k < 3; k++)
        out[k] = (uint8_t)((sum[k] + 1) / 3);
}


void rl_gxvk_set_display_machine(rl_gxvk *g, const rl_gc *m)
{
    g->display_machine = m;
}

static void latch_aspect(rl_gxvk *g)
{
    uint32_t choice = rl_setting_enum("picture.aspect");
    bool wide = choice == 2 || (!choice && g->display_machine && rl_gc_widescreen(g->display_machine));
    g->aspect_num = wide ? 16 : 4;
    g->aspect_den = wide ? 9 : 3;
}

static bool write_frame_png(const rl_gxvk *g, const char *path)
{
    return g->frame && rl_png_write_rgb_aspect(path, g->fw, g->fh, g->frame, (size_t)g->fw * 4, false,
                                              g->fw * g->aspect_den, g->fh * g->aspect_num);
}

static void dump_frame(rl_gxvk *g, uint64_t n)
{
    for (int i = 0; i < g->ndumps; i++) {
        if (g->dumps[i] != n)
            continue;
        char path[600];
        snprintf(path, sizeof path, "%s/gc-frame-%" PRIu64 ".png", g->dump_dir, n);
        if (write_frame_png(g, path))
            rl_log(RL_LOG_INFO, "gc-gx", "frame %" PRIu64 " written to %s", n, path);
        else
            rl_log(RL_LOG_ERROR, "gc-gx", "frame %" PRIu64 " could not be written to %s", n, path);
    }
}

static bool frame_size(rl_gxvk *g, uint32_t w, uint32_t h)
{
    if (w != g->fw || h != g->fh) {
        uint8_t *f = realloc(g->frame, (size_t)w * h * 4);
        if (!f)
            return false;
        g->frame = f;
        g->fw = w;
        g->fh = h;
    }
    return true;
}

void rl_gxvk_raw_capture(rl_gxvk *g, bool enable)
{
    pthread_mutex_lock(&g->lock);
    g->raw_capture = enable;
    pthread_mutex_unlock(&g->lock);
}

/* Publish the decoded VI frame under g->lock, independently of any dump request. */
static bool deliver_xfb_frame(rl_gxvk *g, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width,
                              uint32_t height, uint32_t stride)
{
    if (!width || !height || width > 2032 || height > 1023)
        return false;
    size_t span = (size_t)(height - 1) * stride + 2 * width;
    const uint8_t *even = gx_ram(g->mem, addr, span);
    const uint8_t *oddp = odd ? gx_ram(g->mem, odd, span) : NULL;
    if (g->raw_capture || !even || (odd && !oddp) || (width & 1) || width > 2032 || height > 1023 ||
        !frame_size(g, width, odd ? 2 * height : height))
        return false;

    for (size_t i = 0; i < height; i++) {
        uint8_t *row = g->frame + i * width * (odd ? 8 : 4);
        gx_scanline(even + i * stride, row, width);
        if (odd)
            gx_scanline(oddp + i * stride, row + width * 4, width);
    }
    g->fno = field;
    return true;
}

void rl_gxvk_scanout(void *user, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width, uint32_t height, uint32_t stride)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    if (deliver_xfb_frame(g, field, addr, odd, width, height, stride)) {
        latch_aspect(g);
        dump_frame(g, field);
        tex_trim(g);
    }
    pthread_mutex_unlock(&g->lock);
}

static bool efb_pipeline(rl_gxvk *g, const uint32_t *code, size_t words, rlvk_handle *out)
{
    const rlvk_dev *d = g->d;
    rlvk_handle sm = shader(g, code, words);
    if (!sm)
        return false;
    rlvk_compute_pipeline_create_info ci = {
        .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
                   .module = sm,
                   .pName = "main" },
        .layout = g->clear_layout,
        .basePipelineIndex = -1,
    };
    bool good = ok(d->vkCreateComputePipelines(d->device, 0, 1, &ci, NULL, out), "vkCreateComputePipelines");
    d->vkDestroyShaderModule(d->device, sm, NULL);
    return good;
}

static bool efb_set(rl_gxvk *g, rlvk_handle *set)
{
    const rlvk_dev *d = g->d;
    rlvk_descriptor_set_allocate_info ai = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = g->clear_pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &g->clear_dsl };
    return ok(d->vkAllocateDescriptorSets(d->device, &ai, set), "vkAllocateDescriptorSets");
}

static void efb_bind(rl_gxvk *g, rlvk_handle set, rlvk_handle target)
{
    const rlvk_dev *d = g->d;
    rlvk_descriptor_image_info im[2] = { { 0, g->efb_view[0], RLVK_IMAGE_LAYOUT_GENERAL },
                                         { 0, target, RLVK_IMAGE_LAYOUT_GENERAL } };
    rlvk_write_descriptor_set w[2];
    for (uint32_t k = 0; k < 2; k++)
        w[k] = (rlvk_write_descriptor_set) { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = k,
                                             .descriptorCount = 1,
                                             .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                             .pImageInfo = &im[k] };
    d->vkUpdateDescriptorSets(d->device, 2, w, 0, NULL);
}

#if defined(__linux__)
/* Allocate before reserving the snapshot: retiring the previous plane can advance the batch.
 * Unsupported views and allocation failures leave the ordinary RAM copy path intact. */
static bool prepare_plane(rl_gxvk *g, const rlfl_copy *c, const gxv_rect2d *r)
{
    assert(g->copy_epoch); /* Disabled copies must not even enter eligibility testing. */
    /* Only formats with an exact matching sampler layout. In particular, copy
     * format 8 is a channel copy, not the indexed texture format C8. */
    unsigned tile_width, tile_bytes;
    switch (c->format) {
    case 1: tile_width = 8; tile_bytes = 32; break; /* I8 */
    case 3: /* IA8 */
    case 4: /* RGB565 */
    case 5: tile_width = 4; tile_bytes = 32; break; /* RGB5A3 */
    case 6: tile_width = 4; tile_bytes = 64; break; /* RGBA8 */
    default: return false;
    }
    unsigned scale = c->half_scale ? 2 : 1;
    unsigned width = r->width / scale, height = r->height / scale;
    unsigned stride = width / tile_width * tile_bytes;
    if (!g->mem.stamps || g->view_serial == UINT64_MAX || !c->to_texture ||
        c->pixel_format > 2 || g->aa || c->depth || c->gamma || (c->intensity && c->format != 1 && c->format != 3) ||
        c->filter[0] || c->filter[1] != 64 || c->filter[2] || c->stride != stride ||
        !width || !height || width % tile_width || height % 4 || (c->dest & 31) ||
        c->src[2] != r->width || c->src[3] != r->height || width * scale != r->width || height * scale != r->height ||
        c->dest > RL_GC_MEM1_SIZE - stride * (height / 4))
        return false;
    if (!g->copy_pipe && !efb_pipeline(g, rl_gxvk_spv_efb_plane, sizeof rl_gxvk_spv_efb_plane / 4, &g->copy_pipe))
        return false;
    if (!g->copy_set && !efb_set(g, &g->copy_set))
        return false;
    gx_tex *t = &g->plane;
    if (!recycle_plane(g))
        return false;
    *t = (gx_tex){ .w = width, .h = height, .levels = 1 };
    if (!image_make(g, t->w, t->h, RLVK_FORMAT_R8G8B8A8_UNORM,
                    GX_IMAGE_USAGE_STORAGE | RLVK_IMAGE_USAGE_SAMPLED_BIT | GXV_IMAGE_USAGE_TRANSFER_SRC,
                    RLVK_IMAGE_ASPECT_COLOR_BIT, &t->img, &t->mem, &t->view)) {
        image_free(g, &t->img, &t->mem, &t->view);
        return false;
    }
    efb_bind(g, g->copy_set, t->view);
    return true;
}

static void record_plane(rl_gxvk *g, const gxv_rect2d *r, const rlfl_copy *c)
{
    const rlvk_dev *d = g->d;
    rlvk_handle cmd = g->cmd_draw;
    uint32_t rect[] = { (uint32_t)r->x, (uint32_t)r->y, g->plane.w, g->plane.h,
                        c->pixel_format, c->format, c->half_scale ? 2u : 1u, c->intensity };
    efb_barrier(g, GX_STAGE_COMPUTE, GXV_ACCESS_SHADER_READ);
    barrier(g, cmd, g->plane.img, RLVK_IMAGE_ASPECT_COLOR_BIT, RLVK_IMAGE_LAYOUT_UNDEFINED,
            RLVK_IMAGE_LAYOUT_GENERAL, GXV_STAGE_TOP_OF_PIPE, 0, GX_STAGE_COMPUTE, GX_ACCESS_SHADER_WRITE);
    d->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, g->copy_pipe);
    d->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, g->clear_layout, 0, 1, &g->copy_set, 0, NULL);
    d->vkCmdPushConstants(cmd, g->clear_layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof rect, rect);
    d->vkCmdDispatch(cmd, (g->plane.w + 7) / 8, (g->plane.h + 7) / 8, 1);
    barrier(g, cmd, g->plane.img, RLVK_IMAGE_ASPECT_COLOR_BIT, RLVK_IMAGE_LAYOUT_GENERAL,
            GXV_LAYOUT_SHADER_READ_ONLY, GX_STAGE_COMPUTE, GX_ACCESS_SHADER_WRITE,
            GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GX_STAGE_COMPUTE, GXV_ACCESS_SHADER_READ);
}
#endif

static bool resolve_msaa(rl_gxvk *g, const gxv_rect2d *r, uint32_t fmt)
{
    if (!g->ms || g->ms_failed || g->veto)
        return false;
    rl_gxvk *ms = g->ms;
    if (!flush(g) || !begin(ms)) {
        g->ms_failed = true;
        return false;
    }
    pass_end(ms);
    efb_barrier(ms, GX_STAGE_COMPUTE, GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE);
    const rlvk_dev *d = ms->d;
    rlvk_handle cmd = ms->cmd_draw;
    uint32_t push[] = { (uint32_t)r->x, (uint32_t)r->y, r->width, r->height, ms->samples, fmt };
    d->vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, ms->resolve_pipe);
    d->vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, ms->clear_layout, 0, 1, &ms->clear_set, 0, NULL);
    d->vkCmdPushConstants(cmd, ms->clear_layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    d->vkCmdDispatch(cmd, (r->width + 7) / 8, (r->height + 7) / 8, 1);
    if (!flush(ms)) {
        g->ms_failed = true;
        return false;
    }
    return true;
}

static void finish_msaa_copy(rl_gxvk *g, const gxv_rect2d *r, const rlfl_copy *c)
{
    rl_gxvk *ms = g->ms;
    if (!ms || g->ms_failed || c->to_texture)
        return;
    if (!g->veto) {
        if (!begin(ms)) {
            g->ms_failed = true;
            return;
        }
        record_clear(ms, r, c->pixel_format, c->clear_color, c->clear_alpha, c->clear_z, c->clear_rgba, c->clear_zvalue);
        return;
    }
    if (!flush(g) || !begin(ms)) {
        g->ms_failed = true;
        return;
    }
    pass_end(ms);
    efb_barrier(ms, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ | GXV_ACCESS_TRANSFER_WRITE);
    for (unsigned plane = 0; plane < 2; plane++) {
        for (uint32_t sample = 0; sample < ms->samples; sample++) {
            rlvk_image_copy copy = {
                .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .dstOffset = { (int32_t)(sample * RL_GXVK_EFB_W), 0, 0 },
                .extent = { RL_GXVK_EFB_W, RL_GXVK_EFB_H, 1 },
            };
            ms->d->vkCmdCopyImage(ms->cmd_draw, g->efb[plane], RLVK_IMAGE_LAYOUT_GENERAL,
                                  ms->efb[plane], RLVK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        }
    }
    g->ms_failed = !flush(ms);
    g->veto = false;
}

void rl_gxvk_copy(void *user, const rlfl_copy *c)
{
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    if (!batch_ok(g))
        goto out;
    gxv_rect2d r;
    clamp_rect(&r, c->src[0], c->src[1], c->src[2], c->src[3]);
    if (!c->to_texture && g->bbox_active) {
        /* Dolphin BPStructs.cpp:331-334: an XFB copy ends tracking, not a texture copy. */
        g->bbox_active = false;
        g->have_last_regs = false;
    }
    g->fmt = c->pixel_format;
    g->zfmt = (c->pe_control >> 3) & 7;
    g->aa = g->fmt == 2 && (c->gen_mode & (1u << 9));
    bool xfb = !c->to_texture && r.width && r.height;
    bool write_ram = g->mem.bytes && c->stride && r.width && r.height;
    unsigned top = write_ram && !(c->clamp & 1) && r.y > 0;
    unsigned bottom = write_ram && !(c->clamp & 2) && (uint32_t)r.y + r.height < RL_GXVK_EFB_H;
    gxv_rect2d area = { r.x, r.y - (int32_t)top, r.width, r.height + top + bottom };
    if (c->to_texture || c->depth || c->pixel_format > 1 || (c->gen_mode & (1u << 9)))
        veto_msaa(g);
    bool resolved = xfb && resolve_msaa(g, &area, c->pixel_format);
    rlvk_handle color = resolved ? g->ms->efb[0] : g->efb[0];
    uint32_t color_x = resolved ? g->ms->samples * RL_GXVK_EFB_W : 0;
#if defined(__linux__)
    bool plane = write_ram && g->copy_epoch && prepare_plane(g, c, &r);
    gx_snapshot *s = write_ram ? reserve_copy(g, c, &r, top, bottom) : NULL;
    if (plane && !s) {
        retire_plane(g);
        plane = false;
    }
#endif
    if (!begin(g)) {
#if defined(__linux__)
        if (plane)
            retire_plane(g);
#endif
        goto out;
    }
#if defined(__linux__)
    if (s) {
        pass_end(g);
        efb_barrier(g, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_READ);
        rlvk_buffer_image_copy region = { .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                          .imageOffset = { area.x, area.y, 0 },
                                          .imageExtent = { area.width, area.height, 1 } };
        g->d->vkCmdCopyImageToBuffer(g->cmd_draw, g->efb[c->depth ? 1 : 0], RLVK_IMAGE_LAYOUT_GENERAL,
                                     s->buf.buffer, 1, &region);
        rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = GXV_ACCESS_TRANSFER_WRITE,
                                   .dstAccessMask = GXV_ACCESS_HOST_READ };
        g->d->vkCmdPipelineBarrier(g->cmd_draw, GXV_STAGE_TRANSFER, GXV_STAGE_HOST | GXV_STAGE_FRAGMENT_SHADER |
                                   GXV_STAGE_COLOR_ATTACHMENT_OUTPUT | GX_STAGE_COMPUTE, 0, 1, &mb, 0, NULL, 0, NULL);
        if (plane)
            record_plane(g, &r, c);
        record_clear(g, &r, c->pixel_format, c->clear_color, c->clear_alpha, c->clear_z, c->clear_rgba, c->clear_zvalue);
        s->pending = rl_wstamp_defer(g->mem.stamps, RL_GC_MEM1_CACHED + c->dest, s->span, land_copy, s);
        if (plane && s->pending) {
            uint64_t generation = rl_wstamp_arm(g->mem.stamps, RL_GC_MEM1_CACHED + c->dest, s->span);
            g->view_key = (rlfl_view_key_v1){ g->copy_epoch, generation, c->dest, (uint32_t)s->span,
                                              g->plane.w, g->plane.h, c->stride, c->format };
            ++g->view_serial;
            g->view_live = true;
        } else if (plane) {
            retire_plane(g);
        }
        if (!s->pending && flush(g))
            stage_copy(g, &s->buf, &s->src, g->mem, &g->sync_rows);
        goto out;
    }
#endif
    if (xfb || write_ram)
        record_readback_from(g, &area, write_ram && c->depth, color, color_x);
    record_clear(g, &r, c->pixel_format, c->clear_color, c->clear_alpha, c->clear_z, c->clear_rgba, c->clear_zvalue);
    finish_msaa_copy(g, &r, c);
    if ((!xfb && !write_ram) || !flush(g))
        goto out;
    if (write_ram) {
        const uint8_t *words = g->rb.map;
        if (c->depth)
            words += (size_t)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4;
        gx_source src = { words, r.width, r.height, top, bottom, c };
        rlfl_copy center;
        if (!c->to_texture && g->disable_copy_filter) {
            /* Preserve the gain even for non-normalized guest coefficients. */
            center = *c;
            center.filter[1] += c->filter[0] + c->filter[2];
            center.filter[0] = center.filter[2] = 0;
            src.copy = &center;
        }
        if (!stage_copy(g, &g->rb, &src, g->mem, &g->sync_rows))
            goto out;
    }
    if (!xfb || (g->mem.bytes && !g->raw_capture))
        goto out;
    if (!frame_size(g, r.width, r.height) || rl_vkdev_read_begin(g->d, &g->rb) != RLVK_SUCCESS)
        goto out;
    for (size_t i = 0; i < (size_t)r.width * r.height; i++) {
        resolve_rgba(g, i + top * r.width, g->frame + 4 * i);
    }
    rl_vkdev_read_end();
    g->fno = c->frame ? c->frame : g->fno + 1;
    g->aspect_num = g->aspect_den = 0;
    dump_frame(g, g->fno);
    tex_trim(g);
out:
    pthread_mutex_unlock(&g->lock);
}

bool rl_gxvk_read_efb(rl_gxvk *g, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out, float *depth)
{
    pthread_mutex_lock(&g->lock);
    gxv_rect2d r;
    veto_msaa(g);
    clamp_rect(&r, x, y, w, h);
    bool good = r.width && r.height && begin(g);
    if (good) {
        record_readback(g, &r, depth != NULL);
        good = flush(g) && rl_vkdev_read_begin(g->d, &g->rb) == RLVK_SUCCESS;
    }
    if (good) {
        const uint8_t *m = g->rb.map;
        for (size_t i = 0; i < (size_t)r.width * r.height; i++) {
            uint32_t word;
            resolve_rgba(g, i, out + 4 * i);
            if (depth) {
                memcpy(&word, m + (size_t)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4 + 4 * i, 4);
                if (g->fmt == 2)
                    word = unpack_z16(word, g->zfmt);
                depth[i] = (float)(word & 0xFFFFFF) / 16777215.0f;
            }
        }
        rl_vkdev_read_end();
    }
    pthread_mutex_unlock(&g->lock);
    return good;
}

uint64_t rl_gxvk_frame_shown(rl_gxvk *g, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h,
                             uint32_t *sw, uint32_t *sh)
{
    pthread_mutex_lock(&g->lock);
    uint64_t n = g->fno;
    *w = g->fw;
    *h = g->fh;
    if (sw && sh) {
        uint32_t units = g->aspect_den ? (g->fh + g->aspect_den / 2) / g->aspect_den : 0;
        if (g->aspect_den && !units)
            units = 1;
        *sw = units ? units * g->aspect_num : g->fw;
        *sh = units ? units * g->aspect_den : g->fh;
    }
    size_t need = (size_t)g->fw * g->fh * 4;
    if (!g->frame || cap < need || !out)
        n = 0;
    else
        memcpy(out, g->frame, need);
    pthread_mutex_unlock(&g->lock);
    return n;
}

uint64_t rl_gxvk_frame(rl_gxvk *g, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h)
{
    return rl_gxvk_frame_shown(g, out, cap, w, h, NULL, NULL);
}

bool rl_gxvk_frame_png(rl_gxvk *g, const char *path)
{
    pthread_mutex_lock(&g->lock);
    bool good = write_frame_png(g, path);
    pthread_mutex_unlock(&g->lock);
    return good;
}

void rl_gxvk_get_stats(rl_gxvk *g, rl_gxvk_stats *s)
{
    pthread_mutex_lock(&g->lock);
    *s = g->stats;
    pthread_mutex_unlock(&g->lock);
}

bool rl_gxvk_sync(rl_gxvk *g)
{
    pthread_mutex_lock(&g->lock);
    bool good = flush(g);
    pthread_mutex_unlock(&g->lock);
    return good;
}

/* Dolphin BPStructs.cpp:536-544: each BP write replaces just one min/max pair. */
static void pe_feedback(void *user, uint32_t reg, uint32_t value)
{
    if (reg == 0x57) {
        /* BPStructs.cpp:599-604: every write resets, including consecutive equal values. */
        const uint32_t reset[RL_GXVK_FEEDBACK_WORDS - 4] = { 0 };
        rl_gxvk_feedback_write(user, 4, reset, RL_GXVK_FEEDBACK_WORDS - 4);
        return;
    }
    const uint32_t pair[] = { value & 1023, (value >> 10) & 1023 };
    rl_gxvk_feedback_write(user, reg == 0x55 ? 0 : 2, pair, 2);
}

uint16_t rl_gxvk_pe_read(void *user, uint32_t offset)
{
    if (offset < 0x18) {
        rl_gxvk *vk = user;
        pthread_mutex_lock(&vk->lock);
        veto_msaa(vk);
        const uint32_t *words = feedback_words(vk, vk->bbox_active);
        uint16_t result = words ? (uint16_t)words[(offset - 0x10) / 2] : 0;
        if (vk->bbox_active) {
            vk->bbox_active = false;
            vk->have_last_regs = false;
        }
        pthread_mutex_unlock(&vk->lock);
        return result;
    }
    if (offset >= 0x30)
        return 0;
    /* PixelEngine.cpp:103-120: low halfword first. GXReadPixMetric multiplies each of the first five
     * registers by four, but reads copy clocks as-is. Take both pixel words from one retired batch.
     * Word 14 is reserved for copy-engine clocks. No guest copy timing model yet: do not substitute
     * host elapsed time, the rectangle area, or a count of submitted copies. */
    rl_gxvk *g = user;
    pthread_mutex_lock(&g->lock);
    uint32_t value = 0;
    veto_msaa(g);
    const uint32_t *words = feedback_words(g, true);
    if (words) {
        uint32_t index = 4 + 2 * ((offset - 0x18) / 4);
        value = index == 14 ? words[index] : (words[index] >> 2) | (words[index + 1] << 30);
    }
    pthread_mutex_unlock(&g->lock);
    return (uint16_t)(value >> ((offset & 2) * 8));
}

void rl_gxvk_sink(rl_gxvk *g, rlfl_sink *s)
{
    *s = (rlfl_sink){ .user = g, .draw = rl_gxvk_draw, .copy = rl_gxvk_copy, .feedback = pe_feedback };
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

/** @brief The EFB clear program (shaders/efb_clear.comp): its layout, pipeline and the one set naming the EFB. */
static bool clear_setup(rl_gxvk *g)
{
    const rlvk_dev *d = g->d;
    rlvk_descriptor_set_layout_binding b[2] = {
        { 0, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, RLVK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    rlvk_descriptor_set_layout_create_info li = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                  .bindingCount = 2,
                                                  .pBindings = b };
    if (!ok(d->vkCreateDescriptorSetLayout(d->device, &li, NULL, &g->clear_dsl), "vkCreateDescriptorSetLayout"))
        return false;
    rlvk_push_constant_range pr = { RLVK_SHADER_STAGE_COMPUTE_BIT, 0, 32 };
    rlvk_pipeline_layout_create_info pli = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                             .setLayoutCount = 1,
                                             .pSetLayouts = &g->clear_dsl,
                                             .pushConstantRangeCount = 1,
                                             .pPushConstantRanges = &pr };
    if (!ok(d->vkCreatePipelineLayout(d->device, &pli, NULL, &g->clear_layout), "vkCreatePipelineLayout"))
        return false;
    if (!efb_pipeline(g, rl_gxvk_spv_efb_clear, sizeof rl_gxvk_spv_efb_clear / 4, &g->clear_pipe))
        return false;
    /* A pool of its own: the draws' pool is reset every batch. */
    rlvk_descriptor_pool_size ps = { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4 };
    rlvk_descriptor_pool_create_info dpi = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &ps
    };
    if (!ok(d->vkCreateDescriptorPool(d->device, &dpi, NULL, &g->clear_pool), "vkCreateDescriptorPool"))
        return false;
    if (!efb_set(g, &g->clear_set))
        return false;
    efb_bind(g, g->clear_set, g->efb_view[1]);
    return g->samples == 1 || efb_pipeline(g, rl_gxvk_spv_efb_resolve, sizeof rl_gxvk_spv_efb_resolve / 4, &g->resolve_pipe);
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
    bool fetch = g->pe == RLFL_PE_FETCH;
    uint32_t efb_usage = GX_IMAGE_USAGE_STORAGE | GXV_IMAGE_USAGE_TRANSFER_SRC | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT |
                         (fetch ? GXV_IMAGE_USAGE_COLOR_ATTACHMENT | GX_IMAGE_USAGE_INPUT_ATTACHMENT : 0);
    uint32_t image_w = g->samples > 1 ? (g->samples + 1) * RL_GXVK_EFB_W : RL_GXVK_EFB_W;
    uint32_t image_h = (g->samples > 1 ? 1 : 3) * RL_GXVK_EFB_H;
    for (int k = 0; k < 2; k++)
        if (!image_make(g, image_w, image_h, RLVK_FORMAT_R32_UINT, efb_usage, RLVK_IMAGE_ASPECT_COLOR_BIT,
                        &g->efb[k], &g->efb_mem[k], &g->efb_view[k]))
            return false;
    if (!image_make(g, 1, 1, RLVK_FORMAT_R8G8B8A8_UNORM,
                    RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT, RLVK_IMAGE_ASPECT_COLOR_BIT,
                    &g->dummy.img, &g->dummy.mem, &g->dummy.view))
        return false;
    g->dummy.w = g->dummy.h = g->dummy.levels = 1;

    /* Framebuffer fetch: the EFB's words are colour attachments 0 and 1 and input attachments 0 and 1 of the one
     * subpass, read in rasterization order. The storage-image accesses have no attachments; the ordered one waits on
     * its own earlier fragment work through a by-region self-dependency. */
    gxv_attachment_description at[2];
    gxv_attachment_reference refs[2];
    for (int k = 0; k < 2; k++) {
        at[k] = (gxv_attachment_description) { .format = RLVK_FORMAT_R32_UINT,
                                               .samples = 1,
                                               .loadOp = GXV_LOAD_OP_LOAD,
                                               .storeOp = GXV_STORE_OP_STORE,
                                               .stencilLoadOp = GXV_LOAD_OP_DONT_CARE,
                                               .stencilStoreOp = GXV_STORE_OP_DONT_CARE,
                                               .initialLayout = RLVK_IMAGE_LAYOUT_GENERAL,
                                               .finalLayout = RLVK_IMAGE_LAYOUT_GENERAL };
        refs[k] = (gxv_attachment_reference) { (uint32_t)k, RLVK_IMAGE_LAYOUT_GENERAL };
    }
    gxv_subpass_description sp = { .flags = fetch ? GX_SUBPASS_ORDER_COLOR : 0,
                                   .pipelineBindPoint = GXV_PIPELINE_BIND_POINT_GRAPHICS,
                                   .inputAttachmentCount = fetch ? 2 : 0,
                                   .pInputAttachments = refs,
                                   .colorAttachmentCount = fetch ? 2 : 0,
                                   .pColorAttachments = refs };
    uint32_t efb_stages = GXV_STAGE_FRAGMENT_SHADER | GXV_STAGE_COLOR_ATTACHMENT_OUTPUT;
    uint32_t efb_access = GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE | GXV_ACCESS_COLOR_ATTACHMENT_READ |
                          GXV_ACCESS_COLOR_ATTACHMENT_WRITE;
    gxv_subpass_dependency dep[3] = {
        { GXV_SUBPASS_EXTERNAL, 0, efb_stages | GXV_STAGE_TRANSFER | GX_STAGE_COMPUTE, efb_stages,
          GX_ACCESS_SHADER_WRITE | GXV_ACCESS_COLOR_ATTACHMENT_WRITE | GXV_ACCESS_TRANSFER_WRITE, efb_access, 0 },
        { 0, GXV_SUBPASS_EXTERNAL, efb_stages, efb_stages | GXV_STAGE_TRANSFER | GX_STAGE_COMPUTE,
          GX_ACCESS_SHADER_WRITE | GXV_ACCESS_COLOR_ATTACHMENT_WRITE, efb_access | GXV_ACCESS_TRANSFER_READ, 0 },
        { 0, 0, GXV_STAGE_FRAGMENT_SHADER, GXV_STAGE_FRAGMENT_SHADER, GX_ACCESS_SHADER_WRITE,
          GXV_ACCESS_SHADER_READ | GX_ACCESS_SHADER_WRITE, GX_BY_REGION },
    };
    gxv_render_pass_create_info rpi = { .sType = GXV_ST_RENDER_PASS_CREATE_INFO,
                                        .attachmentCount = fetch ? 2 : 0,
                                        .pAttachments = at,
                                        .subpassCount = 1,
                                        .pSubpasses = &sp,
                                        .dependencyCount = g->pe == RLFL_PE_ORDERED ? 3 : 2,
                                        .pDependencies = dep };
    if (!ok(g->f.vkCreateRenderPass(d->device, &rpi, NULL, &g->rp), "vkCreateRenderPass"))
        return false;
    gxv_framebuffer_create_info fi = { .sType = GXV_ST_FRAMEBUFFER_CREATE_INFO,
                                       .renderPass = g->rp,
                                       .attachmentCount = fetch ? 2 : 0,
                                       .pAttachments = g->efb_view,
                                       .width = RL_GXVK_EFB_W,
                                       .height = 3 * RL_GXVK_EFB_H,
                                       .layers = 1 };
    if (!ok(g->f.vkCreateFramebuffer(d->device, &fi, NULL, &g->fb), "vkCreateFramebuffer"))
        return false;

    /* Binding 0 the register buffer; map n is its own binding 1 + n; the EFB's words 9 and 10, as the programs declare
     * them; the PE feedback block is binding 11. */
    int32_t efb_type = fetch ? GX_DESCRIPTOR_INPUT_ATTACHMENT : RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    rlvk_descriptor_set_layout_binding b[4 + RLFL_MAPS];
    b[0] = (rlvk_descriptor_set_layout_binding){ 0, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                 GXV_SHADER_STAGE_VERTEX | GXV_SHADER_STAGE_FRAGMENT, NULL };
    for (uint32_t i = 0; i < RLFL_MAPS; i++)
        b[1 + i] = (rlvk_descriptor_set_layout_binding){ 1 + i, RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                         GXV_SHADER_STAGE_FRAGMENT, NULL };
    for (uint32_t k = 0; k < 2; k++)
        b[1 + RLFL_MAPS + k] =
            (rlvk_descriptor_set_layout_binding) { EFB_BINDING + k, efb_type, 1, GXV_SHADER_STAGE_FRAGMENT, NULL };
    b[FEEDBACK_BINDING] = (rlvk_descriptor_set_layout_binding){ FEEDBACK_BINDING, RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                                 1, GXV_SHADER_STAGE_FRAGMENT, NULL };
    rlvk_descriptor_set_layout_create_info li = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                  .bindingCount = 4 + RLFL_MAPS,
                                                  .pBindings = b };
    if (!ok(d->vkCreateDescriptorSetLayout(d->device, &li, NULL, &g->dsl), "vkCreateDescriptorSetLayout"))
        return false;
    rlvk_pipeline_layout_create_info pli = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
                                             .setLayoutCount = 1,
                                             .pSetLayouts = &g->dsl };
    if (!ok(d->vkCreatePipelineLayout(d->device, &pli, NULL, &g->layout), "vkCreatePipelineLayout"))
        return false;
    if (!clear_setup(g))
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
    if (!arena_next(g, &g->vtx) || !arena_next(g, &g->regs) || !arena_next(g, &g->sets) ||
        !rl_vkdev_buf_make(d, &g->feedback, FEEDBACK_BYTES, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                           RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, false, false) ||
        !rl_vkdev_buf_make(d, &g->feedback_host, FEEDBACK_BYTES, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true) ||
        !arena_next(g, &g->stage) ||
        !rl_vkdev_buf_make(d, &g->rb, (rlvk_size)RL_GXVK_EFB_W * RL_GXVK_EFB_H * 16, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           true, true))
        return false;
    rlfl_map m0 = { 0 };
    if (!sampler(g, &m0))
        return false;

    /* The EFB's layouts, a zeroed EFB (colour 0, depth 0: the power-on contents are undefined on the console; Dolphin's
     * software renderer, the oracle, starts from zeros, SWEfbInterface.cpp:24, and a copy clears depth only with z
     * update on, so a program that never does reads them) and the placeholder texture, in the first batch. */
    if (!begin(g))
        return false;
    const uint32_t initial[RL_GXVK_FEEDBACK_WORDS] = { 0 };
    rl_gxvk_feedback_write(g, 0, initial, RL_GXVK_FEEDBACK_WORDS);
    rlvk_clear_color zero_c = { 0 };
    rlvk_image_subresource_range all = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    for (int k = 0; k < 2; k++) {
        barrier(g, g->cmd_draw, g->efb[k], RLVK_IMAGE_ASPECT_COLOR_BIT, RLVK_IMAGE_LAYOUT_UNDEFINED,
                RLVK_IMAGE_LAYOUT_GENERAL, GXV_STAGE_TOP_OF_PIPE, 0, GXV_STAGE_TRANSFER, GXV_ACCESS_TRANSFER_WRITE);
        d->vkCmdClearColorImage(g->cmd_draw, g->efb[k], RLVK_IMAGE_LAYOUT_GENERAL, &zero_c, 1, &all);
    }
    static const uint8_t zero[4] = { 0, 0, 0, 0 };
    tex_upload(g, &g->dummy, zero);
    return flush(g);
}

static rl_gxvk *create_target(const rlvk_dev *d, uint32_t pe, uint32_t samples)
{
    rl_gxvk *g = calloc(1, sizeof *g);
    if (!g)
        return NULL;
    pthread_mutex_init(&g->lock, NULL);
    g->d = d;
    g->pe = pe;
    g->samples = samples;
    /* RELIFT_GC_DISABLE_COPY_FILTER=1 matches reference dumps made without vertical XFB filtering. */
    const char *filter = getenv("RELIFT_GC_DISABLE_COPY_FILTER");
    g->disable_copy_filter = filter && !strcmp(filter, "1");
    if (samples == 1)
        dump_env(g);
    if (!setup(g)) {
        rl_gxvk_destroy(g);
        return NULL;
    }
    return g;
}

static uint32_t coverage_mask(const rlvk_dev *d)
{
    typedef void(RLVK_CALL *props_fn)(rlvk_handle, void *);
    props_fn props = (props_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties");
    if (!props || sizeof(void *) != 8)
        return 0;
    _Alignas(8) uint32_t words[512] = { 0 };
    props(d->phys, words);
    enum { LIMITS = 296 / 4, IMAGE_DIMENSION_2D = 1, NO_ATTACHMENTS = 388 / 4, STANDARD_LOCATIONS = 472 / 4 };
    if (words[0] < RLVK_API_VERSION_1_2 || !words[LIMITS + STANDARD_LOCATIONS])
        return 0;
    uint32_t mask = 0;
    for (uint32_t n = 2; n <= 8; n *= 2)
        if ((words[LIMITS + NO_ATTACHMENTS] & n) && words[LIMITS + IMAGE_DIMENSION_2D] >= (n + 1) * RL_GXVK_EFB_W)
            mask |= n;
    return mask;
}

rl_gxvk *rl_gxvk_create_for(bool gamecube)
{
    rl_vkdev_reap();
    const rlvk_dev *d = rl_vkdev();
    if (!d || rl_vkdev_lost())
        return NULL;
    uint32_t pe = g_pe ? g_pe : RLFL_PE_ORDERED;
    uint32_t mask = 0, samples = 1;
    rl_gxvk *ms = NULL;
    if (gamecube) {
        samples = chosen_samples();
        const char *explicit_pe = getenv("RELIFT_GC_PE");
        if (!explicit_pe || strcmp(explicit_pe, "fetch"))
            mask = coverage_mask(d);
        if ((samples & mask) && d->instance_api >= RLVK_API_VERSION_1_2) {
            uint32_t access = pe == RLFL_PE_FETCH ? RLFL_PE_ORDERED : pe;
            ms = create_target(d, access, samples);
            if (ms)
                pe = access;
            else
                mask &= ~samples;
        }
    }
    rl_gxvk *g = create_target(d, pe, 1);
    if (!g) {
        rl_gxvk_destroy(ms);
        return NULL;
    }
    g->ms = ms;
    if (gamecube) {
        g->publishes_samples = true;
        rl_post_msaa_samples(mask);
        if (samples > 1 && !g->ms)
            rl_log(RL_LOG_INFO, "gc-gx", "%ux MSAA unavailable on %s; keeping native EFB", samples, d->name);
    }
    rl_log(RL_LOG_INFO, "gc-gx", "renderer up on %s", d->name);
    return g;
}

rl_gxvk *rl_gxvk_create(void) { return rl_gxvk_create_for(true); }

static void destroy_retired(rlvk_retired *entry);

void rl_gxvk_destroy(rl_gxvk *g)
{
    if (!g)
        return;
    rl_vkdev_reap();
    const rlvk_dev *d = g->d;
    if (g->publishes_samples)
        rl_post_msaa_samples(0);
    if (g->recording)
        flush(g);
    rl_gxvk_destroy(g->ms);
    rlvk_result idle = rl_vkdev_wait_idle(d);
    ok(idle, "vkDeviceWaitIdle");
    /* Vulkan treats DEVICE_LOST as success only for determining whether
     * resources are in use, not for reading back data or recycling them.
     * Other errors establish nothing: try our own fence, if still pending. */
    if (idle != RLVK_SUCCESS && !rl_vkdev_lost() && g->fence_pending) {
        idle = rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &g->fence, 1, UINT64_MAX));
        ok(idle, "vkWaitForFences during teardown");
    }
    if (idle == RLVK_SUCCESS || rl_vkdev_lost())
        g->fence_pending = false;
#if defined(__linux__)
    finish_copies(g);
#endif
    if (g->fence_pending) {
        rl_log(RL_LOG_ERROR, "gc-gx", "Vulkan completion is unknown; deferring destruction to the device reaper");
        rl_vkdev_retire(&g->retired, destroy_retired);
        return;
    }
    destroy_retired(&g->retired);
}

static void destroy_retired(rlvk_retired *entry)
{
    rl_gxvk *g = (rl_gxvk *)entry;
    const rlvk_dev *d = g->d;
#if defined(__linux__)
    g->fence_pending = false;
    finish_copies(g); /* Already stopped; free any snapshots that were still in flight. */
#endif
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
    arena_free(d, &g->vtx);
    arena_free(d, &g->regs);
    rl_vkdev_buf_free(d, &g->feedback);
    rl_vkdev_buf_free(d, &g->feedback_host);
    arena_free(d, &g->stage);
    rl_vkdev_buf_free(d, &g->rb);
    if (g->fence)
        d->vkDestroyFence(d->device, g->fence, NULL);
    if (g->cpool)
        d->vkDestroyCommandPool(d->device, g->cpool, NULL);
    arena_free(d, &g->sets);
    if (g->copy_pipe)
        d->vkDestroyPipeline(d->device, g->copy_pipe, NULL);
    if (g->resolve_pipe)
        d->vkDestroyPipeline(d->device, g->resolve_pipe, NULL);
    if (g->clear_pipe)
        d->vkDestroyPipeline(d->device, g->clear_pipe, NULL);
    if (g->clear_pool)
        d->vkDestroyDescriptorPool(d->device, g->clear_pool, NULL);
    if (g->clear_layout)
        d->vkDestroyPipelineLayout(d->device, g->clear_layout, NULL);
    if (g->clear_dsl)
        d->vkDestroyDescriptorSetLayout(d->device, g->clear_dsl, NULL);
    if (g->layout)
        d->vkDestroyPipelineLayout(d->device, g->layout, NULL);
    if (g->dsl)
        d->vkDestroyDescriptorSetLayout(d->device, g->dsl, NULL);
    if (g->fb)
        g->f.vkDestroyFramebuffer(d->device, g->fb, NULL);
    if (g->rp)
        g->f.vkDestroyRenderPass(d->device, g->rp, NULL);
    if (g->f.vkDestroyImageView) {
        image_free(g, &g->plane.img, &g->plane.mem, &g->plane.view);
        image_free(g, &g->dummy.img, &g->dummy.mem, &g->dummy.view);
        for (int k = 0; k < 2; k++)
            image_free(g, &g->efb[k], &g->efb_mem[k], &g->efb_view[k]);
    }
    free(g->sync_rows.data);
    free(g->worker_rows.data);
    free(g->frame);
    free(g->last_regs);
    pthread_mutex_destroy(&g->lock);
    free(g);
}