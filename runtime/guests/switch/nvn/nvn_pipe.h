/**
 * @file nvn_pipe.h
 * @brief Host pipelines of the NVN2 layer: a persistent pipeline cache, and
 * pipelines built from libraries (VK_EXT_graphics_pipeline_library) so that
 * the driver's compile of each stage happens once, ahead of the draw that
 * first needs it, and a draw only links.
 *
 * Draws set the state that varies most from draw to draw (culling, depth and
 * stencil tests, bias, discard) with dynamic state commands, so it is not
 * part of any library. What stays in a key is what the driver compiles in:
 * a stage's module and specialization constants, the vertex input, the
 * render target formats and blends, and the fixed raster state.
 */
#ifndef RELIFT_NVN_PIPE_H
#define RELIFT_NVN_PIPE_H

#include "nvn_vk.h"

#define NVN_MAX_SPECS 32u

static inline VkPipelineShaderStageCreateInfo nvn_pipe_stage(nvn_subgroup_policy policy, VkShaderStageFlagBits stage,
                                                            VkShaderModule module, const VkSpecializationInfo *si)
{
    static const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sizes[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = 32 },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = 64 },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = 128 },
    };
    uint32_t width = nvn_subgroup_required(policy, stage);
    const void *next = NULL;
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i)
        if (sizes[i].requiredSubgroupSize == width)
            next = &sizes[i];
    return (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .pNext = next,
                                              .stage = stage,
                                              .module = module,
                                              .pName = "main",
                                              .pSpecializationInfo = si };
}

/** @brief Everything a graphics pipeline is made from. All of it is zero before a draw fills it in. */
typedef struct nvn_vertex_binding {
    uint32_t binding, stride, divisor;
} nvn_vertex_binding;
_Static_assert(sizeof(nvn_vertex_binding) == sizeof(VkVertexInputBindingDescription), "vertex key layout");

typedef struct nvn_pipe_key {
    /** @brief Each stage's module by stable id (nvn_shader_id); the handle is made only while a pipeline is created. */
    nvn_shader_id mods[NVN_STAGES];
    /** @brief 1 for a native task and mesh pipeline (no vertex input), 2 for the compute back end's draw of a mesh program (the mesh pass layout). */
    uint32_t mesh_mode;
    uint32_t topology;
    uint32_t nattr, nbind;
    VkVertexInputAttributeDescription attr[NVN_VERTEX_ATTRIBS];
    nvn_vertex_binding bind[NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS];
    /** @brief Integer attributes, fed expanded (see expand_integer): stream, offset in the stream, format. */
    uint32_t nint;
    struct {
        uint32_t stream, offset;
        VkFormat format;
        uint32_t stride, per_instance;
    } ints[NVN_VERTEX_ATTRIBS];
    uint32_t ncolor;
    VkFormat color[MAX_RT], depth, stencil;
    VkPipelineColorBlendAttachmentState blend[MAX_RT];
    uint32_t cull, front, polygon, bias_enable;
    uint32_t depth_test, depth_write, depth_func, stencil_test;
    VkStencilOpState front_ops, back_ops;
    uint32_t primitive_restart, negative_one_to_one, patch_points, depth_clamp, rasterizer_discard, conservative_raster;
    /** @brief The depth bounds test is on: the pipeline tests it with the range as dynamic state. */
    uint32_t depth_bounds;
    /**
     * @brief 0 for full rate, 1 for an NV image with a dynamic palette, 2 for the converted KHR attachment.
     * The KHR combiner belongs to both shader stages, so this variant uses a monolithic pipeline.
     */
    uint32_t shading_rate;
    /** @brief The sample mask's bits for the samples drawn, the conservative dilate in quarter pixels, the first viewport's swizzle and the provoking vertex. */
    uint32_t sample_mask, conservative_dilate, viewport_swizzle, provoking_last;
    /** @brief The samples of each pixel the draw rasterizes, as a VkSampleCountFlagBits; 0 for one sample. */
    uint32_t samples;
    /** @brief The fragment program runs once per sample (nvnProgramSetSampleShading's forced mode). */
    uint32_t sample_shading;
    /**
     * @brief Programmable sample locations: has_locations, and each sample's position as NVN keeps it (x | y << 4 in
     * 1/16 pixel). 0 is off, 1 repeats one pixel, 2 uses the full grid in pixel-major order. Both the fragment
     * library and output library key this mode and all 16 slots.
     */
    uint32_t has_locations;
    uint8_t locations[16];
    /**
     * @brief Target independent rasterization: the raster samples when more than the color targets' samples (0
     * otherwise), the coverage modulation (VkCoverageModulationModeNV, NVN's own values), and coverage to color (1 |
     * the color target << 1, 0 off).
     */
    uint32_t raster_samples, coverage_modulation, coverage_to_color;
    /**
     * @brief Coverage truncation (the color samples take the first raster samples' coverage, not the merged one), and
     * the coverage modulation table: its entry count (raster samples over color samples, 0 for the linear default)
     * and the entries in sixteenths, as the driver stores them (nvnCommandBufferBindCoverageModulationTable).
     */
    uint32_t coverage_truncate, modulation_count;
    uint8_t modulation_table[16];
    /**
     * @brief The samples of a draw with alpha to coverage, plus NVN_A2C_DITHER with the dither, 0 without: the
     * host's own where it is the console's (nvn_a2c_native), the fragment program's (A2C_SPEC) elsewhere.
     */
    uint32_t alpha_to_coverage;
    /** @brief RELIFT_PIPE_STATS names this key's fragment program: the pipeline is made whole with statistics capture. */
    uint32_t capture_stats;
    /** @brief Specialization constants of each stage: id and value, sorted by id (nvn_spec_sort). */
    uint32_t nspec[NVN_STAGES];
    VkSpecializationMapEntry spec_map[NVN_STAGES][NVN_MAX_SPECS];
    uint32_t spec[NVN_STAGES][NVN_MAX_SPECS];
    /** @brief Zero for a single viewport. Slot zero stays in its original cache location. */
    uint16_t last_viewport, extra_swizzles[15];
} nvn_pipe_key;

uint32_t nvn_xfb_input_why(uint32_t mode, const nvn_pipe_key *key);

typedef struct nvn_divisor_state {
    VkStructureType sType;
    const void *pNext;
    uint32_t count;
    const void *entries;
    struct { uint32_t binding, divisor; } data[NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS];
    VkVertexInputBindingDescription bindings[NVN_VERTEX_BUFFERS + NVN_VERTEX_ATTRIBS];
} nvn_divisor_state;
bool nvn_vertex_input(const nvn_pipe_key *k, nvn_divisor_state *rates, VkPipelineVertexInputStateCreateInfo *vi);
void nvn_vertex_divisors(nvn_pipe_key *k, uint32_t base, bool split);

/** @brief Fill the fixed raster and attachment state for a draw, or stop before creating its pipeline. */
int nvn_draw_fixed_state(replay *r, nvn_pipe_key *k);
static inline bool nvn_subpixel_active(const nvn_pipe_key *k)
{
    return !k->mods[2] && k->nspec[2] == 4 && k->spec_map[2][0].constantID == 0 && k->spec_map[2][3].constantID == 3;
}

int nvn_subpixel_plan(replay *r, nvn_pipe_key *k);
static inline bool nvn_subpixel_affine(const nvn_pipe_key *k)
{
    return nvn_subpixel_active(k) && (k->spec[2][3] & 2u);
}
static inline bool nvn_subpixel_flat(const nvn_pipe_key *k)
{
    return nvn_subpixel_active(k) && (k->spec[2][3] & 8u);
}
/**
 * @brief The pixels a draw through viewport vp can touch, as Maxwell's viewport clip rectangle (the NVN driver writes
 * floor of the viewport's low edges and ceiling of its high edges), within the scissor and the render area: x0, y0, x1,
 * y1 with x1 and y1 exclusive, all 0 when empty.
 */
void nvn_subpixel_clip(const VkViewport *vp, VkRect2D scissor, VkExtent2D area, int32_t out[4]);
/**
 * @brief Checks a span draw of k against its viewport vp and render area and fills clip (nvn_subpixel_clip): a draw
 * with flat inputs takes any viewport; the others need one that fills the area. Stops naming what fails.
 */
int nvn_subpixel_area(replay *r, const nvn_pipe_key *k, VkExtent2D area, const VkViewport *vp, VkRect2D scissor,
                      int32_t clip[4]);
VkShaderModule nvn_subpixel_shader(const nvn_pipe_key *k);
void nvn_draw_push_fixed(const void *data, uint32_t bytes);
/** @brief Emit the validated dynamic width into the current command buffer. */
void nvn_draw_line_width(const nvn_gfx *st);

/** @brief Sorts n specialization constants by id, drops repeated ids, and lays the data out in order (4 bytes each). */
void nvn_spec_sort(uint32_t *n, VkSpecializationMapEntry *map, uint32_t *vals);

/** @brief The layouts of graphics and compute pipelines; set once, before any pipeline is made. */
void nvn_pipe_set_layouts(VkPipelineLayout graphics, VkPipelineLayout compute);

/** @brief The layout of the compute back end of mesh draws (its passes and its draw); set before any mesh pipeline is made. */
void nvn_pipe_set_mesh_layout(VkPipelineLayout mesh);

/**
 * @brief Brings up the pipeline machinery after the device is made: reads
 * the persistent cache. Call once.
 */
void nvn_pipe_init(void);

/** @brief The bytes of driver cache data the last nvn_pipe_init read from the cache file or nvn_pipe_save wrote. */
uint64_t nvn_pipe_cache_bytes(void);

/** @brief Rasterization samples, including TIR draws into single-sampled color. */
static inline uint32_t nvn_pipe_raster_samples(const nvn_pipe_key *k)
{
    return k->raster_samples ? k->raster_samples : k->samples ? k->samples : 1;
}

/** @brief Sets the coverage specialization; false for the unmeasured single-sample undithered case. */
static inline bool nvn_pipe_a2c(nvn_pipe_key *k, bool enabled, bool dither)
{
    uint32_t samples = nvn_pipe_raster_samples(k);
    if (enabled && samples == 1 && !dither)
        return false;
    k->alpha_to_coverage = enabled ? samples | (dither ? NVN_A2C_DITHER : 0) : 0;
    return true;
}

/** @brief The pipeline's programmable sample locations, backed by the caller's array. */
static inline VkSampleLocationsInfoEXT nvn_pipe_locations(const nvn_pipe_key *k, VkSampleLocationEXT loc[16])
{
    uint32_t samples = nvn_pipe_raster_samples(k);
    VkExtent2D grid = k->has_locations == 2 ? nvn_ms_grid(samples) : (VkExtent2D){ 1, 1 };
    uint32_t count = samples * grid.width * grid.height;
    nvn_vk_sample_locations(k->locations, count, loc);
    return (VkSampleLocationsInfoEXT){ .sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT,
                                       .sampleLocationsPerPixel = (VkSampleCountFlagBits)samples,
                                       .sampleLocationGridSize = grid,
                                       .sampleLocationsCount = count,
                                       .pSampleLocations = loc };
}

/** @brief For tests: the pipelineCacheUUID that picks the cache folder in place of the driver's; NULL restores it. */
void nvn_pipe_cache_uuid_for_test(const uint8_t *uuid);
/** @brief Program group events. A read reports NULL for the not-yet-created cache. */
enum { NVN_PIPE_GROUP_WRITE, NVN_PIPE_GROUP_DESTROY, NVN_PIPE_GROUP_READ };
/** @brief For tests: called on the thread reading, writing or destroying the group; NULL disables the hook. */
void nvn_pipe_group_hook_for_test(void (*hook)(int event, uint32_t group, VkPipelineCache c));

/** @brief Whether graphics pipelines are linked from libraries on this device. */
bool nvn_pipe_uses_libraries(void);

/**
 * @brief The pipeline for k, made if it is new. Safe from any thread; when
 * another thread is making a library k needs, waits for it instead of making
 * it again. A mesh pipeline (k->mesh_mode set) is made whole. NULL when the
 * driver refuses.
 */
VkPipeline nvn_pipe_graphics(const nvn_pipe_key *k);
/** @brief k without what its counts leave unused, into out (at most sizeof *k bytes); returns the length. Two keys made
 * from zeros are equal exactly when their packed forms are. */
uint32_t nvn_pipe_pack(const nvn_pipe_key *k, uint8_t *out);
/** @brief The key nvn_pipe_pack packed into pk, zeros past its counts. */
void nvn_pipe_unpack(const uint8_t *pk, nvn_pipe_key *k);
/** @brief nvn_pipe_graphics and nvn_pipe_record_graphics for the key packed into pk (len bytes), unpacking it only when
 * a pipeline is made or the whole key is recorded. */
VkPipeline nvn_pipe_graphics_packed(const uint8_t *pk, uint32_t len, const char *const keys[5]);

/** @brief The VkResult of the calling thread's last pipeline the driver was asked to create (VK_SUCCESS before any). */
int nvn_pipe_last_result(void);
/** @brief RELIFT_PIPE_STATS=1 or =<fragment key prefixes, comma separated>: the listed programs' pipelines are made whole (no libraries) with statistics capture, and logged once per pipeline. */
bool nvn_pipe_stats_on(void);
/** @brief Has the pipeline library of the fragment program with this key made with statistics captured and logged (the compile check's --one); NULL stops. */
void nvn_pipe_stats_for(const char *fs_key);

/** @brief Whether RELIFT_PIPE_STATS lists the fragment program with key (a prefix match; "1" lists all). */
bool nvn_pipe_stats_wants(const char *fs_key);
/** @brief With nvn_pipe_stats_on: logs the driver's executables and statistics of pipeline p once, named by vertex and fragment keys. */
void nvn_pipe_stats_log(VkPipeline p, const char *vs, const char *fs);

/** @brief Makes (or waits for) the pre-raster library of vertex module k->mods[0] with k's specialization constants and fixed state; false without libraries. */
bool nvn_pipe_warm_vertex(const nvn_pipe_key *k);

/** @brief Makes (or waits for) the fragment library of k->mods[1] with k's specialization constants; false without libraries. */
bool nvn_pipe_warm_fragment(const nvn_pipe_key *k);

/** @brief Excess registrations and whole-table scans prime only the driver cache, not live handles. */
bool nvn_pipe_cache_fragment(const nvn_pipe_key *k);

/** @brief Warms the stage of a program first registered by the running guest. */
bool nvn_pipe_warm_registered(const nvn_pipe_key *k, uint32_t stage);

/** @brief Keep a registered shader's default library for the first draw, unlike a speculative table scan. */
bool nvn_pipe_register_stage(const nvn_pipe_key *k, uint32_t stage);

/** @brief The compute pipeline of module id m with n specialization constants (sorted by id). NULL when the driver refuses. */
VkPipeline nvn_pipe_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals);

/** @brief The compute pipeline of mesh pass module id m in the mesh pass layout, with n specialization constants (sorted by id). NULL when the driver refuses. */
VkPipeline nvn_pipe_mesh_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals);

/** @brief The compute pipeline of module id m, a geometry program translated as a compute shader, in the graphics layout, with n specialization constants (sorted by id). NULL when the driver refuses. */
VkPipeline nvn_pipe_gs_compute(nvn_shader_id m, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals);

/** @brief Sets the dynamic state of graphics pipelines that k's pipeline leaves to the command buffer. */
void nvn_pipe_set_dynamic(VkCommandBuffer cb, const nvn_pipe_key *k);

/** @brief Whether the command buffer supplies the viewport and scissor counts for k. */
bool nvn_pipe_dynamic_count(const nvn_pipe_key *k);



/**
 * @brief One pipeline the game made, kept so that a later launch can make it
 * ahead of the draw: the programs by key (the base program of each stage; a
 * fragment program's demoted variant is worked out again) and the key with its
 * module handles cleared. A compute pipeline has only keys[5] and its
 * specialization constants.
 */
typedef struct nvn_pipe_rec {
    uint32_t kind;
    char keys[6][65];
    nvn_pipe_key k;
} nvn_pipe_rec;

#define NVN_REC_GRAPHICS 1u
#define NVN_REC_COMPUTE 2u
#define NVN_REC_PROGRAM 3u

/**
 * @brief Remembers a graphics pipeline the game made (on a device that links libraries it adds nothing the libraries
 * do not already hold, so it is kept only without them, or when it has geometry or tessellation programs, which are
 * made whole).
 */
void nvn_pipe_record_graphics(const char *const keys[5], const nvn_pipe_key *k);

/** @brief Remembers a compute pipeline the game made: its program, and n specialization constants sorted by id. */
void nvn_pipe_record_compute(const char *key, uint32_t n, const VkSpecializationMapEntry *map, const uint32_t *vals);

/**
 * @brief Remembers a program the game registered, with its stage and, for a
 * compute program, workgroup size. True when it is new (not registered in an
 * earlier launch or earlier in this one), which is when it needs warming;
 * programs that warm nothing on this device (not compute, and no libraries)
 * are never new.
 */
bool nvn_pipe_record_program(const char *key, uint32_t stage, const uint32_t wg[3]);

/** @brief The number of pipelines the previous launches recorded (read from the keys file at nvn_pipe_init). */
uint32_t nvn_pipe_recorded(void);

/** @brief Pipeline i of the previous launches' records. */
const nvn_pipe_rec *nvn_pipe_recorded_at(uint32_t i);

/**
 * @brief The records of the keys file at path (a pipeline-keys.bin), *count of them, in this runtime's layout (an
 * older format it knows is converted) in a new array the caller frees; NULL when it has none, with why (why_n bytes)
 * saying why: no file, not a keys file, or a format and record size this runtime cannot read or convert. *same, when
 * not NULL, says whether it was made for this device and driver (only meaningful once the device is up); a launch
 * reads only such a file, the compile check any.
 */
nvn_pipe_rec *nvn_pipe_keys_read(const char *path, uint32_t *count, bool *same, char *why, size_t why_n);

/**
 * @brief Whether the pipeline cache file at path (a pipeline-cache.bin) is read by a launch on this device and driver,
 * with *len its driver data's size; when not, why (why_n bytes) says exactly why, as the launch logs it: no file, an
 * older runtime's format (and why it is not converted), another format, another device or driver, or a damaged body.
 */
bool nvn_pipe_cache_read(const char *path, uint64_t *len, char *why, size_t why_n);

/** @brief Makes r (count records, owned from now on) the previous launches' records nvn_pipe_recorded_at gives. */
void nvn_pipe_recorded_take(nvn_pipe_rec *r, uint32_t count);

/**
 * @brief Tells the machinery that every pipeline the game will start with exists: a compile after this that a draw
 * waits for is late, and logged; the warm-up workers' own compiles (nvn_pipe_screen_quiet) are not.
 */
void nvn_pipe_warmed(void);
/** @brief Why the calling thread's last failed make of a pipeline or library failed, for the warm-up's report. */
const char *nvn_pipe_why(void);
/** @brief Sets or clears what nvn_pipe_warmed set, without saving (tests). */
void nvn_pipe_set_warmed(bool warmed);
/**
 * @brief The calling thread makes the warm-up's own items from now on: the compile screen counts those itself, and
 * the compiles of every other thread (a late compile a draw waits for) are queued on it as they start.
 */
void nvn_pipe_screen_quiet(void);
/** @brief Whether this thread compiles warm-up items rather than pipelines a draw needs now. */
bool nvn_pipe_is_warm_worker(void);

/** @brief Where a vertex attribute's state comes from (nvn_vertex_attrib_source). */
enum { NVN_ATTRIB_BOUND, NVN_ATTRIB_CONSTANT, NVN_ATTRIB_UNKNOWN };

/**
 * @brief The GPU's attribute registers as nvnCommandBufferBindVertexAttribState leaves them: bit i of *state is set
 * when register i holds a state object's word (kept in nvn_gfx.attribs), bit i of *constant when it holds the
 * constant (unfetched) attribute, which reads (0, 0, 0, 1). A bind of n writes registers 0 to n - 1 from its state
 * objects; the driver sends the words in pairs and pads an odd n with the constant attribute (0x3a400040), which
 * lands in register n. Treat the rest as disabled, too (inferred: the macro itself was not found). Retaining an
 * earlier layout can fetch unrelated bytes from the next vertex when the game switches to a shorter stride.
 */
void nvn_vertex_attribs_bound(uint32_t *state, uint32_t *constant, uint32_t n);

/** @brief Where attribute i reads from given the registers' state and constant masks (nvn_vertex_attribs_bound). */
uint32_t nvn_vertex_attrib_source(uint32_t state, uint32_t constant, uint32_t i);

/**
 * @brief The GPU's vertex stream registers as nvnCommandBufferBindVertexStreamState leaves them: a bind of n writes
 * the stride and divisor registers of streams 0 to n - 1 (bit s of *state set: nvn_gfx.streams[s] holds the state
 * object); streams past that keep what an earlier bind wrote, as the attribute registers do (registers keep their
 * values until written; inferred, like nvn_vertex_attribs_bound).
 */
void nvn_vertex_streams_bound(uint32_t *state, uint32_t n);

/** @brief Whether stream s holds a stride and divisor some bind on the queue wrote (nvn_vertex_streams_bound). */
bool nvn_vertex_stream_known(uint32_t state, uint32_t s);

/** @brief Where a stream's vertex bytes come from (nvn_vertex_stream_bytes). */
enum { NVN_STREAM_UNBOUND, NVN_STREAM_POOL, NVN_STREAM_ZEROS };

/**
 * @brief Where a draw fetches stream bytes from given the buffer address the stream's address register holds (0: no
 * bind on the queue wrote one) and whether that range still lies in a memory pool: a range in a pool is read from it;
 * one whose pool was finalized reads zeros, as the GPU's fetch from a GPU address with no pool mapped behind it does
 * (inferred: the driver maps nothing there, so the fetch reads the zero page the layer stands in for).
 */
uint32_t nvn_vertex_stream_bytes(uint64_t addr, bool mapped);

/** @brief Sets input topology and patch control points; false for a primitive with no Vulkan topology. */
bool nvn_draw_topology(const nvn_gfx *st, uint32_t mode, nvn_pipe_key *k);

/**
 * @brief The vertex streams a draw with pipeline key k binds buffers to, in the key's order, into out; returns how
 * many. The streams need not be contiguous: each of the GPU's vertex streams is set apart, so a program may read
 * streams 0 and 2 with nothing bound to 1.
 */
uint32_t nvn_draw_vertex_streams(const nvn_pipe_key *k, uint32_t out[NVN_VERTEX_BUFFERS]);

/** @brief Writes the persistent cache when it holds pipelines made since it was last written. */
void nvn_pipe_save(void);

/**
 * @brief Sets every fetch texture kind constant among the n of map and vals (ids NVN_FETCH_KIND_SPEC onwards) to
 * NVN_KIND_AT_RUN_TIME; true when one held an exact kind. A draw or dispatch whose library or pipeline of exact kinds is
 * not made yet uses the one of these values (the warm-up's, which reads each texture's kind from the texture table)
 * while a worker makes the exact one, so a texture kind no launch saw before costs no compile on the game's thread.
 */
bool nvn_spec_at_run_time(uint32_t n, const VkSpecializationMapEntry *map, uint32_t *vals);
/**
 * @brief The warm-up's library key of stage of program m: the specialization a draw starts from (texture kinds and
 * dimensions as nvn_module_default_spec gives them, the alpha test always passing) and the pre-raster and fragment
 * state of a queue the game has not changed (nvn_gfx_init: every sample, no viewport swizzle, no depth clamp), so the
 * library a first draw links is the one the warm-up made.
 */
struct nvn_module;
void nvn_warm_key(nvn_pipe_key *k, struct nvn_module *m, uint32_t stage);
/**
 * @brief Whether the keys and cache are due to be written at now (clock ns): something changed, and the last write is
 * a minute old, or a pipeline compiled during play (at late_at, 0 for none) two seconds ago. A saver thread writes
 * them then, off the game's threads, and the process writes them once more when it ends.
 */
bool nvn_pipe_save_due(uint64_t now, uint64_t saved, uint64_t late_at, bool dirty);

/** @brief Pipelines the driver compiled, and the time it took (ns), counting those made before and after nvn_pipe_warmed. */
void nvn_pipe_stats(uint64_t *made, uint64_t *made_ns, uint64_t *late, uint64_t *late_ns);
/**
 * @brief The host pipeline objects the layer holds (none is destroyed while the game runs): graphics pipeline
 * libraries of every part, linked graphics pipelines, and compute pipelines.
 */
void nvn_pipe_held(uint32_t *libraries, uint32_t *graphics, uint32_t *compute);

#endif
