/**
 * @file nvn_vk.h
 * @brief What the NVN2 layer's Vulkan files (nvn_vk.c, nvn_draw.c) share:
 * the host device, host images and the replay state of a queue.
 */
#ifndef RELIFT_NVN_VK_H
#define RELIFT_NVN_VK_H

#include "nvn_priv.h"
#include "gpumem.h"
#include "gpustate.h"
#include "nvn_watch.h"
#include "nvn_rec.h"
#include "vkf.h"
#include "nvn_subgroup.h"

#include <relift/upscale.h>

#include <pthread.h>

/**
 * @brief The stable identity of a shader module: a program's module, or one of its variants, keeps its id for the run
 * though its VkShaderModule handle is destroyed after pipelines are made from it and remade when one is needed again.
 * 0 is none (nvn_module_acquire gives the handle of an id).
 */
typedef uint64_t nvn_shader_id;

/**
 * @brief Whether the layer counts its host Vulkan calls by command (set with the GPU profile, setting gpu.profile),
 * and the counts since the start: nvn_vk_calls by vkg_cmd, the NVN commands replayed and the draws made.
 */
extern uint32_t nvn_vk_count_on;
extern uint64_t nvn_vk_calls[VKG_COUNT], nvn_vk_count_cmds, nvn_vk_count_draws;

/* Unclassified device commands may access memory. Pay a deferred guest barrier before encoding them. */
#define NVN_VK_TRACK_CMD(name)                                                                                         \
    (__builtin_strncmp(#name, "vkCmd", 5) == 0 && __builtin_strncmp(#name, "vkCmdBind", 9) != 0 &&                        \
     __builtin_strncmp(#name, "vkCmdPushConstants", 18) != 0 && __builtin_strncmp(#name, "vkCmdWriteTimestamp", 19) != 0 && \
     VKG_##name != VKG_vkCmdBeginDebugUtilsLabelEXT && VKG_##name != VKG_vkCmdInsertDebugUtilsLabelEXT &&                 \
     VKG_##name != VKG_vkCmdEndDebugUtilsLabelEXT)
#define VK(name) ((PFN_##name)(NVN_VK_TRACK_CMD(name) ? nvn_vk_before_cmd(VKG_##name) : (void)0, nvn_vk_fn(VKG_##name)))

/**
 * @brief The most batches recorded or in flight at once. The layer records the next batch into a free slot while the
 * host device runs the ones before from the others, as the console's CPU builds commands while its GPU runs earlier
 * ones; a console submit never waits for an old batch, its queue holds what the game's command memory holds. So the
 * slots in use grow on demand: when the next slot's batch has not finished, a new slot is made (its upload arena and
 * descriptor pool on first use) up to this many, and only then does a submit wait for the oldest batch. A build may
 * set its own count.
 */
#ifndef NVN_SLOTS
#define NVN_SLOTS 16u
#endif
#define MAX_RT 8u
/** @brief Graphics, compute, task and mesh stages, in NVNshaderStage order. */
#define NVN_STAGES 8u
/** @brief The viewports a shading-rate palette can be given for. */
#define NVN_SHADING_VIEWPORTS 16u
/** @brief Uniform buffer slots of a stage (c[3] to c[16]). */
#define NVN_UBO_SLOTS 14u
/** @brief Bytes of a stage's driver bank c[2] the layer keeps: bound texture handles from 0x20, 8 bytes apart. */
#define NVN_BANK2_BYTES 0x968u
/**
 * @brief Byte of a compute program's driver bank c[0] where the dispatch's group counts x, y and z start (u32 each,
 * to 0x10): the light-cluster builder of one game linearizes its group id as (z * c[0][8] + y) * c[0][4] + x into
 * buffers of x * y * z cells that its lighting pass indexes in the same order.
 */
#define NVN_C0_GROUPS 0x4u
/** @brief Where a CUDA kernel's c[0] holds its parameters, and the local window it gets at c[0] byte 0x28 (the translator's default local words, times 4). */
#define NVN_CUDA_PARAMS 0x160u
#define NVN_CUDA_LOCAL_BYTES 0x1000u
/** @brief Offset in c[2] of the handle bound to texture slot 0 (nvnCommandBufferBindTexture, sdk 0x6022e0). */
/** @brief Bytes of a graphics stage's driver bank c[0] the layer fills. */
#define NVN_GFX_C0_BYTES 0x1000u
#define NVN_BANK2_TEXTURES 0x20u
/**
 * @brief Offsets in c[2] of the handle bound to separate texture slot 0 and to separate sampler slot 0, and the
 * slots of each (nvnCommandBufferBindSeparateTexture and BindSeparateSampler write method 0x8e3 at 0x168 + 8 * slot
 * and 0x568 + 8 * slot in both NVN1 16.2.0 and NVN2 22.2.0 drivers).
 */
#define NVN_BANK2_SEPARATE_TEXTURES 0x168u
#define NVN_BANK2_SEPARATE_SAMPLERS 0x568u
#define NVN_SEPARATE_SLOTS 128u
/** @brief Offset in c[2] of the handle bound to image slot 0 of a graphics stage (nvnCommandBufferBindImage, sdk 0x67ea20: method 0x8e3 at 0x120 + 8 * slot). */
#define NVN_BANK2_IMAGES 0x120u
#define NVN_VERTEX_BUFFERS 16u
/** @brief NVNtextureTarget of a buffer texture: a host 1D image the layer refills from its storage at each use. */
#define NVN_TARGET_BUFFER 10u
/** @brief NVNtextureTarget of a cubemap (six layers) and a cubemap array (depth layers, six per cube). */
#define NVN_TARGET_CUBEMAP 8u
/** @brief NVNtextureTarget of a 3D texture. */
#define NVN_TARGET_3D 2u
/** @brief NVNtextureTarget of a multisample 2D texture and a multisample 2D array (depth layers). */
#define NVN_TARGET_2D_MULTISAMPLE 5u
#define NVN_TARGET_2D_MULTISAMPLE_ARRAY 6u
#define NVN_TARGET_CUBEMAP_ARRAY 9u
/** @brief Pushed constant slots of a stage and bytes of each (the driver clamps a push to 0x100 bytes). */
#define NVN_PUSH_SLOTS 4u
#define NVN_PUSH_BYTES 0x100u
/** @brief Graphics push constant slots (the driver keeps slot & 7); every graphics stage reads slot n as c[24 + n]. */
#define NVN_GFX_PUSH_SLOTS 8u
#define NVN_GFX_PUSH_BANK 24u
/** @brief GPU counter types 0 (timestamp) to 14 (transform feedback primitives written); 15 (ZCull statistics) is not counted. */
#define NVN_COUNTERS 15u
#define NVN_COUNTER_ZCULL 15u
/** @brief NVNcounterType of a timestamp taken at the top of the pipe. */
#define NVN_COUNTER_TIMESTAMP_TOP 16u
/** @brief NVNcounterType of the samples passed (occlusion). */
#define NVN_COUNTER_SAMPLES_PASSED 1u
/** @brief The compute stage's NVNshaderStage, and its storage buffer slots. */
/** @brief The vertex stage, stage 0. */
#define NVN_STAGE_VERTEX 0u
#define NVN_STAGE_COMPUTE 5u
/** @brief VK_EXT_mesh_shader's shader stage bits, which the generated headers do not hold. */
#define VK_SHADER_STAGE_TASK_BIT_EXT 0x40u
#define VK_SHADER_STAGE_MESH_BIT_EXT 0x80u
/** @brief The task and mesh stages' NVNshaderStage (NVN2): the draw's programs when a game draws mesh tasks. */
#define NVN_STAGE_TASK 6u
#define NVN_STAGE_MESH 7u
#define NVN_STORAGE_SLOTS 16u
/** @brief Image (and compute texture) slots of a stage. */
#define NVN_IMAGE_SLOTS 32u
#define NVN_VERTEX_ATTRIBS 16u
/** @brief Bindings of set 0 (user banks) each stage owns: stage s's bank c[3 + n] is binding 22 s + n. */
#define USER_BINDINGS 22u
/** @brief Bindings of set 1 (driver banks) each stage owns: stage s's bank c[n] is binding 4 s + n. */
#define DRIVER_BINDINGS 4u
/** @brief First binding of set 1 that holds a storage buffer slot (the translator's SLOT_BINDING_BASE). */
#define NVN_SLOT_BINDING_BASE 64u
/** @brief The binding of set 1 that holds stage s's storage buffer slots, an array of NVN_STORAGE_SLOTS (slot k is element k). */
static inline uint32_t nvn_slot_binding(uint32_t s) { return NVN_SLOT_BINDING_BASE + s; }
/** @brief The translator's POOL_SET, POOL_ARRAY_BINDING, POOL_TABLE_BINDING, POOL_SEARCH_STEPS, POOL_TABLE_FIRST and POOL_TABLE_STRIDE (see nvn_pools.c). */
#define NVN_POOL_SET 4u
#define NVN_POOL_ARRAY_BINDING 0u
#define NVN_POOL_TABLE_BINDING 1u
#define NVN_POOL_SEARCH_STEPS 16u
#define NVN_POOL_TABLE_FIRST 4u
#define NVN_POOL_TABLE_STRIDE 4u
/** @brief The translator's POOL_TOP_SHIFT, POOL_TOP_BITS, POOL_REGION_SHIFT and POOL_CHUNK_SHIFT: the pool table's index (nvn_pool_index). */
#define NVN_POOL_TOP_SHIFT 30u
#define NVN_POOL_TOP_BITS 13u
#define NVN_POOL_REGION_SHIFT 21u
#define NVN_POOL_CHUNK_SHIFT 16u
/** @brief Words of a pool table kept for its index after the pieces. */
#define NVN_POOL_INDEX_WORDS (1u << 18)
/**
 * @brief The translator's POOL_PAGE_SHIFT, POOL_ENTRY_WORDS, POOL_FAN_BITS and POOL_PAGE_DIR_MISS: the dense page
 * cache after the index (nvn_pool_pages). On a miss graphics uses the full-width piece index. A directory word
 * per 1 << NVN_POOL_TOP_SHIFT bytes names the word its block starts at (else NVN_POOL_PAGE_DIR_MISS); after the
 * directory one all-zero entry (no piece). A block has an entry of NVN_POOL_ENTRY_WORDS words per 1 << NVN_POOL_PAGE_SHIFT
 * bytes. An entry for [s, s + (1 << S)) with at most one piece start past s holds, for the bytes below its split (word
 * 6) and from it: the search's piece's descriptor slot, that descriptor's byte at s and the end of its hits (words 0-2
 * and 3-5). An entry with two or more starts past s names in word 7 its 1 << NVN_POOL_FAN_BITS children, entries of
 * 1 << (S - NVN_POOL_FAN_BITS) bytes, taken from NVN_POOL_PAGE_GROUPS groups.
 */
#define NVN_POOL_PAGE_SHIFT 16u
#define NVN_POOL_PAGE_DIR_MISS 1u
#define NVN_POOL_ENTRY_WORDS 8u
#define NVN_POOL_FAN_BITS 4u
/** @brief Blocks (units some piece overlaps) and child groups a page table has room for. */
#define NVN_POOL_PAGE_BLOCKS 16u
#define NVN_POOL_PAGE_GROUPS 4096u
/** @brief Page entries of a block: the entries of one directory unit. */
#define NVN_POOL_PAGES_PER_BLOCK (1u << (NVN_POOL_TOP_SHIFT - NVN_POOL_PAGE_SHIFT))
/** @brief Words of a child group. */
#define NVN_POOL_GROUP_WORDS (NVN_POOL_ENTRY_WORDS << NVN_POOL_FAN_BITS)
/** @brief Words of the page table: the directory, the no-piece entry, the blocks, the child groups. */
#define NVN_POOL_PAGE_WORDS                                                                                     \
    ((1u << NVN_POOL_TOP_BITS) + NVN_POOL_ENTRY_WORDS +                                                         \
     NVN_POOL_PAGE_BLOCKS * NVN_POOL_ENTRY_WORDS * NVN_POOL_PAGES_PER_BLOCK +                                     \
     NVN_POOL_PAGE_GROUPS * NVN_POOL_GROUP_WORDS)
/** @brief The translator's COMPUTE_BASE_BINDING: binding NVN_COMPUTE_BASE_BINDING + offset / 8 of set 1 is the compute base at c[0] byte offset. */
#define NVN_COMPUTE_BASE_BINDING 128u
/** @brief The translator's COMPUTE_BASE_BYTES: compute bases lie below this c[0] byte. */
#define NVN_COMPUTE_BASE_BYTES 0x800u
/** @brief The translator's COMPUTE_BASE_TABLE_BINDING: set 1's uniform buffer of where each compute base's descriptor starts. */
#define NVN_COMPUTE_BASE_TABLE_BINDING 80u

/** @brief A texture's host image. */
typedef struct vimg {
    uint64_t storage;
    nvn_tex_desc d;
    /** @brief The serial of the memory pool d.pool names when the image was made (nvn_obj_serial), 0 for none. */
    uint64_t pool_serial;
    VkFormat format;
    VkImageAspectFlags aspect;
    /** @brief An ASTC texture the host device cannot sample: the image holds its decoded RGBA8 texels. */
    bool decoded;
    /** @brief The image was made with storage usage (an uncompressed color format). */
    bool storage_ok;
    /** @brief A decoded ASTC image made with storage usage for the GPU decoder (nvn_astc_gpu.c). */
    bool astc_store;
    /** @brief A decoded ASTC image held as BC3 (gpu.compress_textures): lossy, a quarter of the RGBA8 memory. */
    bool bc3;
    VkImageUsageFlags usage;
    uint64_t written;
    /** @brief The write-tracking stamp (nvn_watch_now) at its last GPU write: a guest CPU write after it supersedes it. */
    uint64_t gpu_wstamp;
    /** @brief The guest CPU wrote its storage after gpu_wstamp (nvn_vk.c cpu_superseded): its bytes are never written back. */
    bool cpu_newer;
    /** @brief A texture was made over its storage after the GPU wrote it (nvn_vk_arm_aliases): its pages are watched exactly. */
    bool alias_armed;
    /** @brief Its first GPU write looked for a texture the GPU never wrote over its storage (nvn_vk_written). */
    bool alias_checked;
    /** @brief Armed by nvn_vk_arm_idle (not drawn for a present), so its next draw disarms it; and the present of its last draw. */
    bool armed_idle;
    uint64_t drawn_present;
    /** @brief wb_open opened its pages for a CPU copy; write_back arms them again after it. */
    bool wb_opened;
    uint64_t drawn;
    struct {
        VkRect2D rect;
        uint32_t level, layer, layers;
    } overwrite;
    bool black_border;
    VkRect2D damage;
    /** @brief The write stamp its bytes were last written back to its storage at (0 for never), and that write-back's number. */
    uint64_t wb_written, wb_seq;
    bool sync_pending;
    /** @brief Its index + 1 in the list of images the GPU has written (nvn_vk_unsaved_over searches it), 0 when not in it. */
    uint32_t written_at;

    /**
     * @brief The other images over any byte of its storage, in g.images order: current while alias_epoch is
     * g.alias_epoch + 1 (an image made since adds itself; a retired image is taken out of every current list with
     * RELIFT_NVN_ALIAS_KEEP, and makes every list be listed again without it).
     */
    struct vimg **aliases;
    uint32_t naliases;
    uint64_t alias_epoch;
    /** @brief The hash of its storage when last filled, and the frame (presents + 1) it was last checked in. */
    uint64_t hash, hash_frame;
    /** @brief Set when the image was refilled without hashing its bytes (RELIFT_NVN_GPU_REFILL): hash is stale. */
    bool hash_unknown;
    /** @brief Write tracking of the storage's whole pages, and the hash of the bytes beside them (nvn_watch.h). */
    nvn_watch watch;
    uint64_t edge_hash;
    /** @brief For a buffer texture in an imported pool: the write stamp last copied into the pool's bytes. */
    uint64_t flushed;
    /** @brief For an image whose pool is gone: the batch serial (nvn_vk_submitted) that must finish before it is freed. */
    uint64_t retire_after;
    VkImage image;
    VkDeviceMemory memory;
    /** @brief The device memory bound to image, in bytes (0 before it is bound). */
    VkDeviceSize memory_size;
    int32_t reuse_type;
    int32_t memory_type;
    uint8_t memory_purpose;
    VkImageView view;
    /** @brief Views of single levels and of count layers (depth slices of a 3D image) from layer, for render targets. */
    struct vsub {
        uint32_t level, layer, count;
        VkImageView view;
        /** @brief The view's format when it is not the image's, else VK_FORMAT_UNDEFINED. */
        VkFormat format;
    } *sub;
    uint32_t nsub, capsub;
    /** @brief Sampling views by VkImageViewType (1D to cube array), made when first asked for. */
    VkImageView views[7];
    /**
     * @brief Views the texture set binds through a texture view or as a storage image, by their whole create info
     * (type, format, swizzle, subresource range, usage): made the first time, destroyed with the image.
     */
    struct vkept {
        VkImageViewType type;
        VkFormat format;
        VkComponentMapping comp;
        VkImageSubresourceRange range;
        VkImageUsageFlags usage;
        VkImageView view;
    } *kept;
    uint32_t nkept, capkept;
    /** @brief The view a shading-rate image is bound through (nvn_vk_rate_view), made when first asked for. */
    VkImageView rate_view;
    /** @brief KHR conversion resources, retired with the source image. */
    struct rate_copy *rate_copy;
    /** @brief The texture set keeps it for a registered texture's id (nvn_texset_sync_registered). */
    bool synced;
    /**
     * @brief In memory outside the device, which the device samples over the bus: made by the registered sync alone (a
     * decoded ASTC image, or any with RELIFT_NVN_SYNC_SYSMEM), or a decoded ASTC image moved back by nvn_vk_demote_idle;
     * the first lookup by any other path moves it into device memory (nvn_vk_to_device).
     */
    bool sysmem;
    /** @brief What the image was made with (pNext NULL): a move to device memory makes its twin from it. */
    VkImageCreateInfo ci;
    /** @brief The present it was made in, and the present of its last use (a read through sync_alias or a bind as a target). */
    uint64_t made_present, used_present;
    /**
     * @brief The present of its last use by anything but the registered sync (a draw's bind, a copy, a target): a decoded
     * ASTC image unused that long goes back to system memory (nvn_vk_demote_idle). 0 for one the sync made and nothing
     * else used yet.
     */
    uint64_t hot_present;
    /** @brief For a multisample image: what its sample moves keep (nvn_msaa.c), made at its first move. */
    struct nvn_msaa_img *msaa;
    /** @brief For a depth image: the color twin its GPU moves go through (nvn_untile.c), made at its first move. */
    struct nvn_depth_twin *dtwin;
} vimg;

/** @brief A render target: one level and layer of an image. */
typedef struct rt {
    vimg *v;
    /** @brief The level and first layer drawn to, and the layers from there a layered draw reaches (the view's, else the rest of the image). */
    uint32_t level, layer, layers;
    VkImageView view;
    /** @brief The format the target is drawn in: its image's, or an sRGB or linear twin a texture view names. */
    VkFormat format;
} rt;

/**
 * @brief The texture ad that a view of a block-compressed texture d in an uncompressed color format of the block's
 * size draws into: one texel per block over the same storage and layout (a game that compresses on the GPU draws the
 * blocks of a BC texture as the texels of an integer texture). Single-level textures only, and false when the
 * layout of ad does not fill the same bytes as d.
 */
bool nvn_vk_block_alias(const nvn_tex_desc *d, uint32_t view_format, nvn_tex_desc *ad);

/**
 * @brief Whether a texture view of target view_target can name a render target over a texture of target tex_target:
 * the same target, or another of its shape family (1D; single-sample 2D, rectangle, 2D array, cubemaps and 3D; 2D
 * multisample and its array), never a 3D view of a non-3D texture. *single is true when the view draws only its first
 * layer (a 1D, 2D, rectangle or 2D multisample view of a layered texture).
 */
bool nvn_vk_rt_view_target(uint32_t tex_target, uint32_t view_target, bool *single);

/**
 * @brief Whether the ncolor color slots color and the depth target bind no texture at all (every slot NULL), so a
 * draw renders without attachments over the viewport, as with no slots.
 */
bool nvn_vk_no_targets(uint32_t ncolor, const rt *color, const vimg *depth);

/** @brief A host-visible buffer, mapped. */
typedef struct staging {
    VkBuffer buf;
    VkDeviceMemory memory;
    uint8_t *map;
    uint64_t size;
} staging;

/**
 * @brief Every extension vkCmd* the layer calls through a pointer of its own (g.<name>), not through VK(): name and
 * parameters. The recorder (nvn_rec.c) gives each an encoder, t_<name>, which a batch's calls go through in order with
 * the rest; an entry without one does not compile, and a pointer to a vkCmd* declared anywhere else in the device
 * struct fails nvn_recorder_encodes_every_extension_command. vkCmdDrawMeshTasksIndirect(Count)EXT need
 * bufferDeviceAddress and multiDrawIndirect too (the count form drawIndirectCount), for an indirect mesh draw on the
 * device (nvn_draw.c, draw_mesh_indirect).
 */
#define NVN_EXT_CMDS(X)                                                                                                \
    X(bind_shading_rate_image, (VkCommandBuffer, VkImageView, VkImageLayout))                                          \
    X(set_shading_rate_palette, (VkCommandBuffer, uint32_t, uint32_t, const void *))                                    \
    X(begin_cond, (VkCommandBuffer, const void *))                                                                     \
    X(end_cond, (VkCommandBuffer))                                                                                     \
    X(draw_mesh_tasks, (VkCommandBuffer, uint32_t, uint32_t, uint32_t))                                                \
    X(draw_mesh_indirect, (VkCommandBuffer, VkBuffer, VkDeviceSize, uint32_t, uint32_t))                               \
    X(draw_mesh_indirect_count, (VkCommandBuffer, VkBuffer, VkDeviceSize, VkBuffer, VkDeviceSize, uint32_t, uint32_t)) \
    X(bind_xfb, (VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *, const VkDeviceSize *))   \
    X(begin_xfb, (VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *))                        \
    X(end_xfb, (VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *)) \
    X(write_marker, (VkCommandBuffer, uint32_t, VkBuffer, VkDeviceSize, uint32_t))            \
    X(set_checkpoint, (VkCommandBuffer, const void *))                                        \
    X(draw_indirect_byte_count, (VkCommandBuffer, uint32_t, uint32_t, VkBuffer, VkDeviceSize, uint32_t, uint32_t))
/** @brief A struct field of an NVN_EXT_CMDS entry. */
#define NVN_EXT_CMD_FIELD(name, params) void(*name) params;

/** @brief The host device and what lives as long as it. */
typedef struct nvn_vkdev {
    pthread_once_t once;
    pthread_mutex_t lock;
    bool ok;
    bool dev_made;
    bool depth_clip_control;
    bool depth_clip_enable, depth_zero_one;
    /** @brief The device can clamp fragment depth to the viewport range instead of clipping it (depthClamp). */
    bool depth_clamp;
    /** @brief Line widths other than 1 are allowed (wideLines). */
    bool wide_lines;
    float line_min, line_max, line_step;
    /** @brief The device has the depth bounds test (depthBounds). */
    bool depth_bounds;
    /** @brief VK_EXT_conservative_rasterization is on: nvnCommandBufferSetConservativeRasterEnable is honored. */
    bool conservative_raster;
    /**
     * @brief The host rasterizes multisample draws at Vulkan's standard sample positions. NVN's defaults are those
     * same positions for 2, 4, 8 and 16 samples: the driver's BindMultisampleState writes them, in 1/16 pixel, to
     * SET_ANTI_ALIAS_SAMPLE_POSITIONS (NVC797 0x11e0, clc797.h) from its tables at sdk 0xc94fa8 to 0xc95008
     * (SDK 22.2.8 driver).
     */
    bool standard_samples;
    /** @brief The device shades per sample, and writes storage images declared without a format. */
    bool sample_shading, formatless_write;
    /**
     * @brief VK_EXT_sample_locations is on and places custom sample locations exactly on NVN's 1/16 pixel grid
     * (sampleLocationSubPixelBits of at least 4, a coordinate range of [0, 15/16] or wider) for the sample counts in
     * sample_location_counts.
     */
    bool sample_locations;
    uint32_t sample_location_counts;
    /** @brief Counts whose per-count host grid supports the full NVN sample pattern. */
    uint32_t sample_grid_counts;
    /**
     * @brief VK_NV_framebuffer_mixed_samples and VK_NV_fragment_coverage_to_color are on: NVIDIA's own target
     * independent rasterization (more raster samples than color samples, coverage modulation) and coverage to color,
     * the hardware states NVN's multisample state sets (nvn_tir).
     */
    bool mixed_samples, coverage_to_color;
    /** @brief VK_NV_coverage_reduction_mode with its feature: a pipeline can truncate coverage instead of merging it. */
    bool coverage_reduction;
    /**
     * @brief The device is NVIDIA's: its alpha to coverage is the console GPU's dithered one (measured on the RTX 3090
     * by test_nvn_a2c.c: 4n coverage levels spread over a 2x2 pixel footprint, the footprint the driver selects
     * with dither on, SET_ALPHA_TO_COVERAGE_DITHER_CONTROL PIXELS_2X2, clc797.h).
     */
    bool nvidia;
    /**
     * @brief The device renders in immediate mode (NVIDIA, AMD or Intel desktop vendor ids), not a tiler: an in-pass
     * timestamp follows the draws recorded before it.
     */
    bool immediate;
    /** @brief Conservative rasterization footprint and post-snap compatibility, in pixels. */
    float conservative_base, conservative_extra_max, conservative_step;
    uint32_t subpixel_bits;
    bool conservative_points_lines, conservative_degenerate_triangles, conservative_degenerate_lines;
    /** @brief Native viewport swizzles and indexed viewport support, respectively. */
    bool viewport_swizzle, multi_viewport;
    /** @brief Packed guest color formats with exact host bit order and attachment support. */
    bool a4b4g4r4_exact, a1b5g5r5_exact;
    /** @brief VK_EXT_provoking_vertex is on with provokingVertexLast; whether the last-vertex mode without it was warned of. */
    bool provoking_last, provoking_warned;
    uint32_t max_vertex_divisor;
    bool divisor_first_instance;
    /** @brief VK_EXT_robustness2 nullDescriptor is on: a descriptor can be written with no image view. */
    bool null_descriptor;
    /** @brief Graphics pipelines can be linked from libraries (VK_EXT_graphics_pipeline_library with fast linking). */
    bool gpl;
    /** @brief The pipeline leaves the host's alpha-to-coverage enable to the command buffer. */
    bool dynamic_a2c;
    /** @brief Depth clamp is a draw command rather than baked pre-raster state. */
    bool dynamic_depth_clamp;
    /** @brief Whether imports can take back the device address of an earlier import (bufferDeviceAddressCaptureReplay). */
    bool address_replay;
    /** @brief Occlusion and pipeline statistics queries (all graphics stages, precise samples) work, and can be reset from the host. */
    bool query_ok, occlusion_precise;
    /** @brief VK_EXT_mesh_shader is on with task and mesh shaders: the native back end of task and mesh programs runs. */
    bool mesh_shader;
    nvn_subgroup_policy subgroup;
    VkShaderStageFlags subgroup_rejected;
    /**
     * @brief VK_NV_shading_rate_image is on with 16x16 texels and 16 palette entries: a shading-rate image and its
     * palettes run as the console's (nvn_draw.c, shading_rate).
     */
    bool shading_rate_image;
    /** @brief Supported NV palette bits per log2(sample count), zero without KHR attachment support. */
    uint32_t khr_rates[7];
    /** @brief The device has geometry shaders (geometryShader) and tessellation shaders (tessellationShader). */
    bool geometry_shader, tessellation_shader;
    /** @brief VK_AMD_buffer_marker / VK_NV_device_diagnostic_checkpoints are enabled (GPU breadcrumbs, nvn_crumb.c). */
    bool buffer_marker, checkpoints;
    bool crumb_extensions;
    /** @brief VK_EXT_device_fault's deviceFault is on: a lost device reports what faulted. */
    bool device_fault;
    /** @brief maxStorageBufferRange and maxDrawIndexedIndexValue of the device. */
    uint32_t max_storage_range, max_index_value;
    /** @brief maxPerStageDescriptorStorageBuffers of the device (31 on MoltenVK). */
    uint32_t max_stage_storage;
    /** @brief maxPerStageDescriptorUniformBuffers of the device (31 on MoltenVK). */
    uint32_t max_stage_uniform;
    /** @brief maxComputeSharedMemorySize of the device, in bytes. */
    uint32_t max_compute_shared;
    /** @brief VkPhysicalDeviceLimits::minStorageBufferOffsetAlignment. */
    uint64_t storage_align;
    /** @brief VkPhysicalDeviceLimits::minUniformBufferOffsetAlignment. */
    uint64_t uniform_align;
    uint64_t uniform_range_align;
    /**
     * @brief VK_EXT_conditional_rendering's conditionalRendering is on with buffer device addresses, and its
     * commands: a conditional render enable whose counters only the device knows is decided on the device.
     */
    bool cond_render;
    /** @brief Formatless custom borders, and space for a separate integer sampler bank. */
    bool custom_border, integer_sampler_bank;
    bool asr_supported;
    /** @brief Enabled device anisotropy limit, or 1 when the feature is unavailable. */
    float max_anisotropy;
    /** @brief bufferDeviceAddress and multiDrawIndirect are on; maxDrawIndirectCount of the device. */
    bool bda, multi_draw_indirect, draw_indirect_count, indirect_first_instance;
    uint32_t task_limits[4], mesh_limits[4];
    uint32_t max_draw_indirect;
    uint32_t max_vertex_output_components;
    /** @brief VK_EXT_transform_feedback's transformFeedback is on, with its commands (nvn_xfb.c). */
    bool transform_feedback;
    /** @brief Optional stream queries and byte-count draw limit (zero without transformFeedbackDraw). */
    bool xfb_queries;
    uint32_t xfb_draw_stride_limit;
    /** @brief The extension commands (NVN_EXT_CMDS); NULL when not loaded. */
    NVN_EXT_CMDS(NVN_EXT_CMD_FIELD)
    /** @brief VK_EXT_external_memory_host is on, with its pointer alignment. */
    bool host_import;
    uint64_t import_align;
    /** @brief VK_EXT_map_memory_placed is on with memoryMapPlaced and memoryUnmapReserve, with its placement alignment. */
    bool placed;
    uint64_t placed_align;
    vkf_fns fns;
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice dev;
    uint32_t family;
    VkQueue queue;
    bool sparse_mirrors, sparse_mirrors_wide;
    VkCommandPool pool;
    /** @brief The slot being recorded into (see nvn_vk_submit) and its command buffer and fence, of cbs and fences. */
    uint32_t slot;
    VkCommandBuffer cb;
    VkFence fence;
    VkCommandBuffer cbs[NVN_SLOTS];
    VkFence fences[NVN_SLOTS];
    /** @brief Nanoseconds per GPU timestamp tick; 0 when the queue has no timestamps. */
    double timestamp_period_ns;
    /** @brief Whether nvn_vk_calibrate reads the GPU clock and the guest clock at one moment. */
    bool calibrated;
    /** @brief VK_KHR_pipeline_executable_properties is on (RELIFT_PIPE_STATS=1): pipelines are made with statistics capture. */
    bool pipe_exec;
    /** @brief VK_KHR_performance_query is on (RELIFT_GPU_COUNTERS is set). */
    bool perf_query;
    /**
     * @brief A timeline semaphore that reaches each batch's value (timeline_value after a submit), so a thread other
     * than the one that submits can wait for a batch without the fence the next submit resets. The batch signals it,
     * or the host after the batch's fence where a GPU signal would wait for the GPU (tl in nvn_vk.c).
     */
    bool timeline_ok;
    /**
     * @brief The texture set's descriptors can be written while a batch that does not use them runs; without it every
     * batch counts as a writer, so replay waits for the one in flight as with one slot.
     */
    bool unused_while_pending;
    VkSemaphore timeline;
    uint64_t timeline_value;
    /** @brief Whether the host signals timeline_value once its batch's fence signals, not the batch (see tl). */
    bool timeline_host;
    VkPhysicalDeviceMemoryProperties memprops;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    /** @brief Every host image, capimages of room; there is no limit but memory. */
    vimg **images;
    uint32_t capimages;
    uint32_t nimages;
    /** @brief nvn_obj_pools_removed when images were last checked for a removed pool (nvn_vk_retire_images). */
    uint64_t pools_seen;
    /** @brief Images of removed pools, waiting for the last batch that may use them before they are freed. */
    vimg **retired;
    uint32_t nretired, capretired;
    /** @brief The running count vimg.written takes its values from. */
    uint64_t write_stamp;
    /** @brief Counts the changes of the set of host images (one made, or some retired). */
    uint64_t image_epoch;
    /** @brief Counts the retirements of host images: an image's alias list (vimg.aliases) is current while its
     * alias_epoch equals it; a new image adds itself to the current lists it overlaps. */
    uint64_t alias_epoch;
    uint64_t presents;
    /** @brief The host device runs on the host CPU (VK_PHYSICAL_DEVICE_TYPE_CPU, a software device). */
    bool device_on_cpu;
    /** @brief Guest bytes copied for the commands of the batch being recorded: buffers, indices, constants. */
    staging arena;
    uint64_t arena_used;
    /** @brief Each slot's arena and how much of it its batch used; arena and arena_used are the recording slot's. */
    staging arenas[NVN_SLOTS];
    uint64_t arena_used_of[NVN_SLOTS];
    /** @brief Batch slots made so far (they grow on demand, see NVN_SLOTS) and the most made at once. */
    uint32_t slots_made, slots_peak;
    /** @brief Whether the batch holds a GPU write of guest uniform data that guest memory does not show yet. */
    bool uniform_pending;
    /** @brief The device probes' results, as device.json reports them. */
    nvn_probes probes;
    /**
     * @brief Batches submitted so far. A submit empties the arena and the
     * descriptor pool, so what a command put there before it is gone.
     */
    uint64_t flushes;
    /**
     * @brief Changes at every submit and at every replay range's start and end (nvn_vk.c, ranges): the memos whose hit
     * changes what is recorded (bank uploads, c[0] tables, descriptor sets) key on it, so a hit never reaches back
     * past the range it was made in, and a range's calls depend only on the range.
     */
    uint64_t memo_gen;
    /**
     * @brief The device was made with VK_EXT_fragment_shader_interlock's fragmentShaderPixelInterlock (absent, or
     * RELIFT_NVN_INTERLOCK=fallback, leaves it off): device.json reports it, so ordered pixel locks translate to
     * PixelInterlockOrderedEXT; without it their draws are split (nvn_interlock_prims).
     */
    bool pixel_interlock;
} nvn_vkdev;

extern nvn_vkdev g;

/**
 * @brief A dynamic state of the graphics pipelines that the layer sets only when its value differs from the one the
 * recording command buffer last had set (the shadow is cleared when a command buffer begins or another pipeline
 * takes over the state).
 */
typedef enum nvn_dyn {
    NVN_DYN_VIEWPORT,
    NVN_DYN_VIEWPORT_LAST = NVN_DYN_VIEWPORT + 15,
    NVN_DYN_SCISSOR,
    NVN_DYN_SCISSOR_LAST = NVN_DYN_SCISSOR + 15,
    NVN_DYN_VIEWPORT_COUNT,
    NVN_DYN_STENCIL_COMPARE_FRONT,
    NVN_DYN_STENCIL_COMPARE_BACK,
    NVN_DYN_STENCIL_WRITE_FRONT,
    NVN_DYN_STENCIL_WRITE_BACK,
    NVN_DYN_STENCIL_REF_FRONT,
    NVN_DYN_STENCIL_REF_BACK,
    NVN_DYN_DEPTH_BIAS,
    NVN_DYN_BLEND_CONSTANTS,
    NVN_DYN_LINE_WIDTH,
    NVN_DYN_DEPTH_BOUNDS,
    NVN_DYN_A2C,
    NVN_DYN_DEPTH_CLAMP,
    NVN_DYN_CULL_MODE,
    NVN_DYN_FRONT_FACE,
    NVN_DYN_DEPTH_TEST,
    NVN_DYN_DEPTH_WRITE,
    NVN_DYN_DEPTH_COMPARE,
    NVN_DYN_STENCIL_TEST,
    NVN_DYN_STENCIL_OP_FRONT,
    NVN_DYN_STENCIL_OP_BACK,
    NVN_DYN_DEPTH_BIAS_ENABLE,
    NVN_DYN_RASTERIZER_DISCARD,
    NVN_DYN_COUNT
} nvn_dyn;

/** @brief Whether the n bytes at val differ from the shadow of state (or none is kept); keeps val as the shadow. At most 32 bytes. */
bool nvn_dyn_changed(nvn_dyn state, const void *val, size_t n);
/** @brief Forgets every shadowed value: the next set of each state is made. */
void nvn_dyn_reset(void);
/** @brief The pipeline the bound-state cache holds as bound at at (NULL: none, the next bind is recorded). */
VkPipeline nvn_cmd_held_pipeline(VkPipelineBindPoint at);
/** @brief The ASTC decoder's compute pipeline (NULL until it is up), for tests. */
VkPipeline nvn_astc_gpu_pipeline(void);

/**
 * @brief Binds the command buffer g.cb makes only where it would change what is bound: each of these skips a bind the
 * recording command buffer already holds (the shadow is cleared with the dynamic states, when a command buffer begins
 * or another pipeline takes over the state). Every bind of the layer's command buffer goes through them, so the shadow
 * never misses one.
 */
void nvn_cmd_bind_pipeline(VkPipelineBindPoint at, VkPipeline p);
/** @brief Forgets which pipeline is bound at at: one was bound another way (the recorder's RELIFT_NVN_SPLIT_PIPE). */
void nvn_cmd_forget_pipeline(VkPipelineBindPoint at);
/** @brief Sets [first, first + n) of layout, binding only the span from the first changed set to the last. */
void nvn_cmd_bind_sets(VkPipelineBindPoint at, VkPipelineLayout layout, uint32_t first, uint32_t n, const VkDescriptorSet *sets);
void nvn_cmd_push(VkPipelineLayout layout, VkShaderStageFlags flags, uint32_t nbytes, const void *bytes);
void nvn_cmd_bind_vertex(uint32_t binding, VkBuffer buf, VkDeviceSize off);
void nvn_cmd_bind_index(VkBuffer buf, VkDeviceSize off, VkIndexType type);

/** @brief Producer only: a command was encoded or passed directly to the driver. */
void nvn_vk_command_note(void);
/** @brief A reused command buffer starts with no preceding barrier. */
void nvn_vk_command_begin(void);

/** @brief Orders an unclassified recording command before its encoder runs. */
void nvn_vk_before_cmd(unsigned cmd);

/**
 * @brief A recording context: what recording a batch's commands keeps between commands (the open render pass and
 * compute span, the barrier, bind and dynamic-state dedupe, the barrier owed after uniform updates, the count of
 * recorded calls, the batch's work count). The replay records with its own; a thread that prepares a replay range off
 * the replay thread records with one of these (nvn_vk_rctx_use), started as a copy of the replay's at the range's
 * start (nvn_vk_rctx_copy), and the replay adopts its end state when it joins the range (nvn_vk_rctx_adopt).
 */
typedef struct nvn_rctx nvn_rctx;
nvn_rctx *nvn_vk_rctx_new(void);
void nvn_vk_rctx_free(nvn_rctx *c);
/** @brief Copies context from (NULL: the replay's) into to. */
void nvn_vk_rctx_copy(nvn_rctx *to, const nvn_rctx *from);
/** @brief The calling thread records with c from now (NULL: the replay's context again). */
void nvn_vk_rctx_use(nvn_rctx *c);
/**
 * @brief What in a replay range, replayed in place, would keep a range prepared by another thread on the replay thread:
 * a submit inside it, a guest read of bytes the device writes (a wait or flush), a texture slot taken from the ring,
 * an image made or uploaded, a pipeline made, a mirror sync with mirrors, the counters (NVN_CC_*). Counted per range
 * on the replay thread only (nvn_vk_range_hazard), for the per-present line; it changes nothing replayed.
 */
enum { NVN_HZ_CUT, NVN_HZ_READ, NVN_HZ_SLOT, NVN_HZ_IMAGE, NVN_HZ_PIPELINE, NVN_HZ_MIRROR, NVN_HZ_COUNTERS, NVN_HZ_KINDS };
void nvn_vk_range_hazard(uint32_t kind);
/**
 * @brief The upload arena's buffer as the calling thread's calls name it: the batch's, or, on a thread preparing a range,
 * the virtual buffer its uploads are joined from (nvn_vk_rctx_join_arena rebases it in the range's calls).
 */
#define NVN_VK_VARENA ((VkBuffer)(uintptr_t)0xfff6000000000000ull)
VkBuffer nvn_vk_arena_buf(void);
/** @brief Whether the calling thread prepares a replay range (not the replay's own replay). */
bool nvn_draw_owner_stats(void);
/**
 * @brief On a thread preparing a range: the range needs the replay thread for why (it is replayed there); returns the
 * non-RL_OK code that ends the range's command, with no stop, report or flush (those are the replay thread's).
 */
int nvn_vk_range_fail(const char *why);
/**
 * @brief RL_PENDING (a command that cannot go on now) from file:line; on a thread preparing a range, the range fails
 * naming the place, so a refused range is never unexplained. NVN_PENDING() is it at the caller.
 */
#define NVN_LINE_STR_(n) #n
#define NVN_LINE_STR(n) NVN_LINE_STR_(n)
#define NVN_PENDING() nvn_vk_range_fail("not ready at " __FILE__ ":" NVN_LINE_STR(__LINE__))
/** @brief Where the calling thread's range starts in the arena it uploads to (0 on a range worker's window). */
uint64_t nvn_vk_range_arena_base(void);
/** @brief The batch slot the calling thread's draws make sets for: its range's, or the batch's. */
uint32_t nvn_vk_range_slot(void);
/** @brief A thread begins preparing a range: its draw memos (the set memo) start empty (nvn_draw.c). */
void nvn_draw_range_begin(void);
/** @brief Replay-owner preflight: these draw features keep state outside a disposable segment. */
bool nvn_scene_asked(void);
bool nvn_motion_active(void);
bool nvn_draw_tracing(void);
/** @brief Status copies queued in the recording slot, one per compute-backed mesh draw. */
uint32_t *nvn_vk_mesh_status_count(void);
void nvn_draw_mesh_status_copy(VkBuffer mesh, VkBuffer status);
/**
 * @brief Joins a range's upload window into the batch's arena, where a serial replay would have put it (the next
 * RANGE_ALIGN boundary), with the same dirty tracking, and moves every reference to it in seg's calls to the arena.
 * False when it would not fit (a serial replay would have submitted inside the range) or seg names the window in a call
 * the join cannot move: the range is then replayed in place.
 */
bool nvn_vk_rctx_join_arena(nvn_rctx *c, nvn_rec_seg *seg);
/** @brief Whether nvn_vk_rctx_join_arena would place c's window now (no submit, the same slot and tracking). */
bool nvn_vk_rctx_arena_fits(const nvn_rctx *c);
/** @brief Makes the batch write marks range context c logged, in order, on the replay thread (at the range's join). */
void nvn_vk_rctx_join_marks(const nvn_rctx *c);
/**
 * @brief Test hook: replay ranges go to the worker thread (on 1, off 0, -1 the default) when they hold at least
 * min_draws draws (the default 1, until the hand-off's measured cost per range sets it).
 */
void nvn_vk_par_force(int on, uint32_t min_draws);
#ifdef RL_CHECKS
/** Inject a failure after segment publication and count any serial re-entry. */
unsigned nvn_vk_test_join_failure(bool enable);
/** Negative control for scenario coverage: only allow ranges starting at item 9. */
void nvn_vk_test_prefix_only(bool enable);
/** Flattened scheduler positions in a single short fixture submit. */
typedef struct {
    uint32_t attempted, joined, alias_sync, owner_only;
    bool hold_completion, completed_after_copy;
} nvn_test_ranges;
/** Hold queued counter completions, or release and observe a real completion. */
bool nvn_counters_test_hold(bool hold);
bool nvn_counters_test_predicate_completion(uint64_t at);
bool nvn_counters_test_predicate_capacity(void);
bool nvn_counters_test_predicate_reuse(void);
void nvn_vk_test_ranges(nvn_test_ranges *ranges);
#endif
/** @brief Replay ranges handed to the worker thread, and joined, since the start. */
void nvn_vk_par_counts(uint64_t *tried, uint64_t *joined);
/** @brief Test hook: the newest reason a range handed to the worker thread was refused for (NULL: none yet). */
const char *nvn_vk_par_last_why(void);
/** @brief Whether a range prepared with c needs the replay thread instead, and why. */
bool nvn_vk_rctx_failed(const nvn_rctx *c, const char **why);
/** @brief The replay's context becomes from's (after joining the range from recorded), its call count moved on. */
void nvn_vk_rctx_adopt(const nvn_rctx *from);

/**
 * @brief RELIFT_NVN_TIMELINE's K line for a guest thread's kernel block (hos_block_span's arguments), with the calling
 * guest thread's id, what kind of wait it was and on what. Nothing without the timeline.
 */
void nvn_vk_tline_block(int64_t lo, int64_t mid, int64_t hi);
/** @brief The foreground part of a graphics stage miss, on the same clock as replay and present. */
void nvn_vk_tline_variant(uint64_t start, uint32_t stage, uint64_t module, uint32_t hash, const char *path,
                          uint32_t coverage);
/**
 * @brief Which calibrated-timestamps extension of exts relift enables: 'K' for VK_KHR_calibrated_timestamps, else 'E'
 * for VK_EXT_calibrated_timestamps (the same calls with an EXT suffix; all some drivers carry), else 0.
 */
char nvn_vk_calibrated_pick(const VkExtensionProperties *exts, uint32_t n);
/** @brief Opens the timeline at path instead of RELIFT_NVN_TIMELINE's (NULL closes it); for tests. */
void nvn_vk_tline_open(const char *path);
/** @brief A replay job (J), its caller's wait (A), or a display pacing wait (V) on the host timeline. */
void nvn_vk_tline_span(char kind, int64_t lo, int64_t hi, const char *name);

#ifdef RL_NVN_BEGIN_TEST
bool nvn_vk_test_fail_begin(unsigned nth, void (*unexpected)(unsigned));
extern _Thread_local void (*nvn_vk_test_failed_begin)(unsigned);
void nvn_vk_test_after_failed_begin(unsigned cmd);
#endif

/** @brief Optional host-call statistics only. Dispatch lookup records no command. */
static inline void nvn_vk_note_call(unsigned cmd)
{
#ifdef RL_NVN_BEGIN_TEST
    if (__builtin_expect(nvn_vk_test_failed_begin != NULL, 0))
        nvn_vk_test_after_failed_begin(cmd);
#endif
    if (__builtin_expect(nvn_vk_count_on != 0, 0))
        nvn_stat_add(&nvn_vk_calls[cmd], 1);
}

static inline void (*nvn_vk_fn(unsigned cmd))(void)
{
    nvn_vk_note_call(cmd);
    /* A vkCmd* goes to its encoder, which hands it to the recorder when its batch is recorded with it
     * (nvn_rec.c); a call that must see the recorder's calls made first waits for them. */
    if (nvn_rec_thunks[cmd])
        return nvn_rec_thunks[cmd];
    if (__builtin_expect(__atomic_load_n(&nvn_rec_busy, __ATOMIC_RELAXED) != 0, 0) && nvn_rec_sync_cmds[cmd])
        nvn_rec_sync_call(cmd);
    return g.fns.f[cmd];
}

/** @brief nvnCommandBufferSetRenderEnable and SetRenderEnableConditional's state: draws run, are skipped, or follow two counters. */
#define NVN_RENDER_ALWAYS 0u
#define NVN_RENDER_NEVER 1u
#define NVN_RENDER_IF_EQUAL 2u
#define NVN_RENDER_IF_NOT_EQUAL 3u
/** @brief The identity viewport swizzle (x, y, z, w as +X, +Y, +Z, +W), packed as the driver writes it. */
#define NVN_VIEWPORT_SWIZZLE_IDENTITY 0x6420u

/** @brief Makes the pipeline layouts (nvn_draw.c); false when the device refuses. */
bool nvn_draw_layouts(void);
/** @brief Starts the warm-up of the programs the build and earlier launches name, once (nvn_warm.c); returns when the game may go on. */
void nvn_warm_launch(void);
/**
 * @brief Opens the game's window ahead of its first picture, so the compile screen has somewhere to show; true when a
 * window with a presenter is up (false in a headless run). Any thread.
 */
bool nvn_vk_window_early(void);
/** @brief Brings the host device up if no call has, and makes the pipeline layouts; true when both worked. Safe from any thread. */
bool nvn_vk_ready(void);

/** @brief Draw state a queue keeps across command sets, as the GPU keeps it. */
/** @brief Transform feedback buffers of the GPU. */
#define NVN_XFB_BUFFERS 4u
/** @brief VK_EXT_transform_feedback's buffer usages (the generated headers do not hold the extension). */
#define NVN_BUFFER_USAGE_XFB 0x00000800u
#define NVN_BUFFER_USAGE_XFB_COUNTER 0x00001000u

/** @brief One state getter's answer kept for the stamped bytes it was read from (nvn_draw.c sgetter). */
typedef struct nvn_sdec {
    rl_gen_memo m;
    uint32_t out[4];
    uint64_t ret;
} nvn_sdec;

/**
 * @brief The getters' answers for a queue's bound state objects, each valid while the object's stamp is the one it
 * was read at (RELIFT_NVN_SHADOW_STATE): by render target, polygon (cull, front, mode, offset enables), depth (test,
 * write, func, stencil test), stencil faces 1 and 2, vertex attribute and stream.
 */
typedef struct nvn_state_dec {
    nvn_sdec cmask[MAX_RT], benable[MAX_RT], bfunc[MAX_RT], bequ[MAX_RT], badv[MAX_RT];
    nvn_sdec poly[4], depth[4], sop[2], sfunc[2], alpha;
    nvn_sdec afmt[NVN_VERTEX_ATTRIBS], astream[NVN_VERTEX_ATTRIBS];
    nvn_sdec stride[NVN_VERTEX_BUFFERS], div[NVN_VERTEX_BUFFERS];
} nvn_state_dec;

/**
 * @brief Render-rebuild S1 counters (R0), always on, read per present: guest getter calls replay made, vertex draws,
 * fixed_state runs, getter answers read through a getter because their stamp had none kept (decodes), and, in
 * RELIFT_NVN_SHADOW_STATE=check, kept answers and pipeline keys that differed from the getters'.
 */
typedef struct nvn_s1_counts {
    uint64_t getters, draws, fixed, decodes, mismatches, key_mismatches;
    uint64_t dilation_clamped; /**< Conservative draws using a smaller host dilation. */
    uint64_t conservative_fallback; /**< Recorded triangle draws with potentially wider conservative coverage. */
} nvn_s1_counts;
extern nvn_s1_counts nvn_s1;
#define NVN_S1_ADD(f) nvn_stat_add(&nvn_s1.f, 1)

typedef struct nvn_gfx {
    uint64_t texture_pool, sampler_pool;
    uint32_t ncolor;
    rt color[MAX_RT];
    rt depth;
    VkRect2D scissor;
    bool scissor_set;
    /** @brief GPU code address of the program bound to each stage, 0 for none. */
    uint64_t code[NVN_STAGES];
    /** @brief The compiler constants of each stage's program (its c[1]), and its control section's guest address. */
    nvn_consts consts[NVN_STAGES];
    nvn_mesh_state mesh_state;
    uint64_t control[NVN_STAGES];
    nvn_tess_layout tess[2];
    /** @brief Storage buffers of the graphics stages, by stage and slot. */
    struct {
        uint64_t addr, size;
    } gstorage[NVN_STAGES][NVN_STORAGE_SLOTS];
    /** @brief Compute storage buffers: GPU address and size. */
    struct {
        uint64_t addr, size;
    } storage[NVN_STORAGE_SLOTS];
    /** @brief Image handles bound per stage and slot. */
    uint32_t image[NVN_STAGES][NVN_IMAGE_SLOTS];
    /**
     * @brief Constants pushed with nvnCommandBufferPushComputeConstants (the
     * slot the program names): NVN_PUSH_BYTES bytes each, the most the driver
     * writes at once. Only the compute stage's entries are used.
     */
    uint8_t push[NVN_STAGES][NVN_PUSH_SLOTS][NVN_PUSH_BYTES];
    uint32_t push_used[NVN_STAGES];
    /**
     * @brief Constants pushed with nvnCommandBufferPushGraphicsConstants, by
     * slot: one set for all graphics stages, which read slot n as constant
     * bank c[24 + n].
     */
    uint8_t gfx_push[NVN_GFX_PUSH_SLOTS][NVN_PUSH_BYTES];
    uint32_t gfx_push_used;
    /** @brief Each stage's c[2] as the driver fills it. */
    uint8_t bank2[NVN_STAGES][NVN_BANK2_BYTES];
    /** @brief bank2 as the bound programs read it: each texture handle names the layer's slot, not the texture id (nvn_texset_bind). */
    uint8_t bank2_host[NVN_STAGES][NVN_BANK2_BYTES];
    /** @brief Stages whose bank 2 was written since bank2_host was copied from it, and the program each copy was made for
     * (RELIFT_NVN_BANK2_COPY=written). */
    uint32_t bank2_dirty;
    nvn_shader_id bank2_for[NVN_STAGES];
    /** @brief The separate texture (0) and separate sampler (1) slots of each stage something was bound to, a bit each. */
    uint32_t separate_bound[NVN_STAGES][2][NVN_SEPARATE_SLOTS / 32];
    /** @brief Host copies of user banks whose texture handles carry slots (bind_user_textures), and which are in use by this draw. */
    uint8_t *ubo_host[NVN_STAGES][NVN_UBO_SLOTS];
    uint32_t ubo_patched[NVN_STAGES];
    struct {
        uint64_t addr, size;
    } ubo[NVN_STAGES][NVN_UBO_SLOTS], vb[NVN_VERTEX_BUFFERS];
    /** @brief Input vertices per patch. Only patch draws include this in the key before fixed-state memo lookup. */
    uint32_t patch_points;
    uint32_t nattribs, nstreams;
    /** @brief Which attribute registers hold a bound state (in attribs) and which the constant attribute (nvn_vertex_attribs_bound). */
    uint32_t attrib_state, attrib_constant;
    /** @brief Which vertex stream registers hold a bound state in streams (nvn_vertex_streams_bound). */
    uint32_t stream_state;
    uint8_t attribs[NVN_VERTEX_ATTRIBS][4];
    uint8_t streams[NVN_VERTEX_BUFFERS][8];
    uint8_t depth_stencil[8], color_state[4], channel_mask[4], polygon[4], multisample[24];
    uint8_t blend[MAX_RT][8];
    bool have_depth_stencil, have_color_state, have_channel_mask, have_polygon, have_multisample;
    bool have_blend[MAX_RT];
    /** @brief The stamps of the state objects' bytes above (gpustate.h): a bind of different bytes stamps anew. */
    rl_gen gen_depth_stencil, gen_color_state, gen_channel_mask, gen_polygon, gen_multisample;
    rl_gen gen_blend[MAX_RT], gen_attribs[NVN_VERTEX_ATTRIBS], gen_streams[NVN_VERTEX_BUFFERS];
    /** @brief The getters' answers for those stamps. */
    nvn_state_dec dec;
    float viewports[16][4], depth_ranges[16][2];
    VkRect2D scissors[16];
    uint32_t stencil_value_mask[2], stencil_mask[2], stencil_ref[2];
    bool primitive_restart;
    bool rasterizer_discard;
    bool conservative_raster;
    /** @brief The bound fragment program's sample shading (nvn_program_sample_shading). */
    uint32_t sample_shading;
    /** @brief A coverage modulation table is bound (not the driver's linear default). */
    bool modulation_table;
    /** @brief The bound coverage modulation table's 16 entries, as the game gave them. */
    float modulation_values[16];
    /** @brief Conservative raster dilate in quarter pixels (0 to 3), as the driver stores it. */
    uint32_t conservative_dilate;
    uint32_t subpixel_x, subpixel_y;
    /** @brief The sample mask (nvnCommandBufferSetSampleMask), 16 bits as the driver writes it. */
    uint32_t sample_mask;
    /** @brief The fixed point size and alpha reference value, which the graphics pipelines read as push constants. */
    float point_size, alpha_ref;
    /** @brief Render enable: NVN_RENDER_ALWAYS, NVN_RENDER_NEVER, or a conditional mode and its counter address. */
    uint32_t render_mode;
    uint64_t render_addr;
    /**
     * @brief The predicate word gating the next draw or clear when the device decides the condition (cond_buf not
     * NULL; nvn_cond_begin and nvn_cond_end put the command inside conditional rendering on it).
     */
    VkBuffer cond_buf;
    uint64_t cond_off;
    /** @brief The swizzle of each viewport (x, y, z, w selectors packed 4 bits each, as the driver writes them). */
    uint32_t viewport_swizzle[16];
    /** @brief Highest configured viewport index and explicit scissors beyond the scalar slot. */
    uint16_t last_viewport, scissor_mask;
    /** @brief The provoking vertex is the last (NVN_PROVOKING_VERTEX_MODE_LAST); false until the game sets it. */
    bool provoking_last;
    /** @brief The default tessellation levels a pass-through control stage writes: inner then outer. */
    float tess_inner[2], tess_outer[4];
    uint32_t restart_index;
    float polygon_offset[3];
    float blend_color[4];
    float line_width;
    /** @brief Live totals owned by ordered completions (or the owner after settling), never a range snapshot. */
    uint64_t counter_acc[NVN_COUNTERS];
    /** @brief Replay policy: types reset (bit n: type n), and types a draw counted that the host cannot. */
    uint32_t counter_valid, counter_inexact;
    /** @brief The statistics types a draw made a list (nvn_prim_expand) ran in since their reset: they stop when reported. */
    uint32_t counter_list;
    /** @brief Draws are counted (a counter was reset), and a draw ran that was not. */
    bool counting, drew_uncounted;
    /** @brief The instances of the draw being replayed: the first and how many. */
    uint32_t inst_base, inst_count;
    bool depth_clamp;
    /** @brief nvnCommandBufferSetDepthBounds: the test is on, and the range of stored depth that passes it. */
    bool depth_bounds;
    float depth_bounds_range[2];
    /**
     * @brief The console's SET_CONSERVATIVE_RASTER_CONTROL register (NVC797 0x0230) as nvnCommandBufferSetConservativeRasterMode
     * leaves it (nvn_draw.c, nvn_conservative_control); NVN_CONSERVATIVE_CONTROL_DEFAULT before the first.
     */
    uint32_t conservative_control;
    /** @brief nvnCommandBufferSetGeometryProcessingMode's mode: 0 (the default) vertex draws, 1 and 2 mesh draws. */
    uint32_t geometry_mode;
    /**
     * @brief The compute overlap mode the game set (nvnCommandBufferSetComputeOverlapMode, its driver's token 0x27):
     * nonzero lets dispatches with no barrier between them run side by side; 0, the mode a queue starts in, runs
     * each dispatch after the one before.
     */
    uint32_t compute_overlap;
    /**
     * @brief Variable-rate shading (nvnCommandBufferShadingRateImagePalette, BindShadingRateImage,
     * SetShadingRatePaletteMode): per viewport, whether a palette was given and its 16 four-bit rates (the hardware's
     * values, VK_NV_shading_rate_image's VkShadingRatePaletteEntryNV; 5 is one invocation per pixel); the texture bound
     * as the shading-rate image (0: none); and the palette mode the game set.
     */
    struct {
        uint16_t enabled;
        uint8_t palette[NVN_SHADING_VIEWPORTS][16];
        uint64_t image;
        uint32_t mode;
        /** @brief The view of image a draw binds (set where the draw's state is gathered, before its pass begins). */
        VkImageView view;
        /** @brief KHR attachment for the current draw only, never the original NV indices. */
        VkImageView attachment;
        VkExtent2D grid;
    } shading;
    /**
     * @brief Transform feedback (nvn_xfb.c): each buffer bound (GPU address and bytes, 0 for none), whether a
     * capture is on (from Begin or Resume to End or Pause), the shadow SET_STREAM_OUT_CONTROL_STRIDE(0) Begin writes
     * to the control buffer, and the counters: each buffer's byte count (u32 each), as the console's write pointer.
     */
    struct {
        uint64_t addr[NVN_XFB_BUFFERS], size[NVN_XFB_BUFFERS];
        bool on, at_start; /* Begin reset the write pointers, no intervening capture or Resume. */
        uint32_t stride0;
        /**
         * @brief A DrawTransformFeedback whose vertex count the device computes (vkCmdDrawIndirectByteCountEXT over
         * word 1 of the control buffer, in buf at off, by stride), set by nvn_xfb.c's draw_auto for the next draw
         * and cleared by it.
         */
        struct {
            bool on;
            VkBuffer buf;
            VkDeviceSize off;
            uint32_t stride;
            uint64_t control;
        } bc;
        staging counters;
        /** @brief The memory path's records (host-visible, with a device address) and their address. */
        staging scratch;
        uint64_t scratch_gpu;
    } xfb;
} nvn_gfx;

/**
 * @brief The size of the pass a draw with no targets renders over: viewport 0 when it holds a pixel, else the
 * scissor's far corner (a game that sets only a scissor draws for its programs' memory writes inside it). False when
 * neither gives an area.
 */
bool nvn_vk_no_target_area(const nvn_gfx *st, uint32_t *w, uint32_t *h);

/** @brief What one draw binds for transform feedback (nvn_xfb_draw_prepare); n 0 when it captures nothing. */
typedef struct nvn_xfb_draw {
    uint32_t n;
    VkBuffer buf[NVN_XFB_BUFFERS];
    VkDeviceSize off[NVN_XFB_BUFFERS], size[NVN_XFB_BUFFERS];
    VkBuffer counters;
    /** @brief The memory path: the program capturing, its records and their device address (0: the host's path). */
    const struct nvn_module *mem;
    uint32_t slots;
    uint64_t scratch;
    /** @brief The memory path's instances (0 is 1): the scratch holds slots records for each, instance 0 first. */
    uint32_t instances;
} nvn_xfb_draw;

/** @brief Sets a queue's draw state to the GPU's state before any command (nvn_vk.c). */
void nvn_gfx_init(nvn_gfx *st);
/** @brief Bytes of a host copy of a user bank (st->ubo_host). */
#define NVN_UBO_HOST_BYTES 65536u
/**
 * @brief A queue's state for a replay range prepared by another thread, and back: to becomes from, except that to's host
 * bank copies (st->ubo_host) stay its own buffers (made as needed) holding from's bytes where from has them in use
 * (ubo_patched), so two ranges never write one buffer. adopt gives the replay's queue state (owner) the range's end
 * state the same way. Neither operation accesses live counter_acc totals. free releases a range copy's own buffers.
 * False out of memory.
 */
bool nvn_gfx_range_copy(nvn_gfx *to, const nvn_gfx *from);
bool nvn_gfx_range_adopt(nvn_gfx *owner, const nvn_gfx *range);
void nvn_gfx_range_free(nvn_gfx *st);
/**
 * @brief Whether binding v for a draw needs nothing beyond stamps: no alias sync to make (its alias list is current and
 * empty, no deferred sync) and no refresh from guest memory (a texture the GPU wrote, or one checked this frame). What
 * a thread preparing a range may take without the replay thread; checked again when the range joins.
 */
bool nvn_vk_image_idle(const vimg *v);
/** @brief Builds the dynamic viewport and scissor ranges for this draw. */
uint32_t nvn_draw_viewports(const nvn_gfx *st, VkRect2D area, uint32_t origin, VkViewport *out, VkRect2D *clips);

/** @brief One command set being replayed. */
typedef struct replay {
    rl_ctx *c;
    const uint8_t *mem;
    const nvn_cmdset *s;
    nvn_gfx *st;
    struct nvn_groups *groups;
    uint64_t syncs[64];
    uint32_t nsyncs;
    bool begin_failed;
    /**
     * @brief Where the replay stands, for the frame trace's order file: the queue the set was submitted to, the
     * submit's number (counting every submit of the process from 1), the index of the command being replayed in the
     * flattened set, and that command's line number in the order file (0 when no frame is traced).
     */
    uint64_t queue, submit, seq;
    const nvn_deferred_snap *deferred;
    uint32_t pos;
    vimg *depth_storage[16];
    uint32_t ndepth_storage;
    bool depth_storage_graphics;
    /** @brief The float result (s0) of the last getter. */
    float fret;
} replay;

struct nvn_sched_item;
/** @brief Apply a prefix of store-only commands, stopping at the first failed store or non-store. */
uint32_t nvn_state_packet(replay *r, const struct nvn_sched_item *items, uint32_t n, int *rc);

/** @brief Test hook: run a single scissor range on the fake recorder and expose the worker's segment. */
int nvn_vk_test_scissor_range(const replay *r, uint32_t width, nvn_rec_seg **seg);

/**
 * @brief Runs a transform feedback command (nvn_xfb.c): the buffer binds, Begin, End, Pause, Resume and
 * DrawTransformFeedback; NVN_UNHANDLED for any other.
 */
int nvn_xfb_cmd(replay *r, const nvn_cmd *e);
/** @brief Transform feedback count moves since the start: [0] waits for the work before (CPU), [1] on the device. */
void nvn_xfb_moves(uint64_t out[2]);
/**
 * @brief The stride a Begin wrote to word 0 of the control buffer at guest address control, in stream order on the
 * device (the CPU's copy of the word is stale until the batch runs): nvn_xfb_stride_note records it (0 forgets the
 * buffer), nvn_xfb_stride_known gives it (false for a buffer with none), nvn_xfb_stride_forget_all drops them all.
 * A DrawTransformFeedback whose control buffer has a known stride lets the device compute its vertex count.
 */
void nvn_xfb_stride_note(uint64_t control, uint32_t stride);
bool nvn_xfb_stride_known(uint64_t control, uint32_t *stride);
void nvn_xfb_stride_forget_all(void);

void nvn_vk_xfb_begin(const nvn_gfx *owner, uint64_t control, VkBuffer buffer, VkDeviceSize offset, uint32_t stride);
bool nvn_vk_xfb_count(const nvn_gfx *owner, uint64_t control, VkBuffer *buffer, VkDeviceSize *offset,
                      uint32_t *stride);
int nvn_xfb_read_count(replay *r, uint64_t control, uint32_t *count);
/**
 * @brief Where each DrawTransformFeedback's vertex count was made (nvn_xfb_autos): on the device, or on the CPU after a
 * wait for the control words, by the first gate that refused the device (nvn_xfb_auto_why) or the path that needs the
 * count on the CPU (nvn_xfb_demote_why).
 */
enum {
    NVN_XFB_AUTO_DEVICE,
    NVN_XFB_AUTO_NO_EXT,          /**< vkCmdDrawIndirectByteCountEXT is not loaded */
    NVN_XFB_AUTO_NO_STRIDE,       /**< no Begin wrote a stride to this control buffer on the device */
    NVN_XFB_AUTO_REPLAY_WRITES,   /**< replay writes are tracked (RELIFT_NVN_REPLAY_WRITES) */
    NVN_XFB_AUTO_NO_BUFFER,       /**< control word 1 is not in one pool buffer */
    NVN_XFB_AUTO_DEMOTE_INDEXED,  /**< the draw is indexed */
    NVN_XFB_AUTO_DEMOTE_GS,       /**< the draw has a geometry stage run as compute */
    NVN_XFB_AUTO_DEMOTE_TRACE,    /**< a frame trace is on */
    NVN_XFB_AUTO_DEMOTE_RECORD,   /**< the last stage captures transform feedback records (memory path) */
    NVN_XFB_AUTO_DEMOTE_OBJMOTION, /**< object motion is on */
    NVN_XFB_AUTO_DEMOTE_UI,
    NVN_XFB_AUTO_KINDS
};
/** @brief The first gate of draw_auto that refuses the device count, in the order it checks them (DEVICE: none). */
uint32_t nvn_xfb_auto_why(uint32_t limit, uint32_t stride, bool replay_writes, bool buffer);
/** @brief The first reason draw() needs the count of a device-counted draw on the CPU (DEVICE: none). */
uint32_t nvn_xfb_demote_why(bool indexed, bool gsc, bool trace, bool xfb_record, bool objmotion);
/** @brief Counts one DrawTransformFeedback under why. */
void nvn_xfb_auto_count(uint32_t why);
/** @brief DrawTransformFeedback draws since the start by NVN_XFB_AUTO_* kind. */
void nvn_xfb_autos(uint64_t out[NVN_XFB_AUTO_KINDS]);
/** @brief The draw counted as DEVICE needs the CPU count after all: moves its count to why. */
void nvn_xfb_auto_demoted(uint32_t why);
/** @brief Logs nvn_xfb_moves per present since the last report, when there were any. */
void nvn_xfb_report(double frames);
/** @brief Binds x's buffers and begins transform feedback with the queue's counters (inside the draw's rendering). */
void nvn_xfb_draw_begin(VkCommandBuffer cb, const nvn_xfb_draw *x);
/** @brief Ends transform feedback after the draw, writing the counters. */
void nvn_xfb_draw_end(VkCommandBuffer cb, const nvn_xfb_draw *x);
/**
 * @brief After a draw through the memory path: waits for it and writes each record's captured words to its buffer at
 * the buffer's byte count, in record order, as the hardware streams them out. RL_OK or a stop.
 */
int nvn_xfb_draw_finish(replay *r, const nvn_xfb_draw *x);
/** @brief The primitives count vertices of NVN draw mode make as geometry program input; false for a mode none takes. */
bool nvn_xfb_primitives(uint32_t mode, uint32_t count, uint32_t *n);
/** @brief The queue's memory path scratch, grown to bytes and zeroed, and its device address (*gpu). */
bool nvn_xfb_scratch(replay *r, uint64_t bytes, uint64_t *gpu);
/** @brief A host-visible buffer of size bytes with a device address (*gpu), for the memory path (nvn_vk.c). */
bool nvn_vk_xfb_scratch_new(staging *s, uint64_t size, uint64_t *gpu);
/** @brief A host-visible counter buffer for transform feedback: NVN_XFB_BUFFERS u32 byte counts (nvn_vk.c). */
bool nvn_vk_xfb_counters_new(staging *s);
/** @brief Draws count vertices from first as DrawArrays does, once (nvn_draw.c). */
int nvn_draw_arrays(replay *r, uint32_t mode, uint32_t first, uint32_t count);


/** @brief What a traced draw or dispatch tells the trace beyond the draw state (nvn_trace.c). */
typedef struct nvn_trace_cmd {
    const char *keys[NVN_STAGES];
    uint32_t mode, itype, first, count, groups[3];
    int32_t base;
    bool indexed;
    /** @brief A dispatch's driver bank c[0] as the program read it (c0_bytes of them), and c[1]'s guest range. */
    const uint8_t *c0;
    uint32_t c0_bytes;
    uint64_t c1_guest, c1_size;
    /** @brief A dispatch's specialization constants (the workgroup size is ids 0 to 2): nspec ids and values. */
    const VkSpecializationMapEntry *spec_map;
    const uint32_t *spec_vals;
    uint32_t nspec;
} nvn_trace_cmd;

/** @brief A frame is being traced (RELIFT_NVN_TRACE). */
extern bool nvn_trace_active;
/**
 * @brief Arms a frame trace of one present from outside the environment (the diagnostic snapshot): the first present
 * numbered from or later is traced into dir/frame-<present>, as RELIFT_NVN_TRACE=<dir>:<from> does.
 */
void nvn_trace_arm(const char *dir, uint64_t from);
/** @brief Ends what nvn_trace_arm started: closes a trace in progress and traces no more presents. */
void nvn_trace_disarm(void);
/**
 * @brief RELIFT_NVN_TRACE_WATCH names a guest range: outside a traced frame each change of it is logged before the
 * command that first sees it (without waiting for the device), inside one it is a trace line.
 */
extern bool nvn_trace_watching;
/** @brief Draws so far into four or more render targets at once; the trace's G-buffer trigger counts them. */
extern uint64_t nvn_trace_wide_draws;
/**
 * @brief Parses RELIFT_NVN_TRACE, <dir>:<present>[:<frames>]: the folder, the present the trace starts at and the
 * number of frames (default 1). False for anything else.
 */
bool nvn_trace_parse(const char *spec, char *dir, size_t dirsz, uint64_t *from, uint64_t *frames);
uint64_t nvn_trace_nonfinite(VkFormat f, const void *p, uint64_t bytes);
/** @brief At every present: ends the frame being traced and starts the next one when the trace is due. */
void nvn_trace_present(replay *r);
/**
 * @brief Before a draw, mesh draw or dispatch ("draw", "mesh", "dispatch"): submits the batch and saves what the
 * command will read.
 */
void nvn_trace_begin(replay *r, const char *kind);
/** @brief A texture or image the command being traced binds, saved as it is before the command. */
void nvn_trace_texture(replay *r, vimg *v, uint32_t id, uint32_t slot, uint32_t kind, uint32_t dim, bool image,
                       const uint8_t view[NVN_VIEW_KEPT], uint32_t sampler);
/** @brief The GPU trace report's line limit and PC window from the environment (nvn_draw.c). */
void trace_window(uint32_t *lines, uint32_t *from, uint32_t *to);
/** @brief Replays one command of a set onto r, as the scheduler does (tests replay single commands with it). */
int nvn_vk_cmd(replay *r, const nvn_cmd *e);
/** @brief A traced program's read through a register handle: an "image read" line in the frame trace (nvn_trace.c). */
void nvn_trace_image_read(const char *key, uint32_t pc, uint32_t handle, uint32_t reads);
/** @brief After the command is recorded: submits it and writes its line and its files. */
void nvn_trace_end(replay *r, const nvn_trace_cmd *c);
/**
 * @brief Each replayed command of a traced frame, before it runs (done false) and after (done true): a "cmd" line
 * with its name and arguments (an inline uniform update with its target and its bytes as a file), and with
 * RELIFT_NVN_TRACE_WATCH=<guest hex>:<size> a "watch" line with the range's bytes each time they change, naming
 * the command that changed them or "cpu" for a change between commands.
 */
void nvn_trace_command(replay *r, const nvn_cmd *e, bool done);
/** @brief The kind and program keys of the last draw or dispatch the layer recorded (\"draw 1234abcd ...\"). */
const char *nvn_draw_last(void);
/** @brief Notes the kind and the first n program keys (NULL for a stage with none) of the draw or dispatch being recorded. */
void nvn_draw_note(const char *kind, const char *const *keys, uint32_t n);
/** @brief Raw data for the last draw or dispatch, owned by its recording context. */
typedef struct {
    const char *kind;
    uint32_t n;
    char key[NVN_STAGES][9];
    bool mesh;
    struct {
        uint64_t addr;
        uint32_t size, w[4];
        struct {
            uint64_t addr, size;
        } slot[4];
    } c1[NVN_STAGES];
} nvn_draw_note_state;
nvn_draw_note_state *nvn_vk_draw_note(void);
/** @brief How many times a note was turned into text: for tests that recording a draw formats nothing. */
uint64_t nvn_draw_note_formats(void);
/** @brief Keeps command e in the GPU trace's list of the present's commands (RELIFT_NVN_GPU_TRACE). */
void nvn_trace_ring_note(replay *r, const nvn_cmd *e);
/** @brief Logs the present's commands so far (the last most of them, 0 for up to 8192), after the line why. */
void nvn_trace_ring_dump(const char *why, uint32_t most);
/**
 * @brief Clears layers layers of level level of v from layer, within the rect clear, to the color val (16 bytes in
 * the image's format), one host pass per layer; what names the command in errors. The clear of nvnCommandBufferClearTexture.
 */
int nvn_vk_clear_image(replay *r, vimg *v, uint32_t level, uint32_t layer, uint32_t layers, VkRect2D clear,
                       const uint8_t val[16], const char *what);
/**
 * @brief Thumbnail k of frame number frame: what wrote it and the image's storage, level and layer; false past the
 * last one or for a frame the ring no longer holds.
 */
bool nvn_flash_thumb_of(uint64_t frame, uint32_t k, const char **what, uint64_t *storage, uint32_t *level,
                        uint32_t *layer);
/** @brief The flash trigger is on (RELIFT_NVN_FLASH, nvn_flash.c); the first call reads the setting. */
bool nvn_flash_on(void);
/** @brief Notes that the GPU wrote level and layer of v: the next nvn_flash_thumbs takes its thumbnail. */
void nvn_flash_wrote(const vimg *v, uint32_t level, uint32_t layer);
/** @brief Whether images wait for their thumbnails (nvn_flash_wrote since the last nvn_flash_thumbs). */
bool nvn_flash_pending(void);
/**
 * @brief Records the thumbnails of the images written since the last call, what naming the writer ("pass",
 * "dispatch", "copy", "upscale", "upload", "alias"). Outside a render pass; r begins a command buffer when none is
 * recording (NULL when one is).
 */
void nvn_flash_thumbs(replay *r, const char *what);
/** @brief v is freed: it leaves the images waiting for thumbnails. */
void nvn_flash_image_gone(const vimg *v);
/** @brief Records, before the present's wait, the copy of the presented rect of src and its signature for frame. */
void nvn_flash_present_record(replay *r, VkImage src, const uint32_t rect[4], uint64_t frame);
/** @brief After the present's wait: feeds frame's signature to the detector and saves an outlier's evidence. */
void nvn_flash_presented(replay *r, uint64_t frame);
/** @brief A bound buffer range of a dispatch for the differential capture: kind 0 storage, 1 uniform, 2 base. */
typedef struct nvn_diff_range {
    uint64_t gpu, size;
    uint32_t kind, slot;
    bool write;
} nvn_diff_range;
/** @brief What the differential capture keeps of a dispatch besides its memory (nvn_diff.c). */
typedef struct nvn_diff_dispatch {
    const char *key;
    uint32_t groups[3];
    bool indirect;
    const uint8_t *c0;
    uint32_t c0_bytes;
    uint64_t c1_guest;
    uint32_t c1_size;
    const VkSpecializationMapEntry *spec_map;
    const uint32_t *spec_vals;
    uint32_t nspec;
    /** @brief The guest push data (NVN_PUSH_BYTES), or NULL when the program pushes none. */
    const uint8_t *push;
    /** @brief The push constants the runtime itself pushes (its fixed_push), and their size. */
    const void *fixed_push;
    uint32_t fixed_push_bytes;
    /** @brief The indirect dispatch's argument buffer and offset (NULL for a direct dispatch). */
    VkBuffer ibuf;
    uint64_t ioff;
    const nvn_diff_range *range;
    uint32_t nrange;
} nvn_diff_dispatch;
/** @brief The differential capture is on (RELIFT_NVN_DIFF, nvn_diff.c); the first call reads the setting. */
bool nvn_diff_on(void);
/** @brief A dispatch starts binding: the textures noted so far belonged to other commands. */
void nvn_diff_dispatch_reset(void);
/** @brief A texture or storage image (image) the next dispatch binds, at its bound level and layer. */
void nvn_diff_texture(const vimg *v, uint32_t id, uint32_t slot, uint32_t kind, uint32_t dim, bool image,
                      uint32_t level, uint32_t layer, const uint8_t view[NVN_VIEW_KEPT], uint32_t sampler);
/** @brief A sampler id's host sampler as made: its create info (pNext dropped) and reduction mode. */
typedef struct nvn_sampler_info {
    VkSamplerCreateInfo ci;
    uint32_t reduction;
} nvn_sampler_info;
/** @brief The host sampler of sampler id `id` as last bound; false when none is. */
bool nvn_texset_sampler_info(uint32_t id, nvn_sampler_info *out);
/** @brief Just before the dispatch is recorded: records it and the copies of its not yet captured inputs. */
void nvn_diff_dispatch_begin(replay *r, const nvn_diff_dispatch *d);
/** @brief Just after the dispatch is recorded: the copies of what it may have written. */
void nvn_diff_dispatch_end(replay *r);
/** @brief Records, before the present's wait, the detectors' copy of the presented rect of src. */
void nvn_diff_present_record(replay *r, VkImage src, const uint32_t rect[4], uint64_t frame);
/** @brief After the present's wait: runs the detectors and the manual triggers, and saves each frame they name. */
void nvn_diff_presented(replay *r, uint64_t frame);
/** @brief Presents whose trace lines the ring keeps in memory. */
#define NVN_TRACE_RING 4u
/** @brief The trace ring is on: every draw and dispatch writes its line to memory, without files or submits. */
extern bool nvn_trace_ring_on;
/** @brief Turns the trace ring on (for good) and starts the present being drawn. */
void nvn_trace_ring_start(void);
/** @brief Lines written for the present being drawn so far. */
uint64_t nvn_trace_cmds(void);
/**
 * @brief Adds a line of kind to the ring (or the frame trace being written) with fmt's text as its other JSON fields,
 * such as "\"storage\":\"0x10\"". Nothing when neither is on.
 */
void nvn_trace_note(const char *kind, const char *fmt, ...) RL_PRINTF(2, 3);
/** @brief A test's choice (1 on, 0 off). */
void nvn_vk_dead_targets_force(int on);
/** @brief Sets RELIFT_NVN_TEXSET_PINNED_GEN as if read from the environment (1 on, 0 off), for tests. */
void nvn_texset_pinned_gen_force(int on);
/** @brief Tests: forces RELIFT_NVN_SWEEP_NARROW on (1) or off (0); -1 reads the setting. */
void nvn_texset_narrow_force(int on);
/** @brief Whether the registered sweep is narrowed (RELIFT_NVN_SWEEP_NARROW). */
bool nvn_texset_narrow_on(void);
/** @brief Tests: the sweeps the write log took since boot and the ids they visited. */
void nvn_texset_log_counts(uint64_t *sweeps, uint64_t *visits);
/** @brief A test's choice (1 on, 2 check, 0 off). */
void nvn_texset_sweep_dirty_force(int on);
/** @brief Registered-sweep ids visited, skipped as clean, and skipped ones whose check visit changed them, since start. */
void nvn_texset_sweep_counts(uint64_t *visited, uint64_t *skipped, uint64_t *diffs);

void nvn_texset_sweep_list_force(int on);
void nvn_texset_sweep_list_check_force(bool on);
void nvn_texset_sweep_list_counts(uint64_t out[6]);
/** @brief RELIFT_NVN_DRAW_PHASES: logs the registered sync's parts per draw over the last report, then clears them. */
void nvn_texset_phase_report(double draws);
/** @brief Sets RELIFT_NVN_ALIAS_ONE_UPLOAD as if read from the environment (1 on, 0 off), for tests. */
void nvn_vk_alias_one_upload_force(int on);
/** @brief Forces RELIFT_NVN_ALIAS_KEEP on (1), off (0) or back to the setting (-1), for tests. */
void nvn_vk_alias_keep_force(int on);
/** @brief The current alias lists that differ from what listing them again over the images would give (tests). */
uint32_t nvn_vk_alias_lists_check(void);
/** @brief Alias lists made and alias sync steps taken since boot (tests). */
void nvn_vk_alias_counts(uint64_t *lists, uint64_t *steps);
void nvn_vk_alias_transfers(uint64_t *copies, uint64_t *dead);
/** @brief Writes the ring's lines of the present drawn under frame number frame to path; false when the ring no longer has them. */
bool nvn_trace_ring_write(uint64_t frame, const char *path);
/** @brief The levels and layers of an image's host image (nvn_vk.c). */
VkImageSubresourceRange nvn_vk_image_range(const vimg *v);
/** @brief The guest aspect(s), excluding an extra aspect present only in the Vulkan fallback storage. */
VkImageAspectFlags nvn_vk_guest_aspect(const vimg *v);
/**
 * @brief The range of a barrier over all of v: every level and every layer as VK_REMAINING_*, which for a 3D image
 * made 2D-array compatible means its whole depth whether or not the host has maintenance9.
 */
VkImageSubresourceRange nvn_vk_barrier_range(const vimg *v);

/** @brief The linear or sRGB twin of an 8-bit color format, which a texture view may name for a render target of the other; VK_FORMAT_UNDEFINED for any other format. */
VkFormat nvn_vk_color_twin(VkFormat f);
/** @brief Widens n 8-bit indices to 16 bits for the host device, which has no 8-bit index type; with restart, the 8-bit restart index (marker, in 8 bits) becomes the 16-bit one, 0xffff. */
void nvn_widen_indices(const uint8_t *src, uint32_t n, bool restart, uint32_t marker, uint16_t *dst);
int32_t nvn_vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want);
/**
 * @brief The first memory type of bits that is neither device-local nor in a device-local heap (system memory the device
 * reads over the bus), or -1 when the device has none (unified memory): there every image stays where it is.
 */
int32_t nvn_vk_mem_type_outside(uint32_t bits);
/**
 * @brief RELIFT_NVN_SYNC_SYSMEM=1: single-sample color images the registered sync makes for textures nothing else has
 * looked up go in system memory (nvn_vk_mem_type_outside). The placement is taken when the image is made.
 */
bool nvn_vk_sync_sysmem_on(void);
/** @brief Forces RELIFT_NVN_SYNC_SYSMEM on (1) or off (0), or back to the environment (-1), for tests. */
void nvn_vk_sync_sysmem_set(int on);
/**
 * @brief Moves v, an image in system memory (vimg.sysmem), into device memory: a twin image there takes all of its
 * levels and layers by a copy on the device, v takes the twin's image, memory and views, the old ones are freed once the
 * batch being recorded has run, and the texture set slots and render target state naming v are written again. Nothing
 * for an image in device memory. False when the device fails a submit (the game is stopped).
 */
bool nvn_vk_to_device(replay *r, vimg *v);
/** @brief Images moved to device memory by nvn_vk_to_device and their bytes, since the start. */
void nvn_vk_moved_stats(uint64_t *images, uint64_t *bytes);
/**
 * @brief Whether v is a decoded ASTC image in device memory that the GPU never wrote and that nothing but the registered
 * sync has used for idle presents up to presents: one nvn_vk_demote_idle moves to system memory.
 */
bool nvn_vk_demotable(const vimg *v, uint64_t presents, uint64_t idle);
/**
 * @brief Moves decoded ASTC images (the RGBA8 images ASTC textures decode into on a host without ASTC) that are
 * nvn_vk_demotable and not a render target into system memory by a copy on the device, until budget bytes have moved:
 * the texels and every slot that names them stay the same, sampled over the bus until a draw's bind, a copy or a target
 * moves the image back (nvn_vk_to_device). Images are never freed this way, so a handle any program reads still finds
 * its image. Nothing on a device without system memory. Returns how many moved.
 */
uint32_t nvn_vk_demote_idle(replay *r, uint64_t idle, uint64_t budget);
/** @brief Images moved to system memory by nvn_vk_demote_idle and their bytes, since the start. */
void nvn_vk_demoted_stats(uint64_t *images, uint64_t *bytes);
bool nvn_vk_staging_new(staging *s, uint64_t size);
/** @brief A staging buffer the CPU reads after the device writes it: host-cached memory where the device has it. */
bool nvn_vk_readback_new(staging *s, uint64_t size);
/** @brief Copy completed coherent device bytes to private CPU storage. Never pass a faultable guest destination. */
bool nvn_vk_read_bytes(void *dst, const void *map, size_t size);
/** @brief Owned snapshot of completed coherent device bytes, NULL on loss or allocation failure. */
void *nvn_vk_snapshot(const void *map, size_t size);
/**
 * @brief A staging buffer the CPU writes and the device reads, made apart from the staging pool: in device-local
 * memory the host maps where the device has a large one (resizable BAR), else as nvn_vk_staging_new. The upload arena
 * and the pool table, which translated programs read at every bank and global access.
 */
bool nvn_vk_staging_new_gpu(staging *s, uint64_t size);
/** @brief The memory type nvn_vk_staging_new_gpu takes for size bytes on a device with memory mp, or -1 (host memory). */
int32_t nvn_vk_gpu_staging_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, uint64_t size);
/**
 * @brief Notes a draw for finding the scene's camera (nvn_motion.c), with its depth test (on, and its VkCompareOp: a
 * greater test is reversed depth); replay thread, before the draw is recorded.
 */
int nvn_motion_draw(replay *r, bool depth_test, uint32_t vk_compare, bool blend, bool *bytecount, uint32_t *count);
int nvn_motion_ui_decide(replay *r, bool same_resolve, bool depth, bool blend, bool track_copy,
                         bool *bytecount, uint32_t *count, bool *boundary);
bool nvn_motion_watch_ui(bool sampled, bool upscaler_fields);
/** @brief Set independent alpha blending for a late UI draw over transparent black. */
bool nvn_motion_ui_blend(VkPipelineColorBlendAttachmentState *b);
/** @brief Is this attachment the late UI target? */
bool nvn_motion_ui_active(const vimg *v);
void nvn_motion_ui_written(const vimg *v);
void nvn_motion_ui_missed(const vimg *v);
void nvn_motion_ui_copy(const vimg *v, bool full_copy);
bool nvn_motion_hud_refused(uint64_t *field);
bool nvn_texset_draw_reads(const vimg *v, bool only);
/** @brief Begin the private UI layer, clearing on its first draw and loading thereafter. */
bool nvn_motion_ui_begin(void);
/**
 * @brief Moves n viewports and scissors of a draw into the scene's crop (x, y, width, height of its target) onto a
 * native-size image nw by nh (the scene upscale stage, sceneup.h): scaled by nw / width and nh / height, scissors
 * widened to whole native pixels and kept inside it.
 */
void nvn_motion_retarget_scale(const uint32_t crop[4], uint32_t nw, uint32_t nh, VkViewport *vp, VkRect2D *sc,
                               uint32_t n);
/**
 * @brief For a pass opened after the scene upscale stage ran (sceneup.h): the native image's colour view to draw into
 * instead of the scene's target (its size in w, h), or NULL to draw where the guest asked (and the pass is not native).
 */
VkImageView nvn_motion_native_target(replay *r, uint32_t layers, bool partial, uint32_t *w, uint32_t *h);
/** @brief Offset scene viewports in framebuffer pixels; neither the scissor nor UI coordinates move. */
void nvn_motion_shift_viewports(VkViewport *vp, uint32_t n, const float px[2], bool scene);
/** @brief Whether this draw uses the camera depth, including a same-size replacement. */
bool nvn_motion_jitter_depth(const nvn_gfx *st, const vimg *last, const vimg *current);
/** @brief Jitter scene draws that test the main depth image, including later colour passes sharing it. */
void nvn_motion_jitter_viewports(const nvn_gfx *st, VkViewport *vp, uint32_t n, bool depth_test);
/** @brief Makes slot the one the scene upscaler's and frame generation's records go into (as nvn_dlss_slot). */
void nvn_motion_slot(uint32_t slot);
/** @brief Slot slot's batch finished: the scene upscaler may reuse what that batch's records held, and only that. */
void nvn_motion_reset(uint32_t slot);
/** @brief Whether the open pass is native; *guest gets the scene target's own extent its viewports are given in. */
bool nvn_motion_native_area(VkRect2D *guest);
/** @brief Scales the open native pass's n viewports and scissors (in the scene target's pixels) to the native image. */
void nvn_motion_native_scale(VkViewport *vp, VkRect2D *sc, uint32_t n);
/** @brief The native image the present shows this frame (its rectangle), or false to show the game's picture. */
bool nvn_motion_native_shown(VkImage *image, uint32_t rect[4]);
/** @brief Whether a draw into color (ncolor targets) goes to the native image instead: only scene, level 0, alone. */
bool nvn_motion_retargets(const vimg *scene, const rt *color, uint32_t ncolor);
/** @brief A full-screen resolve followed immediately by blended HUD quads on that same target. */
bool nvn_motion_ui_boundary(bool same_resolve, bool depth, bool blend, uint32_t count, uint32_t targets);
/** @brief A compute write into a candidate linear scene target, before any UI draw. */
void nvn_motion_resolve(const vimg *v);
/**
 * @brief Notes a draw's shape for per-object motion (nvn_motion.c): its index buffer (0 for none), index count and base
 * vertex; replay thread, right after nvn_motion_draw.
 */
void nvn_motion_draw_shape(replay *r, const char *vs_key, uint64_t iaddr, uint32_t count, int32_t base);
/**
 * @brief The position capture variant of vertex program vs_key (gpus/nv io::poscap, table key nvn_shader_helper_key
 * "poscap"), or NULL when the table has none (that program's draws keep camera motion). Cached per program.
 */
struct nvn_module *nvn_motion_poscap(const char *vs_key);
/** @brief Per-object motion (nvn_objmotion.c) is on: frame generation wanted and RELIFT_OBJECT_MOTION not 0. */
bool nvn_objmotion_on(void);
/**
 * @brief A depth-tested draw's position capture slot: the scratch device address the variant writes (header filled),
 * or 0 when it gets none. The draw is added to this frame's pairing.
 */
uint64_t nvn_objmotion_slot(replay *r, uint64_t vbuf, uint64_t iaddr, uint64_t program, bool indexed, uint32_t itype,
                            uint32_t count, int32_t first, int32_t base, uint32_t topology, uint32_t restart,
                            VkBuffer ibuf, VkDeviceSize ioff, uint32_t ivk, uint64_t depth_image);
/** @brief Counts a depth-tested draw with no capture. */
void nvn_objmotion_skip(int why);
/** @brief The found camera's scene-shared vertex bank address in slot b (0: none, or no camera found). */
uint64_t nvn_motion_shared_bank(uint32_t b);
/** @brief The found camera's 16 floats as the guest stores them now (false: none found). */
bool nvn_motion_camera_raw(replay *r, float out[16]);
/** @brief depth (a vimg) is the scene's depth image of the found camera (shadow maps and others are not). */
bool nvn_motion_scene_depth(const void *depth);
/** @brief Begin recording before any barrier, discard the previous field and clear its validity channel. */
bool nvn_motion_clear_geometry(replay *r, VkImage image);
bool nvn_motion_depth_for_test(replay *r, vimg *d, const uint32_t rect[4], float *out);
/** @brief Original-draw motion is provisional until the camera pass confirms its depth and footprint. */
typedef struct nvn_motion_candidate {
    const vimg *depth;
    VkImage image;
    VkFormat format;
    uint64_t frame, pool_serial, storage;
    uint32_t width, height, viewport[4], crop[4];
} nvn_motion_candidate;
/** @brief Snapshot a base-level, single-layer target without requiring camera selection at draw time. */
bool nvn_motion_capture_depth(nvn_motion_candidate *c, const rt *target, uint64_t frame, const uint32_t viewport[4],
                              const uint32_t crop[4]);
/** @brief Compare the final scene against the snapshot without dereferencing a saved image pointer. */
bool nvn_motion_confirm_depth(const nvn_motion_candidate *c, const vimg *depth, uint64_t frame,
                              const uint32_t viewport[4], const uint32_t crop[4]);
/**
 * @brief Whether a draw moved on its own since the frame before (replay thread, every depth-tested draw that could
 * be captured): its own vertex banks (those not shared with the scene) are kept per draw (key plus its place among
 * same-key draws in draw order), and it moved when a bank has 4 consecutive 16-byte rows (a 4x4 matrix) that differ
 * from the frame before's. A draw seen first, single changed rows (time, wind) and no found camera are not moves.
 */
bool nvn_objmotion_moved(replay *r, uint64_t vbuf, uint64_t iaddr, uint64_t program, uint32_t count, int32_t base);
/**
 * @brief nvn_objmotion_moved's test for a draw keyed key whose own banks (NVN_UBO_SLOTS entries, NULL or length 0:
 * none) hold bank[b] of len[b] bytes (the first 512 kept); nvn_objmotion_frame_end starts the next frame.
 */
bool nvn_objmotion_moved_banks(uint64_t key, const uint8_t *const bank[], const uint32_t len[], const float *cam_now,
                               const float *cam_prev);
/**
 * @brief Whether a 4x4 block of a draw's own bank that changed from before to now is explained by the camera alone:
 * the block is the camera matrix composed with an unchanged one (C_now^-1 A_now == C_prev^-1 A_prev, or the other
 * order for the transposed layout), so camera motion is exact for the draw. cam_now and cam_prev as stored.
 */
bool nvn_objmotion_camera_explains(const float now[16], const float before[16], const float cam_now[16],
                                   const float cam_prev[16]);
/** @brief 4 consecutive 16-byte rows of a and b differ, over their common length (different lengths: moved). */
bool nvn_objmotion_block_changed(const uint8_t *a, uint32_t la, const uint8_t *b, uint32_t lb);
/**
 * @brief The records an indexed draw's position capture needs: the largest index of count indices of itype (0 u8,
 * 1 u16, 2 u32, little-endian) at p, primitive restart's index skipped when restart, plus 1.
 */
uint32_t nvn_objmotion_span(const uint8_t *p, uint32_t itype, uint32_t count, bool restart);
/** @brief Writes io::poscap's scratch header at h (4096 bytes): record 0's vertex index, records, no remaps. */
void nvn_objmotion_header(uint8_t *h, int32_t first, uint32_t capacity);
/**
 * @brief objmotion.frag's motion for a point at clip position now this frame and then the frame before, in w by h
 * render pixels towards the frame before (y down; y_up when clip y points up): false where the shader discards.
 */
bool nvn_objmotion_pixel(const float now[4], const float then[4], uint32_t w, uint32_t h, bool y_up, float out[2]);
/** @brief Ends the frame's object motion (at its present). */
void nvn_objmotion_frame_end(void);
/** @brief The open frame's number for object motion (counts nvn_objmotion_frame_end calls). */
uint64_t nvn_objmotion_gen(void);
/**
 * @brief Adds a capture to the open frame's draws and pairing (nvn_objmotion_slot's bookkeeping): its index, or
 * RL_DRAWPAIR_NONE when it gets no record.
 */
struct rl_drawkey;
uint32_t nvn_objmotion_file(const struct rl_drawkey *k);
/** @brief The motion field about to be made is frame gen's (nvn_objmotion_gen when it was open); done: none named. */
void nvn_objmotion_field_for(uint64_t gen);
void nvn_objmotion_field_done(void);
/**
 * @brief The scene of frame gen ended and its motion field is due: with object motion the field is made at the
 * frame's present instead, from every capture the frame recorded against that depth (a game may draw its characters
 * into another colour target over the scene's depth after the scene ends). Records gen and returns true; the caller
 * makes no field now. nvn_objmotion_field_due (after nvn_objmotion_frame_end) hands the frame back once.
 */
bool nvn_objmotion_field_defer(uint64_t gen);
/** @brief A deferred field's frame (true, *gen) once, at the present; false when none is pending. */
bool nvn_objmotion_field_due(uint64_t *gen);
/**
 * @brief The draws of frame gen to give object motion and their pairs: the count (0 none, UINT32_MAX when the pairing
 * does not match the captures), the frame's ring slot and the slot before, and *before (malloc'd, the caller frees)
 * each draw's index in the frame before's or RL_DRAWPAIR_NONE. Frame gen may be open or ended.
 */
uint32_t nvn_objmotion_field_pairs(uint64_t gen, uint32_t *slot, uint32_t *slot_before, uint32_t **before);
/** @brief The frame's end for nvn_motion.c: keeps its banks and depth samples, checks, makes its motion field. */
void nvn_motion_present(replay *r, const vimg *target, const uint32_t rect[4], uint32_t interval);
/** @brief RELIFT_NVN_MOTION_LOG's level from its value (NULL: unset): 0 logs nothing, 1 logs every check, 2
 * ("objects") also counts each draw's own inputs (about 2 ms a frame). */
int nvn_motion_log_level(const char *env);
bool nvn_camera_compare_draw(bool found, uint32_t draw);
typedef enum nvn_camera_draw {
    NVN_CAMERA_IGNORE,
    NVN_CAMERA_SNAPSHOT,
    NVN_CAMERA_COMPARE,
} nvn_camera_draw;
nvn_camera_draw nvn_camera_draw_action(bool found, uint64_t held, bool taken, uint64_t snapshot, uint64_t draw);
typedef struct nvn_camera_key {
    uint64_t program;
    uint32_t bank, off, flags;
} nvn_camera_key;
typedef struct nvn_camera_votes {
    nvn_camera_key keys[8];
    bool good[8];
    uint32_t next;
} nvn_camera_votes;
bool nvn_camera_vote(nvn_camera_votes *window, nvn_camera_key key, bool moved, double best, double still);
uint64_t nvn_motion_live_rows(uint32_t rows, bool found, uint32_t bank, uint32_t held_bank, uint32_t held_offset);
/** @brief A device-local buffer of size bytes with the given usage (storage, index, indirect and transfer ones). */
typedef struct nvn_buffer_pass {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool pool;
    VkDescriptorSet set;
} nvn_buffer_pass;
bool nvn_buffer_pass_make(nvn_buffer_pass *pass, VkBuffer buffer, uint64_t bytes, const uint32_t *code,
                          size_t code_size, uint32_t push_size);
void nvn_buffer_pass_free(nvn_buffer_pass *pass);
void nvn_buffer_pass_run(VkCommandBuffer cb, const nvn_buffer_pass *pass, const void *push, uint32_t push_size,
                         uint32_t x, uint32_t y);

bool nvn_vk_gpu_buffer(VkBuffer *buf, VkDeviceMemory *memory, uint64_t size);
/** @brief Frees s once the device is done with it: a pooled buffer goes back to the staging pool for reuse. */
void nvn_vk_staging_free(staging *s);
/**
 * @brief Gives the staging buffer whose memory is memory back to the staging pool, for a holder that kept only its
 * handles (the device is done with it); false when it is not pooled, and the caller frees it.
 */
bool nvn_vk_staging_release(VkBuffer buf, VkDeviceMemory memory);
/** @brief The staging pool's counts: buffers made, handed out again and freed over budget, and what it holds now. */
typedef struct nvn_vk_pool_stats {
    uint64_t made, reused, freed, idle_bytes;
    uint32_t buffers;
} nvn_vk_pool_stats;
void nvn_vk_pool_stats_get(nvn_vk_pool_stats *out);
void nvn_vk_barrier(VkCommandBuffer cb);
/**
 * @brief vkCmdFillBuffer(cb, buf, off, size, value) with size a byte count (never VK_WHOLE_SIZE) that every driver
 * runs: the part of the range below NVN_VK_FILL_LIMIT is a fill, the part at or past it copies of a buffer filled with
 * value. The Adreno 740 driver 0676.53 fails a fill whose range reaches 512 MiB into its buffer (vkEndCommandBuffer
 * fails, or the next command crashes in the driver) while copies there work; a mirrored memory pool is up to 1 GiB.
 * Records barriers around the copies; false when the pattern buffer cannot be made.
 */
bool nvn_vk_fill(VkCommandBuffer cb, VkBuffer buf, uint64_t off, uint64_t size, uint32_t value);
/** @brief The offset into a buffer from which nvn_vk_fill copies instead of filling. */
#define NVN_VK_FILL_LIMIT (512ull << 20)
/**
 * @brief Records an indirect dispatch of the bound compute pipeline whose group counts are the three u32 at ioff in
 * ibuf, read by the GPU when it runs; when c0 is not NULL, a copy of the counts first fills the 12 bytes at c0_off in
 * c0 (the driver table's group counts, NVN_C0_GROUPS past its start), behind a barrier.
 */
void nvn_vk_dispatch_indirect(VkCommandBuffer cb, VkBuffer ibuf, uint64_t ioff, VkBuffer c0, uint64_t c0_off);
/**
 * @brief An indirect mesh draw on the device (nvn_draw.c, draw_mesh_indirect): up to max records, stride bytes apart,
 * {task count, first task}, at src_off of buffer src, and the count at cnt_off of cnt (NULL without one). why is the
 * draw layer's: whether it was recorded on the device, or why the CPU drew it instead.
 */
typedef struct nvn_mesh_ind {
    VkBuffer src, cnt;
    uint64_t src_off, cnt_off;
    uint32_t max, stride;
    int why;
    bool grid, task;
} nvn_mesh_ind;
/**
 * @brief Records into cb, outside a render pass and between full barriers (the work before it that wrote the records
 * done, the result ready for the draw), the copy of ind's records into the device's indirect mesh commands
 * ({task count, 1, 1} each) and first-task array, and of its count. False when the device buffer they go to cannot
 * be made or ind has more records than it holds.
 */
bool nvn_mesh_ind_convert(VkCommandBuffer cb, const nvn_mesh_ind *ind);
/**
 * @brief Records into cb, in the render pass with the mesh pipeline bound, the draw of what nvn_mesh_ind_convert
 * recorded: vkCmdDrawMeshTasksIndirectCountEXT over max commands with the count, else vkCmdDrawMeshTasksIndirectEXT
 * over max. Draw i reads its first task at nvn_mesh_ind_first_tasks() + 4 * i (DrawIndex i).
 */
void nvn_mesh_ind_draw(VkCommandBuffer cb, const nvn_mesh_ind *ind);
/** @brief The device address of the first-task array (the push constants' PUSH_FIRST_TASKS); 0 without the buffer. */
uint64_t nvn_mesh_ind_first_tasks(void);
/**
 * @brief The device buffer nvn_mesh_ind_convert writes (NULL without it): commands at 0, first tasks at *firsts, the
 * validated draw count at *count (raw copy on hosts without mesh shaders).
 */
VkBuffer nvn_mesh_ind_device(uint64_t *firsts, uint64_t *count);
bool nvn_vk_begin(replay *r);
bool nvn_vk_begin_report(replay *r, const char *tool);
bool nvn_vk_begin_error(replay *r, const char *tool);
/**
 * @brief Whether the host command buffer holds commands not yet submitted. There is one command buffer for every
 * replay: what one command set recorded is submitted by whichever replay submits next, so commands that ran for a
 * set the scheduler resumed (after an event wait) are never dropped by another replay beginning a new buffer.
 */
bool nvn_vk_recording(void);
/** @brief Marks the command buffer as recording or not without touching it: for tests that replay over stand-ins of the device calls. */
void nvn_vk_assume_recording(bool on);
/**
 * @brief Hands the batch recorded so far to the device as a chunk (the early hand-off's submit and mirror rules). An
 * open render pass ends first, and the next draw begins it again in the next batch (RELIFT_NVN_MIDPASS says when the
 * replay does this inside a pass); counted as a mid-pass hand-off. True when nothing was recorded.
 */
bool nvn_vk_chunk_split(replay *r);
/** @brief Test hook: a chunk comes due after every recording command (1), never (-1), or as the clock says (0). */
void nvn_vk_chunk_force_due(int on);
/** @brief Chunk splits made, and those asked inside a replay range and owed to its end, and made there, since the start. */
void nvn_vk_chunk_split_counts(uint64_t *splits, uint64_t *deferred, uint64_t *made);
/** @brief Sets RELIFT_NVN_MIDPASS for a test: 1 on, 0 off, -1 back to the environment. */
void nvn_vk_midpass_force(int on);

/**
 * @brief Writes n elements of an integer vertex attribute of format f, read from src stride bytes apart, as four
 * 32-bit words each (missing components 0, 0, 1; signed formats sign-extended) into out (nvn_draw.c).
 */
void nvn_expand_integer(const uint8_t *src, uint64_t stride, VkFormat f, uint64_t n, uint32_t *out);
typedef struct nvn_vertex_range {
    uint32_t address[2], stride, length;
} nvn_vertex_range;
uint32_t nvn_vertex_pull_spec(VkFormat format, uint32_t slot, uint32_t offset);
/** @brief Stage one expanded integer attribute from a bound vertex stream. */
int nvn_draw_stage_integer(replay *r, uint32_t stream, uint32_t offset, uint32_t stride, VkFormat format, uint64_t n,
                           uint64_t *off);
/**
 * @brief Submits what is recorded (by any replay) and waits for it; the arena is free again
 * after. With nothing recorded, it frees what a command put in the arena
 * before recording (that counts as a submit for nvn_vk_stage).
 */
bool nvn_vk_flush(replay *r);
/**
 * @brief How many times nvn_vk_flush finished with nothing recorded. A thing noted at epoch e that is looked at again at
 * a later epoch was last used by work that has since been submitted and run to its end.
 */
uint64_t nvn_vk_flush_epoch(void);
/** @brief A copy, not pointers into modules and bindings which can be retired before device loss. */
typedef struct {
    uint64_t args, index, vertex, vertex_size, pipe;
    uint32_t count, instances, first, instance_base, index_bytes;
    int32_t base;
    char vs[16], fs[16];
} nvn_draw_crumb;

#define NVN_DRAW_TAIL 8u
typedef struct {
    uint64_t seq, draws;
    nvn_draw_crumb tail[NVN_DRAW_TAIL];
} nvn_draw_batch;
/** @brief One extra slot for work recorded but not yet accepted by the queue. */
typedef struct {
    nvn_draw_batch batches[NVN_SLOTS + 1];
} nvn_draw_history;

extern nvn_draw_history nvn_recent_draws;
void nvn_draw_remember(nvn_draw_history *history, uint64_t seq, const nvn_draw_crumb *draw);
void nvn_draw_history_text(const nvn_draw_history *history, uint64_t finished, uint64_t submitted, char *out, size_t cap);

/** @brief The meaning of a VkDeviceFaultAddressTypeEXT value, for the fault report and stops. */
const char *nvn_vk_fault_type(int type);
/**
 * @brief Notes the lost device's fault report (its description and n addresses with their types and what the layer's
 * pools held there), once; every later stop names it first (nvn_vk_lost_text).
 */
void nvn_vk_lost_note(const char *desc, const int *types, const uint64_t *addrs, const char *const *where, uint32_t n);
/** @brief What the lost device's fault report said, NULL while the device was not lost. */
const char *nvn_vk_lost_text(void);
void nvn_vk_missing_signal(const char *kind, uintptr_t object, const char *unit, uint64_t want, uint64_t limit);
/** @brief Tests only: the next n submits fail as if the device were lost (noted as lost, no device query). */
void nvn_vk_test_fail_submit(uint32_t n);
#ifdef RL_CHECKS
bool nvn_vk_test_handed(uint64_t value);
/** @brief Tests only: whether bring-up's timeline probe can no longer submit (it never ran, did not start, or ended
 * after joining its signal thread). */
bool nvn_vk_test_probe_done(void);
#endif
/** @brief Test only, before device creation: exercise the KHR fallback even on a device with native NV palettes. */
void nvn_vk_test_prefer_khr(void);
/** @brief Tests only: forgets a noted device loss and any submit failures still armed. */
void nvn_vk_test_clear_lost(void);
/** @brief Drops the counter reports and queries recorded into the batch a failed submit never handed to the device. */
void nvn_counters_abandon(void);
/**
 * @brief The whole text of a stop after a device loss: the loss and its fault, the stop's own message, the recent
 * draws of each outstanding batch, then the draws the device started and did not finish (GPU breadcrumbs). Returns its
 * length.
 */
size_t nvn_vk_lost_stop_text(const char *msg, char *out, size_t cap);
/** @brief Stops the game as rl_guest_fatal does, naming the lost device and its fault first when the device was lost. */
int nvn_vk_fatal(rl_ctx *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/**
 * @brief Submits what is recorded (by any replay) without waiting for it, from the recording slot: the host device runs it while the
 * guest goes on and the layer records the next batch into the other slot (NVN_SLOTS). The submit first waits for the
 * batch the other slot still holds, and replay waits at nvn_lock only for batches that may write guest memory
 * (nvn_vk_mark_write); a flush, a sync point and nvn_vk_settle wait for every batch. With nothing recorded, as
 * nvn_vk_flush.
 */
bool nvn_vk_submit(replay *r);
/**
 * @brief Makes the next submit wait on the device until the timeline semaphore sem reaches value, which the host
 * signals: a self-check holds a batch to see what happens before the device runs it. Needs timeline semaphores.
 */
void nvn_vk_hold_next_submit(VkSemaphore sem, uint64_t value);
/**
 * @brief Marks the batch being recorded as one whose GPU work may write guest memory (a program that stores to a
 * guest buffer, a uniform update or a texture write-back into a pool): until it finished, replay waits for it before
 * reading guest memory (nvn_lock).
 */
void nvn_vk_mark_write_at(const char *file, int line);
/** @brief Marks the batch being recorded as one that may write any guest memory, noting the call site. */
#define nvn_vk_mark_write() nvn_vk_mark_write_at(__FILE__, __LINE__)
/** @brief Logs, per present, the call sites that made a batch one that may write anywhere, then starts over. */
void nvn_vk_mark_sites_report(double frames);
/**
 * @brief Whether a store through a built address that marks its page in the written-page bitmap can reach only
 * mirrored guest memory: some pool is mirrored, no import or placement lives (nvn_import.direct, which the device
 * writes in place and no readback brings back), and the bitmap exists.
 */
bool nvn_vk_marks_cover_stores(void);
/**
 * @brief Notes a program bound into the batch being recorded that stores through built addresses
 * (NVN_IFACE_GLOBAL_STORE). marked: every such store marks its page (the module's marks_pages, with no unmarked
 * path). When nvn_vk_marks_cover_stores holds too, the batch may write any mirror page, not anything, until its
 * written-page bitmap is back: the stores land in mirrors only, and come back to guest memory by the readback of the
 * pages they marked (nvn_mirror.c). Every mirror stays in the set until then, as every store through a built address
 * has a buffer device address path that reaches any of them. So the batch is not cut at the command, and a CPU read of
 * guest memory outside the mirrors does not wait for it. A read of a mirror waits for the batch (its bitmap), and then
 * only for the readback of the marked pages it touches (nvn_vk_reading_guest). Otherwise the batch may write anywhere
 * (nvn_vk_mark_write), noting the call site.
 */
/** @brief Names the program (key) whose stores the next write marks are for, for RELIFT_NVN_CODE_WAIT_LOG. */
void nvn_vk_mark_program(const char *key, int stage);
/** @brief RELIFT_NVN_CODE_WAIT_LOG: logs which pending batches hold a CPU read of [lo, hi), and why (what names it). */
void nvn_vk_wait_why(const char *what, uint64_t lo, uint64_t hi);
/** @brief Whether RELIFT_NVN_CODE_WAIT_LOG logs now (its present was reached). */
bool nvn_vk_wait_why_on(void);
void nvn_vk_mark_store_at(bool marked, const char *file, int line);
#define nvn_vk_mark_store(marked) nvn_vk_mark_store_at((marked), __FILE__, __LINE__)
/**
 * @brief The submitted batches so far that may write anywhere by a storing program (all), and those whose storing
 * programs nvn_vk_mark_store kept to the mirrors (marked).
 */
void nvn_vk_store_batches(uint64_t *all, uint64_t *marked);
/**
 * @brief CPU reads of guest memory so far that waited for a batch only for its marking stores' bitmap (waited), and
 * those that met a mirror page readback in flight, or due after such a wait, outside the pages it lands and so did not
 * wait for it (skipped).
 */
void nvn_vk_mark_reads(uint64_t *waited, uint64_t *skipped);
/** @brief For nvn_vk_ring_check: records a timestamp report (type 0) as the batch's last command, into a scratch address. */
int nvn_counters_stamp_check(replay *r);
/** @brief Marks guest bytes [guest, guest + size) as ones the batch being recorded may write (a storage buffer a storing program has bound, a uniform update into a pool). */
void nvn_vk_mark_write_range(uint64_t guest, uint64_t size);
/**
 * @brief Notes guest ranges [lo[i], hi[i]) a dispatch writes, computed from the size bytes at guest word that a batch in
 * flight may still write (bytes, read after CPU write stamp stamp): the batch writes only them once the words are
 * verified (no other batch may write them, they still hold bytes, no CPU write since), anywhere until then. False when
 * they cannot be kept (the caller makes the batch write anywhere).
 */
bool nvn_vk_mark_write_verified(const uint64_t *lo, const uint64_t *hi, uint32_t n, uint64_t word, uint32_t size,
                                const uint8_t *bytes, uint64_t stamp);
/**
 * @brief Before replay reads guest bytes [guest, guest + size): waits for the batches in flight that may write them,
 * so the read sees what the GPU wrote there, as the console's in-order GPU would have by then. False on a failure.
 */
bool nvn_vk_reading_guest(uint64_t guest, uint64_t size);
/** @brief Whether a batch in flight may write guest bytes [guest, guest + size). */
bool nvn_vk_pending_write(uint64_t guest, uint64_t size);
/**
 * @brief RELIFT_NVN_SPEC_KEY (off unless set; RELIFT_NVN_AB can name it): a buffer texture's bytes that only batches in
 * flight may write are read without waiting for them (nvn_vk_refresh). The batch that copies them is checked before it
 * is submitted (nvn_vk_spec_writer): the writers are waited for there, the bytes compared again, and changed bytes copied
 * over the ones in the upload arena, which the device reads only when it runs the batch. Exact: the copy takes the bytes
 * a read after the wait takes. The read watches the bytes' pages: a guest CPU write after it (another guest thread,
 * after the draw) is not taken; where a writer may also have written those bytes the replay stops with a report.
 * Buffer textures in an imported, unmirrored pool are RELIFT_NVN_POOL_TEX_DEVICE's.
 */
bool nvn_vk_spec_key_on(void);
/**
 * @brief RELIFT_NVN_POOL_TEX_DEVICE (off unless set; RELIFT_NVN_AB can name it): a buffer texture in an imported,
 * unmirrored pool is used without waiting for the batches in flight that write its bytes (nvn_vk_refresh); its copy
 * from the pool is made on the device, after those batches in queue order, so it takes their bytes and no CPU read is
 * made or checked.
 */
bool nvn_vk_pool_tex_device_on(void);
/**
 * @brief Since the start: buffer textures used without waiting by RELIFT_NVN_POOL_TEX_DEVICE, speculative reads that
 * waited because their pages could not be watched, and checks that kept the bytes read past a later CPU write.
 */
void nvn_vk_spec_pool_counts(uint64_t *pool_reads, uint64_t *unwatched, uint64_t *cpu_kept);
/**
 * @brief RELIFT_NVN_SPEC_CODE (off unless set; RELIFT_NVN_AB can name it): program code that only batches in flight may
 * write is keyed without waiting for them (nvn_draw.c module_of), and the key is taken again at the check before the
 * submit of the batch that holds the work. A different key stops the replay there, the batch not submitted, with a
 * report: the dispatch's recorded commands cannot be recorded again, so no wrong work reaches the device.
 */
bool nvn_vk_spec_code_on(void);
/**
 * @brief For a speculative read of [guest, guest + size): the newest batch in flight a read would wait for, when the read
 * may go on without it and be checked before the next submit. 0 when it waits as before: no batch in flight writes the
 * bytes, the batch being recorded may write them, they are in a pool mirror, or the checks are full.
 */
uint64_t nvn_vk_spec_writer(uint64_t guest, uint64_t size);
/** @brief Notes the program key taken from code at mem without waiting for batch seq, to check before the next submit. */
void nvn_vk_spec_code(uint64_t seq, const uint8_t *mem, uint64_t code, const char key[65]);
/** @brief The speculative reads checked and those whose bytes differed at the check, since the start. */
void nvn_vk_spec_counts(uint64_t *checks, uint64_t *mismatches);
/** @brief Logs the speculative reads per present: how many, checks, mismatches, and the time waited at the checks. */
void nvn_vk_spec_report(double frames);
/**
 * @brief RELIFT_NVN_WR_PROOF=1, a measurement: as the page bitmap of a batch's mirror readback lands, one log line
 * compares its marked pages with the ranges the batch (and the batches before it the bitmap may hold marks of)
 * noted it may write, naming the pages outside them: those only stores through built addresses wrote.
 */
bool nvn_vk_wr_proof_on(void);
/**
 * @brief For RELIFT_NVN_WR_PROOF: whether the ranges noted by the batch whose readback lands now, or by an older
 * batch, hold guest bytes [lo, hi); *anywhere: whether one of those batches may write anywhere (write_set.all).
 */
bool nvn_vk_wr_predicted(uint64_t lo, uint64_t hi, bool *anywhere);
/** @brief For RELIFT_NVN_WR_PROOF: the sequence number of the batch whose readback lands now (0 when none). */
uint64_t nvn_vk_wr_proof_seq(void);
/** @brief Whether nvn_untile_move can move v's bytes on the GPU (nvn_untile.c). */
bool nvn_untile_can(const vimg *v);
/** @brief Whether an upload of v goes from its storage to the image on the device: nvn_untile_can, or through a packed device buffer (a compressed or depth format of 4, 8 or 16 bytes a block). */
bool nvn_untile_can_upload(const vimg *v);
/** @brief Why nvn_untile_move cannot move v's bytes on the GPU, in a few words; NULL when it can. */
const char *nvn_untile_refusal(const vimg *v);
/** @brief Frees what v's depth moves keep (vimg.dtwin); the batches that used it must have run. */
void nvn_untile_depth_free(vimg *v);
vimg *nvn_untile_depth_storage(replay *r, vimg *v);
bool nvn_untile_depth_prepare(replay *r, vimg *v);
int nvn_untile_depth_commit(replay *r, int code);
/**
 * @brief Records the move of every level and layer of v between its guest storage and its host image on the GPU:
 * into the image (an upload) or, with tile, into the storage (a write-back), the storage read or written when the
 * batch runs. False, with nothing recorded, when v's format or storage does not allow it.
 */
bool nvn_untile_move(replay *r, vimg *v, bool tile);
void nvn_untile_report_lost(void);
/**
 * @brief nvn_untile_move into the storage (a write-back) for a read by later commands of the batch: through an
 * imported pool, or a mirror (nvn_mirror.c), which is brought up to the guest's writes first and whose moved bytes
 * are noted for its readback, so guest memory gets them when the batch completes. False, with nothing recorded, when
 * v's format or storage does not allow it.
 */
bool nvn_untile_write_back(replay *r, vimg *v);
/** @brief Refill a covered alias from a just-written image in device memory; false for a guest refill. */
bool nvn_untile_refill(replay *r, vimg *src, vimg *v);
uint64_t nvn_untile_mirror_address(const vimg *v);
bool nvn_untile_from_mirror(replay *r, vimg *v, uint64_t address);
/** @brief For tests: select alias refills (0 off, 1 on, -1 restore the environment). */
void nvn_vk_alias_refill_force(int on);
/**
 * @brief Keeps buffer buf and its memory until the batch being recorded has run, then frees them (with the moves'
 * own buffers); false when the list is full and the caller must free them itself.
 */
bool nvn_untile_keep_buffer(VkBuffer buf, VkDeviceMemory mem);
/**
 * @brief Records an upload of v's storage into v's image through a packed device buffer: a shader reads the storage
 * through its pool's device address and writes the texels (or compressed blocks) packed, and a buffer copy puts them
 * into the image, for images no shader can store to (depth, compressed). False, with nothing recorded, when v's
 * format, aspect or layout does not allow it or its storage is outside every imported pool.
 */
bool nvn_untile_upload_packed(replay *r, vimg *v);
/**
 * @brief The imported pool buffer that holds guest GPU bytes [addr, addr + n) at a multiple of align, and the offset
 * there, so a draw reads its vertices and indices where the guest keeps them, when the GPU runs it, as the console's
 * does; NULL when no imported pool holds them (nvn_draw.c copies them into the arena then).
 */
VkBuffer nvn_draw_pool_span(uint64_t addr, uint64_t n, uint64_t align, VkDeviceSize *off);
/** @brief Frees what the moves of slot's batch used; called once that batch has finished. */
void nvn_untile_release(uint32_t slot);
/** @brief Makes slot the one moves record their descriptor sets, views and buffers for. */
void nvn_untile_slot(uint32_t slot);
/** @brief Moves recorded so far, for the stats. */
uint64_t nvn_untile_moves(void);

/**
 * @brief Submits the batch when it holds a GPU write of guest uniform data, so a host copy of guest memory taken
 * next shows it.
 */
bool nvn_vk_sync_uniforms(replay *r);
/** @brief Marks a uniform update of the recording batch (nvnCommandBufferUpdateUniformBuffer on the GPU): its range,
 * and its bytes for nvn_vk_uniform_view. */
void nvn_vk_mark_uniform_update(uint64_t guest, uint64_t size, const void *data);
/**
 * @brief Guest bytes [guest, guest + size) as the work recorded so far leaves them, for a CPU copy of uniform data: the
 * batch's uniform updates are laid over guest memory in scratch (size bytes) when RELIFT_NVN_UB_OVERLAY is on and
 * nothing else in the batch writes the range, else the batch is submitted and waited for as nvn_vk_sync_uniforms does.
 * wait: the range's earlier writers are waited for too (nvn_vk_reading_guest). NULL when the device failed.
 */
const uint8_t *nvn_vk_uniform_view(replay *r, uint64_t guest, uint64_t size, bool wait, uint8_t *scratch);

/** @brief Tests: RELIFT_NVN_UB_OVERLAY as mode (0 off, 1 on, 2 check; -1 the environment's). */
void nvn_vk_ub_overlay_force(int mode);
/** @brief Since the start: views laid over, check differences, views that submitted, views a wait submitted. */
void nvn_vk_ub_overlay_counts(uint64_t out[4]);
/**
 * @brief Runs stage(r, arg), which puts one command's data into the batch
 * being recorded (uploads, descriptor sets), before the command records
 * anything. When the batch had to be submitted partway, which drops what
 * stage put before, it runs stage again on the empty batch; when that
 * submits too, the data of what (a draw, a dispatch) does not fit one batch
 * and it stops. Returns RL_OK or a pending stop.
 */
int nvn_vk_stage(replay *r, int (*stage)(replay *r, void *arg), void *arg, const char *what);
/**
 * @brief Records into the batch r is recording (starting one) the copies that bring the mirrors up to the guest's
 * writes: only the pages written since the last copy. With may_flush and nothing recorded yet, a large upload is
 * submitted in slices. Call it before recording a command that can read a pool. False when the device failed.
 */
/** @brief Whether draws are labeled and images named for a capture tool (nvn_label.c). */
struct rlvk_dev;
void nvn_label_init(const struct rlvk_dev *core);
void nvn_label_event(replay *r, VkCommandBuffer cb, const nvn_cmd *e);
void nvn_label_close(void);
void nvn_label_apply(uint64_t addr, unsigned kind, VkObjectType type, uint64_t handle);
void nvn_label_finish(replay *r);
/** @brief Notes the guest command being replayed: its set, its index in the set and its op, for the labels. */
void nvn_label_command(const void *set, uint32_t index, uint32_t op);
/** @brief Labels the next command in cb with the guest command and the program keys by stage (vs tcs tes gs fs cs). */
void nvn_label_draw(replay *r, VkCommandBuffer cb, const char *kind, const char *const keys[6]);
/** @brief Names a Vulkan object for the capture tool (printf format). */
void nvn_label_object(VkObjectType type, uint64_t handle, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool nvn_mirror_sync(replay *r, bool may_flush);
/**
 * @brief Whether nvn_mirror_sync would do nothing now (no map change, no guest write since the last sync, no fresh
 * page bitmap, the same track stamp): a thread preparing a range stages a draw only then.
 */
bool nvn_mirror_sync_idle(void);
/** @brief Why the last nvn_mirror_sync failed, for the stop report. */
const char *nvn_mirror_failure(void);
/** @brief Frees the staging of uploads once the batch that used it completed. */
void nvn_mirror_stage_retire(uint32_t slot);
/**
 * @brief Whether any pool is mirrored: while mirrors exist, every batch counts as one that writes guest memory.
 */
bool nvn_mirror_any(void);
/** @brief Whether the bytes noted by nvn_mirror_written still wait for a readback. */
bool nvn_mirror_readback_pending(void);
/**
 * @brief Whether noted bytes that wait for a readback not yet recorded (nvn_mirror_readback_pending) lie in guest
 * [guest, guest + size): once a batch's written-page bitmap is back, they are the pages it marked.
 */
bool nvn_mirror_queued(uint64_t guest, uint64_t size);
/**
 * @brief Names to note the guest ranges that the readback just recorded (nvn_mirror_record_readback) writes when its
 * batch completes: the copied segments. Returns whether a page bitmap is on its way back with the batch, which can
 * name any mirror page until it is read (write_set.marks in nvn_vk.c).
 */
bool nvn_mirror_batch_writes(void (*note)(uint64_t guest, uint64_t size));
void nvn_mirror_supersede(uint64_t guest, uint64_t size);
/**
 * @brief Whether the readback just recorded lands anything when its batch completes: copied segments, or a page
 * bitmap. While such a batch is in flight no other readback can be recorded (one record's state at a time).
 */
bool nvn_mirror_lands(void);
/**
 * @brief Waits for the batch in flight whose mirror readback has not landed yet (nvn_mirror_lands), and lands it; true
 * when there is none. nvn_mirror_sync calls it before it uploads: an upload of a page the device wrote, before its
 * readback landed, would put the guest's older bytes over the device's in the mirror.
 */
bool nvn_vk_land_mirrors(void);
/**
 * @brief Records copies of the next slice of the noted bytes into cb; they land in guest memory at
 * nvn_mirror_apply_readback, except over guest CPU writes made since the bytes were last uploaded (nvn_mirror.c).
 */
bool nvn_mirror_record_readback(VkCommandBuffer cb);
/** A small speculative store input, copied by value across the landing thread boundary. */
typedef struct nvn_store_input {
    uint64_t addr, stamp;
    uint32_t size;
    uint8_t b[16];
} nvn_store_input;
/** @brief Defer a predicted mirror miss to the already submitted landing that resolves its inputs. */
bool nvn_mirror_defer_inputs(const nvn_store_input *v, uint32_t n, uint64_t seq);
/** @brief Record a disjoint readback behind the submitted one if the second slot is free. */
bool nvn_mirror_append_readback(VkCommandBuffer cb);
/**
 * @brief The batch that carries the readback just recorded is submitted with fence: a change of the guest map over its
 * pieces before they land waits for it (nvn_mirror.c readback_change). NULL: the batch never reached the
 * device, and the record is forgotten (its copies never ran).
 */
void nvn_mirror_readback_sent(VkFence fence);
/**
 * @brief The readback pieces the guest also wrote, so far: merged byte by byte (the guest's changed bytes kept), the
 * bytes both the guest and the device changed (the guest's kept), the pieces kept whole for want of a base (the
 * device's bytes dropped); and the bytes of the mirrors' shadows.
 */
void nvn_mirror_merge_stats(uint64_t *merged, uint64_t *both, uint64_t *kept, uint64_t *shadow_bytes);
/**
 * @brief A function every landing of a readback calls before it lands any byte (nvn_mirror_apply_readback, _gen and
 * nvn_mirror_land_gen, on the thread that lands it; NULL: none), for tests.
 */
void nvn_mirror_apply_hook(void (*fn)(void));
/** @brief After the batch completed: writes the readback slice into guest memory, the pages that differ only. */
void nvn_mirror_apply_readback(void);
/** @brief nvn_mirror_apply_readback of readback gen only (nvn_mirror_recorded_gen when its batch was sent): nothing when it landed already or another is recorded. */
void nvn_mirror_apply_readback_gen(uint64_t gen);
/** @brief Forgets the noted bytes (the device failed). */
void nvn_mirror_drop_readback(void);
/** @brief The number of the readback with segments recorded last (0: none yet); see nvn_mirror_land_gen. */
uint64_t nvn_mirror_recorded_gen(void);
/** @brief The number of the last readback landed or dropped: every one up to it is in guest memory or gone. */
uint64_t nvn_mirror_landed_gen(void);
/**
 * @brief Lands readback gen when it is still the one recorded and not landed and its batch was submitted; the caller
 * knows that batch completed on the device. True when this call landed it (false: landed already, or not the one).
 */
bool nvn_mirror_land_gen(uint64_t gen);
/** @brief The exactness rules that make a thread wait for a landing handed to the landing thread (nvn_vk_land_note). */
enum {
    NVN_LANDRULE_READ,
    NVN_LANDRULE_UPLOAD,
    NVN_LANDRULE_MAP,
    NVN_LANDRULE_EVENT_WAIT,
    NVN_LANDRULE_BATCH_END,
    NVN_LANDRULE_SYNC,
    NVN_LANDRULE_RULES
};
/** @brief Counts a wait the rule forced (map changes: an early landing) while a handed landing was outstanding. */
void nvn_vk_land_note(int rule);
/** @brief Whether a mirror readback handed to the landing thread has not landed yet. */
bool nvn_vk_land_outstanding(void);
/** @brief Every readback up to this number landed together with the pages its page bitmap marked. */
uint64_t nvn_mirror_settled_gen(void);
/** @brief The batch whose page bitmap landed while its marked pages have not (the bitmap chain); 0 when none. */
uint64_t nvn_mirror_owe_seq(void);
/** @brief Whether [guest, guest + size) holds pages of the bitmap chain no readback holds yet. */
bool nvn_mirror_owed_at(uint64_t guest, uint64_t size);
/** @brief Writes the event signals queued behind landings that have landed (nvn_vk.c land_fire); any thread, mi.lock may be held. */
void nvn_vk_land_fire_now(void);
/** @brief Units of the bitmap chain the guest wrote before their bitmap landed and that had no merge base, since the last call. */
uint64_t nvn_mirror_owe_nobase(void);
/** @brief Whether pages of the bitmap chain are held by no readback yet. */
bool nvn_mirror_owes_unrecorded(void);
/** @brief The sequence number of the batch the readback just recorded goes with (before nvn_mirror_readback_sent). */
void nvn_mirror_readback_seq(uint64_t seq);
/** @brief Whether a readback was recorded into the batch being recorded and not sent yet. */
bool nvn_mirror_unsent_readback(void);
/** @brief Whether noted bytes or page marks wait for a readback to be recorded (not a bitmap in flight). */
bool nvn_mirror_spans_pending(void);
/** @brief With the layer's lock held: lands the bitmap chain and every queued event signal (submits what is needed). */
bool nvn_vk_land_complete_here(void);
/** @brief A guest change of the map over pages of the bitmap chain: takes the layer's lock if needed and lands it. */
void nvn_vk_land_for_change(void);

/**
 * @brief Bytes uploaded, bytes read back that differed, uploads made, bytes copied back for compares, and pages the
 * written-page bitmap noted, for the stats line.
 */
/** @brief The mirrors held (the diagnostic snapshot): how many, the guest bytes they cover and the staging bytes their uploads and readbacks hold. */
void nvn_mirrors_held(uint32_t *n, uint64_t *bytes, uint64_t *staging_bytes);
void nvn_mirror_stats(uint64_t *up, uint64_t *down, uint64_t *syncs, uint64_t *read, uint64_t *marked);

/**
 * @brief Causes a pending piece lands for (the tracker's NVN_LAND_*: read, write, fault, sync, upload, record, staging
 * reuse, free).
 */
#define NVN_MIRROR_CAUSES 9
/**
 * @brief The counts of on-demand landing (RELIFT_NVN_MIRROR_ON_DEMAND) and of the memory check (RELIFT_NVN_MEM_CHECK),
 * totals since the start. Must be 0: pending pages a CPU read reaches without landing them (probed at each report),
 * uploads that staged a unit with a pending GPU write, binds of a mirror range with CPU writes the last sync did not
 * upload, changes of the map or of the host protection over a pending page that left it pending (stale map). The
 * rest: pieces landed by cause, bytes the device wrote (registered as pending), landed, superseded by a later
 * batch's write before any CPU access (the saving) and dropped because their guest pages went away, pages pending at
 * the last probe, pages landed opened in place, pieces kept whole without a base; and readbacks landed before their
 * batch's wait because a change of the guest map came over them (map_early, either mode).
 */
typedef struct nvn_mirror_check {
    uint64_t unresolved, stale_upload, stale_bind, stale_map;
    /**
     * @brief Bindings (nvn_mirror_check_null) of a nonzero size at GPU address 0, and at an address no live pool
     * (mirror, import, placement or kept span) holds.
     */
    uint64_t null_bind, unmapped_bind;
    /** @brief Readback pieces whose device bytes were dropped: kept whole for want of a base (a lost write). */
    uint64_t dropped_gpu;
    uint64_t land[NVN_MIRROR_CAUSES];
    uint64_t registered_bytes, landed_bytes, superseded_bytes, dropped_bytes;
    /** @brief Device bytes read from a staging bank to refresh a pending unit's held shadow. */
    uint64_t pending_shadow_bytes;
    uint64_t pending_pages, inplace, kept;
    uint64_t map_early;
} nvn_mirror_check;
/**
 * @brief Test forcing for nvn_mirror_check_force: the next syncs upload nothing; collects arm pending pages, and
 * changes of the map change them, without landing them; readback pieces have no base (kept whole).
 */
enum { NVN_CHECK_FORCE_SKIP_SYNC = 1, NVN_CHECK_FORCE_SKIP_LAND = 2, NVN_CHECK_FORCE_NO_BASE = 4 };
/** @brief The counts (probing the pending pages first when the check is on). */
void nvn_mirror_check_take(nvn_mirror_check *out);
/**
 * @brief The memory check at a binding a program reads through its GPU address while pools are mirrored: what it is
 * (a draw's storage slot, a dispatch's storage buffer, a pool table piece), the program key (NULL: none), its stage
 * and slot (or c[0] offset), its GPU address and size, and where the replay stands (r, NULL: nowhere). A binding of a
 * nonzero size at address 0 counts as a null bind, one at an address no live pool holds as an unmapped bind; the
 * first one found is logged with the address's pools (nvn_gpu_describe). True when the check is set to stop: the
 * caller stops the replay with nvn_mirror_check_first.
 */
bool nvn_mirror_check_null(const char *what, const char *key, uint32_t stage, uint32_t slot, uint64_t gpu,
                           uint64_t size, const replay *r);
/** @brief The text of the first violation the memory check found ("" for none). */
const char *nvn_mirror_check_first(void);
/** @brief The per-present line of the counts (frames presents since the last), when on demand or the check is on. */
void nvn_mirror_check_report(uint64_t frames);
/**
 * @brief Sets RELIFT_NVN_MEM_CHECK as if read (0 off, 1 on, 2 stop, -1 read again) and the test forcing
 * (NVN_CHECK_FORCE_*); off or read again forgets the first violation found.
 */
void nvn_mirror_check_force(int mode, uint32_t force);
/**
 * @brief Sets RELIFT_NVN_MIRROR_ON_DEMAND as if read from the environment (-1: read it again), for tests; it takes
 * effect when the next mirror is made with none left.
 */
void nvn_mirror_on_demand_force(int on);
/** @brief Whether the mirrors land the device's writes on demand. */
bool nvn_mirror_on_demand(void);
/**
 * @brief Lands the pending GPU bytes of [guest, guest + size) in guest memory now: for relift code that hands guest
 * memory to the host kernel (a read through the CPU faults and lands by itself).
 */
void nvn_mirror_resolve(uint64_t guest, uint64_t size);
/** @brief Stops the game with a report (after flushing what is recorded). Returns RL_PENDING. */
int nvn_vk_stop(replay *r, const char *fmt, ...) RL_PRINTF(2, 3);
/** @brief The host format of an NVNformat; VK_FORMAT_UNDEFINED for one the layer does not map. */
VkFormat nvn_vk_format(uint32_t f, VkImageAspectFlags *aspect);
/** @brief Shader numeric kind of a color view: float 0, signed 1, unsigned 2. */
uint32_t nvn_vk_format_kind(VkFormat f);
/** @brief Draw a masked clear in a pass with just target bound. NULL color replaces stencil bits instead. */
bool nvn_clear_draw(const nvn_gfx *st, const rt *target, VkRect2D rect, const uint8_t *color, uint32_t mask,
                    uint32_t stencil);
/**
 * @brief The host format of the console's 24-bit depth with 8-bit stencil from the device's optimal-tiling features
 * of D24_UNORM_S8_UINT: D24S8 where it samples and renders it, else D32 float with 8-bit stencil.
 */
VkFormat nvn_vk_depth24_pick(VkFormatFeatureFlags d24s8);

void nvn_vk_probe_depth_variants(void);
/**
 * @brief Begins dynamic rendering on the queue's render targets, or keeps the open pass when it renders to the same
 * attachments; area gets their common extent. A target whose sync is pending (vimg.sync_pending) takes the bytes of
 * the newer images over its storage first, as the pass loads what it holds.
 */
bool nvn_vk_begin_rendering(replay *r, VkRect2D *area);
/**
 * @brief Whether a clear of render target t (its whole aspect) writes every byte of its image: one level and layer,
 * the bound level 0, no scissor cutting it and no smaller target narrowing the render area. Such a clear first
 * drops a pending sync (vimg.sync_pending): the bytes it would take are all overwritten.
 */
bool nvn_vk_clears_all(const replay *r, const rt *t);
/**
 * @brief nvn_vk_begin_rendering for a draw whose last pre-raster stage writes Layer when layered: the targets are
 * seen as 2D arrays over the layers every one of them spans (nvn_vk_begin_rendering when that is one).
 */
bool nvn_vk_begin_rendering_layered(replay *r, VkRect2D *area, bool layered);

struct nvn_module;
/** @brief Begin a geometry pass, using opt-in supersampling only for eligible draws and attachments. */
bool nvn_vk_begin_geometry(replay *r, VkRect2D *area, bool layered, const struct nvn_module *fs);
/**
 * @brief Ends the render pass the draws left open, with a barrier on all commands after it; nothing when none is open.
 * Every command recorded outside a pass ends it first (nvn_vk_begin), as do a submit and the game's barriers.
 */
void nvn_vk_end_rendering(void);
/**
 * @brief A command about to read v (a texture or image binding of a draw or dispatch): when v is an attachment of
 * the open render pass that an op of the pass may have written, the pass ends with its barrier first, so the read
 * sees what the pass drew. An attachment no op of the pass wrote stays attached and is noted as sampled; an op that
 * then writes it ends the pass first (begin_rendering).
 */
void nvn_vk_reading(const vimg *v);
/**
 * @brief The attachments the next op that opens or keeps a render pass may write (bit i: color target i, bit
 * MAX_RT: depth and stencil); every one when not set. One op only: begin_rendering takes it.
 */
void nvn_vk_pass_next_writes(uint32_t mask);
/**
 * @brief The ranges a dispatch about to be recorded touches: nvn_vk_dispatch_reset starts them, the buffer and image
 * calls add guest address ranges it reads or writes: an image by the bytes of its storage that the levels (one, or
 * level and those after it) hold in each layer a view names (0 layers for all from layer; one range for up to 8
 * layers, past that one span over them).
 */
void nvn_vk_dispatch_reset(void);
void nvn_vk_dispatch_buffer(uint64_t addr, uint64_t size, bool write);
void nvn_vk_dispatch_image(const vimg *v, uint32_t level, bool one_level, uint32_t layer, uint32_t layers, bool write);
/** @brief The dispatch may read or write memory no binding names (global loads and stores): it waits and is waited for. */
void nvn_vk_dispatch_anywhere(void);
/**
 * @brief Whether a program with an interface record of this kind may touch memory no binding names: global loads or
 * stores, or a texture or image reached through a register handle. Such a dispatch is ordered against every other.
 */
bool nvn_dispatch_unbounded(uint32_t kind);
/**
 * @brief Begins recording a dispatch: while the game's compute overlap mode lets dispatches overlap and other
 * dispatches ran with no barrier since, it records no barrier when the ranges it touches meet none that they write and
 * it writes none they read; otherwise (the console's default mode runs each dispatch after the one before) as
 * nvn_vk_begin, which ends the open dispatches with a barrier.
 */
bool nvn_vk_begin_dispatch(replay *r);
/** @brief The dispatch was recorded: its ranges join the open dispatches until the next barrier. */
void nvn_vk_dispatched(void);
/** @brief Whether a render pass of the layer's (begin_rendering) is open in the batch being recorded. */
bool nvn_vk_pass_open(void);
/** @brief The layer's render passes begun since the start (vkCmdBeginRendering of begin_rendering). */
uint64_t nvn_vk_passes_begun(void);
/** @brief Logs the render passes begun and ended per present since the last report, and what ended them. */
void nvn_vk_pass_report(double frames);
/** @brief The game's nvnCommandBufferBarrier: ends the open render pass (with its barrier), else a barrier alone. */
void nvn_vk_game_barrier(replay *r);
/** @brief nvn_vk_game_barrier for a game barrier of the given bits (nvnCommandBufferBarrier). */
void nvn_vk_game_barrier_bits(replay *r, uint32_t bits);
/** @brief Copies n guest bytes at addr into the arena (zero-filled to pad bytes); offset of the copy in *off. */
bool nvn_vk_upload(replay *r, uint64_t addr, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off);
/**
 * @brief Calls the SDK driver's getter name on a copy of the state bytes blob (at most 256 bytes) with the integer
 * arguments args, then out_n (at most 4) output pointers 4 bytes apart; out gets 4 words (16 bytes from the single
 * pointer when out_n is 1, so an array output fits), so it must hold 4. The integer result goes to *ret, the float
 * result to r->fret.
 */
int nvn_vk_getter(replay *r, const char *name, const void *blob, size_t n, const uint64_t *args, unsigned nargs,
                  unsigned out_n, uint32_t *out, uint64_t *ret);
/** @brief The host image of the texture at guest address tex, made and filled from its storage the first time; NULL after a stop. */
/**
 * @brief The samples of each pixel of the render targets st binds (1 for single-sampled ones), 0 with none bound;
 * false when they differ.
 */
bool nvn_vk_target_samples(const nvn_gfx *st, uint32_t *samples);
/**
 * @brief The host sample locations of n samples NVN keeps as nibbles (x | y << 4 in 1/16 pixel, nvnMultisampleState
 * GetSampleLocations gives each as nibble / 16): each is exactly nibble / 16, which a device of
 * nvn_vkdev.sample_location_counts places on that 1/16 grid point.
 */
static inline void nvn_vk_sample_locations(const uint8_t nib[16], uint32_t n, VkSampleLocationEXT out[16])
{
    for (uint32_t i = 0; i < n && i < 16; i++)
        out[i] = (VkSampleLocationEXT){ (float)(nib[i] & 15u) / 16.0f, (float)(nib[i] >> 4) / 16.0f };
}
/**
 * @brief Whether the 16 stored sample locations (x | y << 4) of a multisample state with the sample location grid on
 * give the positions it gives with the grid off, at n samples (the raster samples when above the state's samples).
 * The driver's BindMultisampleState (SDK 22.2.8 sdk 0x69a210 to 0x69a26c) writes the 16 stored slots as they are with
 * the grid; without it, it repeats the first n over the 16 slots at 2, 4 and 8 samples, writes them as stored at 16,
 * and repeats the first one at any other count. Without sample locations on it writes the standard positions and
 * never reads the grid flag.
 */
static inline bool nvn_ms_grid_is_plain(const uint8_t loc[16], uint32_t n)
{
    uint32_t p = n == 16 ? 16u : (n == 2 || n == 4 || n == 8) ? n : 1u;
    for (uint32_t i = p; i < 16; i++)
        if (loc[i] != loc[i % p])
            return false;
    return true;
}
/**
 * @brief Width and height from GetSampleLocationsGrid (SDK 22.2.8, FE sdk 0x667dd0). The larger of the
 * raster and color sample counts selects the grid; at one sample only the first location is used.
 */
static inline VkExtent2D nvn_ms_grid(uint32_t samples)
{
    return (VkExtent2D){ samples == 2 || samples == 4 ? 2u : 1u,
                         samples == 2 ? 4u : samples == 4 || samples == 8 ? 2u : 1u };
}

/** @brief The dither flag of nvn_pipe_key.alpha_to_coverage and of the A2C_SPEC constant. */
#define NVN_A2C_DITHER 0x100u
/**
 * @brief Whether the host's own alpha to coverage is the console's for a draw of a (nvn_pipe_key.alpha_to_coverage):
 * NVIDIA's, with the dither, at 1, 2, 4 or 8 samples (the RTX 3090's Vulkan masks are the dithered ones; it has no
 * 16-sample color targets). Elsewhere the fragment program computes the mask (A2C_SPEC).
 */
static inline bool nvn_a2c_native(uint32_t a)
{
    return a && g.nvidia && (a & NVN_A2C_DITHER) && (a & 0xffu) <= 8;
}
/** @brief The sample count of the host image of a texture of d->samples samples (NVN's 0 and 1 are one sample). */
static inline VkSampleCountFlagBits nvn_vk_sample_bits(const nvn_tex_desc *d)
{
    return d->samples > 1 ? (VkSampleCountFlagBits)d->samples : VK_SAMPLE_COUNT_1_BIT;
}
/**
 * @brief Fills multisample image v from its guest storage, every sample's bits unchanged (nvn_msaa.c); false with
 * why set when it cannot.
 */
bool nvn_msaa_upload(replay *r, vimg *v, const char **why);
/** @brief Stores every sample of multisample image v to its guest storage, bits unchanged; false when it cannot. */
bool nvn_msaa_write_back(replay *r, vimg *v);
/**
 * @brief Downsample's taps for a source of samples samples: the sample indices it averages (bits 4i to 4i + 3) and
 * their count (nvn_msaa.c downsample_taps).
 */
bool nvn_msaa_downsample_taps(uint32_t samples, uint32_t *taps, uint32_t *n);
/** @brief Replay Downsample with its two decoded views, zero-initialized when absent. */
int nvn_vk_downsample(replay *r, const nvn_cmd *e, const nvn_view views[2]);
/** @brief Records the mean of the taps in src's layer into target (format f, w by h); false with why. */
bool nvn_msaa_resolve(replay *r, vimg *src, uint32_t layer, VkImageView target, VkFormat f, uint32_t w, uint32_t h,
                      const char **why);
/** @brief Frees what v's sample moves keep (vimg.msaa). */
void nvn_msaa_free(vimg *v);
/**
 * @brief The guest's sample grid of a texture of samples samples, gw by gh texels a pixel, and the cell of each
 * sample (cx | cy << 2 in bits 4s to 4s + 3); false for other counts.
 */
bool nvn_msaa_cells(uint32_t samples, uint32_t *gw, uint32_t *gh, uint64_t *cells);
/** @brief The layer's single-sample upload of v from its storage (not for multisample images). */
bool nvn_vk_fill_plain(replay *r, vimg *v);
/** @brief The layer's single-sample write-back of v to its storage (not for multisample images). */
bool nvn_vk_store_plain(replay *r, vimg *v);
/** @brief Frees an image that is in no list (its views, memory and the struct itself). */
void nvn_vk_image_drop(vimg *v);
/** @brief Whether the layer can make a host image of the texture d describes (its format, target and samples). */
bool nvn_vk_can_image(const nvn_tex_desc *d);
vimg *nvn_vk_image(replay *r, uint64_t tex);
/** @brief The host image of the texture described by d (texture tex names it in messages), as nvn_vk_image. */
vimg *nvn_vk_image_desc(replay *r, const nvn_tex_desc *d, uint64_t tex);
/**
 * @brief What every lookup of v's texture does to v before returning it: v takes the newer writes of the images over
 * its storage (its alias sync). Returns v, or NULL with the game stopped when a newer image cannot be written back.
 */
vimg *nvn_vk_image_sync(replay *r, vimg *v);
/** @brief Refills v from its storage when the CPU may have changed the bytes (nvn_vk.c); false when the refill fails. */
/**
 * @brief Brings up to date, by an image copy, the images the texture set keeps for every registered texture
 * (vimg.synced) over the same rows as an image the GPU wrote after write stamp since; one over the bytes in another
 * layout takes them when a draw binds it. False with the game stopped when one cannot be.
 */
bool nvn_vk_sync_aliases(replay *r, uint64_t since);
/** @brief Whether nvn_vk_refresh of v would neither read guest bytes nor refill it now (no sync pending, written by the
 * GPU, checked this frame, or a whole-storage watch with no write since). */
bool nvn_vk_refresh_quiet(const vimg *v);

enum { NVN_QUIET_NOT, NVN_QUIET_WRITTEN, NVN_QUIET_WATCHED, NVN_QUIET_FRAME };

int nvn_vk_quiet_reason(const vimg *v);
void nvn_texset_image_event(const vimg *v);
/**
 * @brief Whether bytes, v's storage, hash other than they did when v was last filled from them; keeps the new hash, so
 * the next call compares with these bytes.
 */
bool nvn_vk_bytes_changed(vimg *v, const uint8_t *bytes);
bool nvn_vk_refresh(replay *r, vimg *v);
/**
 * @brief Why texture host images took or checked guest bytes, since the start (never cleared): the causes of the
 * per-present line "texture refreshes per present by cause". Each fill (upload from guest bytes) counts once, under
 * the cause its trace note names.
 */
typedef struct nvn_vk_tx {
    /** @brief Refresh checks whose write watch fired (or that had no watch over every byte) and hashed the whole
     * storage to find the bytes equal: no fill. */
    uint64_t watch;
    /** @brief Images made again over the storage and layout of an earlier image (that image's pool went), filled. */
    uint64_t generation;
    /** @brief Fills of an image whose bytes changed: a different hash, or a refill on the GPU without one. */
    uint64_t content;
    /** @brief Fills for an alias sync: another image's bytes taken through guest memory. */
    uint64_t alias;
    /** @brief Images made over a storage and layout never seen before, filled. */
    uint64_t first;
    /** @brief Fills of buffer textures, made at every use. */
    uint64_t buffer;
    /** @brief ASTC level-layers decoded on the CPU, and the RGBA8 bytes they gave. */
    uint64_t astc, astc_bytes;
} nvn_vk_tx;
/** @brief The texture fill counts since the start (nvn_vk_tx). */
void nvn_vk_tx_counts(nvn_vk_tx *out);
/** @brief The single-level 2D R8_UINT view of v a shading-rate image binds through, or NULL when v cannot be one. */
VkImageView nvn_vk_rate_view(vimg *v);
/** @brief Convert a word-aligned index buffer in place, rounded up to whole words. */
bool nvn_vk_rate_convert(uint64_t gpu, uint32_t bytes, const uint8_t lut[16]);
/** @brief Make or refresh the KHR attachment for a 2D R8_UINT source. */
VkImageView nvn_vk_rate_attachment(replay *r, vimg *v, const uint8_t lut[16]);
/**
 * @brief A view of v of type t: over all its levels and the layers t takes
 * with the texture's swizzle (kept with v), or, given nv, with the levels,
 * layers, swizzle and depth-stencil mode of that texture view (the caller's
 * to destroy). A level or layer count of 0 in nv takes every level or layer
 * from its base on: the SDK driver's texture descriptor code (SDK 22.2.0,
 * NVN2) reads a view's level count of 0 as the texture's last level. NULL on
 * failure.
 */
VkImageView nvn_vk_view(vimg *v, VkImageViewType t, const nvn_view *nv);
/**
 * @brief The components of a host view of a texture described by d seen through nv (NULL for none): the view's
 * swizzle when it sets one, else the texture's. Returns the guest format the view reads the texture as.
 */
uint32_t nvn_vk_view_components(const nvn_tex_desc *d, const nvn_view *nv, VkComponentSwizzle out[4]);
/** @brief The most views an image keeps (vimg.kept); a view past them is made for the caller, as before. */
#define NVN_VK_KEPT_MAX 64u
/**
 * @brief nvn_vk_view, but a view made for nv is kept by v (looked up by its create info, destroyed with v) and
 * *own is false. Only when v already keeps NVN_VK_KEPT_MAX others is a new one made that the caller destroys
 * (*own true).
 */
VkImageView nvn_vk_view_kept(vimg *v, VkImageViewType t, const nvn_view *nv, bool *own);
/** @brief nvn_vk_storage_view, but the view is kept by v the same way, *own as in nvn_vk_view_kept. */
VkImageView nvn_vk_storage_view_kept(vimg *v, VkImageViewType t, VkFormat f, uint32_t level, uint32_t layer,
                                     uint32_t layers, bool *own);
void nvn_vk_written(vimg *v);
/**
 * @brief Whether u's storage holds what the GPU last wrote to u: u was written back at its current write stamp and no
 * write-back of older contents over any of its bytes came after (a newer image's bytes there are newer data, kept).
 * False when too many write-backs came after to tell.
 */
bool nvn_vk_wb_current(const vimg *u);
/** @brief Notes that u's bytes were just written back to its storage. */
void nvn_vk_wb_note(vimg *u);
/**
 * @brief The images over any byte of guest bytes [guest, guest + size) that the GPU wrote after their bytes were last
 * written back to their storage (nvn_vk_wb_current), oldest write first: at most max in out. Returns how many there
 * are, which is more than max when they do not all fit.
 */
/** @brief Counts one guest call made while replaying, under name, for the per-present line (a diagnostic). */
void nvn_vk_count_guest_call(const char *name);
uint32_t nvn_vk_unsaved_over(uint64_t guest, uint64_t size, vimg **out, uint32_t max);
int nvn_vk_reading_buffer(replay *r, uint64_t guest, uint64_t size);
/**
 * @brief Takes out of the images a texture can find or copy from every image whose memory pool was removed after it
 * was made (finalized, or another object made at the pool's address). The pool's memory is the game's again, and the
 * console's GPU wrote the image's texels when it drew them, so nothing of the image may land in that memory later.
 * The image stays allocated, as a render target or texture binding may still name it.
 */
void nvn_vk_retire_images(void);
VkImageView nvn_vk_storage_view(const vimg *v, VkImageViewType t, VkFormat f, uint32_t level, uint32_t layer,
                                uint32_t layers);
/**
 * @brief The host format of a view of v as NVNformat format (aspect in
 * *aspect): a color format with v's texel block size and shape, or
 * VK_FORMAT_UNDEFINED.
 */
VkFormat nvn_vk_view_format(const vimg *v, uint32_t format, VkImageAspectFlags *aspect);
/** @brief Reserve n mapped bytes at *off, or NULL on failure. Fill before any operation that can flush the batch. */
void *nvn_vk_reserve_upload(replay *r, uint64_t n, uint64_t align, uint64_t *off);
/** @brief Copies n host bytes into the arena (zero-filled to pad bytes); offset of the copy in *off. */
bool nvn_vk_upload_bytes(replay *r, const void *src, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off);
/** @brief Mark chunks touched by the upload [at, at+n) in the arena's dirty bitmap. */
void nvn_arena_mark(uint64_t *dirty, uint64_t at, uint64_t n);
/** @brief Zero arena padding [p0,p1), retaining marks on partially cleared chunks. */
void nvn_arena_zero(uint64_t *dirty, uint8_t *map, uint64_t p0, uint64_t p1);
/**
 * @brief A hash of n bytes for the bank cache: four independent multiply chains over 32-byte blocks (the cache still
 * compares the bytes, so a collision costs a missed hit, never wrong bytes).
 */
uint64_t nvn_bank_hash(const void *src, uint64_t n);
/**
 * @brief nvn_vk_upload_bytes for a uniform bank, which the GPU only reads: when the batch being recorded already
 * holds the same n bytes padded the same way, their offset is given instead of a new copy.
 */
bool nvn_vk_upload_bank(replay *r, const void *src, uint64_t n, uint64_t pad, uint64_t align, uint64_t *off);
/** @brief The layout of the texture set (set 2); NULL when it cannot be made (nvn_texset.c). */
VkDescriptorSetLayout nvn_texset_layout(void);
/** @brief The recording batch slot changed to slot: replaced storage views are listed under it (nvn_texset_release). */
void nvn_texset_slot(uint32_t slot);
/** @brief Destroys the storage views slot's batch had replaced; called once that batch has finished. */
void nvn_texset_release(uint32_t slot);
/**
 * @brief The texture set makes only its set layout, not its descriptor pool, set and per-id tables (about 1.7 GB on an
 * Adreno 740 with 621378 ids): for a process that makes pipelines and never draws (relift_compile_check). A pipeline
 * depends on the set layout only, which stays the same, so what the driver compiles is the same. Call before the first
 * nvn_texset_layout; nvn_texset is NULL then.
 */
void nvn_texset_layout_only(void);
/** @brief The texture set, to bind as set 2. */
VkDescriptorSet nvn_texset(void);
/**
 * @brief The texture set's side of a replay range prepared by another thread (nvn_texset.c). While a group of ranges is
 * prepared (nvn_texset_group_begin .. end) the replay thread does not bind textures, so the slot table and the handle
 * set memo are read-only for the threads preparing ranges. A preparing thread's handle set binds (nvn_texset_bind_set)
 * take only memo hits whose images need nothing (nvn_vk_image_idle), and log what a hit does to shared state (the
 * slots it marks busy, the images it stamps, the memo entries it uses); anything else fails the range. Joining the
 * range (nvn_texset_log_join, on the replay thread, in range order) checks every logged image is still idle and
 * applies the log as a serial replay would have made those changes; false: the range is replayed in place.
 */
typedef struct nvn_texset_log nvn_texset_log;
nvn_texset_log *nvn_texset_log_new(void);
void nvn_texset_log_free(nvn_texset_log *l);
/** @brief The calling thread logs into l (NULL: the replay thread's own binds); l is emptied when set. */
void nvn_texset_log_use(nvn_texset_log *l);
bool nvn_texset_log_failed(const nvn_texset_log *l, const char **why);
bool nvn_texset_log_join(replay *r, nvn_texset_log *l);
/* Only the owner may consume a prepared log, without intervening replay. */
bool nvn_texset_log_prepare(const nvn_texset_log *l);
void nvn_texset_log_publish(nvn_texset_log *l, bool trim);
void nvn_texset_publish_uses(void);
void nvn_vk_publish_idle_image(vimg *v, bool trim, bool syncing);
void nvn_texset_group_begin(void);
void nvn_texset_group_end(void);
/** @brief Whether a group of ranges is being prepared (the replay thread binds no texture meanwhile). */
bool nvn_texset_group_on(void);
/** @brief Test hook: the slots marked busy since uses were last recorded, in order (at most max), with the handle set
 * bind calls and memo hits so far; the count. */
uint32_t nvn_texset_test_bound(uint32_t *out, uint32_t max, uint64_t *calls, uint64_t *hits);

/**
 * @brief Makes the texture set hold texture handle's texture (in each array
 * its view type fits) and sampler; *kind gets its numeric kind (0 float,
 * 1 signed, 2 unsigned) and *dim its dimension (the translator's Dim).
 * *slot gets the slot the texture holds in the set: the arrays have room for
 * fewer ids than a handle can name, so the handle a program reads must carry
 * the slot in place of the id. A re-bound id keeps its slot. Returns RL_OK,
 * or RL_PENDING after a stop.
 */
int nvn_texset_bind(replay *r, uint32_t handle, uint32_t *kind, uint32_t *dim, uint32_t *slot);
int nvn_texset_bind_set(replay *r, const void *owner, uint32_t bank, uint32_t n, const uint32_t *handles, uint32_t *kind,
                        uint32_t *dim, uint32_t *slot);
extern uint64_t nvn_texset_bind_set_hits, nvn_texset_bind_set_calls;
/** @brief Logs the handle set memo's binds, hits and misses by cause per present since the last call. */
void nvn_texset_bind_set_report(double frames);
/**
 * @brief nvn_texset_bind for a separate texture handle: the texture only, no sampler, whose id the handle leaves 0.
 * *slot gets UINT32_MAX when no texture is registered under the handle's id (the program then reads a null
 * descriptor instead of the draw stopping on a stale binding).
 */
int nvn_texset_separate_texture(replay *r, uint32_t handle, uint32_t *slot);
/**
 * @brief Makes the texture set hold every texture and sampler registered in the guest's pools, each texture in the slot
 * of its own id, and brings them up to date once per presented frame: a program that reads a texture handle out of
 * memory names the id, which the host cannot rewrite, so the pool's whole contents must be where the id points (the
 * console's model: a pool holds every descriptor). A texture registered under an id the set cannot hold in a slot of
 * its own stops, naming the id and the limit. Returns RL_OK, or RL_PENDING after a stop.
 */
int nvn_texset_sync_registered(replay *r);
/**
 * @brief nvn_texset_sync_registered for a draw whose register handles name only the n ids in ids (the program's
 * handle loads, evaluated at the draw): takes pending registrations the same way, then refreshes only those of the
 * ids that are synced, each again only after a guest or GPU write since its last refresh in this present.
 */
int nvn_texset_sync_named(replay *r, const uint32_t *ids, uint32_t n);
/** @brief Refreshes nvn_texset_sync_named made since the start, which tests count. */
uint64_t nvn_texset_named_refreshes(void);
/** @brief Bytes of image uploads from guest bytes since the start (the frame trace's per-present Y bytes, summed). */
extern uint64_t nvn_vk_image_upload_bytes;
extern uint64_t nvn_ab_ctr[8];
void nvn_vk_diag_who(const char *what, uint64_t lo, uint64_t hi);
struct nvn_module;
/**
 * @brief The texture ids the register handles of m (stage s's program) may name at this draw, from its
 * NVN_IFACE_HANDLE_LOAD records evaluated over the stage's banks and storage slots (nvn_draw.c), into ids (256). 0 when
 * some load cannot be evaluated exactly, with *why 1 (not evaluated), 2 (slot unreadable) or 3 (a GPU write pending).
 */
uint32_t nvn_draw_handle_load_ids(replay *r, const struct nvn_module *m, uint32_t s, uint32_t *ids, int *why);
/** @brief Image uploads from guest bytes since the start: the work a refresh did, which tests count. */
uint64_t nvn_vk_uploads(void);
/**
 * @brief Keeps in its slot, with its sampler, the registered texture each word of a constant bank's bytes (size of
 * them) names that a program may load as a handle from a register: the word at offset, or with indexed every word from
 * offset to the end. A word that names no registered texture, or an id past the ones with a slot of their own, is not
 * a handle the program can sample and is left alone.
 */
int nvn_texset_bind_words(replay *r, const uint8_t *bytes, uint32_t size, uint32_t offset, bool indexed);
/** @brief nvn_texset_bind_words that keeps what it bound by key (the caller's handle source) for RELIFT_NVN_WORDS_MEMO. */
int nvn_texset_bind_words_keyed(replay *r, uint64_t key, const uint8_t *bytes, uint32_t size, uint32_t offset,
                                bool indexed);
/** @brief Handle-source counts since the last call (calls, indexed calls, words read, registered ids among them), for RELIFT_NVN_KIND_STATS; resets them. */
void nvn_texset_words_stats(uint64_t out[4]);
/** @brief Instructions the calling thread retired so far (a per-thread hardware counter), 0 where the host has none. */
uint64_t nvn_vk_thread_insns(void);
/** @brief The bank kind of the next bank upload, for the hash counts. */
extern _Thread_local uint32_t nvn_bank_kind;
/** @brief The calling thread's L1 data read misses and last-level cache misses so far (zeros where there are no counters). */
void nvn_vk_thread_misses(uint64_t out[2]);
/** @brief RELIFT_NVN_DRAW_PHASES=1: logs per present the instructions of each phase of a draw and how often its inputs changed. */
void nvn_draw_phase_report(double frames);
/** @brief RELIFT_NVN_DRAW_PHASES forced on (1, 2) or off (0) for tests; -1 reads the setting again. */
void nvn_draw_phase_force(int on);
/** @brief How many draw phase reports nvn_draw_phase_report has made. */
uint64_t nvn_draw_phase_reports(void);
/**
 * @brief The per-present reports at the end of a report window: the command kind report under RELIFT_NVN_KIND_STATS
 * (which ends with the draw phases), else the draw phase report alone, so RELIFT_NVN_DRAW_PHASES prints on its own.
 */
void nvn_vk_frame_end_reports(double frames, double replay_ms);
/** @brief Whether the view nv of image v names a format the host can give the image (no format change, or one of the same block footprint). */
bool nvn_texset_view_fits(const vimg *v, const nvn_view *nv);
/** @brief How many texture ids sit in a slot of their own number (0 before the set is made). */
uint32_t nvn_texset_pinned(void);
/** @brief Whether the texture set's layout declares the storage image array at binding (true when there is no set). */
bool nvn_texset_declares_image(uint32_t binding);
/** @brief How formatted surface accesses reach a slot's storage image (see nvn_texset_surface_kind). */
enum { NVN_SURFACE_DIRECT, NVN_SURFACE_RGB9E5, NVN_SURFACE_NONE };
/**
 * @brief The value of a formatted surface access's kind constant (the translator's TEXTURE_KIND_SPEC constants) for
 * the storage image in slot whose numeric kind is kind: kind itself when the host device stores the image's format,
 * NVN_SURFACE_KIND_RGB9E5 for an E5B9G9R9 image, whose texels the access moves unchanged through the 32-bit raw view,
 * UINT32_MAX when the host can store the format neither way.
 */
uint32_t nvn_texset_surface_kind(uint32_t slot, uint32_t kind);
/** @brief The NVN format of the texture in slot (0 when it holds none). */
uint32_t nvn_texset_format(uint32_t slot);
/** @brief The kind constant value that has a formatted surface access move an E5B9G9R9 image's 32-bit texels
 * unchanged through its raw view, as the console does (the translator's SURFACE_KIND_RGB9E5). */
#define NVN_SURFACE_KIND_RGB9E5 4u
/** @brief Texture ids that also hold storage images (0 when the set could not be made). */
uint32_t nvn_texset_images(void);
/**
 * @brief The layers a sampling view of v sees: the view's count, else those of the image from the view's first one
 * (an image's layers as its host image has them: six for a cube, whose descriptor depth is 1). nv NULL for no view.
 */
uint32_t nvn_texset_view_layers(const vimg *v, const nvn_view *nv);
/**
 * @brief The dimensions (bits of the translator's Dim) a texture of Dim dim, width by height texels and layers array
 * layers is sampled as. A square 2D array of 6 or more layers also has a cube view, and a cube array view when its
 * layers are a multiple of 6: the guest makes cube maps as 2D arrays and samples them as cubes.
 */
uint32_t nvn_texset_fit(uint32_t dim, uint32_t width, uint32_t height, uint32_t layers);
/** @brief Makes the texture set's sampler id hold the sampler registered under it (a default sampler when none is). */
int nvn_texset_sampler(replay *r, uint32_t id);
/**
 * @brief Binds the image an image handle names as a storage image: *slot
 * gets the index the translated program reads it at (what the layer
 * writes for the handle into the program's bank), *kind and *dim as for
 * nvn_texset_bind.
 */
int nvn_texset_image(replay *r, uint32_t handle, uint32_t *slot, uint32_t *kind, uint32_t *dim);
/**
 * @brief Makes the texture set hold what stage s's separate handles (nvnCommandBufferBindSeparateTexture and
 * BindSeparateSampler) name, and puts the slot of each separate texture in place of its id in the stage's host copy of
 * c[2], bank2_host (the program combines the texture word and the sampler word into the handle it samples with, so
 * the combined word carries the slot and the sampler id). A texture that is no longer registered reads as 0. Returns
 * RL_OK, or RL_PENDING after a stop.
 */
int nvn_separate_handles(replay *r, uint32_t s);
/** @brief Frees what draws of slot's batch held (its descriptor pool); called once that batch has finished. */
void nvn_draw_reset(uint32_t slot);
/** @brief Makes slot the one draws take descriptor sets for. */
/** @brief Makes what batch slot slot needs from the draw module (on its first use); false when the device refused. */
bool nvn_draw_slot_ready(uint32_t slot);
void nvn_draw_slot(uint32_t slot);
/** @brief Tests only: whether the batch slot draws record into has its descriptor pool. */
bool nvn_draw_test_slot_has_pool(void);
/** @brief Test hook: a draw's sets for its buffer writes as draw() makes them (the set memo, then nvn_rec_sets). */
int nvn_draw_test_sets(replay *r, const VkDescriptorSetLayout layouts[2], const nvn_buffer_write *key, uint32_t n,
                       VkDescriptorSet sets[3]);
/** @brief Runs a recorded nvnCommandBufferEvaluateDlss with the player's upscaler (nvn_dlss.c); RL_OK or a pending stop. */
int nvn_dlss_run(replay *r, const nvn_cmd *e);

/**
 * @brief One upscale by relift's stage inside the game's frame (relift/upscale.h place 1): a DLSS evaluation
 * (nvn_dlss_run) or a game's own upscale pass a mod asked to replace (nvn_scene.c). in and out are the host images,
 * seen through color_view and out_view (NULL: the whole image, level 0); ui has the flags, rectangles (0 sizes: the
 * rest of the image) and jitter, its handles and sizes are filled here.
 */
typedef struct nvn_upscale_job {
    /** @brief What runs, for messages. */
    const char *what;
    /** @brief Names the evaluation's history: a new stream or new sizes reset it. */
    uint64_t stream;
    /** @brief The stage's choice (rl_upscale_resolve's). */
    uint32_t choice;
    vimg *in, *out;
    const nvn_view *color_view, *out_view;
    rl_upscale_inputs ui;
    /** @brief Fills ui's depth, motion and other side images for a temporal choice, after any flush; NULL for none. */
    int (*sides)(replay *r, void *arg, rl_upscale_inputs *ui);
    void *sides_arg;
    /** @brief Called once when the history resets, to log what runs; NULL for none. */
    void (*said)(void *arg, const rl_upscale_inputs *ui, uint32_t iw, uint32_t ih);
    void *said_arg;
    /** @brief The game's jitter comes from a mod (relift/jitter.h): offer it while a temporal choice runs. */
    bool offer_jitter;
} nvn_upscale_job;

/** @brief Runs j (see nvn_upscale_job): RL_OK, RL_PENDING, or a stop. */
int nvn_upscale_run(replay *r, const nvn_upscale_job *j);

/** @brief Notes a draw for the scene camera a mod's replaced upscale pass needs (relift/scene_upscale.h). */
void nvn_scene_draw(replay *r);
/** @brief Whether the dispatch of program key is the pass a mod asked to replace; true starts noting its bindings. */
bool nvn_scene_wants(const char *key);
/**
 * @brief Whether a pass's bindings have a game upscale's shape (the scene description's "*"): the scene camera was
 * seen this frame (have) on a sw x sh target, the pass samples one texture of that size (tw x th) and writes one image
 * (ow x oh) at least as large and larger on one side. Pure.
 */
bool nvn_scene_shape(bool have, uint32_t sw, uint32_t sh, uint32_t ntex, uint32_t nimg, uint32_t tw, uint32_t th,
                     uint32_t ow, uint32_t oh);
/** @brief The matched pass's luma strength, or zero for missing data and unrelated passes. */
float nvn_scene_detail(const rl_scene_upscale *d, const char *key, const uint8_t *push, uint32_t bytes);
/** @brief Set while a pass's bindings are noted (nvn_scene_wants until nvn_scene_replace). */
extern bool nvn_scene_capturing;
/** @brief Notes one texture (image false) or image (true) the pass binds, in bind order. */
void nvn_scene_note_texture(vimg *v, bool image);
/**
 * @brief Runs relift's stage in place of the pass nvn_scene_wants took: *done true when it ran (leave the dispatch
 * out), false when the game's pass runs (the choice is the game's, or the bindings are not the mod's).
 */
int nvn_scene_replace(replay *r, bool *done, uint32_t push_bytes);
/** @brief Replays an NVN_CMD_CUDA_LAUNCH of the console DLSS library (nvn_dlss.c). */
int nvn_dlss_launch(replay *r, const nvn_cmd *e);
/** @brief Frees what DLSS evaluations held for slot's batch (called once that batch has finished). */
void nvn_dlss_reset(uint32_t slot);
/** @brief Makes slot the one DLSS evaluations hold their views for. */
void nvn_dlss_slot(uint32_t slot);
/**
 * @brief Runs a draw-state or draw command of nvn_draw.c; RL_OK, RL_PENDING after a stop (the stop is raised and
 * reported already), or NVN_UNHANDLED when it is not one.
 * GPU counters: the driver's ResetCounter writes only a CLEAR_REPORT_VALUE
 * method, so a counter reported before any draw ran since its reset reads 0
 * (the report is the value then the timestamp); a counter no reset covers or
 * a draw has run on stops, since the host device does not count.
 */
int nvn_draw_range_cmd(replay *r, const nvn_cmd *e);
int nvn_draw_cmd(replay *r, const nvn_cmd *e);
struct nvn_pipe_key;
/** @brief The fixed-function part of a draw's pipeline key from r's draw state (as a draw makes it); for tests. */
int nvn_draw_fixed_key(replay *r, struct nvn_pipe_key *k);
/** @brief Sets RELIFT_NVN_SHADOW_STATE's mode (0 off, 1 on, 2 check) in place of the environment; for tests. */
void nvn_draw_shadow_force(int mode);
/** @brief The conservative raster mode (mode, n) that is post-snap rasterization, which the host has. */
/**
 * @brief The value the driver's default-state stream writes to SET_CONSERVATIVE_RASTER_CONTROL before any draw (a
 * constant at ro 0xbb6ec8 of one game's sdk): post-snap triangles, lines and points, uncertainty region 512, bloat 0.
 */
#define NVN_CONSERVATIVE_CONTROL_DEFAULT 0x00030000u
/**
 * @brief SET_VARIABLE_PIXEL_RATE_SHADING_TABLE_SELECT (NVC797 0x02cc) as the driver's default-state stream leaves it
 * (one game's sdk ro 0xbb88b8, an inline write of 1): the palette is picked by the VPRS table index.
 */
#define NVN_SHADING_TABLE_SELECT_DEFAULT 1u
/**
 * @brief Choose full rate (0), NV dynamic palette (1) or KHR attachment (2) for active viewports and the given sample count.
 */
int nvn_shading_rate_state(replay *r, nvn_gfx *st, uint32_t samples, uint32_t *on);
/** @brief Binds the shading-rate image and the selected palette for every active viewport. */
void nvn_shading_rate_bind(const nvn_gfx *st);
/**
 * @brief True for a palette rate VK_KHR_fragment_shading_rate can give (one invocation per pixel or per 2x1 to 4x4
 * pixels, 5 to 11); cull and the per-sample rates (0 to 4) it cannot.
 */
bool nvn_shading_rate_khr_has(uint8_t rate);
/** @brief KHR attachment prerequisites for this conversion path. */
bool nvn_khr_rate_supported(bool attachment, bool bda, uint32_t format, VkExtent2D min, VkExtent2D max);
/** @brief Translate NV rates to KHR log2(width):log2(height) if all are supported for the sample count. */
bool nvn_khr_palette(const uint8_t pal[16], uint32_t supported, uint8_t lut[16]);
/** @brief Draws of the mesh pipeline (mesh) or the vertex pipeline run in geometry processing mode mode. */
bool nvn_geometry_mode_draws(uint32_t mode, bool mesh);
/** @brief SET_CONSERVATIVE_RASTER_CONTROL after nvnCommandBufferSetConservativeRasterMode(mode, n) on a register holding cur. */
uint32_t nvn_conservative_control(uint32_t cur, uint32_t mode, uint32_t n);
/** @brief The register value rasterizes as the host's conservative rasterization does: both snap modes post-snap and no copy of inner to outer. */
bool nvn_conservative_control_is_post_snap(uint32_t control);
/** @brief One indirect draw record: the GL indirect command NVN reads. */
typedef struct nvn_indirect_draw {
    uint32_t count, instances, first, base_instance;
    int32_t base_vertex;
} nvn_indirect_draw;
/** @brief The bytes between indirect draw records: stride, or the packed record size (20 indexed, 16 not) for 0. */
uint32_t nvn_indirect_stride(bool indexed, int64_t stride);
/** @brief Reads the indirect draw record at rec (indexed: the elements form with a base vertex). */
void nvn_indirect_record(const uint8_t *rec, bool indexed, nvn_indirect_draw *out);
/** @brief Runs one recorded command of r's command set on the host device, as a submit replays it. */
int nvn_vk_cmd(replay *r, const nvn_cmd *e);
/** @brief What nvn_draw_cmd returns for a command it does not run; distinct from RL_OK and RL_PENDING. */
#define NVN_UNHANDLED (-1)
/**
 * @brief Whether the draw about to run is rendered: *run is false after nvnCommandBufferSetRenderEnable(false), and,
 * after a conditional render enable, when the two counters (the 64-bit values 16 bytes apart at its address) are not
 * in the relation it names. The counters are read after the host device finished what was recorded. RL_OK or a pending
 * stop.
 */
/**
 * @brief Notes what a mesh pass whose programs store to guest memory (stores) may write: the task, mesh and fragment
 * stages' storage slot ranges (a program storing through global addresses marked the batch when it was looked up).
 */
void nvn_draw_mesh_mark_writes(const nvn_gfx *st, bool stores);
/**
 * @brief The write set a native task or mesh draw of stage s of m adds to the batch being recorded when its records
 * range every built-address store: those ranges from the stage's c[0] and c[1], or the bind's rule when one cannot be
 * computed (mesh_store_ranges, for the tests).
 */
void nvn_draw_mesh_store_ranges_at(replay *r, const nvn_gfx *st, const struct nvn_module *m, uint32_t s);
/**
 * @brief Notes a storage range [gpu, gpu + size) program m binds for the mirror readback (cause NVN_MW_*) when m can
 * store to guest memory (its stores_guest); a read-only program's bindings are never copied back. A program whose
 * writes all mark their pages (nvn_draw_writes_marked) has the bitmap's pages read back instead of the whole range;
 * any other storing program's range is read back whole (nvn_mirror_binding_by counts it as a fallback).
 */
void nvn_draw_mirror_storage(const struct nvn_module *m, uint64_t gpu, uint64_t size, int cause);
/**
 * @brief Whether every guest-memory write program m makes marks its pages in the written-page bitmap: it has some
 * (global stores or stores through its slots and bases) and none of them takes a path without marks.
 */
bool nvn_draw_writes_marked(const struct nvn_module *m);
int nvn_draw_render_enabled(replay *r, bool *run);
/**
 * @brief Like nvn_draw_render_enabled, but a condition whose first counter is a samples-passed report pending in the
 * batch being recorded (its reset and its query slots in the same batch, of the same queue) and whose second is known
 * may be decided on the device: *run is then true and r->st->cond_buf names the predicate that gates the command
 * (nvn_cond_begin, nvn_cond_end) with RELIFT_NVN_COND_GPU=1 (off by default: it waits); =check decides on both and
 * counts mismatches.
 */
int nvn_draw_render_enabled_gpu(replay *r, bool *run);
/** @brief Opens conditional rendering on st's predicate around the next command, when the device decides it. */
void nvn_cond_begin(const nvn_gfx *st);
/** @brief Closes what nvn_cond_begin opened. */
void nvn_cond_end(const nvn_gfx *st);
/**
 * @brief The device predicate of a conditional render whose first counter is the samples-passed report at guest
 * address at, pending in the batch being recorded or in one in flight whose completion has not begun, against the second counter's known value other: records the copy
 * of its occlusion query results and the predicate's computation (runs when equal == (sum == other)), and returns the
 * predicate word's buffer and offset; false when the report is not of that form or the device cannot.
 */
bool nvn_counters_cond_gpu(uint64_t at, uint64_t other, bool equal, VkBuffer *buf, uint64_t *off);
/**
 * @brief The device predicate of a conditional render whose two counters are the 64-bit values at guest addresses at
 * and at + 16, in an imported pool, that no report pending writes but a batch in flight may: records their copy from
 * the pool after that batch in queue order and the predicate's computation (runs when equal == (first == second)), as
 * the console's GPU reads them when it reaches the draw; false when the pool is not imported or the device cannot.
 */
bool nvn_counters_cond_mem(uint64_t at, bool equal, VkBuffer *buf, uint64_t *off);
/**
 * @brief Why the last nvn_counters_cond_gpu declined: 1 no device support, 2 no report at the address in the batch
 * being recorded or one in flight (or its completion has begun), 3 another report overlaps it, 4 not a valid samples-passed report, 5 its reset not in the batch or
 * its query slots of other queues (or too many), 6 the ring is full; 0 when it decided.
 */
extern int nvn_counters_cond_why;
/** @brief At the start of a batch's command buffer cb: resets the draw queries of the slot's previous batch. */
void nvn_counters_batch_begin(VkCommandBuffer cb);
/** @brief Test seam: counter events stay in the pass (1) or not (0) from now on, -1 for the device's answer again. */
void nvn_counters_query_in_pass_force(int on);
/** @brief Whether counter events stay in an open render pass now. */
bool nvn_counters_query_in_pass_now(void);
/** @brief Counter events since the start that ended an open render pass, and those kept inside one. */
void nvn_counters_pass_counts(uint64_t *breaks, uint64_t *kept);

/** @brief The predicate word at off as the device last wrote it (host-visible ring), for the check mode. */
uint32_t nvn_counters_cond_word(uint64_t off);
/**
 * @brief Test seam: computes the device predicate of n 64-bit values against other in a batch of its own, waits for
 * it and gives the predicate word in *pred. 0 when it ran, else the step that failed.
 */
int nvn_counters_cond_gpu_check(replay *r, const uint64_t *values, uint32_t n, uint64_t other, bool equal,
                                uint32_t *pred);
/**
 * @brief The descriptor of driver bank c[1] (a program's compiler constants k): the pool's own buffer when the bytes lie
 * in imported guest memory at an offset the device binds, read by the GPU in stream order with no wait; else a copy
 * of the bytes made after every batch that may write them finished. RELIFT_NVN_C1_DIRECT=0 always copies.
 */
int nvn_draw_c1_bank(replay *r, const nvn_consts *k, VkDescriptorBufferInfo *bi);
/** @brief Driver bank c[1] binds since the start: from the pool's own buffer, and copied. */
void nvn_draw_c1_counts(uint64_t *direct, uint64_t *copied);
/** @brief Descriptor sets allocated and descriptor writes made by draws and dispatches since the start. */
void nvn_draw_set_counts(uint64_t *made, uint64_t *writes);
/** @brief NVNdrawPrimitive values a draw takes: triangles, triangle strip, triangle fan and patches. */
enum { NVN_DRAW_TRIANGLES = 4, NVN_DRAW_TRIANGLE_STRIP = 5, NVN_DRAW_TRIANGLE_FAN = 6, NVN_DRAW_PATCHES = 14 };
/** @brief NVNdrawPrimitive values the host has no topology of: line loop, quads, quad strip and polygon. */
enum { NVN_DRAW_LINE_LOOP = 2, NVN_DRAW_QUADS = 7, NVN_DRAW_QUAD_STRIP = 8, NVN_DRAW_POLYGON = 9 };
/** @brief Whether a draw of primitive mode is drawn as a list of the vertices nvn_prim_expand gives (see nvn_prim.c). */
bool nvn_prim_expands(uint32_t mode);
/** @brief The most vertices nvn_prim_expand gives for count vertices: three per vertex. */
uint64_t nvn_prim_expand_max(uint32_t count);
/**
 * @brief The vertices of a line loop, quads, quad strip or polygon draw of count vertices as a line list (line loop)
 * or triangle list (the others), the way the console's GPU draws them (see nvn_prim.c), written to out (room for
 * nvn_prim_expand_max(count)); returns how many. Each is the index read from idx (itype 0, 1, 2: 8, 16, 32 bits) or,
 * without idx, the vertex's place in the draw. With restart an index of all ones ends the primitive. guest_last says
 * which vertex the console takes flat outputs from (the GL rules' last vertex convention); host_last which slot of a
 * triangle the host takes them from. Line segments keep their direction: the host's convention must be the guest's.
 * If idx is non-NULL, its count indices must already be validated as readable.
 */
uint32_t nvn_prim_expand(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart, bool guest_last,
                         bool host_last, uint32_t *out);
/** @brief The bits an index of itype (0, 1, 2: 8, 16, 32 bits) has: restart compares an index in its own width. */
uint32_t nvn_index_mask(uint32_t itype);
/** @brief nvn_prim_expand with the restart index the game set: an index equal to marker (in the index's width) ends the primitive. */
uint32_t nvn_prim_expand_marker(uint32_t mode, const void *idx, uint32_t itype, uint32_t count, bool restart,
                                uint32_t marker, bool guest_last, bool host_last, uint32_t *out);
/**
 * @brief Copies count indices of type itype to out as 32-bit ones with each index equal to marker (in the index's
 * width) written as 0xffffffff, the host's restart index for 32-bit indices. False when an index that is not the marker
 * is already 0xffffffff (32-bit data): the host would take it for a restart, so the draw has to be split there.
 * The count indices in idx must already be validated as readable.
 */
bool nvn_restart_rewrite(const void *idx, uint32_t itype, uint32_t count, uint32_t marker, uint32_t *out);
/** @brief What of an expanded draw decides whether its list is exact (nvn_prim_inexact). */
typedef struct nvn_prim_draw {
    /** @brief The rasterizer fills polygons (not the line or point polygon mode). */
    bool fill;
    /** @brief The fragment program has flat inputs, and reads gl_PrimitiveID. */
    bool flat_inputs, primitive_id;
    /** @brief The vertex program has atomics; transform feedback captures the draw. */
    bool vertex_atomics, xfb;
} nvn_prim_draw;
/**
 * @brief NULL when the list nvn_prim_expand gives for a draw of mode draws what the console's GPU does, with guest_last
 * the last vertex convention; else why it does not, for the stop.
 */
const char *nvn_prim_inexact(uint32_t mode, bool guest_last, const nvn_prim_draw *d);
/**
 * @brief The vertices of one primitive of host topology t for the ordered pixel lock fallback (nvn_interlock_prims): 1,
 * 2 or 3, or 0 for the adjacency forms and patches, which it does not split.
 */
uint32_t nvn_interlock_size(VkPrimitiveTopology t);
/**
 * @brief The primitives a draw of topology t makes, in draw order, each as the nvn_interlock_size(t) vertices that a
 * draw of the same topology with only them makes it of: in the host's own order for that primitive (an odd strip
 * triangle as the host orders it under the provoking convention last, a fan's centre first), so the winding and
 * provoking vertex stay. idx NULL: the vertices first to first + count - 1; else count indices of type itype (0 to 2)
 * from idx at index first, where with restart an index equal to marker (in the index's width) ends a strip, a fan or a
 * list's partial primitive. Writes at most count tuples to out and returns the number of primitives, or UINT32_MAX
 * when t has no tuple form, itype is not 0 to 2, or a 32-bit index that is not the marker is 0xffffffff (the host's
 * restart index for an index buffer of its own).
 */
uint32_t nvn_interlock_prims(VkPrimitiveTopology t, const void *idx, uint32_t itype, uint32_t first, uint32_t count,
                             bool restart, uint32_t marker, bool last, uint32_t *out);
/** @brief What of a draw of a program with an ordered pixel lock decides whether its fallback is exact. */
typedef struct nvn_interlock_draw {
    VkPrimitiveTopology topology;
    /** @brief A geometry or tessellation program runs: one input primitive can make overlapping ones. */
    bool geometry, tessellation;
    /** @brief The fragment program reads gl_PrimitiveID, which restarts at each draw the fallback splits. */
    bool primitive_id;
    /** @brief Transform feedback, counters or a depth bounds snapshot span the draw. */
    bool feedback, counting, depth_bounds;
} nvn_interlock_draw;
/** @brief NULL when the fallback draws d exactly, one primitive per render pass in order; else why not, for the stop. */
const char *nvn_interlock_refuse(const nvn_interlock_draw *d);
/** @brief RELIFT_NVN_INTERLOCK: auto uses fragmentShaderPixelInterlock where the device has it, fallback never. */
enum { NVN_INTERLOCK_AUTO, NVN_INTERLOCK_FALLBACK };
/** @brief The RELIFT_NVN_INTERLOCK value v (NULL when unset); an unknown value is auto. */
int nvn_interlock_mode(const char *v);
/** @brief Draws split by the ordered pixel lock fallback, and the render passes (one primitive each) they took. */
void nvn_draw_interlock_counts(uint64_t *draws, uint64_t *passes);
/**
 * @brief Whether a geometry program runs after a draw of primitive mode: points, lines, line strips, triangles, their
 * strips and fans and the adjacency forms. NVIDIA's geometry stage takes its input primitive from the draw, so the
 * table holds a translation for each (the triangles one under the program's key, the others under nvn_shader_gs_key).
 */
bool nvn_draw_geometry_input_ok(uint32_t mode);
/**
 * @brief The compute program's driver bank c[0] for a dispatch of groups (see nvn_draw.c): its counts of uniform buffers,
 * storage buffers, texture handles and image handles, and the end byte of its table. *img_lo is where the image
 * handles start and *table_end where the table ends; false when the counts do not fit the end byte.
 */
/** @brief The driver bank c[0] of graphics stage s (see nvn_draw.c): its storage buffers where the driver's per-stage table puts them. */
void nvn_graphics_table(const nvn_gfx *st, uint32_t s, uint8_t c0[NVN_GFX_C0_BYTES]);
/** @brief Where a GLSLC control section holds a compute program's shared memory size in bytes. */
#define NVN_CONTROL_SHARED_BYTES 0x64u
/** @brief The translator's specialization constant of the shared memory length in words (SHARED_SPEC). */
#define NVN_SHARED_SPEC 3u

/**
 * @brief The shared memory words of the compute program whose GLSLC control section is at guest address ctl, for the
 * translation's SHARED_SPEC: the size the compiler declared (control section +0x64, the size the console's driver
 * gives the dispatch; read in four games, it covers every constant shared offset each program's guarded accesses
 * reach), rounded up to a word, at least one word. False when it is more than limit bytes, the device's
 * maxComputeSharedMemorySize: the program cannot run with its shared memory there.
 */
/**
 * @brief Records a CUDA kernel launch into the batch: the translation key, its parameter bytes (at c[0] byte
 * NVN_CUDA_PARAMS), the grid and block sizes (c[0] bytes 0 and 0xc as the CUDA ABI has them) and the dynamic shared
 * bytes (added to the kernel's declared static size, nvn_cuda_shared_words). RL_OK or a stop.
 */
int nvn_cuda_dispatch(replay *r, const char *key, const uint8_t *params, uint32_t nparams, const uint32_t grid[3],
                      const uint32_t block[3], uint32_t dynamic_shared);

bool nvn_compute_shared_words(const uint8_t *mem, uint64_t ctl, uint32_t at, uint32_t limit, uint32_t *words);

typedef struct nvn_compute_handles {
    uint32_t textures, separate_textures, separate_samplers, images;
} nvn_compute_handles;

bool nvn_compute_table(const nvn_gfx *st, const uint32_t groups[3], uint32_t nubo, uint32_t nssbo,
                       nvn_compute_handles h, uint32_t end, uint8_t c0[NVN_BANK2_BYTES], uint32_t *img_lo,
                       uint32_t *table_end);
int nvn_compute_resolve_separate(replay *r, uint8_t *c0, nvn_compute_handles h, uint32_t image_offset);

/**
 * @brief Where a compute program's GLSLC control section keeps what a dispatch reads, by the section's own header:
 * word +4 is 1 in the Switch 1 driver's sections (its accessor takes only those, versions 5 to 16 at +8; Scarlet
 * sdk 0x4b0220) and 0xc9 in the Switch 2 driver's (Fire Emblem sdk 0x662aa8). gen is 1 or 2; workgroup is the offset
 * of the workgroup size x, y and z and shared of the shared memory bytes; bytes is how many bytes of the section a
 * dispatch reads.
 */
typedef struct nvn_control_layout {
    uint32_t gen, workgroup, shared, bytes;
} nvn_control_layout;
/** @brief The Switch 1 header word (+4) of a GLSLC control section. */
#define NVN_CONTROL_V1_FORMAT 1u
nvn_control_layout nvn_control_layout_of(const uint8_t *header);

/**
 * @brief Bytes of a Switch 1 compute dispatch's driver bank c[0] (the driver keeps and clears this many, sdk 0x4cb560),
 * and where in it the driver puts the group counts, uniform buffer slot 0 and storage buffer slot 0 (16 bytes each:
 * GPU address and u32 size).
 */
#define NVN_V1_C0_BYTES 0x430u
#define NVN_V1_C0_GROUPS 0x200u
#define NVN_V1_C0_UNIFORM 0x210u
#define NVN_V1_C0_STORAGE 0x310u
/** @brief The uniform buffer slots the Switch 1 driver also binds as hardware banks c[3] to c[7] (sdk 0x4cbc04). */
#define NVN_V1_HW_UNIFORMS 5u
/** @brief Image slots a Switch 1 compute dispatch's bank c[2] holds, from NVN_BANK2_IMAGES (sdk 0x4cc078). */
#define NVN_V1_COMPUTE_IMAGES 8u

/** @brief The Switch 1 driver's c[0] of a compute dispatch of groups, from the bound buffers (see nvn_draw.c). */
void nvn_compute_table_v1(const nvn_gfx *st, const uint32_t groups[3], uint8_t c0[NVN_BANK2_BYTES]);
/** @brief The Switch 1 driver's c[2] of a compute dispatch (texture and image handles), from the bound ones. */
void nvn_compute_bank2_v1(const nvn_gfx *st, uint8_t bank2[NVN_BANK2_BYTES]);

/**
 * @brief GPU counters (nvnCommandBufferResetCounter and ReportCounter, nvn_counters.c). The timestamp is the guest
 * clock. The others count on the host device: each draw of a counting queue runs inside an occlusion and a pipeline
 * statistics query, and a counter is the sum of its statistic over the draws since its reset. A counter the host has
 * no statistic for, on a draw that feeds it, stops when it is reported.
 */
int nvn_counters_reset(replay *r, uint32_t type);
/** @brief The reports the game has made so far, by counter type (for the call-count log line). */
void nvn_counters_report_counts(uint64_t out[NVN_COUNTERS]);
int nvn_counters_report(replay *r, uint32_t type, uint64_t addr);
/** @brief Writes an immediate value and timestamp at this point in the report stream. */
int nvn_counters_report_value(replay *r, uint32_t value, uint64_t addr);
/** @brief Before the batch's command buffer ends: writes the timestamp its reports are put on the guest clock by. */
void nvn_counters_close(VkCommandBuffer cb);
/**
 * @brief Reads the GPU's timestamp clock and the host clock the guest clock runs on at one moment
 * (VK_KHR_calibrated_timestamps); false where the host has no such pair.
 */
bool nvn_vk_calibrate(uint64_t *gpu, uint64_t *host_ns);
/** @brief After the batch was submitted to signal timeline value (0 without a timeline): hands its reports on. */
void nvn_counters_submitted(uint64_t value);
bool nvn_counters_need_submit(void);
/**
 * @brief After the batch's fence signaled: adds its draws' queries to their counters and writes its reports, unless
 * the reports thread already did; returns once they are written.
 */
void nvn_counters_settle(uint32_t slot);
/** @brief Makes slot the one the counters record into (its query pools and events). */
void nvn_counters_slot(uint32_t slot);
/** @brief Timestamp reports the batch being recorded or run holds. */
uint32_t nvn_counters_reports_pending(void);
/**
 * @brief Whether a counter report recorded or in flight, whose completion has not written it yet, writes into guest
 * bytes [guest, guest + size).
 */
bool nvn_counters_report_due(uint64_t guest, uint64_t size);
/** Before staging a storing draw: put only older overlapping report words in GPU order. */
bool nvn_counters_store_span(replay *r, uint64_t guest, uint64_t size, uint32_t stride, uint32_t extent);
static inline bool nvn_counters_store_range(replay *r, uint64_t guest, uint64_t size)
{
    return nvn_counters_store_span(r, guest, size, 0, 0);
}
/** Snapshot a directly bound, GPU-produced store address for this slot's earlier reports. */
typedef struct nvn_store_probe {
    VkBuffer buf;
    uint64_t off, delta, batch;
    uint64_t definite; /* guest word proven overwritten by this dispatch, or 0 */
} nvn_store_probe;
bool nvn_counters_probe_prepare(nvn_store_probe *p, uint64_t addr, uint64_t delta);
bool nvn_counters_probe_record(replay *r, const nvn_store_probe *p);
/** @brief Supersede the bytes of older host reports covered by a definite write. */
void nvn_counters_overwrite(uint64_t guest, uint64_t size);
/** @brief Forward pending values, waiting only for unknown reports read. Up to 16 bytes or 4 words. */
bool nvn_counters_forward(replay *r, uint64_t guest, unsigned n, uint8_t *dst, unsigned *mask);
bool nvn_counters_read_words(replay *r, uint64_t guest, unsigned n, uint32_t *words, unsigned *mask);
/** @brief Raw report overlap for the worker read guard, including its unjoined events. */
bool nvn_counters_overlap(uint64_t guest, uint64_t size);
/**
 * @brief Whether work recorded into the open batch or still in flight may write guest bytes [guest, guest + size)
 * (nvn_vk_mark_write and the write ranges of nvn_vk_pending_write), so a read of them on the CPU must wait.
 */
bool nvn_vk_unsettled(uint64_t guest, uint64_t size);
/**
 * @brief nvn_vk_unsettled, but a batch that may write anywhere only because of compute dispatches whose programs'
 * NVN_IFACE_STORE_RANGE records hold every store counts as writing only those ranges (nvn_vk_mark_write_ranged). For
 * the texture ids of register-handle draws, not for reads the guest sees.
 */
bool nvn_vk_unsettled_ranged(uint64_t guest, uint64_t size);
/**
 * @brief After a compute dispatch whose program's bind marked the batch write-anywhere: its store ranges (guest
 * addresses, n of them; n UINT32_MAX when they cannot be named), which nvn_vk_unsettled_ranged then takes instead.
 */
void nvn_vk_mark_write_ranged(const uint64_t *lo, const uint64_t *hi, uint32_t n);
/** @brief Whether work recorded into the open batch (not yet submitted) may write guest bytes [guest, guest + size). */
bool nvn_vk_recording_writes(uint64_t guest, uint64_t size);
/**
 * @brief Before an indirect draw reads its count or records, guest bytes [guest, guest + size), on the CPU: makes them
 * hold what the GPU would read when the draw runs. Submits and waits for the recorded batch (as every indirect draw did
 * before) only when a counter report still due, the recorded batch's writes or a pool mirror may hold them; waits for
 * the batches in flight that may write them (and no others) when only those may; otherwise reads at once. False when
 * the device failed.
 */
bool nvn_draw_indirect_settle(replay *r, uint64_t guest, uint64_t size);
/**
 * @brief Successful indirect draw settles since the start, not batch counts: [0] flush, [1] only in-flight writers,
 * [2] no pending writer.
 */
void nvn_draw_indirect_counts(uint64_t out[3]);
#ifdef RL_CHECKS
void nvn_draw_indirect_watch_for_test(void (*hook)(uint32_t instances, uint32_t first));
#endif
/** @brief Logs nvn_draw_indirect_counts per present since the last report, when there were any. */
void nvn_draw_indirect_report(double frames);
/** @brief Before a draw's rendering opens: makes room for its queries (submits and reads back a full batch). */
int nvn_counters_prepare(replay *r);
/** @brief Inside the draw's rendering, before the draw: starts its queries; the slot to hand to nvn_counters_end, or UINT32_MAX when the queue is not counting. */
uint32_t nvn_counters_begin_draw(nvn_gfx *st, uint32_t gs_instances, bool has_tessellation, bool native_xfb);
/** @brief A draw without a native transform feedback capture. */
static inline uint32_t nvn_counters_begin(nvn_gfx *st, bool has_geometry, bool has_tessellation)
{
    return nvn_counters_begin_draw(st, has_geometry, has_tessellation, false);
}
/** @brief A draw of a primitive mode the host draws as a list ran: its statistics types stop when reported (counter_list). */
void nvn_counters_list_draw(nvn_gfx *st);
/** @brief After a draw: nothing; the draw's queries stay open for the next draw of the queue (nvn_counters_close_query). */
void nvn_counters_end(uint32_t slot);
/** @brief Ends the open query pair: before a report or reset is recorded, and where the rendering ends. */
void nvn_counters_close_query(void);

/**
 * @brief The counters of a replay range prepared off the replay thread (nvn_counters.c): its queries and resets and
 * reports, numbered within the range, given the batch's next ones when the replay joins it. start, on the replay
 * thread when it hands the range out, notes the batch's pools (false: the range cannot start here); use, on the thread
 * that prepares it, sends that thread's counters there (NULL: back to the replay's); join, on the replay thread before
 * the range's segment joins the batch, takes them into the batch and moves the indices in the segment's calls, with
 * from's state pointers (the range's copy of the queue's state) made to's. False when the range failed or the batch
 * has no room: the replay then replays the range in place.
 */
typedef struct nvn_counters_ctx nvn_counters_ctx;
/**
 * @brief Why a range's counters made it replay in place: a wait for the device (a report the waiting path writes, a
 * harvest, fixed-step mode), a report written at once (not deferrable), a query or timestamp pool the replay has not
 * made yet, or no room in the batch's queries or events.
 */
enum { NVN_CC_WAIT, NVN_CC_REPORT, NVN_CC_POOL, NVN_CC_ROOM, NVN_CC_FAIL_KINDS };
/** @brief Why the counters of the range just replayed in place would have kept it off a worker (bits 1 << NVN_CC_*); clears. */
uint32_t nvn_counters_range_take(void);
/** @brief Ranges failed by their counters since the start, by why. */
void nvn_counters_ctx_fails(uint64_t out[NVN_CC_FAIL_KINDS]);
nvn_counters_ctx *nvn_counters_ctx_new(void);
void nvn_counters_ctx_free(nvn_counters_ctx *c);
bool nvn_counters_ctx_start(nvn_counters_ctx *c);
void nvn_counters_ctx_use(nvn_counters_ctx *c);
bool nvn_counters_ctx_failed(const nvn_counters_ctx *c);
bool nvn_counters_ctx_join(nvn_counters_ctx *c, nvn_rec_seg *seg, const nvn_gfx *from, nvn_gfx *to);
bool nvn_counters_prepare_draws(nvn_counters_ctx *c, nvn_rec_seg *seg);
void nvn_counters_publish_draws(nvn_counters_ctx *c, const nvn_gfx *from, nvn_gfx *to);

/**
 * @brief Reads v's level 0 back as RGBA8 pixels (rows of 4 * width bytes), for looking at it: RGBA8 images as they
 * are, 4-byte integer formats bit for bit, other color formats converted by a blit (not exact). NULL for depth
 * formats, integer formats of other sizes and failed submits; the caller frees the pixels.
 */
uint8_t *nvn_vk_read_rgba8(replay *r, vimg *v);
/**
 * @brief Checks scissored clears on color image v (RGBA8, at least 8x8): a clear with a scissor opens its pass over the
 * scissor only and leaves the pixels outside it as they were. 0 when both hold, else the failing step's number.
 */
int nvn_vk_clear_check(replay *r, vimg *v);

/** @brief Images of removed pools not freed yet: a batch that may use them has not finished, or state still names them. */
uint32_t nvn_vk_retired_count(void);
/** @brief Wraps the device's vkAllocateMemory and vkFreeMemory so each allocation is kept by its call site (nvn_memsites.c). */
void nvn_memsites_wrap(void);
/** @brief The device-local and other bytes the wrapped allocations hold. */
void nvn_memsites_totals(uint64_t *local, uint64_t *other);
/** @brief RELIFT_NVN_MEM_SITES=1: logs the device memory alive by call site. */
void nvn_memsites_report(void);
typedef enum nvn_memory_purpose {
    NVN_MEM_OTHER, NVN_MEM_TEXTURE, NVN_MEM_ASTC, NVN_MEM_BC3, NVN_MEM_TARGET, NVN_MEM_MIRROR, NVN_MEM_STAGING,
    NVN_MEM_PURPOSES,
} nvn_memory_purpose;
typedef struct nvn_memory_residency {
    uint64_t bytes[VK_MAX_MEMORY_HEAPS][NVN_MEM_PURPOSES];
} nvn_memory_residency;
void nvn_memsites_residency(nvn_memory_residency *out);
void nvn_memsites_retag(VkDeviceMemory memory, nvn_memory_purpose purpose);
VkResult nvn_memsites_allocate(nvn_memory_purpose purpose, const VkMemoryAllocateInfo *info, VkDeviceMemory *out);
/** @brief Whether ASTC blocks decode on the GPU (nvn_astc_gpu.c): its pipeline is up. */
bool nvn_astc_gpu_on(void);
/** @brief Whether the batch being recorded can take dispatches more decodes (else the caller decodes on the CPU). */
bool nvn_astc_gpu_room(uint32_t dispatches);
/** @brief The batch slot the next decodes are recorded into (as nvn_untile_slot). */
void nvn_astc_gpu_slot(uint32_t slot);
/** @brief Frees what slot's finished batch held (as nvn_untile_release). */
void nvn_astc_gpu_release(uint32_t slot);
/**
 * @brief Records into cb the decode of ASTC blocks (bw x bh footprint, packed rows of blocks per layer from offset of
 * blocks) into level level, layers 0..layers-1 of the RGBA8 image (w x h texels), in GENERAL layout. False when the
 * GPU decoder is not up or cannot take more this batch: the caller decodes on the CPU.
 */
bool nvn_astc_gpu_decode(VkCommandBuffer cb, VkBuffer blocks, uint64_t offset, VkImage image, uint32_t level,
                         uint32_t layers, uint32_t bw, uint32_t bh, bool srgb, uint32_t w, uint32_t h);
/** @brief Whether ASTC can be kept as BC3 (nvn_astc_bc.c): the decoder is up, the host samples BC3 and the encoder's pipeline and scratch are made. */
bool nvn_astc_bc_on(void);
bool nvn_astc_bc_supported(void);
/**
 * @brief Records into cb the decode of one layer of one level of ASTC blocks (as nvn_astc_gpu_decode, w x h at most
 * 2048 x 2048) into the shared scratch image, its encoding as BC3 (lossy: the block's colour box and alpha ramp) and the
 * copy of the BC3 blocks into level level, layer layer of image (a BC3 image in GENERAL layout, usage transfer dst).
 * False when the decoder or encoder is not up, the level is too large or the batch has no room: nothing is recorded.
 */
bool nvn_astc_bc_level(VkCommandBuffer cb, VkBuffer blocks, uint64_t offset, VkImage image, uint32_t level,
                       uint32_t layer, uint32_t bw, uint32_t bh, bool srgb, uint32_t w, uint32_t h);
/** @brief The decode dispatches and blocks recorded so far. */
void nvn_astc_gpu_counts(uint64_t *dispatches, uint64_t *blocks);
/** @brief ASTC images made by a GPU copy of an identical decoded one instead of a decode, and the device memory bytes of the images copied. */
void nvn_vk_astc_reused(uint64_t *images, uint64_t *bytes);
/**
 * @brief Retires the host images a newer image over the same storage of the same pool superseded (a texture heap that
 * reuses its memory), when they went unused for idle presents, hold no bytes the guest storage lacks (or, written by
 * the GPU, have all their storage covered by one image of the pool written after them) and no draw state names them; like an image of a removed pool, each is freed once the batch after the one being recorded has
 * finished. The game's next use of the old texture makes its image again from the guest bytes. Returns how many.
 */
uint32_t nvn_vk_retire_superseded(replay *r, uint64_t idle);
/**
 * @brief Sets the bytes of superseded images nvn_vk_retire_superseded keeps for reuse, the longest idle retired first
 * past it (0: none kept); UINT64_MAX goes back to the device's own budget. For tests.
 */
void nvn_vk_supersede_keep_set(uint64_t bytes);

/**
 * @brief Drops every slot that holds image v before v is freed: its views made for the slots are destroyed and the
 * slots' descriptors made null. Called under the NVN lock once no batch that may use them is in flight.
 */
void nvn_texset_image_gone(const vimg *v);
/**
 * @brief Image v has a new image and views (nvn_vk_to_device): every slot that holds it is written again with views of
 * the new image, once the work that may read the slot is in a submitted batch; storage descriptors are written again at
 * their next bind. False when the device fails a submit.
 */
bool nvn_texset_image_moved(replay *r, vimg *v);
/** @brief Whether the registered sync (nvn_texset_sync_registered) is running: images it makes are its own. */
bool nvn_texset_syncing(void);
/**
 * @brief The draw or dispatch that bound texture slots is now in its batch: they were last used at the current flush epoch.
 * Until then (and for a use no site notes) a slot counts as busy, and rewriting it waits for the device.
 */
void nvn_texset_uses_recorded(void);
/** @brief How many slot rewrites waited for the device and how many did not because no unfinished work used the slot. */
void nvn_texset_rebinds(uint64_t *flushed, uint64_t *free_of_wait);
/** @brief The slots the bank-bind ring handed out since the start (each one a descriptor rewrite for a bank-named texture), the times every one was in use by an unfinished batch (the device was waited for), the most held by unfinished batches at once since the last call, and the ring size. */
void nvn_texset_ring_stats(uint64_t *taken, uint64_t *exhausted, uint32_t *high_water, uint32_t *size);
/** @brief The host image a texture slot holds (NULL: none); for tests. */
vimg *nvn_texset_slot_image(uint32_t slot);
/**
 * @brief Why texture slots were rewritten since the start (a different texture under the slot, the same texture with another view, the same
 * texture in another host image) and how many distinct slots were rewritten since the last call.
 */
void nvn_texset_rewrite_report(uint64_t *texture, uint64_t *view, uint64_t *image, uint64_t *distinct);
/** @brief Forgets image v in the trace's capture cache before v is freed. */
void nvn_trace_image_gone(const vimg *v);

/** @brief A piece of the pool table: the GPU address its descriptor starts at, its bytes, buffer and offset in it. */
typedef struct nvn_pool_piece {
    uint64_t gpu, size, off;
    void *buf;
    /** @brief The piece's descriptor in the array (table word 3): its place unless nvn_pool_pt_slots kept another. */
    uint32_t slot;
} nvn_pool_piece;
/**
 * @brief The pieces of the n spans sp (at most cap into pc, sorted by address; *dropped those left out): each span cut
 * into pieces of at most range bytes, the first starting at the align boundary at or below the span's first byte in
 * its buffer, so piece k reaches GPU address a at byte a - gpu of its descriptor.
 */
uint32_t nvn_pool_pieces(const nvn_span *sp, uint32_t n, uint64_t range, uint64_t align, nvn_pool_piece *pc,
                         uint32_t cap, uint32_t *dropped);
/**
 * @brief Writes the index of the n pieces pc (sorted by address) into table words w, whose pieces start at word
 * NVN_POOL_TABLE_FIRST and whose index may use words [first, first + words): word 1 the top level's entries, word 2
 * first, word 3 the pieces at or below an address past the top level. A top entry covers 1 << NVN_POOL_TOP_SHIFT
 * bytes, a block entry of the next level 1 << NVN_POOL_REGION_SHIFT, of the last 1 << NVN_POOL_CHUNK_SHIFT; an entry
 * is the pieces starting at or below its first byte, or with bit 31 set the word its block starts at. Returns the
 * words used.
 */
uint32_t nvn_pool_index(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t first, uint32_t words);
/**
 * @brief Writes the pool table words w for the n pieces pc (sorted by address) of a table with room for cap pieces:
 * the count, the pieces and their index of index_words words (nvn_pool_index). Returns the index words used.
 */
uint32_t nvn_pool_table_words(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t cap, uint32_t index_words);
/**
 * @brief The translation's lookup of the pool table w (gpus/nv translate/mem/pools.rs pieces_at_or_below) on the CPU:
 * the pieces that start at or below GPU address a, and in *counted (when not NULL) the pieces its count-on step read.
 */
uint32_t nvn_pool_index_lookup(const uint32_t *w, uint64_t a, uint32_t *counted);
/**
 * @brief Writes the dense page cache of the n pieces pc (sorted by address) at word dir of w (the directory, the
 * no-piece entry, then at most blocks blocks and NVN_POOL_PAGE_GROUPS child groups): a hit gives the descriptor slot and byte,
 * a miss falls back to the full-width search. Returns the blocks written.
 */
uint32_t nvn_pool_pages(uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir, uint32_t blocks);
/**
 * @brief What a page table's writer keeps between writes, so a write after the pools changed rewrites only the entries
 * whose answer can have changed: the directory it wrote (block number + 2 per unit, else the directory flag), the
 * child groups each top entry of the blocks owns (a list: first + 1, next + 1), the free groups, the pieces it was
 * written for, and the entries it could not write for want of room (missing: served by the index).
 */
typedef struct nvn_pool_pt {
    uint32_t dir[1u << NVN_POOL_TOP_BITS], dnew[1u << NVN_POOL_TOP_BITS];
    uint32_t *head, *gnext;
    uint32_t *free_groups, nfree, groups_next;
    nvn_pool_piece *prev;
    uint8_t *mnew, *mold, *used;
    uint32_t nprev, cap, blocks, dir_at;
    uint64_t missing;
    bool valid;
} nvn_pool_pt;
/**
 * @brief Gives each of the n pieces pc the descriptor slot (below cap) it had in st's last write when a piece of the
 * same address, size, buffer and offset was there, else a free one, so a page entry (which names the slot) stays
 * right when other pieces come or go. Without st's state the slots are the pieces' places. Returns the slots in use
 * (one past the highest).
 */
uint32_t nvn_pool_pt_slots(nvn_pool_pt *st, nvn_pool_piece *pc, uint32_t n, uint32_t cap);
/**
 * @brief nvn_pool_pages for the table st last wrote: when the units some piece overlaps are the ones of its last write,
 * it rewrites only the pages from each piece that came or went (by address, size, buffer, offset and slot) to
 * where the piece's answer ends (the next piece's start, or its own or the piece before's end), else the whole
 * table. The words written go in *written. Returns the blocks in use.
 */
uint32_t nvn_pool_pages_update(nvn_pool_pt *st, uint32_t *w, const nvn_pool_piece *pc, uint32_t n, uint32_t dir,
                               uint32_t blocks, uint64_t *written);
/** @brief Frees st's buffers and clears it. */
void nvn_pool_pt_free(nvn_pool_pt *st);
/** @brief What the page table answers for an access: a piece's descriptor holds it, or no piece holds it. */
typedef enum { NVN_PAGE_HIT, NVN_PAGE_MISS } nvn_page_answer;
/**
 * @brief The translation's page table lookup (gpus/nv translate/mem/pools.rs pool_page) of table w on the CPU, for
 * GPU address a: on NVN_PAGE_HIT the piece in *piece and the byte of its descriptor in *off.
 */
nvn_page_answer nvn_pool_page_lookup(const uint32_t *w, uint64_t a, uint32_t *piece, uint32_t *off);
/** @brief The pool table's set layout (set NVN_POOL_SET), made once; NULL when the device cannot make it. */
VkDescriptorSetLayout nvn_pools_layout(void);
/** @brief An empty set layout, for the set numbers a pipeline layout skips. */
VkDescriptorSetLayout nvn_empty_layout(void);
/**
 * @brief The pool table's descriptor set of batch slot slot, its pieces and table written for the current pools (a
 * change since it was last written rewrites it); NULL when it cannot be made.
 */
VkDescriptorSet nvn_pools_set(uint32_t slot);
bool nvn_pools_prepare_set(uint32_t slot, uint64_t generation, nvn_rec_seg *seg);
/** @brief The pieces of the pool table as written last, and the spans left out of it (no room), for the log. */
void nvn_pools_counts(uint32_t *pieces, uint32_t *spans, uint32_t *dropped);
/** @brief The page table words written (nvn_pool_pages_update) and the table writes, since the start. */
void nvn_pools_page_stats(uint64_t *words, uint64_t *writes);
/** @brief Counts a draw into the open render pass, naming the pass by its first fragment program (gpu.profile). */
void nvn_vk_pass_drew(const char *vs, const char *fs, uint32_t count);
/**
 * @brief Counts a native mesh draw into the open render pass and leaves the pass open, as an ordinary draw does: the
 * next draw into the same targets runs in it, and what ends an ordinary draw's pass (new targets, a barrier, a read of
 * a target, any command outside a pass) ends this one. Counted for nvn_vk_pass_report.
 */
void nvn_vk_mesh_drew(const char *ms, const char *fs, uint32_t count);
/** @brief Native mesh draws nvn_vk_mesh_drew left in their pass since the start. */
uint64_t nvn_vk_mesh_draws_kept(void);
/** @brief With RELIFT_GPU_PROFILE_DRAWS=1 (2 adds the vertex count): a timestamp after a draw, labelled by its programs and the pass's size. */
void nvn_gpuprof_pass_begun(uint32_t w, uint32_t h);
void nvn_gpuprof_draw(const char *vs, const char *fs, uint32_t w, uint32_t h, uint32_t count, bool mesh);
/**
 * @brief Hardware counters per render pass (nvn_gpucount.c, RELIFT_GPU_COUNTERS): whether they are on, the submit
 * info a batch with counting queries is submitted with (chained in front of next), the batch's queries reset at its
 * start, a pass's query begun before and ended after it (named by fmt), the batch's results read once it ran, and
 * the per-pass sums reported with the profile. Only timestamp initialization calls nvn_gpucount_on, after its
 * pools exist.
 */
bool nvn_gpucount_on(void);
const void *nvn_gpucount_submit_next(const void *next);
void nvn_gpucount_batch_begin(void);
void nvn_gpucount_pass_begin(void);
void nvn_gpucount_pass_end(const char *fmt, ...) RL_PRINTF(1, 2);
void nvn_gpucount_done(uint32_t s);
void nvn_gpucount_report(double frames);
/** @brief Whether gpu.profile is on (nvn_gpuprof.c); made on first use, with the device up. */
bool nvn_gpuprof_on(void);
/** @brief Observe a fully initialized profile without starting one outside the NVN lock. */
bool nvn_gpuprof_active(void);
/**
 * @brief The memory report (gpu.profile_memory; nvn_memrep.c): the command being recorded binds bytes at GPU address
 * gpu with use (RL_GPUMEM_* bits of core/gpumem.h). Does nothing unless the report is on.
 */
void nvn_memrep_bind(uint64_t gpu, uint64_t bytes, uint32_t use);
/** @brief The guest wrote the pages of [guest, guest + size) since the last collect: counted for the pools they fall in. */
void nvn_memrep_cpu_run(uint64_t guest, uint64_t size);
/** @brief Logs the memory report for the frames presents since the last one and clears it. */
void nvn_memrep_report(double frames);
/** @brief Starts the profile of the batch g.cb begins (after vkBeginCommandBuffer). */
void nvn_gpuprof_batch_begin(void);
/** @brief Names a kind of command recorded since the last mark, for an interval without a name of its own. */
void nvn_gpuprof_note(const char *kind);
/** @brief Ends an interval with a timestamp, named by fmt. Outside a render pass only. */
void nvn_gpuprof_mark(const char *fmt, ...) RL_PRINTF(1, 2);
/** @brief Ends an interval with a timestamp, named by the kinds noted since the last mark ("other" for none). */
void nvn_gpuprof_mark_kinds(void);
/** @brief Reads slot s's timestamps once its batch finished. */
void nvn_gpuprof_done(uint32_t s);
/** @brief Release the slot's memory records without assigning time. */
void nvn_gpuprof_abandon(uint32_t s);
/** @brief Logs the ranking of the parts since the last report, per present over frames presents. */
void nvn_gpuprof_report(double frames);
/** @brief Whether RELIFT_NVN_VK_CALLS asks for the host Vulkan call timing (nvn_vkcalls.c). */
bool nvn_vkcalls_wanted(void);
/** @brief Replaces the driver-entering entries of g.fns by timing wrappers; the real ones are kept. Once per table load. */
void nvn_vkcalls_install(void);
/** @brief Whether nvn_vkcalls_install ran. */
bool nvn_vkcalls_installed(void);
/** @brief Marks the calling thread as the replay thread, whose calls the report lists apart. */
void nvn_vkcalls_replay_thread(void);
/** @brief The calls and host ns of a wrapped command (by name) since the start or reset; false if it is not wrapped. */
bool nvn_vkcalls_total(const char *name, bool replay_only, uint64_t *calls, double *ns);
/** @brief Zeroes the totals. */
void nvn_vkcalls_reset(void);
void nvn_vkcalls_resident(char *line, size_t capacity);
/** @brief Logs the wrapped calls by time since the last report, per present over frames presents. */
void nvn_vkcalls_report(double frames);
/** @brief Logs the image pairs that went through guest bytes since the last report (alias syncs), most frequent first. */
void nvn_vk_alias_report(double frames);
/** @brief The batches' spans, the sum of their parts and the time between batches since the last report (ns). */
void nvn_gpuprof_sums(double *span_ns, double *parts_ns, double *between_ns);
/** @brief The GPU time (ns) and intervals counted under label lab since the last report; false when none were. */
bool nvn_gpuprof_total(const char *lab, double *ns, uint64_t *count);
/**
 * @brief Forgets the profile and reads gpu.profile again at the next use. Hold the NVN lock and settle all
 * recording and submitted slots first, or call with the device idle and no other users in tests.
 */
void nvn_gpuprof_reset(void);
/** @brief Logs the per-present report (timings, GPU profile, batch enders, host Vulkan calls) now, for the presents since the last one. */
void nvn_vk_report_now(uint64_t total);
/**
 * @brief The Switch diagnostic snapshot's step after each present (nvn_snapshot.c), outside the layer's lock: arms the
 * GPU profile and a frame trace when a snapshot window has begun, reports each present of it, and writes the layer's
 * files when it is over. One atomic load when no snapshot runs. total is the number of presents so far.
 */
void nvn_snapshot_step(uint64_t total);
/** @brief Registers the layer's snapshot provider (nvn_snapshot.c); once the device is up. */
void nvn_snapshot_register(void);
/** @brief The snapshot's phase (nvn_snapshot.c): 0 idle, 1 requested, 2 warm-up present (profile on), 3 reporting, 4 done. */
int nvn_snapshot_phase(void);
/** @brief The host's monotonic clock in ns, the one the profile's calibrated GPU times are on. */
int64_t nvn_gpuprof_now(void);
/** @brief The batch in slot s is handed to the queue (or the submit thread) now. */
void nvn_gpuprof_queued(uint32_t s);
/** @brief vkQueueSubmit of slot s's batch is called now (any thread). */
void nvn_gpuprof_entered(uint32_t s);
/** @brief vkQueueSubmit of slot s's batch returned now (any thread). */
void nvn_gpuprof_handed(uint32_t s);
/** @brief What a thread was doing for gpu.profile's split of the time between batches, by priority. */
enum { SPAN_WAIT, SPAN_LOCK, SPAN_CORE, SPAN_BLOCK, SPAN_PACE, SPAN_REPLAY, SPAN_PRESENT, SPAN_KINDS };
/**
 * @brief Without calibrated timestamps: the offset that puts GPU-clock ns (timestamp ticks times the period) on the
 * host's monotonic clock, as the GPU profile's last report placed it from each batch's submit and retire times, and the
 * spread of that placement. False before the first report or with the profile off.
 */
bool nvn_gpuprof_host_offset(int64_t *off_ns, int64_t *spread_ns);
/** @brief The calling thread did kind from lo to hi (host clock, nvn_gpuprof_now); kept while gpu.profile is on. */
void nvn_gpuprof_span(int kind, int64_t lo, int64_t hi);
/** @brief A wait for a batch blocked from start_ns to end_ns, at the site nvn_wait_site names. */
void nvn_gpuprof_waited(int64_t start_ns, int64_t end_ns);
/** @brief The wait time and count kept for site since the last report, for tests; false when it has none. */
bool nvn_gpuprof_wait_count(const char *site, double *ns, uint64_t *count);
#define nvn_vk_flush(r) (nvn_wait_site = NVN_SITE, nvn_vk_flush(r))
#define nvn_vk_submit(r) (nvn_wait_site = NVN_SITE, nvn_vk_submit(r))
/**
 * @brief Counts a batch ended at the site nvn_wait_site names (the flush, submit or wait that asked for it), for the
 * ranking of what splits the work into batches.
 */
void nvn_gpuprof_batch_site(void);
/** @brief The batches counted at site since the last report (tests). */
uint64_t nvn_gpuprof_batches_at(const char *site);
#define nvn_vk_reading_guest(a, n) (nvn_wait_site = NVN_SITE, nvn_vk_reading_guest(a, n))
#define nvn_vk_sync_uniforms(r) (nvn_wait_site = NVN_SITE, nvn_vk_sync_uniforms(r))

#endif
